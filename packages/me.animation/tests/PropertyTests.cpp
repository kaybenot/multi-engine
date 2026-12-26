// Tests of clips made in the editor (.clip): curves, the source format, compiling, the .anim v3 file,
// property tracks (mixing, addresses), the network (a door both sides compute, a late player) and
// clip events. Included by AnimationTests.cpp (one test program).
#include <array>
#include <cstring>
#include <filesystem>
#include <unordered_map>

#include "BinaryIO.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipSource.h"
#include "me/animation/ClipTools.h"
#include "me/animation/PropertyAnimation.h"
#include "me/assets/AssetDatabase.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/GameModule.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

namespace props {

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

CurveKey key(float t, float v, Interpolation i = Interpolation::Cubic) {
    CurveKey k;
    k.time = t;
    k.value = v;
    k.interpolation = i;
    return k;
}

void testCurves() {
    std::printf("curves\n");
    Curve c;
    c.keys = {key(0, 0, Interpolation::Constant), key(1, 10, Interpolation::Linear), key(2, 20), key(3, 0)};
    c.updateTangents();
    CHECK(near(c.evaluate(-1), 0) && near(c.evaluate(0.5f), 0));  // constant segment: the first key's value
    CHECK(near(c.evaluate(1.5f), 15));                              // linear
    CHECK(near(c.evaluate(5), 0));                                  // after the last key
    // clamped: flat at the extreme (key 2 is a maximum), no overshoot between keys
    CHECK(near(c.keys[2].outTangent, 0));
    float highest = 0;
    for (float t = 2; t <= 3; t += 0.01f) highest = std::max(highest, c.evaluate(t));
    CHECK(highest <= 20.0f + 1e-3f);
    // Hermite with given tangents: the value and the slope at the ends
    Curve h;
    h.keys = {key(0, 0), key(1, 1)};
    h.keys[0].tangent = h.keys[1].tangent = TangentMode::Free;
    h.keys[0].outTangent = 2;
    h.keys[1].inTangent = 0;
    CHECK(near(h.evaluate(0), 0) && near(h.evaluate(1), 1));
    CHECK(near((h.evaluate(0.001f) - h.evaluate(0)) / 0.001f, 2.0f, 0.02f));
    CHECK(near((h.evaluate(1) - h.evaluate(0.999f)) / 0.001f, 0.0f, 0.02f));
    // weighted tangents at 1/3 are the same Hermite curve; heavier ones bend it
    Curve w = h;
    w.keys[0].outWeight = 0.9f;
    CHECK(!near(w.evaluate(0.3f), h.evaluate(0.3f), 1e-3f) && near(w.evaluate(1), 1) && near(w.evaluate(0), 0));
    // auto: smooth through the middle key (slope of the neighbours)
    Curve a;
    a.keys = {key(0, 0), key(1, 1), key(2, 4)};
    for (CurveKey& k : a.keys) k.tangent = TangentMode::Auto;
    a.updateTangents();
    CHECK(near(a.keys[1].outTangent, 2.0f));
    // setKey replaces a key at the same time, inserts in order otherwise
    Curve s;
    CHECK(s.setKey(1, 5) == 0 && s.setKey(0, 2) == 0 && s.setKey(1, 6) == 1 && s.keys.size() == 2 && near(s.keys[1].value, 6));
    // Euler: degrees <-> rotation, unwrapped near the previous angles
    const Quat q = eulerToQuat({30, 45, -10});
    CHECK(sameRotation(q, quatFromYawPitchRoll(45 * 0.0174533f, 30 * 0.0174533f, -10 * 0.0174533f)));
    const Vec3 e = quatToEuler(q, {0, 0, 0});
    CHECK(near(e, {30, 45, -10}, 1e-2f));
    const Vec3 e2 = quatToEuler(eulerToQuat({0, 350, 0}), {0, 340, 0});  // no jump to -10
    CHECK(near(e2.y, 350.0f, 1e-2f));
    const Vec3 e3 = quatToEuler(eulerToQuat({0, 370, 0}), {0, 360, 0});
    CHECK(near(e3.y, 370.0f, 1e-2f));
}

ClipSource doorClip() {
    ClipSource c;
    c.name = "DoorOpen";
    c.length = 2.0f;
    c.loop = false;
    SourceTrack rot;
    rot.component = kTransformName;
    rot.field = "rotation";
    rot.type = PropertyType::Quat;
    rot.curves.resize(3);
    rot.curves[1].keys = {key(0, 0, Interpolation::Linear), key(2, 90, Interpolation::Linear)};  // yaw 0 -> 90 degrees
    c.tracks.push_back(rot);
    ClipEvent opened;
    opened.time = 1.5f;
    opened.name = "Opened";
    opened.server = true;
    opened.value = 3;
    opened.text = "hinge";
    c.events.push_back(opened);
    ClipEvent creak;
    creak.time = 0.25f;
    creak.name = "Creak";
    creak.server = false;
    c.events.push_back(creak);
    return c;
}

void testSourceAndFiles() {
    std::printf("clip source and .anim v3\n");
    ClipSource c = doorClip();
    SourceTrack bone;
    bone.bone = "tip";
    bone.channel = BoneChannel::Rotation;
    bone.curves.resize(3);
    bone.curves[2].keys = {key(0, 0), key(2, 90)};
    c.tracks.push_back(bone);
    SourceTrack lamp;
    lamp.target = 0x1234;
    lamp.label = "Lamp";
    lamp.component = "MultiEngine.PointLight";
    lamp.field = "intensity";
    lamp.side = TrackSide::Client;
    lamp.curves.resize(1);
    lamp.curves[0].keys = {key(0, 1), key(1, 5)};
    c.tracks.push_back(lamp);
    SourceTrack on;
    on.component = "Game.Shared.Switch";
    on.field = "On";
    on.type = PropertyType::Bool;
    on.curves.resize(1);
    on.curves[0].keys = {key(0, 0), key(1, 1), key(1.5f, 0)};
    c.tracks.push_back(on);
    CHECK(c.validate().empty());
    // JSON round trip (the file)
    ClipSource back;
    CHECK(ClipSource::fromJson(c.toJson(), back));
    CHECK(back.tracks.size() == 4 && back.tracks[2].target == 0x1234 && back.tracks[2].side == TrackSide::Client && back.events.size() == 2);
    CHECK(back.tracks[0].curves[1].keys.size() == 2 && back.tracks[0].curves[1].keys[1].interpolation == Interpolation::Linear);
    CHECK(near(back.tracks[0].curves[1].evaluate(1), 45));
    // forbidden: what plays animations, network markers
    ClipSource bad = c;
    bad.tracks[0].component = kAnimationPlayerName;
    CHECK(!bad.validate().empty());
    bad = c;
    bad.tracks.push_back(c.tracks[0]);  // the same address twice
    CHECK(!bad.validate().empty());

    AnimationClip clip;
    std::string error;
    CHECK(compileClip(c, clip, &error));
    CHECK(clip.frameCount == 61 && near(clip.sampleRate, 30) && !clip.loops());
    CHECK(clip.tracks.size() == 1 && clip.tracks[0].rotations.size() == 61 && clip.tracks[0].translations.empty() && clip.tracks[0].scales.empty());
    CHECK(clip.properties.size() == 3 && clip.properties[0].samples.size() == 61 * 4);
    float v[4];
    sampleProperty(clip.properties[0], clipFrame(clip, 1.0f, false), v);
    CHECK(sameRotation(Quat{v[0], v[1], v[2], v[3]}, eulerToQuat({0, 45, 0})));
    CHECK(sampleStepped(clip.properties[2], 0.5f) == 0 && sampleStepped(clip.properties[2], 1.2f) == 1 && sampleStepped(clip.properties[2], 1.9f) == 0);
    CHECK(clip.events.size() == 2 && clip.events[0].name == "Opened" && clip.events[0].nameHash == nameHash("Opened"));

    const fs::path dir = fs::temp_directory_path() / "me_animation_clip_tests";
    fs::create_directories(dir);
    AnimationClipSet set;
    set.clips = {clip};
    CHECK(writeClips(dir / "c.anim", set, &error));
    AnimationClipSet meta, server, all;
    CHECK(readClips(dir / "c.anim", meta, ClipLoad::Metadata, &error) && readClips(dir / "c.anim", server, ClipLoad::Properties, &error) &&
          readClips(dir / "c.anim", all, ClipLoad::All, &error));
    CHECK(meta.clips[0].properties.size() == 3 && meta.clips[0].properties[0].samples.empty() && meta.clips[0].events.size() == 2);
    CHECK(meta.clips[0].events[0].text == "hinge" && near(meta.clips[0].events[0].value, 3) && meta.clips[0].events[0].server);
    CHECK(server.clips[0].properties[0].samples.size() == 61 * 4 && server.clips[0].tracks.empty());  // the server reads no bones
    CHECK(server.clips[0].properties[1].target == 0x1234 && server.clips[0].properties[1].side == TrackSide::Client);
    CHECK(all.clips[0].tracks.size() == 1 && all.clips[0].tracks[0].rotations.size() == 61 && all.clips[0].tracks[0].translations.empty());
    // a bone channel the clip leaves alone keeps the rest value
    const Skeleton arm = makeArm();
    std::vector<BoneTransform> pose;
    sampleClip(all.clips[0], mapTracks(all.clips[0], arm), arm, 2.0f, false, pose);
    CHECK(near(pose[1].translation, {0, 1, 0}) && sameRotation(pose[1].rotation, eulerToQuat({0, 0, 90})));

    // a version 2 file (written by the importer of 0.4) is still read
    {
        Writer w;
        w.u32(0x4E41454D);
        w.u32(2);
        w.u32(1);
        w.str("Old");
        w.f32(1.0f);
        w.f32(1.0f);
        w.u32(2);
        w.u32(kClipLoop);
        w.vec3({0, 0, -1});
        w.u32(1);
        const size_t at = w.size();
        w.u64(0);
        w.patchU64(at, w.size());
        w.str("tip");
        w.u8(2);  // animated rotation
        w.vec3({0, 1, 0});
        w.quat(Quat{});
        w.quat(axisAngle({0, 0, 1}, 1.0f));
        w.vec3({1, 1, 1});
        CHECK(w.save(dir / "old.anim", &error));
        AnimationClipSet old;
        CHECK(readClips(dir / "old.anim", old, ClipLoad::All, &error));
        CHECK(old.clips.size() == 1 && old.clips[0].tracks.size() == 1 && old.clips[0].tracks[0].rotations.size() == 2 && old.clips[0].properties.empty());
        CHECK(near(old.clips[0].rootVelocity, {0, 0, -1}) && clipFileVersion(dir / "old.anim") == 2);
    }
    // a .clip file compiled
    CHECK(writeClipSource(dir / "Door.clip", doorClip(), &error));
    CHECK(compileClipFile(dir / "Door.clip", dir / "door.anim", &error));
    AnimationClipSet door;
    CHECK(readClips(dir / "door.anim", door, ClipLoad::All, &error) && door.clips.size() == 1 && door.clips[0].name == "DoorOpen");
    fs::remove_all(dir);
}

// A float component every test world has.
struct Glow {
    float level = 0.0f;
    Vec3 color{1, 1, 1};
    Quat spin;
    uint32_t mode = 0;
    float quiet = 0.0f;  // not replicated
};
struct Silent {  // a component without replicated fields
    float value = 0.0f;
};
constexpr const char* kGlowName = "Test.Glow";
constexpr const char* kSilentName = "Test.Silent";

void registerTestComponents(ComponentRegistry& reg) {
    reg.add<Glow>(kGlowName, {ME_FIELD(Glow, level, Float, Unreliable), ME_FIELD(Glow, color, Vec3, Reliable), ME_FIELD(Glow, spin, Quat, Unreliable),
                              ME_FIELD(Glow, mode, UInt, Reliable), ME_FIELD(Glow, quiet, Float, None)});
    reg.add<Silent>(kSilentName, {ME_FIELD(Silent, value, Float, None)});
}

ComponentRegistry& testRegistry() {
    static ComponentRegistry reg = [] {
        ComponentRegistry r;
        registerBuiltins(r);
        registerAnimationComponents(r);
        registerTestComponents(r);
        r.finalize();
        return r;
    }();
    return reg;
}

PropertyTrack floatTrack(uint64_t target, const char* field, std::vector<float> samples) {
    PropertyTrack t;
    t.target = target;
    t.component = kGlowName;
    t.field = field;
    t.type = PropertyType::Float;
    t.samples = std::move(samples);
    return t;
}

std::shared_ptr<AnimationClipSet> clipWith(std::vector<PropertyTrack> tracks, uint32_t flags = 0, const char* name = "c") {
    auto set = std::make_shared<AnimationClipSet>();
    AnimationClip c;
    c.name = name;
    c.duration = 1.0f;
    c.sampleRate = 1.0f;
    c.frameCount = 2;
    c.flags = flags;
    c.properties = std::move(tracks);
    set->clips.push_back(std::move(c));
    return set;
}

void testMixing() {
    std::printf("property mixing\n");
    World world(testRegistry());
    const EntityId e = world.create();
    world.add<Glow>(e)->level = 7.0f;
    auto a = clipWith({floatTrack(0, "level", {0, 10})});
    auto b = clipWith({floatTrack(0, "level", {100, 100})});
    PropertyTrack q;
    q.component = kGlowName;
    q.field = "spin";
    q.type = PropertyType::Quat;
    const Quat r0 = axisAngle({0, 1, 0}, 0.0f), r1 = axisAngle({0, 1, 0}, 1.0f);
    q.samples = {r0.x, r0.y, r0.z, r0.w, r1.x, r1.y, r1.z, r1.w};
    PropertyTrack mode;
    mode.component = kGlowName;
    mode.field = "mode";
    mode.type = PropertyType::UInt;
    mode.stepTimes = {0.0f};
    mode.stepValues = {3};
    auto c = clipWith({q, mode});
    AttachmentIndex tree;
    PropertySide local;
    local.local = true;
    EntityProperties props;
    // one clip at 0.5 s: halfway between its frames
    props.begin();
    props.add(a->clips[0], props.slotsOf(a, a->clips[0]), 0.5f, false, 1.0f);
    props.apply(world, e, local, tree, 1, nullptr);
    CHECK(near(world.get<Glow>(e)->level, 5.0f));
    // a cross-fade 25 / 75: linear by weight
    props.begin();
    props.add(a->clips[0], props.slotsOf(a, a->clips[0]), 0.5f, false, 0.25f);
    props.add(b->clips[0], props.slotsOf(b, b->clips[0]), 0.5f, false, 0.75f);
    props.apply(world, e, local, tree, 2, nullptr);
    CHECK(near(world.get<Glow>(e)->level, 76.25f));
    // keep: a field only one motion has follows that motion alone
    props.begin();
    props.add(a->clips[0], props.slotsOf(a, a->clips[0]), 1.0f, false, 0.3f);
    props.add(c->clips[0], props.slotsOf(c, c->clips[0]), 0.5f, false, 0.7f);
    props.apply(world, e, local, tree, 3, nullptr);
    CHECK(near(world.get<Glow>(e)->level, 10.0f));
    CHECK(sameRotation(world.get<Glow>(e)->spin, axisAngle({0, 1, 0}, 0.5f)) && world.get<Glow>(e)->mode == 3);
    // quaternions mixed: halfway between two motions' rotations
    auto d = clipWith({q});
    d->clips[0].properties[0].samples = {r1.x, r1.y, r1.z, r1.w, r1.x, r1.y, r1.z, r1.w};
    auto zero = clipWith({q});
    zero->clips[0].properties[0].samples = {-r0.x, -r0.y, -r0.z, -r0.w, -r0.x, -r0.y, -r0.z, -r0.w};  // the same rotation, the other sign
    props.begin();
    props.add(d->clips[0], props.slotsOf(d, d->clips[0]), 0, false, 0.5f);
    props.add(zero->clips[0], props.slotsOf(zero, zero->clips[0]), 0, false, 0.5f);
    props.apply(world, e, local, tree, 4, nullptr);
    CHECK(sameRotation(world.get<Glow>(e)->spin, axisAngle({0, 1, 0}, 0.5f)));
    // nothing plays: keep leaves the last value
    props.begin();
    props.apply(world, e, local, tree, 5, nullptr);
    CHECK(near(world.get<Glow>(e)->level, 10.0f) && props.idle());

    // restore: the field goes back to its value from before; in a fade the rest of the weight is that value
    World w2(testRegistry());
    const EntityId f = w2.create();
    w2.add<Glow>(f)->level = 4.0f;
    auto r = clipWith({floatTrack(0, "level", {20, 20})}, kClipRestoreAfter);
    EntityProperties p2;
    p2.begin();
    p2.add(r->clips[0], p2.slotsOf(r, r->clips[0]), 0, false, 0.5f);
    p2.apply(w2, f, local, tree, 1, nullptr);
    CHECK(near(w2.get<Glow>(f)->level, 12.0f));
    p2.begin();
    p2.apply(w2, f, local, tree, 2, nullptr);
    CHECK(near(w2.get<Glow>(f)->level, 4.0f));
}

// Tracks of blend shapes: no component is needed, nothing is written into one, and the weights go when the motion does.
void testBlendShapeTracks() {
    std::printf("blend shape tracks\n");
    ClipSource source;
    source.name = "Smile";
    source.length = 1.0f;
    source.loop = false;
    SourceTrack t;
    t.component = kBlendShapesName;
    t.field = "mouth.smile_L";  // any name a file has
    t.type = PropertyType::Float;
    t.curves.resize(1);
    t.curves[0].keys = {key(0, 0, Interpolation::Linear), key(1, 1, Interpolation::Linear)};
    source.tracks.push_back(t);
    ClipSource back;
    std::string error;
    CHECK(ClipSource::fromJson(source.toJson(), back, &error) && back.validate().empty());
    auto smile = std::make_shared<AnimationClipSet>();
    smile->clips.emplace_back();
    CHECK(compileClip(back, smile->clips[0], &error));
    CHECK(smile->clips[0].properties.size() == 1 && smile->clips[0].properties[0].field == t.field);
    // an imported clip made into one of its own keeps it
    const ClipSource converted = sourceFromClip(smile->clips[0]);
    CHECK(converted.findField(0, kBlendShapesName, t.field) >= 0);

    const uint32_t shape = blendShapeHash(t.field);
    BlendShapeWeights& weights = BlendShapeWeights::instance();
    ComponentRegistry registry;
    registerBuiltins(registry);
    registerRenderComponents(registry);
    registerAnimationComponents(registry);
    registry.finalize();
    World world(registry);
    const EntityId e = world.create();
    world.add<BlendShapes>(e)->set(shape, 0.2f);
    AttachmentIndex tree;
    PropertySide client;  // (neither local nor server)
    EntityProperties props;
    const auto play = [&](float time, float weight, const PropertySide& side, uint64_t frame) {
        props.begin();
        if (weight > 0.0f) props.add(smile->clips[0], props.slotsOf(smile, smile->clips[0]), time, false, weight);
        props.apply(world, e, side, tree, frame, nullptr);
    };
    float w = -1.0f;
    play(0.5f, 1.0f, client, 1);
    CHECK(weights.getClip(&world, e, shape, w) && near(w, 0.5f));
    CHECK(near(*world.get<BlendShapes>(e)->find(shape), 0.2f));
    // half faded in: half of what is beneath
    MeshData mesh;
    mesh.shapes.resize(1);
    mesh.shapes[0].name = t.field;
    const BlendShapeSet set(mesh);
    play(1.0f, 0.5f, client, 2);
    CHECK(near(weights.weightOf(&world, e, set, world.get<BlendShapes>(e), shape), 0.6f));
    play(0.0f, 0.0f, client, 3);
    CHECK(!weights.getClip(&world, e, shape, w) && props.idle());
    // stopped, or put aside for saving the scene
    play(0.5f, 1.0f, client, 4);
    props.writeOriginals(world);
    CHECK(!weights.getClip(&world, e, shape, w));
    props.showShapes(world);
    CHECK(weights.getClip(&world, e, shape, w) && near(w, 0.5f));
    props.restoreAll(world);
    CHECK(!weights.getClip(&world, e, shape, w));
    // a server has no faces
    PropertySide server;
    server.server = true;
    EntityProperties onServer;
    onServer.begin();
    onServer.add(smile->clips[0], onServer.slotsOf(smile, smile->clips[0]), 0.5f, false, 1.0f);
    onServer.apply(world, e, server, tree, 1, nullptr);
    CHECK(!weights.getClip(&world, e, shape, w));
    weights.forget(&world);
}

void testAddresses() {
    std::printf("property addresses\n");
    World world(testRegistry());
    // two instances of one prefab: the same part ids in each tree
    auto makeDoor = [&](float level) {
        const EntityId root = world.create();
        world.add<Transform>(root);
        world.add<Glow>(root)->level = level;
        const EntityId leaf = world.create();
        world.add<Transform>(leaf);
        world.add<Glow>(leaf);
        world.add<AnimationTarget>(leaf)->id = 0xABCD;
        world.add<Attachment>(leaf)->parent = root;
        const EntityId knob = world.create();  // deeper: hangs on the leaf
        world.add<Glow>(knob);
        world.add<AnimationTarget>(knob)->id = 0x77;
        world.add<Attachment>(knob)->parent = leaf;
        return std::array<EntityId, 3>{root, leaf, knob};
    };
    const auto door1 = makeDoor(1), door2 = makeDoor(2);
    auto clip = clipWith({floatTrack(0, "level", {5, 5}), floatTrack(0xABCD, "level", {6, 6}), floatTrack(0x77, "level", {8, 8}),
                          floatTrack(0x999, "level", {9, 9})},  // no such part: skipped, one warning
                         0, "Door");
    AttachmentIndex tree;
    PropertySide local;
    local.local = true;
    EntityProperties p1, p2;
    for (auto [props, root] : {std::pair{&p1, door1[0]}, std::pair{&p2, door2[0]}}) {
        props->begin();
        props->add(clip->clips[0], props->slotsOf(clip, clip->clips[0]), 0, false, 1);
        props->apply(world, root, local, tree, 1, nullptr);
    }
    for (const auto& door : {door1, door2}) {
        CHECK(near(world.get<Glow>(door[0])->level, 5) && near(world.get<Glow>(door[1])->level, 6) && near(world.get<Glow>(door[2])->level, 8));
    }
    CHECK(p1.missing() && p1.slotCount() == 4);
    // the bound component moves in its pool (another entity's Glow removed): still the right entity
    world.remove(world.registry().id<Glow>(), door1[0]);
    world.get<Glow>(door2[1])->level = 0;
    p2.begin();
    p2.add(clip->clips[0], p2.slotsOf(clip, clip->clips[0]), 0, false, 1);
    p2.apply(world, door2[0], local, tree, 2, nullptr);
    CHECK(near(world.get<Glow>(door2[1])->level, 6));
    // a part re-parented to another tree: found where it is now after the re-check
    world.get<Attachment>(door2[2])->parent = door1[1];
    world.get<Glow>(door2[2])->level = 0;
    tree.invalidate();
    p1.begin();
    p1.add(clip->clips[0], p1.slotsOf(clip, clip->clips[0]), 0, false, 1);
    p1.apply(world, door1[0], local, tree, 1000, nullptr);  // a later frame: targets looked up again
    CHECK(near(world.get<Glow>(door1[2])->level, 8));  // door1's own knob still found
}

void testSides() {
    std::printf("who computes a field\n");
    const ComponentRegistry& reg = testRegistry();
    const ComponentDesc& glow = *reg.find(kGlowName);
    const ComponentDesc& silent = *reg.find(kSilentName);
    PropertySide server, client, local;
    server.server = true;
    local.local = true;
    const FieldDesc& level = glow.fields[0];   // Unreliable
    const FieldDesc& quiet = glow.fields[4];   // None, in a replicated component
    const FieldDesc& value = silent.fields[0];  // None, nothing replicated
    CHECK(computesField(server, TrackSide::Auto, glow, level) && computesField(client, TrackSide::Auto, glow, level));
    CHECK(!computesField(server, TrackSide::Auto, glow, quiet) && computesField(client, TrackSide::Auto, glow, quiet));
    CHECK(computesField(server, TrackSide::Auto, silent, value) && computesField(client, TrackSide::Auto, silent, value));
    CHECK(!computesField(server, TrackSide::Client, glow, level) && computesField(client, TrackSide::Client, glow, level));
    CHECK(computesField(server, TrackSide::Server, glow, level) && !computesField(client, TrackSide::Server, glow, level));
    CHECK(computesField(local, TrackSide::Server, glow, quiet));
}

// ------------------------------------------------------------------ the network: a door both sides compute

struct DoorProject {
    fs::path root;
    AssetDatabase db;
    AssetId open = 0, flicker = 0, serverSide = 0;
    bool make() {
        root = fs::temp_directory_path() / "me_animation_door_project";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        ClipSource door = doorClip();
        ClipSource bySide = door;  // the same clip, computed by the server and sent (to compare bandwidth)
        bySide.name = "ServerOpen";
        bySide.tracks[0].side = TrackSide::Server;
        ClipSource lamp;  // a looping cosmetic clip with an event every cycle
        lamp.name = "Flicker";
        lamp.length = 0.5f;
        lamp.loop = true;
        SourceTrack quiet;
        quiet.component = kGlowName;
        quiet.field = "quiet";
        quiet.curves.resize(1);
        quiet.curves[0].keys = {key(0, 0), key(0.5f, 1)};
        lamp.tracks.push_back(quiet);
        ClipEvent tick;
        tick.time = 0.1f;
        tick.name = "Tick";
        tick.server = true;
        lamp.events.push_back(tick);
        if (!writeClipSource(root / "Assets" / "DoorOpen.clip", door) || !writeClipSource(root / "Assets" / "ServerOpen.clip", bySide) ||
            !writeClipSource(root / "Assets" / "Flicker.clip", lamp))
            return false;
        if (!db.open(root)) return false;
        setActiveAssets(&db);
        importOutdatedClips(db, true);
        open = db.findByPath(root / "Assets" / "DoorOpen.clip")->id;
        serverSide = db.findByPath(root / "Assets" / "ServerOpen.clip")->id;
        flicker = db.findByPath(root / "Assets" / "Flicker.clip")->id;
        return fs::exists(db.importedPath(open, ".anim"), ec);
    }
    ~DoorProject() {
        setActiveAssets(nullptr);
        AnimationAssets::instance().clear();
        db.close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

class DoorModule final : public IGameModule {
public:
    const char* name() const override { return "door-test"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry&) override {
        registerAnimationComponents(components);
        registerTestComponents(components);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, DoorModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            m_.viewer = w.create();
            w.add<Transform>(m_.viewer);
            m_.door = w.create();
            w.add<Transform>(m_.door)->position = {2, 0, 0};
            w.add<Glow>(m_.door);
            auto* events = &w.events();
            events->subscribe<AnimationEvent>(
                [this](const AnimationEvent& e) {
                    if (std::strcmp(e.name, "Opened") == 0) ++m_.serverOpened, m_.openedValue = e.value, m_.openedClip = e.clip;
                    if (std::strcmp(e.name, "Tick") == 0) ++m_.serverTicks;
                    if (std::strcmp(e.name, "Creak") == 0) ++m_.serverCreaks;  // cosmetic: never here
                },
                "test");
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.viewer); }
        void onTick(float) override {
            ++m_.ticks;
            if (m_.ticks == m_.playAt) {
                auto* p = s_.world().add<AnimationPlayer>(m_.door);
                p->clips = m_.clip;
                p->flags = kAnimationLoopFromClip;
                ++p->sequence;
            }
            // the listener runs before the systems: the Transform here is the state stamped currentTick()
            if (const Transform* t = s_.world().get<Transform>(m_.door)) m_.serverRotation[s_.currentTick()] = t->rotation;
        }

    private:
        MapInstance& s_;
        DoorModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        s.addSystem(std::make_unique<AnimationServerSystem>(s.world(), &s));
        instance = &s;
        return std::make_unique<Server>(s, *this);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int) override {
        c.addSystem(std::make_unique<AnimationSystem>(c.world(), &c));
        c.world().events().subscribe<AnimationEvent>(
            [this](const AnimationEvent& e) {
                if (std::strcmp(e.name, "Creak") == 0) ++clientCreaks;
                if (std::strcmp(e.name, "Opened") == 0) ++clientOpened;  // a gameplay event: never on clients
            },
            "test");
        return std::make_unique<IClientListener>();
    }
    MapInstance* instance = nullptr;
    EntityId viewer = kInvalidEntity, door = kInvalidEntity;
    AssetId clip = 0;
    int ticks = 0, playAt = 20;
    int serverOpened = 0, serverTicks = 0, serverCreaks = 0, clientCreaks = 0, clientOpened = 0;
    float openedValue = 0;
    std::string openedClip;
    std::unordered_map<Tick, Quat> serverRotation;  // state after tick T (its stamp is T + 1)
};

float yawDegrees(Quat q) {
    float yaw, pitch, roll;
    toYawPitchRoll(normalize(q), yaw, pitch, roll);
    return yaw / 0.0174533f;
}

struct DoorRun {
    uint64_t unreliableDuring = 0, reliableDuring = 0;
    float worstClient = 0, worstLate = 0;
    float serverEnd = 0, clientEnd = 0;
    int samples = 0, lateSamples = 0, windowFrames = 0;
    bool lateSeen = false;
};

// Plays `clip` on the door at tick 20 with two clients (latency, jitter), a third joining in the middle.
DoorRun runDoor(DoorModule& module, AssetId clip) {
    module.clip = clip;
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 40, .jitterMs = 10, .lossPercent = 0};
    PlaySession session(module, ps);
    DoorRun run;
    if (!session.start()) return run;
    MapInstance& server = *session.server().defaultInstance();
    const float dt = 1.0f / 60.0f;
    MapInstance::Stats before{};
    int late = -1;
    for (int frame = 0; frame < 60 * 5; ++frame) {
        session.update(dt);
        const World& sw = server.world();
        const AnimationPlayer* sp = sw.get<AnimationPlayer>(module.door);
        // what went out for the ticks from a few after the start to the end of the clip (2 s = 40 ticks): only the door moves
        const MapInstance::Stats now = server.stats();
        if (sp && sp->startTick && server.currentTick() >= sp->startTick + 3 && server.currentTick() <= sp->startTick + 38) {
            run.unreliableDuring += now.unreliableBytes - before.unreliableBytes;
            run.reliableDuring += now.reliableBytes - before.reliableBytes;
            ++run.windowFrames;
        }
        before = now;
        if (sp && late < 0 && server.currentTick() >= sp->startTick + 20) late = session.addClient();  // joins halfway
        // every client: its door where the server had it at the client's render tick
        for (int c = 0; c < session.clientCount(); ++c) {
            ClientHost& client = session.client(c);
            const Transform* t = client.world().get<Transform>(module.door);
            const AnimationPlayer* cp = client.world().get<AnimationPlayer>(module.door);
            if (!t || !cp || cp->startTick == 0) continue;
            const double r = client.renderTick();
            if (r < cp->startTick + 1 || r > cp->startTick + 39) continue;  // while it moves
            const Tick a = static_cast<Tick>(std::floor(r)), b = a + 1;
            auto ia = module.serverRotation.find(a), ib = module.serverRotation.find(b);  // the states stamped a and b
            if (ia == module.serverRotation.end() || ib == module.serverRotation.end()) continue;
            const float expected = yawDegrees(ia->second) + (yawDegrees(ib->second) - yawDegrees(ia->second)) * static_cast<float>(r - a);
            const float error = std::fabs(yawDegrees(t->rotation) - expected);
            Transform drawn;
            client.sampleTransform(module.door, drawn);  // what is drawn: the driven rotation, not the stale history
            const float drawnError = std::fabs(yawDegrees(drawn.rotation) - expected);
            if (c == late) {
                run.worstLate = std::max({run.worstLate, error, drawnError});
                ++run.lateSamples;
                run.lateSeen = true;
            } else {
                run.worstClient = std::max({run.worstClient, error, drawnError});
                ++run.samples;
            }
        }
    }
    run.serverEnd = yawDegrees(server.world().get<Transform>(module.door)->rotation);
    run.clientEnd = yawDegrees(session.client(0).world().get<Transform>(module.door)->rotation);
    return run;
}

