#include "me/softbody/SoftBodySystem.h"

#include <algorithm>
#include <cmath>
#include <mutex>

#include <nlohmann/json.hpp>

#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/core/Profiler.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/SoftBodies.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/runtime/WorldHost.h"
#include "me/world/Builtins.h"

namespace me {

namespace {

struct Components {  // resolved once per registry (me/world/ComponentRegistry.h)
    Components() = default;
    explicit Components(const ComponentRegistry& r)
        : soft(r, kSoftBodyName), wind(r, kWindName), transform(r, kTransformName), model(r, kModelName), attachment(r, kAttachmentName) {}
    ComponentHandle<SoftBody> soft;
    ComponentHandle<Wind> wind;
    ComponentHandle<Transform> transform;
    ComponentHandle<Model> model;
    ComponentHandle<Attachment> attachment;
};
const Components& componentsOf(const World& world) { return resolvedComponents<Components>(world.registry()); }

template <class T>
const T* read(const World& world, const ComponentHandle<T>& c, EntityId e) {
    return c ? static_cast<const T*>(world.get(c.id, e)) : nullptr;
}

// (a server runs its maps on several threads, and starts and stops them while others run)
struct Systems {
    std::mutex mutex;
    std::unordered_map<const World*, SoftBodySystem*> all;
};
Systems& systems() {
    static Systems s;
    return s;
}

// The entity's placement as the bone of what only follows the entity.
constexpr float kIdentityBone[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

// Noise for gusts: smooth, between -1 and 1, the same on every machine.
float hashNoise(int32_t x, int32_t y, int32_t z) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFF) / 8388607.5f - 1.0f;
}
float smoothNoise(Vec3 p) {
    const float fx = std::floor(p.x), fy = std::floor(p.y), fz = std::floor(p.z);
    const auto x = static_cast<int32_t>(fx), y = static_cast<int32_t>(fy), z = static_cast<int32_t>(fz);
    const auto ease = [](float t) { return t * t * (3.0f - 2.0f * t); };
    const float u = ease(p.x - fx), v = ease(p.y - fy), w = ease(p.z - fz);
    float sum = 0.0f;
    for (int i = 0; i < 8; ++i)
        sum += hashNoise(x + (i & 1), y + (i >> 1 & 1), z + (i >> 2)) * ((i & 1) ? u : 1 - u) * ((i >> 1 & 1) ? v : 1 - v) * ((i >> 2) ? w : 1 - w);
    return sum;
}

// (relative to the length: a unit quaternion of floats is often a little shorter than 1)
bool sameTransform(const Transform& a, const Transform& b) {
    return distanceSq(a.position, b.position) < 1e-10f && std::abs(dot(a.rotation, b.rotation)) > 0.999999f * std::sqrt(dot(a.rotation, a.rotation) * dot(b.rotation, b.rotation)) && distanceSq(a.scale, b.scale) < 1e-10f;
}

// Meshes made by the engine have no version of their own.
std::shared_ptr<const MeshData> builtinModel(uint64_t id) {
    static std::mutex mutex;  // (maps on several threads)
    static std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> made;
    std::lock_guard lock(mutex);
    if (const auto it = made.find(id); it != made.end()) return it->second;
    auto mesh = std::make_shared<MeshData>();
    std::shared_ptr<const MeshData> result = builtinMesh(id, *mesh) ? mesh : nullptr;
    made.emplace(id, result);
    return result;
}

}  // namespace

// ------------------------------------------------------------------ settings

void SoftBodySettings::read(const nlohmann::json& j) {
    const auto number = [&](const char* key, auto& value) {
        if (const auto it = j.find(key); it != j.end() && it->is_number()) value = it->get<std::remove_reference_t<decltype(value)>>();
    };
    number("simulationRate", simulationRate);
    number("maxStepsPerFrame", maxStepsPerFrame);
    number("followRate", followRate);
    if (!(simulationRate >= 1.0f)) simulationRate = 1.0f;
    maxStepsPerFrame = std::max(maxStepsPerFrame, 1u);
    if (!(followRate >= 0.0f)) followRate = 0.0f;
}
nlohmann::json SoftBodySettings::write() const {
    return {{"simulationRate", simulationRate}, {"maxStepsPerFrame", maxStepsPerFrame}, {"followRate", followRate}};
}

