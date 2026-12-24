// Tests of animation stage 3 (docs/design/animation-stage3.md): clip compression (.anim version 6), hit capsules on
// bones (HitCapsules.h) and the server posing bones on demand, foot placement (FootPlacement.h) and pose update LOD.
// Included by AnimationTests.cpp after LayerTests.cpp: it uses its procedural person and its game project.
#include <fstream>
#include <iterator>

#include "me/animation/FootPlacement.h"
#include "me/animation/HitCapsules.h"
#include "me/physics/PhysicsWorld.h"

namespace stage3 {

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

constexpr float kDeg = 0.0174532925f;

// A clip of `frames` frames at 30 Hz: a swinging rotation, a sliding translation, a still channel, a shaking one.
AnimationClip makeClip(uint32_t frames) {
    AnimationClip c;
    c.name = "Swing";
    c.nameHash = nameHash(c.name);
    c.sampleRate = 30.0f;
    c.frameCount = frames;
    c.duration = static_cast<float>(frames - 1) / c.sampleRate;
    AnimationTrack smooth;
    smooth.bone = "Arm";
    smooth.boneHash = nameHash(smooth.bone);
    AnimationTrack noisy;
    noisy.bone = "Hand";
    noisy.boneHash = nameHash(noisy.bone);
    for (uint32_t f = 0; f < frames; ++f) {
        const float t = static_cast<float>(f) / c.sampleRate;
        smooth.rotations.push_back(axisAngle(normalize(Vec3{0.3f, 1.0f, 0.2f}), std::sin(t * 2.0f) * 1.2f));
        smooth.translations.push_back({0.1f * t, 0.02f * std::sin(t * 3.0f), 0.0f});
        // every frame different (a mocap jitter): few keys can go
        noisy.rotations.push_back(axisAngle({1, 0, 0}, 0.2f * std::sin(static_cast<float>(f) * 2.7f)));
    }
    smooth.scales = {Vec3{1, 1, 1}};  // one key: a constant channel stays as it is
    noisy.translations = {Vec3{0, 0.25f, 0}};
    c.tracks = {smooth, noisy};
    return c;
}

float rotationErr(Quat a, Quat b) {
    const Quat d = conjugate(normalize(a)) * normalize(b);
    return 2.0f * std::asin(std::min(1.0f, std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z)));
}
float vectorErr(Vec3 a, Vec3 b) { return std::max({std::fabs(a.x - b.x), std::fabs(a.y - b.y), std::fabs(a.z - b.z)}); }

