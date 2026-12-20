#include "me/animation/RigPosing.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/PoseTools.h"

namespace me::anim {

namespace {
bool contains(const std::vector<int>& list, int v) { return std::find(list.begin(), list.end(), v) != list.end(); }

bool same(const BoneTransform& a, const BoneTransform& b) {
    return std::fabs(std::fabs(dot(a.rotation, b.rotation)) - 1.0f) < 1e-7f && lengthSq(a.translation - b.translation) < 1e-12f &&
           lengthSq(a.scale - b.scale) < 1e-12f;
}

std::vector<int> changedBones(const std::vector<BoneTransform>& before, const std::vector<BoneTransform>& after) {
    std::vector<int> out;
    for (size_t i = 0; i < before.size() && i < after.size(); ++i)
        if (!same(before[i], after[i])) out.push_back(static_cast<int>(i));
    return out;
}

Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

// A pole for a two-bone chain that keeps the way it bends now: past the middle joint, away from the line between
// the ends. A straight limb has no bend to keep: a hinge in the middle says which way it bends (a positive turn
// swings the lower bone's end towards cross(axis, lower), so the joint goes the other way).
Vec3 autoPole(const Skeleton& s, const std::vector<Mat34>& model, int top, int middle, int end) {
    const Vec3 a = model[static_cast<size_t>(top)].translation(), m = model[static_cast<size_t>(middle)].translation(),
               c = model[static_cast<size_t>(end)].translation();
    const Vec3 out = m - (a + c) * 0.5f;
    const float length = std::sqrt(lengthSq(c - a));
    if (lengthSq(out) > 1e-6f * length * length) return m + out * 4.0f;
    if (const JointLimit* l = s.limit(middle); l && l->type == JointType::Hinge && length > 1e-6f) {
        const Vec3 axis = rotate(rotationOf(model[static_cast<size_t>(middle)]), l->axis);
        const Vec3 lower = (c - m) * (1.0f / std::max(1e-6f, std::sqrt(lengthSq(c - m))));
        const Vec3 swing = cross3(axis, lower);
        const float sign = std::max(l->minAngle, l->maxAngle) >= -std::min(l->minAngle, l->maxAngle) ? 1.0f : -1.0f;  // the larger side of the range
        return m - swing * (sign * length);
    }
    return m + out * 4.0f;
}

// Solves a chain (top first) so its last bone reaches `target`.
float solveChain(const Skeleton& s, const Rig* rig, std::vector<BoneTransform>& pose, const std::vector<int>& chain, RigSolver solver, Vec3 target,
                 bool limits) {
    if (chain.size() < 2) return 0.0f;
    if (solver == RigSolver::TwoBone && chain.size() == 3) {
        std::vector<Mat34> model;
        localToModel(s, pose, model);
        Vec3 pole = autoPole(s, model, chain[0], chain[1], chain[2]);
        if (rig)  // a chain whose pole is a bone: the middle joint bends towards it
            for (const RigChain& c : rig->chains)
                if (c.end == s.bones[static_cast<size_t>(chain[2])].name && c.pole != "auto" && !c.pole.empty())
                    if (const int p = s.find(c.pole); p >= 0) pole = model[static_cast<size_t>(p)].translation();
        solveTwoBone(s, pose, chain[0], chain[1], chain[2], target, pole, limits);
    } else if (solver == RigSolver::Ccd) {
        solveCcd(s, pose, chain, target, 24, 1e-3f, limits);
    } else {
        solveFabrik(s, pose, chain, target, 24, 1e-3f, limits);
    }
    return std::sqrt(lengthSq(bonePosition(s, pose, chain.back()) - target));
}
}  // namespace

Vec3 bonePosition(const Skeleton& s, const std::vector<BoneTransform>& pose, int bone) {
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    return model[static_cast<size_t>(bone)].translation();
}

std::vector<int> chainForBone(const Skeleton& s, const Rig* rig, int bone, int fallback, RigSolver& solver) {
    solver = fallback == 2 ? RigSolver::TwoBone : RigSolver::Fabrik;
    if (bone < 0 || static_cast<size_t>(bone) >= s.bones.size()) return {};
    if (rig) {
        const std::string& name = s.bones[static_cast<size_t>(bone)].name;
        for (const RigChain& c : rig->chains)  // a chain that ends at the bone
            if (c.end == name) {
                std::vector<int> chain = boneChain(s, s.find(c.start), bone);
                if (chain.size() >= 2) {
                    solver = chain.size() == 3 ? c.solver : (c.solver == RigSolver::TwoBone ? RigSolver::Fabrik : c.solver);
                    return chain;
                }
            }
        for (const RigChain& c : rig->chains) {  // one that passes through it: up to the bone
            const std::vector<int> full = boneChain(s, s.find(c.start), s.find(c.end));
            const auto at = std::find(full.begin(), full.end(), bone);
            if (at != full.end() && at != full.begin()) {
                std::vector<int> chain(full.begin(), at + 1);
                solver = chain.size() == 3 && c.solver == RigSolver::TwoBone ? RigSolver::TwoBone : (c.solver == RigSolver::Ccd ? RigSolver::Ccd : RigSolver::Fabrik);
                return chain;
            }
        }
    }
    std::vector<int> chain{bone};
    for (int i = 0; i < fallback; ++i) {
        const int p = s.bones[static_cast<size_t>(chain.front())].parent;
        if (p < 0) break;
        chain.insert(chain.begin(), p);
    }
    if (chain.size() < 2) return {};
    if (chain.size() != 3 && solver == RigSolver::TwoBone) solver = RigSolver::Fabrik;
    return chain;
}

void applyPins(const Skeleton& s, const Rig* rig, std::vector<BoneTransform>& pose, const std::vector<PosePin>& pins, const std::vector<int>& keep,
               bool limits, std::vector<int>& changed) {
    const std::vector<BoneTransform> before = pose;
    for (const PosePin& pin : pins) {
        if (pin.bone < 0 || static_cast<size_t>(pin.bone) >= s.bones.size() || contains(keep, pin.bone)) continue;
        RigSolver solver;
        const std::vector<int> chain = chainForBone(s, rig, pin.bone, 2, solver);
        bool yields = chain.empty();
        for (int b : chain) yields = yields || contains(keep, b);
        if (yields) continue;  // the animator is moving this chain: the pin gives way
        solveChain(s, rig, pose, chain, solver, pin.position, limits);
    }
    for (int b : changedBones(before, pose))
        if (!contains(changed, b)) changed.push_back(b);
}

void mirrorChanged(const Skeleton& s, const std::vector<int>& mirror, std::vector<BoneTransform>& pose, std::vector<int>& changed) {
    if (mirror.size() != s.bones.size()) return;
    std::vector<BoneTransform> mirrored;
    mirrorPose(s, mirror, pose, mirrored);
    const std::vector<int> edited = changed;
    for (int b : edited) {
        const int partner = mirror[static_cast<size_t>(b)];
        if (partner < 0 || partner == b || contains(edited, partner)) continue;  // a middle bone, or both sides edited
        pose[static_cast<size_t>(partner)] = mirrored[static_cast<size_t>(partner)];
        if (!contains(changed, partner)) changed.push_back(partner);
    }
}

std::vector<int> dragBone(const Skeleton& s, const Rig* rig, std::vector<BoneTransform>& pose, int bone, Vec3 target, const std::vector<PosePin>& pins,
                          const PoseEditOptions& options) {
    if (bone < 0 || static_cast<size_t>(bone) >= s.bones.size() || pose.size() != s.bones.size()) return {};
    const std::vector<BoneTransform> before = pose;
    RigSolver solver;
    const std::vector<int> chain = chainForBone(s, rig, bone, options.fallbackChain, solver);
    std::vector<int> keep = chain.empty() ? std::vector<int>{bone} : chain;
    if (chain.empty()) {
        // a root (the hips): it moves, in its parent's space
        std::vector<Mat34> model;
        localToModel(s, pose, model);
        const Vec3 delta = target - model[static_cast<size_t>(bone)].translation();
        const int parent = s.bones[static_cast<size_t>(bone)].parent;
        const Vec3 local = parent >= 0 ? rotate(conjugate(rotationOf(model[static_cast<size_t>(parent)])), delta) : delta;
        BoneTransform& t = pose[static_cast<size_t>(bone)];
        t.translation = t.translation + local;
        if (options.limits)
            if (const JointLimit* l = s.limit(bone)) t.translation = limitTranslation(*l, s.bones[static_cast<size_t>(bone)].rest.translation, t.translation);
    } else {
        const float left = solveChain(s, rig, pose, chain, solver, target, options.limits);
        if (options.fullBody && left > 1e-3f) {
            // the body above the chain leans in: a chain from below the root down to the bone, each bone taking
            // its stiffness of the turn, then the limb again from where the body brought it
            int top = chain.front();
            while (s.bones[static_cast<size_t>(top)].parent >= 0 && s.bones[static_cast<size_t>(s.bones[static_cast<size_t>(top)].parent)].parent >= 0)
                top = s.bones[static_cast<size_t>(top)].parent;
            const std::vector<int> body = boneChain(s, top, bone);
            if (body.size() > chain.size()) {
                const std::vector<BoneTransform> start = pose;
                solveFabrik(s, pose, body, target, 24, 1e-3f, options.limits);
                for (int b : body) {
                    if (contains(chain, b)) continue;
                    const JointLimit* l = s.limit(b);
                    const float stiffness = l ? std::clamp(l->stiffness, 0.0f, 1.0f) : 1.0f;
                    pose[static_cast<size_t>(b)].rotation = slerp(start[static_cast<size_t>(b)].rotation, pose[static_cast<size_t>(b)].rotation, stiffness);
                    keep.push_back(b);
                }
                for (int b : chain) pose[static_cast<size_t>(b)] = start[static_cast<size_t>(b)];
                solveChain(s, rig, pose, chain, solver, target, options.limits);
            }
        }
    }
    std::vector<int> changed = changedBones(before, pose);
    applyPins(s, rig, pose, pins, keep, options.limits, changed);
    if (options.symmetry && options.mirror) mirrorChanged(s, *options.mirror, pose, changed);
    return changed;
}

std::vector<int> rotateBone(const Skeleton& s, const Rig* rig, std::vector<BoneTransform>& pose, int bone, Quat delta, const std::vector<PosePin>& pins,
                            const PoseEditOptions& options) {
    if (bone < 0 || static_cast<size_t>(bone) >= s.bones.size() || pose.size() != s.bones.size()) return {};
    const std::vector<BoneTransform> before = pose;
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    rotateBoneModel(s, pose, model, bone, delta);
    if (options.limits) applyJointLimit(s, pose, bone);
    std::vector<int> changed = changedBones(before, pose);
    applyPins(s, rig, pose, pins, {bone}, options.limits, changed);
    if (options.symmetry && options.mirror) mirrorChanged(s, *options.mirror, pose, changed);
    return changed;
}

namespace {
Vec3 unit3(Vec3 v, Vec3 fallback) {
    const float l = std::sqrt(lengthSq(v));
    return l > 1e-7f ? v * (1.0f / l) : fallback;
}
// Sets a bone's model-space rotation (its parent's as it is in `model`).
void setModelRotation(const Skeleton& s, std::vector<BoneTransform>& pose, const std::vector<Mat34>& model, int bone, Quat world) {
    const int parent = s.bones[static_cast<size_t>(bone)].parent;
    const Quat parentRotation = parent >= 0 ? rotationOf(model[static_cast<size_t>(parent)]) : Quat{};
    pose[static_cast<size_t>(bone)].rotation = normalize(conjugate(parentRotation) * world);
}
}  // namespace

std::vector<int> rollFoot(const Skeleton& s, const Rig* rig, std::vector<BoneTransform>& pose, const RigControl& control, float roll,
                          const std::vector<PosePin>& pins, const PoseEditOptions& options) {
    const int foot = s.find(control.rollHeel), ball = s.find(control.rollBall);
    if (foot < 0 || ball < 0 || pose.size() != s.bones.size() || std::fabs(roll) < 1e-6f) return {};
    const std::vector<BoneTransform> before = pose;
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    const Vec3 ankle = model[static_cast<size_t>(foot)].translation(), toes = model[static_cast<size_t>(ball)].translation();
    const Quat footRotation = rotationOf(model[static_cast<size_t>(foot)]), ballRotation = rotationOf(model[static_cast<size_t>(ball)]);
    // the foot's forward along the ground and its side axis; the heel below the ankle at the ball's height
    const Vec3 forward = unit3(Vec3{toes.x - ankle.x, 0.0f, toes.z - ankle.z}, {0, 0, 1});
    const Vec3 side = unit3(cross3(Vec3{0, 1, 0}, forward), {1, 0, 0});
    const Vec3 heel{ankle.x, toes.y, ankle.z};
    // heel up: about the ball, the ankle rises; toes up: about the heel, the toes rise
    const Vec3 pivot = roll > 0.0f ? toes : heel;
    // the turn's sign: heel up must raise the ankle, toes up must raise the toes
    const float angle = std::fabs(roll);
    const Vec3 probe = roll > 0.0f ? ankle : toes;
    Quat q = axisAngle(side, angle);
    if (rotate(q, probe - pivot).y < probe.y - pivot.y) q = axisAngle(side, -angle);
    const Vec3 newAnkle = pivot + rotate(q, ankle - pivot);
    const Quat newFoot = normalize(q * footRotation);
    const Quat newBall = roll > 0.0f ? ballRotation : normalize(q * ballRotation);
    // the leg reaches the ankle, then the foot and the toes take their turns
    RigSolver solver = RigSolver::TwoBone;
    const std::vector<int> chain = chainForBone(s, rig, foot, 2, solver);
    if (chain.size() >= 2 && chain.back() == foot) solveChain(s, rig, pose, chain, solver, newAnkle, options.limits);
    localToModel(s, pose, model);
    setModelRotation(s, pose, model, foot, newFoot);
    localToModel(s, pose, model);
    setModelRotation(s, pose, model, ball, newBall);
    std::vector<int> changed = changedBones(before, pose);
    std::vector<int> keep = chain;
    keep.push_back(ball);
    applyPins(s, rig, pose, pins, keep, options.limits, changed);
    if (options.symmetry && options.mirror) mirrorChanged(s, *options.mirror, pose, changed);
    return changed;
}

Vec3 aimAxis(const Skeleton& s, int bone, Vec3 modelDirection) {
    if (bone < 0 || static_cast<size_t>(bone) >= s.bones.size()) return {0, 0, 1};
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, rest, model);
    return unit3(rotate(conjugate(rotationOf(model[static_cast<size_t>(bone)])), modelDirection), {0, 0, 1});
}