// ------------------------------------------------------------------ air

Vec3 windAt(const World& world, const WorldPosition& position, double time) {
    const Components& c = componentsOf(world);
    Vec3 sum{};
    if (!c.wind || !c.transform) return sum;
    for (EntityId e : world.entitiesWith(c.wind.id)) {
        const Wind& w = *read(world, c.wind, e);
        const Transform* t = read(world, c.transform, e);
        if (!t || w.speed == 0.0f) continue;
        float strength = 1.0f;
        if (w.radius > 0.0f) {
            const float d = std::sqrt(distanceSq(t->position, position)) / w.radius;
            if (d >= 1.0f) continue;
            strength = 1.0f - d * d;
        }
        const Vec3 forward = forwardOf(t->rotation);
        // gusts travel with the wind: the noise is carried past the point. (Time wraps after hours, before a float loses the steps between frames.)
        const float size = std::max(w.gustSize, 0.01f), carried = static_cast<float>(std::fmod(time * w.speed / size, 65536.0));
        const Vec3 at = static_cast<Vec3>(position) * (1.0f / size) - forward * carried;
        const float gust = w.turbulence != 0.0f ? smoothNoise(at) + 0.5f * smoothNoise(at * 2.7f) : 0.0f;
        const Vec3 aside = w.turbulence != 0.0f ? Vec3{smoothNoise(at + Vec3{37.2f, 0, 0}), smoothNoise(at + Vec3{0, 71.9f, 0}), smoothNoise(at + Vec3{0, 0, 13.7f})} : Vec3{};
        sum = sum + (forward * std::max(1.0f + w.turbulence * gust, 0.0f) + aside * (0.35f * w.turbulence)) * (w.speed * strength);
    }
    return sum;
}

void applyAir(const SoftBodyShape& shape, const std::vector<WorldPosition>& positions, const std::vector<Vec3>& velocities, const std::vector<float>& masses, float ropeRadius, bool closed, float drag,
              const std::function<Vec3(const WorldPosition&)>& wind, float dt, std::vector<Vec3>& out) {
    const size_t n = shape.particles.size();
    out.assign(n, Vec3{});
    if (positions.size() != n || velocities.size() != n || masses.size() != n || !(drag > 0.0f) || n == 0) return;
    constexpr float kHalfAirDensity = 0.6f;  // kg/m³
    // the pressure on a surface across the flow; never more than makes it move with the air (a light sheet in a storm)
    const auto pushed = [&](float speed, float area, float carried) {
        const float dv = kHalfAirDensity * drag * area * speed * speed * dt / carried;
        return std::min(dv, speed);
    };
    for (size_t i = 0; i + 2 < shape.triangles.size(); i += 3) {
        const uint32_t *t = &shape.triangles[i];
        const WorldPosition& a = positions[t[0]];
        const Vec3 ab = positions[t[1]] - a, ac = positions[t[2]] - a;
        const Vec3 normal = cross(ab, ac);
        const float twice = std::sqrt(lengthSq(normal));
        if (twice < 1e-12f) continue;
        const Vec3 facing = normal * (1.0f / twice);
        const Vec3 flow = wind(a + (ab + ac) * (1.0f / 3.0f)) - (velocities[t[0]] + velocities[t[1]] + velocities[t[2]]) * (1.0f / 3.0f);
        const float across = dot(flow, facing);
        if (closed && across > 0.0f) continue;  // the lee side
        for (int k = 0; k < 3; ++k)
            if (masses[t[k]] > 0.0f)
                out[t[k]] = out[t[k]] + facing * ((across < 0.0f ? -1.0f : 1.0f) * pushed(std::abs(across), 0.5f * twice / 3.0f, masses[t[k]]));
    }
    for (size_t i = 0; i + 1 < shape.lines.size(); i += 2) {
        const uint32_t from = shape.lines[i], to = shape.lines[i + 1];
        const Vec3 way = positions[to] - positions[from];
        const float length = std::sqrt(lengthSq(way));
        if (length < 1e-6f) continue;
        const Vec3 along = way * (1.0f / length);
        Vec3 flow = wind(positions[from] + way * 0.5f) - (velocities[from] + velocities[to]) * 0.5f;
        flow = flow - along * dot(flow, along);
        const float speed = std::sqrt(lengthSq(flow));
        if (speed < 1e-6f) continue;
        for (const uint32_t end : {from, to})
            if (masses[end] > 0.0f) out[end] = out[end] + flow * (pushed(speed, length * 2.0f * ropeRadius * 0.5f, masses[end]) / speed);
    }
    // the sum of several triangles may not make a particle faster than the air either
    for (size_t i = 0; i < n; ++i) {
        const float dv2 = lengthSq(out[i]);
        if (dv2 < 1e-12f) continue;
        const Vec3 way = out[i] * (1.0f / std::sqrt(dv2));
        const float most = std::abs(dot(wind(positions[i]) - velocities[i], way));
        if (dv2 > most * most) out[i] = way * most;
    }
}

