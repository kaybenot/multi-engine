// Tests of ragdolls (Ragdoll.h, docs/design/ragdolls.md): the bodies planned from a skeleton, and a character of a
// played game that falls, stands on its motors, staggers when pushed and gets up. Included by AnimationTests.cpp after
// Stage3Tests.cpp: it uses the procedural person and the game project of LayerTests.cpp, with a real physics world.
#include "me/netcode/NetComponents.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsComponents.h"

namespace ragdolls {

using namespace me;
using namespace me::anim;

// The procedural person with the size of a real one: boxes of its bones as the importer finds them in the vertices.
Skeleton body() {
    Skeleton s = layers::person();
    setHumanoid(s, detectHumanoid(s));
    auto box = [&](const char* bone, Vec3 low, Vec3 high) {
        Bone& b = s.bones[static_cast<size_t>(s.find(bone))];
        b.boundsMin = low, b.boundsMax = high;
    };
    box("Hips", {-0.16f, -0.1f, -0.1f}, {0.16f, 0.12f, 0.1f});
    box("Spine", {-0.14f, 0.0f, -0.1f}, {0.14f, 0.18f, 0.1f});
    box("Spine1", {-0.17f, 0.0f, -0.11f}, {0.17f, 0.24f, 0.11f});
    box("Neck", {-0.05f, 0.0f, -0.05f}, {0.05f, 0.1f, 0.05f});
    box("Head", {-0.09f, 0.0f, -0.1f}, {0.09f, 0.24f, 0.1f});
    for (const bool left : {true, false}) {
        const std::string side = left ? "Left" : "Right";
        auto along = [&](const char* name, float length, float half) {  // an arm's bone: +x (left) or -x
            box((side + name).c_str(), {left ? 0.0f : -length, -half, -half}, {left ? length : 0.0f, half, half});
        };
        along("Arm", 0.3f, 0.05f);
        along("ForeArm", 0.25f, 0.04f);
        along("Hand", 0.18f, 0.04f);
        box((side + "UpLeg").c_str(), {-0.08f, -0.5f, -0.08f}, {0.08f, 0.0f, 0.08f});
        box((side + "Leg").c_str(), {-0.055f, -0.5f, -0.055f}, {0.055f, 0.0f, 0.055f});
        box((side + "Foot").c_str(), {-0.045f, -0.02f, -0.06f}, {0.045f, 0.07f, 0.18f});
    }
    return s;
}

float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

std::vector<Mat34> restOf(const Skeleton& s) {
    std::vector<BoneTransform> local;
    for (const Bone& b : s.bones) local.push_back(b.rest);
    std::vector<Mat34> model;
    localToModel(s, local, model);
    return model;
}

void testPlan() {
    std::printf("ragdolls: bodies from a skeleton\n");
    const Skeleton s = body();
    float size = 0.0f;
    const std::vector<RagdollBody> bodies = ragdollBodies(s, {}, &size);
    CHECK(bodies.size() == 16 && size > 1.5f && size < 2.2f);
    auto of = [&](const char* bone) {
        for (size_t i = 0; i < bodies.size(); ++i)
            if (bodies[i].bone == s.find(bone)) return static_cast<int>(i);
        return -1;
    };
    CHECK(of("Hips") == 0 && bodies[0].parent == -1 && of("Neck") < 0);
    for (size_t i = 1; i < bodies.size(); ++i) CHECK(bodies[i].parent >= 0 && bodies[i].parent < static_cast<int>(i));
    const RagdollBody &head = bodies[static_cast<size_t>(of("Head"))], &shin = bodies[static_cast<size_t>(of("LeftLeg"))],
                      &thigh = bodies[static_cast<size_t>(of("LeftUpLeg"))], &arm = bodies[static_cast<size_t>(of("LeftArm"))];
    CHECK(head.parent == of("Spine1"));  // over the neck, which has no body
    CHECK(shin.parent == of("LeftUpLeg") && shin.limit.type == JointType::Hinge && shin.limit.maxAngle - shin.limit.minAngle > 1.5f);
    CHECK(thigh.limit.type == JointType::Ball && thigh.axis == 1 && arm.axis == 0);
    CHECK(near(2.0f * (thigh.half + thigh.radius), 0.5f, 0.1f) && near(thigh.center.y, -0.25f, 0.05f) && thigh.radius > 0.05f && thigh.radius < 0.12f);

    // the thighs start in the hips side by side: their capsules touch each other's neighbourhood, a hand and a foot do not
    const auto touching = ragdollTouching(bodies, restOf(s));
    for (const auto& [i, j] : touching) CHECK(i < j && bodies[static_cast<size_t>(j)].parent != i);
    for (const auto& [i, j] : touching) CHECK(!(i == of("LeftHand") || j == of("LeftHand")) || i == of("LeftArm") || j == of("LeftArm"));

    // not a humanoid, or every bone asked for: by size
    RagdollOptions all;
    all.allBones = true;
    all.minSize = 0.02f;
    CHECK(ragdollBodies(s, all).size() == 17);  // and the neck
    all.minSize = 0.15f;
    CHECK(ragdollBodies(s, all).size() < 17);
    Skeleton tail;  // three bones in a row without vertex boxes, no profile
    for (int i = 0; i < 4; ++i) {
        Bone b;
        b.name = "Tail" + std::to_string(i);
        b.nameHash = nameHash(b.name);
        b.parent = i - 1;
        b.rest.translation = {0, 0, i ? 0.5f : 0.0f};
        tail.bones.push_back(b);
    }
    RagdollOptions loose;
    loose.swing = 0.6f;
    const auto chain = ragdollBodies(tail, loose);
    CHECK(chain.size() >= 3 && chain[1].axis == 2 && chain[1].limit.type == JointType::Ball && near(chain[1].limit.swing[0], 0.6f));
    CHECK(ragdollBodies(Skeleton{}, {}).empty());

    // the alignment turns +Y to the axis; a part's Transform and the bone it stands for are the same pose
    CHECK(near(rotate(ragdollAlign(0), {0, 1, 0}).x, 1.0f) && near(rotate(ragdollAlign(2), {0, 1, 0}).z, 1.0f));
    std::vector<Mat34> model = restOf(s);
    const Transform at{{5, 1, -2}, axisAngle({0, 1, 0}, 0.7f), {1, 1, 1}};
    const Quat turned = axisAngle({0, 0, 1}, -1.0f);
    Transform part;  // the left upper arm lowered 1 rad
    const Vec3 shoulder = model[static_cast<size_t>(s.find("LeftArm"))].translation();
    part.position = at.position + rotate(at.rotation, shoulder);
    part.rotation = at.rotation * turned * ragdollAlign(0);
    const Vec3 headBefore = model[static_cast<size_t>(s.find("Head"))].translation();
    applyRagdollPose(s, {ragdollBonePose(s.find("LeftArm"), 0, part, at)}, model);
    const Vec3 elbow = model[static_cast<size_t>(s.find("LeftForeArm"))].translation(), expected = shoulder + rotate(turned, {0.3f, 0, 0});
    CHECK(near(elbow.x, expected.x) && near(elbow.y, expected.y) && near(elbow.z, expected.z));  // what hangs on it goes along
    CHECK(near(model[static_cast<size_t>(s.find("Head"))].translation().y, headBefore.y));
}

// What happens to the character, tick by tick.
struct Scenario {
    float strength = 0.0f, balance = 0.0f;
    int startAt = 30, pushAt = -1, stopAt = 100000, limpAt = -1;
    Vec3 push;
    bool animated = true;  // false: a model that nothing animates
};

class RagdollModule final : public IGameModule {
public:
    const char* name() const override { return "ragdoll-test"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry&) override {
        registerNetComponents(components);
        registerAnimationComponents(components);
        registerRenderComponents(components);
        registerPhysicsComponents(components);
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, RagdollModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            const EntityId ground = w.create();
            w.add<Transform>(ground)->position = {0, -1, 0};
            Collider* box = w.add<Collider>(ground);
            *box = Collider{};
            box->size = {100, 1, 100};
            box->center = {0, 0.5f, 0};
            m_.person = w.create();
            w.add<Transform>(m_.person)->position = {3, 0, 0};
            w.add<Model>(m_.person)->mesh = layers::kPersonModel;
            if (m_.scenario.animated) {
                w.add<Animator>(m_.person)->controller = m_.controller;
                w.add<AnimationParameters>(m_.person)->name0 = nameHash("Attack");
            }
            *w.add<CharacterController>(m_.person) = CharacterController{};  // it stands in its own ragdoll
            *w.add<Ragdoll>(m_.person) = Ragdoll{};
        }
        void onClientConnected(ClientId c) override { s_.setViewer(c, m_.person); }
        void onTick(float) override {
            ++m_.ticks;
            const Scenario& play = m_.scenario;
            Ragdoll* r = s_.world().get<Ragdoll>(m_.person);
            RagdollSimulation& simulation = s_.findSystem<AnimationServerSystem>()->ragdolls();
            if (m_.ticks == play.startAt) {
                r->active = 1, r->strength = play.strength, r->balance = play.balance;
                CHECK(simulation.make(m_.person));  // in this tick already
                CHECK(simulation.part(m_.person, nameHash("Neck")) == simulation.part(m_.person, nameHash("Spine1")));
            }
            if (m_.ticks == play.pushAt) CHECK(simulation.push(m_.person, nameHash("Spine1"), play.push));
            if (m_.ticks == play.limpAt) r->strength = r->balance = 0.0f;
            if (m_.ticks == play.stopAt) r->active = 0;
        }

