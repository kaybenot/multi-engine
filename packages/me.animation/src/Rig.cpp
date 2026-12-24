#include "me/animation/Rig.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <nlohmann/json.hpp>

#include "me/animation/AnimationClip.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/Retarget.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"

namespace me::anim {

using nlohmann::json;

namespace {
constexpr float kDeg = 0.0174532925f;
constexpr uint32_t kLeft = 0x3fa9f5, kRight = 0xf5533f, kMiddle = 0xf5c33f;

const char* const kSolvers[] = {"twoBone", "fabrik", "ccd"};
const char* const kTemplates[] = {"empty", "humanoid", "chains", "quadruped"};

float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 v, Vec3 fallback = {0, 1, 0}) {
    const float l = std::sqrt(dot3(v, v));
    return l > 1e-9f ? v * (1.0f / l) : fallback;
}

json vec(Vec3 v) { return json::array({v.x, v.y, v.z}); }
Vec3 vecFrom(const json& a, Vec3 fallback) {
    if (!a.is_array() || a.size() != 3) return fallback;
    for (const json& x : a)
        if (!x.is_number()) return fallback;
    return {a[0].get<float>(), a[1].get<float>(), a[2].get<float>()};
}
json locks(const bool (&l)[3]) { return json::array({l[0], l[1], l[2]}); }
void locksFrom(const json& a, bool (&l)[3]) {
    if (!a.is_array() || a.size() != 3) return;
    for (int i = 0; i < 3; ++i) l[i] = a[static_cast<size_t>(i)].is_boolean() && a[static_cast<size_t>(i)].get<bool>();
}
std::string colorText(uint32_t c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06x", c & 0xffffffu);
    return b;
}
uint32_t colorFrom(const std::string& s, uint32_t fallback) {
    if (s.size() != 7 || s[0] != '#') return fallback;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s.c_str() + 1, &end, 16);
    return end && *end == '\0' ? static_cast<uint32_t>(v) : fallback;
}
int indexOf(const std::string& s, const char* const* names, int count, int fallback) {
    for (int i = 0; i < count; ++i)
        if (s == names[i]) return i;
    return fallback;
}

json limitJson(const JointLimit& l) {
    json j = json::object();
    j["type"] = jointTypeName(l.type);
    if (l.type != JointType::Free) j["axis"] = vec(l.axis);
    if (l.type == JointType::Hinge) {
        j["min"] = l.minAngle / kDeg;
        j["max"] = l.maxAngle / kDeg;
    }
    if (l.type == JointType::Ball) {
        if (lengthSq(l.swingAxis) > 0) j["swingAxis"] = vec(l.swingAxis);
        j["swing"] = json::array({l.swing[0] / kDeg, l.swing[1] / kDeg});
        j["twist"] = json::array({l.twistMin / kDeg, l.twistMax / kDeg});
    }
    if (l.lockRotation[0] || l.lockRotation[1] || l.lockRotation[2]) j["lockRotation"] = locks(l.lockRotation);
    if (l.lockTranslation[0] || l.lockTranslation[1] || l.lockTranslation[2]) j["lockTranslation"] = locks(l.lockTranslation);
    if (l.stiffness < 1.0f) j["stiffness"] = l.stiffness;
    return j;
}

JointLimit limitFrom(const json& j) {
    JointLimit l;
    if (!j.is_object()) return l;
    jointTypeFrom(j.value("type", std::string("free")), l.type);
    l.axis = unit(vecFrom(j.value("axis", json()), {0, 1, 0}));
    l.minAngle = j.value("min", 0.0f) * kDeg;
    l.maxAngle = j.value("max", 0.0f) * kDeg;
    l.swingAxis = vecFrom(j.value("swingAxis", json()), {0, 0, 0});
    const json swing = j.value("swing", json::array());
    if (swing.is_array() && swing.size() == 2 && swing[0].is_number() && swing[1].is_number())
        l.swing[0] = swing[0].get<float>() * kDeg, l.swing[1] = swing[1].get<float>() * kDeg;
    const json twist = j.value("twist", json::array());
    if (twist.is_array() && twist.size() == 2 && twist[0].is_number() && twist[1].is_number())
        l.twistMin = twist[0].get<float>() * kDeg, l.twistMax = twist[1].get<float>() * kDeg;
    locksFrom(j.value("lockRotation", json()), l.lockRotation);
    locksFrom(j.value("lockTranslation", json()), l.lockTranslation);
    l.stiffness = std::clamp(j.value("stiffness", 1.0f), 0.0f, 1.0f);
    return l;
}