// ------------------------------------------------------------------ the system

SoftBodySystem::SoftBodySystem(WorldHost& host, const SoftBodySettings& settings) : host_(host), settings_(settings) {
    Systems& s = systems();
    std::lock_guard lock(s.mutex);
    s.all[&host_.hostWorld()] = this;
}
SoftBodySystem::~SoftBodySystem() {
    if (SoftBodies* soft = bodies_.empty() ? nullptr : simulation())
        for (const auto& [e, body] : bodies_) soft->remove(e);
    Systems& s = systems();
    std::lock_guard lock(s.mutex);
    if (const auto it = s.all.find(&host_.hostWorld()); it != s.all.end() && it->second == this) s.all.erase(it);
}
SoftBodySystem* SoftBodySystem::forWorld(const World& world) {
    Systems& s = systems();
    std::lock_guard lock(s.mutex);
    const auto it = s.all.find(&world);
    return it != s.all.end() ? it->second : nullptr;
}

SystemPhase SoftBodySystem::phase() const { return host_.hostIsServer() ? SystemPhase::PrePhysics : SystemPhase::PreRender; }

SoftBodies* SoftBodySystem::simulation() const {
    auto* physics = dynamic_cast<JoltPhysicsWorld*>(host_.hostPhysics());
    return physics ? &physics->softBodies() : nullptr;
}

void SoftBodySystem::update(World& world, float dt) {
    ME_PROFILE_SCOPE("Soft bodies");
    if (host_.hostIsServer()) updateServer(world, dt);
    else updateClient(world, dt);
}

void SoftBodySystem::describe(nlohmann::json& out) const {
    if (bodies_.empty()) return;
    size_t particles = 0;
    for (const auto& [e, b] : bodies_) particles += b.model && b.model->shape ? b.model->shape->particles.size() : 0;
    out["softBodies"] = {{"title", "Soft bodies"}, {"values", {{"bodies", bodies_.size()}, {"particles", particles}}}};
}

// The files a soft body is made of, and a number that changes with them. False: not there (yet).
bool SoftBodySystem::ready(const World& world, EntityId e, const SoftBody& c, uint64_t& meshId, Body& b, uint64_t& key) const {
    const Components& ids = componentsOf(world);
    meshId = 0;
    std::shared_ptr<const MeshData> mesh;
    std::shared_ptr<const CollisionMesh> collision;
    std::shared_ptr<const SoftBodyPaint> paint = softBodyPaint(c.paint);
    if (static_cast<SoftBodyForm>(c.form) == SoftBodyForm::Model) {
        const Model* model = read(world, ids.model, e);
        meshId = model ? model->mesh : 0;
        if (meshId == 0) return false;
        mesh = builtinModel(meshId);
        if (!mesh && !host_.hostIsServer()) {
            registerRenderingAssetLoaders();
            mesh = AssetManager::instance().load<MeshData>(meshId).get();
            if (!mesh) return false;
        } else if (!mesh) {
            registerSoftBodyAssetLoaders();
            collision = AssetManager::instance().get<CollisionMesh>(meshId);
            if (!collision) return false;
        }
    }
    const void* source = mesh ? static_cast<const void*>(mesh.get()) : collision.get();
    key = softBodyShapeKey(c, meshId, reinterpret_cast<uintptr_t>(source), reinterpret_cast<uintptr_t>(paint.get()));
    b.mesh = std::move(mesh);
    b.collision = collision;
    b.paint = std::move(paint);
    return true;
}