    private:
        MapInstance& s_;
        RagdollModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        s.addSystem(std::make_unique<AnimationServerSystem>(s.world(), &s));
        s.setPhysics(std::make_unique<JoltPhysicsWorld>(PhysicsWorld::Role::Server));
        return std::make_unique<Server>(s, *this);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost& c, int) override {
        c.addSystem(std::make_unique<AnimationSystem>(c.world(), &c));
        return std::make_unique<IClientListener>();
    }
    Scenario scenario;
    AssetId controller = 0;
    EntityId person = kInvalidEntity;
    int ticks = 0;
};

// How the character is at the end of a frame.
struct Sample {
    int tick = 0;
    size_t parts = 0, helpers = 0;
    float hips = 0.0f, lowest = 1e9f;  // heights
    float off = 0.0f;                  // of the server's bones from the animated pose: the furthest joint, meters
    float turned = 0.0f;               // ... and the largest angle, degrees
    float client = 0.0f;               // how far the client's bones are from its own copies of the bodies
    bool clientPosed = false;
    Vec3 owner;
};

std::vector<Sample> play(const Scenario& scenario, int ticks) {
    std::vector<Sample> out;
    layers::LayerProject project;
    CHECK(project.make());
    const Skeleton s = body();
    CHECK(writeSkeleton(project.db.importedPath(layers::kPersonModel, ".skel"), s));
    RagdollModule module;
    module.scenario = scenario;
    module.controller = project.controller;
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    int seen = 0;
    while (module.ticks < ticks) {
        session.update(1.0f / 60.0f);
        if (module.ticks == seen) continue;
        seen = module.ticks;
        MapInstance& server = *session.server().defaultInstance();
        World& w = server.world();
        AnimationServerSystem& system = *server.findSystem<AnimationServerSystem>();
        Sample now;
        now.tick = seen;
        now.owner = w.get<Transform>(module.person)->position;
        for (EntityId e : w.entitiesWith(w.registry().idOf(kRagdollPartName))) {
            if (!w.get<RagdollPart>(e)->bone) {
                ++now.helpers;
                continue;
            }
            ++now.parts;
            const Collider* c = w.get<Collider>(e);
            const Transform* t = w.get<Transform>(e);
            const float half = std::max(0.0f, c->height * 0.5f - c->radius);
            const Vec3 middle = t->position + rotate(t->rotation, c->center);
            now.lowest = std::min(now.lowest, middle.y - std::fabs(rotate(t->rotation, {0, 1, 0}).y) * half - c->radius);
        }
        std::vector<Mat34> bones, animated;
        Transform at;
        if (system.bonePose(module.person, 0, bones, at) && system.animatedPose(module.person, 0, animated, at)) {
            now.hips = at.position.y + bones[static_cast<size_t>(s.find("Hips"))].translation().y;
            for (size_t b = 0; b < bones.size(); ++b) {
                now.off = std::max(now.off, length(bones[b].translation() - animated[b].translation()));
                now.turned = std::max(now.turned, layers::angleDeg(rotationOf(bones[b]), rotationOf(animated[b])));
            }
        }
        ClientHost& client = session.client(0);
        const AnimationSystem* shown = AnimationSystem::forWorld(client.world());
        const Transform* place = client.world().get<Transform>(module.person);
        if (shown && place) {
            for (EntityId e : client.world().entitiesWith(client.world().registry().idOf(kRagdollPartName))) {
                const RagdollPart* part = client.world().get<RagdollPart>(e);
                CHECK(part->bone != 0);  // helpers stay on the server
                Transform t, where;  // as they are shown: interpolated
                const int bone = s.findHash(part->bone);
                Mat34 m;
                if (!client.sampleTransform(e, t) || !client.sampleTransform(module.person, where) || bone < 0 || !shown->boneMatrix(module.person, s.bones[static_cast<size_t>(bone)].name, m)) continue;
                now.clientPosed = true;
                now.client = std::max(now.client, length(where.position + rotate(where.rotation, m.translation()) - t.position));
            }
        }
        out.push_back(now);
    }
    // a loaded saved game: the bodies are there and a new simulation takes them over instead of making others
    MapInstance& server = *session.server().defaultInstance();
    World& w = server.world();
    AnimationServerSystem& system = *server.findSystem<AnimationServerSystem>();
    if (w.get<Ragdoll>(module.person)->active) {
        const auto count = [&] { return w.entitiesWith(w.registry().idOf(kRagdollPartName)).size(); };
        const size_t before = count();
        const EntityId head = system.ragdolls().part(module.person, nameHash("Head"));
        RagdollSimulation loaded(w, &server, [&](EntityId e, NetTime time, std::vector<Mat34>& model, Transform& at) { return system.animatedPose(e, time, model, at); });
        loaded.update(server.tickInterval());
        CHECK(count() == before && head != kInvalidEntity && loaded.part(module.person, nameHash("Head")) == head);
    }
    return out;
}

