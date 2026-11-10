// The C functions the package's C# assembly (MultiEngine.Animation) calls with
// [DllImport("me.animation")].
#include <cstring>
#include <string_view>

#include "me/animation/AnimationSystem.h"
#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/replication/ServerHost.h"

using namespace me;
using namespace me::anim;

namespace {
// Rotation of an entity (R = Ry(yaw) * Rx(pitch) * Rz(roll), like Math.h) as a quaternion.
Quat entityRotation(const Transform& t) {
    return axisAngle({0, 1, 0}, t.yaw) * axisAngle({1, 0, 0}, t.pitch) * axisAngle({0, 0, 1}, t.roll);
}
}  // namespace

// host: ClientHost* (isServer == 0) or ServerHost*. out7 = world position xyz, world rotation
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

// Length of a clip in seconds (-1: no such clip). Works everywhere, the server included: only the
// clip's metadata is read.
extern "C" ME_EXPORT float meAnimationClipLength(uint64_t modelAsset, const char* clipUtf8) {
    if (!clipUtf8) return -1.0f;
    auto set = AnimationAssets::instance().clips(modelAsset, true);
    const AnimationClip* clip = set ? set->find(clipUtf8) : nullptr;
    return clip ? clip->duration : -1.0f;
}

// How fast a clip moved its character before it was made "in place" on import (model space, m/s,
// out3). 1 = found.
extern "C" ME_EXPORT int32_t meAnimationClipVelocity(uint64_t modelAsset, const char* clipUtf8, float* out3) {
    if (!clipUtf8) return 0;
    auto set = AnimationAssets::instance().clips(modelAsset, true);
    const AnimationClip* clip = set ? set->find(clipUtf8) : nullptr;
    if (!clip) return 0;
    out3[0] = clip->rootVelocity.x;
    out3[1] = clip->rootVelocity.y;
    out3[2] = clip->rootVelocity.z;
    return 1;
}
