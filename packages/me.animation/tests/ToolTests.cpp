// Tests of the clip tools (ClipTools.h): correction layers over imported clips (a new import keeps the
// corrections), key reduction within its tolerance, smoothing, loop repair, trimming, retiming and
// foot contacts. Included by AnimationTests.cpp (one test program).
#include "me/animation/ClipTools.h"

namespace tools {

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

// A two-bone arm clip like an import has it: the tip turns 0 -> 90 degrees around Z over 1 s, 30 Hz.
AnimationClip importedBend(float degrees) {
    AnimationClip c;
    c.name = "Run";
    c.nameHash = nameHash(c.name);
    c.duration = 1.0f;
    c.sampleRate = 30.0f;
    c.frameCount = 31;
    AnimationTrack t;
    t.bone = "tip";
    t.boneHash = nameHash(t.bone);
    t.translations = {{0, 1, 0}};
    t.scales = {{1, 1, 1}};
    for (uint32_t f = 0; f < c.frameCount; ++f) t.rotations.push_back(eulerToQuat({0, 0, degrees * static_cast<float>(f) / 30.0f}));
    c.tracks.push_back(t);
    return c;
}

CurveKey key(float t, float v) {
    CurveKey k;
    k.time = t;
    k.value = v;
    return k;
}

void testLayer() {
    std::printf("correction layers\n");
    const fs::path root = fs::temp_directory_path() / "me_animation_layer_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Assets", ec);
    AssetDatabase db;
    CHECK(db.open(root));
    setActiveAssets(&db);
    const AssetId model = 0x5151000000000001ull;
    AnimationClipSet set;
    set.clips = {importedBend(90.0f)};
    CHECK(writeClips(db.importedPath(model, ".anim"), set));
    // the layer: 10 degrees more around Z on the tip, the whole clip
    ClipSource layer;
    layer.name = "Run (fixed)";
    layer.base = {model, "Run"};
    SourceTrack fix;
    fix.bone = "tip";
    fix.channel = BoneChannel::Rotation;
    fix.mode = LayerMode::Additive;
    fix.blend = 0.0f;
    fix.curves.resize(3);
    fix.curves[2].keys = {key(0, 10)};
    layer.tracks.push_back(fix);
    ClipSource back;
    CHECK(ClipSource::fromJson(layer.toJson(), back) && back.base.model == model && back.base.clip == "Run" && back.tracks[0].mode == LayerMode::Additive);
    CHECK(writeClipSource(root / "Assets" / "RunFixed.clip", layer));
    db.refresh();
    const AssetInfo* info = db.findByPath(root / "Assets" / "RunFixed.clip");
    CHECK(info != nullptr);
    if (!info) return;
    CHECK(importOutdatedClips(db).size() == 1);
    const Skeleton arm = makeArm();
    auto tipAngle = [&](float time) {
        AnimationClipSet compiled;
        readClips(db.importedPath(info->id, ".anim"), compiled, ClipLoad::All);
        std::vector<BoneTransform> pose;
        sampleClip(compiled.clips[0], mapTracks(compiled.clips[0], arm), arm, time, false, pose);
        return quatToEuler(pose[1].rotation).z;
    };
    CHECK(near(tipAngle(0.5f), 55.0f, 0.2f) && near(tipAngle(1.0f), 100.0f, 0.2f));
    // a better import of the file (the base now turns 60 degrees): the correction stays, over the new base
    set.clips = {importedBend(60.0f)};
    fs::last_write_time(db.importedPath(info->id, ".anim"), fs::file_time_type::clock::now() - std::chrono::seconds(10), ec);
    CHECK(writeClips(db.importedPath(model, ".anim"), set));
    AnimationAssets::instance().clear();
    CHECK(importOutdatedClips(db).size() == 1);  // its base changed: compiled again
    CHECK(importOutdatedClips(db).empty());      // nothing changed since
    CHECK(near(tipAngle(0.5f), 40.0f, 0.2f) && near(tipAngle(1.0f), 70.0f, 0.2f));
    // override with a weight and a range: half of 0 degrees after 0.5 s
    layer.tracks[0].mode = LayerMode::Override;
    layer.tracks[0].weight = 0.5f;
    layer.tracks[0].from = 0.5f;
    layer.tracks[0].curves[2].keys = {key(0, 0)};
    AnimationClip over;
    CHECK(compileLayered(layer, projectBaseResolver(), over));
    std::vector<BoneTransform> pose;
    sampleClip(over, mapTracks(over, arm), arm, 1.0f, false, pose);
    CHECK(near(quatToEuler(pose[1].rotation).z, 30.0f, 0.5f));
    sampleClip(over, mapTracks(over, arm), arm, 0.25f, false, pose);
    CHECK(near(quatToEuler(pose[1].rotation).z, 15.0f, 0.5f));  // before the range: the base
    // baked into a clip of its own, the base and the layer
    ClipSource baked = sourceFromClip(over);
    CHECK(!baked.base.valid() && baked.tracks.size() >= 2);
    AnimationClip again;
    CHECK(compileClip(baked, again));
    sampleClip(again, mapTracks(again, arm), arm, 1.0f, false, pose);
    CHECK(near(quatToEuler(pose[1].rotation).z, 30.0f, 0.5f));
    // the root velocity of an "in place" clip survives sourceFromClip -> JSON -> compileClip (retargeted clips)
    over.rootVelocity = {0.5f, 0.0f, -3.0f};
    ClipSource moving = sourceFromClip(over);
    ClipSource reread;
    CHECK(ClipSource::fromJson(moving.toJson(), reread));
    AnimationClip compiledMoving;
    CHECK(compileClip(reread, compiledMoving));
    CHECK(compiledMoving.rootVelocity.x == 0.5f && compiledMoving.rootVelocity.z == -3.0f);
    setActiveAssets(nullptr);
    AnimationAssets::instance().clear();
    db.close();
    fs::remove_all(root, ec);
}

