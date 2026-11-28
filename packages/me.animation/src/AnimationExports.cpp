// The C functions the package's C# assembly (MultiEngine.Animation) calls with
// [DllImport("me.animation")].
#include <cstring>
#include <string_view>

#include "me/animation/AnimationSystem.h"
#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;
using namespace me::anim;

namespace {
Quat entityRotation(const Transform& t) { return normalize(t.rotation); }
}  // namespace

// host: ClientHost* (isServer == 0) or MapInstance* (a server world). out7 = world position xyz, world rotation
// xyzw. 1 = found. Only clients pose models: the server always answers 0.
extern "C" ME_EXPORT int32_t meAnimationBone(void* host, int32_t isServer, uint32_t entity, const char* boneUtf8, float* out7) {
    if (!host || isServer || !boneUtf8) return 0;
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
