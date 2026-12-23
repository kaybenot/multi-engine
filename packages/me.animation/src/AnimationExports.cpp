// The C functions the package's C# assembly (MultiEngine.Animation) calls with
// [DllImport("me.animation")].
#include <cstring>
#include <string_view>
#include <vector>

#include "me/animation/AnimationSystem.h"
#include "me/core/Export.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;
using namespace me::anim;

namespace {
Quat entityRotation(const Transform& t) { return normalize(t.rotation); }
}  // namespace

// host: ClientHost* (isServer == 0) or MapInstance* (a server world). out7 = world position xyz, world rotation
// xyzw. 1 = found. A client answers with the pose it shows; the server poses the bones on demand (what plays now).
extern "C" ME_EXPORT int32_t meAnimationBone(void* host, int32_t isServer, uint32_t entity, const char* boneUtf8, float* out7) {
    if (!host || !boneUtf8) return 0;
    if (isServer) {
        AnimationServerSystem* s = static_cast<MapInstance*>(host)->findSystem<AnimationServerSystem>();
        static thread_local std::vector<Mat34> model;
        Transform t;
        if (!s || !s->bonePose(entity, 0, model, t)) return 0;
        const ComponentId id = static_cast<MapInstance*>(host)->world().registry().idOf(kModelName);
        const auto* m = id != kInvalidComponent ? static_cast<const Model*>(static_cast<MapInstance*>(host)->world().get(id, entity)) : nullptr;
        const auto skeleton = m ? AnimationAssets::instance().skeleton(m->mesh) : nullptr;
        const int b = skeleton ? skeleton->find(boneUtf8) : -1;
        if (b < 0 || static_cast<size_t>(b) >= model.size()) return 0;
        const Quat q = entityRotation(t);
        const Vec3 local = model[static_cast<size_t>(b)].translation();
        const Vec3 world = t.position + rotate(q, Vec3{local.x * t.scale.x, local.y * t.scale.y, local.z * t.scale.z});
        const Quat r = normalize(q * rotationOf(model[static_cast<size_t>(b)]));
        const float values[7] = {world.x, world.y, world.z, r.x, r.y, r.z, r.w};
        std::memcpy(out7, values, sizeof(values));
        return 1;
    }
    ClientHost* client = static_cast<ClientHost*>(host);
    const AnimationSystem* system = client->findSystem<AnimationSystem>();
    Mat34 bone;
    if (!system || !system->boneMatrix(entity, boneUtf8, bone)) return 0;
    Transform t;
    if (!client->sampleTransform(entity, t)) {
        const ComponentId id = client->world().registry().idOf(kTransformName);
        const auto* stored = id != kInvalidComponent ? static_cast<const Transform*>(client->world().get(id, entity)) : nullptr;
        if (!stored) return 0;
        t = *stored;
    }
    const Quat q = entityRotation(t);
    const Vec3 local = bone.translation();
    const Vec3 world = t.position + rotate(q, Vec3{local.x * t.scale.x, local.y * t.scale.y, local.z * t.scale.z});
    const Quat r = normalize(q * rotationOf(bone));
    const float values[7] = {world.x, world.y, world.z, r.x, r.y, r.z, r.w};
    std::memcpy(out7, values, sizeof(values));
    return 1;
}

// The animator state of an entity: out2 = normalized time, state index; returns the state's
// nameHash (0: no animator / not started). Server: the authoritative machine; client: its own.
extern "C" ME_EXPORT uint32_t meAnimationState(void* host, int32_t isServer, uint32_t entity, float* outTime) {
    if (!host) return 0;
    const MachineState* m = nullptr;
    const AnimatorController* c = nullptr;
    if (isServer) {
        const AnimatorServerSystem* s = static_cast<MapInstance*>(host)->findSystem<AnimatorServerSystem>();
        if (s) m = s->machine(entity), c = s->controller(entity);
    } else {
        ClientHost* client = static_cast<ClientHost*>(host);
        const AnimationSystem* s = client->findSystem<AnimationSystem>();
        if (s) m = s->machine(entity);
        const ComponentId id = client->world().registry().idOf(kAnimatorName);
        const auto* a = id != kInvalidComponent ? static_cast<const Animator*>(client->world().get(id, entity)) : nullptr;
        if (a) c = AnimationAssets::instance().controller(a->controller).get();
    }
    if (!m || !c || m->state < 0 || static_cast<size_t>(m->state) >= c->states.size()) return 0;
    if (outTime) *outTime = m->time;
    return c->states[static_cast<size_t>(m->state)].hash;
}

// The state of the base layer of an entity whose machine runs on this client: a local entity or the client's own
// predicted character (which does not wait for the server's state). 0: the machine follows the server (or none).
extern "C" ME_EXPORT uint32_t meAnimationLocalState(void* host, uint32_t entity) {
    if (!host) return 0;
    ClientHost* client = static_cast<ClientHost*>(host);
    if (entity < kFirstLocalEntity && entity != client->predictedEntity()) return 0;
    return meAnimationState(host, 0, entity, nullptr);
}