// The rest pose of a skeleton in model space.
std::vector<Mat34> restModel(const Skeleton& s) {
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, rest, model);
    return model;
}

// The first child of a bone (-1: a leaf).
int firstChild(const Skeleton& s, int bone) {
    for (size_t i = static_cast<size_t>(bone) + 1; i < s.bones.size(); ++i)
        if (s.bones[i].parent == bone) return static_cast<int>(i);
    return -1;
}

// The bone's direction in its own frame (towards `child`, or its first child; +Y for a leaf).
Vec3 boneAxis(const Skeleton& s, int bone, int child = -1) {
    if (child < 0) child = firstChild(s, bone);
    if (child < 0) return {0, 1, 0};
    return unit(s.bones[static_cast<size_t>(child)].rest.translation);
}

// A model-space direction in a bone's frame (the frame its limits use: rest rotation applied).
Vec3 toBoneFrame(const std::vector<Mat34>& model, int bone, Vec3 dir) {
    return unit(rotate(conjugate(rotationOf(model[static_cast<size_t>(bone)])), dir));
}

JointLimit ball(Vec3 axis, float swingA, float swingB, float twistMin, float twistMax, Vec3 swingAxis = {}) {
    JointLimit l;
    l.type = JointType::Ball;
    l.axis = axis;
    l.swingAxis = swingAxis;
    l.swing[0] = swingA * kDeg;
    l.swing[1] = swingB * kDeg;
    l.twistMin = twistMin * kDeg;
    l.twistMax = twistMax * kDeg;
    return l;
}

JointLimit hinge(Vec3 axis, float minDeg, float maxDeg) {
    JointLimit l;
    l.type = JointType::Hinge;
    l.axis = axis;
    l.minAngle = minDeg * kDeg;
    l.maxAngle = maxDeg * kDeg;
    return l;
}

// The bones below `top` (not top itself).
std::vector<std::string> below(const Skeleton& s, int top) {
    std::vector<std::string> names;
    if (top < 0) return names;
    std::vector<char> in(s.bones.size(), 0);
    in[static_cast<size_t>(top)] = 1;
    for (size_t b = static_cast<size_t>(top) + 1; b < s.bones.size(); ++b) {
        const int p = s.bones[b].parent;
        if (p >= 0 && in[static_cast<size_t>(p)]) in[b] = 1, names.push_back(s.bones[b].name);
    }
    return names;
}

