// Tests of root motion (RootMotion.h: in place and back, the speed from the feet) and of clip sequences
// (ClipSequence.h: exit poses, chains from follows links). Included by AnimationTests.cpp (one test program, after
// RetargetTests.cpp).
#include "me/animation/ClipSequence.h"
#include "me/animation/RootMotion.h"

namespace rootmotion {

using namespace me;
using namespace me::anim;

constexpr float kPi = 3.14159265f;

// A bone channel keyed every frame from a function of time.
template <typename F>
void keyTrack(ClipSource& clip, const std::string& bone, BoneChannel channel, F value) {
    SourceTrack t;
    t.bone = bone;
    t.channel = channel;
    t.curves.resize(t.curveCount());
    const int frames = static_cast<int>(std::lround(clip.length * clip.sampleRate));
    for (int f = 0; f <= frames; ++f) {
        const float time = static_cast<float>(f) / clip.sampleRate;
        const Vec3 v = value(time);
        t.curves[0].setKey(time, v.x);
        t.curves[1].setKey(time, v.y);
        t.curves[2].setKey(time, v.z);
    }
    clip.tracks.push_back(std::move(t));
}

Vec3 bonePositionAt(const ClipSource& clip, const Skeleton& s, int bone, float time) {
    AnimationClip compiled;
    if (!compileClip(clip, compiled)) return {};
    std::vector<BoneTransform> pose(s.bones.size());
    sampleClip(compiled, mapTracks(compiled, s), s, time, false, pose);
    std::vector<Mat34> model;
    localToModel(s, pose, model);
    return model[static_cast<size_t>(bone)].translation();
}

void testInPlace() {
    std::printf("root motion: in place and back\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    const int hips = s.find("Hips");
    // a walk: 1.2 m forward in a second, the hips swaying 3 cm sideways and bobbing 2 cm
    ClipSource walk;
    walk.length = 1.0f;
    walk.loop = true;
    keyTrack(walk, "Hips", BoneChannel::Position, [](float t) { return Vec3{0.03f * std::sin(2 * kPi * t), 1.0f + 0.02f * std::sin(4 * kPi * t), 1.2f * t}; });
    keyTrack(walk, "LeftUpLeg", BoneChannel::Rotation, [](float t) { return Vec3{30.0f * std::sin(2 * kPi * t), 0, 0}; });
    CHECK(motionBone(s, walk) == hips);

    const RootMotionInfo measured = measureRootMotion(walk, s);
    CHECK(measured.bone == hips && near(measured.travel, {0, 0, 1.2f}, 1e-3f) && near(measured.speed, 1.2f, 1e-3f));

    ClipSource inPlace = walk;
    const RootMotionInfo taken = makeInPlace(inPlace, s);
    CHECK(taken.bone == hips && near(taken.velocity, {0, 0, 1.2f}, 1e-3f));
    CHECK(near(inPlace.rootVelocity, {0, 0, 1.2f}, 1e-3f));
    CHECK(measureRootMotion(inPlace, s).speed < 2e-3f);
    // the sway and the bobbing stay, the travel is gone
    const Vec3 quarter = bonePositionAt(inPlace, s, hips, 0.25f);
    CHECK(near(quarter, {0.03f, 1.0f, 0.0f}, 2e-3f));
    CHECK(std::fabs(bonePositionAt(inPlace, s, hips, 0.5f).z) < 2e-3f);
    CHECK(near(bonePositionAt(inPlace, s, hips, 0.125f).y, 1.02f, 2e-3f));
    // the keys were thinned out (a straight line with a sine on it needs fewer than a key per frame)
    const int track = inPlace.findBone("Hips", BoneChannel::Position);
    CHECK(track >= 0 && inPlace.tracks[static_cast<size_t>(track)].curves[2].keys.size() < 31);
    // the leg is not touched
    CHECK(inPlace.tracks[1].curves[0].keys.size() == walk.tracks[1].curves[0].keys.size());

    // back: the travel is in the keys again and the root velocity is zero
    ClipSource back = inPlace;
    CHECK(addRootMotion(back, s));
    CHECK(near(back.rootVelocity, {0, 0, 0}, 1e-6f));
    CHECK(near(bonePositionAt(back, s, hips, 0.5f), bonePositionAt(walk, s, hips, 0.5f), 3e-3f));
    CHECK(near(bonePositionAt(back, s, hips, 1.0f).z, 1.2f, 3e-3f));
    CHECK(!addRootMotion(back, s));  // nothing to put back

    // in place twice: nothing more to take out
    ClipSource twice = inPlace;
    const RootMotionInfo again = makeInPlace(twice, s);
    CHECK(again.speed < 2e-3f && near(twice.rootVelocity, {0, 0, 1.2f}, 3e-3f));

    // a clip where no bone moves
    ClipSource wave;
    keyTrack(wave, "LeftArm", BoneChannel::Rotation, [](float t) { return Vec3{0, 0, 40.0f * t}; });
    CHECK(motionBone(s, wave) < 0 && makeInPlace(wave, s).bone < 0 && !addRootMotion(wave, s));
    CHECK(near(wave.rootVelocity, {0, 0, 0}, 1e-6f));
}

void testFeet() {
    std::printf("root motion: the speed from planted feet\n");
    // hips 1 m up, two feet under them; a foot on the ground slides back 0.6 m in half a second (1.2 m/s, what the
    // in-place walk's feet do), then swings forward in the air
    Skeleton s;
    auto add = [&](const char* name, int parent, Vec3 at) {
        Bone b;
        b.name = name;
        b.nameHash = nameHash(b.name);
        b.parent = parent;
        b.rest.translation = at;
        s.bones.push_back(b);
    };
    add("Hips", -1, {0, 1, 0});
    add("FootL", 0, {0.1f, -1, 0});
    add("FootR", 0, {-0.1f, -1, 0});
    ClipSource clip;
    clip.length = 1.0f;
    auto foot = [](float t, float x, float phase) {
        float p = std::fmod(t + phase, 1.0f);
        if (p < 0.5f) return Vec3{x, -1.0f, 0.3f - 1.2f * p};  // planted, sliding back
        p = (p - 0.5f) * 2.0f;
        return Vec3{x, -1.0f + 0.2f * std::sin(kPi * p), -0.3f + 0.6f * p};  // in the air, forward
    };
    keyTrack(clip, "FootL", BoneChannel::Position, [&](float t) { return foot(t, 0.1f, 0.0f); });
    keyTrack(clip, "FootR", BoneChannel::Position, [&](float t) { return foot(t, -0.1f, 0.5f); });
    const Vec3 v = rootVelocityFromFeet(clip, s, {1, 2});
    CHECK(near(v, {0, 0, 1.2f}, 0.06f));
    // the feet found by themselves: the lowest bones at rest
    CHECK(near(rootVelocityFromFeet(clip, s), v, 1e-5f));
    // nothing planted: no speed
    ClipSource still;
    keyTrack(still, "FootL", BoneChannel::Position, [](float) { return Vec3{0.1f, -1.0f, 0}; });
    CHECK(near(rootVelocityFromFeet(still, s), {0, 0, 0}, 1e-4f));
}

void testSequences() {
    std::printf("clip sequences: exit poses and chains\n");
    ClipSource a, b, c, other;
    a.name = "Attack1", a.length = 1.0f;
    b.name = "Attack2", b.length = 0.8f;
    c.name = "Attack3", c.length = 0.5f;
    other.name = "Idle", other.length = 2.0f;
    CHECK(toggleExitPose(a, 0.7f));
    CHECK(exitPoses(a).size() == 1 && near(exitPoses(a)[0], 0.7f));
    CHECK(toggleExitPose(a, 0.3f) && exitPoses(a).size() == 2 && near(exitPoses(a)[0], 0.3f));
    CHECK(!toggleExitPose(a, 0.3005f) && exitPoses(a).size() == 1);  // the one at 0.3 s goes
    CHECK(near(handOverTime(a), 0.7f) && near(handOverTime(a, 0.4f), 0.4f) && near(handOverTime(a, 9.0f), 1.0f));
    CHECK(near(handOverTime(b), 0.8f));  // no exit pose: its end
    // markers are compiled with the clip
    AnimationClip compiled;
    CHECK(compileClip(a, compiled) && exitPoses(compiled).size() == 1 && near(handOverTime(compiled), 0.7f));
    ClipSource fromJson;
    CHECK(ClipSource::fromJson(a.toJson(), fromJson) && near(handOverTime(fromJson), 0.7f));

    b.follows.push_back({0xA, std::string(), -1.0f});  // from Attack1's exit pose
    c.follows.push_back({0xB, std::string(), 0.6f});   // from 0.6 s into Attack2
    const std::vector<std::pair<uint64_t, const ClipSource*>> clips{{0x1, &other}, {0xC, &c}, {0xA, &a}, {0xB, &b}};
    for (uint64_t start : {0xAull, 0xBull, 0xCull}) {
        const std::vector<SequenceStep> steps = buildSequence(start, clips);
        CHECK(steps.size() == 3 && steps[0].clip == 0xA && steps[1].clip == 0xB && steps[2].clip == 0xC);
        CHECK(near(steps[0].handOver, 0.7f) && near(steps[1].start, 0.7f) && near(steps[1].handOver, 0.6f) && near(steps[2].start, 1.3f));
        CHECK(near(steps[2].handOver, 0.5f) && near(sequenceLength(steps), 1.8f) && steps[1].name == "Attack2");
    }
    const std::vector<SequenceStep> steps = buildSequence(0xB, clips);
    SequenceTime t = locateInSequence(steps, 1.0f);
    CHECK(t.step == 1 && near(t.local, 0.3f));
    t = locateInSequence(steps, 0.0f);
    CHECK(t.step == 0 && near(t.local, 0.0f));
    t = locateInSequence(steps, 5.0f);
    CHECK(t.step == 2 && near(t.local, 0.5f));
    CHECK(locateInSequence({}, 1.0f).step == -1);
    // a clip that follows nothing and is followed by nothing: a sequence of one
    const std::vector<SequenceStep> alone = buildSequence(0x1, clips);
    CHECK(alone.size() == 1 && near(sequenceLength(alone), 2.0f));
    CHECK(buildSequence(0x99, clips).empty());
    // a combo that loops back ends at the first repeat
    a.follows.push_back({0xC, std::string(), -1.0f});
    const std::vector<SequenceStep> loop = buildSequence(0xB, clips);
    CHECK(loop.size() == 3 && loop.back().clip == 0xB);
    CHECK(buildSequence(0xB, clips, 2).size() == 2);
}

void run() {
    testInPlace();
    testFeet();
    testSequences();
}

}  // namespace rootmotion
