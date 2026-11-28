#include "me/animation/RuntimeIk.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/IkSolvers.h"

namespace me::anim {

namespace {
int parentOf(const Skeleton& s, int bone) { return bone >= 0 ? s.bones[static_cast<size_t>(bone)].parent : -1; }
// The bone `up` levels above `bone` (-1: the skeleton is not that deep).
int ancestor(const Skeleton& s, int bone, int up) {
    for (int i = 0; i < up && bone >= 0; ++i) bone = parentOf(s, bone);
    return bone;
}
}  // namespace

int defaultIkChain(uint32_t solver) {
    switch (solver) {
        case kAnimationIkTwoBone: return 2;
        case kAnimationIkChain:
        case kAnimationIkCcd: return 3;
        case kAnimationIkAim: return 1;
        default: return 0;
    }
}

void applyAimPose(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<Mat34>& model, const int* bones, const float* weights, int count,
                  float pitch, float yaw) {
    localToModel(s, local, model);
    for (int i = 0; i < count; ++i) {
        const int b = bones[i];
        if (b < 0 || static_cast<size_t>(b) >= s.bones.size() || weights[i] == 0.0f) continue;
        rotateBoneModel(s, local, model, b, aimBoneRotation(pitch, yaw, weights[i]));
    }
}

bool applyIkGoal(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<BoneTransform>& scratch, std::vector<Mat34>& model,
                 const IkGoalSolve& g) {
    if (g.weight <= 0.0f || g.bone < 0 || static_cast<size_t>(g.bone) >= s.bones.size()) return false;
    const int chain = g.chain > 0 ? g.chain : defaultIkChain(g.solver);
    scratch = local;
    int first = -1;  // the highest bone that turns: everything it moves is below it
    switch (g.solver) {
        case kAnimationIkTwoBone: {
            const int lower = parentOf(s, g.bone), upper = parentOf(s, lower);
            if (upper < 0) return false;
            Vec3 pole = g.pole;
            if (!g.hasPole) {  // bend the way the pose bends now
                localToModel(s, scratch, model);
                pole = model[static_cast<size_t>(lower)].translation();
            }
            solveTwoBone(s, scratch, upper, lower, g.bone, g.target, pole);
            first = upper;
            break;
        }
        case kAnimationIkChain:
        case kAnimationIkCcd: {
            const int start = ancestor(s, g.bone, chain);
            if (start < 0) return false;
            const std::vector<int> bones = boneChain(s, start, g.bone);
            if (bones.size() < 2) return false;
            if (g.solver == kAnimationIkChain)
                solveFabrik(s, scratch, bones, g.target);
            else
                solveCcd(s, scratch, bones, g.target);
            first = start;
            break;
        }
        case kAnimationIkAim: {
            const int start = ancestor(s, g.bone, chain - 1);
            if (start < 0) return false;
            const std::vector<int> bones = boneChain(s, start, g.bone);
            const Vec3 axis = lengthSq(g.axis) > 1e-12f ? normalize(g.axis) : Vec3{0, 1, 0};
            localToModel(s, scratch, model);
            // each bone from the top takes its share of what is left to turn: the last one points the axis at the target
            for (size_t i = 0; i < bones.size(); ++i) {
                const Mat34& end = model[static_cast<size_t>(g.bone)];
                const Vec3 now = rotate(rotationOf(end), axis);
                const Vec3 want = g.target - end.translation();
                if (lengthSq(want) < 1e-10f) break;
                const Quat delta = rotationBetween(now, want);
                rotateBoneModel(s, scratch, model, bones[i], slerp(Quat{}, delta, 1.0f / static_cast<float>(bones.size() - i)));
            }
            first = start;
            break;
        }
        default: return false;
    }
    const float w = std::min(g.weight, 1.0f);
    // parents come before children: only the bones from the highest one that turned on can have changed
    for (size_t b = static_cast<size_t>(std::max(first, 0)); b < local.size(); ++b) local[b] = w >= 1.0f ? scratch[b] : blend(local[b], scratch[b], w);
    return true;
}

}  // namespace me::anim