// Makes or changes the simulated body to match the component. False: there is none.
bool SoftBodySystem::refresh(World& world, EntityId e, const SoftBody& c, Body& b, const Transform& at, const Transform* attached) {
    SoftBodies* soft = simulation();
    Body files;
    uint64_t mesh = 0, key = 0;
    if (!soft || !ready(world, e, c, mesh, files, key)) return b.model && b.model->shape && soft && soft->has(e);  // (a file being read again: as it was)
    if (key != b.key || !b.model) {
        std::weak_ptr<const SoftBodyModel>& shared = models_[key];
        std::shared_ptr<const SoftBodyModel> model = shared.lock();
        if (!model) {
            const auto* collision = static_cast<const CollisionMesh*>(files.collision.get());
            // the server poses no bones: what it simulates follows the entity
            const bool useSkin = static_cast<SoftBodySimulate>(c.simulate) == SoftBodySimulate::Clients;
            model = std::make_shared<SoftBodyModel>(
                makeSoftBodyModel(c, files.mesh, collision ? &collision->vertices : nullptr, collision ? &collision->indices : nullptr, files.paint.get(), useSkin));
            shared = model;
            std::erase_if(models_, [](const auto& entry) { return entry.second.expired(); });
        }
        // one with the same particles (another pin) goes on from where it is
        b.placed = b.placed && b.model && b.model->shape && model->shape && b.model->shape->particles.size() == model->shape->particles.size();
        b.model = std::move(model);
        b.key = key;
        b.vertices.clear();
        b.resting = false;
    }
    b.mesh = std::move(files.mesh);
    b.collision = std::move(files.collision);
    b.paint = std::move(files.paint);
    if (!b.model->shape) {
        soft->remove(e);
        return false;
    }

    SoftBodyDesc desc;
    desc.shape = b.model->shape;
    desc.scale = at.scale;
    desc.tuning = softBodyTuning(c, b.model->closed);
    if (b.model->closed && !b.model->followsEntity) desc.tuning.firmness = c.firmness, desc.tuning.wobble = std::max(c.wobble, 0.0f);
    desc.held = b.model->held;
    if (!host_.hostIsServer()) {  // who wears it: what it is attached to, all the way up
        const Components& ids = componentsOf(world);
        EntityId top = e;
        for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
            const Attachment* a = read(world, ids.attachment, top);
            if (!a || a->parent == kInvalidEntity || !world.alive(a->parent)) break;
            top = a->parent;
        }
        desc.wearer = top;
    }
    if (!b.placed) soft->remove(e);
    if (!soft->put(e, desc, at.position, at.rotation)) return false;
    if (!b.placed) {
        soft->place(e, softBodyStart(c, *b.model, at, attached));
        b.placed = true;
        b.at = at;
        b.attached = attached != nullptr;
        if (attached) b.attachedAt = *attached;
        b.written = at;
        b.previous.clear();
        b.current.clear();
        b.resting = false;
    }
    return true;
}

// Its holder jumped (a teleport, a respawn): it comes along, it is not dragged through the map. One that nothing holds
// goes wherever its Transform is put.
void SoftBodySystem::bring(SoftBodies& soft, EntityId e, const SoftBody& c, Body& b, const Transform& at, const Transform* attached) {
    if (!b.placed || !b.model || !b.model->shape) return;
    const bool loose = !b.model->followsEntity && !b.model->attached;
    if (loose && static_cast<SoftBodySimulate>(c.simulate) == SoftBodySimulate::Server) return;  // (its Transform follows it)
    const float far = c.teleportDistance;
    const auto jumped = [&](const WorldPosition& to, const WorldPosition& from) { return far > 0.0f && distanceSq(to, from) > far * far; };
    if (attached && b.model->attached && jumped(attached->position, b.attachedAt.position)) {
        b.placed = false;  // from the start
        return;
    }
    if (loose ? sameTransform(at, b.at) : !b.model->followsEntity || !jumped(at.position, b.at.position)) return;
    if (!soft.positions(e, positions_)) return;
    for (WorldPosition& p : positions_) p = fromEntitySpace(at, toEntitySpace(b.at, p));
    soft.place(e, positions_);
    b.at = at;
    b.resting = false;
}

