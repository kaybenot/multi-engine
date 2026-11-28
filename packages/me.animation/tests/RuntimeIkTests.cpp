// Tests of the run-time IK (RuntimeIk.h: AnimationIk goals, an action's AnimationAim) on the procedural person of
// RetargetTests.cpp.
#include "me/animation/RuntimeIk.h"

namespace runtimeik {

using namespace me;
using namespace me::anim;

std::vector<BoneTransform> restPose(const Skeleton& s) {
    std::vector<BoneTransform> local(s.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = s.bones[i].rest;
    return local;
}

Vec3 at(const std::vector<Mat34>& m, int bone) { return m[static_cast<size_t>(bone)].translation(); }

void testGoals() {
    std::printf("run-time IK: goals and weights\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    std::vector<BoneTransform> local = restPose(s), scratch;
    std::vector<Mat34> m;
    localToModel(s, local, m);
    const int foot = s.find("LeftFoot"), hip = s.find("LeftUpLeg");
    const Vec3 rest = at(m, foot);
    IkGoalSolve g;
    g.solver = kAnimationIkTwoBone;
    g.bone = foot;
    g.target = at(m, hip) + Vec3{0, -0.7f, -0.3f};
    g.pole = at(m, hip) + Vec3{0, -0.5f, -1.0f};
    g.hasPole = true;
    g.weight = 1.0f;
    CHECK(applyIkGoal(s, local, scratch, m, g));
    localToModel(s, local, m);
    CHECK(near(at(m, foot), g.target, 1e-3f));
    // half the weight: between the clip's place and the target, the lengths kept
    local = restPose(s);
    g.weight = 0.5f;
    CHECK(applyIkGoal(s, local, scratch, m, g));
    localToModel(s, local, m);
    const float before = std::sqrt(distanceSq(rest, g.target)), now = std::sqrt(distanceSq(at(m, foot), g.target));
    CHECK(now > 0.05f && now < before - 0.05f);
    CHECK(near(std::sqrt(distanceSq(at(m, s.find("LeftLeg")), at(m, hip))), 0.5f, 1e-4f));
    // no pole: bends the way the pose bends (rest: straight; the solver still reaches)
    local = restPose(s);
    g.weight = 1.0f;
    g.hasPole = false;
    CHECK(applyIkGoal(s, local, scratch, m, g));
    localToModel(s, local, m);
    CHECK(near(at(m, foot), g.target, 2e-3f));
    // a chain: the hand from the spine
    local = restPose(s);
    IkGoalSolve c;
    c.solver = kAnimationIkChain;
    c.bone = s.find("LeftHand");
    c.chain = 4;  // LeftForeArm, LeftArm, Spine1, Spine
    c.target = {0.4f, 1.6f, -0.3f};
    c.weight = 1.0f;
    CHECK(applyIkGoal(s, local, scratch, m, c));
    localToModel(s, local, m);
    CHECK(std::sqrt(distanceSq(at(m, c.bone), c.target)) < 3e-3f);
    // the bones above the chain do not move
    CHECK(near(at(m, s.find("Hips")), {0, 1.0f, 0}));
    // off / unknown bone: nothing
    local = restPose(s);
    c.bone = -1;
    CHECK(!applyIkGoal(s, local, scratch, m, c));
    c.bone = s.find("LeftHand");
    c.weight = 0.0f;
    CHECK(!applyIkGoal(s, local, scratch, m, c));
    CHECK(defaultIkChain(kAnimationIkTwoBone) == 2 && defaultIkChain(kAnimationIkChain) == 3 && defaultIkChain(kAnimationIkAim) == 1);
}

void testAimGoal() {
    std::printf("run-time IK: aim (a head looking at a point)\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    std::vector<BoneTransform> local = restPose(s), scratch;
    std::vector<Mat34> m;
    IkGoalSolve g;
    g.solver = kAnimationIkAim;
    g.bone = s.find("Head");
    g.chain = 3;  // Spine1, Neck, Head
    g.axis = {0, 0, -1};  // the face: forward
    g.target = {1.0f, 2.5f, -1.0f};
    g.weight = 1.0f;
    CHECK(applyIkGoal(s, local, scratch, m, g));
    localToModel(s, local, m);
    const Mat34& head = m[static_cast<size_t>(g.bone)];
    const Vec3 looks = rotate(rotationOf(head), g.axis);
    const Vec3 want = normalize(g.target - head.translation());
    CHECK(dot(looks, want) > 0.9998f);  // within ~1 degree
    // the turn is spread: the spine turned too, the hips not
    CHECK(!near(at(m, s.find("Neck")), {0, 1.6f, 0}, 1e-3f));
    CHECK(near(at(m, s.find("Spine1")), {0, 1.35f, 0}, 1e-4f));
}

void testAimPose() {
    std::printf("run-time IK: an action's aim turns the chain about its joints\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    std::vector<BoneTransform> local = restPose(s);
    std::vector<Mat34> m;
    localToModel(s, local, m);
    const int bones[2] = {s.find("Spine"), s.find("Spine1")};
    const float weights[2] = {0.4f, 0.6f};
    const float pitch = -0.6f, yaw = 0.3f;
    // what me.actions does to a point of a swept volume: each joint in turn, the points below it follow
    Vec3 joints[2] = {at(m, bones[0]), at(m, bones[1])};
    Vec3 hand = at(m, s.find("RightHand"));
    for (int i = 0; i < 2; ++i) {
        const Quat r = aimBoneRotation(pitch, yaw, weights[i]);
        hand = joints[i] + rotate(r, hand - joints[i]);
        for (int k = i + 1; k < 2; ++k) joints[k] = joints[i] + rotate(r, joints[k] - joints[i]);
    }
    applyAimPose(s, local, m, bones, weights, 2, pitch, yaw);
    localToModel(s, local, m);
    CHECK(near(at(m, s.find("RightHand")), hand, 1e-4f));
    // down: the hand lower than at rest; the whole rotation is the sum of the weights
    CHECK(at(m, s.find("RightHand")).y < 1.55f);
    CHECK(sameRotation(aimBoneRotation(pitch, yaw, 1.0f), quatFromYawPitchRoll(yaw, pitch)));
    CHECK(sameRotation(aimBoneRotation(pitch, yaw, 0.0f), Quat{}));
}

void run() {
    testGoals();
    testAimGoal();
    testAimPose();
}

}  // namespace runtimeik
