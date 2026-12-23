#pragma once
// The wheels of a vehicle (me/physics/VehicleComponents.h) that are bones of its model: VehicleWheel::bone turns, steers
// and springs as the wheel does. docs/design/vehicles.md
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/Skeleton.h"

namespace me::anim {

struct WheelBonePose {
    int bone = -1;
    float lift = 0.0f;   // up from where the pose has it, in the model's units
    float steer = 0.0f;  // radians to the right
    float spin = 0.0f;   // radians rolled forwards
    bool operator==(const WheelBonePose&) const = default;
};
// Moves the bones of a pose (local, relative to their parents) about the model's axes: forward -Z, up +Y. The bones below
// them follow. `model` is scratch.
void applyWheelBones(const Skeleton& skeleton, const std::vector<WheelBonePose>& wheels, std::vector<BoneTransform>& local, std::vector<Mat34>& model);

}  // namespace me::anim
