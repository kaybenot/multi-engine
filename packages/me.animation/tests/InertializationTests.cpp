// Tests of inertialized transitions (Inertialization.h): the decay curve and the per-bone offsets. Included by
// AnimationTests.cpp (one test program).
#include "me/animation/ClipSource.h"
#include "me/animation/Inertialization.h"

#include <filesystem>

namespace inertial {

using namespace me;
using namespace me::anim;

float angleOf(Quat a, Quat b) {
    const float d = std::min(1.0f, std::fabs(dot(normalize(a), normalize(b))));
    return 2.0f * std::acos(d) * 180.0f / 3.14159265f;
}

void testCurve() {
    std::printf("inertialization: the decay curve\n");
    InertialCurve c;
    c.start(1.0f, 0.0f, 0.5f);
    CHECK(near(c.at(0.0f), 1.0f) && near(c.at(0.5f), 0.0f) && c.at(0.6f) == 0.0f);
    // no overshoot and falling all the way
    float last = c.at(0.0f);
    bool falling = true, inRange = true;
    for (int i = 1; i <= 50; ++i) {
        const float x = c.at(0.01f * static_cast<float>(i));
        falling &= x <= last + 1e-6f;
        inRange &= x >= -1e-5f && x <= 1.0f + 1e-5f;
        last = x;
    }
    CHECK(falling && inRange);
    // ends at rest: velocity ~0 just before the end
    const float h = 1e-3f;
    CHECK(std::fabs((c.at(0.5f - h) - c.at(0.5f - 2 * h)) / h) < 0.05f);

    // starts with the given velocity (towards zero)
    InertialCurve v;
    v.start(1.0f, -1.0f, 1.0f);
    CHECK(near((v.at(h) - v.at(0.0f)) / h, -1.0f, 0.02f));
    // a velocity away from zero is dropped (it would overshoot)
    InertialCurve away;
    away.start(1.0f, 3.0f, 1.0f);
    CHECK(away.v0 == 0.0f && near(away.at(0.0f), 1.0f));
    // a fast approach shortens the decay
    InertialCurve fast;
    fast.start(1.0f, -50.0f, 1.0f);
    CHECK(fast.duration < 0.2f && fast.at(0.2f) == 0.0f);
    // nothing to decay
    InertialCurve zero;
    zero.start(0.0f, 1.0f, 1.0f);
    CHECK(zero.at(0.0f) == 0.0f && zero.duration == 0.0f);
}

void testInertializer() {
    std::printf("inertialization: pose offsets\n");
    // two bones: the target pose is the rest; the shown pose has the first bone turned 90 degrees and the second moved
    std::vector<BoneTransform> target(2), shown(2);
    shown[0].rotation = axisAngle({0, 0, 1}, 3.14159265f * 0.5f);
    shown[1].translation = {0, 1, 0};
    Inertializer in;
    in.start(shown, {}, 0.0f, target, 0.4f);
    CHECK(in.active());
    std::vector<BoneTransform> pose = target;
    in.apply(pose, 0.0f);  // the frame it starts: what was on screen
    CHECK(angleOf(pose[0].rotation, shown[0].rotation) < 0.1f && near(pose[1].translation, shown[1].translation));
    pose = target;
    in.apply(pose, 0.2f);  // halfway: between
    const float mid = angleOf(pose[0].rotation, target[0].rotation);
    CHECK(mid > 5.0f && mid < 85.0f && pose[1].translation.y > 0.0f && pose[1].translation.y < 1.0f);
    // the axis is kept: the rotation stays about Z
    CHECK(std::fabs(pose[0].rotation.x) < 1e-5f && std::fabs(pose[0].rotation.y) < 1e-5f);
    pose = target;
    in.apply(pose, 0.25f);  // past the end: the new pose exactly, and done
    CHECK(!in.active() && sameRotation(pose[0].rotation, target[0].rotation) && near(pose[1].translation, target[1].translation));

    // the target moves on its own: the offset rides on top of it (the new clip's motion is kept)
    Inertializer moving;
    moving.start(shown, {}, 0.0f, target, 0.4f);
    std::vector<BoneTransform> a = target, b = target;
    b[1].translation = {2, 0, 0};
    moving.apply(a, 0.1f);
    Inertializer again;
    again.start(shown, {}, 0.0f, target, 0.4f);
    again.apply(b, 0.1f);
    CHECK(near(b[1].translation - a[1].translation, Vec3{2, 0, 0}));

    // velocity: the shown pose was moving towards the target; the transition keeps that speed at first
    std::vector<BoneTransform> before(2), now(2), still(2);
    before[1].translation = {0, 1.1f, 0};
    now[1].translation = {0, 1.0f, 0};  // 0.1 per 1/60 s: 6 units/s towards 0
    Inertializer withVelocity;
    withVelocity.start(now, before, 1.0f / 60.0f, still, 0.5f);
    std::vector<BoneTransform> p = still;
    withVelocity.apply(p, 1.0f / 60.0f);
    const float speed = (1.0f - p[1].translation.y) * 60.0f;
    CHECK(speed > 4.0f && speed < 7.0f);

    // a pose of another size (the model changed) or no time: nothing to do
    Inertializer bad;
    bad.start(shown, {}, 0.0f, std::vector<BoneTransform>(3), 0.4f);
    CHECK(!bad.active());
    bad.start(shown, {}, 0.0f, target, 0.0f);
    CHECK(!bad.active());
}

void testEntries() {
    std::printf("entry variants: made, stored, picked, applied\n");
    Skeleton s;
    for (const char* name : {"Hips", "Arm", "Hand"}) {
        Bone b;
        b.name = name;
        b.nameHash = nameHash(name);
        b.parent = static_cast<int32_t>(s.bones.size()) - 1;
        s.bones.push_back(b);
    }
    // the run ends with the arm forward and the hips low; the attack starts neutral; the hand is the same in both
    std::vector<BoneTransform> runEnd(3), attackStart(3);
    runEnd[0].translation = {0, -0.1f, 0};
    runEnd[1].rotation = axisAngle({1, 0, 0}, 0.8f);
    const uint64_t runFile = 0x1234, walkFile = 0x5678;
    ClipEntry e = makeEntry(s, runEnd, attackStart, runFile, "Run", 0.3f);
    CHECK(e.from == runFile && e.fromClip == nameHash("Run") && e.bones.size() == 2);  // the hand already matches

    // in the .clip and the .anim
    ClipSource src;
    src.name = "Attack";
    src.follows.push_back({runFile, "Run", -1.0f});
    src.follows.push_back({walkFile, "", 0.5f});
    src.entries.push_back(e);
    ClipSource back;
    CHECK(ClipSource::fromJson(src.toJson(), back) && back.follows.size() == 2 && back.entries.size() == 1);
    CHECK(back.follows[0].at < 0.0f && back.follows[1].clip == walkFile && near(back.follows[1].at, 0.5f) && back.follows[1].name.empty());
    CHECK(back.entries[0].from == runFile && back.entries[0].fromClip == nameHash("Run") && near(back.entries[0].duration, 0.3f) &&
          back.entries[0].bones.size() == 2 && sameRotation(back.entries[0].bones[1].rotation, e.bones[1].rotation));
    AnimationClip compiled;
    CHECK(compileClip(back, compiled) && compiled.entries.size() == 1);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_entry_test.anim";
    AnimationClipSet set;
    set.clips.push_back(compiled);
    CHECK(writeClips(file, set));
    AnimationClipSet read;
    CHECK(readClips(file, read, ClipLoad::Metadata) && read.clips.size() == 1 && read.clips[0].entries.size() == 1);
    const ClipEntry& stored = read.clips[0].entries[0];
    CHECK(stored.from == runFile && stored.fromClip == nameHash("Run") && stored.bones.size() == 2 && stored.bones[0].hash == nameHash("Hips") &&
          near(stored.bones[0].translation, Vec3{0, -0.1f, 0}));
    std::filesystem::remove(file);

    // picked by the clip before it: by name, then any clip of the file, else none
    AnimationClip attack;
    attack.entries = {e};
    ClipEntry anyWalk;
    anyWalk.from = walkFile;
    attack.entries.push_back(anyWalk);
    CHECK(findEntry(attack, runFile, nameHash("Run")) == &attack.entries[0]);
    CHECK(findEntry(attack, runFile, nameHash("Sprint")) == nullptr);
    CHECK(findEntry(attack, walkFile, nameHash("Walk")) == &attack.entries[1]);
    CHECK(findEntry(attack, 0x9999, 0) == nullptr);

    // applied: the run's pose on the first frame, the attack's own after the duration
    EntryCorrection c;
    c.start(e, s);
    CHECK(c.active());
    std::vector<BoneTransform> pose = attackStart;
    c.apply(pose, 0.0f);
    CHECK(near(pose[0].translation, runEnd[0].translation) && sameRotation(pose[1].rotation, runEnd[1].rotation));
    pose = attackStart;
    c.apply(pose, 0.15f);
    CHECK(pose[0].translation.y < 0.0f && pose[0].translation.y > -0.1f);
    pose = attackStart;
    c.apply(pose, 0.2f);
    CHECK(!c.active() && near(pose[0].translation, attackStart[0].translation) && sameRotation(pose[1].rotation, attackStart[1].rotation));
    // bones the skeleton lacks are left out
    Skeleton other;
    Bone hand;
    hand.name = "Hand";
    hand.nameHash = nameHash("Hand");
    other.bones.push_back(hand);
    EntryCorrection none;
    none.start(e, other);
    CHECK(!none.active());
}

void run() {
    testCurve();
    testInertializer();
    testEntries();
}

}  // namespace inertial