bool makeHumanoid(const Skeleton& s, Rig& rig, std::string* error) {
    const Humanoid h = humanoidOf(s);
    if (!h.complete()) {
        std::string missing;
        for (size_t i = 0; i < kHumanBones; ++i)
            if (humanBoneRequired(static_cast<HumanBone>(i)) && h.bones[i].empty()) missing += (missing.empty() ? "" : ", ") + std::string(humanBoneName(static_cast<HumanBone>(i)));
        if (error) *error = "the skeleton is not a complete humanoid (missing: " + missing + ")";
        return false;
    }
    const std::vector<Mat34> model = restModel(s);
    auto bone = [&](HumanBone b) { return h[b].empty() ? -1 : s.find(h[b]); };
    auto pos = [&](int b) { return model[static_cast<size_t>(b)].translation(); };
    // which way the character faces: left is where the left leg is, up is +Y
    const Vec3 lateral = unit(pos(bone(HumanBone::LeftUpperLeg)) - pos(bone(HumanBone::RightUpperLeg)), {1, 0, 0});
    const Vec3 forward = unit(cross3(lateral, {0, 1, 0}), {0, 0, 1});
    auto add = [&](HumanBone b, const JointLimit& l) {
        if (const int i = bone(b); i >= 0) rig.joints.push_back({s.bones[static_cast<size_t>(i)].name, l});
    };
    // a ball joint along the bone towards the next humanoid bone, its cone measured towards `towards` (model space)
    auto ballTo = [&](HumanBone b, HumanBone next, float swingA, float swingB, float twist, Vec3 towards) {
        const int i = bone(b), n = bone(next);
        if (i < 0) return;
        const Vec3 axis = n >= 0 && n != i ? toBoneFrame(model, i, unit(pos(n) - pos(i))) : boneAxis(s, i);
        add(b, ball(axis, swingA, swingB, -twist, twist, toBoneFrame(model, i, towards)));
    };
    // the spine: modest bends, a little twist at each vertebra
    ballTo(HumanBone::Spine, HumanBone::Chest, 30, 25, 30, forward);
    ballTo(HumanBone::Chest, bone(HumanBone::UpperChest) >= 0 ? HumanBone::UpperChest : HumanBone::Neck, 25, 20, 25, forward);
    ballTo(HumanBone::UpperChest, HumanBone::Neck, 20, 15, 20, forward);
    ballTo(HumanBone::Neck, HumanBone::Head, 40, 35, 50, forward);
    ballTo(HumanBone::Head, HumanBone::Head, 40, 35, 40, forward);
    for (bool left : {true, false}) {
        const auto side = [left](HumanBone l, HumanBone r) { return left ? l : r; };
        const HumanBone shoulder = side(HumanBone::LeftShoulder, HumanBone::RightShoulder);
        const HumanBone upperArm = side(HumanBone::LeftUpperArm, HumanBone::RightUpperArm);
        const HumanBone lowerArm = side(HumanBone::LeftLowerArm, HumanBone::RightLowerArm);
        const HumanBone hand = side(HumanBone::LeftHand, HumanBone::RightHand);
        const HumanBone upperLeg = side(HumanBone::LeftUpperLeg, HumanBone::RightUpperLeg);
        const HumanBone lowerLeg = side(HumanBone::LeftLowerLeg, HumanBone::RightLowerLeg);
        const HumanBone foot = side(HumanBone::LeftFoot, HumanBone::RightFoot);
        const HumanBone toes = side(HumanBone::LeftToes, HumanBone::RightToes);
        ballTo(shoulder, upperArm, 20, 25, 10, forward);
        ballTo(upperArm, lowerArm, 100, 95, 90, forward);
        // the elbow bends the forearm forward: the hinge axis turns the forearm's direction towards `forward`
        if (const int i = bone(lowerArm), n = bone(hand); i >= 0 && n >= 0)
            add(lowerArm, hinge(toBoneFrame(model, i, unit(cross3(unit(pos(n) - pos(i)), forward), lateral)), -5, 150));
        if (const int i = bone(hand); i >= 0) add(hand, ball(boneAxis(s, i), 70, 35, -20, 20, toBoneFrame(model, i, forward)));
        ballTo(upperLeg, lowerLeg, 100, 50, 45, forward);
        // the knee bends the shin backwards
        if (const int i = bone(lowerLeg), n = bone(foot); i >= 0 && n >= 0)
            add(lowerLeg, hinge(toBoneFrame(model, i, unit(cross3(unit(pos(n) - pos(i)), forward * -1.0f), lateral)), -5, 150));
        if (const int i = bone(foot); i >= 0) {
            const int t = bone(toes);
            const Vec3 axis = t >= 0 ? toBoneFrame(model, i, unit(pos(t) - pos(i))) : boneAxis(s, i);
            add(foot, ball(axis, 45, 30, -15, 15, toBoneFrame(model, i, {0, 1, 0})));
        }
        if (const int i = bone(toes); i >= 0) add(toes, hinge(toBoneFrame(model, i, lateral), -40, 40));
        const uint32_t color = left ? kLeft : kRight;
        const std::string prefix = left ? "Left" : "Right";
        rig.chains.push_back({prefix + "Arm", h[upperArm], h[hand], RigSolver::TwoBone, "auto"});
        rig.chains.push_back({prefix + "Leg", h[upperLeg], h[foot], RigSolver::TwoBone, "auto"});
        RigControl handIk;
        handIk.name = prefix + "HandIK";
        handIk.chain = prefix + "Arm";
        handIk.shape = "cube";
        handIk.color = color;
        rig.controls.push_back(handIk);
        RigControl footIk;
        footIk.name = prefix + "FootIK";
        footIk.chain = prefix + "Leg";
        footIk.shape = "foot";
        footIk.color = color;
        footIk.rollHeel = h[foot];
        footIk.rollBall = h[toes];
        rig.controls.push_back(footIk);
        rig.sets.push_back({prefix + " arm", {h[shoulder].empty() ? h[upperArm] : h[shoulder], h[upperArm], h[lowerArm], h[hand]}});
        rig.sets.back().bones.erase(std::remove(rig.sets.back().bones.begin(), rig.sets.back().bones.end(), std::string()), rig.sets.back().bones.end());
        rig.sets.push_back({prefix + " leg", {h[upperLeg], h[lowerLeg], h[foot]}});
        if (!h[toes].empty()) rig.sets.back().bones.push_back(h[toes]);
        if (const std::vector<std::string> fingers = below(s, bone(hand)); !fingers.empty()) rig.sets.push_back({prefix + " fingers", fingers});
    }
    rig.chains.push_back({"Spine", h[HumanBone::Spine], h[HumanBone::Head], RigSolver::Fabrik, "auto"});
    auto fk = [&](const char* name, HumanBone b, const char* shape) {
        RigControl c;
        c.name = name;
        c.bone = h[b];
        c.shape = shape;
        c.color = kMiddle;
        c.lookAt = b == HumanBone::Head;
        rig.controls.push_back(c);
    };
    fk("Hips", HumanBone::Hips, "box");
    fk("Chest", HumanBone::Chest, "circle");
    fk("Head", HumanBone::Head, "circle");
    SelectionSet spine{"Spine", {}};
    for (HumanBone b : {HumanBone::Hips, HumanBone::Spine, HumanBone::Chest, HumanBone::UpperChest, HumanBone::Neck, HumanBone::Head})
        if (!h[b].empty()) spine.bones.push_back(h[b]);
    rig.sets.insert(rig.sets.begin(), spine);
    rig.picker = "humanoid";
    return true;
}

