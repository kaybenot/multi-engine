// The renderer extension "me.terrain": Terrain components drawn by the Universal Render Pipeline
// (TerrainRenderer). Registered while the package is loaded (TerrainPackage.cpp).
#include "TerrainRendering.h"

#include "TerrainRenderer.h"
#include "me/render/RendererExtension.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

class TerrainExtension final : public RendererExtension {
public:
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) override {
        return terrain_.init(renderer, in.post, in.frameSetLayout, error);
    }
    void shutdown() override { terrain_.shutdown(); }

    bool prepare(const ExtensionFrame& f) override {
        const auto* found = static_cast<const std::vector<SceneTerrain>*>(f.data);
        if (!found || found->empty()) return false;
        local_.assign(found->begin(), found->end());  // world space -> render space
        for (SceneTerrain& t : local_) t.position = t.position - f.origin;
        TerrainRenderer::Inputs ti;
        ti.graph = f.graph;
        ti.frameIndex = f.frameIndex;
        ti.terrains = &local_;
        ti.camera = f.camera;
        ti.viewProj = f.viewProj;
        ti.lodScale = f.lodScale;
        ti.farPlane = f.farPlane;
        ti.cascades = f.cascades;
        ti.culling = f.culling;
        return terrain_.prepare(ti);
    }
    void drawPrepass(RGContext& c, const ExtensionDraw& d) override { terrain_.drawPrepass(c, d.frameSet, d.frameOffset, d.materialOffset); }
    void drawOpaque(RGContext& c, const ExtensionDraw& d) override { terrain_.drawOpaque(c, d.frameSet, d.frameOffset, d.materialOffset); }
    void drawDisoccluded(RGContext& c, const ExtensionDraw& d, bool prepass) override {
        terrain_.drawDisoccluded(c, d.frameSet, d.frameOffset, d.materialOffset, prepass);
    }
    void drawShadows(const ExtensionShadowDraw& d) override {
        if (terrain_.visible()) terrain_.drawShadows(*d.cmd, d.casterSet, d.frameOffset, d.materialOffset, d.cascade, d.depthFormat, d.depthClamp);
    }
    void invalidateTexture(uint64_t asset) override { terrain_.invalidateTexture(asset); }
    void prewarm(const ExtensionPrewarm& p) override { terrain_.prewarm(p); }
    void addStats(RenderStats& stats) const override {
        const TerrainRenderer::Stats& ts = terrain_.stats();
        stats.drawCalls += ts.drawCalls;
        stats.triangles += ts.triangles;
        stats.shadowDrawCalls += ts.shadowDrawCalls;
        stats.shadowTriangles += ts.shadowTriangles;
        stats.terrains = ts.terrains;
        stats.terrainPatches = ts.patches;
        stats.terrainsLoading = ts.waiting + ts.skipped;
        stats.terrainBytes = ts.gpuBytes;
    }

private:
    TerrainRenderer terrain_;
    std::vector<SceneTerrain> local_;
};

void collect(const World& world, const WorldHost*, SceneLighting&, std::shared_ptr<void>& out) {
    if (!out) out = std::make_shared<std::vector<SceneTerrain>>();
    auto& terrains = *static_cast<std::vector<SceneTerrain>*>(out.get());
    terrains.clear();
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : terrain(r, kTerrainName), transform(r, kTransformName) {}
        ComponentHandle<Terrain> terrain;
        ComponentHandle<Transform> transform;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId id = components.terrain.id, transformId = components.transform.id;
    if (id == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(id)) {
        const auto* t = static_cast<const Terrain*>(world.get(id, e));
        if (!t || !t->data) continue;
        SceneTerrain st;
        st.terrain = *t;
        if (const auto* tr = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, e)) : nullptr)
            st.position = tr->position;  // terrains do not move: no interpolation
        st.entity = e;
        terrains.push_back(st);
    }
}

int g_registered = 0;

}  // namespace

void registerTerrainRendering() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.terrain";
    type.order = 0;
    type.create = [] { return std::make_unique<TerrainExtension>(); };
    type.collect = collect;
    type.raycast = [](const World& world, Vec3 origin, Vec3 direction, float maxDistance, float& distance) {
        uint32_t entity = 0;
        return raycastTerrain(world, origin, direction, maxDistance, distance, entity);
    };
    type.tier = rhi::Tier::Compat;  // per-material resources, no device addresses
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterTerrainRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.terrain");
}

}  // namespace me::render
