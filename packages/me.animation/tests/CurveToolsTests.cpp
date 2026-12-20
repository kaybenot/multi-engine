// Tests of curve editing for animators (CurveTools.h): ease presets, blocking, breakdowns, the Euler filter,
// rotation modes and slerp / squad sampling. Included by AnimationTests.cpp (one test program).
#include "me/animation/ClipSource.h"
#include "me/animation/CurveTools.h"

#include <nlohmann/json.hpp>

namespace curvetools {

using namespace me;
using namespace me::anim;

Curve ramp(float v0, float v1, float v2) {
    Curve c;
    c.setKey(0.0f, v0);
    c.setKey(1.0f, v1);
    c.setKey(2.0f, v2);
    return c;
}

SourceTrack eulerTrack(const char* bone) {
    SourceTrack t;
    t.bone = bone;
    t.channel = BoneChannel::Rotation;
    t.curves.assign(3, Curve{});
    return t;
}

void testPresets() {
    std::printf("curve tools: ease presets\n");
    // ease in-out on the middle key: flat there, so values near it hardly move
    Curve c = ramp(0, 10, 20);
    applyEase(c, 1, EasePreset::EaseInOut);
    CHECK(c.keys[1].tangent == TangentMode::Free && c.keys[1].inTangent == 0.0f && c.keys[1].outTangent == 0.0f);
    CHECK(std::fabs(c.evaluate(1.05f) - 10.0f) < std::fabs(ramp(0, 10, 20).evaluate(1.05f) - 10.0f));
    // ease out only: the in side keeps its slope
    c = ramp(0, 10, 20);
    applyEase(c, 1, EasePreset::EaseOut);
    CHECK(c.keys[1].outTangent == 0.0f && c.keys[1].inTangent > 5.0f && c.keys[1].tangent == TangentMode::Broken);
    // linear: both segments straight
    c = ramp(0, 10, 0);
    applyEase(c, 1, EasePreset::Linear);
    CHECK(near(c.evaluate(0.5f), 5.0f) && near(c.evaluate(1.5f), 5.0f));
    // stepped holds
    c = ramp(0, 10, 0);
    applyEase(c, 1, EasePreset::Stepped);
    CHECK(near(c.evaluate(1.9f), 10.0f));
    // overshoot: the segment into the key goes past its value
    c = ramp(0, 10, 10);
    applyEase(c, 1, EasePreset::Overshoot);
    float peak = 0.0f;
    for (int i = 0; i <= 100; ++i) peak = std::max(peak, c.evaluate(static_cast<float>(i) / 100.0f));
    CHECK(peak > 10.3f);
    CHECK(near(c.evaluate(1.0f), 10.0f));
    // settle: two keys after the key, past the value and back
    c = ramp(0, 10, 10);
    CHECK(applyEase(c, 1, EasePreset::Settle) == 2);
    CHECK(c.keys.size() == 5 && c.keys[2].value > 10.0f && c.keys[3].value < 10.0f);
    // match previous: the eased shape copied
    c = ramp(0, 10, 20);
    c.setKey(3.0f, 40.0f);
    applyEase(c, 1, EasePreset::EaseInOut);
    applyEase(c, 2, EasePreset::MatchPrevious);
    CHECK(c.keys[2].tangent == TangentMode::Free && c.keys[2].inTangent == 0.0f && near(c.keys[2].inWeight, c.keys[1].inWeight));
    // names
    EasePreset p;
    CHECK(easePresetFrom("easeInOut", p) && p == EasePreset::EaseInOut && !easePresetFrom("bounce", p));
    for (int i = 0; i < kEasePresetCount; ++i) CHECK(easePresetFrom(easePresetName(static_cast<EasePreset>(i)), p) && static_cast<int>(p) == i);
}

void testBlockingAndBreakdown() {
    std::printf("curve tools: blocking, breakdowns, moving keys\n");
    ClipSource clip;
    clip.length = 2.0f;
    SourceTrack pos;
    pos.bone = "Hips";
    pos.channel = BoneChannel::Position;
    pos.curves.assign(3, Curve{});
    pos.curves[1] = ramp(1.0f, 0.8f, 1.0f);
    clip.tracks.push_back(pos);
    SourceTrack rot = eulerTrack("Spine");
    rot.curves[1].setKey(0.0f, 0.0f);
    rot.curves[1].setKey(2.0f, 90.0f);
    rot.curves[0].setKey(0.0f, 0.0f);
    rot.curves[0].setKey(2.0f, 0.0f);
    rot.curves[2].setKey(0.0f, 0.0f);
    rot.curves[2].setKey(2.0f, 0.0f);
    clip.tracks.push_back(rot);

    setBlocking(clip, true);
    CHECK(near(clip.tracks[0].curves[1].evaluate(0.9f), 1.0f));
    setBlocking(clip, false);
    CHECK(clip.tracks[0].curves[1].evaluate(0.5f) < 1.0f && clip.tracks[0].curves[1].keys[0].interpolation == Interpolation::Cubic);
    const ClipSource view = steppedView(clip);
    CHECK(near(view.tracks[1].curves[1].evaluate(1.9f), 0.0f) && clip.tracks[1].curves[1].evaluate(1.9f) > 1.0f);

    // a breakdown halfway: the rotation halfway (45 degrees of yaw), and 120 %: past the next pose's 90
    CHECK(insertBreakdown(clip, {1}, 1.0f, 0.5f) == 1);
    CHECK(near(clip.tracks[1].curves[1].evaluate(1.0f), 45.0f, 1e-2f));
    CHECK(insertBreakdown(clip, {1}, 1.5f, 1.2f) == 1);
    CHECK(clip.tracks[1].curves[1].evaluate(1.5f) > 90.0f);
    // no key after the time: nothing
    CHECK(insertBreakdown(clip, {1}, 3.0f, 0.5f) == 0);
    // position: lerp of the neighbours
    ClipSource c2 = clip;
    CHECK(insertBreakdown(c2, {0}, 0.5f, 0.25f) == 1 && near(c2.tracks[0].curves[1].evaluate(0.5f), 1.0f - 0.2f * 0.25f));

    // moving keys: the middle key of the hips to 1.5 s
    CHECK(moveKeys(clip, {0}, 0.9f, 1.1f, 0.5f) == 1);
    CHECK(clip.tracks[0].curves[1].keys.size() == 3 && near(clip.tracks[0].curves[1].keys[1].time, 1.5f));
    CHECK(clip.tracks[0].curves[0].keys.empty());  // empty curves stay empty
    // onto another key: replaces it
    CHECK(moveKeys(clip, {0}, 1.4f, 1.6f, 0.5f) == 1 && clip.tracks[0].curves[1].keys.size() == 2);
    const std::vector<float> times = keyTimes(clip.tracks[1]);
    CHECK(times.size() == 4 && near(times[1], 1.0f));
}

void testRotations() {
    std::printf("curve tools: Euler filter, rotation modes, slerp and squad\n");
    // a yaw going 170 -> -170 (a 20 degree turn written the long way): the filter makes it 190
    SourceTrack t = eulerTrack("Head");
    for (int c = 0; c < 3; ++c) {
        t.curves[static_cast<size_t>(c)].setKey(0.0f, c == 1 ? 170.0f : 0.0f);
        t.curves[static_cast<size_t>(c)].setKey(1.0f, c == 1 ? -170.0f : 0.0f);
    }
    CHECK(eulerFilter(t) == 1);
    CHECK(near(t.curves[1].keys[1].value, 190.0f, 1e-2f));
    CHECK(sameRotation(sampleRotation(t, 1.0f), eulerToQuat({0, -170, 0})));

    // to quaternion and back: the same rotations at the keys, slerp in between
    SourceTrack q = eulerTrack("Arm");
    const Vec3 poses[3] = {{0, 0, 0}, {40, 30, 0}, {10, 80, -20}};
    for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 3; ++c) q.curves[static_cast<size_t>(c)].setKey(static_cast<float>(k), (&poses[k].x)[c]);
    const Quat mid = sampleRotation(q, 0.5f);
    setRotationMode(q, RotationMode::Quaternion);
    CHECK(q.rotation == RotationMode::Quaternion && q.interp == QuatInterp::Slerp && q.curves.size() == 4);
    for (int k = 0; k < 3; ++k) CHECK(sameRotation(sampleRotation(q, static_cast<float>(k)), eulerToQuat(poses[k])));
    // squad stays close to the Euler curves' path and is smooth: no jump between neighbouring samples
    CHECK(angleBetween(sampleRotation(q, 0.5f), mid) < 15.0f * 3.14159265f / 180.0f);
    float worst = 0.0f;
    for (int i = 1; i <= 200; ++i)
        worst = std::max(worst, angleBetween(sampleRotation(q, (i - 1) / 100.0f), sampleRotation(q, i / 100.0f)));
    CHECK(worst < 3.0f * 3.14159265f / 180.0f);
    // linear: exactly the slerp
    applyEase(q, 0.0f, EasePreset::Linear);
    CHECK(sameRotation(sampleRotation(q, 0.25f), slerp(eulerToQuat(poses[0]), eulerToQuat(poses[1]), 0.25f)));
    applyEase(q, 0.0f, EasePreset::Stepped);
    CHECK(sameRotation(sampleRotation(q, 0.9f), eulerToQuat(poses[0])));
    setRotationMode(q, RotationMode::Euler);
    CHECK(q.curves.size() == 3 && q.interp == QuatInterp::Curves);
    for (int k = 0; k < 3; ++k) CHECK(sameRotation(sampleRotation(q, static_cast<float>(k)), eulerToQuat(poses[k])));

    // "interp": "slerp" survives the file and the compiled clip plays the squad
    ClipSource clip;
    clip.name = "Wave";
    clip.length = 2.0f;
    SourceTrack s = eulerTrack("Arm");
    for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 3; ++c) s.curves[static_cast<size_t>(c)].setKey(static_cast<float>(k), (&poses[k].x)[c]);
    setRotationMode(s, RotationMode::Quaternion);
    clip.tracks.push_back(s);
    ClipSource back;
    CHECK(ClipSource::fromJson(clip.toJson(), back) && back.tracks[0].interp == QuatInterp::Slerp);
    CHECK(clip.toJson()["tracks"][0].value("interp", std::string()) == "slerp");
    AnimationClip compiled;
    std::string error;
    CHECK(compileClip(back, compiled, &error));
    if (!error.empty()) std::printf("  %s\n", error.c_str());
}

void run() {
    testPresets();
    testBlockingAndBreakdown();
    testRotations();
}

}  // namespace curvetools