bool makeChains(const Skeleton& s, Rig& rig, std::string* error) {
    std::vector<BoneChainDef> chains = s.chains;
    if (chains.empty()) {
        // each unbranched run of bones ending in a leaf, 3 bones or longer
        std::vector<int> children(s.bones.size(), 0);
        for (const Bone& b : s.bones)
            if (b.parent >= 0) ++children[static_cast<size_t>(b.parent)];
        for (size_t leaf = 0; leaf < s.bones.size(); ++leaf) {
            if (children[leaf] != 0) continue;
            int start = static_cast<int>(leaf), count = 1;
            while (true) {
                const int p = s.bones[static_cast<size_t>(start)].parent;
                if (p < 0 || children[static_cast<size_t>(p)] != 1) break;
                start = p;
                ++count;
            }
            if (count >= 3) chains.push_back({s.bones[leaf].name, s.bones[static_cast<size_t>(start)].name, s.bones[leaf].name});
        }
    }
    if (chains.empty()) {
        if (error) *error = "the skeleton has no chains (no named chains and no unbranched runs of 3 or more bones)";
        return false;
    }
    for (const BoneChainDef& c : chains) {
        const std::vector<int> bones = boneChain(s, s.find(c.start), s.find(c.end));
        if (bones.size() < 2) continue;
        for (size_t i = 0; i + 1 < bones.size(); ++i)
            rig.joints.push_back({s.bones[static_cast<size_t>(bones[i])].name, ball(boneAxis(s, bones[i], bones[i + 1]), 60, 60, -30, 30)});
        rig.chains.push_back({c.name, c.start, c.end, RigSolver::Fabrik, "auto"});
        RigControl handle;
        handle.name = c.name + "IK";
        handle.chain = c.name;
        rig.controls.push_back(handle);
        SelectionSet set{c.name, {}};
        for (int b : bones) set.bones.push_back(s.bones[static_cast<size_t>(b)].name);
        rig.sets.push_back(std::move(set));
    }
    if (rig.chains.empty()) {
        if (error) *error = "none of the skeleton's chains names bones it has";
        return false;
    }
    return true;
}
// A four-legged skeleton (facing +Z, up +Y): the legs are unbranched runs of bones that end near the ground and
// drop most of the body's height; left / right by X, front / hind by Z. The spine runs from the root to the
// front-most other end (the head), the tail is the back-most other run.
bool makeQuadruped(const Skeleton& s, Rig& rig, std::string* error) {
    const std::vector<Mat34> model = restModel(s);
    auto pos = [&](int b) { return model[static_cast<size_t>(b)].translation(); };
    std::vector<int> children(s.bones.size(), 0);
    for (const Bone& b : s.bones)
        if (b.parent >= 0) ++children[static_cast<size_t>(b.parent)];
    float top = -1e30f, bottom = 1e30f;
    for (size_t b = 0; b < s.bones.size(); ++b) top = std::max(top, pos(static_cast<int>(b)).y), bottom = std::min(bottom, pos(static_cast<int>(b)).y);
    const float height = std::max(top - bottom, 1e-4f);
    struct Run {
        int start, end, count;
    };
    std::vector<Run> legs, others;
    for (size_t leaf = 0; leaf < s.bones.size(); ++leaf) {
        if (children[leaf] != 0) continue;
        int start = static_cast<int>(leaf), count = 1;
        while (true) {
            const int p = s.bones[static_cast<size_t>(start)].parent;
            if (p < 0 || children[static_cast<size_t>(p)] != 1) break;
            start = p;
            ++count;
        }
        const Vec3 a = pos(start), e = pos(static_cast<int>(leaf));
        const bool leg = count >= 3 && e.y - bottom < 0.15f * height && a.y - e.y > 0.35f * height;
        (leg ? legs : others).push_back({start, static_cast<int>(leaf), count});
    }
    if (legs.size() != 4) {
        if (error) *error = "the skeleton does not have four legs (found " + std::to_string(legs.size()) + " runs of bones reaching the ground)";
        return false;
    }
    float midZ = 0.0f;
    for (const Run& r : legs) midZ += pos(r.end).z * 0.25f;
    const int root = [&] {
        for (size_t b = 0; b < s.bones.size(); ++b)
            if (s.bones[b].parent < 0) return static_cast<int>(b);
        return 0;
    }();
    // body: a ball joint on every bone above the legs, tighter on the spine
    for (const Run& r : legs) {
        const bool left = pos(r.end).x > pos(root).x, front = pos(r.end).z > midZ;
        const std::string name = std::string(front ? "Front" : "Hind") + (left ? "Left" : "Right") + "Leg";
        const std::vector<int> bones = boneChain(s, r.start, r.end);
        // the top of the leg turns freely within a cone; the joints below it bend in the leg's plane (about the side
        // axis), either way: front and hind legs, paws and hocks bend in different directions (tune them in the rig)
        for (size_t i = 0; i + 1 < bones.size(); ++i) {
            const int b = bones[i];
            if (i == 0) rig.joints.push_back({s.bones[static_cast<size_t>(b)].name, ball(boneAxis(s, b, bones[i + 1]), 70, 50, -20, 20)});
            else rig.joints.push_back({s.bones[static_cast<size_t>(b)].name, hinge(toBoneFrame(model, b, {1, 0, 0}), -140, 140)});
        }
        // a leg of three bones (hip or shoulder, knee or elbow, foot) is two-bone IK; longer legs (hooves, paws) FABRIK
        const bool twoBone = bones.size() == 3;
        rig.chains.push_back({name, s.bones[static_cast<size_t>(bones.front())].name, s.bones[static_cast<size_t>(r.end)].name,
                              twoBone ? RigSolver::TwoBone : RigSolver::Fabrik, "auto"});
        RigControl foot;
        foot.name = name + "IK";
        foot.chain = name;
        foot.shape = "foot";
        foot.color = left ? kLeft : kRight;
        rig.controls.push_back(foot);
        SelectionSet set{std::string(front ? "Front " : "Hind ") + (left ? "left leg" : "right leg"), {}};
        for (int b : bones) set.bones.push_back(s.bones[static_cast<size_t>(b)].name);
        rig.sets.push_back(std::move(set));
    }
    int head = -1, tail = -1;
    for (const Run& r : others) {
        if (head < 0 || pos(r.end).z > pos(head).z) head = r.end;
        if (tail < 0 || pos(r.end).z < pos(tail).z) tail = r.end;
    }
    if (head >= 0) {
        // the spine: from the root's child towards the head down to the head
        std::vector<int> spine = boneChain(s, root, head);
        if (spine.size() >= 2) {
            for (size_t i = 0; i + 1 < spine.size(); ++i)
                rig.joints.push_back({s.bones[static_cast<size_t>(spine[i])].name, ball(boneAxis(s, spine[i], spine[i + 1]), 25, 25, -15, 15)});
            rig.chains.push_back({"Spine", s.bones[static_cast<size_t>(spine[1])].name, s.bones[static_cast<size_t>(head)].name, RigSolver::Fabrik, "auto"});
            SelectionSet set{"Spine", {}};
            for (int b : spine) set.bones.push_back(s.bones[static_cast<size_t>(b)].name);
            rig.sets.insert(rig.sets.begin(), std::move(set));
        }
        RigControl look;
        look.name = "Head";
        look.bone = s.bones[static_cast<size_t>(head)].name;
        look.shape = "circle";
        look.color = kMiddle;
        look.lookAt = true;
        rig.controls.push_back(look);
    }
    if (tail >= 0 && tail != head) {
        for (const Run& r : others)
            if (r.end == tail && r.count >= 2) {
                const std::vector<int> bones = boneChain(s, r.start, r.end);
                for (size_t i = 0; i + 1 < bones.size(); ++i)
                    rig.joints.push_back({s.bones[static_cast<size_t>(bones[i])].name, ball(boneAxis(s, bones[i], bones[i + 1]), 50, 50, -30, 30)});
                rig.chains.push_back({"Tail", s.bones[static_cast<size_t>(r.start)].name, s.bones[static_cast<size_t>(r.end)].name, RigSolver::Fabrik, "auto"});
                RigControl handle;
                handle.name = "TailIK";
                handle.chain = "Tail";
                handle.color = kMiddle;
                rig.controls.push_back(handle);
                SelectionSet set{"Tail", {}};
                for (int b : bones) set.bones.push_back(s.bones[static_cast<size_t>(b)].name);
                rig.sets.push_back(std::move(set));
            }
    }
    RigControl body;
    body.name = "Body";
    body.bone = s.bones[static_cast<size_t>(root)].name;
    body.shape = "box";
    body.color = kMiddle;
    rig.controls.push_back(body);
    rig.picker = "list";
    return true;
}
}  // namespace

