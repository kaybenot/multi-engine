// Tests of retargeting, IK and BVH (Retarget.h, IkSolvers.h, Bvh.h) on procedural skeletons: no files
// with a license are needed. Included by AnimationTests.cpp (one test program).
#include "me/animation/Bvh.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/PoseTools.h"
#include "me/animation/Retarget.h"

namespace retarget {

using namespace me;
using namespace me::anim;

constexpr float kDeg = 0.0174532925f;

struct Names {
    const char *hips, *spine, *chest, *neck, *head;
    const char *upperArm, *lowerArm, *hand, *upperLeg, *lowerLeg, *foot;  // with %c for the side
};

// A person: arms out to the sides (T-pose, armDown 0) or lowered by armDown degrees (A-pose); legs of a length.
Skeleton makeHuman(const Names& n, float armDown, float leg, bool sideSuffix) {
    Skeleton s;
    auto add = [&](std::string name, int parent, Vec3 at, Quat rot = {}) {
        Bone b;
        b.name = std::move(name);
        b.nameHash = nameHash(b.name);
        b.parent = parent;
        b.rest.translation = at;
        b.rest.rotation = rot;
        s.bones.push_back(b);
        return static_cast<int>(s.bones.size()) - 1;
    };
    auto sided = [&](const char* base, bool left) {
        std::string name = base;
        if (sideSuffix) return name + (left ? "_l" : "_r");
        return std::string(left ? "Left" : "Right") + name;
    };
    const int hips = add(n.hips, -1, {0, leg, 0});
    const int spine = add(n.spine, hips, {0, 0.15f, 0});
    const int chest = add(n.chest, spine, {0, 0.2f, 0});
    const int neck = add(n.neck, chest, {0, 0.25f, 0});
    add(n.head, neck, {0, 0.1f, 0});
    for (bool left : {true, false}) {
        const float sx = left ? 1.0f : -1.0f;
        // the arm points along +x (left) / -x (right) of its own space; A-pose: turned down around Z
        const Quat down = axisAngle({0, 0, 1}, -sx * armDown * kDeg);
        const int upper = add(sided(n.upperArm, left), chest, {sx * 0.2f, 0.2f, 0}, down);
        const int lower = add(sided(n.lowerArm, left), upper, {sx * 0.3f, 0, 0});
        add(sided(n.hand, left), lower, {sx * 0.25f, 0, 0});
        const int ul = add(sided(n.upperLeg, left), hips, {sx * 0.1f, 0, 0});
        const int ll = add(sided(n.lowerLeg, left), ul, {0, -leg * 0.5f, 0});
        add(sided(n.foot, left), ll, {0, -leg * 0.5f, 0});
    }
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, rest, model);
    for (size_t i = 0; i < s.bones.size(); ++i) s.bones[i].inverseBind = inverse(model[i]);
    return s;
}

const Names kMixamo{"Hips", "Spine", "Spine1", "Neck", "Head", "Arm", "ForeArm", "Hand", "UpLeg", "Leg", "Foot"};
const Names kUnreal{"pelvis", "spine_01", "spine_02", "neck_01", "head", "upperarm", "lowerarm", "hand", "thigh", "calf", "foot"};

// A clip of a skeleton: every bone at its rest, except what `pose` changes (frame 0 and frame 1).
AnimationClip clipOf(const Skeleton& s, const std::function<void(std::vector<BoneTransform>&, int frame)>& pose) {
    AnimationClip c;
    c.name = "Test";
    c.nameHash = nameHash(c.name);
    c.duration = 1.0f;
    c.sampleRate = 1.0f;
    c.frameCount = 2;
    std::vector<std::vector<BoneTransform>> frames(2);
    for (int f = 0; f < 2; ++f) {
        frames[static_cast<size_t>(f)].resize(s.bones.size());
        for (size_t b = 0; b < s.bones.size(); ++b) frames[static_cast<size_t>(f)][b] = s.bones[b].rest;
        pose(frames[static_cast<size_t>(f)], f);
    }
    for (size_t b = 0; b < s.bones.size(); ++b) {
        AnimationTrack t;
        t.bone = s.bones[b].name;
        t.boneHash = s.bones[b].nameHash;
        for (int f = 0; f < 2; ++f) {
            t.translations.push_back(frames[static_cast<size_t>(f)][b].translation);
            t.rotations.push_back(frames[static_cast<size_t>(f)][b].rotation);
        }
        t.scales = {{1, 1, 1}};
        c.tracks.push_back(std::move(t));
    }
    return c;
}

