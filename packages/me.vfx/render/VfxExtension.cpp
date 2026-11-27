// The renderer extension "me.vfx": what the Universal Render Pipeline's GPU particles need from
// this package - the effects to play in a view (VisualEffect components and one-shots, into
// SceneLighting::effects) and what it reports back to the package's state (vfx::RenderServices). Registered while the
// package is loaded (VfxPackage.cpp). The particles themselves are still simulated and drawn by the
// renderer (me.render.universal/src/Vfx.cpp): they share its light clusters, transparent sorting
// and shader graph pipelines.
#include "VfxRendering.h"

#include <cstring>

#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/runtime/WorldHost.h"
#include "me/vfx/VfxComponents.h"
#include "me/rendering/VfxRenderServices.h"
#include "me/vfx/VfxRuntime.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

// VisualEffect components, then the one-shots game code played; events and property values game
// code set wait in vfx::VfxRuntime for the world's next view.
void collect(const World& world, const WorldHost* client, SceneLighting& out, std::shared_ptr<void>&) {
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : transform(r, kTransformName), effect(r, kVisualEffectName) {}
        ComponentHandle<Transform> transform;
        ComponentHandle<VisualEffect> effect;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId transformId = components.transform.id;
    vfx::VfxRuntime::WorldRequests requests = vfx::VfxRuntime::instance().take(&world);
    auto place = [&](EntityId e, SceneEffect& se) {
        const auto* stored = transformId != kInvalidComponent ? static_cast<const Transform*>(world.get(transformId, e)) : nullptr;
        if (!stored) return false;
        Transform t = *stored;
        if (client) client->hostTransform(e, t);
        se.position = t.position;
        toYawPitchRoll(t.rotation, se.yaw, se.pitch, se.roll);
        se.scale = t.scale;
        return true;
    };
    if (const ComponentId id = components.effect.id; id != kInvalidComponent)
        for (EntityId e : world.entitiesWith(id)) {
            const auto* v = static_cast<const VisualEffect*>(world.get(id, e));
            if (!v || !v->asset) continue;
            SceneEffect se;
            se.id = vfx::entityEffectId(&world, e);
            se.asset = v->asset;
            se.entity = e;
            place(e, se);
            se.playRate = v->playRate;
            se.seed = v->seed;
            se.restart = v->restart;
            se.stopped = (v->flags & kVfxStopped) != 0;
            se.paused = (v->flags & kVfxPaused) != 0;
            char text[sizeof(v->properties) + 1] = {};
            std::memcpy(text, v->properties, sizeof(v->properties));
            se.overrides = vfx::parseOverrides(text);
            if (auto it = requests.overrides.find(e); it != requests.overrides.end())
                for (const auto& [name, value] : it->second) vfx::setOverride(se.overrides, name, value);
            if (auto it = requests.events.find(e); it != requests.events.end()) se.events = std::move(it->second);
            out.effects.push_back(std::move(se));
        }
    for (const vfx::OneShot& shot : requests.oneShots) {
        SceneEffect se;
        se.id = shot.id;
        se.asset = shot.asset;
        se.position = shot.position;
        se.yaw = shot.yaw;
        se.pitch = shot.pitch;
        se.roll = shot.roll;
        se.scale = {shot.scale, shot.scale, shot.scale};
        se.seed = shot.seed;
        se.overrides = shot.overrides;
        if (shot.follow != kInvalidEntity) {
            SceneEffect at;
            if (world.alive(shot.follow) && place(shot.follow, at)) {
                se.entity = shot.follow;  // samples the model of what it follows (Position: Mesh)
                se.position = at.position + shot.position;
                se.yaw = at.yaw;
                se.pitch = at.pitch;
                se.roll = at.roll;
            } else {
                se.stopped = true;  // what it followed is gone: no new particles
            }
        }
        if (auto it = requests.oneShotEvents.find(shot.id); it != requests.oneShotEvents.end()) se.events = std::move(it->second);
        out.effects.push_back(std::move(se));
    }
}

int g_registered = 0;

}  // namespace

void registerVfxRendering() {
    if (g_registered++) return;
    auto services = std::make_shared<vfx::RenderServices>();
    services->report = [](uint64_t id, uint32_t alive, bool finished) { vfx::VfxRuntime::instance().report(id, alive, finished); };
    ExtensionType type;
    type.id = "me.vfx";
    type.order = 20;
    type.collect = collect;
    type.tier = rhi::Tier::Compat;  // Position: Mesh binds the mesh's buffers there (no device addresses)
    type.services = std::move(services);
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterVfxRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.vfx");
}

}  // namespace me::render
