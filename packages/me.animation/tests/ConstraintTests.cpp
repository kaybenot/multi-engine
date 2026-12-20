// Tests of clip constraints (ClipConstraints.h): props with parent switches and IK channels baked into rotation
// keys. Included by AnimationTests.cpp (one test program, after RigTests.cpp and RetargetTests.cpp).
#include "me/animation/ClipConstraints.h"

namespace constraints {

using namespace me;
using namespace me::anim;

float distance(Vec3 a, Vec3 b) { return std::sqrt(lengthSq(a - b)); }

void testProps() {
    std::printf("clip constraints: a prop's parent switches\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    std::vector<BoneTransform> pose(s.bones.size());
    for (size_t i = 0; i < pose.size(); ++i) pose[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    const int hand = s.find("LeftHand"), arm = s.find("LeftArm");

    ClipProp sword;
    sword.model = 0x51;
    sword.name = "Sword";
    PropParent inHand;
    inHand.bone = "LeftHand";
    inHand.position = {0.1f, 0, 0};
    sword.parents.push_back(inHand);
    const Vec3 at0 = propTransform(sword, 0.0f, s, model).translation();
    CHECK(distance(at0, model[static_cast<size_t>(hand)].translation() + Vec3{0.1f, 0, 0}) < 1e-5f);

    // the arm lifts: the sword follows the hand
    std::vector<BoneTransform> lifted = pose;
    lifted[static_cast<size_t>(arm)].rotation = axisAngle({0, 0, 1}, 0.8f);
    std::vector<Mat34> liftedModel;
    localToModel(s, lifted, liftedModel);
    const Vec3 followed = propTransform(sword, 0.2f, s, liftedModel).translation();
    CHECK(distance(followed, liftedModel[static_cast<size_t>(hand)].point({0.1f, 0, 0})) < 1e-5f && followed.y > at0.y + 0.1f);

    // at 0.5 s it is let go (the character's space) where it is in the lifted pose; it stays there as the arm drops
    CHECK(setPropParent(sword, 0.5f, "", s, liftedModel) == 1);
    CHECK(distance(propTransform(sword, 0.5f, s, liftedModel).translation(), followed) < 1e-5f);
    CHECK(distance(propTransform(sword, 0.9f, s, model).translation(), followed) < 1e-5f);
    CHECK(propParentAt(sword, 0.4f)->bone == "LeftHand" && propParentAt(sword, 0.6f)->bone.empty());
    // moved while in the character's space: the switch's offset changes
    Mat34 moved = propTransform(sword, 0.7f, s, model);
    moved.m[1][3] += 0.2f;
    movePropAt(sword, 0.7f, moved, s, model);
    CHECK(near(propTransform(sword, 0.9f, s, model).translation().y, followed.y + 0.2f));
    CHECK(distance(propTransform(sword, 0.0f, s, model).translation(), at0) < 1e-5f);  // the hand's switch untouched

    // in the .clip
    ClipSource clip;
    clip.props.push_back(sword);
    IkChannel ik;
    ik.chain = "LeftArm";
    ik.target[0].setKey(0.0f, 0.5f);
    ik.blend.setKey(0.0f, 1.0f);
    clip.ik.push_back(ik);
    ClipSource back;
    CHECK(ClipSource::fromJson(clip.toJson(), back) && back.props.size() == 1 && back.props[0].parents.size() == 2 && back.ik.size() == 1);
    CHECK(back.props[0].model == 0x51 && back.props[0].name == "Sword" && back.props[0].parents[0].bone == "LeftHand" &&
          near(back.props[0].parents[1].time, 0.5f));
    CHECK(back.ik[0].chain == "LeftArm" && back.ik[0].target[0].keys.size() == 1 && near(back.ik[0].blend.evaluate(0.3f), 1.0f));
}

void testIkChannels() {
    std::printf("clip constraints: IK channels, live and baked\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    Rig rig;
    CHECK(makeRig(s, RigTemplate::Humanoid, rig));
    applyRig(rig, s);
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    const int hand = s.find("LeftHand"), arm = s.find("LeftArm");
    const Vec3 shoulder = bonePosition(s, rest, arm);
    const Vec3 target = shoulder + Vec3{0.3f, -0.15f, 0.25f};

    // a one-second clip where the hand is held at a point from 0.25 to 0.75 s (IK), FK before and after
    ClipSource clip;
    clip.length = 1.0f;
    clip.sampleRate = 30.0f;
    IkChannel c;
    c.chain = "LeftArm";
    for (int i = 0; i < 3; ++i) c.target[i].setKey(0.25f, (&target.x)[i]);
    c.blend.setKey(0.2f, 0.0f);
    c.blend.setKey(0.25f, 1.0f);
    c.blend.setKey(0.75f, 1.0f);
    c.blend.setKey(0.8f, 0.0f);
    for (CurveKey& k : c.blend.keys) k.interpolation = Interpolation::Linear;
    clip.ik.push_back(c);
    CHECK(findIkChannel(clip, "LeftArm") == &clip.ik[0] && findIkChannel(clip, "RightArm") == nullptr);

    std::vector<BoneTransform> pose = rest;
    applyIkChannels(clip.ik, s, rig, 0.5f, pose);
    CHECK(distance(bonePosition(s, pose, hand), target) < 2e-3f);
    pose = rest;
    applyIkChannels(clip.ik, s, rig, 0.0f, pose);  // blend 0: the FK pose
    CHECK(distance(bonePosition(s, pose, hand), bonePosition(s, rest, hand)) < 1e-5f);

    // baked: the compiled clip (bones only) holds the hand there; outside the range it is the FK pose
    const int keys = bakeIkChannels(clip, s, rig);
    CHECK(keys > 0 && clip.findBone("LeftArm", BoneChannel::Rotation) >= 0 && clip.findBone("LeftForeArm", BoneChannel::Rotation) >= 0);
    CHECK(clip.findBone("LeftHand", BoneChannel::Rotation) < 0);  // the chain's end keeps its own rotation
    AnimationClip compiled;
    CHECK(compileClip(clip, compiled));
    const std::vector<int> map = mapTracks(compiled, s);
    for (float t : {0.3f, 0.5f, 0.7f}) {
        sampleClip(compiled, map, s, t, false, pose);
        CHECK(distance(bonePosition(s, pose, hand), target) < 0.01f);
    }
    sampleClip(compiled, map, s, 0.05f, false, pose);
    CHECK(distance(bonePosition(s, pose, hand), bonePosition(s, rest, hand)) < 0.01f);
    // the channel stays for editing, and baking again gives the same keys (blend 1 does not depend on the FK pose)
    CHECK(clip.ik.size() == 1);
    const ClipSource once = clip;
    bakeIkChannels(clip, s, rig);
    AnimationClip again;
    CHECK(compileClip(clip, again));
    std::vector<BoneTransform> a(s.bones.size()), b(s.bones.size());
    sampleClip(compiled, map, s, 0.5f, false, a);
    sampleClip(again, mapTracks(again, s), s, 0.5f, false, b);
    CHECK(distance(bonePosition(s, a, hand), bonePosition(s, b, hand)) < 2e-3f);
}

void run() {
    testProps();
    testIkChannels();
}

}  // namespace constraints
