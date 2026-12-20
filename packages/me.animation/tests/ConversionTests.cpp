// Tests of imported takes converted to Studio clips (ClipConversion.h) and of clip regions (.clip "region",
// .anim v4, updateRegion). Included by AnimationTests.cpp (one test program).
#include "me/animation/ClipConversion.h"
#include "me/animation/CurveTools.h"

#include <nlohmann/json.hpp>

namespace conversion {

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

// A take of a second: the arm swings 0 -> 60 -> 0 degrees about X, the hips bob.
AnimationClip makeTake(float swing = 60.0f) {
    AnimationClip c;
    c.name = "Wave";
    c.nameHash = nameHash(c.name);
    c.duration = 1.0f;
    c.sampleRate = 30.0f;
    c.frameCount = 31;
    AnimationTrack arm, hips;
    arm.bone = "Arm";
    arm.boneHash = nameHash(arm.bone);
    hips.bone = "Hips";
    hips.boneHash = nameHash(hips.bone);
    for (uint32_t f = 0; f < c.frameCount; ++f) {
        const float t = static_cast<float>(f) / 30.0f;
        const float angle = swing * std::sin(t * 3.14159265f) * 3.14159265f / 180.0f;
        arm.rotations.push_back(axisAngle({1, 0, 0}, angle));
        hips.translations.push_back({0, 1.0f + 0.05f * std::sin(t * 6.2831853f), 0});
    }
    c.tracks = {arm, hips};
    c.events.push_back({0.5f, "Peak", nameHash("Peak"), false, 0.0f, ""});
    return c;
}

const AnimationTrack* trackOf(const AnimationClip& c, const char* bone) {
    for (const AnimationTrack& t : c.tracks)
        if (t.bone == bone) return &t;
    return nullptr;
}

void testConvert() {
    std::printf("conversion: takes to Studio clips\n");
    CHECK(convertsTakes(nlohmann::json::object()));
    CHECK(convertsTakes(nlohmann::json{{"animation", {{"convert", true}}}}));
    CHECK(!convertsTakes(nlohmann::json{{"animation", {{"convert", false}}}}));

    const AnimationClip take = makeTake();
    ClipSource clip = convertTake(take, 0x1234);
    CHECK(clip.source.model == 0x1234 && clip.source.take == "Wave" && clip.source.takeHash == takeHash(take));
    CHECK(!clipEdited(clip));
    size_t keys = 0;
    for (const SourceTrack& t : clip.tracks)
        for (const Curve& c : t.curves) keys += c.keys.size();
    CHECK(keys > 0 && keys < 31 * 6);  // reduced from a key per frame
    CHECK(clip.events.size() == 1 && clip.events[0].name == "Peak");
    // compiled, it plays the take within the tolerance
    AnimationClip compiled;
    CHECK(compileClip(clip, compiled));
    const AnimationTrack* a = trackOf(compiled, "Arm");
    const AnimationTrack* b = trackOf(take, "Arm");
    CHECK(a && b && a->rotations.size() == b->rotations.size());
    float worst = 0.0f;
    for (size_t f = 0; a && b && f < a->rotations.size(); ++f) worst = std::max(worst, angleBetween(a->rotations[f], b->rotations[f]));
    CHECK(worst < 0.6f * 3.14159265f / 180.0f);
    // the hash leaves out source and region, but not keys
    ClipSource regional = clip;
    regional.region.preset = "rightArm";
    CHECK(!clipEdited(regional));
    ClipSource edited = clip;
    edited.tracks[0].curves[0].keys[0].value += 5.0f;
    CHECK(clipEdited(edited));
    // the file keeps source and region
    ClipSource back;
    CHECK(ClipSource::fromJson(regional.toJson(), back));
    CHECK(back.source.model == 0x1234 && back.source.takeHash == clip.source.takeHash && back.source.clipHash == clip.source.clipHash);
    CHECK(back.region.preset == "rightArm" && !clipEdited(back));
    CHECK(takeFileName("mixamo.com|Take: 1?") == "mixamo.com_Take_ 1_");
    CHECK(convertedFolder("/p/Assets/Hero.fbx") == fs::path("/p/Assets/Hero Animations"));
}

void testReimport() {
    std::printf("conversion: reimport keeps edits\n");
    const fs::path dir = fs::temp_directory_path() / "me_conversion_tests";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const fs::path model = dir / "Hero.fbx";
    AnimationClipSet takes;
    takes.clips.push_back(makeTake());
    AnimationClipSet play;
    ConvertReport r = convertModelTakes(model, 77, takes, play);
    const fs::path file = convertedFolder(model) / "Wave.clip";
    CHECK(r.written == 1 && r.files.size() == 1 && fs::exists(file) && r.warnings.empty());
    CHECK(play.clips.size() == 1 && play.clips[0].name == "Wave" && play.clips[0].nameHash == takes.clips[0].nameHash);
    // the same take again: nothing written
    r = convertModelTakes(model, 77, takes, play);
    CHECK(r.written == 0 && r.kept == 0);
    // a changed take regenerates a clip nobody edited
    takes.clips[0] = makeTake(45.0f);
    r = convertModelTakes(model, 77, takes, play);
    CHECK(r.written == 1);
    // the user edits the clip, then the take changes again: the edit stays, the clip is marked
    ClipSource clip;
    CHECK(readClipSource(file, clip));
    clip.length = 2.0f;  // an edit
    CHECK(writeClipSource(file, clip));
    takes.clips[0] = makeTake(30.0f);
    r = convertModelTakes(model, 77, takes, play);
    CHECK(r.written == 0 && r.kept == 1 && r.stale == 1);
    ClipSource after;
    CHECK(readClipSource(file, after) && after.length == 2.0f && after.source.pendingTakeHash == takeHash(takes.clips[0]));
    CHECK(play.clips[0].duration == 2.0f);  // the model plays the user's clip
    // another model's clip of the same name is not touched
    r = convertModelTakes(model, 78, takes, play);
    CHECK(r.warnings.size() == 1 && play.clips[0].duration == 1.0f);

    // patching the model's compiled set after a clip was compiled
    const fs::path anim = dir / "model.anim";
    CHECK(writeClips(anim, takes));
    AnimationClip compiled;
    CHECK(compileClip(after, compiled));
    compiled.name = "SomethingElse";
    CHECK(patchModelClip(anim, "Wave", compiled));
    AnimationClipSet patched;
    CHECK(readClips(anim, patched, ClipLoad::All) && patched.clips.size() == 1 && patched.clips[0].name == "Wave" && patched.clips[0].duration == 2.0f);
    CHECK(!patchModelClip(anim, "Missing", compiled));
    fs::remove_all(dir, ec);
}

void testRegions() {
    std::printf("regions: from keys, in files, compiled\n");
    Skeleton s;
    auto add = [&](const char* name, int parent) {
        Bone b;
        b.name = name;
        b.nameHash = nameHash(name);
        b.parent = parent;
        s.bones.push_back(b);
        return static_cast<int>(s.bones.size()) - 1;
    };
    const int hips = add("Hips", -1), spine = add("Spine", hips), arm = add("Arm", spine);
    add("Hand", arm);
    add("Leg", hips);
    (void)arm;
    ClipSource clip;
    auto key = [&](const char* bone) {
        SourceTrack t;
        t.bone = bone;
        t.curves.assign(3, Curve{});
        t.curves[0].setKey(0.0f, 10.0f);
        clip.tracks.push_back(t);
    };
    key("Arm");
    key("Hand");
    CHECK(updateRegion(clip, &s) && clip.region.bones == std::vector<std::string>{"Arm"});
    key("Spine");
    updateRegion(clip, &s);
    CHECK(clip.region.bones == std::vector<std::string>{"Spine"});
    key("Hips");  // the root: the whole body
    updateRegion(clip, &s);
    CHECK(clip.region.empty());
    ClipSource locked;
    locked.region.preset = "upperBody";
    locked.region.locked = true;
    locked.tracks = clip.tracks;
    CHECK(!updateRegion(locked, &s) && locked.region.preset == "upperBody");
    (void)spine;

    // compiled and through .anim v4
    ClipSource arms;
    arms.name = "Wave";
    arms.tracks = {clip.tracks[0]};
    arms.region.bones = {"Arm"};
    arms.region.exclude = {"Hand"};
    AnimationClip compiled;
    CHECK(compileClip(arms, compiled) && compiled.hasRegion() && compiled.regionBones == std::vector<std::string>{"Arm"});
    const fs::path file = fs::temp_directory_path() / "me_region_test.anim";
    AnimationClipSet set;
    set.clips.push_back(compiled);
    CHECK(writeClips(file, set) && clipFileVersion(file) == kClipFileVersion);
    AnimationClipSet back;
    CHECK(readClips(file, back, ClipLoad::Metadata) && back.clips.size() == 1);
    CHECK(back.clips[0].regionBones == std::vector<std::string>{"Arm"} && back.clips[0].regionExclude == std::vector<std::string>{"Hand"});
    std::error_code ec;
    fs::remove(file, ec);
}

void run() {
    testConvert();
    testReimport();
    testRegions();
}

}  // namespace conversion