void SoftBodySystem::act(World& world, SoftBodies& soft, EntityId e, const SoftBody& c, const Body& b, float dt) {
    if (!(c.airDrag > 0.0f) || !soft.positions(e, positions_)) return;
    const Components& ids = componentsOf(world);
    const bool blows = ids.wind && !world.entitiesWith(ids.wind.id).empty();
    if (!blows && soft.sleeping(e)) return;
    soft.velocities(e, velocities_);
    soft.masses(e, masses_);
    // gusts are larger than a triangle: the wind at a few places, not at every one
    WorldPosition min, max;
    soft.bounds(e, min, max);
    Vec3 corners[8];
    const Vec3 extent = max - min, size{std::max(extent.x, 1e-3f), std::max(extent.y, 1e-3f), std::max(extent.z, 1e-3f)};
    if (blows)
        for (int i = 0; i < 8; ++i) corners[i] = windAt(world, min + Vec3{i & 1 ? extent.x : 0.0f, i & 2 ? extent.y : 0.0f, i & 4 ? extent.z : 0.0f}, host_.hostTime());
    const auto at = [&](const WorldPosition& place) {
        if (!blows) return Vec3{};
        const Vec3 p = place - min;
        const float x = std::clamp(p.x / size.x, 0.0f, 1.0f), y = std::clamp(p.y / size.y, 0.0f, 1.0f), z = std::clamp(p.z / size.z, 0.0f, 1.0f);
        const auto alongX = [&](int i) { return lerp(corners[i], corners[i + 1], x); };
        return lerp(lerp(alongX(0), alongX(2), y), lerp(alongX(4), alongX(6), y), z);
    };
    applyAir(*b.model->shape, positions_, velocities_, masses_, c.radius, b.model->closed, c.airDrag, at, dt, blow_);
    soft.addVelocities(e, blow_);
}

// What cloth lies on when somebody wears it: capsules along the bones they are drawn with, not their collider.
void SoftBodySystem::wearer(const World& world, EntityId e, SoftBodies& soft) const {
    const Components& ids = componentsOf(world);
    EntityId top = e;
    for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
        const Attachment* a = read(world, ids.attachment, top);
        if (!a || a->parent == kInvalidEntity || !world.alive(a->parent)) break;
        top = a->parent;
    }
    static thread_local std::vector<PosedCapsule> posed;
    static thread_local std::vector<SoftBodyCapsule> capsules;
    capsules.clear();
    posed.clear();
    const SkinPoseSource* source = skinPoseSource();
    if (source && source->capsules(world, top, posed))
        for (const PosedCapsule& p : posed) capsules.push_back({p.a, p.b, p.radius});
    soft.setWearerCapsules(e, capsules);
}