void testCompression() {
    std::printf("stage 3: clip compression\n");
    const fs::path dir = fs::temp_directory_path() / "me_animation_compression";
    std::error_code ec;
    fs::create_directories(dir, ec);
    AnimationClipSet set;
    set.clips.push_back(makeClip(301));  // 10 s
    ClipCompressionStats packed, raw;
    std::string error;
    CHECK(writeClips(dir / "packed.anim", set, &error, ClipCompression{}, &packed));
    CHECK(writeClips(dir / "raw.anim", set, &error, ClipCompression::off(), &raw));
    CHECK(clipFileVersion(dir / "packed.anim") == kClipFileVersion);
    const auto packedSize = fs::file_size(dir / "packed.anim"), rawSize = fs::file_size(dir / "raw.anim");
    std::printf("  bone keys %zu -> %zu bytes (%.1f%%), %zu of %zu frames kept; file %ju -> %ju bytes\n", packed.rawBytes, packed.writtenBytes,
                100.0 * static_cast<double>(packed.writtenBytes) / static_cast<double>(packed.rawBytes), packed.keptKeys, packed.frames,
                static_cast<uintmax_t>(rawSize), static_cast<uintmax_t>(packedSize));
    CHECK(raw.keptKeys == raw.frames && raw.writtenBytes >= raw.rawBytes);
    CHECK(packed.writtenBytes * 2 < packed.rawBytes);  // under half (the jittery track keeps most of its frames)
    CHECK(packedSize * 2 < rawSize);
    // read back: one key per frame again, every one within the tolerances
    AnimationClipSet a, b;
    CHECK(readClips(dir / "packed.anim", a, ClipLoad::All, &error));
    CHECK(readClips(dir / "raw.anim", b, ClipLoad::All, &error));
    CHECK(a.clips.size() == 1 && a.clips[0].tracks.size() == 2);
    const ClipCompression tolerance;
    float worstR = 0.0f, worstT = 0.0f;
    for (size_t k = 0; k < 2; ++k) {
        const AnimationTrack &p = a.clips[0].tracks[k], &o = set.clips[0].tracks[k];
        CHECK(p.rotations.size() == o.rotations.size() && p.translations.size() == o.translations.size() && p.scales.size() == o.scales.size());
        for (size_t f = 0; f < p.rotations.size() && f < o.rotations.size(); ++f) worstR = std::max(worstR, rotationErr(p.rotations[f], o.rotations[f]));
        for (size_t f = 0; f < p.translations.size() && f < o.translations.size(); ++f)
            worstT = std::max(worstT, vectorErr(p.translations[f], o.translations[f]));
    }
    std::printf("  worst error: rotation %.5f rad, translation %.6f m\n", worstR, worstT);
    CHECK(worstR <= tolerance.rotation * 1.01f && worstT <= tolerance.translation * 1.01f);
    // raw keys come back exactly
    CHECK(b.clips[0].tracks[0].rotations[17].x == set.clips[0].tracks[0].rotations[17].x);
    // a translation range too long for 16 bits within the tolerance stays raw floats (and exact)
    AnimationClipSet far = set;
    for (size_t f = 0; f < far.clips[0].tracks[0].translations.size(); ++f) far.clips[0].tracks[0].translations[f].x = static_cast<float>(f) * 3.7f;
    CHECK(writeClips(dir / "far.anim", far, &error));
    AnimationClipSet farRead;
    CHECK(readClips(dir / "far.anim", farRead, ClipLoad::All, &error));
    CHECK(farRead.clips[0].tracks[0].translations[200].x == far.clips[0].tracks[0].translations[200].x);
    // a clip of two frames, and a sampled pose of the compressed clip next to the original
    AnimationClipSet tiny;
    tiny.clips.push_back(makeClip(2));
    CHECK(writeClips(dir / "tiny.anim", tiny, &error));
    AnimationClipSet tinyRead;
    CHECK(readClips(dir / "tiny.anim", tinyRead, ClipLoad::All, &error) && tinyRead.clips[0].tracks[0].rotations.size() == 2);
    // kept compressed for playing (ClipLoad::Sampling): the same poses as the expanded keys, looped, clamped and backwards
    {
        for (const char* file : {"packed.anim", "raw.anim", "far.anim", "tiny.anim"}) {
            AnimationClipSet expanded, compressed;
            CHECK(readClips(dir / file, expanded, ClipLoad::All, &error) && readClips(dir / file, compressed, ClipLoad::Sampling, &error));
            const AnimationClip &e = expanded.clips[0], &c = compressed.clips[0];
            Skeleton s;
            for (const AnimationTrack& t : e.tracks) {
                Bone b;
                b.name = t.bone, b.nameHash = t.boneHash;
                s.bones.push_back(b);
            }
            const std::vector<int> map = mapTracks(e, s);
            CHECK(map == mapTracks(c, s));
            std::vector<BoneTransform> p, q;
            float r = 0.0f, t = 0.0f;
            const int steps = 4000;
            for (int i = 0; i <= steps; ++i) {
                const float time = e.duration * (-0.5f + 2.0f * static_cast<float>(i) / static_cast<float>(steps));
                for (bool loop : {true, false}) {
                    sampleClip(e, map, s, time, loop, p);
                    sampleClip(c, map, s, time, loop, q);
                    for (size_t b = 0; b < p.size(); ++b) {
                        r = std::max(r, rotationErr(p[b].rotation, q[b].rotation));
                        t = std::max({t, vectorErr(p[b].translation, q[b].translation), vectorErr(p[b].scale, q[b].scale)});
                    }
                }
            }
            size_t words = c.packed.keys.size() * 2 + c.packed.blocks.size() * sizeof(PackedKeys::Block) + c.packed.channels.size() * sizeof(PackedKeys::Channel);
            std::printf("  %s sampled in place: at most %.6f rad, %.6f m off the expanded keys; %zu channels in %zu bytes\n", file, r, t,
                        c.packed.channels.size(), words);
            CHECK(r < 1e-4f && t < 1e-4f);
            const bool isRaw = std::strcmp(file, "raw.anim") == 0;
            CHECK(c.packed.channels.empty() == isRaw);
            if (std::strcmp(file, "packed.anim") == 0) CHECK(words * 2 < packed.rawBytes);
        }
    }
    // a truncated file fails to read, without crashing
    {
        std::ifstream in(dir / "packed.anim", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::ofstream out(dir / "cut.anim", std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size() - 40));
    }
    AnimationClipSet cut;
    CHECK(!readClips(dir / "cut.anim", cut, ClipLoad::All, &error));
    CHECK(!readClips(dir / "cut.anim", cut, ClipLoad::Sampling, &error));
    fs::remove_all(dir, ec);
}

