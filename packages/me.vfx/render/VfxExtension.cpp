// The renderer extension "me.vfx": the GPU particles of this package in the Universal Render Pipeline.
// It collects the effects to play in a view (VisualEffect components and one-shots, into
// SceneLighting::effects) and simulates and draws them (Vfx.h) at the hooks the renderer gives its
// extensions (me/render/RendererExtension.h): compute before the frame draws, opaque and shadow draws,
// transparent draws ordered with the scene's, particle lights in the frame set, the pipeline layout of
// particle shaders. Registered while the package is loaded (VfxPackage.cpp): a renderer without this
// package has no particles and no code for them.
#include "VfxRendering.h"

#include <cstring>

#include "Vfx.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/runtime/WorldHost.h"
#include "me/vfx/VfxComponents.h"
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

// One per SceneRenderer: its particles (Vfx) behind the extension's hooks.
class VfxExtension final : public RendererExtension, public EffectPlayer {
public:
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) override {
        // the kernels compile on the pipeline threads, like the renderer's own start-up pipelines
        rhi::AsyncPipelines async(*in.device);
        return vfx_.init(renderer, in, error);
    }
    void shutdown() override { vfx_.shutdown(); }

    void beginView(const ExtensionFrame& f) override {
        depthCopy_ = colorCopy_ = {};
        vfx_.begin(f);
    }
    void recordSimulation(const ExtensionFrame& f) override { vfx_.recordSimulation(*f.graph); }
    void recordViewCompute(const ExtensionFrame& f) override { vfx_.recordViewCompute(*f.graph); }
    void drawOpaqueEffects(RGContext& c, const ExtensionDraw& d) override { vfx_.drawOpaque(c, d.stats); }
    void drawShadowEffects(const ExtensionShadowDraw& d) override {
        rhi::ScopedLabel label(*d.cmd, "VFX mesh particles");
        vfx_.drawShadows(*d.cmd, d.casterSet, d.frameOffset, d.stats);
    }
    // The scene behind the particles: the depth (soft particles; depth collisions next frame), the color
    // behind the transparent ones (distortion).
    void recordBeforeTransparent(const ExtensionFrame& f, RGTexture color, RGTexture depth) override {
        RGGroup group(*f.graph, "VFX");
        if (depth) depthCopy_ = vfx_.recordDepthCopy(*f.graph, depth);
        if (color && vfx_.hasTransparent()) colorCopy_ = vfx_.recordColorCopy(*f.graph, color);
    }
    void readTransparent(RGBuilder& b) override {
        if (depthCopy_) b.read(depthCopy_);
        if (colorCopy_) b.read(colorCopy_);
    }
    void transparentDraws(std::vector<ExtensionTransparentDraw>& out) const override {
        for (const Vfx::TransparentDraw& d : vfx_.transparentDraws()) out.push_back({d.distance2, d.queue});
    }
    void drawTransparent(RGContext& c, const ExtensionDraw& d, uint32_t index) override {
        const std::vector<Vfx::TransparentDraw>& draws = vfx_.transparentDraws();
        if (index < draws.size()) vfx_.drawTransparent(c, draws[index], depthCopy_, colorCopy_, d.stats);
    }
    bool lights(ExtensionLights& out) const override {
        out.lights = vfx_.lightBuffer();
        out.bins = vfx_.binBuffer();
        out.binStride = Vfx::kBinStride;
        out.binned = vfx_.binsLights();
        return true;
    }
    rhi::PipelineLayout particlePipelineLayout() const override { return vfx_.pipelineLayout(); }
    void invalidateAsset(uint64_t asset) override {  // a compiled effect changed on disk
        if (asset) vfx_.invalidate(asset);
        else vfx_.invalidateAll();
    }
    void dropTarget(uint32_t target) override { vfx_.destroyTarget(target); }

    EffectPlayer* effects() override { return this; }
    bool failed(uint64_t asset) override { return vfx_.failed(asset); }
    std::string error(uint64_t asset) const override { return vfx_.effectError(asset); }
    bool prewarm(uint64_t asset) override { return vfx_.prewarm(asset); }
    void stats(EffectStats& out) const override {
        const Vfx::Stats& v = vfx_.stats();
        out.effects = v.instances;
        out.systems = v.systems;
        out.particles = v.particles;
        out.lights = v.lights;
        out.parked = v.parked;
        out.reused = v.reused;
        out.budgetScale = v.budgetScale;
    }

private:
    Vfx vfx_;
    RGTexture depthCopy_, colorCopy_;  // this view's copies of the camera's targets (invalid: none)
};

int g_registered = 0;

}  // namespace

void registerVfxRendering() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.vfx";
    type.order = 20;
    type.create = [] { return std::unique_ptr<RendererExtension>(std::make_unique<VfxExtension>()); };
    type.collect = collect;
    type.tier = rhi::Tier::Compat;  // Position: Mesh binds the mesh's buffers there (no device addresses)
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterVfxRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.vfx");
}

}  // namespace me::render