std::vector<int> lookAt(const Skeleton& s, std::vector<BoneTransform>& pose, const std::vector<int>& bones, Vec3 target, Vec3 aim,
                        const std::vector<float>& weights, bool limits) {
    if (bones.empty() || pose.size() != s.bones.size()) return {};
    for (int b : bones)
        if (b < 0 || static_cast<size_t>(b) >= s.bones.size()) return {};
    const std::vector<BoneTransform> before = pose;
    std::vector<float> w = weights;
    w.resize(bones.size(), weights.empty() ? 1.0f : 0.0f);
    const int end = bones.back();
    std::vector<Mat34> model;
    for (size_t i = 0; i < bones.size(); ++i) {
        float rest = 0.0f;  // the weight of this bone and the ones after it: this one takes its part of what is left
        for (size_t j = i; j < bones.size(); ++j) rest += std::max(0.0f, w[j]);
        if (rest <= 0.0f) break;
        const float share = std::max(0.0f, w[i]) / rest;
        localToModel(s, pose, model);
        const Vec3 from = model[static_cast<size_t>(end)].translation();
        const Vec3 pointing = rotate(rotationOf(model[static_cast<size_t>(end)]), aim);
        const Vec3 wanted = target - from;
        if (lengthSq(wanted) < 1e-10f) break;
        const Quat full = rotationBetween(pointing, wanted);
        const Quat part = normalize(slerp(Quat{}, full, share));
        const int b = bones[i];
        setModelRotation(s, pose, model, b, normalize(part * rotationOf(model[static_cast<size_t>(b)])));
        if (limits) applyJointLimit(s, pose, b);
    }
    return changedBones(before, pose);
}

Vec3 characterForward(const Skeleton& s) {
    const int left = s.human(HumanBone::LeftUpperLeg), right = s.human(HumanBone::RightUpperLeg);
    if (left < 0 || right < 0) return {0, 0, 1};
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, rest, model);
    const Vec3 side = unit3(model[static_cast<size_t>(left)].translation() - model[static_cast<size_t>(right)].translation(), {1, 0, 0});
    return unit3(cross3(side, Vec3{0, 1, 0}), {0, 0, 1});
}

std::vector<int> lookAtBones(const Skeleton& s, const RigControl& control) {
    const int bone = s.find(control.bone);
    if (bone < 0) return {};
    const int parent = s.bones[static_cast<size_t>(bone)].parent;
    if (parent >= 0) return {parent, bone};
    return {bone};
}

}  // namespace me::anim