const Sample& at(const std::vector<Sample>& run, int tick) {
    for (const Sample& s : run)
        if (s.tick >= tick) return s;
    return run.back();
}
void print(const char* what, const Sample& s) {
    std::printf("  %-14s tick %3d: %zu bodies + %zu helpers, hips %.2f m, lowest %.3f, off the pose %.3f m / %.1f deg, client %.3f m\n", what, s.tick, s.parts,
                s.helpers, s.hips, s.lowest, s.off, s.turned, s.client);
}

void testFall() {
    std::printf("ragdolls: a character falls limp and gets up\n");
    Scenario limp;
    limp.pushAt = 33, limp.push = {0, 0, -60};
    limp.stopAt = 150;
    const std::vector<Sample> run = play(limp, 200);
    print("before", at(run, 29));
    print("started", at(run, 30));
    print("falling", at(run, 40));
    print("lies", at(run, 145));
    print("up again", at(run, 195));
    CHECK(at(run, 29).parts == 0);
    CHECK(at(run, 31).parts == 16 && at(run, 31).hips > 0.8f && at(run, 31).off < 0.15f);  // from the pose it had
    const Sample& lies = at(run, 145);
    CHECK(lies.hips < 0.35f && lies.lowest > -0.05f && lies.lowest < 0.05f);
    CHECK(lies.clientPosed && lies.client < 0.01f);  // the client's bones are where its bodies are
    float drift = 0.0f;
    for (const Sample& s : run)
        if (s.tick > 40 && s.tick < 150) drift = std::max(drift, s.client);
    std::printf("  client: bones at most %.3f m from its bodies while they fall\n", drift);
    CHECK(drift < 0.02f);  // (after 0.1 s of blending into it, and the client's delay)
    CHECK(length(lies.owner - Vec3{3, 0, 0}) > 0.2f && std::fabs(lies.owner.y) < 0.05f);  // the entity went along with its body
    CHECK(length(at(run, 145).owner - at(run, 125).owner) < 0.1f);                        // and rests
    CHECK(at(run, 151).parts == 0 && at(run, 151).helpers == 0);
    CHECK(at(run, 195).hips > 0.95f && at(run, 195).off < 1e-3f);
}

