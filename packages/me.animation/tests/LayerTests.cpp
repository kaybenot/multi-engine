// Tests of animator layers and additive clips (AnimatorController.h, AnimationSystem.h): the .animator
// format with layers, bone masks, additive compiling and sampling, layer weights, and a played game: a
// character walking with an upper-body attack layer and an additive breathing layer, the server's
// gameplay events and the clients' poses. Included by AnimationTests.cpp (after RetargetTests.cpp: it
// uses its procedural people).
#include "me/animation/AnimatorController.h"
#include "me/animation/ClipTools.h"

namespace layers {

using namespace me;
using namespace me::anim;
namespace fs = std::filesystem;

constexpr float kDeg = 0.0174532925f;

CurveKey key(float t, float v) {
    CurveKey k;
    k.time = t;
    k.value = v;
    k.tangent = TangentMode::Clamped;  // no overshoot: the poses hold what the keys say
    return k;
}

// A bone rotation track: Euler degrees, keys per axis (an empty axis list = 0).
SourceTrack boneRotation(const std::string& bone, std::vector<CurveKey> x, std::vector<CurveKey> y, std::vector<CurveKey> z) {
    SourceTrack t;
    t.bone = bone;
    t.channel = BoneChannel::Rotation;
    t.curves.resize(3);
    t.curves[0].keys = x.empty() ? std::vector<CurveKey>{key(0, 0)} : std::move(x);
    t.curves[1].keys = y.empty() ? std::vector<CurveKey>{key(0, 0)} : std::move(y);
    t.curves[2].keys = z.empty() ? std::vector<CurveKey>{key(0, 0)} : std::move(z);
    for (Curve& c : t.curves) c.updateTangents();
    return t;
}

float angleDeg(Quat a, Quat b) { return 2.0f * std::acos(std::min(1.0f, std::fabs(dot(normalize(a), normalize(b))))) / kDeg; }

Skeleton person() {
    Skeleton s = retarget::makeHuman(retarget::kMixamo, 0, 1.0f, false);
    for (Bone& b : s.bones) b.boundsMin = {-0.05f, -0.05f, -0.05f}, b.boundsMax = {0.05f, 0.05f, 0.05f};
    return s;
}

void testFormat() {
    std::printf("layers: .animator format, masks, weights\n");
    // an old controller (no layers) writes what it wrote before
    AnimatorController old;
    AnimatorStateDef idle;
    idle.name = "Idle";
    idle.hash = nameHash(idle.name);
    old.states.push_back(idle);
    CHECK(!old.toJson().contains("layers") && old.layerCount() == 1);
    // layers round trip
    AnimatorController c = old;
    c.parameters.push_back({"Aim", nameHash("Aim"), ParameterType::Float, 0.5f});
    AnimatorLayer upper;
    upper.name = "UpperBody";
    upper.blend = LayerBlend::Override;
    upper.weight = 0.8f;
    upper.weightParameter = "Aim";
    upper.mask.preset = "upperBody";
    upper.mask.exclude = {"Head"};
    AnimatorStateDef empty, attack;
    empty.name = "Empty", empty.hash = nameHash("Empty");
    attack.name = "Attack", attack.hash = nameHash("Attack");
    upper.machine.states = {empty, attack};
    upper.machine.transitions.push_back({0, 1, {}, 1.0f, 0.1f});
    c.layers.push_back(upper);
    AnimatorController back;
    std::vector<std::string> warnings;
    CHECK(AnimatorController::fromJson(c.toJson(), back, nullptr, &warnings) && warnings.empty());
    CHECK(back.layerCount() == 2 && back.findLayer("UpperBody") == 1 && back.findLayer("Base") == 0 && back.findLayer("Nope") < 0);
    const AnimatorLayer& l = back.layers[0];
    CHECK(l.blend == LayerBlend::Override && near(l.weight, 0.8f) && l.weightParameter == "Aim" && l.weightHash == nameHash("Aim"));
    CHECK(l.mask.preset == "upperBody" && l.mask.exclude == std::vector<std::string>{"Head"});
    CHECK(l.machine.states.size() == 2 && l.machine.transitions.size() == 1 && l.machine.parameters.size() == 1);  // the parameters shared
    CHECK(back.layerMachine(1).findState("Attack") == 1 && back.layerMachine(0).findState("Idle") == 0);
    // more than three layers: the rest left out (with a warning)
    nlohmann::json many = c.toJson();
    for (int i = 0; i < 4; ++i) many["layers"].push_back(many["layers"][0]);
    warnings.clear();
    CHECK(AnimatorController::fromJson(many, back, nullptr, &warnings) && back.layerCount() == AnimatorController::kMaxLayers && !warnings.empty());

    // weights: the controller's, the game's, times the weight parameter
    AnimationParameters params;
    CHECK(near(layerWeight(c, 0, 0.0f, nullptr), 1.0f));  // the base always weighs 1
    c.shareParameters();
    CHECK(near(layerWeight(c, 1, -1.0f, nullptr), 0.4f));  // 0.8 x the parameter's default 0.5
    params.name0 = nameHash("Aim"), params.value0 = 1.0f;
    CHECK(near(layerWeight(c, 1, -1.0f, &params), 0.8f));
    CHECK(near(layerWeight(c, 1, 0.25f, &params), 0.25f));  // Animation.SetLayerWeight
    params.value0 = 0.0f;
    CHECK(near(layerWeight(c, 1, 1.0f, &params), 0.0f));

    // masks on a person
    const Skeleton s = person();
    auto in = [&](const std::vector<float>& m, const char* bone) { return m[static_cast<size_t>(s.find(bone))] > 0.5f; };
    BoneMask mask;
    mask.preset = "upperBody";
    std::vector<float> m = resolveMask(mask, s);
    CHECK(in(m, "Spine") && in(m, "Head") && in(m, "LeftHand") && in(m, "RightArm") && !in(m, "Hips") && !in(m, "LeftUpLeg") && !in(m, "RightFoot"));
    mask.exclude = {"Neck"};
    m = resolveMask(mask, s);
    CHECK(!in(m, "Neck") && !in(m, "Head") && in(m, "Spine1"));
    mask = {};
    mask.preset = "lowerBody";
    m = resolveMask(mask, s);
    CHECK(in(m, "Hips") && in(m, "LeftFoot") && in(m, "RightUpLeg") && !in(m, "Spine"));
    mask = {};
    mask.preset = "leftArm";
    mask.bones = {"Head"};
    m = resolveMask(mask, s);
    CHECK(in(m, "LeftArm") && in(m, "LeftHand") && !in(m, "RightArm") && in(m, "Head") && !in(m, "Neck"));
    CHECK(resolveMask(BoneMask{}, s) == std::vector<float>(s.bones.size(), 1.0f));
}

void testAdditive() {
    std::printf("additive clips\n");
    const Skeleton s = person();
    // a spine that bends 10 degrees forward and back: compiled as its change from its first frame (already bent 5)
    ClipSource breathe;
    breathe.name = "Breathe";
    breathe.length = 2.0f;
    breathe.additive = true;
    breathe.tracks.push_back(boneRotation("Spine1", {key(0, 5), key(1, 15), key(2, 5)}, {}, {}));
    AnimationClip clip;
    std::string error;
    CHECK(compileLayered(breathe, nullptr, clip, &error));
    CHECK((clip.flags & kClipAdditive) != 0);
    const std::vector<int> map = mapTracks(clip, s);
    std::vector<BoneTransform> delta, shown;
    const size_t spine1 = static_cast<size_t>(s.find("Spine1")), hips = static_cast<size_t>(s.find("Hips"));
    sampleClip(clip, map, s, 1.0f, true, delta, true);
    CHECK(near(angleDeg(delta[spine1].rotation, Quat{}), 10.0f, 0.05f));  // 15 - 5
    CHECK(near(delta[hips].translation, Vec3{}, 1e-6f) && near(angleDeg(delta[hips].rotation, Quat{}), 0.0f, 1e-3f));  // no change elsewhere
    sampleClip(clip, map, s, 0.0f, true, delta, true);
    CHECK(near(angleDeg(delta[spine1].rotation, Quat{}), 0.0f, 0.05f));
    // shown on its own: on the rest pose
    sampleClip(clip, map, s, 1.0f, true, shown);
    CHECK(near(shown[hips].translation, s.bones[hips].rest.translation, 1e-6f));
    CHECK(near(angleDeg(shown[spine1].rotation, s.bones[spine1].rest.rotation), 10.0f, 0.05f));
    // added to a pose with a weight: half of it
    BoneTransform bent = s.bones[spine1].rest;
    bent.rotation = axisAngle({0, 1, 0}, 30 * kDeg);
    sampleClip(clip, map, s, 1.0f, true, delta, true);
    const BoneTransform half = addPose(bent, delta[spine1], 0.5f);
    CHECK(near(angleDeg(half.rotation, bent.rotation), 5.0f, 0.05f));
    CHECK(near(angleDeg(addPose(bent, poseDelta(bent, half), 1.0f).rotation, half.rotation), 0.0f, 0.01f));
    // the reference another clip: its pose at a time
    ClipSource reference;
    reference.name = "Idle";
    reference.length = 1.0f;
    reference.tracks.push_back(boneRotation("Spine1", {key(0, 15)}, {}, {}));
    AnimationClip referenceClip;
    CHECK(compileClip(reference, referenceClip));
    breathe.additiveReference = {42, "Idle"};
    BaseResolver resolve = [&](uint64_t model, const std::string& name) -> const AnimationClip* { return model == 42 && name == "Idle" ? &referenceClip : nullptr; };
    CHECK(compileLayered(breathe, resolve, clip, &error));
    sampleClip(clip, mapTracks(clip, s), s, 0.0f, true, delta, true);
    CHECK(near(angleDeg(delta[spine1].rotation, Quat{}), 10.0f, 0.05f));  // 5 - 15
    breathe.additiveReference = {43, "Gone"};
    CHECK(!compileLayered(breathe, resolve, clip, &error) && error.find("additive reference") != std::string::npos);
    // the source keeps the reference
    ClipSource read;
    breathe.additiveReference = {42, "Idle"};
    breathe.additiveTime = 0.5f;
    CHECK(ClipSource::fromJson(breathe.toJson(), read) && read.additive && read.additiveReference.model == 42 && read.additiveReference.clip == "Idle" &&
          near(read.additiveTime, 0.5f));
}

// ---------------------------------------------------------------- a played game

constexpr uint64_t kPersonModel = 0x5e1f0000000a11ceull;

struct LayerProject {
    fs::path root;
    AssetDatabase db;
    AssetId controller = 0;
    bool make() {
        root = fs::temp_directory_path() / "me_animation_layers_project";
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        // the base: walking legs, arms down
        ClipSource walk;
        walk.name = "Walk";
        walk.length = 1.0f;
        walk.loop = true;
        walk.tracks.push_back(boneRotation("LeftUpLeg", {key(0, -20), key(0.5f, 20), key(1, -20)}, {}, {}));
        walk.tracks.push_back(boneRotation("LeftArm", {}, {}, {key(0, -70)}));
        walk.tracks.push_back(boneRotation("RightArm", {}, {}, {key(0, 50)}));  // the attack does not move it: it stays
        // the upper-body attack: the left arm up; its legs (left out by the mask) kneel; a hit at 0.25 s
        ClipSource attack;
        attack.name = "Attack";
        attack.length = 0.6f;
        attack.loop = false;
        attack.tracks.push_back(boneRotation("LeftArm", {}, {}, {key(0, -70), key(0.2f, 60), key(0.6f, 60)}));
        attack.tracks.push_back(boneRotation("LeftUpLeg", {key(0, -80)}, {}, {}));
        ClipEvent hit;
        hit.name = "Hit", hit.time = 0.25f, hit.server = true;
        ClipEvent whoosh;
        whoosh.name = "Whoosh", whoosh.time = 0.1f, whoosh.server = false;
        attack.events = {whoosh, hit};
        // breathing, additive: the chest bends 10 degrees
        ClipSource breathe;
        breathe.name = "Breathe";
        breathe.length = 2.0f;
        breathe.loop = true;
        breathe.additive = true;
        breathe.tracks.push_back(boneRotation("Spine1", {key(0, 0), key(1, 10), key(2, 0)}, {}, {}));
        if (!writeClipSource(root / "Assets" / "Walk.clip", walk) || !writeClipSource(root / "Assets" / "Attack.clip", attack) ||
            !writeClipSource(root / "Assets" / "Breathe.clip", breathe))
            return false;
        if (!db.open(root)) return false;
        setActiveAssets(&db);
        importOutdatedClips(db, true);
        const AssetId walkId = db.findByPath(root / "Assets" / "Walk.clip")->id, attackId = db.findByPath(root / "Assets" / "Attack.clip")->id,
                      breatheId = db.findByPath(root / "Assets" / "Breathe.clip")->id;
        // the person's skeleton, as the model importer writes it
        if (!writeSkeleton(db.importedPath(kPersonModel, ".skel"), person())) return false;
        // the controller: walk; an upper-body layer that attacks on a trigger; breathing added on top
        AnimatorController c;
        c.parameters.push_back({"Attack", nameHash("Attack"), ParameterType::Trigger, 0.0f});
        auto state = [](const char* name, AssetId motion, bool loop) {
            AnimatorStateDef s;
            s.name = name;
            s.hash = nameHash(name);
            s.motion = motion;
            s.loop = loop;
            return s;
        };
        c.states.push_back(state("Walk", walkId, true));
        AnimatorLayer upper;
        upper.name = "UpperBody";
        upper.mask.preset = "upperBody";
        upper.machine.states = {state("Empty", 0, true), state("Attack", attackId, false)};
        AnimatorTransition go{0, 1, {}, -1.0f, 0.0f};
        go.conditions.push_back({"Attack", nameHash("Attack"), ConditionOp::Triggered, 0.0f});
        upper.machine.transitions = {go, AnimatorTransition{1, 0, {}, 1.0f, 0.1f}};
        AnimatorLayer breath;
        breath.name = "Breath";
        breath.blend = LayerBlend::Additive;
        breath.machine.states = {state("Breathe", breatheId, true)};
        c.layers = {upper, breath};
        c.shareParameters();
        if (!writeAnimatorController(root / "Assets" / "Person.animator", c)) return false;
        db.refresh();
        const AssetInfo* info = db.findByPath(root / "Assets" / "Person.animator");
        controller = info ? info->id : 0;
        return controller != 0;
    }
    ~LayerProject() {
        setActiveAssets(nullptr);
        AnimationAssets::instance().clear();
        db.close();
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

class LayerModule final : public IGameModule {
public:
    const char* name() const override { return "layer-test"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry&) override {
        registerAnimationComponents(components);
        registerRenderComponents(components);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, LayerModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            m_.person = w.create();
            w.add<Transform>(m_.person);
            w.add<Model>(m_.person)->mesh = kPersonModel;
            w.add<Animator>(m_.person)->controller = m_.controller;
            w.add<AnimationParameters>(m_.person)->name0 = nameHash("Attack");
            w.events().subscribe<AnimationEvent>(
                [this](const AnimationEvent& e) {
                    if (std::strcmp(e.name, "Hit") == 0) ++m_.serverHits, m_.hitTick = s_.currentTick();
                    if (std::strcmp(e.name, "Whoosh") == 0) ++m_.serverWhooshes;  // cosmetic: never here
                },
                "test");
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.person); }
        void onTick(float) override {
            ++m_.ticks;
            World& w = s_.world();
            if (m_.ticks == m_.attackAt) w.get<AnimationParameters>(m_.person)->value0 += 1.0f, m_.attackTick = s_.currentTick();  // SetTrigger
            if (m_.ticks == m_.muteAt) w.get<AnimatorLayers>(m_.person)->weight1 = 0.0f;  // SetLayerWeight(person, 1, 0)
            if (m_.ticks == m_.attackAgainAt) w.get<AnimationParameters>(m_.person)->value0 += 1.0f;
            if (const AnimatorLayers* l = w.get<AnimatorLayers>(m_.person)) m_.serverSawAttack |= l->state1 == nameHash("Attack");
        }

    private:
        MapInstance& s_;
        LayerModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        s.addSystem(std::make_unique<AnimationServerSystem>(s.world(), &s));
        return std::make_unique<Server>(s, *this);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int) override {
        c.addSystem(std::make_unique<AnimationSystem>(c.world(), &c));
        c.world().events().subscribe<AnimationEvent>(
            [this](const AnimationEvent& e) {
                if (std::strcmp(e.name, "Whoosh") == 0) ++clientWhooshes;
                if (std::strcmp(e.name, "Hit") == 0) ++clientHits;  // a gameplay event: never on clients
            },
            "test");
        return std::make_unique<IClientListener>();
    }
    AssetId controller = 0;
    EntityId person = kInvalidEntity;
    int ticks = 0, attackAt = 40, muteAt = 70, attackAgainAt = 80;
    Tick attackTick = 0, hitTick = 0;
    int serverHits = 0, serverWhooshes = 0, clientHits = 0, clientWhooshes = 0;
    bool serverSawAttack = false;
};

void testPlayed() {
    std::printf("layers in a game: walk + upper-body attack + breathing\n");
    LayerProject project;
    CHECK(project.make());
    LayerModule module;
    module.controller = project.controller;
    PlaySettings ps;
    ps.clientCount = 2;
    ps.network = {.latencyMs = 40, .jitterMs = 10, .lossPercent = 0};
    PlaySession session(module, ps);
    CHECK(session.start());
    float armUp = 0, legDuringAttack = 0, chestMax = 0, armMuted = 0, otherArm = 0;
    bool clientSawAttack = false, layersOnClient = false;
    int attackSamples = 0, mutedSamples = 0;
    std::vector<BoneTransform> rest;
    const Skeleton s = person();
    for (const Bone& b : s.bones) rest.push_back(b.rest);
    std::vector<Mat34> restModel;
    localToModel(s, rest, restModel);
    auto restRotation = [&](const char* bone) { return rotationOf(restModel[static_cast<size_t>(s.find(bone))]); };
    for (int frame = 0; frame < 60 * 7; ++frame) {
        session.update(1.0f / 60.0f);
        ClientHost& client = session.client(0);
        const AnimationSystem* system = AnimationSystem::forWorld(client.world());
        if (!system || module.person == kInvalidEntity) continue;
        layersOnClient |= client.world().get<AnimatorLayers>(module.person) != nullptr;
        const MachineState* m1 = system->machine(module.person, 1);
        const bool attacking = m1 && m1->state == 1;
        clientSawAttack |= attacking;
        Mat34 arm, leg, chest, spine, right;
        if (!system->boneMatrix(module.person, "LeftArm", arm) || !system->boneMatrix(module.person, "LeftUpLeg", leg) ||
            !system->boneMatrix(module.person, "Spine1", chest) || !system->boneMatrix(module.person, "Spine", spine) ||
            !system->boneMatrix(module.person, "RightArm", right))
            continue;
        // the chest relative to the spine, the arm relative to the chest (its parent): what the layers set
        chestMax = std::max(chestMax, angleDeg(conjugate(rotationOf(spine)) * rotationOf(chest), Quat{}));
        const float armAngle = angleDeg(conjugate(rotationOf(chest)) * rotationOf(arm), conjugate(restRotation("Spine1")) * restRotation("LeftArm"));
        // in the attack's hold (0.25 .. 0.55 s): the arm up (60 degrees from the rest, the walk holds it at -70), the legs walking
        if (attacking && m1->time > 0.45f && m1->time < 0.9f && module.ticks < module.muteAt) {
            armUp = std::max(armUp, armAngle);
            otherArm = std::max(otherArm, angleDeg(conjugate(rotationOf(chest)) * rotationOf(right), conjugate(restRotation("Spine1")) * restRotation("RightArm")));
            legDuringAttack = std::max(legDuringAttack, angleDeg(rotationOf(leg), restRotation("LeftUpLeg")));
            ++attackSamples;
        }
        // the layer muted by the game: the second attack runs (the server's machine) but the arm stays with the walk
        if (attacking && module.ticks > module.muteAt + 5 && m1->time > 0.45f && m1->time < 0.9f) {
            armMuted = std::max(armMuted, armAngle);
            ++mutedSamples;
        }
    }
    std::printf("  attack: arm %.1f deg from rest (%d samples), legs at most %.1f deg; breathing: chest %.1f deg; muted: arm %.1f deg (%d); other arm %.1f\n", armUp,
                attackSamples, legDuringAttack, chestMax, armMuted, mutedSamples, otherArm);
    std::printf("  events: server Hit %d (tick %u, trigger at %u), Whoosh %d; clients Hit %d, Whoosh %d\n", module.serverHits, module.hitTick,
                module.attackTick, module.serverWhooshes, module.clientHits, module.clientWhooshes);
    CHECK(module.serverSawAttack && clientSawAttack && layersOnClient);
    CHECK(attackSamples > 5 && near(armUp, 60.0f, 1.0f));      // the layer's arm
    CHECK(legDuringAttack < 25.0f);                              // the walk's legs (the attack's -80 are masked out)
    CHECK(near(otherArm, 50.0f, 1.0f));                          // in the mask, not in the attack: the walk's
    CHECK(near(chestMax, 10.0f, 1.0f));                          // breathing added
    CHECK(mutedSamples > 5 && near(armMuted, 70.0f, 1.0f));     // weight 0: the walk's arm (-70)
    // one hit per attack the layer played: the second ran at weight 0 (no gameplay events from a silent layer)
    CHECK(module.serverHits == 1 && module.serverWhooshes == 0 && module.clientHits == 0);
    CHECK(module.clientWhooshes == 2);  // the first attack, on each of the two clients
    CHECK(module.hitTick >= module.attackTick + 4 && module.hitTick <= module.attackTick + 7);  // 0.25 s at 20 ticks/s
}

void run() {
    testFormat();
    testAdditive();
    testPlayed();
}

}  // namespace layers