void testCapsules() {
    std::printf("stage 3: hit capsules\n");
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    // boxes in the bones' spaces: the head a ball, the upper arms along x, the legs along y (from the knee down)
    for (Bone& b : s.bones) b.boundsMin = {1, 1, 1}, b.boundsMax = {-1, -1, -1};
    auto box = [&](const char* bone, Vec3 lo, Vec3 hi) {
        Bone& b = s.bones[static_cast<size_t>(s.find(bone))];
        b.boundsMin = lo, b.boundsMax = hi;
    };
    box("Head", {-0.1f, 0.0f, -0.1f}, {0.1f, 0.22f, 0.1f});
    box("LeftArm", {0.0f, -0.05f, -0.05f}, {0.3f, 0.05f, 0.05f});
    box("LeftLeg", {-0.06f, -0.5f, -0.06f}, {0.06f, 0.0f, 0.06f});
    box("LeftHand", {0, -0.005f, -0.005f}, {0.08f, 0.005f, 0.005f});  // too thin: no capsule
    const std::vector<BoneCapsule> caps = hitCapsules(s);
    CHECK(caps.size() == 3);
    const BoneCapsule* arm = nullptr;
    for (const BoneCapsule& c : caps)
        if (c.bone == s.find("LeftArm")) arm = &c;
    CHECK(arm && near(arm->radius, 0.05f, 1e-5f) && near(arm->a.x, 0.05f, 1e-5f) && near(arm->b.x, 0.25f, 1e-5f));
    std::vector<BoneTransform> local(s.bones.size());
    for (size_t i = 0; i < local.size(); ++i) local[i] = s.bones[i].rest;
    std::vector<Mat34> model;
    localToModel(s, local, model);
    // the character stands at (10, 0, 5) turned half around (facing -z)
    std::vector<PlacedCapsule> placed;
    placeCapsules(caps, model, {10, 0, 5}, axisAngle({0, 1, 0}, 3.14159265f), {1, 1, 1}, placed);
    // the head is at model (0, 1.7 .. 1.92, 0): a shot at 1.8 m from the front hits it
    CapsuleHit hit;
    CHECK(raycastCapsules(placed, {10, 1.8f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit));
    CHECK(hit.bone == s.find("Head") && near(hit.distance, 4.9f, 0.01f) && hit.normal.z < -0.9f);
    // between the legs (model x = 0, y = 0.3): nothing; a little to the left leg's side (model +x is world -x here): the shin
    CHECK(!raycastCapsules(placed, {10, 0.3f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit));
    CHECK(raycastCapsules(placed, {9.9f, 0.3f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit) && hit.bone == s.find("LeftLeg"));
    // a thick ray touches the shin from 4 cm beside it; out of range: nothing
    CHECK(raycastCapsules(placed, {9.8f, 0.3f, 0}, {0, 0, 1}, 50.0f, 0.05f, hit) && hit.bone == s.find("LeftLeg"));
    CHECK(!raycastCapsules(placed, {10, 1.8f, 0}, {0, 0, 1}, 3.0f, 0.0f, hit));
    // a blade's tip near the arm (world -x side), and a sphere touching nothing
    CHECK(raycastCapsules(placed, {9.65f, 1.55f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit) && hit.bone == s.find("LeftArm"));
    CHECK(overlapCapsules(placed, {9.65f, 1.55f, 5.0f}, 0.05f, hit) && hit.bone == s.find("LeftArm") && hit.distance == 0.0f);
    CHECK(!overlapCapsules(placed, {12, 1.0f, 5}, 0.1f, hit));
    // the capsules follow the pose: the arm raised 90 degrees, a shot through its old place misses it
    local[static_cast<size_t>(s.find("LeftArm"))].rotation = axisAngle({0, 0, 1}, 90 * kDeg);
    localToModel(s, local, model);
    placeCapsules(caps, model, {10, 0, 5}, axisAngle({0, 1, 0}, 3.14159265f), {1, 1, 1}, placed);
    CHECK(!raycastCapsules(placed, {9.65f, 1.55f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit));
    CHECK(raycastCapsules(placed, {9.8f, 1.7f, 0}, {0, 0, 1}, 50.0f, 0.0f, hit) && hit.bone == s.find("LeftArm"));
}

void testFeet() {
    std::printf("stage 3: foot placement\n");
    const Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    FootSolve f;
    CHECK(!findFootBones(s, 0, 0, f));  // no humanoid profile, no names: no legs
    CHECK(findFootBones(s, nameHash("LeftFoot"), nameHash("RightFoot"), f));
    CHECK(f.pelvis == s.find("Hips"));
    std::vector<BoneTransform> rest(s.bones.size()), local, scratch;
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> model, restModel;
    localToModel(s, rest, restModel);
    auto at = [&](const std::vector<Mat34>& m, const char* bone) { return m[static_cast<size_t>(s.find(bone))].translation(); };
    // a step: the left foot on a 20 cm stair, the right on the floor: the hips stay, the left knee bends
    f.weight = 1.0f;
    f.offset[0] = 0.2f, f.offset[1] = 0.0f;
    f.pelvisOffset = 0.0f;
    local = rest;
    applyFootPlacement(s, local, scratch, model, f);
    CHECK(near(at(model, "LeftFoot"), at(restModel, "LeftFoot") + Vec3{0, 0.2f, 0}, 2e-3f));
    CHECK(near(at(model, "RightFoot"), at(restModel, "RightFoot"), 2e-3f));
    CHECK(near(at(model, "Hips"), at(restModel, "Hips"), 1e-4f));
    CHECK(std::fabs(at(model, "LeftLeg").z) > 0.05f);  // the knee went forward (or back), not sideways
    // a hole: the right foot 15 cm down: the hips go down with it, the left leg bends to stay on the floor
    f.offset[0] = 0.0f, f.offset[1] = -0.15f;
    f.pelvisOffset = -0.15f;
    local = rest;
    applyFootPlacement(s, local, scratch, model, f);
    CHECK(near(at(model, "Hips"), at(restModel, "Hips") + Vec3{0, -0.15f, 0}, 1e-4f));
    CHECK(near(at(model, "RightFoot"), at(restModel, "RightFoot") + Vec3{0, -0.15f, 0}, 2e-3f));
    CHECK(near(at(model, "LeftFoot"), at(restModel, "LeftFoot"), 2e-3f));
    // a slope of 20 degrees under the left foot: the foot tilts with it; 60 degrees: at most maxSlope
    f.offset[1] = 0.0f, f.pelvisOffset = 0.0f;
    f.normal[0] = rotate(axisAngle({1, 0, 0}, 20 * kDeg), Vec3{0, 1, 0});
    f.maxSlope = 40 * kDeg;
    local = rest;
    applyFootPlacement(s, local, scratch, model, f);
    const Vec3 up = rotate(rotationOf(model[static_cast<size_t>(s.find("LeftFoot"))]), Vec3{0, 1, 0});
    CHECK(near(std::acos(std::clamp(up.y, -1.0f, 1.0f)) / kDeg, 20.0f, 0.5f));
    f.normal[0] = rotate(axisAngle({1, 0, 0}, 60 * kDeg), Vec3{0, 1, 0});
    local = rest;
    applyFootPlacement(s, local, scratch, model, f);
    const Vec3 up2 = rotate(rotationOf(model[static_cast<size_t>(s.find("LeftFoot"))]), Vec3{0, 1, 0});
    CHECK(std::acos(std::clamp(up2.y, -1.0f, 1.0f)) / kDeg < 41.0f);
    // half the weight: half way
    f.normal[0] = {0, 1, 0};
    f.offset[0] = 0.2f;
    f.weight = 0.5f;
    local = rest;
    applyFootPlacement(s, local, scratch, model, f);
    CHECK(at(model, "LeftFoot").y > 0.05f && at(model, "LeftFoot").y < 0.15f);
    // smoothing: the offsets reach the ground over frames, the pelvis follows the lower foot, no ground: back to 0
    FootSolve g;
    FootGround ground[2];
    ground[0].hit = true, ground[0].point = {0.1f, 0.3f, 0};
    ground[1].hit = true, ground[1].point = {-0.1f, -0.2f, 0};
    for (int i = 0; i < 60; ++i) stepFootPlacement(g, ground, 0.45f, 0.45f, 14.0f, 1.0f / 60.0f);
    CHECK(near(g.offset[0], 0.3f, 1e-3f) && near(g.offset[1], -0.2f, 1e-3f) && near(g.pelvisOffset, -0.2f, 1e-3f));
    ground[0].point.y = 2.0f;  // beyond the reach up: clamped
    ground[1].hit = false;
    for (int i = 0; i < 60; ++i) stepFootPlacement(g, ground, 0.45f, 0.45f, 14.0f, 1.0f / 60.0f);
    CHECK(near(g.offset[0], 0.45f, 1e-3f) && near(g.offset[1], 0.0f, 1e-3f) && near(g.pelvisOffset, 0.0f, 1e-3f));
}

// ---------------------------------------------------------------- the server's bones in a played game, pose LOD

// The client's physics for the foot rays: a 20 cm step under everything at x > 3 (the person's left foot), the floor
// elsewhere. Nothing else is asked of it.
class StepGround final : public PhysicsWorld {
public:
    Role role() const override { return Role::Client; }
    void sync(World&, float, const PoseSource*, EntityId) override {}
    void step(World&, float) override {}
    bool hasCharacter(EntityId) const override { return false; }
    CharacterState moveCharacter(EntityId, const CharacterController&, const MoveIntent&, float) override { return {}; }
    CharacterState characterState(EntityId) const override { return {}; }
    void setCharacterState(EntityId, const CharacterState&) override {}
    void writeCharacter(World&, EntityId, const CharacterState&, Vec3) override {}
    bool raycast(const WorldPosition& origin, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId, uint32_t) const override {
        ++rays;
        if (direction.y > -0.9f) return false;
        const float ground = origin.x > 3.0f ? 0.2f : 0.0f;
        if (origin.y < ground || origin.y - ground > maxDistance) return false;
        hit.point = {origin.x, ground, origin.z};
        hit.normal = {0, 1, 0};
        hit.distance = origin.y - ground;
        return true;
    }
    size_t overlapSphere(const WorldPosition&, float, EntityId*, size_t, EntityId, uint32_t) const override { return 0; }
    size_t overlapBox(const WorldPosition&, Vec3, Quat, EntityId*, size_t, EntityId, uint32_t) const override { return 0; }
    bool sphereCast(const WorldPosition&, float, Vec3, float, RaycastHit&, EntityId, uint32_t) const override { return false; }
    void addImpulse(EntityId, Vec3) override {}
    size_t bodyCount() const override { return 0; }
    size_t characterCount() const override { return 0; }
    mutable int rays = 0;
};

class BonesModule final : public IGameModule {
public:
    const char* name() const override { return "stage3-test"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry&) override {
        registerAnimationComponents(components);
        registerRenderComponents(components);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, BonesModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            m_.person = w.create();
            w.add<Transform>(m_.person)->position = {3, 0, 0};
            w.add<Model>(m_.person)->mesh = layers::kPersonModel;
            w.add<Animator>(m_.person)->controller = m_.controller;
            w.add<AnimationParameters>(m_.person)->name0 = nameHash("Attack");
            FootPlacement* feet = w.add<FootPlacement>(m_.person);
            feet->leftFoot = nameHash("LeftFoot");
            feet->rightFoot = nameHash("RightFoot");
            feet->flags = 0;
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.person); }
        void onTick(float) override {
            ++m_.ticks;
            World& w = s_.world();
            AnimationServerSystem* system = s_.findSystem<AnimationServerSystem>();
            if (!system) return;
            if (m_.ticks == 40) w.get<AnimationParameters>(m_.person)->value0 += 1.0f;  // attack
            std::vector<Mat34> model;
            Transform t;
            const NetTime now = tickToTime(s_.currentTick(), s_.tickRate());  // of the state the last tick left
            if (!system->bonePose(m_.person, 0, model, t)) return;
            m_.posed = true;
            const Skeleton s = layers::person();
            auto rot = [&](const char* bone) { return rotationOf(model[static_cast<size_t>(s.find(bone))]); };
            const MachineState* m1 = system->machine(m_.person, 1);
            // in the attack's hold: the arm up 60 degrees from the rest (the walk holds it at -70)
            if (m1 && m1->state == 1 && m1->time > 0.45f && m1->time < 0.9f) {
                std::vector<BoneTransform> rest;
                for (const Bone& b : s.bones) rest.push_back(b.rest);
                std::vector<Mat34> restModel;
                localToModel(s, rest, restModel);
                const Quat chestRest = rotationOf(restModel[static_cast<size_t>(s.find("Spine1"))]),
                           armRest = rotationOf(restModel[static_cast<size_t>(s.find("LeftArm"))]);
                m_.armUp = std::max(m_.armUp, layers::angleDeg(conjugate(rot("Spine1")) * rot("LeftArm"), conjugate(chestRest) * armRest));
                ++m_.attackSamples;
            }
            // a pose remembered, then asked for again 5 ticks later at its time: the walk wound back to it
            if (m_.ticks == 100) m_.thenTime = now, m_.thenLeg = rot("LeftUpLeg"), m_.thenPosition = t.position;
            if (m_.ticks == 105) {
                std::vector<Mat34> back;
                Transform tb;
                CHECK(system->bonePose(m_.person, m_.thenTime, back, tb));
                m_.windError = layers::angleDeg(rotationOf(back[static_cast<size_t>(s.find("LeftUpLeg"))]), m_.thenLeg);
                m_.legMoved = layers::angleDeg(rot("LeftUpLeg"), m_.thenLeg);
                std::vector<PlacedCapsule> caps;
                CHECK(system->hitCapsules(m_.person, 0, caps) && !caps.empty());
                CapsuleHit hit;
                // the head from the front, at the entity's place
                m_.headHit = system->raycastBones(m_.person, 0, {3, 1.75f, 5}, {0, 0, -1}, 20.0f, 0.0f, hit) && hit.bone == s.find("Head");
                m_.missBeside = !system->raycastBones(m_.person, 0, {6, 1.75f, 5}, {0, 0, -1}, 20.0f, 0.0f, hit);
            }
        }

    private:
        MapInstance& s_;
        BonesModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        s.addSystem(std::make_unique<AnimationServerSystem>(s.world(), &s));
        return std::make_unique<Server>(s, *this);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int) override {
        auto system = std::make_unique<AnimationSystem>(c.world(), &c);
        AnimationSettings settings;
        settings.lodDistances[0] = 25.0f, settings.lodDistances[1] = 50.0f, settings.lodDistances[2] = 100.0f;
        system->setSettings(settings);
        c.addSystem(std::move(system));
        auto ground = std::make_unique<StepGround>();
        groundRays = &ground->rays;
        c.setPhysics(std::move(ground));
        return std::make_unique<IClientListener>();
    }
    AssetId controller = 0;
    EntityId person = kInvalidEntity;
    int ticks = 0, attackSamples = 0;
    bool posed = false, headHit = false, missBeside = false;
    float armUp = 0.0f, windError = 999.0f, legMoved = 0.0f;
    NetTime thenTime = 0;
    int* groundRays = nullptr;
    Quat thenLeg;
    Vec3 thenPosition;
};

void testServerBonesAndLod() {
    std::printf("stage 3: the server's bones on demand, pose update LOD\n");
    layers::LayerProject project;
    CHECK(project.make());
    BonesModule module;
    module.controller = project.controller;
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    EntityId camera = kInvalidEntity;
    double stepSum = 0.0;
    int stepSamples = 0;
    int nearFrames = 0, nearPosed = 0, farFrames = 0, farPosed = 0, farGaps = 0, lastFarPose = -1;
    for (int frame = 0; frame < 60 * 7; ++frame) {
        ClientHost& client = session.client(0);
        World& w = client.world();
        // a camera of this client: next to the character for the first 4 s, then 400 m away
        if (camera == kInvalidEntity && w.registry().idOf(kCameraName) != kInvalidComponent) {
            camera = w.create();
            w.add<Transform>(camera)->position = {3, 1.6f, 4};
            w.add<Camera>(camera);
        }
        if (camera != kInvalidEntity && frame == 60 * 4) w.get<Transform>(camera)->position = {3, 1.6f, 400};
        session.update(1.0f / 60.0f);
        const AnimationSystem* system = AnimationSystem::forWorld(client.world());
        if (!system || module.person == kInvalidEntity || !system->skeleton(module.person)) continue;
        if (frame > 60 && frame < 60 * 4) ++nearFrames, nearPosed += system->posedLastFrame() > 0;
        // feet: the left one stands on the step (20 cm higher than the right one, on average over the walk)
        Mat34 left, right;
        if (frame > 120 && frame < 60 * 4 && system->boneMatrix(module.person, "LeftFoot", left) && system->boneMatrix(module.person, "RightFoot", right))
            stepSum += left.translation().y - right.translation().y, ++stepSamples;
        if (frame > 60 * 4 + 10) {
            ++farFrames;
            if (system->posedLastFrame() > 0) {
                ++farPosed;
                if (lastFarPose >= 0) farGaps = std::max(farGaps, frame - lastFarPose);
                lastFarPose = frame;
            }
        }
    }
    std::printf("  server: attack arm %.1f deg (%d samples); wound back 5 ticks: %.2f deg off (the leg moved %.1f deg); head hit %d\n", module.armUp,
                module.attackSamples, module.windError, module.legMoved, module.headHit);
    std::printf("  client LOD: near %d of %d frames posed, 400 m away %d of %d (longest gap %d)\n", nearPosed, nearFrames, farPosed, farFrames, farGaps);
    const double step = stepSamples ? stepSum / stepSamples : 0.0;
    std::printf("  feet: the left one %.3f m above the right on average (%d frames, %d rays)\n", step, stepSamples, module.groundRays ? *module.groundRays : 0);
    // (the walk swings only the left leg, +-20 degrees: on the flat floor that foot is 2.9 cm higher on average)
    CHECK(stepSamples > 60 && std::fabs(step - (0.2 + 0.029)) < 0.01);
    CHECK(module.posed && module.attackSamples > 3 && near(module.armUp, 60.0f, 1.5f));
    CHECK(module.legMoved > 3.0f && module.windError < 0.5f);
    CHECK(module.headHit && module.missBeside);
    CHECK(nearFrames > 100 && nearPosed == nearFrames);
    CHECK(farFrames > 100 && farPosed * 6 < farFrames && farPosed * 10 > farFrames && farGaps == 8);
}

void run() {
    testCompression();
    testCapsules();
    testFeet();
    testServerBonesAndLod();
}

}  // namespace stage3
