// Tests of animation stage 4 (docs/design/animation-stage4.md): bones as they were before a clip, a state or an action
// changed (PlayHistory.h), and fewer poses outside every view (PoseLod.h). Compressed clips sampled in place are in
// Stage3Tests.cpp, next to the compression. Included by AnimationTests.cpp after Stage3Tests.cpp.
#include <array>
#include <map>

#include "me/netcode/NetComponents.h"

namespace stage4 {

using namespace me;
using namespace me::anim;
using stage3::kDeg;

void testPlayHistory() {
    std::printf("stage 4: what played (PlayHistory)\n");
    PlayHistory h;
    std::vector<PlayedLayer> out;
    CHECK(!h.at(0, 60, out));
    auto layer = [](int16_t current, double time, uint16_t starts, int16_t next = -1, float fade = 0.0f) {
        PlayedLayer l;
        l.current.motion = current, l.current.time = time;
        l.next.motion = next;
        l.fade = fade;
        l.starts = starts;
        return std::vector<PlayedLayer>{l};
    };
    for (Tick t = 10; t < 30; ++t) h.record(t, t < 20 ? layer(0, t * 0.1, 0) : layer(1, (t - 20) * 0.1, 1, 0, 0.5f), 16);
    const auto at = [](double tick) { return static_cast<NetTime>(std::llround(tick * 1e6 / 60.0)); };
    CHECK(h.at(at(17), 60, out) && out.size() == 1 && out[0].current.motion == 0 && near(static_cast<float>(out[0].current.time), 1.7f, 1e-3f));
    CHECK(h.at(at(17.5), 60, out) && near(static_cast<float>(out[0].current.time), 1.75f, 1e-3f));  // between two ticks: a mix
    CHECK(h.at(at(19.3), 60, out) && out[0].current.motion == 0);                                    // across a change: the nearer one
    CHECK(h.at(at(19.7), 60, out) && out[0].current.motion == 1 && near(out[0].fade, 0.5f));
    CHECK(h.at(at(3), 60, out) && near(static_cast<float>(out[0].current.time), 1.4f, 1e-3f));  // older than the ring: its oldest (tick 14)
    CHECK(h.at(at(99), 60, out) && near(static_cast<float>(out[0].current.time), 0.9f, 1e-3f));
    h.record(30, std::vector<PlayedLayer>(3), 16);  // another number of layers starts over
    CHECK(h.at(at(17), 60, out) && out.size() == 3);
    h.clear();
    CHECK(h.empty() && !h.at(at(30), 60, out));
}

void testFrustum() {
    std::printf("stage 4: what a view sees\n");
    // at (0, 2, 10), looking along -Z, 60 degrees high, twice as wide
    const PoseFrustum f = PoseFrustum::perspective({0, 2, 10}, Quat{0, 0, 0, 1}, 60 * kDeg, 2.0f);
    CHECK(f.sees({0, 2, 0}, 0.1f));
    CHECK(!f.sees({0, 2, 15}, 1.0f) && f.sees({0, 2, 10.5f}, 1.0f));  // behind it; around it
    const float side = std::tan(30 * kDeg) * 2.0f * 10.0f;              // the picture's edge 10 m ahead
    CHECK(f.sees({side - 0.1f, 2, 0}, 0.0f) && !f.sees({side + 0.1f, 2, 0}, 0.0f) && f.sees({side + 0.5f, 2, 0}, 0.5f));
    const float top = std::tan(30 * kDeg) * 10.0f;
    CHECK(f.sees({0, 2 + top - 0.1f, 0}, 0.0f) && !f.sees({0, 2 + top + 0.1f, 0}, 0.0f) && !f.sees({0, 2 - top - 0.1f, 0}, 0.0f));
    // turned around it sees what was behind it
    CHECK(PoseFrustum::perspective({0, 2, 10}, axisAngle({0, 1, 0}, 180 * kDeg), 60 * kDeg, 2.0f).sees({0, 2, 15}, 0.0f));
    const PoseFrustum o = PoseFrustum::ortho({0, 0, 0}, Quat{0, 0, 0, 1}, 5.0f, 2.0f);
    CHECK(o.sees({9.9f, 4.9f, -300}, 0.0f) && !o.sees({10.1f, 0, -300}, 0.0f) && !o.sees({0, 5.1f, -3}, 0.0f) && !o.sees({0, 0, 3}, 1.0f));
}

// Characters whose clip, state or action changes while the game runs. Their poses are remembered every tick and asked for
// again ten ticks later.
class PastModule final : public IGameModule {
public:
    enum Who { Player, NoHistory, Machine, Action, Tree, kCount };
    static constexpr Tick kBack = 10;
    const char* name() const override { return "stage4-test"; }
    bool registerTypes(ComponentRegistry& components, RpcRegistry&) override {
        registerAnimationComponents(components);
        registerRenderComponents(components);
        registerNetComponents(components);  // (HistoryShape)
        return true;
    }
    class Server final : public IServerListener {
    public:
        Server(MapInstance& s, PastModule& m) : s_(s), m_(m) {}
        void onStart() override {
            World& w = s_.world();
            for (int i = 0; i < kCount; ++i) {
                const EntityId e = w.create();
                m_.who[static_cast<size_t>(i)] = e;
                w.add<Transform>(e)->position = {static_cast<float>(i) * 2.0f, 0, 0};
                w.add<Model>(e)->mesh = layers::kPersonModel;
                if (i != NoHistory) w.add<HistoryShape>(e);
                if (i == Machine || i == Action) w.add<Animator>(e)->controller = m_.controller;
                if (i == Machine) w.add<AnimationParameters>(e)->name0 = nameHash("Attack");
                if (i == Tree) w.add<AnimationParameters>(e)->name0 = nameHash("Speed");
                if (i == Player || i == NoHistory) w.add<AnimationPlayer>(e)->clips = m_.walk;
                if (i == Tree) w.add<AnimationPlayer>(e)->clips = m_.tree;
            }
        }
        void onTick(float dt) override {
            World& w = s_.world();
            auto* system = s_.findSystem<AnimationServerSystem>();
            const Tick now = s_.currentTick();
            ++m_.ticks;
            for (EntityId e : m_.who) w.get<Transform>(e)->position.z += 3.0f * dt;
            std::vector<Mat34> model;
            Transform at;
            for (size_t i = 0; i < kCount; ++i) {
                if (!system->bonePose(m_.who[i], 0, model, at)) continue;
                m_.poses[i][now] = model;
                auto then = m_.poses[i].find(now - kBack);
                if (m_.ticks < 30 || then == m_.poses[i].end()) continue;
                const NetTime time = tickToTime(now - kBack, s_.tickRate());
                CHECK(system->bonePose(m_.who[i], time, model, at));
                const float off = difference(model, then->second);
                // the action started three ticks before the server heard of it: those ticks show it only afterwards
                if (i == Action && now - kBack >= m_.actionStart && now - kBack <= m_.actionStart + 3) {
                    m_.backdated = std::max(m_.backdated, off);
                    continue;
                }
                m_.worst[i] = std::max(m_.worst[i], off);
                // half a tick later: between the poses of both ticks
                if (auto after = m_.poses[i].find(now - kBack + 1); after != m_.poses[i].end()) {
                    CHECK(system->bonePose(m_.who[i], time + 500'000 / static_cast<NetTime>(s_.tickRate()), model, at));
                    const float step = 1.1f * difference(then->second, after->second);  // (blending is not quite linear)
                    if (i != NoHistory && !(i == Action && now - kBack + 1 >= m_.actionStart && now - kBack <= m_.actionStart + 3))
                        m_.between = std::max(m_.between, difference(model, then->second) - step);
                }
            }
            if (m_.ticks == 40) {  // the upper-body layer plays nothing ("Empty"): the arm stays where the walk has it, as clients show it
                const Skeleton s = layers::person();
                std::vector<BoneTransform> rest;
                for (const Bone& b : s.bones) rest.push_back(b.rest);
                std::vector<Mat34> restModel;
                localToModel(s, rest, restModel);
                const auto arm = static_cast<size_t>(s.find("LeftArm"));
                m_.armDown = layers::angleDeg(rotationOf(m_.poses[Machine][now][arm]), rotationOf(restModel[arm]));
            }
            if (m_.ticks == 60 || m_.ticks == 80) {
                for (Who i : {Player, NoHistory}) {
                    auto* p = w.get<AnimationPlayer>(m_.who[i]);
                    p->clips = m_.ticks == 60 ? m_.attack : m_.walk;
                    p->flags = m_.ticks == 60 ? static_cast<uint32_t>(kAnimationOnce) : 0u;
                    p->fade = m_.ticks == 60 ? 0.1f : 0.0f;
                }
                w.get<AnimationParameters>(m_.who[Machine])->value0 += 1.0f;
                w.get<AnimationParameters>(m_.who[Tree])->value0 = m_.ticks == 60 ? 1.0f : 0.3f;
            }
            if (m_.ticks == 60) {
                auto* p = w.add<AnimationPlayer>(m_.who[Action]);
                p->clips = m_.attack;
                p->flags = kAnimationExplicitStart | kAnimationOnce;
                p->fade = 0.1f;
                p->sequence = 1;
                m_.actionStart = p->startTick = now - 3;
                p->endTick = now + 20;
            }
        }

    private:
        static float difference(const std::vector<Mat34>& a, const std::vector<Mat34>& b) {
            float worst = a.size() == b.size() ? 0.0f : 999.0f;
            for (size_t i = 0; i < a.size() && i < b.size(); ++i)
                worst = std::max(worst, layers::angleDeg(rotationOf(a[i]), rotationOf(b[i])));
            return worst;
        }
        MapInstance& s_;
        PastModule& m_;
    };
    std::unique_ptr<IServerListener> createServerListener(MapInstance& s) override {
        s.addSystem(std::make_unique<AnimationServerSystem>(s.world(), &s));
        return std::make_unique<Server>(s, *this);
    }
    std::unique_ptr<IClientListener> createClientListener(ClientHost&, int) override { return std::make_unique<IClientListener>(); }

    AssetId controller = 0, walk = 0, attack = 0, tree = 0;
    std::array<EntityId, kCount> who{};
    std::array<std::map<Tick, std::vector<Mat34>>, kCount> poses;
    std::array<float, kCount> worst{};
    float backdated = 0.0f, between = 0.0f, armDown = 0.0f;
    Tick actionStart = 0;
    int ticks = 0;
};

void testPastPoses() {
    std::printf("stage 4: bones before a clip changed\n");
    layers::LayerProject project;
    CHECK(project.make());
    PastModule module;
    module.controller = project.controller;
    module.walk = project.db.findByPath(project.root / "Assets" / "Walk.clip")->id;
    module.attack = project.db.findByPath(project.root / "Assets" / "Attack.clip")->id;
    BlendTree tree;
    tree.parameterX = "Speed";
    tree.motions = {{module.walk, "", 0.0f}, {module.attack, "", 1.0f}};
    CHECK(writeBlendTree(project.root / "Assets" / "Mix.blendtree", tree));
    project.db.refresh();
    module.tree = project.db.findByPath(project.root / "Assets" / "Mix.blendtree")->id;
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    for (int frame = 0; frame < 60 * 10 && module.ticks < 130; ++frame) session.update(1.0f / 60.0f);
    CHECK(module.ticks >= 130);
    std::printf("  asked for 10 ticks later, degrees off: AnimationPlayer %.3f, animator %.3f, action over it %.3f, blend tree %.3f\n",
                module.worst[PastModule::Player], module.worst[PastModule::Machine], module.worst[PastModule::Action], module.worst[PastModule::Tree]);
    std::printf("  without a recorded history (what plays now, wound back): %.1f; a backdated action moved the past by %.1f; past the next tick by %.3f\n",
                module.worst[PastModule::NoHistory], module.backdated, module.between);
    for (int i : {PastModule::Player, PastModule::Machine, PastModule::Action, PastModule::Tree}) CHECK(module.worst[static_cast<size_t>(i)] < 0.1f);
    CHECK(module.worst[PastModule::NoHistory] > 5.0f);
    CHECK(module.backdated > 5.0f);
    CHECK(module.between < 0.5f);
    CHECK(near(module.armDown, 70.0f, 0.5f));
}

void testOffscreen() {
    std::printf("stage 4: fewer poses outside every view\n");
    layers::LayerProject project;
    CHECK(project.make());
    stage3::BonesModule module;
    module.controller = project.controller;
    PlaySettings ps;
    ps.clientCount = 1;
    PlaySession session(module, ps);
    CHECK(session.start());
    EntityId camera = kInvalidEntity;
    int seen = 0, seenPosed = 0, away = 0, awayPosed = 0, freeFrames = 0, freePosed = 0;
    bool back = false;
    for (int frame = 0; frame < 420; ++frame) {
        World& w = session.client(0).world();
        if (camera == kInvalidEntity && w.registry().idOf(kCameraName) != kInvalidComponent) {
            camera = w.create();
            w.add<Transform>(camera)->position = {3, 1.6f, 12};
            w.add<Camera>(camera);
        }
        // it turns around at 120, back at 241 (between two poses of the 4-frame interval or not), away again at 300
        if (frame == 120 || frame == 300) w.get<Transform>(camera)->rotation = axisAngle({0, 1, 0}, 180 * kDeg);
        if (frame == 241) w.get<Transform>(camera)->rotation = Quat{0, 0, 0, 1};
        AnimationSystem* system = AnimationSystem::forWorld(w);
        if (frame >= 360 && system) {  // the editor's Scene view looks at it
            SkinPoseView v;
            v.position = {3, 1.6f, -12};
            v.rotation = axisAngle({0, 1, 0}, 180 * kDeg);
            v.aspect = 1.5f;
            system->viewed(&v, 1);
        }
        session.update(1.0f / 60.0f);
        system = AnimationSystem::forWorld(session.client(0).world());
        if (!system || module.person == kInvalidEntity || !system->skeleton(module.person)) continue;
        const bool posed = system->posedLastFrame() > 0;
        if (frame > 60 && frame < 120) ++seen, seenPosed += posed;
        if (frame > 130 && frame < 241) ++away, awayPosed += posed;
        if (frame == 241) back = posed;
        if (frame > 360) ++freeFrames, freePosed += posed;
    }
    std::printf("  in view %d of %d frames posed, behind the camera %d of %d, in a free view %d of %d\n", seenPosed, seen, awayPosed, away, freePosed, freeFrames);
    CHECK(seen > 50 && seenPosed == seen);
    CHECK(away > 100 && awayPosed * 3 < away && awayPosed * 5 > away);
    CHECK(back);
    CHECK(freeFrames > 50 && freePosed == freeFrames);
    AnimationSettings s, r;
    s.offscreenInterval = 9, s.offscreenMargin = 12.5f;
    r.read(s.write());
    CHECK(r.offscreenInterval == 9 && near(r.offscreenMargin, 12.5f));
}

void run() {
    testPlayHistory();
    testFrustum();
    testPastPoses();
    testOffscreen();
}

}  // namespace stage4