void testReduce() {
    std::printf("key reduction\n");
    // motion capture: a key every frame (60 Hz, 2 s) of a smooth angle with a little noise
    ClipSource c;
    c.length = 2.0f;
    c.sampleRate = 60.0f;
    SourceTrack r;
    r.bone = "tip";
    r.channel = BoneChannel::Rotation;
    r.curves.resize(3);
    for (int f = 0; f <= 120; ++f) {
        const float t = static_cast<float>(f) / 60.0f;
        CurveKey k = key(t, 40.0f * std::sin(t * 3.0f) + 0.05f * std::sin(t * 97.0f));
        k.tangent = TangentMode::Auto;
        r.curves[2].keys.push_back(k);
    }
    r.curves[2].updateTangents();
    SourceTrack p;
    p.bone = "tip";
    p.channel = BoneChannel::Position;
    p.curves.resize(3);
    for (int f = 0; f <= 120; ++f) {
        CurveKey k = key(static_cast<float>(f) / 60.0f, 1.0f);
        p.curves[1].keys.push_back(k);
    }
    c.tracks = {r, p};
    const ClipSource original = c;
    ReduceSettings settings;
    settings.angleTolerance = 0.5f;
    settings.positionTolerance = 0.001f;
    const ReduceResult res = reduceKeys(c, settings);
    std::printf("  %zu keys -> %zu, max %.3f deg, %.4f m\n", res.keysBefore, res.keysAfter, res.maxAngleError, res.maxPositionError);
    CHECK(res.keysAfter < res.keysBefore / 3);
    CHECK(res.maxAngleError <= 0.5f && res.maxPositionError <= 0.001f);
    CHECK(c.tracks[1].curves[1].keys.size() == 2);  // a constant curve: the ends
    // the pose: the tip's end within the tolerance at every frame (cm / degrees)
    AnimationClip a, b;
    CHECK(compileClip(original, a) && compileClip(c, b));
    const Skeleton arm = makeArm();
    std::vector<BoneTransform> pa, pb;
    std::vector<Mat34> ma, mb;
    float worstAngle = 0, worstCm = 0;
    for (int f = 0; f <= 120; ++f) {
        const float t = static_cast<float>(f) / 60.0f;
        sampleClip(a, mapTracks(a, arm), arm, t, false, pa);
        sampleClip(b, mapTracks(b, arm), arm, t, false, pb);
        localToModel(arm, pa, ma);
        localToModel(arm, pb, mb);
        worstAngle = std::max(worstAngle, angleBetween(pa[1].rotation, pb[1].rotation) / 0.0174533f);
        worstCm = std::max(worstCm, std::sqrt(distanceSq(ma[1].point({0, 1, 0}), mb[1].point({0, 1, 0}))) * 100.0f);
    }
    std::printf("  pose: worst %.3f deg, %.3f cm\n", worstAngle, worstCm);
    CHECK(worstAngle <= 0.6f && worstCm <= 1.2f);
}

