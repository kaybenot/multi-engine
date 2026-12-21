#include "me/animation/FootPlacement.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/IkSolvers.h"

namespace me::anim {

namespace {
int parentOf(const Skeleton& s, int bone) { return bone >= 0 ? s.bones[static_cast<size_t>(bone)].parent : -1; }
}  // namespace

bool findFootBones(const Skeleton& s, uint32_t leftHash, uint32_t rightHash, FootSolve& out) {
    const int left = leftHash ? s.findHash(leftHash) : s.human(HumanBone::LeftFoot);
    const int right = rightHash ? s.findHash(rightHash) : s.human(HumanBone::RightFoot);
    // each foot needs a knee and a hip above it, and the hips above those
    const int upperL = parentOf(s, parentOf(s, left)), upperR = parentOf(s, parentOf(s, right));
    if (upperL < 0 || upperR < 0) return false;
    out.foot[0] = left;
    out.foot[1] = right;
    out.pelvis = s.human(HumanBone::Hips) >= 0 ? s.human(HumanBone::Hips) : parentOf(s, upperL);
    return out.pelvis >= 0;
}

void applyFootPlacement(const Skeleton& s, std::vector<BoneTransform>& local, std::vector<BoneTransform>& scratch, std::vector<Mat34>& model,
                        const FootSolve& f) {
    if (f.weight <= 0.0f || f.pelvis < 0 || f.foot[0] < 0 || f.foot[1] < 0) return;
    scratch = local;
    localToModel(s, scratch, model);
    // where the clip puts the ankles (before the hips move)
    Vec3 ankle[2];
    for (int i = 0; i < 2; ++i) ankle[i] = model[static_cast<size_t>(f.foot[i])].translation();
    // the hips down by the pelvis offset, in the model's space (into the pelvis' parent's space for its local translation)
    if (f.pelvisOffset != 0.0f) {
        const int parent = parentOf(s, f.pelvis);
        Vec3 down{0, f.pelvisOffset, 0};
        if (parent >= 0) {
            const Mat34& pm = model[static_cast<size_t>(parent)];
            const Quat inv = conjugate(rotationOf(pm));
            down = rotate(inv, down);
            const float sx = std::sqrt(pm.m[0][0] * pm.m[0][0] + pm.m[1][0] * pm.m[1][0] + pm.m[2][0] * pm.m[2][0]);
            if (sx > 1e-6f) down = down * (1.0f / sx);  // a scaled parent (an armature node at 0.01): its local units
        }
        scratch[static_cast<size_t>(f.pelvis)].translation = scratch[static_cast<size_t>(f.pelvis)].translation + down;
        localToModel(s, scratch, model);
    }
    for (int i = 0; i < 2; ++i) {
        const int foot = f.foot[i], knee = parentOf(s, foot), hip = parentOf(s, knee);
        const Vec3 target = ankle[i] + Vec3{0, f.offset[i], 0};
        // the knee bends the way it bends now: a pole in front of it, away from the line hip - ankle
        const Vec3 kneeAt = model[static_cast<size_t>(knee)].translation();
        const Vec3 mid = (model[static_cast<size_t>(hip)].translation() + model[static_cast<size_t>(foot)].translation()) * 0.5f;
        Vec3 out = kneeAt - mid;
        if (lengthSq(out) < 1e-8f) out = rotate(rotationOf(model[static_cast<size_t>(knee)]), Vec3{0, 0, 1});  // straight: the knee's own front
        const Quat footBefore = rotationOf(model[static_cast<size_t>(foot)]);
        solveTwoBone(s, scratch, hip, knee, foot, target, kneeAt + normalize(out) * 0.5f);
        localToModel(s, scratch, model);
        // the foot keeps the turn the clip gave it in the model's space, then tilts to the slope
        Quat want = footBefore;
        if (f.align) {
            Vec3 n = normalize(f.normal[i]);
            const float angle = std::acos(std::clamp(n.y, -1.0f, 1.0f));
            if (angle > f.maxSlope && angle > 1e-4f) n = normalize(lerp(Vec3{0, 1, 0}, n, f.maxSlope / angle));
            want = normalize(rotationBetween(Vec3{0, 1, 0}, n) * footBefore);
        }
        const Quat now = rotationOf(model[static_cast<size_t>(foot)]);
        rotateBoneModel(s, scratch, model, foot, normalize(want * conjugate(now)));
    }
    const float w = std::min(f.weight, 1.0f);
    for (size_t b = 0; b < local.size(); ++b) local[b] = w >= 1.0f ? scratch[b] : blend(local[b], scratch[b], w);
    localToModel(s, local, model);
}

void stepFootPlacement(FootSolve& f, const FootGround ground[2], float up, float down, float speed, float dt) {
    const float k = speed > 0.0f ? 1.0f - std::exp(-speed * std::max(dt, 0.0f)) : 1.0f;
    for (int i = 0; i < 2; ++i) {
        const float want = ground[i].hit ? std::clamp(ground[i].point.y, -down, up) : 0.0f;
        const Vec3 normal = ground[i].hit && ground[i].normal.y > 0.05f ? normalize(ground[i].normal) : Vec3{0, 1, 0};
        f.offset[i] += (want - f.offset[i]) * k;
        f.normal[i] = normalize(lerp(f.normal[i], normal, k));
    }
    // the hips go down as far as the lower foot needs (the higher one bends its knee); never up
    const float pelvis = std::clamp(std::min({f.offset[0], f.offset[1], 0.0f}), -down, 0.0f);
    f.pelvisOffset += (pelvis - f.pelvisOffset) * k;
}

}  // namespace me::anim