namespace {
// A clip of a file by name; an empty name: the first clip (a .clip file has one).
const AnimationClip* findClip(const AnimationClipSet* set, const char* name) {
    if (!set) return nullptr;
    if (!name || !name[0]) return set->clips.empty() ? nullptr : &set->clips.front();
    return set->find(name);
}
}  // namespace

// Length of a clip in seconds (-1: no such clip). Works everywhere, the server included: only the
// clip's metadata is read. clipUtf8 empty: the clip of a .clip file.
extern "C" ME_EXPORT float meAnimationClipLength(uint64_t modelAsset, const char* clipUtf8) {
    auto set = AnimationAssets::instance().clips(modelAsset, ClipLoad::Metadata);
    const AnimationClip* clip = findClip(set.get(), clipUtf8);
    return clip ? clip->duration : -1.0f;
}

// How fast a clip moved its character before it was made "in place" on import (model space, m/s,
// out3). 1 = found.
extern "C" ME_EXPORT int32_t meAnimationClipVelocity(uint64_t modelAsset, const char* clipUtf8, float* out3) {
    auto set = AnimationAssets::instance().clips(modelAsset, ClipLoad::Metadata);
    const AnimationClip* clip = findClip(set.get(), clipUtf8);
    if (!clip) return 0;
    out3[0] = clip->rootVelocity.x;
    out3[1] = clip->rootVelocity.y;
    out3[2] = clip->rootVelocity.z;
    return 1;
}

// When an event of a clip happens (seconds from the clip's start; -1: no such clip or event). The
// server knows clip events from the metadata (no keys needed).
extern "C" ME_EXPORT float meAnimationClipEventTime(uint64_t asset, const char* clipUtf8, const char* eventUtf8) {
    if (!eventUtf8) return -1.0f;
    auto set = AnimationAssets::instance().clips(asset, ClipLoad::Metadata);
    const AnimationClip* clip = findClip(set.get(), clipUtf8);
    if (!clip) return -1.0f;
    const uint32_t hash = nameHash(eventUtf8);
    for (const ClipEvent& e : clip->events)
        if (e.nameHash == hash) return e.time;
    return -1.0f;
}

// Whether a clip loops (1), plays once (0), or does not exist (-1).
extern "C" ME_EXPORT int32_t meAnimationClipLoops(uint64_t asset, const char* clipUtf8) {
    auto set = AnimationAssets::instance().clips(asset, ClipLoad::Metadata);
    const AnimationClip* clip = findClip(set.get(), clipUtf8);
    return clip ? (clip->loops() ? 1 : 0) : -1;
}

// A layer of a controller by name (0: "Base"; -1: none).
extern "C" ME_EXPORT int32_t meAnimationLayerIndex(uint64_t controller, const char* nameUtf8) {
    auto c = AnimationAssets::instance().controller(controller);
    return c && nameUtf8 ? c->findLayer(nameUtf8) : -1;
}

namespace {
// The hit capsules of an entity: the server poses its bones at `time` (0: now), a client takes the pose it shows.
bool capsulesOf(void* host, int32_t isServer, uint32_t entity, int64_t time, std::vector<PlacedCapsule>& out) {
    if (!host) return false;
    if (isServer) {
        AnimationServerSystem* s = static_cast<MapInstance*>(host)->findSystem<AnimationServerSystem>();
        return s && s->hitCapsules(entity, time, out);
    }
    AnimationSystem* s = static_cast<ClientHost*>(host)->findSystem<AnimationSystem>();
    return s && s->hitCapsules(entity, out);
}
thread_local std::vector<PlacedCapsule> g_capsules;
}  // namespace

// The nearest bone of an entity a ray hits (radius > 0: a sphere moving along it), at network time `time` (server; 0:
// now; a lag-compensated hit's time winds the clips back). out8 = point xyz, normal xyz, distance, bone index (as a
// float). 1: hit.
extern "C" ME_EXPORT int32_t meAnimationRaycastBones(void* host, int32_t isServer, uint32_t entity, int64_t time, const float* origin3,
                                                     const float* direction3, float maxDistance, float radius, float* out8) {
    if (!capsulesOf(host, isServer, entity, time, g_capsules)) return 0;
    CapsuleHit hit;
    if (!raycastCapsules(g_capsules, Vec3{origin3[0], origin3[1], origin3[2]}, Vec3{direction3[0], direction3[1], direction3[2]}, maxDistance, radius, hit))
        return 0;
    const float values[8] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance, static_cast<float>(hit.bone)};
    std::memcpy(out8, values, sizeof(values));
    return 1;
}