const char* rigSolverName(RigSolver s) { return kSolvers[static_cast<int>(s)]; }
const char* rigTemplateName(RigTemplate t) { return kTemplates[static_cast<int>(t)]; }

bool rigTemplateFrom(std::string_view name, RigTemplate& out) {
    for (int i = 0; i < 4; ++i)
        if (name == kTemplates[i]) {
            out = static_cast<RigTemplate>(i);
            return true;
        }
    return false;
}

const RigJoint* Rig::joint(std::string_view bone) const {
    for (const RigJoint& j : joints)
        if (j.bone == bone) return &j;
    return nullptr;
}

Rig::Capsules Rig::capsulesOf(std::string_view bone) const {
    bool listed = false;
    for (const RigHitCapsule& c : hitCapsules)
        if (c.bone == bone) {
            if (c.radius > 0.0f) return Capsules::Custom;
            listed = true;
        }
    return listed || !autoHitCapsules ? Capsules::None : Capsules::Automatic;
}

void Rig::setHitCapsules(std::string_view bone, const std::vector<BoneCapsule>& capsules) {
    hitCapsules.erase(std::remove_if(hitCapsules.begin(), hitCapsules.end(), [&](const RigHitCapsule& c) { return c.bone == bone; }), hitCapsules.end());
    for (const BoneCapsule& c : capsules) hitCapsules.push_back({std::string(bone), c.a, c.b, std::max(c.radius, 0.0f)});
}