void SoftBodySystem::updateClient(World& world, float dt) {
    const Components& ids = componentsOf(world);
    SoftBodies* soft = nullptr;
    if (!ids.soft || !ids.transform || (world.entitiesWith(ids.soft.id).empty() && bodies_.empty()) || !(soft = simulation())) return;
    ++frame_;
    const float step = 1.0f / settings_.simulationRate;
    if (!host_.hostPaused()) left_ += dt;
    auto steps = static_cast<uint32_t>(std::min(left_ / step, 1e6f));
    left_ -= static_cast<float>(steps) * step;
    steps = std::min(steps, settings_.maxStepsPerFrame);

    struct Moving {
        EntityId e;
        const SoftBody* c;
        Body* body;
        Transform at, attached;
        const Transform* holder = nullptr;
        SkinPose pose;
        bool posed = false;
    };
    static thread_local std::vector<Moving> moving;
    moving.clear();
    moving.reserve(world.entitiesWith(ids.soft.id).size());
    for (EntityId e : world.entitiesWith(ids.soft.id)) {
        Moving m;
        m.e = e;
        m.c = read(world, ids.soft, e);
        if (!host_.hostTransform(e, m.at)) continue;
        const bool attached = m.c->attached != kInvalidEntity && host_.hostTransform(m.c->attached, m.attached);
        Body& b = bodies_[e];
        b.seen = frame_;
        m.body = &b;
        if (b.attached != attached) b.attached = attached, b.attachedAt = m.attached;
        bring(*soft, e, *m.c, b, m.at, attached ? &m.attached : nullptr);
        if (!refresh(world, e, *m.c, b, m.at, attached ? &m.attached : nullptr)) continue;
        moving.push_back(m);
    }
    for (Moving& m : moving) {
        if (m.c->attached != kInvalidEntity && m.body->attached) m.holder = &m.attached;
        const SkinPoseSource* source = skinPoseSource();
        m.posed = m.body->model->shape->boneCount > 1 && source && source->pose(world, m.e, m.pose) && m.pose.boneCount >= m.body->model->shape->boneCount;
        if (steps > 0) wearer(world, m.e, *soft);
    }

    for (uint32_t s = 0; s < steps; ++s) {
        const float share = static_cast<float>(s + 1) / static_cast<float>(steps);
        for (Moving& m : moving) {
            Body& b = *m.body;
            Transform at = m.at;  // on its way from the last frame to this one
            at.position = lerp(b.at.position, m.at.position, share);
            at.rotation = slerp(b.at.rotation, m.at.rotation, share);
            Transform holder = m.attached;
            if (m.holder) {
                holder.position = lerp(b.attachedAt.position, m.attached.position, share);
                holder.rotation = slerp(b.attachedAt.rotation, m.attached.rotation, share);
            }
            if (!b.model->held.empty()) {
                softBodyTargets(*m.c, *b.model, at, m.holder ? &holder : nullptr, targets_);
                if (m.c->attached == kInvalidEntity || m.holder) soft->hold(m.e, targets_, step);
            }
            const SoftBodyShape& shape = *b.model->shape;
            if (shape.skinned()) {
                if (m.posed) soft->pose(m.e, {m.pose.matrices, size_t{m.pose.boneCount} * 12}, at.position, at.rotation, false);
                else if (shape.boneCount == 1) soft->pose(m.e, kIdentityBone, at.position, at.rotation, false);
                else {  // at rest: nothing poses it
                    static thread_local std::vector<float> rest;
                    rest.clear();
                    for (uint32_t bone = 0; bone < shape.boneCount; ++bone) rest.insert(rest.end(), std::begin(kIdentityBone), std::end(kIdentityBone));
                    soft->pose(m.e, rest, at.position, at.rotation, false);
                }
            }
            if (static_cast<SoftBodySimulate>(m.c->simulate) == SoftBodySimulate::Server && !b.model->followsEntity && !b.model->attached)
                soft->moveTowards(m.e, at.position, at.rotation, 1.0f - std::exp(-settings_.followRate * step));
            act(world, *soft, m.e, *m.c, b, step);
        }
        soft->step(step);
        for (Moving& m : moving) {
            Body& b = *m.body;
            if (soft->sleeping(m.e) && !b.current.empty()) {
                b.previous = b.current;
                continue;
            }
            soft->positions(m.e, positions_);
            Transform at = m.at;
            at.position = lerp(b.at.position, m.at.position, share);
            at.rotation = slerp(b.at.rotation, m.at.rotation, share);
            std::swap(b.previous, b.current);
            b.current.resize(positions_.size());
            for (size_t i = 0; i < positions_.size(); ++i) b.current[i] = toEntitySpace(at, positions_[i]);
            if (b.previous.size() != b.current.size()) b.previous = b.current;
        }
    }

    for (Moving& m : moving) {
        Body& b = *m.body;
        if (b.current.empty() && soft->positions(m.e, positions_)) {  // the first frame, before a step
            b.current.clear();
            for (const WorldPosition& p : positions_) b.current.push_back(toEntitySpace(m.at, p));
            b.previous = b.current;
        }
        const bool still = sameTransform(b.at, m.at);
        if (steps > 0) b.at = m.at;  // (a frame without a step leaves alone where the next one starts)
        if (steps > 0 && m.holder) b.attachedAt = m.attached;
        const bool resting = still && !m.posed && soft->sleeping(m.e) &&
                             std::equal(b.previous.begin(), b.previous.end(), b.current.begin(), b.current.end(), [](Vec3 p, Vec3 q) { return distanceSq(p, q) == 0.0f; });
        if (resting && b.resting && !b.vertices.empty()) continue;
        b.resting = resting;
        draw(world, m.e, *m.c, b, std::clamp(left_ / step, 0.0f, 1.0f));
    }

    for (auto it = bodies_.begin(); it != bodies_.end();) {
        if (it->second.seen == frame_) {
            ++it;
            continue;
        }
        soft->remove(it->first);
        it = bodies_.erase(it);
    }
}

