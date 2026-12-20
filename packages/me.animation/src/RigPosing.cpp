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

}  // namespace me::anim