json Rig::toJson() const {
    json j{{"version", 1}, {"skeleton", AssetDatabase::idToString(skeleton)}};
    if (!templateName.empty()) j["template"] = templateName;
    json jointList = json::object();
    for (const RigJoint& joint : joints) jointList[joint.bone] = limitJson(joint.limit);
    j["joints"] = std::move(jointList);
    json chainList = json::array();
    for (const RigChain& c : chains) {
        json cj{{"name", c.name}, {"start", c.start}, {"end", c.end}, {"solver", rigSolverName(c.solver)}};
        if (c.solver == RigSolver::TwoBone) cj["pole"] = c.pole;
        chainList.push_back(std::move(cj));
    }
    j["chains"] = std::move(chainList);
    json controlList = json::array();
    for (const RigControl& c : controls) {
        json cj{{"name", c.name}, {"shape", c.shape}, {"color", colorText(c.color)}};
        if (!c.chain.empty()) cj["chain"] = c.chain;
        if (!c.bone.empty()) cj["bone"] = c.bone;
        if (c.lookAt) cj["lookAt"] = true;
        if (!c.rollHeel.empty() || !c.rollBall.empty()) cj["roll"] = {{"heel", c.rollHeel}, {"ball", c.rollBall}};
        controlList.push_back(std::move(cj));
    }
    j["controls"] = std::move(controlList);
    json setList = json::array();
    for (const SelectionSet& s : sets) setList.push_back({{"name", s.name}, {"bones", s.bones}});
    j["selectionSets"] = std::move(setList);
    if (!hitCapsules.empty()) {
        json capsuleList = json::array();
        for (const RigHitCapsule& c : hitCapsules) {
            if (c.radius > 0.0f) capsuleList.push_back({{"bone", c.bone}, {"from", vec(c.a)}, {"to", vec(c.b)}, {"radius", c.radius}});
            else capsuleList.push_back({{"bone", c.bone}, {"none", true}});
        }
        j["hitCapsules"] = std::move(capsuleList);
    }
    if (!autoHitCapsules) j["autoHitCapsules"] = false;
    j["picker"] = picker;
    return j;
}

