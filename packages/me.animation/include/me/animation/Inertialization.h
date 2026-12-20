#pragma once
// Inertialized transitions (docs/design/animation-studio.md, 2.6): when a new clip starts, the difference between the pose
// on screen (and how fast it was moving) and the new clip's pose is recorded once and then decays to zero over the
// transition time with a quintic curve that starts with the pose's velocity and ends with zero velocity and acceleration
// (D. Bollo, "Inertialization: High-Performance Animation Transitions in Gears of War", GDC 2018). Only the new clip is
// evaluated, its own pose is reached exactly when the decay ends, and it works from any previous pose (blend trees, layers).
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/AnimationClip.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

// The decaying offset of one value: x0 at t = 0 moving at v0, 0 at t >= duration (velocity and acceleration 0 there).
// A velocity away from zero is ignored (the curve would overshoot), and a fast approach shortens the decay.
struct InertialCurve {
    float x0 = 0.0f, v0 = 0.0f, a0 = 0.0f, A = 0.0f, B = 0.0f, C = 0.0f, duration = 0.0f;
    void start(float x0, float v0, float duration);
    float at(float t) const;
};

class Inertializer {
public:
    // Starts a transition: `shown` is the local pose shown last frame and `shownBefore` the one before it (`shownDt` seconds
    // earlier: their difference is the velocity), `target` the new pose this frame. An empty `shownBefore` means no velocity.
    void start(const std::vector<BoneTransform>& shown, const std::vector<BoneTransform>& shownBefore, float shownDt,
               const std::vector<BoneTransform>& target, float duration);
    // Adds what is left of the offset to `pose` (the new clip's pose this frame), after `dt` more seconds.
    void apply(std::vector<BoneTransform>& pose, float dt);
    bool active() const { return active_; }
    void stop() { active_ = false; }
    float elapsed() const { return elapsed_; }

private:
    struct BoneOffset {
        Vec3 direction;  // of the translation offset (unit)
        InertialCurve translation;
        Vec3 axis;       // of the rotation offset (unit)
        InertialCurve rotation;
    };
    std::vector<BoneOffset> bones_;
    float elapsed_ = 0.0f, duration_ = 0.0f;
    bool active_ = false;
};

// Entry variants (AnimationClip.h: ClipEntry): the authored version of an inertialized transition for a known clip
// before this one. The correction is added to the clip's own pose and fades out with a smooth curve.
class EntryCorrection {
public:
    void start(const ClipEntry& entry, const Skeleton& skeleton);  // bones the skeleton does not have are left out
    // Adds what is left of the correction to `pose` after `dt` more seconds (0 on the frame it starts).
    void apply(std::vector<BoneTransform>& pose, float dt);
    bool active() const { return active_; }
    void stop() { active_ = false; }

private:
    struct BoneOffset {
        int bone = 0;
        Vec3 translation;
        Quat rotation;
    };
    std::vector<BoneOffset> bones_;
    float elapsed_ = 0.0f, duration_ = 0.0f;
    bool active_ = false;
};

// The entry of `clip` for the clip before it (its file and name hash; nullptr: none). An entry for any clip of the
// file (fromClip 0) is taken when no entry names the clip.
const ClipEntry* findEntry(const AnimationClip& clip, uint64_t fromAsset, uint32_t fromClip);
// An entry from two local poses of `skeleton`: what turns `start` (the clip's first frame) into `from` (the pose of
// the clip before it). Bones that already match are left out.
ClipEntry makeEntry(const Skeleton& skeleton, const std::vector<BoneTransform>& from, const std::vector<BoneTransform>& start, uint64_t fromAsset,
                    std::string fromName, float duration);

}  // namespace me::anim
