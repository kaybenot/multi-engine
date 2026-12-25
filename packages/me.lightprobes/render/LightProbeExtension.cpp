// The renderer extension "me.lightprobes": the baked volumes of a world, where their entities are shown, given to the
// renderer (SceneLighting::probes). It draws nothing itself: the renderer keeps the probes on the graphics card and every
// surface, the fog, water and particles ask them (me.render.universal, shaders/lib/me_probes.slang).
#include "LightProbeRendering.h"

#include <algorithm>
#include <cstdint>

#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeFile.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneTypes.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

void collect(const World& world, const WorldHost* client, SceneLighting& lighting, std::shared_ptr<void>&) {
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : volume(r, kLightProbeVolumeName), transform(r, kTransformName) {}
        ComponentHandle<LightProbeVolume> volume;
        ComponentHandle<Transform> transform;
    };
    const Components& c = resolvedComponents<Components>(world.registry());
    if (!c.volume || !c.transform) return;
    for (const EntityId e : world.entitiesWith(c.volume.id)) {
        const auto* v = static_cast<const LightProbeVolume*>(world.get(c.volume.id, e));
        const auto* stored = static_cast<const Transform*>(world.get(c.transform.id, e));
        if (!v || !stored || !v->data || !(v->intensity >= 0.0f)) continue;
        const std::shared_ptr<const lightprobes::BakedProbes> baked = lightprobes::probesOf(v->data);
        if (!baked) continue;  // still being read
        Transform t = *stored;
        if (client) client->hostTransform(e, t);
        ProbeVolume p;
        p.grid = baked->grid;
        p.rotation = t.rotation;
        p.corner = t.position + rotate(t.rotation, baked->corner);
        p.strength = v->intensity;
        p.blendDistance = std::max(v->blendDistance, 0.0f);
        p.priority = v->priority;
        p.range = std::max(v->loadDistance, 0.0f);
        p.id = std::max<uint64_t>(reinterpret_cast<uintptr_t>(&world) * 0x9E3779B97F4A7C15ull ^ uint64_t{e}, 1);
        lighting.probes.push_back(std::move(p));
        lighting.baked = true;
    }
}

int g_registered = 0;

}  // namespace

void registerLightProbeRendering() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.lightprobes";
    type.collect = collect;
    type.tier = rhi::Tier::Compat;
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterLightProbeRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.lightprobes");
    lightprobes::unregisterProbeLoader();
}

}  // namespace me::render