bool Rig::fromJson(const json& j, Rig& out, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a rig";
        return false;
    }
    if (j.value("version", 1) > 1) {
        if (error) *error = "the rig was saved by a newer version of the engine";
        return false;
    }
    out = Rig{};
    out.skeleton = AssetDatabase::idFromString(j.value("skeleton", std::string()));
    out.templateName = j.value("template", std::string());
    const json jointList = j.value("joints", json::object());
    if (jointList.is_object())
        for (const auto& [bone, limit] : jointList.items())
            if (!bone.empty()) out.joints.push_back({bone, limitFrom(limit)});
    for (const json& c : j.value("chains", json::array())) {
        if (!c.is_object()) continue;
        RigChain chain;
        chain.name = c.value("name", std::string());
        chain.start = c.value("start", std::string());
        chain.end = c.value("end", std::string());
        chain.solver = static_cast<RigSolver>(indexOf(c.value("solver", std::string("fabrik")), kSolvers, 3, 1));
        chain.pole = c.value("pole", std::string("auto"));
        if (chain.start.empty() || chain.end.empty()) {
            if (error) *error = "a chain needs a start and an end bone";
            return false;
        }
        out.chains.push_back(std::move(chain));
    }
    for (const json& c : j.value("controls", json::array())) {
        if (!c.is_object()) continue;
        RigControl control;
        control.name = c.value("name", std::string());
        control.chain = c.value("chain", std::string());
        control.bone = c.value("bone", std::string());
        control.shape = c.value("shape", std::string("sphere"));
        control.color = colorFrom(c.value("color", std::string()), kMiddle);
        control.lookAt = c.value("lookAt", false);
        if (const json roll = c.value("roll", json()); roll.is_object()) {
            control.rollHeel = roll.value("heel", std::string());
            control.rollBall = roll.value("ball", std::string());
        }
        out.controls.push_back(std::move(control));
    }
    for (const json& sj : j.value("selectionSets", json::array())) {
        if (!sj.is_object()) continue;
        SelectionSet set;
        set.name = sj.value("name", std::string());
        for (const json& b : sj.value("bones", json::array()))
            if (b.is_string()) set.bones.push_back(b.get<std::string>());
        out.sets.push_back(std::move(set));
    }
    for (const json& c : j.value("hitCapsules", json::array())) {
        if (!c.is_object()) continue;
        RigHitCapsule capsule;
        capsule.bone = c.value("bone", std::string());
        if (!c.value("none", false)) {
            capsule.a = vecFrom(c.value("from", json()), {});
            capsule.b = vecFrom(c.value("to", json()), capsule.a);  // no end: a ball
            capsule.radius = c.value("radius", 0.0f);
            if (!(capsule.radius > 0.0f)) {
                if (error) *error = "a hit capsule needs a radius above 0 (or \"none\": true): " + capsule.bone;
                return false;
            }
        }
        if (capsule.bone.empty()) {
            if (error) *error = "a hit capsule needs a bone";
            return false;
        }
        out.hitCapsules.push_back(std::move(capsule));
    }
    out.autoHitCapsules = j.value("autoHitCapsules", true);
    out.picker = j.value("picker", std::string("list"));
    return true;
}