void testLoopAndTime() {
    std::printf("loop repair, trim, retime, smoothing\n");
    ClipSource c;
    c.length = 1.0f;
    SourceTrack t;
    t.component = "Test.Glow";
    t.field = "level";
    t.curves.resize(1);
    for (int f = 0; f <= 30; ++f) t.curves[0].keys.push_back(key(static_cast<float>(f) / 30.0f, static_cast<float>(f) * 0.4f + std::sin(static_cast<float>(f))));
    t.curves[0].updateTangents();
    SourceTrack yaw;
    yaw.bone = "tip";
    yaw.channel = BoneChannel::Rotation;
    yaw.curves.resize(3);
    yaw.curves[1].keys = {key(0, 0), key(0.5f, 180), key(1.0f, 365)};  // a whole turn and 5 degrees
    c.tracks = {t, yaw};
    fixLoop(c, 6);
    const Curve& v = c.tracks[0].curves[0];
    CHECK(near(v.evaluate(0.0f), v.evaluate(1.0f), 1e-3f));
    const float h = 1e-4f;  // the speed where the end meets the start
    const float slope0 = (v.evaluate(h) - v.evaluate(0.0f)) / h, slope1 = (v.evaluate(1.0f) - v.evaluate(1.0f - h)) / h;
    std::printf("  loop: value %.3f / %.3f, slope %.2f / %.2f\n", v.evaluate(0.0f), v.evaluate(1.0f), slope0, slope1);
    CHECK(near(v.keys.front().outTangent, v.keys.back().inTangent, 1e-4f));
    CHECK(near(slope0, slope1, 0.1f * std::max(1.0f, std::fabs(slope0))));
    CHECK(near(v.evaluate(0.5f), 0.5f * 0.4f * 30.0f + std::sin(15.0f), 0.3f));  // the middle is untouched
    CHECK(near(c.tracks[1].curves[1].evaluate(1.0f), 360.0f, 1e-3f));  // a whole turn is kept, the 5 degrees go
    CHECK(c.loop);

    ClipSource d = c;
    ClipEvent e;
    e.time = 0.6f;
    e.name = "Hit";
    d.events = {e};
    const float before = d.tracks[0].curves[0].evaluate(0.6f);
    trimClip(d, 0.2f, 0.8f);
    CHECK(near(d.length, 0.6f) && d.events.size() == 1 && near(d.events[0].time, 0.4f));
    CHECK(near(d.tracks[0].curves[0].evaluate(0.4f), before, 0.02f));
    retimeRange(d, 0.0f, 0.2f, 2.0f);  // the first 0.2 s twice as fast
    CHECK(near(d.length, 0.5f) && near(d.events[0].time, 0.3f));

    ClipSource s = c;
    smoothKeys(s, {}, 1.0f, 2, 0.0f, 1.0f);
    float rough = 0, smooth = 0;
    for (size_t k = 1; k + 1 < c.tracks[0].curves[0].keys.size(); ++k) {
        auto second = [&](const Curve& cv) { return std::fabs(cv.keys[k - 1].value - 2 * cv.keys[k].value + cv.keys[k + 1].value); };
        rough += second(c.tracks[0].curves[0]);
        smooth += second(s.tracks[0].curves[0]);
    }
    CHECK(smooth < rough * 0.6f);
}

void testFootContacts() {
    std::printf("foot contacts\n");
    // a hip with two legs: each foot goes down twice in a 2 s cycle (left at 0.0 and 1.0, right at 0.5 and 1.5)
    Skeleton s;
    auto bone = [&](const char* name, int parent, Vec3 at) {
        Bone b;
        b.name = name;
        b.nameHash = nameHash(name);
        b.parent = parent;
        b.rest.translation = at;
        b.inverseBind = inverse(toMatrix(b.rest));
        s.bones.push_back(b);
    };
    bone("Hips", -1, {0, 1, 0});
    bone("LeftFoot", 0, {-0.2f, -1, 0});
    bone("RightFoot", 0, {0.2f, -1, 0});
    CHECK(findFootBone(s, true) == 1 && findFootBone(s, false) == 2);
    ClipSource c;
    c.length = 2.0f;
    for (int side = 0; side < 2; ++side) {
        SourceTrack t;
        t.bone = side == 0 ? "LeftFoot" : "RightFoot";
        t.channel = BoneChannel::Position;
        t.curves.resize(3);
        for (int f = 0; f <= 60; ++f) {
            const float time = static_cast<float>(f) / 30.0f;
            const float phase = std::fmod(time + (side == 0 ? 0.0f : 0.5f), 1.0f);  // down in the first half of each second
            const float lift = phase < 0.45f ? 0.0f : 0.15f * std::sin((phase - 0.45f) / 0.55f * 3.14159f);
            const float forward = phase < 0.45f ? 0.0f : 0.6f * (phase - 0.45f) / 0.55f;
            t.curves[0].keys.push_back(key(time, side == 0 ? -0.2f : 0.2f));
            t.curves[1].keys.push_back(key(time, -1.0f + lift));
            t.curves[2].keys.push_back(key(time, -forward));
        }
        for (Curve& cv : t.curves) {
            for (CurveKey& k : cv.keys) k.interpolation = Interpolation::Linear;
            cv.updateTangents();
        }
        c.tracks.push_back(t);
    }
    AnimationClip compiled;
    CHECK(compileClip(c, compiled));
    FootSettings settings;
    settings.eventName = "Footstep";
    const FootResult r = detectFootContacts(c, compiled, s, settings);
    std::printf("  left %d, right %d (%s, %s)\n", r.left, r.right, r.leftBone.c_str(), r.rightBone.c_str());
    CHECK(r.left == 2 && r.right == 2);
    CHECK(c.markers.size() == 4 && c.events.size() == 4 && !c.events[0].server);
    int l = 0;
    for (const ClipMarker& m : c.markers) l += m.name == "FootL";
    CHECK(l == 2);
}

void run() {
    testLayer();
    testReduce();
    testLoopAndTime();
    testFootContacts();
}

}  // namespace tools
