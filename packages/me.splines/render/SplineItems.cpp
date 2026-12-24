#include "SplineItems.h"

#include <chrono>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Profiler.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/splines/AlongSpline.h"
#include "me/world/World.h"

namespace me::render {
namespace {

using Clock = std::chrono::steady_clock;

// What one component shows, in the curve's space. Made again when the component, the curve or the model changes, not when
// the curve's entity moves.
struct Shown {
    uint64_t settings = 0;
    std::shared_ptr<const SplineCurve> curve;
    std::shared_ptr<const MeshData> model;  // bent meshes
    std::vector<SplineObject> objects;
    struct Part {
        Vec3 origin;
        uint64_t mesh = 0;  // addRuntimeMesh
    };
    std::vector<Part> parts;
    Clock::time_point used;
};
struct Key {
    const World* world = nullptr;
    EntityId entity = 0;
    bool mesh = false;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    size_t operator()(const Key& k) const { return static_cast<size_t>(hashCombine(reinterpret_cast<uintptr_t>(k.world), uint64_t{k.entity} << 1 | (k.mesh ? 1u : 0u))); }
};

// (the thread that draws only)
std::unordered_map<Key, Shown, KeyHash> g_shown;
std::vector<uint64_t> g_gone;                           // meshes that are no longer there, in order
std::unordered_map<const SceneRenderer*, size_t> g_dropped;  // how many of them each renderer has let go of
Clock::time_point g_tidied;

void drop(Shown& s) {
    for (const Shown::Part& p : s.parts) {
        removeRuntimeMesh(p.mesh);
        g_gone.push_back(p.mesh);
    }
    s.parts.clear();
}

void tidy(Clock::time_point now) {
    if (now - g_tidied < std::chrono::seconds(1)) return;
    g_tidied = now;
    std::erase_if(g_shown, [&](auto& entry) {
        if (now - entry.second.used < std::chrono::seconds(3)) return false;
        drop(entry.second);
        return true;
    });
}

template <class Component>
uint64_t settingsOf(const Component& c) {
    return fnv1a64(std::string_view(reinterpret_cast<const char*>(&c), sizeof(c)));
}

// The model to bend: a built-in one, or a file when it has been read.
std::shared_ptr<const MeshData> modelOf(uint64_t asset) {
    static std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> builtins;
    if (const auto it = builtins.find(asset); it != builtins.end()) return it->second;
    if (builtinMeshName(asset)) {
        auto made = std::make_shared<MeshData>();
        if (!builtinMesh(asset, *made)) return nullptr;
        return builtins[asset] = std::move(made);
    }
    registerRenderingAssetLoaders();
    return AssetManager::instance().load<MeshData>(asset).get();
}

void addModel(SceneRenderer& renderer, uint64_t mesh, uint64_t material, uint32_t flags, uint32_t layers, std::vector<DrawItem>& parts) {
    Model model;
    model.mesh = mesh;
    if (material) model.material = material;
    if (flags & kSplineNoShadowCasting) model.flags |= kModelNoShadowCasting;
    model.layers = layers;
    parts.clear();
    appendModelItems(renderer, makeDrawItem(renderer, Transform{}, &model), &model, parts);
}

void place(DrawItem& item, const WorldPosition& position, const Quat& rotation, float scale) {
    SceneInstance& in = item.instance;
    in.position[0] = position.x;
    in.position[1] = position.y;
    in.position[2] = position.z;
    item.positionRest = position.rest;
    toYawPitchRoll(rotation, in.yaw, in.pitch, in.roll);
    in.scale[0] = in.scale[1] = in.scale[2] = scale;
}

void items(const World& world, SceneRenderer& renderer, const std::vector<ItemView>&, std::vector<DrawItem>& out) {
    const Clock::time_point now = Clock::now();
    tidy(now);
    const ComponentId objects = world.registry().idOf(kSplineObjectsName), meshes = world.registry().idOf(kSplineMeshName);
    std::vector<DrawItem> parts;
    if (objects != kInvalidComponent)
        world.forEachWith(objects, [&](EntityId e, const void* data) {
            const auto& c = *static_cast<const SplineObjects*>(data);
            const PlacedSpline spline = c.mesh ? placedSpline(world, splineOf(c.spline, e)) : PlacedSpline{};
            if (!spline) return;
            Shown& s = g_shown[{&world, e, false}];
            s.used = now;
            if (const uint64_t settings = settingsOf(c); s.settings != settings || s.curve != spline.curve) {
                s.settings = settings;
                s.curve = spline.curve;
                s.objects = objectsAlong(*spline.curve, c);
            }
            addModel(renderer, c.mesh, c.material, c.flags, c.layers, parts);
            for (const SplineObject& o : s.objects)
                for (const DrawItem& part : parts) place(out.emplace_back(part), spline.position + rotate(spline.rotation, o.position), spline.rotation * o.rotation, o.scale);
        });
    if (meshes != kInvalidComponent)
        world.forEachWith(meshes, [&](EntityId e, const void* data) {
            const auto& c = *static_cast<const SplineMesh*>(data);
            const PlacedSpline spline = c.mesh ? placedSpline(world, splineOf(c.spline, e)) : PlacedSpline{};
            if (!spline) return;
            const std::shared_ptr<const MeshData> model = modelOf(c.mesh);
            Shown& s = g_shown[{&world, e, true}];
            s.used = now;
            if (model) {  // (a file being read again: as it was)
                if (const uint64_t settings = settingsOf(c); s.settings != settings || s.curve != spline.curve || s.model != model) {
                    ME_PROFILE_SCOPE("Splines: bending a mesh");
                    drop(s);
                    s.settings = settings;
                    s.curve = spline.curve;
                    s.model = model;
                    for (BentMesh& bent : bendAlong(*spline.curve, c, *model)) s.parts.push_back({bent.origin, addRuntimeMesh(std::make_shared<const MeshData>(std::move(bent.mesh)))});
                }
            }
            for (const Shown::Part& p : s.parts) {
                addModel(renderer, p.mesh, c.material, c.flags, c.layers, parts);
                for (const DrawItem& part : parts) place(out.emplace_back(part), spline.position + rotate(spline.rotation, p.origin), spline.rotation, 1.0f);
            }
        });
    // the GPU's copies of meshes that are gone
    size_t& dropped = g_dropped[&renderer];
    for (; dropped < g_gone.size(); ++dropped) renderer.invalidateMesh(g_gone[dropped]);
}

int g_registered = 0;

}  // namespace

void registerSplineItems() {
    if (g_registered++ > 0) return;
    ExtensionType type;
    type.id = "me.splines";
    type.items = items;
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterSplineItems() {
    if (g_registered == 0 || --g_registered > 0) return;
    RendererExtensionRegistry::instance().remove("me.splines");
    for (auto& [key, s] : g_shown) drop(s);
    g_shown.clear();
}

}  // namespace me::render
