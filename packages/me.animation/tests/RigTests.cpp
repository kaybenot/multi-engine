// Tests of rigs and joint limits (JointLimits.h, Rig.h, .skel v2, constrained IK) on the procedural humans of
// RetargetTests.cpp. Included by AnimationTests.cpp after RetargetTests.cpp (one test program).
#include "me/animation/HitCapsules.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/JointLimits.h"
#include "me/animation/Retarget.h"
#include "me/animation/Rig.h"
#include "me/animation/RigPosing.h"
#include "me/animation/PoseTools.h"

#include "BinaryIO.h"

namespace rig {

using namespace me;
using namespace me::anim;
using retarget::kDeg;

float angleOf(Quat q) { return 2.0f * std::acos(std::fmin(std::fabs(q.w), 1.0f)); }
Vec3 unit3(Vec3 v) {
    const float l = std::sqrt(lengthSq(v));
    return l > 1e-9f ? v * (1.0f / l) : Vec3{};
}

void testLimits() {
    std::printf("joint limits: hinge, ball, locks\n");
    // a hinge about +X from 0 to 90 degrees
    JointLimit h;
    h.type = JointType::Hinge;
    h.axis = {1, 0, 0};
    h.minAngle = 0;
    h.maxAngle = 90 * kDeg;
    const Quat rest{};
    CHECK(sameRotation(limitRotation(h, rest, axisAngle({1, 0, 0}, 45 * kDeg)), axisAngle({1, 0, 0}, 45 * kDeg)));
    CHECK(sameRotation(limitRotation(h, rest, axisAngle({1, 0, 0}, 120 * kDeg)), axisAngle({1, 0, 0}, 90 * kDeg)));
    CHECK(sameRotation(limitRotation(h, rest, axisAngle({1, 0, 0}, -30 * kDeg)), Quat{}));
    CHECK(sameRotation(limitRotation(h, rest, axisAngle({0, 0, 1}, 40 * kDeg)), Quat{}));  // off the hinge's axis: nothing left
    CHECK(atLimit(h, rest, axisAngle({1, 0, 0}, 90 * kDeg)) && !atLimit(h, rest, axisAngle({1, 0, 0}, 45 * kDeg)));
    // limits are relative to the rest rotation
    const Quat bent = axisAngle({0, 1, 0}, 90 * kDeg);
    CHECK(sameRotation(limitRotation(h, bent, bent * axisAngle({1, 0, 0}, 120 * kDeg)), bent * axisAngle({1, 0, 0}, 90 * kDeg)));

    // a ball along +Y: a 30 x 60 degree cone (30 towards +X), twist -10..10
    JointLimit b;
    b.type = JointType::Ball;
    b.axis = {0, 1, 0};
    b.swingAxis = {1, 0, 0};
    b.swing[0] = 30 * kDeg;
    b.swing[1] = 60 * kDeg;
    b.twistMin = -10 * kDeg;
    b.twistMax = 10 * kDeg;
    auto direction = [&](Quat q) { return rotate(q, {0, 1, 0}); };
    auto swingAngle = [&](Quat q) { return std::acos(std::clamp(direction(q).y, -1.0f, 1.0f)); };
    // towards +X (turn about Z) the cone is 30 degrees, towards +Z (turn about X) 60
    CHECK(near(swingAngle(limitRotation(b, rest, axisAngle({0, 0, -1}, 50 * kDeg))), 30 * kDeg, 1e-3f));
    CHECK(near(swingAngle(limitRotation(b, rest, axisAngle({1, 0, 0}, 50 * kDeg))), 50 * kDeg, 1e-3f));
    CHECK(near(swingAngle(limitRotation(b, rest, axisAngle({1, 0, 0}, 80 * kDeg))), 60 * kDeg, 1e-3f));
    // the direction keeps its heading when clamped (only the angle shrinks)
    const Vec3 d = direction(limitRotation(b, rest, axisAngle({0, 0, -1}, 50 * kDeg)));
    CHECK(d.x > 0 && near(d.z, 0.0f, 1e-4f));
    // twist clamped, swing untouched
    Quat swing, twist;
    swingTwist(limitRotation(b, rest, axisAngle({0, 1, 0}, 40 * kDeg)), {0, 1, 0}, swing, twist);
    CHECK(near(twistAngle(twist, {0, 1, 0}), 10 * kDeg, 1e-3f) && angleOf(swing) < 1e-3f);
    CHECK(near(twistAngle(axisAngle({0, 1, 0}, -170 * kDeg), {0, 1, 0}), -170 * kDeg, 1e-3f));
    // a free joint with a locked axis: no turn about it
    JointLimit l;
    l.lockRotation[1] = true;
    l.lockTranslation[0] = true;
    CHECK(l.any() && !JointLimit{}.any());
    swingTwist(limitRotation(l, rest, axisAngle({0, 1, 0}, 40 * kDeg) * axisAngle({1, 0, 0}, 20 * kDeg)), {0, 1, 0}, swing, twist);
    CHECK(angleOf(twist) < 1e-3f);
    CHECK(near(limitTranslation(l, {1, 2, 3}, {5, 6, 7}), Vec3{1, 6, 7}));
}

void testSkeletonFile() {
    std::printf(".skel v3: profile, chains, limits, hit capsules\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    setHumanoid(s, detectHumanoid(s));
    CHECK(s.hasHumanoid() && s.human(HumanBone::LeftLowerArm) == s.find("LeftForeArm"));
    s.chains.push_back({"Tail", "Spine", "Head"});
    s.limits.assign(s.bones.size(), JointLimit{});
    JointLimit& elbow = s.limits[static_cast<size_t>(s.find("LeftForeArm"))];
    elbow.type = JointType::Hinge;
    elbow.axis = {0, 1, 0};
    elbow.minAngle = -0.1f;
    elbow.maxAngle = 2.5f;
    elbow.lockTranslation[2] = true;
    elbow.stiffness = 0.5f;
    elbow.swingAxis = {0, 0, 1};
    s.capsules.push_back({s.find("Head"), {0, 0.1f, 0}, {0, 0.2f, 0}, 0.12f});
    s.autoCapsules = false;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_rig_tests";
    std::filesystem::create_directories(dir);
    CHECK(writeSkeleton(dir / "a.skel", s));
    Skeleton r;
    CHECK(readSkeleton(dir / "a.skel", r));
    CHECK(r.bones.size() == s.bones.size() && r.humanoid == s.humanoid);
    CHECK(r.chains.size() == 1 && r.chains[0].name == "Tail" && r.chains[0].end == "Head");
    const JointLimit* e = r.limit(r.find("LeftForeArm"));
    CHECK(e && e->type == JointType::Hinge && near(e->maxAngle, 2.5f) && e->lockTranslation[2] && !e->lockTranslation[0] && near(e->stiffness, 0.5f));
    CHECK(e && near(e->swingAxis, Vec3{0, 0, 1}));
    CHECK(r.capsules.size() == 1 && r.capsules[0].bone == s.find("Head") && near(r.capsules[0].b, Vec3{0, 0.2f, 0}) && near(r.capsules[0].radius, 0.12f) && !r.autoCapsules);
    CHECK(skeletonFileVersion(dir / "a.skel") == kSkeletonFileVersion && skeletonFileVersion(dir / "missing.skel") == 0);
    CHECK(!r.limit(r.find("RightForeArm")) && !r.limit(-1) && !r.limit(9999));
    CHECK(humanoidOf(r)[HumanBone::LeftHand] == "LeftHand");
    // a version 1 file (no profile, no limits) still reads; humanoidOf finds the bones by name
    Writer w;
    w.u32(0x4B53454D);
    w.u32(1);
    w.u32(static_cast<uint32_t>(s.bones.size()));
    for (const Bone& b : s.bones) {
        w.str(b.name);
        w.i32(b.parent);
        w.transform(b.rest);
        w.raw(&b.inverseBind, sizeof(Mat34));
        w.vec3(b.boundsMin);
        w.vec3(b.boundsMax);
    }
    CHECK(w.save(dir / "v1.skel", nullptr));
    Skeleton v1;
    CHECK(readSkeleton(dir / "v1.skel", v1));
    CHECK(v1.bones.size() == s.bones.size() && !v1.hasHumanoid() && v1.limits.empty() && v1.chains.empty());
    CHECK(humanoidOf(v1).complete());
    CHECK(v1.capsules.empty() && v1.autoCapsules && skeletonFileVersion(dir / "v1.skel") == 1);
    // a version 2 file: one limit, without the cone's direction, and no hit capsules
    Writer w2;
    w2.u32(0x4B53454D);
    w2.u32(2);
    w2.u32(1);
    w2.str("Bone");
    w2.i32(-1);
    w2.transform({});
    const Mat34 identity;
    w2.raw(&identity, sizeof(Mat34));
    w2.vec3({1, 1, 1});
    w2.vec3({-1, -1, -1});
    w2.u8(0);   // no humanoid
    w2.u32(0);  // no chains
    w2.u32(1);
    w2.u32(0);
    w2.u8(static_cast<uint8_t>(JointType::Ball));
    w2.vec3({0, 1, 0});
    for (float f : {0.0f, 0.0f, 0.5f, 0.6f, -0.1f, 0.1f}) w2.f32(f);
    w2.u8(0);
    w2.f32(1.0f);
    CHECK(w2.save(dir / "v2.skel", nullptr));
    Skeleton v2;
    CHECK(readSkeleton(dir / "v2.skel", v2));
    CHECK(v2.limit(0) && near(v2.limit(0)->swing[1], 0.6f) && near(v2.limit(0)->swingAxis, Vec3{}) && v2.capsules.empty() && v2.autoCapsules);
    std::filesystem::remove_all(dir);
}

void testHitCapsules() {
    std::printf("rig: hit capsules\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    for (Bone& b : s.bones) b.boundsMin = {1, 1, 1}, b.boundsMax = {-1, -1, -1};
    auto box = [&](const char* bone, Vec3 low, Vec3 high) {
        Bone& b = s.bones[static_cast<size_t>(s.find(bone))];
        b.boundsMin = low, b.boundsMax = high;
    };
    box("Head", {-0.1f, 0.0f, -0.1f}, {0.1f, 0.22f, 0.1f});
    box("LeftArm", {0.0f, -0.05f, -0.05f}, {0.3f, 0.05f, 0.05f});
    box("LeftForeArm", {0.0f, -0.04f, -0.04f}, {0.25f, 0.04f, 0.04f});
    box("LeftHand", {0.0f, -0.01f, -0.04f}, {0.1f, 0.01f, 0.04f});
    const int head = s.find("Head"), arm = s.find("LeftArm"), forearm = s.find("LeftForeArm"), hand = s.find("LeftHand"), right = s.find("RightArm");
    auto of = [&](int bone) {
        std::vector<BoneCapsule> out;
        for (const BoneCapsule& c : hitCapsules(s))
            if (c.bone == bone) out.push_back(c);
        return out;
    };
    // a rig without any: the automatic ones
    Rig rig;
    CHECK(applyRig(rig, s).empty() && hitCapsules(s).size() == 4 && rig.capsulesOf("Head") == Rig::Capsules::Automatic);
    // two on the head (one thinner than the automatic ones may be), none on the forearm, one the skeleton lacks
    rig.setHitCapsules("Head", {{head, {0, 0.1f, 0}, {0, 0.14f, 0}, 0.13f}, {head, {0, 0.1f, 0.1f}, {0, 0.1f, 0.14f}, 0.01f}});
    rig.setHitCapsules("LeftForeArm", {{forearm, {}, {}, 0.0f}});
    rig.setHitCapsules("Tail", {{0, {}, {}, 0.2f}});
    CHECK(rig.capsulesOf("Head") == Rig::Capsules::Custom && rig.capsulesOf("LeftForeArm") == Rig::Capsules::None);
    // through the file
    Rig read;
    std::string error;
    CHECK(Rig::fromJson(rig.toJson(), read, &error) && read.hitCapsules.size() == 4 && read.autoHitCapsules);
    const std::vector<std::string> missing = applyRig(read, s);
    CHECK(missing.size() == 1 && missing[0] == "Tail");
    CHECK(of(head).size() == 2 && near(of(head)[0].radius, 0.13f) && near(of(head)[1].b, Vec3{0, 0.1f, 0.14f}));
    CHECK(of(forearm).empty() && of(arm).size() == 1 && near(of(arm)[0].radius, 0.05f) && of(hand).size() == 1);
    CHECK(boxCapsules(s).size() == 4);  // what ragdolls are made from does not change
    // only what the rig says
    read.autoHitCapsules = false;
    Rig only;
    CHECK(Rig::fromJson(read.toJson(), only, &error) && !only.autoHitCapsules && only.capsulesOf("LeftArm") == Rig::Capsules::None);
    applyRig(only, s);
    CHECK(hitCapsules(s).size() == 2);
    // back to automatic; a rig without them leaves nothing behind
    only.setHitCapsules("Head", {});
    applyRig(only, s);
    CHECK(hitCapsules(s).empty());
    applyRig(Rig{}, s);
    CHECK(hitCapsules(s).size() == 4 && s.capsules.empty());
    // files that make no sense
    Rig bad;
    CHECK(!Rig::fromJson(nlohmann::json::parse(R"({"hitCapsules": [{"bone": "Head", "from": [0, 0, 0]}]})"), bad, &error) && error.find("Head") != std::string::npos);
    CHECK(!Rig::fromJson(nlohmann::json::parse(R"({"hitCapsules": [{"radius": 0.1}]})"), bad, &error));
    CHECK(Rig::fromJson(nlohmann::json::parse(R"({"hitCapsules": [{"bone": "Head", "from": [0, 0.1, 0], "radius": 0.1}]})"), bad, &error));
    CHECK(near(bad.hitCapsules[0].b, Vec3{0, 0.1f, 0}));  // no end: a ball

    // one capsule for the arm from the elbow down: it covers the forearm's and the hand's boxes
    std::vector<BoneTransform> local(s.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, local, model);
    BoneCapsule cover;
    CHECK(coverCapsule(s, forearm, cover) && cover.bone == forearm && !coverCapsule(s, s.find("RightFoot"), cover) && !coverCapsule(s, -1, cover));
    CHECK(coverCapsule(s, forearm, cover));
    std::vector<PlacedCapsule> placed;
    placeCapsules({cover}, model, {}, {}, {1, 1, 1}, placed);
    const Vec3 elbow = model[static_cast<size_t>(forearm)].translation(), palm = model[static_cast<size_t>(hand)].point({0.05f, 0, 0});
    CapsuleHit hit;
    CHECK(overlapCapsules(placed, elbow + (palm - elbow) * 0.5f, 0.0f, hit) && overlapCapsules(placed, palm, 0.0f, hit));
    // mirrored: the same place on the other side of the model
    const BoneCapsule left{arm, {0.05f, 0.02f, 0.01f}, {0.25f, 0.0f, 0.0f}, 0.06f};
    const BoneCapsule other = mirrorCapsule(s, left, right);
    CHECK(other.bone == right && near(other.radius, 0.06f, 1e-4f));
    const Vec3 a = model[static_cast<size_t>(arm)].point(left.a), m = model[static_cast<size_t>(right)].point(other.a);
    CHECK(near(m, Vec3{-a.x, a.y, a.z}, 1e-4f));
}

// The bend of a hinge joint now (radians about its axis, relative to rest).
float hingeAngle(const Skeleton& s, const std::vector<BoneTransform>& local, int bone) {
    const JointLimit* l = s.limit(bone);
    Quat swing, twist;
    swingTwist(normalize(conjugate(s.bones[static_cast<size_t>(bone)].rest.rotation) * local[static_cast<size_t>(bone)].rotation), l->axis, swing, twist);
    return twistAngle(twist, l->axis);
}

void testHumanoidRig() {
    std::printf("rig: humanoid template, constrained IK\n");
    for (bool aPose : {false, true}) {
        Skeleton s = retarget::makeHuman(retarget::kMixamo, aPose ? 40.0f : 0.0f, 1.0f, false);
        Rig rig;
        std::string error;
        CHECK(makeRig(s, RigTemplate::Humanoid, rig, &error));
        CHECK(rig.picker == "humanoid" && rig.chains.size() == 5 && rig.controls.size() == 7);
        const RigJoint* elbow = rig.joint("LeftForeArm");
        const RigJoint* knee = rig.joint("RightLeg");
        CHECK(elbow && elbow->limit.type == JointType::Hinge && knee && knee->limit.type == JointType::Hinge);
        CHECK(rig.joint("LeftArm") && rig.joint("LeftArm")->limit.type == JointType::Ball);
        CHECK(applyRig(rig, s).empty());

        const int upper = s.find("LeftArm"), lower = s.find("LeftForeArm"), hand = s.find("LeftHand");
        std::vector<BoneTransform> rest(s.bones.size());
        for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
        std::vector<Mat34> model;
        localToModel(s, rest, model);
        const Vec3 shoulder = model[static_cast<size_t>(upper)].translation();
        const Vec3 armDir = unit3(model[static_cast<size_t>(hand)].translation() - shoulder);
        // the character faces +Z (its left leg is on +X). The pole is where the elbow points: behind is how an
        // arm bends (the forearm turns forward, a positive bend of the hinge)
        const Vec3 target = shoulder + armDir * 0.3f + Vec3{0, 0, 0.3f};
        std::vector<BoneTransform> pose = rest;
        CHECK(solveTwoBone(s, pose, upper, lower, hand, target, shoulder + Vec3{0, 0, -1}));
        const float natural = hingeAngle(s, pose, lower);
        CHECK(natural > 20 * kDeg && natural <= 150 * kDeg + 1e-3f);
        // the elbow pointing forward: without limits the arm bends the wrong way ...
        std::vector<BoneTransform> free = rest;
        solveTwoBone(s, free, upper, lower, hand, target, shoulder + Vec3{0, 0, 1}, false);
        CHECK(hingeAngle(s, free, lower) < -20 * kDeg);
        // ... with them it stays within -5..150 degrees, and the hand still gets there (the shoulder turns instead)
        std::vector<BoneTransform> limited = rest;
        solveTwoBone(s, limited, upper, lower, hand, target, shoulder + Vec3{0, 0, 1});
        const float bend = hingeAngle(s, limited, lower);
        CHECK(bend >= -5 * kDeg - 1e-3f && bend <= 150 * kDeg + 1e-3f);
        localToModel(s, limited, model);
        const float miss = std::sqrt(lengthSq(model[static_cast<size_t>(hand)].translation() - target));
        std::printf("  %s: elbow %.1f deg bending naturally, %.1f deg free / %.1f deg limited with the pole in front (hand %.4f m off)\n",
                    aPose ? "A-pose" : "T-pose", natural / kDeg, hingeAngle(s, free, lower) / kDeg, bend / kDeg, miss);
        CHECK(miss < 0.01f);
        // every limited bone of the solved pose is within its limit
        for (size_t i = 0; i < s.bones.size(); ++i)
            if (const JointLimit* l = s.limit(static_cast<int>(i)))
                CHECK(sameRotation(limitRotation(*l, s.bones[i].rest.rotation, limited[i].rotation), limited[i].rotation));
        // run-time poses pasted from elsewhere are brought within the limits too
        std::vector<BoneTransform> wild = rest;
        wild[static_cast<size_t>(lower)].rotation = s.bones[static_cast<size_t>(lower)].rest.rotation * axisAngle(s.limit(lower)->axis, -90 * kDeg);
        applyJointLimits(s, wild);
        CHECK(near(hingeAngle(s, wild, lower), -5 * kDeg, 1e-3f));
    }
    // not a person: no humanoid rig, and why
    Skeleton tentacle;
    for (int i = 0; i < 5; ++i) {
        Bone b;
        b.name = "T" + std::to_string(i);
        b.nameHash = nameHash(b.name);
        b.parent = i - 1;
        b.rest.translation = {0, i ? 0.2f : 0.0f, 0};
        tentacle.bones.push_back(b);
    }
    Rig rig;
    std::string error;
    CHECK(!makeRig(tentacle, RigTemplate::Humanoid, rig, &error) && error.find("Hips") != std::string::npos);
    // the chains template: one FABRIK chain over the run, ball joints (a 60 degree cone, 30 degrees of twist)
    CHECK(makeRig(tentacle, RigTemplate::Chains, rig, &error));
    CHECK(rig.chains.size() == 1 && rig.chains[0].start == "T0" && rig.chains[0].end == "T4" && rig.joints.size() == 4);
    applyRig(rig, tentacle);
    std::vector<BoneTransform> pose(tentacle.bones.size());
    for (size_t i = 0; i < pose.size(); ++i) pose[i] = tentacle.bones[i].rest;
    const std::vector<int> chain = boneChain(tentacle, 0, 4);
    solveFabrik(tentacle, pose, chain, {0.0f, 0.05f, 0.1f});  // curled back on itself: needs > 60 degrees a joint
    for (int b : chain)
        if (const JointLimit* l = tentacle.limit(b)) {
            const Quat r = pose[static_cast<size_t>(b)].rotation;
            CHECK(sameRotation(limitRotation(*l, tentacle.bones[static_cast<size_t>(b)].rest.rotation, r), r));
        }
    std::vector<BoneTransform> reach = pose;
    for (size_t i = 0; i < reach.size(); ++i) reach[i] = tentacle.bones[i].rest;
    CHECK(solveFabrik(tentacle, reach, chain, {0.3f, 0.6f, 0.0f}) < 2e-3f);  // within the limits: reached
    CHECK(makeRig(tentacle, RigTemplate::Empty, rig, &error) && rig.joints.empty());
}

void testRigFiles() {
    std::printf("rig: file, model settings\n");
    Skeleton s = retarget::makeHuman(retarget::kUnreal, 0, 1.0f, true);
    Rig rig;
    CHECK(makeRig(s, RigTemplate::Humanoid, rig));
    rig.skeleton = 0x1234abcd5678ef00ull;
    const nlohmann::json j = rig.toJson();
    Rig back;
    CHECK(Rig::fromJson(j, back));
    CHECK(back.toJson() == j);
    CHECK(back.skeleton == rig.skeleton && back.joints.size() == rig.joints.size() && back.sets.size() == rig.sets.size());
    const RigJoint* a = rig.joint("lowerarm_l");
    const RigJoint* b = back.joint("lowerarm_l");
    CHECK(a && b && near(a->limit.maxAngle, b->limit.maxAngle) && near(a->limit.axis, b->limit.axis));
    CHECK(back.controls[0].color == rig.controls[0].color && back.controls[1].rollHeel == "foot_l");
    CHECK(!Rig::fromJson(nlohmann::json{{"version", 2}}, back));
    CHECK(!Rig::fromJson(nlohmann::json{{"chains", {{{"name", "x"}}}}}, back));

    // the model's settings: the humanoid as set by hand, chains, the rig's limits
    nlohmann::json meta{{"rig", "00000000000000aa"}, {"chains", {{{"name", "Arm"}, {"start", "upperarm_l"}, {"end", "hand_l"}}}}};
    auto loader = [&](uint64_t id, Rig& out, std::string& error) {
        if (id != 0xaa) {
            error = "no such rig";
            return false;
        }
        out = rig;
        out.joints.push_back({"tail_01", JointLimit{}});  // a bone this skeleton lacks
        return true;
    };
    std::vector<std::string> warnings;
    applyModelSettings(s, meta, loader, &warnings);
    CHECK(s.hasHumanoid() && s.human(HumanBone::LeftUpperArm) == s.find("upperarm_l"));
    CHECK(s.chains.size() == 1 && s.limit(s.find("lowerarm_l")) && s.limit(s.find("lowerarm_l"))->type == JointType::Hinge);
    CHECK(warnings.size() == 1 && warnings[0].find("tail_01") != std::string::npos);
    // a humanoid set by hand wins over the names
    meta["humanoid"] = {{"Hips", "spine_01"}};
    applyModelSettings(s, meta, loader, &warnings);
    CHECK(s.human(HumanBone::Hips) == s.find("spine_01") && s.human(HumanBone::LeftHand) == -1);
    // a rig that is not there: no limits and a warning
    warnings.clear();
    applyModelSettings(s, nlohmann::json{{"rig", "00000000000000bb"}}, loader, &warnings);
    CHECK(s.limits.empty() && warnings.size() == 1 && s.human(HumanBone::LeftHand) == s.find("hand_l"));
}

float distance(Vec3 a, Vec3 b) { return std::sqrt(lengthSq(a - b)); }

void testPosing() {
    std::printf("rig posing: chains, drag, pins, symmetry, full body\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    Rig rig;
    CHECK(makeRig(s, RigTemplate::Humanoid, rig));
    applyRig(rig, s);
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    const int hand = s.find("LeftHand"), fore = s.find("LeftForeArm"), arm = s.find("LeftArm"), hips = s.find("Hips");
    RigSolver solver;
    CHECK(chainForBone(s, &rig, hand, 2, solver) == (std::vector<int>{arm, fore, hand}) && solver == RigSolver::TwoBone);
    CHECK(chainForBone(s, &rig, fore, 2, solver) == (std::vector<int>{arm, fore}) && solver == RigSolver::Fabrik);
    CHECK(chainForBone(s, nullptr, hand, 2, solver) == (std::vector<int>{arm, fore, hand}));
    CHECK(chainForBone(s, &rig, hips, 2, solver).empty());

    // the hand to a point in front: reached, only the arm changes
    const Vec3 shoulder = bonePosition(s, rest, arm);
    const Vec3 target = shoulder + Vec3{0.3f, -0.1f, 0.25f};
    std::vector<BoneTransform> pose = rest;
    PoseEditOptions options;
    std::vector<int> changed = dragBone(s, &rig, pose, hand, target, {}, options);
    CHECK(distance(bonePosition(s, pose, hand), target) < 2e-3f);
    CHECK(!changed.empty() && std::all_of(changed.begin(), changed.end(), [&](int b) { return b == arm || b == fore; }));

    // symmetry: the right hand goes to the mirrored point
    const std::vector<int> mirror = mirrorMap(s, nullptr);
    options.symmetry = true;
    options.mirror = &mirror;
    pose = rest;
    dragBone(s, &rig, pose, hand, target, {}, options);
    CHECK(distance(bonePosition(s, pose, s.find("RightHand")), Vec3{-target.x, target.y, target.z}) < 2e-3f);
    options.symmetry = false;

    // the hips down with both feet pinned: the feet stay, the knees bend (forward, within their limits)
    const int footL = s.find("LeftFoot"), footR = s.find("RightFoot");
    const std::vector<PosePin> pins{{footL, bonePosition(s, rest, footL)}, {footR, bonePosition(s, rest, footR)}};
    pose = rest;
    const Vec3 hipsAt = bonePosition(s, rest, hips);
    dragBone(s, &rig, pose, hips, hipsAt + Vec3{0, -0.2f, 0}, pins, options);
    CHECK(distance(bonePosition(s, pose, hips), hipsAt + Vec3{0, -0.2f, 0}) < 1e-4f);
    CHECK(distance(bonePosition(s, pose, footL), pins[0].position) < 2e-3f && distance(bonePosition(s, pose, footR), pins[1].position) < 2e-3f);
    const int knee = s.find("LeftLeg");
    CHECK(sameRotation(limitRotation(*s.limit(knee), s.bones[static_cast<size_t>(knee)].rest.rotation, pose[static_cast<size_t>(knee)].rotation),
                       pose[static_cast<size_t>(knee)].rotation));
    CHECK(bonePosition(s, pose, knee).z > bonePosition(s, rest, knee).z + 0.05f);  // the character faces +Z: knees go forward

    // out of the arm's reach: the body leans in with full body, the arm alone stops short
    const Vec3 far = shoulder + Vec3{0.9f, 0.0f, 0.3f};
    std::vector<BoneTransform> armOnly = rest, body = rest;
    dragBone(s, &rig, armOnly, hand, far, {}, options);
    options.fullBody = true;
    changed = dragBone(s, &rig, body, hand, far, pins, options);
    const float missArm = distance(bonePosition(s, armOnly, hand), far), missBody = distance(bonePosition(s, body, hand), far);
    std::printf("  out of reach: %.3f m short with the arm, %.3f m with the body\n", missArm, missBody);
    CHECK(missBody < missArm - 0.02f);
    CHECK(std::find(changed.begin(), changed.end(), s.find("Spine")) != changed.end());
    CHECK(distance(bonePosition(s, body, footL), pins[0].position) < 2e-3f);  // the pinned feet did not move
    options.fullBody = false;

    // turning the elbow the wrong way: stopped at its limit; without limits it turns
    pose = rest;
    const Vec3 hingeModel = rotate(s.bones[static_cast<size_t>(fore)].rest.rotation, s.limit(fore)->axis);  // rest is identity above it
    rotateBone(s, &rig, pose, fore, axisAngle(hingeModel, -60 * kDeg), {}, options);
    CHECK(near(hingeAngle(s, pose, fore), -5 * kDeg, 1e-3f));
    options.limits = false;
    pose = rest;
    rotateBone(s, &rig, pose, fore, axisAngle(hingeModel, -60 * kDeg), {}, options);
    CHECK(near(hingeAngle(s, pose, fore), -60 * kDeg, 1e-3f));
}

void testQuadruped() {
    std::printf("rig: quadruped template\n");
    Skeleton s;
    auto add = [&](const char* name, int parent, Vec3 at) {
        Bone b;
        b.name = name;
        b.nameHash = nameHash(name);
        b.parent = parent;
        b.rest.translation = at;
        s.bones.push_back(b);
        return static_cast<int>(s.bones.size()) - 1;
    };
    // a dog facing +Z: hips 1 m up, the chest 0.6 m ahead, legs to the ground, a neck and head up front, a tail
    const int hips = add("Hips", -1, {0, 1, 0});
    const int spine = add("Spine", hips, {0, 0, 0.3f});
    const int chest = add("Chest", spine, {0, 0, 0.3f});
    const int neck = add("Neck", chest, {0, 0.2f, 0.2f});
    add("Head", neck, {0, 0.1f, 0.2f});
    for (bool left : {true, false}) {
        const float x = left ? 0.15f : -0.15f;
        const int thigh = add(left ? "ThighL" : "ThighR", hips, {x, 0, -0.1f});
        const int shin = add(left ? "ShinL" : "ShinR", thigh, {0, -0.5f, 0});
        add(left ? "FootL" : "FootR", shin, {0, -0.5f, 0});
        const int upper = add(left ? "UpperArmL" : "UpperArmR", chest, {x, 0, 0});
        const int lower = add(left ? "LowerArmL" : "LowerArmR", upper, {0, -0.5f, 0});
        add(left ? "PawL" : "PawR", lower, {0, -0.5f, 0});
    }
    const int tail1 = add("Tail1", hips, {0, 0, -0.2f});
    const int tail2 = add("Tail2", tail1, {0, 0, -0.2f});
    add("Tail3", tail2, {0, 0, -0.2f});
    Rig rig;
    std::string error;
    CHECK(makeRig(s, RigTemplate::Quadruped, rig, &error));
    RigTemplate t;
    CHECK(rigTemplateFrom("quadruped", t) && t == RigTemplate::Quadruped && std::string(rigTemplateName(t)) == "quadruped");
    auto chain = [&](const char* name) -> const RigChain* {
        for (const RigChain& c : rig.chains)
            if (c.name == name) return &c;
        return nullptr;
    };
    const RigChain* fl = chain("FrontLeftLeg");
    const RigChain* hr = chain("HindRightLeg");
    CHECK(fl && fl->start == "UpperArmL" && fl->end == "PawL" && fl->solver == RigSolver::TwoBone);
    CHECK(hr && hr->start == "ThighR" && hr->end == "FootR");
    CHECK(chain("FrontRightLeg") && chain("HindLeftLeg"));
    CHECK(chain("Spine") && chain("Spine")->end == "Head" && chain("Tail") && chain("Tail")->start == "Tail1");
    bool look = false;
    for (const RigControl& c : rig.controls) look |= c.lookAt && c.bone == "Head";
    CHECK(look);
    // posing a paw with the rig: the front left leg's chain moves it
    applyRig(rig, s);
    std::vector<BoneTransform> pose(s.bones.size());
    for (size_t i = 0; i < pose.size(); ++i) pose[i] = s.bones[i].rest;
    const int paw = s.find("PawL");
    const Vec3 target = bonePosition(s, pose, paw) + Vec3{0, 0.3f, 0};  // the leg folds
    PoseEditOptions options;
    dragBone(s, &rig, pose, paw, target, {}, options);
    CHECK(std::sqrt(lengthSq(bonePosition(s, pose, paw) - target)) < 0.01f);
    // a biped is not a quadruped
    Skeleton biped = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    Rig none;
    CHECK(!makeRig(biped, RigTemplate::Quadruped, none, &error) && error.find("four legs") != std::string::npos);
}

void testFootRollLookAt() {
    std::printf("rig posing: foot roll, look-at\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    Rig rig;
    CHECK(makeRig(s, RigTemplate::Humanoid, rig));
    applyRig(rig, s);
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    // the test skeleton has no toes: one 15 cm in front of the left foot (the character faces +Z), a child of the foot
    Bone toeBone;
    toeBone.name = "LeftToeBase";
    toeBone.nameHash = nameHash(toeBone.name);
    toeBone.parent = s.find("LeftFoot");
    toeBone.rest.translation = {0, 0, 0.15f};
    s.bones.push_back(toeBone);
    rest.push_back(toeBone.rest);
    RigControl roll;
    for (const RigControl& c : rig.controls)
        if (c.name == "LeftFootIK") roll = c;
    CHECK(roll.chain == "LeftLeg");
    roll.rollHeel = "LeftFoot";
    roll.rollBall = "LeftToeBase";
    const RigControl* footIk = &roll;
    const int foot = s.find(footIk->rollHeel), toes = s.find(footIk->rollBall), hips = s.find("Hips");
    PoseEditOptions options;
    // heel up: the ankle rises, the toes stay put, the hips do not move
    std::vector<BoneTransform> pose = rest;
    std::vector<int> changed = rollFoot(s, &rig, pose, *footIk, 30 * kDeg, {}, options);
    const Vec3 ankle0 = bonePosition(s, rest, foot), toes0 = bonePosition(s, rest, toes);
    CHECK(!changed.empty());
    CHECK(bonePosition(s, pose, foot).y > ankle0.y + 0.01f);
    CHECK(distance(bonePosition(s, pose, toes), toes0) < 3e-3f);
    CHECK(distance(bonePosition(s, pose, hips), bonePosition(s, rest, hips)) < 1e-5f);
    // the toes keep their direction in the world (flat on the ground) while the foot tips
    std::vector<Mat34> m0, m1;
    localToModel(s, rest, m0);
    localToModel(s, pose, m1);
    CHECK(sameRotation(rotationOf(m0[static_cast<size_t>(toes)]), rotationOf(m1[static_cast<size_t>(toes)])));
    CHECK(!sameRotation(rotationOf(m0[static_cast<size_t>(foot)]), rotationOf(m1[static_cast<size_t>(foot)])));
    // toes up: the toes rise, the ankle stays about where it was (it turns about the heel below it)
    pose = rest;
    rollFoot(s, &rig, pose, *footIk, -20 * kDeg, {}, options);
    CHECK(bonePosition(s, pose, toes).y > toes0.y + 0.01f);
    CHECK(distance(bonePosition(s, pose, foot), ankle0) < 0.03f);
    // no roll: nothing changes
    pose = rest;
    CHECK(rollFoot(s, &rig, pose, *footIk, 0.0f, {}, options).empty());

    // look-at: the head faces a point to its left and up; the neck takes part of the turn
    const int head = s.find("Head"), neck = s.find("Neck");
    RigControl headControl;
    headControl.bone = "Head";
    headControl.lookAt = true;
    const std::vector<int> bones = lookAtBones(s, headControl);
    CHECK(bones == (std::vector<int>{neck, head}));
    const Vec3 aim = aimAxis(s, head, {0, 0, 1});  // the character faces +Z
    const Vec3 headAt = bonePosition(s, rest, head);
    const Vec3 target = headAt + Vec3{0.6f, 0.3f, 1.0f};
    pose = rest;
    changed = lookAt(s, pose, bones, target, aim, {0.4f, 0.6f}, false);
    localToModel(s, pose, m1);
    const Vec3 facing = rotate(rotationOf(m1[static_cast<size_t>(head)]), aim);
    const Vec3 wanted = unit3(target - m1[static_cast<size_t>(head)].translation());
    CHECK(dot(unit3(facing), wanted) > 0.999f);
    CHECK(std::find(changed.begin(), changed.end(), neck) != changed.end() && std::find(changed.begin(), changed.end(), head) != changed.end());
    // within limits: a point behind the head is not reached (the neck and head stop at their cones)
    pose = rest;
    lookAt(s, pose, bones, headAt + Vec3{0.0f, 0.0f, -1.0f}, aim, {}, true);
    localToModel(s, pose, m1);
    CHECK(dot(unit3(rotate(rotationOf(m1[static_cast<size_t>(head)]), aim)), Vec3{0, 0, -1}) < 0.9f);
    for (int b : bones)
        CHECK(sameRotation(limitRotation(*s.limit(b), s.bones[static_cast<size_t>(b)].rest.rotation, pose[static_cast<size_t>(b)].rotation),
                           pose[static_cast<size_t>(b)].rotation));
}

void run() {
    testLimits();
    testSkeletonFile();
    testHitCapsules();
    testHumanoidRig();
    testRigFiles();
    testPosing();
    testFootRollLookAt();
    testQuadruped();
}

}  // namespace rig
