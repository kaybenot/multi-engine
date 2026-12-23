#pragma once
// Keeping one's feet by stepping (docs/design/ragdoll-limbs-and-steps.md): the plan of where the hips go and where the feet
// land when a character that stands on its motors (Ragdoll) is thrown off balance. A person is an inverted pendulum on the
// feet: what counts is the capture point, the hips' place plus their velocity / sqrt(g / height). The feet can hold it
// while it is over them; once it has left them, a foot has to land where it will be. Pure (no world): the ground comes from
// a callback, the ragdoll's motors follow the plan (Ragdoll.cpp). World space, meters, +Y up.
#include <functional>

#include "me/core/Types.h"

namespace me::anim {

struct StepSettings {
    float leg = 0.9f;       // the hip joints' height over the ankles with straight legs
    float reach = 0.6f;     // how far from under the hips a foot lands at most
    float time = 0.3f;      // s of one step
    float sole = 0.12f;     // how far from the middle of a foot it still holds the body
    float lift = 0.1f;      // how high a foot rises on its way
    float gravity = 9.81f;  // m/s^2
};

class StepBalance {
public:
    // The place a foot finds on its way from `from` (over the ground, at the height of the hips) to `to` (where it should
    // land). False: nothing to stand on there.
    using Ground = std::function<bool(Vec3 from, Vec3 to, Vec3& place)>;
    enum class Phase { Standing, Stepping, Fallen };

    // Thrown off balance: the hips and the ankles as they are, how fast the body moves. `stance`: where each foot (left,
    // right) stands under the hips when nothing is wrong, from the hips, in world axes (only x and z count).
    void start(const StepSettings& settings, Vec3 hips, Vec3 velocity, const Vec3 feet[2], const Vec3 stance[2]);
    // Pushed again, or stopped by a wall: a change of the hips' velocity (m/s).
    void push(Vec3 change);
    // The hips really are at `hips`, not where the plan has them: the plan is pulled along when it is more than `slack` off,
    // and goes no further away.
    void follow(Vec3 hips, float slack);
    // One tick. Phase::Standing: it stands still again with its feet under it.
    Phase update(float dt, const Ground& ground);

    Phase phase() const { return phase_; }
    Vec3 hips() const { return hips_; }          // y: as high as the legs reach, at most as at the start
    Vec3 velocity() const { return velocity_; }  // horizontal
    Vec3 foot(int side) const;                   // the ankle: planted, or on its way
    Vec3 planted(int side) const { return foot_[side]; }
    int swinging() const { return swing_; }      // the foot on its way (0 left, 1 right), -1: both stand
    float groundHeight() const { return ground_; }  // of the ankles that stand, smoothed
    int steps() const { return steps_; }

private:
    struct Landing {
        Vec3 place;      // where the foot should land
        float left = 0;  // how far the capture point is from the feet then
    };
    float omega() const;
    Vec3 pressure(Vec3 capture, Vec3& nearest) const;  // where the feet push against the ground
    Landing landing(int side, float remaining) const;
    void begin(int side, Vec3 to, const Ground& ground);
    bool find(Vec3 wanted, int side, const Ground& ground, Vec3& place) const;

    StepSettings settings_;
    Phase phase_ = Phase::Standing;
    Vec3 hips_, velocity_, foot_[2], stance_[2], middle_;
    float height_ = 0.0f;  // of the hips over the ankles, standing
    float ground_ = 0.0f;
    int swing_ = -1, steps_ = 0;
    int keep_ = -1;  // caught: the foot that stays, over which the hips come to rest while the other one joins it
    float progress_ = 0.0f;
    Vec3 from_, to_;
};

}  // namespace me::anim
