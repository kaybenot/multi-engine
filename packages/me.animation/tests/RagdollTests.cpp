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

    // where the server would make them: a character of twice the size that stands somewhere else, one forearm bent
    {
        std::vector<Mat34> posed = restOf(s);
        const Transform where{{5, 1, -2}, axisAngle({0, 1, 0}, 0.7f), {2, 2, 2}};
        const Quat bend = axisAngle({0, 1, 0}, 0.9f);
        const auto forearm = static_cast<size_t>(s.find("LeftForeArm"));
        applyRagdollPose(s, {{static_cast<int>(forearm), posed[forearm].translation(), bend, false}}, posed);
        const std::vector<PlacedRagdollBody> placed = placeRagdoll(bodies, posed, where, 60.0f);
        CHECK(placed.size() == bodies.size());
        float mass = 0.0f;
        for (const PlacedRagdollBody& p : placed) mass += p.mass;
        CHECK(near(mass, 60.0f, 0.01f) && placed[0].mass > placed[static_cast<size_t>(of("LeftHand"))].mass);
        const PlacedRagdollBody &lower = placed[static_cast<size_t>(of("LeftForeArm"))], &upper = placed[static_cast<size_t>(of("LeftArm"))];
        const Vec3 elbow = where.position + rotate(where.rotation, posed[forearm].translation() * 2.0f);
        CHECK(near(lower.joint.x, elbow.x) && near(lower.joint.y, elbow.y) && near(lower.joint.z, elbow.z));
        const RagdollBody& plan = bodies[static_cast<size_t>(of("LeftForeArm"))];
        CHECK(near(length(lower.b - lower.a), 4.0f * plan.half) && near(lower.radius, 2.0f * plan.radius));
        // the joints count from the rest pose: what is left between it and the bone is the bend
        const auto turned = [](Quat a, Quat b) { return 2.0f * std::acos(std::min(1.0f, std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w))); };
        CHECK(near(turned(lower.rest, lower.rotation), 0.9f, 0.01f) && near(turned(upper.rest, upper.rotation), 0.0f, 0.01f));
        CHECK(near(placeRagdoll(bodies, posed, where, 0.0f)[0].mass, placed[0].mass * 75.0f / 60.0f, 0.01f) && placeRagdoll({}, posed, where, 1.0f).empty());
    }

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
    bool steps = false;    // kRagdollStep
    int limbAt = -1, limbStopAt = -1;  // the left arm alone
    float limbStrength = 0.0f;
    int teleportAt = -1;
    float ledge = 1000.0f;  // the ground ends this far in front (-z) of the character
    float wall = 0.0f;      // a wall this far in front of it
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
            const float edge = std::min(m_.scenario.ledge, 50.0f);
            box->size = {100, 1, 50 + edge};
            box->center = {0, 0.5f, (50 - edge) * 0.5f};
            if (m_.scenario.wall > 0.0f) {
                const EntityId wall = w.create();
                w.add<Transform>(wall)->position = {0, 0, -m_.scenario.wall - 0.5f};
                *w.add<Collider>(wall) = Collider{};
                w.get<Collider>(wall)->size = {100, 3, 1};
                w.get<Collider>(wall)->center = {0, 1.5f, 0};
            }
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
            const uint32_t arm = nameHash("LeftArm");
            if (m_.ticks == play.limbAt) {
                CHECK(simulation.startLimb(m_.person, arm, play.limbStrength) && simulation.startLimb(m_.person, arm, play.limbStrength));
                CHECK(simulation.part(m_.person, nameHash("LeftHand")) != kInvalidEntity);
                CHECK((simulation.part(m_.person, nameHash("Head")) == kInvalidEntity) == !r->active);  // the rest is animated: no bodies to push
                CHECK(simulation.push(m_.person, nameHash("Spine1"), {0, 0, 0}) == (r->active != 0) && simulation.push(m_.person, nameHash("LeftForeArm"), {0, 0, 5}));
            }
            if (m_.ticks == play.limbStopAt) simulation.stopLimb(m_.person, arm);
            if (m_.ticks == play.teleportAt) s_.world().get<Transform>(m_.person)->position = {-20, 0, 5};
            if (m_.ticks == play.startAt) {
                if (play.steps) r->flags |= kRagdollStep;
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
    size_t parts = 0, helpers = 0;     // the bodies that are simulated, and joints on their own
    size_t animatedParts = 0, clientParts = 0;
    float armOff = 0.0f, restOff = 0.0f;  // of the server's bones from the animated pose: the left arm's, the others'
    float clientRest = 0.0f;           // the client's shoulder and head from the server's animated pose
    float shoulderGap = 0.0f;          // the arm's body from the shoulder of the animated body
    float handSpeed = 0.0f;
    uint32_t state = 0;
    Vec3 ankles[2];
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
            const Collider* c = w.get<Collider>(e);
            if (w.get<RigidBody>(e)->motion != static_cast<uint32_t>(BodyMotion::Dynamic)) {
                CHECK(c->internal == 1 && w.has(w.registry().idOf(kServerOnlyName), e));
                ++now.animatedParts;
                continue;
            }
            ++now.parts;
            CHECK(c->internal == 0);
            if (w.get<RagdollPart>(e)->bone == nameHash("LeftHand")) now.handSpeed = length(w.get<RigidBody>(e)->velocity);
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
                bool arm = false;
                for (int p = static_cast<int>(b); p >= 0; p = s.bones[static_cast<size_t>(p)].parent) arm = arm || p == s.find("LeftArm");
                float& part = arm ? now.armOff : now.restOff;
                part = std::max(part, length(bones[b].translation() - animated[b].translation()));
                now.turned = std::max(now.turned, layers::angleDeg(rotationOf(bones[b]), rotationOf(animated[b])));
            }
        }
        now.state = w.get<Ragdoll>(module.person)->state;
        for (int side = 0; side < 2 && !bones.empty(); ++side)
            now.ankles[side] = at.position + rotate(at.rotation, bones[static_cast<size_t>(s.find(side ? "RightFoot" : "LeftFoot"))].translation());
        if (const EntityId upper = system.ragdolls().part(module.person, nameHash("LeftArm")); upper != kInvalidEntity && !animated.empty())
            now.shoulderGap = length(w.get<Transform>(upper)->position - at.position - rotate(at.rotation, animated[static_cast<size_t>(s.find("LeftArm"))].translation()));
        ClientHost& client = session.client(0);
        const AnimationSystem* shown = AnimationSystem::forWorld(client.world());
        const Transform* place = client.world().get<Transform>(module.person);
        if (shown && place) {
            for (EntityId e : client.world().entitiesWith(client.world().registry().idOf(kRagdollPartName))) {
                const RagdollPart* part = client.world().get<RagdollPart>(e);
                CHECK(part->bone != 0);  // helpers stay on the server
                ++now.clientParts;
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
    if (w.get<Ragdoll>(module.person)->active || (scenario.limbAt >= 0 && scenario.limbStopAt < 0)) {
        const auto count = [&] { return w.entitiesWith(w.registry().idOf(kRagdollPartName)).size(); };
        const size_t before = count();
        const EntityId head = system.ragdolls().part(module.person, nameHash(w.get<Ragdoll>(module.person)->active ? "Head" : "LeftHand"));
        RagdollSimulation loaded(w, &server, [&](EntityId e, NetTime time, std::vector<Mat34>& model, Transform& at) { return system.animatedPose(e, time, model, at); });
        loaded.update(server.tickInterval());
        CHECK(count() == before && head != kInvalidEntity && loaded.part(module.person, nameHash(w.get<Ragdoll>(module.person)->active ? "Head" : "LeftHand")) == head);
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

void testLimb() {
    std::printf("ragdolls: one arm hangs while the rest is animated\n");
    Scenario limb;
    limb.startAt = 160, limb.limbAt = 30, limb.teleportAt = 90;
    std::vector<Sample> run = play(limb, 230);
    auto show = [&](const char* what, const Sample& s) {
        std::printf("  %-14s tick %3d: %zu + %zu bodies (client %zu), arm %.3f m off, rest %.3f m, shoulder %.3f m, hand %.2f m/s\n", what, s.tick, s.parts, s.animatedParts,
                    s.clientParts, s.armOff, s.restOff, s.shoulderGap, s.handSpeed);
    };
    show("started", at(run, 31));
    show("hangs", at(run, 85));
    show("teleported", at(run, 91));
    show("hangs", at(run, 155));
    show("falls", at(run, 225));
    CHECK(at(run, 29).parts == 0 && at(run, 31).parts == 3 && at(run, 31).animatedParts == 13);
    CHECK(at(run, 85).clientParts == 3 && at(run, 85).clientPosed);  // the animated body is not sent
    float gap = 0.0f, rest = 0.0f;
    for (const Sample& s : run)
        if (s.tick > 30 && s.tick < 160) gap = std::max(gap, s.shoulderGap), rest = std::max(rest, s.restOff);
    std::printf("  the arm's body at most %.3f m from the shoulder, the other bones %.4f m from the animation\n", gap, rest);
    // (the walk holds the arm down at 70 degrees: hanging it is not far from there)
    CHECK(at(run, 85).armOff > 0.14f && rest < 1e-3f && gap < 0.12f);
    CHECK(length(at(run, 95).owner - Vec3{-20, 0, 5}) < 0.1f);
    CHECK(at(run, 162).parts == 16 && at(run, 162).animatedParts == 0);  // killed: the same arm, and now the rest
    CHECK(at(run, 170).clientParts == 16 && at(run, 225).hips < 0.35f && at(run, 225).client < 0.01f);

    // with strength it holds the animated pose; let go, it is animated again
    limb = {};
    limb.startAt = -1, limb.limbAt = 30, limb.limbStrength = 1.0f, limb.limbStopAt = 90;
    run = play(limb, 130);
    show("holds", at(run, 85));
    show("over", at(run, 125));
    CHECK(at(run, 85).parts == 3 && at(run, 85).armOff < 0.12f);
    CHECK(at(run, 92).parts == 0 && at(run, 92).animatedParts == 0 && at(run, 92).helpers == 0 && at(run, 125).clientParts == 0 && at(run, 125).armOff == 0.0f);

    // a broken arm of a character that stands on its motors
    limb = {};
    limb.strength = limb.balance = 1.0f, limb.limbAt = 40;
    run = play(limb, 110);
    show("broken arm", at(run, 105));
    CHECK(at(run, 105).parts == 16 && at(run, 105).armOff > 0.14f && at(run, 105).restOff < 0.15f && at(run, 105).hips > 0.9f);
}

void testStepPlan() {
    std::printf("ragdolls: the plan of catching oneself\n");
    struct Result {
        StepBalance::Phase phase;
        int steps;
        float seconds, lowest;
        Vec3 hips, feet[2];
    };
    const auto shove = [](Vec3 velocity, float dt, StepSettings settings = {}, const StepBalance::Ground& ground = {}) {
        StepBalance b;
        const Vec3 feet[2] = {{0.1f, 0.1f, 0}, {-0.1f, 0.1f, 0}};
        b.start(settings, {0, 1, 0}, velocity, feet, feet);
        Result r{StepBalance::Phase::Stepping, 0, 0.0f, 9.0f, {}, {}};
        while (r.phase == StepBalance::Phase::Stepping && r.seconds < 10.0f) {
            r.phase = b.update(dt, ground);
            r.seconds += dt;
            r.lowest = std::min(r.lowest, b.hips().y);
        }
        r.steps = b.steps(), r.hips = b.hips(), r.feet[0] = b.foot(0), r.feet[1] = b.foot(1);
        return r;
    };
    int caught = 0;
    for (const float dt : {1.0f / 20.0f, 1.0f / 30.0f, 1.0f / 60.0f})
        for (int angle = 0; angle < 360; angle += 30)
            for (const float speed : {0.5f, 1.0f, 1.4f}) {
                const float a = static_cast<float>(angle) * 0.0174533f;
                const Result r = shove({std::sin(a) * speed, 0, std::cos(a) * speed}, dt);
                const bool stands = r.phase == StepBalance::Phase::Standing;
                caught += stands;
                if (!stands) continue;
                CHECK(r.seconds < 4.0f && r.steps <= 8 && r.lowest > 0.6f);
                CHECK(r.hips.x * std::sin(a) + r.hips.z * std::cos(a) > -0.15f);  // it went where it was pushed
                for (const Vec3& f : r.feet) CHECK(length(Vec3{f.x - r.hips.x, 0, f.z - r.hips.z}) < 0.4f);
                CHECK(length(r.feet[0] - r.feet[1]) > 0.08f);  // beside each other, not in one place
            }
    std::printf("  %d of 108 shoves of 0.5 to 1.4 m/s caught\n", caught);
    CHECK(caught >= 98);
    CHECK(shove({0, 0, 3.5f}, 1.0f / 30.0f).phase == StepBalance::Phase::Fallen);  // too hard
    StepSettings quick;
    quick.time = 0.12f, quick.reach = 0.9f;  // nothing is fixed: a character with quicker, longer steps
    CHECK(shove({0, 0, 3.0f}, 1.0f / 60.0f, quick).phase == StepBalance::Phase::Standing);
    // the edge of a roof 0.15 m ahead: nothing to step on
    const auto roof = [](Vec3, Vec3 to, Vec3& place) {
        place = to;
        return to.z < 0.15f;
    };
    CHECK(shove({0, 0, 1.4f}, 1.0f / 30.0f, {}, roof).phase == StepBalance::Phase::Fallen);
    CHECK(shove({0, 0, -1.4f}, 1.0f / 30.0f, {}, roof).phase == StepBalance::Phase::Standing);
    // a step up: the hips rise with it
    const Result up = shove({0, 0, 1.2f}, 1.0f / 30.0f, {}, [](Vec3, Vec3 to, Vec3& place) {
        place = {to.x, to.z > 0.25f ? 0.25f : 0.1f, to.z};
        return true;
    });
    CHECK(up.phase == StepBalance::Phase::Standing && up.hips.y > 1.05f);
}

void testSteps() {
    std::printf("ragdolls: a pushed character catches itself with steps\n");
    const auto stepping = [](Vec3 push, int ticks) {
        Scenario s;
        s.strength = s.balance = 1.0f;
        s.steps = true;
        s.pushAt = 60, s.push = push;
        return std::pair{s, ticks};
    };
    const auto show = [](const char* what, const std::vector<Sample>& run) {
        for (const int tick : {59, 62, 65, 68, 72, 80, 100, 140}) {
            const Sample& s = at(run, tick);
            std::printf("  %-8s tick %3d: state %u, at (%.2f %.2f %.2f), hips %.2f m, feet (%.2f %.2f %.2f) (%.2f %.2f %.2f), off %.3f m\n", what, s.tick, s.state, s.owner.x, s.owner.y,
                        s.owner.z, s.hips, s.ankles[0].x, s.ankles[0].y, s.ankles[0].z, s.ankles[1].x, s.ankles[1].y, s.ankles[1].z, s.off);
        }
    };
    auto [shove, ticks] = stepping({0, 0, -90}, 150);
    std::vector<Sample> run = play(shove, ticks);
    show("shoved", run);
    bool stepped = false;
    for (const Sample& s : run) stepped = stepped || s.state == static_cast<uint32_t>(RagdollState::Stepping);
    CHECK(at(run, 59).state == 0 && length(at(run, 59).owner - Vec3{3, 0, 0}) < 0.01f);  // the walking clip alone starts nothing
    CHECK(stepped && at(run, 145).state == 0 && at(run, 145).hips > 0.9f);
    for (const Vec3& foot : at(run, 145).ankles) CHECK(length(Vec3{foot.x - at(run, 145).owner.x, 0, foot.z - at(run, 145).owner.z}) < 0.4f);  // stands on them
    CHECK(at(run, 145).owner.z < -0.3f && at(run, 145).owner.z > -3.0f && std::fabs(at(run, 145).owner.y) < 0.03f);

    std::tie(shove, ticks) = stepping({70, 0, 0}, 150);  // sideways
    run = play(shove, ticks);
    show("sideways", run);
    CHECK(at(run, 145).state == 0 && at(run, 145).hips > 0.9f && at(run, 145).owner.x > 3.2f);

    std::tie(shove, ticks) = stepping({0, 0, -300}, 150);  // far too hard
    run = play(shove, ticks);
    show("knocked", run);
    CHECK(at(run, 145).state == static_cast<uint32_t>(RagdollState::Fallen) && at(run, 145).hips < 0.45f);

    std::tie(shove, ticks) = stepping({0, 0, -90}, 150);
    shove.ledge = 0.35f;  // off a roof
    run = play(shove, ticks);
    show("roof", run);
    CHECK(at(run, 145).state == static_cast<uint32_t>(RagdollState::Fallen) && at(run, 145).lowest < -1.0f);

    std::tie(shove, ticks) = stepping({0, 0, -90}, 150);
    shove.wall = 0.6f;
    run = play(shove, ticks);
    show("wall", run);
    CHECK(at(run, 145).state == 0 && at(run, 145).hips > 0.9f && at(run, 145).owner.z > -0.6f && at(run, 145).owner.z < -0.1f);  // stands in front of it
}

void run() {
    testPlan();
    testStepPlan();
    testLimb();
    testSteps();
    testFall();
    testPowered();
    testStill();
}

}  // namespace ragdolls