void testNetworkDoor() {
    std::printf("network: a door both sides compute\n");
    DoorProject project;
    CHECK(project.make());
    {
        DoorModule module;
        const DoorRun run = runDoor(module, project.open);
        std::printf("  driven: %llu unreliable + %llu reliable bytes while moving, worst %.3f deg (late player %.3f deg, %d samples)\n",
                    static_cast<unsigned long long>(run.unreliableDuring), static_cast<unsigned long long>(run.reliableDuring), run.worstClient,
                    run.worstLate, run.lateSamples);
        CHECK(run.samples > 100 && run.worstClient < 0.5f);
        CHECK(run.lateSeen && run.lateSamples > 10 && run.worstLate < 0.5f);
        CHECK(run.windowFrames > 90 && run.unreliableDuring == 0);  // nothing of the door's Transform goes out while the clip drives it
        CHECK(near(run.serverEnd, 90.0f, 0.01f) && near(run.clientEnd, 90.0f, 0.01f));
        // events: the gameplay one once on the server with its number, the cosmetic one once per client
        CHECK(module.serverOpened == 1 && near(module.openedValue, 3) && module.openedClip == "DoorOpen" && module.clientOpened == 0);
        CHECK(module.serverCreaks == 0 && module.clientCreaks == 2);  // the two clients; the late one joined after it
    }
    {
        DoorModule module;  // the same clip computed by the server only: sent every tick
        const DoorRun run = runDoor(module, project.serverSide);
        std::printf("  server-side: %llu unreliable bytes while moving\n", static_cast<unsigned long long>(run.unreliableDuring));
        CHECK(run.windowFrames > 90 && run.unreliableDuring > 200);
        CHECK(near(run.clientEnd, 90.0f, 0.01f));
    }
    {
        // a looping clip: its event once per cycle on the server, never twice
        DoorModule module;
        module.clip = project.flicker;
        PlaySettings ps;
        ps.clientCount = 1;
        PlaySession session(module, ps);
        CHECK(session.start());
        for (int frame = 0; frame < 60 * 4; ++frame) session.update(1.0f / 60.0f);
        // played from tick 20 (1 s) for 3 s: 0.5 s cycles, the event at 0.1 s of each: 6 times
        CHECK(module.serverTicks == 6);
    }
}

void run() {
    testCurves();
    testSourceAndFiles();
    testMixing();
    testBlendShapeTracks();
    testAddresses();
    testSides();
    testNetworkDoor();
}

}  // namespace props