bool readRig(const std::filesystem::path& path, Rig& out, std::string* error) {
    json j;
    if (!scene::readJson(path, j, error)) return false;
    return Rig::fromJson(j, out, error);
}

bool writeRig(const std::filesystem::path& path, const Rig& rig, std::string* error) { return scene::writeJson(path, rig.toJson(), error); }

bool makeRig(const Skeleton& skeleton, RigTemplate kind, Rig& out, std::string* error) {
    out = Rig{};
    out.templateName = rigTemplateName(kind);
    if (skeleton.bones.empty()) {
        if (error) *error = "the skeleton has no bones";
        return false;
    }
    switch (kind) {
        case RigTemplate::Empty: return true;
        case RigTemplate::Humanoid: return makeHumanoid(skeleton, out, error);
        case RigTemplate::Chains: return makeChains(skeleton, out, error);
        case RigTemplate::Quadruped: return makeQuadruped(skeleton, out, error);
    }
    return false;
}

std::vector<std::string> applyRig(const Rig& rig, Skeleton& skeleton) {
    std::vector<std::string> missing;
    skeleton.limits.assign(skeleton.bones.size(), JointLimit{});
    for (const RigJoint& j : rig.joints) {
        const int b = skeleton.find(j.bone);
        if (b < 0) missing.push_back(j.bone);
        else skeleton.limits[static_cast<size_t>(b)] = j.limit;
    }
    bool any = false;
    for (const JointLimit& l : skeleton.limits) any = any || l.any();
    if (!any) skeleton.limits.clear();
    skeleton.capsules.clear();
    skeleton.autoCapsules = rig.autoHitCapsules;
    for (const RigHitCapsule& c : rig.hitCapsules) {
        const int b = skeleton.find(c.bone);
        if (b >= 0) skeleton.capsules.push_back({b, c.a, c.b, c.radius});
        else if (std::find(missing.begin(), missing.end(), c.bone) == missing.end()) missing.push_back(c.bone);
    }
    return missing;
}

void applyModelSettings(Skeleton& skeleton, const json& meta, const RigLoader& loadRig, std::vector<std::string>* warnings) {
    auto warn = [&](std::string text) {
        if (warnings) warnings->push_back(std::move(text));
    };
    const Humanoid given = meta.is_object() ? Humanoid::fromJson(meta.value("humanoid", json::object())) : Humanoid{};
    if (given.mapped()) {
        setHumanoid(skeleton, given);
    } else {
        // found by name, kept only when it is a whole person (a tentacle with a bone named "Hips" is not)
        const Humanoid found = detectHumanoid(skeleton);
        skeleton.humanoid = Skeleton::emptyHumanoid();
        if (found.complete()) setHumanoid(skeleton, found);
    }
    skeleton.chains.clear();
    if (meta.is_object())
        for (const json& c : meta.value("chains", json::array()))
            if (c.is_object()) skeleton.chains.push_back({c.value("name", std::string()), c.value("start", std::string()), c.value("end", std::string())});
    skeleton.limits.clear();
    skeleton.capsules.clear();
    skeleton.autoCapsules = true;
    const std::string rigId = meta.is_object() ? meta.value("rig", std::string()) : std::string();
    if (rigId.empty()) return;
    Rig rig;
    std::string error;
    if (!loadRig || !loadRig(AssetDatabase::idFromString(rigId), rig, error)) {
        warn("the rig " + rigId + " could not be loaded" + (error.empty() ? std::string() : ": " + error) + "; the skeleton has no joint limits and no hit capsules of the rig");
        return;
    }
    const std::vector<std::string> missing = applyRig(rig, skeleton);
    if (!missing.empty()) {
        std::string names;
        for (const std::string& m : missing) names += (names.empty() ? "" : ", ") + m;
        warn("the rig names bones the skeleton does not have: " + names);
    }
}

}  // namespace me::anim
