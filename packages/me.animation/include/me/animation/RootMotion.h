#pragma once
// Root motion of a Studio clip (docs/design/animation-studio.md, 5 P2): how far the character travels over the clip,
// carried by one bone (the motion bone: the hips of a humanoid). A clip is either "in place" (the travel taken out of
// the motion bone's keys and kept as ClipSource::rootVelocity, which game code and blend trees read, as the import
// does) or "with motion" (the bone's keys travel). The two convert into each other exactly: only the straight-line
// part of the travel (rootVelocity * time) is moved, so sway and bobbing stay in the keys. Pure functions, so tests
// and tools run them without the editor.
#include <vector>

#include "me/animation/ClipSource.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// The bone that carries the clip's travel: the humanoid profile's hips when it has a position track, else the
// shallowest bone with a position track (-1: no bone moves).
int motionBone(const Skeleton& skeleton, const ClipSource& clip);

struct RootMotionInfo {
    int bone = -1;      // the motion bone (-1: none)
    Vec3 travel;        // its move on the ground from the first frame to the last (model space, y = 0)
    Vec3 velocity;      // travel / length: what makeInPlace stores
    float speed = 0.0f; // |velocity|
};
// The motion bone's travel over the clip as its keys have it now (zero for an in-place clip).
RootMotionInfo measureRootMotion(const ClipSource& clip, const Skeleton& skeleton);

// Takes the travel out of the motion bone's keys (they keep their height, sway and bobbing) and adds it to
// rootVelocity. Returns what was taken out (bone -1: nothing moves, the clip is unchanged).
RootMotionInfo makeInPlace(ClipSource& clip, const Skeleton& skeleton);
// The opposite: rootVelocity * time is put back into the motion bone's keys, and rootVelocity becomes zero. False
// when the clip has no root velocity or no bone to carry it.
bool addRootMotion(ClipSource& clip, const Skeleton& skeleton);

// The root velocity at which an in-place clip's planted feet do not slide (model space, y = 0): the opposite of how
// fast a foot moves while it is the lowest one and on the ground. `feet` are the bones that touch the ground (empty:
// the humanoid's feet, else the skeleton's lowest bones at rest). Zero when no foot is planted long enough.
Vec3 rootVelocityFromFeet(const ClipSource& clip, const Skeleton& skeleton, std::vector<int> feet = {});

// Where the character is at `time` when the clip plays with its root velocity (the path the Studio draws).
inline Vec3 rootOffsetAt(const ClipSource& clip, float time) { return clip.rootVelocity * time; }

}  // namespace me::anim