// The vertices of this frame, between the last two steps. In the entity's space, so that what is held stays exactly where
// its holder is drawn.
void SoftBodySystem::draw(const World& world, EntityId e, const SoftBody& c, Body& b, float share) {
    local_.resize(b.current.size());
    for (size_t i = 0; i < local_.size(); ++i) local_[i] = lerp(b.previous[i], b.current[i], share);
    SkinPose pose;
    const SkinPoseSource* source = b.model->source && b.model->source->skinned() ? skinPoseSource() : nullptr;
    const bool posed = source && source->pose(world, e, pose);
    softBodyVertices(c, *b.model, local_, posed ? pose.matrices : nullptr, posed ? pose.boneCount : 0, b.vertices, b.boundsMin, b.boundsMax);
}

void SoftBodySystem::updateServer(World& world, float dt) {
    const Components& ids = componentsOf(world);
    if (!ids.soft || !ids.transform || (world.entitiesWith(ids.soft.id).empty() && bodies_.empty())) return;
    ++frame_;
    SoftBodies* soft = nullptr;
    for (EntityId e : world.entitiesWith(ids.soft.id)) {
        const SoftBody& c = *read(world, ids.soft, e);
        if (static_cast<SoftBodySimulate>(c.simulate) != SoftBodySimulate::Server) continue;
        if (!soft && !(soft = simulation())) return;
        auto* t = static_cast<Transform*>(world.get(ids.transform.id, e));
        if (!t) continue;
        const Transform* holder = c.attached != kInvalidEntity ? read(world, ids.transform, c.attached) : nullptr;
        Body& b = bodies_[e];
        b.seen = frame_;
        bring(*soft, e, c, b, *t, holder);
        if (!refresh(world, e, c, b, *t, holder)) continue;
        b.at = *t;
        if (holder) b.attachedAt = *holder;
        if (!b.model->held.empty()) {
            softBodyTargets(c, *b.model, *t, holder, targets_);
            if (c.attached == kInvalidEntity || holder) soft->hold(e, targets_, dt);
        }
        if (b.model->shape->skinned()) soft->pose(e, kIdentityBone, t->position, t->rotation, false);
        if (!b.model->followsEntity && !b.model->attached) {
            if (!sameTransform(*t, b.written)) soft->moveTowards(e, t->position, t->rotation, 1.0f);  // the game put it somewhere
            WorldPosition position;
            Quat rotation;
            if (soft->placement(e, position, rotation) && (distanceSq(position, t->position) > 1e-8f || std::abs(dot(rotation, t->rotation)) < 0.999999f)) {
                t->position = position;
                t->rotation = rotation;
            }
            b.written = *t;
        }
        act(world, *soft, e, c, b, dt);
    }
    if (!soft && !bodies_.empty()) soft = simulation();
    for (auto it = bodies_.begin(); it != bodies_.end();) {
        if (it->second.seen == frame_) {
            ++it;
            continue;
        }
        if (soft) soft->remove(it->first);
        it = bodies_.erase(it);
    }
}

