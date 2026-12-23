#include "me/animation/WheelBones.h"

#include "me/animation/AnimationClip.h"

namespace me::anim {

void applyWheelBones(const Skeleton& skeleton, const std::vector<WheelBonePose>& wheels, std::vector<BoneTransform>& local, std::vector<Mat34>& model) {
    if (wheels.empty() || local.size() != skeleton.bones.size()) return;
    localToModel(skeleton, local, model);
    for (const WheelBonePose& w : wheels) {
        if (w.bone < 0 || static_cast<size_t>(w.bone) >= local.size()) continue;
        const size_t b = static_cast<size_t>(w.bone);
        const Mat34 at = model[b];
        const Vec3 center = at.translation();
        const Quat turn = axisAngle({0, 1, 0}, -w.steer) * axisAngle({1, 0, 0}, -w.spin);
        // about the wheel's center
        const Mat34 turned = toMatrix({center + Vec3{0, w.lift, 0}, turn, {1, 1, 1}}) * toMatrix({center * -1.0f, Quat{}, {1, 1, 1}}) * at;
        const int parent = skeleton.bones[b].parent;
        local[b] = decompose(parent < 0 ? turned : inverse(model[static_cast<size_t>(parent)]) * turned);
    }
}

}  // namespace me::anim
