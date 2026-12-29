// The renderer extension "me.lightprobes": the baked volumes of a world, where their entities are shown, given to the
// renderer (SceneLighting::probes). It draws nothing itself: the renderer keeps the probes on the graphics card and every
// surface, the fog, water and particles ask them (me.render.universal, shaders/lib/me_probes.slang).
#include "LightProbeRendering.h"

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <future>
#include <map>
#include <numbers>

#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeFile.h"
#include "PlaceLight.h"
#include "ProbeField.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/SceneTypes.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::render {
namespace {

bool sameDay(const DistantLight& a, const DistantLight& b) {
    const auto near = [](Vec3 x, Vec3 y) {
        const float most = std::max({x.x, x.y, x.z, y.x, y.y, y.z});
        return std::max({std::abs(x.x - y.x), std::abs(x.y - y.y), std::abs(x.z - y.z)}) <= most * 0.02f;
    };
    return dot(a.toSun, b.toSun) > 0.99996f && near(a.up, b.up) && near(a.horizon, b.horizon) && near(a.down, b.down) && near(a.sun, b.sun);  // (half a degree)
}

// The boxes of prefabs with light of their own: a field leaves out what stands in them.
std::vector<lightbaking::BakeBox> prefabBoxes(const World& world) {
    std::vector<lightbaking::BakeBox> out;
    const ComponentId id = world.registry().idOf(kLightProbeVolumeName);
    if (id == kInvalidComponent) return out;
    for (const EntityId e : world.entitiesWith(id)) {
        const auto* v = static_cast<const LightProbeVolume*>(world.get(id, e));
        const auto* t = world.get<Transform>(e);
        if (!t || !v->data || v->scope != static_cast<uint32_t>(ProbeScope::Prefab)) continue;
        const Quat r = normalize(t->rotation);
        out.push_back({t->position + rotate(r, v->center), r, v->size * 0.5f});
    }
    return out;
}

// A prefab with a bake of its own among the probes of a field: its light is worked out for the place on a job, and again when
// the day went on, the probes around it changed or it was moved.
struct PlacedPrefab {
    std::shared_ptr<const ProbeGrid> of, shown;
    WorldPosition corner;
    Quat rotation;
    DistantLight day;
    std::vector<std::shared_ptr<const ProbeTile>> around;
    std::future<std::shared_ptr<const ProbeGrid>> job;
    std::chrono::steady_clock::time_point seen{};  // by the clock of Shown::seen
    std::chrono::steady_clock::time_point waits{};  // for its turn, since when; none: it does not
};
constexpr size_t kPrefabsAtOnce = 2;

std::vector<std::shared_ptr<const ProbeTile>> tilesNear(const std::vector<ProbeVolume>& field, const WorldPosition& center, float radius) {
    std::vector<std::shared_ptr<const ProbeTile>> out;
    for (const ProbeVolume& v : field) {
        const ProbeGrid& g = *v.grid;
        const float side = g.spacing * 3.0f * static_cast<float>(g.tileBricks);
        const Vec3 at = center - v.corner;
        const auto first = [&](float p) { return static_cast<int>(std::floor((p - radius) / side)); };
        const auto last = [&](float p, uint32_t count) { return std::min(static_cast<int>(std::floor((p + radius) / side)), static_cast<int>(count) - 1); };
        for (int z = std::max(first(at.z), 0); z <= last(at.z, g.tilesZ()); ++z)
            for (int y = std::max(first(at.y), 0); y <= last(at.y, g.tilesY()); ++y)
                for (int x = std::max(first(at.x), 0); x <= last(at.x, g.tilesX()); ++x)
                    if (const auto& tile = g.tiles[static_cast<size_t>(x) + g.tilesX() * (static_cast<size_t>(y) + size_t{g.tilesY()} * static_cast<size_t>(z))]) out.push_back(tile);
    }
    return out;
}

// The fields of the worlds a renderer shows. They have things on its graphics card, so they live as long as its extension.
class FieldExtension final : public RendererExtension {
public:
    struct Shown {
        std::unique_ptr<lightprobes::ProbeField> field;
        DistantLight day;
        bool known = false;  // `day` is what the renderer lights with; else what the lights of the world say
        std::chrono::steady_clock::time_point last{}, seen{};  // (seen: by clock_)
        std::map<EntityId, PlacedPrefab> prefabs;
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
        // How long something was not asked for counts the time of frames only: a game that stood still for a while (minimized, a map
        // being loaded) has not lost its light.
        clock_ += std::min<std::chrono::steady_clock::duration>(now - asked_, std::chrono::milliseconds(100));
        asked_ = now;
        std::erase_if(fields_, [&](const auto& f) { return clock_ - f.second.seen > std::chrono::seconds(3); });
        if (!wanted || failed_ || !device_) return;
        Shown& shown = fields_[&world];
        shown.seen = clock_;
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
        if (DistantLight now; renderer_->distantLight(now)) {
            shown.day = now;
            shown.known = true;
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
        s.without = prefabBoxes(world);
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
    std::chrono::steady_clock::time_point asked_ = std::chrono::steady_clock::now(), clock_{};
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

// The light of a prefab at its place, once it is there; until then the renderer gives it the open sky.
void lightAtItsPlace(FieldExtension::Shown& shown, EntityId e, const std::vector<ProbeVolume>& field, ProbeVolume& p) {
    PlacedPrefab& k = shown.prefabs[e];
    k.seen = shown.seen;
    if (k.job.valid() && k.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        if (auto lit = k.job.get()) k.shown = std::move(lit);
    const Vec3 half = p.grid->size() * 0.5f;
    const WorldPosition center = p.corner + rotate(p.rotation, half);
    const float radius = std::sqrt(lengthSq(half));
    std::vector<std::shared_ptr<const ProbeTile>> around = tilesNear(field, center, radius);
    if (around.empty()) {
        k.shown = nullptr;
        k.waits = {};  // (else those that wait shorter would let it go first for ever)
        return;
    }
    const bool moved = k.of != p.grid || lengthSq(p.corner - k.corner) > 0.01f || std::abs(p.rotation.x * k.rotation.x + p.rotation.y * k.rotation.y + p.rotation.z * k.rotation.z + p.rotation.w * k.rotation.w) < 0.9999f;
    if (!moved && k.shown && sameDay(k.day, shown.day) && around == k.around) {
        k.waits = {};
    } else if (!k.job.valid()) {
        // A few at once, the one that has waited longest first: a carriage that drives wants a new light in every frame, and would leave
        // none of the turns to a town that wants one because the day went on.
        const auto now = std::chrono::steady_clock::now();
        if (k.waits == std::chrono::steady_clock::time_point{}) k.waits = now;
        size_t running = 0, before = 0;
        for (const auto& [other, prefab] : shown.prefabs) {
            running += prefab.job.valid();
            before += &prefab != &k && !prefab.job.valid() && prefab.waits != std::chrono::steady_clock::time_point{} && prefab.waits < k.waits && shown.seen - prefab.seen < std::chrono::milliseconds(500);
        }
        if (running + before < kPrefabsAtOnce) {
            k.waits = {};
            if (k.of != p.grid) k.shown = nullptr;
            k.of = p.grid;
            k.corner = p.corner;
            k.rotation = p.rotation;
            k.day = shown.day;
            k.around = std::move(around);
            k.job = runAsync([p, field, day = shown.day, center, radius] {
                return lightprobes::lightPrefab(p, lightprobes::PlaceLight(field, day, center, radius, p.rotation));
            });
        }
    }
    if (k.shown) p.grid = k.shown;
}

FieldExtension::Shown* collectField(const World& world, SceneLighting& lighting) {
    if (!fieldOf(world)) return nullptr;
    // (this hook does not say which renderer asks: a world has a field in one of them)
    for (FieldExtension* e : FieldExtension::all())
        if (FieldExtension::Shown* s = e->shown(world)) {
            if (!s->known) s->day = distantLight(lighting);
            if (s->field) s->field->collect(lighting.probes);
            std::erase_if(s->prefabs, [&](const auto& p) { return !p.second.job.valid() && s->seen - p.second.seen > std::chrono::seconds(3); });
            return s;
        }
    return nullptr;
}

void collect(const World& world, const WorldHost* client, SceneLighting& lighting, std::shared_ptr<void>&) {
    struct Components {  // resolved once per registry, not every frame (me/world/ComponentRegistry.h)
        Components() = default;
        explicit Components(const ComponentRegistry& r) : volume(r, kLightProbeVolumeName), transform(r, kTransformName) {}
        ComponentHandle<LightProbeVolume> volume;
        ComponentHandle<Transform> transform;
    };
    FieldExtension::Shown* shown = collectField(world, lighting);
    const std::vector<ProbeVolume> field = shown ? lighting.probes : std::vector<ProbeVolume>();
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
        if (shown && !field.empty() && !p.grid->suns.empty() && v->scope == static_cast<uint32_t>(ProbeScope::Prefab)) lightAtItsPlace(*shown, e, field, p);
        lighting.probes.push_back(std::move(p));
        lighting.baked = true;
    }
}

int g_registered = 0;

}  // namespace

std::ptrdiff_t lightProbeFieldWaits(const World& world) {
    for (FieldExtension* e : FieldExtension::all())
        if (const FieldExtension::Shown* s = e->shown(world); s && s->field)
            if (const auto stats = s->field->stats(); stats.regions && stats.instances && stats.tiles + stats.missing) return static_cast<std::ptrdiff_t>(stats.missing + stats.stale + stats.baking);
    return -1;
}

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