void testPowered() {
    std::printf("ragdolls: a character on its motors staggers and stands\n");
    Scenario powered;
    powered.strength = 1.0f, powered.balance = 1.0f;
    powered.pushAt = 90, powered.push = {0, 0, -120};
    powered.limpAt = 170;
    const std::vector<Sample> run = play(powered, 230);
    print("started", at(run, 31));
    print("stands", at(run, 85));
    print("pushed", at(run, 93));
    print("stands again", at(run, 165));
    print("limp", at(run, 225));
    float worst = 0.0f, staggered = 0.0f;
    for (const Sample& s : run) {
        // (the pose is a tick ahead of the bodies: up to 7 cm of the walking foot)
        if ((s.tick > 45 && s.tick < 90) || (s.tick > 130 && s.tick < 170)) worst = std::max(worst, s.off);
        if (s.tick >= 90 && s.tick < 110) staggered = std::max(staggered, s.off);
    }
    std::printf("  at most %.3f m off the walking pose while it stands, %.3f m when pushed\n", worst, staggered);
    CHECK(worst < 0.12f && staggered > 1.5f * worst);
    CHECK(length(at(run, 165).owner - Vec3{3, 0, 0}) < 0.01f);  // balanced: the entity stays where the game has it
    CHECK(at(run, 225).hips < 0.35f);  // the same bodies, let go
}

void testStill() {
    std::printf("ragdolls: a model that nothing animates\n");
    Scenario still;
    still.animated = false;
    still.pushAt = 32, still.push = {15, 0, -40};  // (perfectly symmetric, it would balance on its feet)
    const std::vector<Sample> run = play(still, 110);
    print("lies", at(run, 105));
    CHECK(at(run, 105).parts == 16 && at(run, 105).hips < 0.5f && at(run, 105).clientPosed && at(run, 105).client < 0.01f);
}

void run() {
    testPlan();
    testFall();
    testPowered();
    testStill();
}

}  // namespace ragdolls