std::vector<Mat34> posed(const AnimationClip& c, const Skeleton& s, float time) {
    std::vector<BoneTransform> pose;
    sampleClip(c, mapTracks(c, s), s, time, false, pose);
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    return model;
}

Vec3 dirOf(const std::vector<Mat34>& m, const Skeleton& s, const char* from, const char* to) {
    const Vec3 d = m[static_cast<size_t>(s.find(to))].translation() - m[static_cast<size_t>(s.find(from))].translation();
    const float l = std::sqrt(lengthSq(d));
    return d * (1.0f / l);
}

void testNames() {
    std::printf("bone names, humanoid detection\n");
    CHECK(normalizeBoneName("mixamorig:LeftArm") == "arm.l");
    CHECK(normalizeBoneName("upperarm_l") == "upperarm.l");
    CHECK(normalizeBoneName("DEF-thigh.R") == "thigh.r");
    CHECK(normalizeBoneName("J_Bip_L_UpperArm") == "upperarm.l");
    CHECK(normalizeBoneName("Left_Arm") == normalizeBoneName("LeftArm"));
    const Skeleton mixamo = makeHuman(kMixamo, 0, 1.0f, false), ue = makeHuman(kUnreal, 0, 1.0f, true);
    const Humanoid hm = detectHumanoid(mixamo), hu = detectHumanoid(ue);
    CHECK(hm.complete() && hu.complete());
    CHECK(hm[HumanBone::LeftUpperArm] == "LeftArm" && hm[HumanBone::LeftLowerLeg] == "LeftLeg" && hm[HumanBone::Chest] == "Spine1");
    CHECK(hu[HumanBone::LeftUpperArm] == "upperarm_l" && hu[HumanBone::RightUpperLeg] == "thigh_r" && hu[HumanBone::Hips] == "pelvis");
    CHECK(Humanoid::fromJson(hm.toJson()).bones == hm.bones);
    // names mode fills itself in where the names agree after normalizing
    const Skeleton m2 = makeHuman(kMixamo, 0, 1.0f, false);
    CHECK(autoMapNames(mixamo, m2).size() == mixamo.bones.size());
}