bool SoftBodySystem::deformed(EntityId e, DeformedMesh& out) const {
    const auto it = bodies_.find(e);
    if (it == bodies_.end() || !it->second.model || it->second.vertices.empty()) return false;
    const Body& b = it->second;
    out.mesh = b.model->mesh;
    out.vertices = b.vertices.data();
    out.vertexCount = static_cast<uint32_t>(b.vertices.size());
    out.boundsMin = b.boundsMin;
    out.boundsMax = b.boundsMax;
    return true;
}

void SoftBodySystem::addImpulse(EntityId e, Vec3 impulse) {
    if (SoftBodies* soft = simulation(); soft && soft->has(e)) soft->addImpulse(e, impulse);
}

void SoftBodySystem::push(const WorldPosition& center, float radius, float speed) {
    SoftBodies* soft = simulation();
    if (!soft || !(radius > 0.0f)) return;
    for (const auto& [e, b] : bodies_) {
        WorldPosition min, max;
        if (!soft->bounds(e, min, max)) continue;
        const Vec3 low = min - center, high = max - center;  // (from the push)
        const Vec3 nearest{std::clamp(0.0f, low.x, high.x), std::clamp(0.0f, low.y, high.y), std::clamp(0.0f, low.z, high.z)};
        if (lengthSq(nearest) > radius * radius || !soft->positions(e, positions_)) continue;
        blow_.assign(positions_.size(), Vec3{});
        for (size_t i = 0; i < positions_.size(); ++i) {
            const Vec3 way = positions_[i] - center;
            const float d = std::sqrt(lengthSq(way));
            if (d >= radius) continue;
            blow_[i] = (d > 1e-5f ? way * (1.0f / d) : Vec3{0, 1, 0}) * (speed * (1.0f - d / radius));
        }
        soft->addVelocities(e, blow_);
    }
}

const std::vector<WorldPosition>& SoftBodySystem::particles(EntityId e) {
    SoftBodies* soft = bodies_.count(e) ? simulation() : nullptr;
    if (!soft || !soft->positions(e, positions_)) positions_.clear();
    return positions_;
}

// ------------------------------------------------------------------ the editor's scene

bool SoftBodyPreview::deformed(const World& world, EntityId e, DeformedMesh& out) {
    const Components& ids = componentsOf(world);
    const SoftBody* c = read(world, ids.soft, e);
    // (a Model at rest is drawn as it is stored)
    if (!c || static_cast<SoftBodyForm>(c->form) == SoftBodyForm::Model) return false;
    const Transform* t = read(world, ids.transform, e);
    if (!t) return false;
    if (world_ != &world) {
        entries_.clear();
        world_ = &world;
    }
    const Transform* holder = c->attached != kInvalidEntity ? read(world, ids.transform, c->attached) : nullptr;
    const auto bytes = [](const auto& v) { return fnv1a64(std::string_view(reinterpret_cast<const char*>(&v), sizeof(v))); };
    uint64_t key = hashCombine(softBodyShapeKey(*c, 0, 0, 0), bytes(c->radius));
    key = hashCombine(hashCombine(key, bytes(c->attachedOffset)), holder ? hashCombine(bytes(*holder), bytes(*t)) : 0);
    if (entries_.size() > world.entitiesWith(ids.soft.id).size() * 2 + 16) entries_.clear();  // (deleted ones)
    Entry& entry = entries_[e];
    if (entry.key != key || entry.vertices.empty()) {
        entry.key = key;
        entry.vertices.clear();
        const SoftBodyModel model = makeSoftBodyModel(*c, nullptr, nullptr, nullptr, nullptr, false);
        if (!model.shape) return false;
        std::vector<Vec3> particles;
        for (const WorldPosition& p : softBodyStart(*c, model, *t, holder)) particles.push_back(toEntitySpace(*t, p));
        softBodyVertices(*c, model, particles, nullptr, 0, entry.vertices, entry.mesh.boundsMin, entry.mesh.boundsMax);
        entry.mesh.mesh = model.mesh;
    }
    entry.mesh.vertices = entry.vertices.data();
    entry.mesh.vertexCount = static_cast<uint32_t>(entry.vertices.size());
    out = entry.mesh;
    return !entry.vertices.empty();
}

}  // namespace me