// The bone nearest to a sphere's center among those it touches. out8 as meAnimationRaycastBones (distance: from the
// sphere's center to the capsule's surface, 0 inside). 1: touches one.
extern "C" ME_EXPORT int32_t meAnimationOverlapBones(void* host, int32_t isServer, uint32_t entity, int64_t time, const float* center3, float radius,
                                                     float* out8) {
    if (!capsulesOf(host, isServer, entity, time, g_capsules)) return 0;
    CapsuleHit hit;
    if (!overlapCapsules(g_capsules, Vec3{center3[0], center3[1], center3[2]}, radius, hit)) return 0;
    const float values[8] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance, static_cast<float>(hit.bone)};
    std::memcpy(out8, values, sizeof(values));
    return 1;
}

// An entity's hit capsules in world space: up to `capacity`, 8 floats each (a xyz, b xyz, radius, bone index). Returns
// how many it has (-1: no skinned model).
extern "C" ME_EXPORT int32_t meAnimationHitCapsules(void* host, int32_t isServer, uint32_t entity, int64_t time, float* out, int32_t capacity) {
    if (!capsulesOf(host, isServer, entity, time, g_capsules)) return -1;
    for (size_t i = 0; i < g_capsules.size() && static_cast<int32_t>(i) < capacity; ++i) {
        const PlacedCapsule& c = g_capsules[i];
        const float values[8] = {c.a.x, c.a.y, c.a.z, c.b.x, c.b.y, c.b.z, c.radius, static_cast<float>(c.bone)};
        std::memcpy(out + i * 8, values, sizeof(values));
    }
    return static_cast<int32_t>(g_capsules.size());
}

// The name of bone `bone` of an entity's model into `out` (UTF-8, cut to `capacity`). Returns its length (-1: none).
extern "C" ME_EXPORT int32_t meAnimationBoneName(void* host, int32_t isServer, uint32_t entity, int32_t bone, char* out, int32_t capacity) {
    if (!host || bone < 0) return -1;
    World& world = isServer ? static_cast<MapInstance*>(host)->world() : static_cast<ClientHost*>(host)->world();
    const ComponentId id = world.registry().idOf(kModelName);
    const auto* m = id != kInvalidComponent ? static_cast<const Model*>(world.get(id, entity)) : nullptr;
    const auto skeleton = m ? AnimationAssets::instance().skeleton(m->mesh) : nullptr;
    if (!skeleton || static_cast<size_t>(bone) >= skeleton->bones.size()) return -1;
    const std::string& name = skeleton->bones[static_cast<size_t>(bone)].name;
    if (out && capacity > 0) {
        const size_t n = std::min(name.size(), static_cast<size_t>(capacity - 1));
        std::memcpy(out, name.data(), n);
        out[n] = 0;
    }
    return static_cast<int32_t>(name.size());
}

// ---- ragdolls (server; Ragdoll.h). bone: nameHash of the bone's name.

namespace {
RagdollSimulation* ragdollsOf(void* server) {
    AnimationServerSystem* s = server ? static_cast<MapInstance*>(server)->findSystem<AnimationServerSystem>() : nullptr;
    return s ? &s->ragdolls() : nullptr;
}
}  // namespace

// Makes the bodies of an entity whose Ragdoll was just switched on (instead of at the end of the tick). 1 = it is a ragdoll.
extern "C" ME_EXPORT int32_t meAnimationRagdollMake(void* server, uint32_t entity) {
    RagdollSimulation* r = ragdollsOf(server);
    return r && r->make(entity) ? 1 : 0;
}

// The entity of the body that moves a bone (or the nearest one above it); 0: no ragdoll.
extern "C" ME_EXPORT uint32_t meAnimationRagdollPart(void* server, uint32_t entity, uint32_t bone) {
    RagdollSimulation* r = ragdollsOf(server);
    return r ? r->part(entity, bone) : kInvalidEntity;
}

// A limb on the animated character: starts it (or changes its strength); 1 = its bodies exist. Stop: bone 0 = every limb.
extern "C" ME_EXPORT int32_t meAnimationRagdollLimbStart(void* server, uint32_t entity, uint32_t bone, float strength) {
    RagdollSimulation* r = ragdollsOf(server);
    return r && r->startLimb(entity, bone, strength) ? 1 : 0;
}
extern "C" ME_EXPORT void meAnimationRagdollLimbStop(void* server, uint32_t entity, uint32_t bone) {
    if (RagdollSimulation* r = ragdollsOf(server)) r->stopLimb(entity, bone);
}

extern "C" ME_EXPORT int32_t meAnimationRagdollPush(void* server, uint32_t entity, uint32_t bone, const float* impulse3) {
    RagdollSimulation* r = ragdollsOf(server);
    return r && r->push(entity, bone, {impulse3[0], impulse3[1], impulse3[2]}) ? 1 : 0;
}
