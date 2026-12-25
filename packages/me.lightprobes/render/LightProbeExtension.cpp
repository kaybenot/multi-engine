// The renderer extension "me.lightprobes": the baked volumes of a world, where their entities are shown, given to the
// renderer (SceneLighting::probes). It draws nothing itself: the renderer keeps the probes on the graphics card and every
// surface, the fog, water and particles ask them (me.render.universal, shaders/lib/me_probes.slang).
#include "LightProbeRendering.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <numbers>

#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeFile.h"
#include "ProbeField.h"
#include "me/core/Log.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneTypes.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

// The fields of the worlds a renderer shows. They have things on its graphics card, so they live as long as its extension.
class FieldExtension final : public RendererExtension {
public:
    struct Shown {
        std::unique_ptr<lightprobes::ProbeField> field;
        DistantLight day;
        std::chrono::steady_clock::time_point last{}, seen{};
    };
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string*) override {
        renderer_ = &renderer;
        device_ = in.device;
        shaders_ = in.shaderDirectory;
        all().push_back(this);
        return true;
    }
    void shutdown() override {
        fields_.clear();
        std::erase(all(), this);
    }
    ~FieldExtension() override { std::erase(all(), this); }

    static std::vector<FieldExtension*>& all() {
        static std::vector<FieldExtension*> v;
        return v;
    }
    static FieldExtension* of(const SceneRenderer& renderer) {
        for (FieldExtension* e : all())
            if (e->renderer_ == &renderer) return e;
        return nullptr;
    }

    void update(const World& world, const LightProbeField* wanted, const std::vector<ItemView>& views) {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(fields_, [&](const auto& f) { return now - f.second.seen > std::chrono::seconds(3); });
        if (!wanted || failed_ || !device_) return;
        Shown& shown = fields_[&world];
        shown.seen = now;
        if (!shown.field) {
            std::string error;
            shown.field = lightprobes::ProbeField::create(*device_, shaders_, &error);
            shown.last = now;
            if (!shown.field) {
                logWarn("light probes: no probes around the camera: {}", error);
                failed_ = true;
                return;
            }
        }
        lightprobes::ProbeFieldSettings s;
        s.spacing = wanted->spacing;
        s.range = wanted->range;
        s.height = wanted->height;
        s.reach = wanted->reach;
        s.skyOnly = wanted->quality == static_cast<uint32_t>(ProbeFieldQuality::Sky) ||
                    (wanted->quality == static_cast<uint32_t>(ProbeFieldQuality::Auto) && shown.field->method() == raytracing::RayMethod::Tree);
        s.samples = wanted->samples;
        s.bounces = wanted->bounces;
        s.suns = wanted->suns;
        s.gpuMs = wanted->gpuTime;
        s.intensity = wanted->intensity;
        s.priority = wanted->priority;
        std::vector<WorldPosition> cameras;
        for (const ItemView& v : views) cameras.push_back(v.position);
        shown.field->update(world, cameras, s, shown.day, std::min(std::chrono::duration<float>(now - shown.last).count(), 1.0f));
        shown.last = now;
    }
    Shown* shown(const World& world) {
        const auto it = fields_.find(&world);
        return it == fields_.end() ? nullptr : &it->second;
    }

private:
    const SceneRenderer* renderer_ = nullptr;
    rhi::Device* device_ = nullptr;
    std::string shaders_;
    std::map<const World*, Shown> fields_;
    bool failed_ = false;
};

const LightProbeField* fieldOf(const World& world) {
    const ComponentId id = world.registry().idOf(kLightProbeFieldName);
    if (id == kInvalidComponent || world.entitiesWith(id).empty()) return nullptr;
    return static_cast<const LightProbeField*>(world.get(id, world.entitiesWith(id).front()));
}

DistantLight distantLight(const SceneLighting& l) {
    constexpr float kPi = std::numbers::pi_v<float>;
    DistantLight d;
    const float sky = l.ambientIntensity / kPi;
    d.up = Vec3{l.ambientSky[0], l.ambientSky[1], l.ambientSky[2]} * sky;
    d.horizon = Vec3{l.ambientEquator[0], l.ambientEquator[1], l.ambientEquator[2]} * sky;
    d.down = Vec3{l.ambientGround[0], l.ambientGround[1], l.ambientGround[2]} * sky;
    d.toSun = normalize(l.sunDirection);
    d.sun = Vec3{l.sunColor[0], l.sunColor[1], l.sunColor[2]} * (l.sunIntensity / kPi);
    return d;
}

void items(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>&) {
    if (FieldExtension* e = FieldExtension::of(renderer)) e->update(world, fieldOf(world), views);
}

void collectField(const World& world, SceneLighting& lighting) {
    if (!fieldOf(world)) return;
    // (this hook does not say which renderer asks: a world has a field in one of them)
    for (FieldExtension* e : FieldExtension::all())
        if (FieldExtension::Shown* s = e->shown(world)) {
            s->day = distantLight(lighting);
            if (s->field) s->field->collect(lighting.probes);
            return;
        }
}

void collect(const World& world, const WorldHost* client, SceneLighting& lighting, std::shared_ptr<void>&) {
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : volume(r, kLightProbeVolumeName), transform(r, kTransformName) {}
        ComponentHandle<LightProbeVolume> volume;
        ComponentHandle<Transform> transform;
    };
    collectField(world, lighting);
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
    type.create = [] { return std::make_unique<FieldExtension>(); };
    type.collect = collect;
    type.items = items;
    type.tier = rhi::Tier::Compat;
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterLightProbeRendering() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.lightprobes");
    lightprobes::unregisterProbeLoader();
}

}  // namespace me::render
