#include "SplineItems.h"

#include <chrono>
#include <memory>
#include <unordered_map>
#include <vector>

#include "../src/ShownAlong.h"
#include "me/core/Hash.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/world/World.h"

namespace me::render {
namespace {

using Clock = std::chrono::steady_clock;

// The bent meshes of a component as the renderer has them.
struct Shown {
    std::shared_ptr<const ShownAlong> from;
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
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    size_t operator()(const Key& k) const { return static_cast<size_t>(hashCombine(reinterpret_cast<uintptr_t>(k.world), k.entity)); }
};

// (the thread that draws only)
std::unordered_map<Key, Shown, KeyHash> g_shown;
Clock::time_point g_tidied;

void drop(Shown& s) {
    for (const Shown::Part& p : s.parts) removeRuntimeMesh(p.mesh);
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
            const std::shared_ptr<const ShownAlong> shown = shownAlong(world, e, c, spline.curve);
            addModel(renderer, c.mesh, c.material, c.flags, c.layers, parts);
            for (const SplineObject& o : shown->objects)
                for (const DrawItem& part : parts) place(out.emplace_back(part), spline.position + rotate(spline.rotation, o.position), spline.rotation * o.rotation, o.scale);
        });
    if (meshes != kInvalidComponent)
        world.forEachWith(meshes, [&](EntityId e, const void* data) {
            const auto& c = *static_cast<const SplineMesh*>(data);
            const PlacedSpline spline = c.mesh ? placedSpline(world, splineOf(c.spline, e)) : PlacedSpline{};
            if (!spline) return;
            const std::shared_ptr<const MeshData> model = modelToBend(c.mesh);
            Shown& s = g_shown[{&world, e}];
            s.used = now;
            if (model)  // (a file being read again: as it was)
                if (std::shared_ptr<const ShownAlong> shown = shownAlong(world, e, c, spline.curve, model); s.from != shown) {
                    drop(s);
                    for (const ShownAlong::Part& p : shown->parts) s.parts.push_back({p.origin, addRuntimeMesh(p.mesh)});
                    s.from = std::move(shown);
                }
            for (const Shown::Part& p : s.parts) {
                addModel(renderer, p.mesh, c.material, c.flags, c.layers, parts);
                for (const DrawItem& part : parts) place(out.emplace_back(part), spline.position + rotate(spline.rotation, p.origin), spline.rotation, 1.0f);
            }
        });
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