void testPoses() {
    std::printf("retarget: T-pose -> A-pose, hips, feet\n");
    const Skeleton t = makeHuman(kMixamo, 0, 1.0f, false);    // the source: a T-pose, legs 1 m
    const Skeleton a = makeHuman(kUnreal, 45, 0.5f, true);    // the target: an A-pose, legs 0.5 m
    RetargetProfile profile;
    profile.mode = RetargetMode::Humanoid;
    // the source stands in its rest pose (arms out), its left arm then lowered 90 degrees; the hips move 1 m forward
    const AnimationClip clip = clipOf(t, [&](std::vector<BoneTransform>& p, int frame) {
        if (frame == 1) {
            p[static_cast<size_t>(t.find("LeftArm"))].rotation = axisAngle({0, 0, 1}, -90 * kDeg);
            p[static_cast<size_t>(t.find("Hips"))].translation = Vec3{0, 1.0f, -1.0f};
        }
    });
    AnimationClip out;
    std::string error;
    CHECK(retargetClip(clip, t, a, profile, out, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    const auto m0 = posed(out, a, 0.0f), m1 = posed(out, a, 1.0f);
    // the arms where the source's are in the world: out to the sides (not the target's A-pose)
    const Vec3 left0 = dirOf(m0, a, "upperarm_l", "hand_l"), right0 = dirOf(m0, a, "upperarm_r", "hand_r");
    std::printf("  rest: left arm (%.2f %.2f %.2f), right arm (%.2f %.2f %.2f)\n", left0.x, left0.y, left0.z, right0.x, right0.y, right0.z);
    CHECK(near(left0, {1, 0, 0}, 0.01f) && near(right0, {-1, 0, 0}, 0.01f));
    const Vec3 left1 = dirOf(m1, a, "upperarm_l", "hand_l");
    CHECK(near(left1, {0, -1, 0}, 0.01f));  // lowered
    // the hips moved half as far: the legs are half as long
    const Vec3 hips = m1[static_cast<size_t>(a.find("pelvis"))].translation();
    std::printf("  hips at (%.3f %.3f %.3f)\n", hips.x, hips.y, hips.z);
    CHECK(near(hips, {0, 0.5f, -0.5f}, 1e-3f));
    // feet with IK: where the source's are relative to the hips, scaled (the source's left leg forward)
    const AnimationClip kick = clipOf(t, [&](std::vector<BoneTransform>& p, int frame) {
        if (frame == 1) p[static_cast<size_t>(t.find("LeftUpLeg"))].rotation = axisAngle({1, 0, 0}, 40 * kDeg);
    });
    profile.footIk = true;
    CHECK(retargetClip(kick, t, a, profile, out, &error));
    const auto sk = posed(kick, t, 1.0f), dk = posed(out, a, 1.0f);
    const Vec3 srcFoot = sk[static_cast<size_t>(t.find("LeftFoot"))].translation() - sk[static_cast<size_t>(t.find("Hips"))].translation();
    const Vec3 dstFoot = dk[static_cast<size_t>(a.find("foot_l"))].translation() - dk[static_cast<size_t>(a.find("pelvis"))].translation();
    CHECK(near(dstFoot, srcFoot * 0.5f, 0.01f));
    profile.footIk = false;
    // the reverse: an A-pose source keeps its arms down on a T-pose target
    const AnimationClip still = clipOf(a, [](std::vector<BoneTransform>&, int) {});
    CHECK(retargetClip(still, a, t, profile, out, &error));
    const Vec3 down = dirOf(posed(out, t, 0.0f), t, "LeftArm", "LeftHand");
    CHECK(near(down, {std::cos(45 * kDeg), -std::sin(45 * kDeg), 0}, 0.01f));
    // names mode between two skeletons with the same names: a copy of the rotations
    const Skeleton t2 = makeHuman(kMixamo, 0, 1.0f, false);
    profile.mode = RetargetMode::Names;
    CHECK(retargetClip(clip, t, t2, profile, out, &error));
    CHECK(near(dirOf(posed(out, t2, 1.0f), t2, "LeftArm", "LeftHand"), {0, -1, 0}, 0.01f));
}

void testIk() {
    std::printf("IK: two-bone, FABRIK, CCD\n");
    const Skeleton s = makeHuman(kMixamo, 0, 1.0f, false);
    std::vector<BoneTransform> local(s.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = s.bones[i].rest;
    const int ul = s.find("LeftUpLeg"), ll = s.find("LeftLeg"), foot = s.find("LeftFoot");
    std::vector<Mat34> m;
    localToModel(s, local, m);
    const Vec3 hip = m[static_cast<size_t>(ul)].translation();
    const Vec3 target = hip + Vec3{0, -0.7f, -0.3f};  // the foot up and forward: the knee bends
    CHECK(solveTwoBone(s, local, ul, ll, foot, target, hip + Vec3{0, -0.5f, -1.0f}));
    localToModel(s, local, m);
    CHECK(near(m[static_cast<size_t>(foot)].translation(), target, 1e-3f));
    CHECK(m[static_cast<size_t>(ll)].translation().z < hip.z - 0.05f);  // the knee towards the pole (forward)
    CHECK(near(std::sqrt(distanceSq(m[static_cast<size_t>(ll)].translation(), hip)), 0.5f, 1e-4f));  // lengths kept
    // a chain of the spine and the arm: FABRIK and CCD reach a point
    const std::vector<int> chain = boneChain(s, s.find("Spine"), s.find("LeftHand"));
    CHECK(chain.size() == 5);
    for (auto solve : {solveFabrik, solveCcd}) {
        for (size_t i = 0; i < local.size(); ++i) local[i] = s.bones[i].rest;
        const float left = solve(s, local, chain, Vec3{0.4f, 1.6f, -0.3f}, 32, 1e-3f, true);
        CHECK(left < 2e-3f);
    }
}

void testChains() {
    std::printf("retarget: chains 6 -> 9 bones\n");
    auto tentacle = [](const char* prefix, int bones, float length) {
        Skeleton s;
        for (int i = 0; i < bones; ++i) {
            Bone b;
            b.name = std::string(prefix) + std::to_string(i);
            b.nameHash = nameHash(b.name);
            b.parent = i - 1;
            b.rest.translation = i == 0 ? Vec3{} : Vec3{0, length / static_cast<float>(bones), 0};
            s.bones.push_back(b);
        }
        return s;
    };
    const Skeleton src = tentacle("A", 6, 1.2f), dst = tentacle("B", 9, 0.9f);
    // every source bone bends 10 degrees: 60 in all, a curl
    const AnimationClip curl = clipOf(src, [](std::vector<BoneTransform>& p, int frame) {
        for (BoneTransform& b : p) b.rotation = axisAngle({0, 0, 1}, frame == 1 ? 10 * kDeg : 0.0f);
    });
    RetargetProfile profile;
    profile.mode = RetargetMode::Chains;
    profile.sourceChains = {{"Tentacle", "A0", "A5"}};
    profile.targetChains = {{"Tentacle", "B0", "B8"}};
    profile.chains = {{"Tentacle", "Tentacle"}};
    AnimationClip out;
    std::string error;
    CHECK(retargetClip(curl, src, dst, profile, out, &error));
    // the tip's direction: turned by the same 60 degrees in all
    const std::vector<Mat34> m = posed(out, dst, 1.0f);
    const Quat tip = rotationOf(m[8]);
    const float angle = std::atan2(-rotate(tip, {0, 1, 0}).x, rotate(tip, {0, 1, 0}).y) / kDeg;
    std::printf("  the tip turned %.2f degrees (the source's chain 60)\n", angle);
    CHECK(near(angle, 60.0f, 0.5f));
    // with IK the end goes where the source's does, scaled by the lengths (0.9 / 1.2)
    profile.chains[0].ik = true;
    CHECK(retargetClip(curl, src, dst, profile, out, &error));
    const std::vector<Mat34> s1 = posed(curl, src, 1.0f), d1 = posed(out, dst, 1.0f);
    const Vec3 want = (s1[5].translation() - s1[0].translation()) * 0.75f;
    CHECK(near(d1[8].translation() - d1[0].translation(), want, 0.02f));
    // the profile in JSON
    RetargetProfile back;
    CHECK(RetargetProfile::fromJson(profile.toJson(), back) && back.mode == RetargetMode::Chains && back.chains.size() == 1 && back.chains[0].ik &&
          back.targetChains[0].end == "B8");
}

void testBvh() {
    std::printf("BVH\n");
    const char* text = R"(HIERARCHY
ROOT Hips
{
  OFFSET 0 90 0
  CHANNELS 6 Xposition Yposition Zposition Zrotation Xrotation Yrotation
  JOINT Chest
  {
    OFFSET 0 10 0
    CHANNELS 3 Zrotation Xrotation Yrotation
    End Site
    {
      OFFSET 0 20 0
    }
  }
}
MOTION
Frames: 3
Frame Time: 0.5
0 90 0 0 0 0 0 0 0
0 90 50 0 0 0 30 20 0
0 90 100 0 0 0 0 0 90
)";
    BvhSettings settings;  // centimeters -> meters
    BvhResult r;
    std::string error;
    CHECK(parseBvh(text, settings, r, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    CHECK(r.skeleton.bones.size() == 3 && r.skeleton.find("Chest_End") == 2 && r.fileFrames == 3);
    CHECK(near(r.skeleton.bones[1].rest.translation, {0, 0.1f, 0}) && near(r.skeleton.bones[0].rest.translation, {0, 0.9f, 0}));
    CHECK(near(r.clip.duration, 1.0f) && r.clip.frameCount == 31);
    std::vector<BoneTransform> pose;
    const auto map = mapTracks(r.clip, r.skeleton);
    sampleClip(r.clip, map, r.skeleton, 0.5f, false, pose);
    CHECK(near(pose[0].translation, {0, 0.9f, 0.5f}, 1e-4f));  // the root's position channels, in meters
    // the channels' order: Z then X (then Y) as the file lists them
    const Quat expected = normalize(axisAngle({0, 0, 1}, 30 * kDeg) * axisAngle({1, 0, 0}, 20 * kDeg));
    CHECK(sameRotation(pose[1].rotation, expected));
    CHECK(!sameRotation(pose[1].rotation, normalize(axisAngle({1, 0, 0}, 20 * kDeg) * axisAngle({0, 0, 1}, 30 * kDeg))));
    // a frame as the rest pose (frame 2: the chest turned 90 degrees around Y)
    settings.restFrame = 2;
    CHECK(parseBvh(text, settings, r, &error));
    CHECK(sameRotation(r.skeleton.bones[1].rest.rotation, axisAngle({0, 1, 0}, 90 * kDeg)));
    // broken files say why
    CHECK(!parseBvh("HIERARCHY\nROOT A\n{\n OFFSET 0 0 0\n CHANNELS 3 Xrotation Yrotation Zrotation\n}\nMOTION\nFrames: 2\nFrame Time: 0.1\n0 0 0\n", settings, r, &error));
    CHECK(error.find("fewer values") != std::string::npos);
}

bool nearQ(Quat a, Quat b, float eps) { return 1.0f - std::abs(dot(a, b)) < eps; }

void testPoseTools() {
    std::printf("poses: mirror, library\n");
    for (bool suffix : {false, true}) {
        const Skeleton s = makeHuman(suffix ? kUnreal : kMixamo, 30, 1.0f, suffix);
        const Names& n = suffix ? kUnreal : kMixamo;
        auto side = [&](const char* base, bool left) { return suffix ? std::string(base) + (left ? "_l" : "_r") : std::string(left ? "Left" : "Right") + base; };
        // partners by names alone and by a humanoid description
        const Humanoid h = detectHumanoid(s);
        for (const Humanoid* hp : {static_cast<const Humanoid*>(nullptr), &h}) {
            const std::vector<int> map = mirrorMap(s, hp);
            CHECK(map[static_cast<size_t>(s.find(side(n.upperArm, true)))] == s.find(side(n.upperArm, false)));
            CHECK(map[static_cast<size_t>(s.find(side(n.foot, false)))] == s.find(side(n.foot, true)));
            CHECK(map[static_cast<size_t>(s.find(n.spine))] == s.find(n.spine));
        }
        const std::vector<int> map = mirrorMap(s, &h);
        std::vector<BoneTransform> pose(s.bones.size());
        for (size_t i = 0; i < pose.size(); ++i) pose[i] = s.bones[i].rest;
        // the left arm raised forward, the spine turned, the hips moved to the left
        const size_t la = static_cast<size_t>(s.find(side(n.upperArm, true))), sp = static_cast<size_t>(s.find(n.spine));
        pose[la].rotation = normalize(s.bones[la].rest.rotation * axisAngle({0, 1, 0}, 50 * kDeg));
        pose[sp].rotation = axisAngle({0, 1, 0}, 20 * kDeg);
        pose[0].translation = pose[0].translation + Vec3{0.3f, 0, 0.1f};
        std::vector<BoneTransform> mirrored, back;
        mirrorPose(s, map, pose, mirrored);
        std::vector<Mat34> m, mm;
        localToModel(s, pose, m);
        localToModel(s, mirrored, mm);
        // every joint lands where its partner's mirror image is
        float worst = 0.0f;
        for (size_t b = 0; b < s.bones.size(); ++b) {
            const Vec3 p = m[static_cast<size_t>(map[b])].translation();
            const Vec3 q = mm[b].translation();
            worst = std::max(worst, std::sqrt(distanceSq(q, Vec3{-p.x, p.y, p.z})));
        }
        std::printf("  %s: joints off their mirror image by %.5f m\n", suffix ? "_l/_r" : "Left/Right", worst);
        CHECK(worst < 1e-4f);
        // twice: the pose again
        mirrorPose(s, map, mirrored, back);
        float diff = 0.0f;
        for (size_t b = 0; b < s.bones.size(); ++b) diff = std::max(diff, 1.0f - std::abs(dot(back[b].rotation, pose[b].rotation)));
        CHECK(diff < 1e-5f && near(back[0].translation, pose[0].translation, 1e-5f));
        // a library: captured, written, read, blended half way
        PoseLibrary lib;
        lib.skeleton = 42;
        lib.poses.push_back(capturePose("Reach", s, pose));
        lib.poses.push_back(capturePose("Arm only", s, pose, {static_cast<int>(la)}));
        PoseLibrary read;
        CHECK(PoseLibrary::fromJson(lib.toJson(), read) && read.skeleton == 42 && read.poses.size() == 2 && read.poses[1].bones.size() == 1);
        std::vector<BoneTransform> blended(s.bones.size());
        for (size_t i = 0; i < blended.size(); ++i) blended[i] = s.bones[i].rest;
        blendPose(s, read.poses[1], 0.5f, blended);
        CHECK(nearQ(blended[la].rotation, slerp(s.bones[la].rest.rotation, pose[la].rotation, 0.5f), 1e-6f));
        CHECK(nearQ(blended[sp].rotation, s.bones[sp].rest.rotation, 1e-7f));  // not in the pose: untouched
        blendPose(s, read.poses[0], 1.0f, blended);
        CHECK(near(blended[0].translation, pose[0].translation, 1e-5f));
    }
}

void run() {
    testNames();
    testPoses();
    testIk();
    testChains();
    testBvh();
    testPoseTools();
}

}  // namespace retarget
