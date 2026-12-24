// Plants that are models, near the cameras: handed to the renderer as objects of the scene, so they have its levels of
// detail, culling on the GPU, shadows and batching (ExtensionType::items, called once a frame). And the renderer extension
// "me.vegetation" itself, which draws the grass (GrassRenderer)
// and the plants too far away for their models (ImpostorRenderer).
#include "VegetationRendering.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <vector>

#include "GrassRenderer.h"
#include "ImpostorRenderer.h"
#include "me/core/Profiler.h"
#include "me/render/RendererExtension.h"
#include "me/render/WorldView.h"
#include "me/vegetation/VegetationStore.h"
#include "me/world/World.h"

namespace me::render {
namespace {

// The plants of a cell as the renderer takes them, positions from the terrain's corner. Kept while they are drawn.
struct CellInstances {
    std::vector<SceneInstance> instances;
    uint64_t used = 0;
};
std::unordered_map<uint64_t, CellInstances> g_cells;  // by PlantCell::serial; the thread that draws only
uint64_t g_frame = 0;

const std::vector<SceneInstance>& instancesOf(const PlantCell& cell) {
    CellInstances& c = g_cells[cell.serial];
    c.used = g_frame;
    if (c.instances.empty() && !cell.plants.empty()) {
        c.instances.resize(cell.plants.size());
        for (size_t i = 0; i < cell.plants.size(); ++i) {
            const PlantInstance& p = cell.plants[i];
            SceneInstance& in = c.instances[i];
            in = {};
            in.position[0] = p.position.x;
            in.position[1] = p.position.y;
            in.position[2] = p.position.z;
            toYawPitchRoll(p.rotation, in.yaw, in.pitch, in.roll);
            in.scale[0] = in.scale[1] = in.scale[2] = p.scale;
            for (int k = 0; k < 4; ++k) in.color[k] = static_cast<float>((p.color >> (k * 8)) & 255) / 255.0f;
        }
    }
    return c.instances;
}

// The coarsest copy of the ground that is good enough to stand on at a distance: its squares are small on the screen.
uint32_t groundLevel(float distance, const TerrainInfo& info) {
    const float cell = info.resolution > 1 ? info.size / static_cast<float>(info.resolution - 1) : 1.0f;
    return static_cast<uint32_t>(std::clamp(std::floor(std::log2(std::max(distance, 1.0f) / (256.0f * std::max(cell, 1e-3f)))), 0.0f, 31.0f));
}

constexpr float kPixelsAtOneMeter = 935.3f;  // of a thing 1 m big, with 1080 lines at 60 degrees (ItemView::lodScale 1)

// Few triangles are no more work than a picture.
bool manyTriangles(const SceneRenderer& renderer, const std::vector<DrawItem>& parts) {
    uint64_t indices = 0;
    for (const DrawItem& p : parts) {
        GpuResources::MeshBuffers mesh;
        if (renderer.meshBuffers(p.mesh, mesh)) indices += p.indexCount ? p.indexCount : mesh.indexCount;
    }
    return indices > 3 * 200;
}

void items(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& out) {
    VegetationStore& store = VegetationStore::instance();
    store.trim();
    ++g_frame;
    if (g_frame % 64 == 0) std::erase_if(g_cells, [](const auto& c) { return c.second.used + 120 < g_frame; });
    const std::vector<VegetationTile> tiles = vegetationIn(world);
    if (tiles.empty()) return;
    ME_PROFILE_SCOPE("Vegetation: plants near the cameras");
    const VegetationSettings settings = store.settings();
    float farthest = 0.0f;
    for (const ItemView& v : views) farthest = std::max(farthest, v.farPlane);

    ImpostorRenderer* impostors = ImpostorRenderer::of(renderer);
    ImpostorRenderer::Scene far;
    far.world = &world;
    for (const ItemView& v : views) far.cameras.push_back(v.position);

    std::vector<DrawItem> parts;
    for (const VegetationTile& tile : tiles) {
        const Vec3 origin = tile.terrain.origin;
        float tileDistance = INFINITY;
        for (const ItemView& v : views) tileDistance = std::min(tileDistance, tile.terrain.distance(v.position));
        if (tileDistance > farthest) continue;
        const float scale = tile.vegetation.distance * settings.distance;
        for (uint32_t i = 0; i < tile.set->plants.size(); ++i) {
            const Plant& plant = tile.set->plants[i];
            if (!plant.enabled || plant.kind != PlantKind::Model || plant.mesh == 0) continue;
            const float reach = plant.drawDistance > 0.0f ? std::min(plant.drawDistance * scale, farthest) : farthest;
            if (!(reach > 0.0f) || tileDistance >= reach) continue;
            Model model;  // what every one of them shows
            model.mesh = plant.mesh;
            if (plant.material) model.material = plant.material;
            parts.clear();
            appendModelItems(renderer, makeDrawItem(renderer, Transform{}, &model), &model, parts);

            // sparser over the last third of the way; the ones that stay are the same for every camera
            const auto share = [&](float distance) { return settings.density * std::clamp((reach - distance) / (reach * 0.3333f), 0.0f, 1.0f); };
            // from how far a flat picture of it stands for the model: where it is as big on the screen as in the picture
            float flat = INFINITY, flatPerScale = 0.0f;  // m at lodScale 1, for all sizes or times the plant's scale
            ImpostorRenderer::Group group;
            if (impostors && plant.impostorDistance >= 0.0f && (plant.impostorDistance > 0.0f || manyTriangles(renderer, parts))) {
                if (const ImpostorRenderer::Model m = impostors->model(parts); m.radius > 0.0f) {
                    if (plant.impostorDistance > 0.0f) flat = plant.impostorDistance;
                    else flatPerScale = 2.0f * m.radius * kPixelsAtOneMeter / (0.8f * ImpostorRenderer::kTile);
                    group.pictures = m.key;
                    group.origin = origin;
                    group.reach = reach;
                    group.density = std::min(settings.density, 1.0f);
                    group.wind = plant.wind;
                    group.shadows = plant.shadowDistance == 0.0f ? reach : std::max(plant.shadowDistance, 0.0f);
                    group.size = (std::sqrt(lengthSq(m.center)) + m.radius) * plant.scaleMax;
                }
            }
            const auto isFlat = [&](float apparent, float size) { return group.pictures != 0 && apparent >= (flatPerScale > 0.0f ? flatPerScale * size : flat); };

            const uint32_t side = VegetationStore::cellsPerSide(tile.terrain.info.size, plant);
            const float cell = tile.terrain.info.size / static_cast<float>(side);
            // the cells within reach of any camera
            float x0 = INFINITY, z0 = INFINITY, x1 = -INFINITY, z1 = -INFINITY;
            for (const ItemView& v : views) {
                x0 = std::min(x0, v.position.x - origin.x - reach);
                x1 = std::max(x1, v.position.x - origin.x + reach);
                z0 = std::min(z0, v.position.z - origin.z - reach);
                z1 = std::max(z1, v.position.z - origin.z + reach);
            }
            const auto index = [&](float at) { return static_cast<uint32_t>(std::clamp(std::floor(at / cell), 0.0f, static_cast<float>(side - 1))); };
            for (uint32_t z = index(z0); z <= index(z1); ++z)
                for (uint32_t x = index(x0); x <= index(x1); ++x) {
                    float nearest = INFINITY, apparent = INFINITY;  // m; as if at lodScale 1
                    for (const ItemView& v : views) {
                        const float cx = origin.x + static_cast<float>(x) * cell, cz = origin.z + static_cast<float>(z) * cell;
                        const float dx = std::max({cx - v.position.x, v.position.x - cx - cell, 0.0f});
                        const float dz = std::max({cz - v.position.z, v.position.z - cz - cell, 0.0f});
                        const float d = std::sqrt(dx * dx + dz * dz);
                        nearest = std::min(nearest, d);
                        apparent = std::min(apparent, d / std::max(v.lodScale, 0.01f));
                    }
                    if (nearest >= reach) continue;
                    const std::shared_ptr<const PlantCell> plants = store.cell(tile, i, x, z, groundLevel(nearest, tile.terrain.info));
                    if (!plants || plants->plants.empty()) continue;
                    const float most = share(nearest);
                    if (isFlat(apparent, plants->maxScale)) {
                        const auto end = std::lower_bound(plants->plants.begin(), plants->plants.end(), most, [](const PlantInstance& p, float o) { return p.order < o; });
                        const float cx = static_cast<float>(x) * cell, cz = static_cast<float>(z) * cell;
                        if (end != plants->plants.begin())
                            group.cells.push_back({plants, static_cast<uint32_t>(end - plants->plants.begin()), {cx - group.size, plants->minHeight - group.size, cz - group.size},
                                                   {cx + cell + group.size, plants->maxHeight + group.size, cz + cell + group.size}});
                        continue;
                    }
                    const std::vector<SceneInstance>& instances = instancesOf(*plants);
                    for (size_t k = 0; k < instances.size(); ++k) {
                        const float order = plants->plants[k].order;
                        if (order >= most) break;  // (they are ordered by it)
                        SceneInstance in = instances[k];
                        const WorldPosition at = WorldPosition(origin) + Vec3{in.position[0], in.position[1], in.position[2]};
                        in.position[0] = at.x;
                        in.position[1] = at.y;
                        in.position[2] = at.z;
                        float distance2 = INFINITY, apparent2 = INFINITY;
                        for (const ItemView& v : views) {
                            const float d2 = distanceSq(at, v.position), zoom = std::max(v.lodScale, 0.01f);
                            distance2 = std::min(distance2, d2);
                            apparent2 = std::min(apparent2, d2 / (zoom * zoom));
                        }
                        const float distance = std::sqrt(distance2);
                        if (order >= share(distance)) continue;
                        if (isFlat(std::sqrt(apparent2), plants->plants[k].scale)) {
                            group.single.push_back(plants->plants[k]);
                            group.single.back().order = -1.0f;  // (it was asked here)
                            continue;
                        }
                        const bool shadows = plant.shadowDistance == 0.0f || distance < plant.shadowDistance;
                        for (const DrawItem& part : parts) {
                            DrawItem& item = out.emplace_back(part);
                            const float tint[4] = {part.instance.color[0], part.instance.color[1], part.instance.color[2], part.instance.color[3]};
                            item.instance = in;
                            item.positionRest = at.rest;
                            for (int c = 0; c < 4; ++c) item.instance.color[c] *= tint[c];
                            item.castShadows = shadows;
                            item.instance.wind = plant.wind;
                        }
                    }
                }
            if (!group.cells.empty() || !group.single.empty()) far.groups.push_back(std::move(group));
        }
    }
    if (impostors) impostors->setScene(std::move(far));
}

// What the extension gets of a world.
struct Plants {
    const World* world = nullptr;
    bool any = false;                   // plants of any kind
    std::vector<VegetationTile> grass;  // the terrains with grass
};

class VegetationExtension final : public RendererExtension {
public:
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) override {
        return grass_.init(renderer, in, error) && impostors_.init(renderer, in, error);
    }
    void shutdown() override {
        impostors_.shutdown();
        grass_.shutdown();
    }
    bool prepare(const ExtensionFrame& f) override {
        const auto* plants = static_cast<const Plants*>(f.data);
        grassy_ = plants && !plants->grass.empty() && grass_.prepare(f, plants->grass);
        flat_ = plants && plants->any && impostors_.prepare(f, plants->world);
        return grassy_ || flat_;
    }
    void invalidateAsset(uint64_t) override { impostors_.invalidate(); }
    void drawPrepass(RGContext& c, const ExtensionDraw& d) override {
        if (grassy_) grass_.drawPrepass(c, d);
        if (flat_) impostors_.drawPrepass(c, d);
    }
    void drawOpaque(RGContext& c, const ExtensionDraw& d) override {
        if (flat_) impostors_.drawOpaque(c, d);
        if (grassy_) grass_.drawOpaque(c, d);
    }
    void drawShadows(const ExtensionShadowDraw& d) override {
        if (grassy_) grass_.drawShadows(d);
        if (flat_) impostors_.drawShadows(d);
    }
    void prewarm(const ExtensionPrewarm& p) override {
        grass_.prewarm(p);
        impostors_.prewarm(p);
    }
    void addStats(RenderStats& stats) const override {
        if (grassy_) grass_.addStats(stats);
        if (flat_) impostors_.addStats(stats);
    }

private:
    GrassRenderer grass_;
    ImpostorRenderer impostors_;
    bool grassy_ = false, flat_ = false;
};

void collect(const World& world, const WorldHost*, SceneLighting&, std::shared_ptr<void>& out) {
    if (!out) out = std::make_shared<Plants>();
    Plants& plants = *static_cast<Plants*>(out.get());
    plants.world = &world;
    plants.grass = vegetationIn(world);
    plants.any = !plants.grass.empty();
    std::erase_if(plants.grass, [](const VegetationTile& t) {
        return std::none_of(t.set->plants.begin(), t.set->plants.end(), [](const Plant& p) { return p.enabled && p.kind == PlantKind::Grass; });
    });
}

int g_registered = 0;

}  // namespace

void registerVegetationRendering() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.vegetation";
    type.order = 10;
    type.create = [] { return std::make_unique<VegetationExtension>(); };
    type.collect = collect;
    type.items = items;
    type.tier = rhi::Tier::Compat;
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterVegetationRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.vegetation");
    g_cells.clear();
}

}  // namespace me::render
