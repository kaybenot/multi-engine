// Scenario tests of fast networked interactions (docs/design/realtime-interactions.md). Run: realtime_tests
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "Scenario.h"
#include "../../packages/me.navigation/tests/CrashReport.h"
#include "me/actions/Actions.h"
#include "me/interactions/Interactions.h"
#include "me/projectiles/Projectiles.h"
#include <random>
#include <unordered_map>
#include "me/animation/AnimationComponents.h"
#include "me/core/Hash.h"
#include <nlohmann/json.hpp>
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetGroups.h"
#include "me/netcode/StateHistory.h"
#include "me/physics/PhysicsComponents.h"

using namespace me;
using namespace me::scenario;

namespace {

// ---------------------------------------------------------------- stage 0: the scenario environment

// Every client gets its own network: a message the server sends to everyone arrives after each client's own
// one-way latency; duplication delivers unreliable packets twice.
void testPerClientNetwork() {
    std::printf("per-client network conditions\n");
    ArenaModule game;
    const RpcId ping = fnv1a32("Scenario.Ping");
    game.registerExtra = [&](ComponentRegistry&, RpcRegistry& rpcs) { rpcs.add("Scenario.Ping", RpcDirection::ToClient); };
    double sentAt = -1.0;
    uint32_t sent = 0;
    Scenario* scp = nullptr;
    game.serverTick = [&](MapInstance& s, float) {
        if (sentAt < 0.0 && scp->time() > 1.0) {
            sentAt = scp->time();
            const uint8_t payload[1] = {1};
            s.broadcastRpc(ping, payload, /*reliable*/ true);
        }
        if (scp->time() > 1.5 && scp->time() < 2.5) {  // unreliable, for duplication
            const uint8_t payload[1] = {2};
            s.broadcastRpc(ping, payload, /*reliable*/ false);
            ++sent;
        }
    };
    struct Seen {
        double reliableAt = -1.0;
        uint32_t unreliable = 0;
    };
    std::vector<Seen> seen(3);
    struct Listener final : IClientListener {
        Seen* seen;
        Scenario* sc;
        void onRpc(RpcId, std::span<const uint8_t> payload) override {
            if (payload.size() == 1 && payload[0] == 1 && seen->reliableAt < 0.0) seen->reliableAt = sc->time();
            if (payload.size() == 1 && payload[0] == 2) ++seen->unreliable;
        }
    };
    Scenario sc(game, {.clients = 3, .tickRate = 60, .loadPackages = false});
    scp = &sc;
    sc.setNet(0, {.latencyMs = 10});
    sc.setNet(1, {.latencyMs = 75});
    sc.setNet(2, {.latencyMs = 40, .duplicatePercent = 100});
    SC_CHECK(sc.start());
    for (int i = 0; i < 3; ++i) {
        auto l = std::make_unique<Listener>();
        l->seen = &seen[static_cast<size_t>(i)];
        l->sc = &sc;
        sc.client(i).setListener(std::move(l));
    }
    sc.run(3.0);
    SC_CHECK(sentAt > 0.0);
    const double a0 = (seen[0].reliableAt - sentAt) * 1000.0, a1 = (seen[1].reliableAt - sentAt) * 1000.0;
    std::printf("  arrival: client 0 %.1f ms, client 1 %.1f ms; unreliable x2 duplicated: %u of %u\n", a0, a1, seen[2].unreliable, sent);
    // a frame of 16.7 ms on top of the latency (the client reads its network once a frame)
    SC_CHECK(a0 >= 10.0 - 0.5 && a0 < 10.0 + 17.5);
    SC_CHECK(a1 >= 75.0 - 0.5 && a1 < 75.0 + 17.5);
    SC_CHECK(seen[2].unreliable == 2 * sent);
}

// ---------------------------------------------------------------- stage 1: network time and the input stream

// Three clients at 20, 80 and 150 ms ping with +/-15 ms jitter: each one's network time converges on the server's
// and never goes backwards.
void testClockConvergence() {
    std::printf("clock synchronization (ping 20/80/150 ms, jitter 15 ms)\n");
    ArenaModule game;
    Scenario sc(game, {.clients = 3, .tickRate = 60, .frameJitter = 0.004, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(0.2);
    for (int i = 0; i < 3; ++i) sc.client(i).enableRealtime();
    std::vector<NetTime> last(3, 0);
    bool backwards = false;
    std::vector<double> worst(3, 0.0), sum(3, 0.0), bias(3, 0.0);
    int samples = 0;
    for (int frame = 0; frame < 60 * 8; ++frame) {
        sc.step();
        for (int i = 0; i < 3; ++i) {
            const NetTime now = sc.client(i).netNow();
            if (now < last[static_cast<size_t>(i)]) backwards = true;
            last[static_cast<size_t>(i)] = now;
        }
        if (frame < 60 * 3) continue;  // settling
        const NetTime truth = secondsToNetTime(sc.session().time());  // the server's clock is the process's
        for (int i = 0; i < 3; ++i) {
            const double signedErr = static_cast<double>(sc.client(i).netNow() - truth) * 1e-3;
            const double err = std::abs(signedErr);
            bias[static_cast<size_t>(i)] += signedErr;
            worst[static_cast<size_t>(i)] = std::max(worst[static_cast<size_t>(i)], err);
            sum[static_cast<size_t>(i)] += err;
        }
        ++samples;
    }
    for (int i = 0; i < 3; ++i) {
        const ClockSync& c = sc.client(i).clock();
        std::printf("  client %d: synced %d, rtt %.1f ms (best %.1f, jitter %.1f), error mean %.2f ms (bias %+.2f), worst %.2f ms\n", i,
                    c.synced(), c.rttMs(), c.minRttMs(), c.jitterMs(), sum[static_cast<size_t>(i)] / samples,
                    bias[static_cast<size_t>(i)] / samples, worst[static_cast<size_t>(i)]);
        SC_CHECK(c.synced());
        SC_CHECK(worst[static_cast<size_t>(i)] < 12.0);
        SC_CHECK(sum[static_cast<size_t>(i)] / samples < 6.0);
    }
    SC_CHECK(!backwards);
}

// The input stream under loss, reordering and duplication: every event arrives once, in order, with the time the
// client gave it; the watermark only grows and trails the server's time by about the one-way latency.
void testInputStreamWatermark() {
    std::printf("input stream: watermark with loss 10 %%, reordering 10 %%, duplicates 5 %%\n");
    ArenaModule game;
    struct Got {
        uint32_t value;
        NetTime time;
        uint8_t flags;
    };
    std::vector<Got> got;
    std::vector<NetTime> sentTimes;
    bool recording = false;
    uint32_t counter = 0;
    NetTime lastWatermark = kNoNetTime;
    bool watermarkBackwards = false;
    double lagSum = 0.0;
    int lagSamples = 0;
    game.serverTick = [&](MapInstance& s, float) {
        for (ClientId c : s.clients()) {
            for (const InputEvent& e : s.newInputs(c)) got.push_back({e.u(0), e.time, e.flags});
            if (const InputBuffer* in = s.inputs(c); in && in->started()) {
                if (lastWatermark != kNoNetTime && in->watermark() < lastWatermark) watermarkBackwards = true;
                lastWatermark = in->watermark();
                if (recording) {
                    lagSum += static_cast<double>(s.netNow() - in->watermark()) * 1e-3;
                    ++lagSamples;
                }
            }
        }
    };
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || !recording || !c.clockSynced()) return;
        ++counter;
        if (counter % 3 != 0) return;  // an event every third frame (20 a second)
        const uint32_t v = counter;
        c.recordInput(7, &v, 4);
        sentTimes.push_back(c.netNow());
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 40, .jitterMs = 15, .lossPercent = 10, .duplicatePercent = 5, .reorderPercent = 10});
    SC_CHECK(sc.start());
    sc.run(0.2);
    sc.client(0).enableRealtime();
    sc.run(1.5);
    recording = true;
    sc.run(5.0);
    recording = false;
    sc.run(1.0);
    const InputBuffer* in = sc.instance().inputs(sc.client(0).id());
    SC_CHECK(in != nullptr);
    if (!in) return;
    bool inOrder = true, sameTimes = got.size() == sentTimes.size();
    for (size_t i = 1; i < got.size(); ++i)
        if (got[i].value <= got[i - 1].value) inOrder = false;
    for (size_t i = 0; sameTimes && i < got.size(); ++i)
        if (got[i].time != sentTimes[i] || got[i].flags != 0) sameTimes = false;
    std::printf("  %zu events sent, %zu arrived; duplicates dropped %llu, gaps %llu, clamped %llu; watermark lag %.1f ms\n",
                sentTimes.size(), got.size(), static_cast<unsigned long long>(in->stats().duplicates),
                static_cast<unsigned long long>(in->stats().gaps), static_cast<unsigned long long>(in->stats().clamped),
                lagSamples ? lagSum / lagSamples : 0.0);
    SC_CHECK(got.size() == sentTimes.size());
    SC_CHECK(inOrder);
    SC_CHECK(sameTimes);
    SC_CHECK(in->stats().gaps == 0 && in->stats().clamped == 0);
    SC_CHECK(in->stats().duplicates > 0);  // the redundancy at work
    SC_CHECK(!watermarkBackwards);
    // one-way 40 ms + jitter + a frame or two of sending and ticking; loss repaired by the next packet
    SC_CHECK(lagSamples > 0 && lagSum / lagSamples > 30.0 && lagSum / lagSamples < 90.0);
}

// Times out of the plausible range: a client whose clock runs fast reports inputs from the future (moved back to
// now + tolerance); a client that held its packets back (a lag switch) delivers inputs too old (moved up), and the
// ones it could not repeat any more are a gap.
void testInputTimeLimits() {
    std::printf("input stream: inputs from the future and too old\n");
    ArenaModule game;
    struct Got {
        NetTime time, arrived;
        uint8_t flags;
        ClientId client;
    };
    std::vector<Got> got;
    game.serverTick = [&](MapInstance& s, float) {
        for (ClientId c : s.clients())
            for (const InputEvent& e : s.newInputs(c)) got.push_back({e.time, s.netNow(), e.flags, c});
    };
    bool recording = false;
    game.clientTick = [&](ClientHost& c, int, float) {
        if (!recording) return;
        const uint32_t v = 1;
        c.recordInput(3, &v, 4);  // one per frame: 60 a second
    };
    Scenario sc(game, {.clients = 2, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 30});
    sc.setNet(1, {.latencyMs = 30});
    SC_CHECK(sc.start());
    sc.run(0.2);
    sc.client(0).enableRealtime();
    sc.client(1).enableRealtime();
    sc.run(2.0);
    // client 0's clock runs 30 % fast: the synchronization slews by at most 5 %, so it drifts into the future
    sc.setClockRate(0, 1.3);
    recording = true;
    sc.run(1.5);
    // client 1 holds its packets back for 1.2 s (a lag switch), then lets them go
    sc.setNet(1, {.latencyMs = 30, .lossPercent = 100});
    sc.run(1.2);
    sc.setNet(1, {.latencyMs = 30});
    sc.run(1.0);
    recording = false;
    sc.run(0.5);
    const ServerSettings& settings = sc.instance().settings();
    int future = 0, old = 0, beyond = 0;
    for (const Got& g : got) {
        if (g.time > g.arrived + msToNetTime(settings.inputFutureMs)) ++beyond;
        if (g.time < g.arrived - msToNetTime(settings.maxInputAgeMs)) ++beyond;
        if ((g.flags & kInputEventClamped) && g.client == sc.client(0).id()) ++future;
        if ((g.flags & kInputEventClamped) && g.client == sc.client(1).id()) ++old;
    }
    const InputBuffer* in1 = sc.instance().inputs(sc.client(1).id());
    std::printf("  fast clock: %d inputs moved back from the future; lag switch: %d moved up, gaps %llu (%llu events lost)\n", future, old,
                in1 ? static_cast<unsigned long long>(in1->stats().gaps) : 0ULL, in1 ? static_cast<unsigned long long>(in1->stats().lostEvents) : 0ULL);
    SC_CHECK(beyond == 0);
    SC_CHECK(future > 0);
    SC_CHECK(old > 0);
    SC_CHECK(in1 && in1->stats().gaps > 0);  // 1.2 s of 60 events a second: more than one packet may repeat
}

// ---------------------------------------------------------------- stage 2: prediction of the own entity

struct Counter {
    int32_t value = 0;
    float distance = 0.0f;
};

// The shared rule both sides run for every step: a press on channel 1 adds one (at most 5) and emits an event; the
// entity walks along x at 1 m/s.
template <class ForEachInput, class Emit>
void counterStep(World& w, const PredictionStep& step, ForEachInput&& inputs, Emit&& emit) {
    Counter* c = w.get<Counter>(step.entity);
    Transform* t = w.get<Transform>(step.entity);
    if (!c || !t) return;
    uint32_t ordinal = 0;
    inputs([&](const InputEvent& e) {
        if (e.channel != 1 || c->value >= 5) return;
        ++c->value;
        emit(PredictionKey{step.entity, 7, step.index, ordinal++});
    });
    const float dt = static_cast<float>(step.end - step.start) * 1e-6f;
    c->distance += dt;
    t->position.x += dt;
}

struct CounterGame {
    ArenaModule game;
    int serverEvents = 0;
    int clientEvents = 0;
    std::function<void(MapInstance&)> serverExtra;  // game code of the server outside predicted steps
    std::vector<PredictionStep> steps;

    CounterGame() {
        game.registerExtra = [](ComponentRegistry& r, RpcRegistry&) {
            r.add<Counter>("Test.Counter", {ME_FIELD(Counter, value, Int, Unreliable), ME_FIELD(Counter, distance, Float, Unreliable)});
            r.setPredicted("Test.Counter");
        };
        game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<Counter>(e); };
        game.serverTick = [this](MapInstance& s, float) {
            s.predictionSteps(steps);
            for (const PredictionStep& step : steps) {
                const InputBuffer* in = s.inputs(step.owner);
                counterStep(
                    s.world(), step,
                    [&](auto&& f) {
                        if (in) in->forEachInRange(step.start, step.end - 1, f);
                    },
                    [&](const PredictionKey&) { ++serverEvents; });
                s.predictionStepDone(step);
            }
            if (serverExtra) serverExtra(s);
        };
    }
    // The owner's client runs the same rule (called from its frame, after it recorded this frame's inputs).
    void clientRun(ClientHost& c) {
        c.predictionSteps(steps);
        for (const PredictionStep& step : steps) {
            counterStep(
                c.world(), step, [&](auto&& f) { c.inputStream().forEachInRange(step.start, step.end - 1, f); },
                [&](const PredictionKey& key) {
                    if (c.predictionEvent(key)) ++clientEvents;
                });
            c.predictionStepDone(step);
        }
    }
};

// Predicted state at 150 ms ping: a press shows in the same frame on the owner's client, the server computes the same
// from the same inputs and confirms every step without a correction.
void testPredictedComponent() {
    std::printf("predicted component: immediate response, confirmed at 150 ms ping\n");
    CounterGame g;
    bool pressing = false;
    int frame = 0, presses = 0, immediate = 0;
    g.game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0) return;
        ++frame;
        const EntityId own = g.game.players.count(c.id()) ? g.game.players[c.id()] : kInvalidEntity;
        const Counter* before = own != kInvalidEntity ? c.world().get<Counter>(own) : nullptr;
        const int32_t was = before ? before->value : -1;
        const bool press = pressing && frame % 23 == 0 && presses < 4;
        if (press) {
            const uint32_t v = 1;
            c.recordInput(1, &v, 4);
            ++presses;
        }
        g.clientRun(c);
        if (press) {
            const Counter* after = c.world().get<Counter>(own);
            if (after && after->value == was + 1) ++immediate;
        }
    };
    Scenario sc(g.game, {.clients = 2, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.5);  // connected, clock synchronized (the first confirmation brings the state the server had meanwhile)
    const uint64_t correctionsBefore = sc.client(0).predictionStats().stepCorrections;
    pressing = true;
    sc.run(3.0);
    pressing = false;
    sc.run(1.0);
    ClientHost& c = sc.client(0);
    const EntityId own = g.game.players[c.id()];
    const Counter* cc = c.world().get<Counter>(own);
    const Counter* sc0 = sc.instance().world().get<Counter>(own);
    const auto& st = c.predictionStats();
    std::printf("  presses %d (shown in the same frame: %d); steps run %llu, confirmed %llu, corrections %llu; events client %d server %d\n", presses,
                immediate, static_cast<unsigned long long>(st.stepsRun), static_cast<unsigned long long>(st.stepsConfirmed),
                static_cast<unsigned long long>(st.stepCorrections), g.clientEvents, g.serverEvents);
    SC_CHECK(presses == 4 && immediate == presses);
    SC_CHECK(cc && sc0 && cc->value == 4 && sc0->value == 4);
    // (the walked distance differs by the time the server waits for the inputs: it runs a step once they are all here)
    SC_CHECK(st.stepsConfirmed > 100);
    SC_CHECK(st.stepCorrections == correctionsBefore);
    SC_CHECK(g.clientEvents == 4 && g.serverEvents == 4);
    SC_CHECK(st.eventsRejected == 0);
    // the other client sees the counter replicated (it does not predict it)
    const Counter* other = sc.client(1).world().get<Counter>(own);
    SC_CHECK(other && other->value == 4);
}

// The server's state differs (its game code changed the predicted entity: moved it, filled the counter): the owner
// goes back to the server's state, runs the steps since then again, blends the jump of the position out, and the
// event it predicted (a press the server's state does not allow) is rejected.
void testPredictionCorrection() {
    std::printf("predicted component: correction, blended jump, rejected event\n");
    CounterGame g;
    int frame = 0;
    bool pressAt = false;
    std::vector<float> shown;
    g.game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0) return;
        ++frame;
        if (pressAt) {
            const uint32_t v = 1;
            c.recordInput(1, &v, 4);
            pressAt = false;
        }
        g.clientRun(c);
        const EntityId own = g.game.players.count(c.id()) ? g.game.players[c.id()] : kInvalidEntity;
        Transform t;
        if (own != kInvalidEntity && c.sampleTransform(own, t)) shown.push_back(t.position.x);
    };
    bool fill = false;
    g.serverExtra = [&](MapInstance& s) {
        if (!fill) return;
        fill = false;
        for (auto [client, e] : g.game.players) {
            if (Counter* c = s.world().get<Counter>(e)) c->value = 5;    // full: a press does nothing now
            if (Transform* t = s.world().get<Transform>(e)) t->position.x += 0.4f;  // pushed
        }
    };
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.5);
    fill = true;  // the server fills the counter and pushes the entity...
    sc.run(0.05);
    pressAt = true;  // ...and the player presses before hearing about it (75 ms away)
    const size_t from = shown.size();
    sc.run(1.5);
    ClientHost& c = sc.client(0);
    const auto& st = c.predictionStats();
    float worst = 0.0f;
    for (size_t i = from + 1; i < shown.size(); ++i) worst = std::max(worst, std::abs(shown[i] - shown[i - 1]));
    const EntityId own = g.game.players[c.id()];
    const Counter* cc = c.world().get<Counter>(own);
    const Transform* ct = c.world().get<Transform>(own);
    const Transform* stf = sc.instance().world().get<Transform>(own);
    std::printf("  corrections %llu, replayed steps %llu, events rejected %llu; worst visible step %.3f m (walking 0.017 m a frame, "
                "pushed 0.4 m); position client %.3f server %.3f\n",
                static_cast<unsigned long long>(st.stepCorrections), static_cast<unsigned long long>(st.stepsReplayed),
                static_cast<unsigned long long>(st.eventsRejected), worst, ct ? ct->position.x : 0.0f, stf ? stf->position.x : 0.0f);
    SC_CHECK(st.stepCorrections >= 1);
    SC_CHECK(st.stepsReplayed > 0);
    SC_CHECK(st.eventsRejected == 1);
    SC_CHECK(g.clientEvents == 1 && g.serverEvents == 0);
    SC_CHECK(cc && cc->value == 5);
    // the server runs a step once its inputs are all here (~100 ms later at this ping): it is that far behind (1 m/s)
    SC_CHECK(ct && stf && ct->position.x - stf->position.x > 0.0f && ct->position.x - stf->position.x < 0.2f);
    SC_CHECK(worst < 0.1f);  // the 0.4 m jump was blended out, not shown at once
}

// Movement of the own character (CharacterController) at 150 ms ping with jitter and loss: it moves in the first
// frames of input, long before the server hears of it; a push by the server is corrected without a visible jump.
void testCharacterAt150() {
    std::printf("character movement at 150 ms ping\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{3.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    game.serverStart = [](MapInstance& s) {
        World& w = s.world();
        const EntityId ground = w.create();
        w.add<Transform>(ground)->position = {0, -1, 0};
        Collider* col = w.add<Collider>(ground);
        *col = Collider{};
        col->size = {200, 1, 200};
        col->center = {0, 0.5f, 0};
        w.add<AlwaysRelevant>(ground);
    };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { *s.world().add<CharacterController>(e) = CharacterController{}; };
    std::vector<float> shown;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || c.predictedEntity() == kInvalidEntity) return;
        Transform t;
        if (c.sampleTransform(c.predictedEntity(), t)) shown.push_back(t.position.z);
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(1.5);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    SC_CHECK(own != kInvalidEntity);
    if (own == kInvalidEntity) return;
    World& sw = sc.instance().world();
    const Vec3 start = client.world().get<Transform>(own)->position;
    std::printf("  corrections after landing: %llu\n", static_cast<unsigned long long>(client.predictionStats().corrections));
    client.setMoveIntent(1, 0, false);
    sc.run(0.05);
    const float clientMoved = client.world().get<Transform>(own)->position.x - start.x;
    const float serverMoved = sw.get<Transform>(own)->position.x - start.x;
    sc.run(1.0);
    client.setMoveIntent(0, 0, false);
    sc.run(1.0);
    // the server pushes the character 0.5 m: corrected, blended
    const uint64_t correctionsBeforePush = client.predictionStats().corrections;
    std::printf("  corrections before the push: %llu\n", static_cast<unsigned long long>(correctionsBeforePush));
    const size_t from = shown.size();
    sw.get<Transform>(own)->position.z += 0.5f;
    sc.run(1.0);
    float worst = 0.0f;
    for (size_t i = from + 1; i < shown.size(); ++i) worst = std::max(worst, std::abs(shown[i] - shown[i - 1]));
    const float diff = std::sqrt(distanceSq(client.world().get<Transform>(own)->position, sw.get<Transform>(own)->position));
    std::printf("  after 50 ms: client moved %.2f m, server %.2f m; pushed 0.5 m: worst visible step %.3f m, difference %.3f m, corrections %llu\n",
                clientMoved, serverMoved, worst, diff, static_cast<unsigned long long>(client.predictionStats().corrections));
    SC_CHECK(clientMoved > 0.15f);
    SC_CHECK(std::abs(serverMoved) < 0.01f);
    SC_CHECK(diff < 0.05f);
    SC_CHECK(correctionsBeforePush == 0);  // jitter, loss and reordering alone never make the prediction wrong
    SC_CHECK(client.predictionStats().corrections >= 1);
    SC_CHECK(worst < 0.2f);  // blended over several frames, not 0.5 m at once
}

// ---------------------------------------------------------------- stage 3: timed actions

constexpr uint64_t kSlash = 0x5A5A000000000001ull;  // test actions (no files: ActionLibrary::add)
constexpr uint64_t kBlock = 0x5A5A000000000002ull;

void addTestActions() {
    using namespace me::actions;
    ActionLibrary::instance().setTags({"window_a", "cancel", "block"});
    ActionDef slash, block;
    std::string error;
    parseActionJson(nlohmann::json::parse(R"({
        "length": 0.6,
        "tracks": [ {"tag": "window_a", "ranges": [[0.20, 0.35]]}, {"tag": "cancel", "ranges": [[0.45, 0.6]]} ],
        "events": [ {"time": 0.25, "name": "hit", "server": true}, {"time": 0.05, "name": "whoosh"} ],
        "rootMotion": {"source": "manual", "keys": [[0, 0,0,0, 0], [0.6, 0,0,1.2, 0]]},
        "volumes": [ {"name": "blade", "radius": 0.1, "samples": [[0, 0,1,0.2, 0,1,1.0], [0.3, 0.5,1,0.2, 0.8,1,0.8], [0.6, 1,1,0, 1.4,1,0]]} ]
    })"), slash, &error);
    parseActionJson(nlohmann::json::parse(R"({ "length": 0.4, "tracks": [ {"tag": "block", "ranges": [[0.0, 0.15]]} ] })"), block, &error);
    ActionLibrary::instance().add(kSlash, slash);
    ActionLibrary::instance().add(kBlock, block);
}

ProjectSettings actionsProject() {
    ProjectSettings p;
    p.packages.enabled["me.actions"] = true;
    me::actions::ActionsSettings a;
    a.tags = {"window_a", "cancel", "block"};
    p.set(a);
    return p;
}

// The evaluation: ranges (begin inclusive, end exclusive), root motion, sweeps, the compiled file the same.
void testActionEvaluation() {
    std::printf("actions: evaluation and the compiled file\n");
    using namespace me::actions;
    addTestActions();
    auto def = ActionLibrary::instance().get(kSlash);
    SC_CHECK(def != nullptr);
    if (!def) return;
    const int window = ActionLibrary::instance().tagIndex("window_a");
    SC_CHECK(window == 0);
    SC_CHECK(!def->inWindow(window, 199'999) && def->inWindow(window, 200'000) && def->inWindow(window, 349'999) && !def->inWindow(window, 350'000));
    SC_CHECK(!def->inWindow(window, -1) && !def->inWindow(window, 600'000));
    Vec3 d;
    float yaw;
    def->rootMotionDelta(0, 300'000, d, yaw);
    SC_CHECK(std::abs(d.z - 0.6f) < 1e-5f);
    std::vector<Capsule> caps;
    SC_CHECK(def->sweep(fnv1a32("blade"), 100'000, 400'000, caps));
    SC_CHECK(caps.size() == 3);  // the two ends and the sample at 0.3 s
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_realtime_test.action";
    std::string error;
    SC_CHECK(writeActionFile(file, *def, &error));
    ActionDef back;
    SC_CHECK(readActionFile(file, back, &error));
    back.resolveTags(ActionLibrary::instance().tags());
    bool same = back.length == def->length && back.tracks.size() == def->tracks.size() && back.events.size() == def->events.size();
    for (NetTime p = 0; same && p <= def->length; p += 1000) same = back.inWindow(window, p) == def->inWindow(window, p);
    SC_CHECK(same);
    // the clip's body mask survives the compiled file and becomes the player's mask bits
    ActionDef masked = *def;
    masked.clip = 0x1234;
    masked.clipMask = "upperBody";
    SC_CHECK(writeActionFile(file, masked, &error));
    ActionDef maskedBack;
    SC_CHECK(readActionFile(file, maskedBack, &error) && maskedBack.clipMask == "upperBody");
    SC_CHECK(me::animationMaskIndex("upperBody") == 1 && me::animationMaskIndex("arms") == 4 && me::animationMaskIndex("") == 0 &&
             me::animationMaskIndex("tail") == 0);
    std::filesystem::remove(file);
}

// An action's aim: the start's aim (pitch, yaw) turns a chain's joints and the volumes they carry (sweep: the server's
// hits), clamped and blended in / out; it travels with the start (predicted, confirmed) and every client writes the
// angles it shows into AnimationAim (package me.animation turns the pose by them the same way).
void testActionAim() {
    std::printf("actions: aim turns the chain's volumes, travels with the start, poses on every client\n");
    using namespace me::actions;
    addTestActions();
    ActionDef def;
    std::string error;
    SC_CHECK(parseActionJson(nlohmann::json::parse(R"({
        "length": 0.6,
        "volumes": [ {"name": "blade", "radius": 0.08, "samples": [[0, 0.3,1.3,-0.2, 0.3,1.3,-1.2], [0.6, 0.3,1.3,-0.2, 0.3,1.3,-1.2]]} ],
        "aim": { "chain": ["Spine", "Chest"], "weights": [0.4, 0.6], "pitch": [-0.6, 0.2], "yaw": [-0.3, 0.3], "range": [0.1, 0.5], "blend": 0.05 }
    })"), def, &error));
    SC_CHECK(def.aim.enabled && def.aim.bones() == 2 && std::abs(def.aim.weights[1] - 0.6f) < 1e-6f && def.aim.pitchMin == -0.6f &&
             def.aim.range.begin == 100'000 && def.aim.range.end == 500'000 && def.aim.blend == 50'000);
    // baked joints (the editor bakes them from the clip): the spine at 1.0 m, the chest at 1.2 m
    for (NetTime t = 0; t <= def.length; t += 100'000) {
        AimSample a;
        a.time = t;
        a.joints[0] = {0, 1.0f, 0};
        a.joints[1] = {0, 1.2f, 0};
        def.aim.samples.push_back(a);
    }
    // JSON and the compiled file keep it
    ActionDef again;
    SC_CHECK(parseActionJson(actionToJson(def), again) && again.aim.enabled && again.aim.chain == def.aim.chain && again.aim.yawMax == 0.3f);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_realtime_aim.action";
    ActionDef back;
    SC_CHECK(writeActionFile(file, def, &error) && readActionFile(file, back, &error));
    SC_CHECK(back.aim.enabled && back.aim.samples.size() == def.aim.samples.size() && back.aim.blend == def.aim.blend &&
             std::abs(back.aim.samples[2].joints[1].y - 1.2f) < 1e-6f);
    std::filesystem::remove(file);
    // packing, blending, clamping
    float pitch = 0.0f, yaw = 0.0f;
    unpackAim(packAim(-0.3512f, 0.1f), pitch, yaw);
    SC_CHECK(std::abs(pitch + 0.3512f) < 1e-4f && std::abs(yaw - 0.1f) < 1e-4f);
    SC_CHECK(def.aim.weightAt(50'000) == 0.0f && def.aim.weightAt(300'000) == 1.0f && std::abs(def.aim.weightAt(125'000) - 0.5f) < 1e-4f &&
             def.aim.weightAt(500'001) == 0.0f);
    def.aim.anglesAt(packAim(-2.0f, 0.0f), 300'000, pitch, yaw);
    SC_CHECK(pitch == -0.6f && yaw == 0.0f);
    // the sweep: the blade turns about the spine, then (moved with it) about the chest, by the weights' shares
    const uint32_t aim = packAim(-0.5f, 0.2f);
    std::vector<Capsule> plain, turned;
    SC_CHECK(def.sweep(fnv1a32("blade"), 300'000, 300'000, plain) && def.sweep(fnv1a32("blade"), 300'000, 300'000, turned, aim));
    unpackAim(aim, pitch, yaw);
    Vec3 joints[2] = {{0, 1.0f, 0}, {0, 1.2f, 0}};
    Vec3 tip = plain[0].b;
    for (int i = 0; i < 2; ++i) {
        const Quat r = slerp(Quat{}, quatFromYawPitchRoll(yaw, pitch), def.aim.weights[i]);
        tip = joints[i] + rotate(r, tip - joints[i]);
        if (i == 0) joints[1] = joints[0] + rotate(r, joints[1] - joints[0]);
    }
    SC_CHECK(turned.size() == 1 && std::sqrt(distanceSq(turned[0].b, tip)) < 1e-5f);
    SC_CHECK(turned[0].b.y < plain[0].b.y - 0.2f);  // aimed down: the tip lower
    std::vector<Capsule> outside, none;
    def.sweep(fnv1a32("blade"), 50'000, 50'000, outside, aim);
    def.sweep(fnv1a32("blade"), 300'000, 300'000, none, 0);
    SC_CHECK(std::sqrt(distanceSq(outside[0].b, plain[0].b)) < 1e-6f && std::sqrt(distanceSq(none[0].b, plain[0].b)) < 1e-6f);

    // over the network: the owner predicts the start with its aim, the server starts it from the input with the same
    constexpr uint64_t kAimed = 0x5A5A000000000009ull;
    ActionLibrary::instance().add(kAimed, def);
    ArenaModule game;
    game.serverTick = [&](MapInstance& srv, float) {
        auto* actions = ActionsServerSystem::of(srv);
        for (ClientId c : srv.clients())
            for (const InputEvent& e : srv.newInputs(c)) {
                if (e.channel != 4) continue;
                const uint32_t a = e.u(0);
                actions->start(game.players[c], kAimed, e.time, 0, 0, a);
            }
    };
    bool press = false;
    NetTime predicted = kNoNetTime;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || !press) return;
        press = false;
        c.recordInput(4, &aim, 4);
        predicted = ActionsClientSystem::of(c)->predictStart(game.players[c.id()], kAimed, c.netNow(), 0, 0, aim);
    };
    Scenario sc(game, {.clients = 2, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 10});
    SC_CHECK(sc.start());
    sc.run(2.0);
    const ComponentId aimId = sc.client(0).world().registry().idOf("MultiEngine.AnimationAim");
    SC_CHECK(aimId != kInvalidComponent);
    press = true;
    const EntityId hero = game.players[sc.client(0).id()];
    // the owner: aimed at once (its view time is now), the strongest in the middle of the range
    float ownPitch = 0.0f, otherPitch = 0.0f;
    for (int frame = 0; frame < 60; ++frame) {
        sc.run(1.0 / 60.0);
        if (aimId == kInvalidComponent) break;
        if (const auto* a = static_cast<const AnimationAim*>(sc.client(0).world().get(aimId, hero))) ownPitch = std::min(ownPitch, a->pitch);
        if (const auto* a = static_cast<const AnimationAim*>(sc.client(1).world().get(aimId, hero))) otherPitch = std::min(otherPitch, a->pitch);
    }
    std::printf("  strongest pitch shown: owner %.3f, other client %.3f (aim -0.5)\n", ownPitch, otherPitch);
    SC_CHECK(std::abs(ownPitch + 0.5f) < 2e-3f && std::abs(otherPitch + 0.5f) < 2e-3f);
    auto* server = ActionsServerSystem::of(sc.instance());
    const ActionRecord* run = server->timeline().startedBy(hero, predicted);
    SC_CHECK(run && run->start == predicted && run->aim == aim);
    const ActionRecord* seen = ActionsClientSystem::of(sc.client(1))->timeline().startedBy(hero, predicted);
    SC_CHECK(seen && seen->aim == aim);
    SC_CHECK(ActionsClientSystem::of(sc.client(0))->stats().confirmed == 1);
    // after the range: the pose is not turned any more
    sc.run(0.5);
    if (aimId != kInvalidComponent)
        if (const auto* a = static_cast<const AnimationAim*>(sc.client(1).world().get(aimId, hero))) SC_CHECK(a->pitch == 0.0f && a->yaw == 0.0f);
}

// One reliable change per start, nothing while it runs; every client knows the same run (start, end) and answers
// IsInWindow the same as the server for the same times; a late joiner gets the run that is going on.
void testActionReplication() {
    std::printf("actions: replicated as one change, the same answers everywhere, late join\n");
    addTestActions();
    ArenaModule game;
    Scenario sc(game, {.clients = 3, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    auto* server = me::actions::ActionsServerSystem::of(sc.instance());
    SC_CHECK(server != nullptr);
    if (!server) return;
    const EntityId hero = game.players[sc.client(0).id()];
    const uint64_t before = sc.instance().stats().reliableBytes;
    const NetTime started = server->start(hero, kSlash);
    SC_CHECK(started != kNoNetTime);
    sc.run(0.05);
    const uint64_t afterStart = sc.instance().stats().reliableBytes;
    sc.run(1.0);
    const uint64_t afterRun = sc.instance().stats().reliableBytes;
    std::printf("  reliable bytes: start %llu, during 1 s of the action %llu\n", static_cast<unsigned long long>(afterStart - before),
                static_cast<unsigned long long>(afterRun - afterStart));
    SC_CHECK(afterRun == afterStart);  // nothing per tick
    const int window = me::actions::ActionLibrary::instance().tagIndex("window_a");
    int mismatches = 0;
    for (int i = 0; i < 3; ++i) {
        auto* client = me::actions::ActionsClientSystem::of(sc.client(i));
        SC_CHECK(client != nullptr);
        if (!client) return;
        const auto* run = client->timeline().startedBy(hero, started + 1);
        SC_CHECK(run && run->start == started);
        for (NetTime t = started - 10'000; t < started + 700'000; t += 997)
            if (me::actions::isInWindow(client->timeline(), hero, window, t) != me::actions::isInWindow(server->timeline(), hero, window, t)) ++mismatches;
    }
    SC_CHECK(mismatches == 0);
    // a long action (the slash again, interrupted later): a player joining meanwhile gets it
    const NetTime second = server->start(hero, kSlash);
    sc.run(0.1);
    const int late = sc.session().addClient();
    sc.run(1.0);
    auto* lateSystem = me::actions::ActionsClientSystem::of(sc.client(late));
    const auto* lateRun = lateSystem ? lateSystem->timeline().startedBy(hero, second + 1) : nullptr;
    SC_CHECK(lateRun && lateRun->start == second);
}

// The owner starts an action at the time of its input (predicted, at once); the server starts it from that input:
// the same start, confirmed. One the server does not allow is rejected after a round trip.
void testPredictedActionStart() {
    std::printf("actions: predicted start at 150 ms ping, confirmed and rejected\n");
    addTestActions();
    ArenaModule game;
    bool busy = false;
    int serverStarts = 0;
    game.serverTick = [&](MapInstance& s, float) {
        auto* actions = me::actions::ActionsServerSystem::of(s);
        for (ClientId c : s.clients())
            for (const InputEvent& e : s.newInputs(c)) {
                if (e.channel != 4 || busy) continue;
                actions->start(game.players[c], kBlock, e.time);
                ++serverStarts;
            }
    };
    bool press = false;
    NetTime predicted = kNoNetTime;
    bool startedAtOnce = false;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || !press) return;
        press = false;
        const uint32_t v = 1;
        c.recordInput(4, &v, 4);
        const EntityId own = game.players[c.id()];
        auto* actions = me::actions::ActionsClientSystem::of(c);
        predicted = actions->predictStart(own, kBlock, c.netNow());
        // the block window is open in this very frame on the owner's screen
        startedAtOnce = me::actions::isInWindow(actions->timeline(), own, me::actions::ActionLibrary::instance().tagIndex("block"), c.viewTime(own));
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    press = true;
    sc.run(1.0);
    auto* actions = me::actions::ActionsClientSystem::of(sc.client(0));
    auto* server = me::actions::ActionsServerSystem::of(sc.instance());
    const EntityId own = game.players[sc.client(0).id()];
    const auto* serverRun = server->timeline().startedBy(own, predicted);
    SC_CHECK(startedAtOnce);
    SC_CHECK(serverRun && serverRun->start == predicted);  // the server started it at the input's time
    SC_CHECK(actions->stats().confirmed == 1 && actions->stats().corrected == 0);
    busy = true;  // the next one the server does not allow
    press = true;
    sc.run(1.0);
    std::printf("  predicted %llu, confirmed %llu, corrected %llu, rejected %llu (server starts %d)\n",
                static_cast<unsigned long long>(actions->stats().predicted), static_cast<unsigned long long>(actions->stats().confirmed),
                static_cast<unsigned long long>(actions->stats().corrected), static_cast<unsigned long long>(actions->stats().rejected), serverStarts);
    SC_CHECK(actions->stats().rejected == 1);
    SC_CHECK(serverStarts == 1);
}

// The owner interrupts a run the server confirmed long ago (walking out of a recovery): cut at once on its screen;
// the server, getting the input a ping later when the run has ended in its now already, cuts it back at the input's
// time, and the client then has the server's end.
void testPredictedInterruptAfterConfirm() {
    std::printf("actions: the owner interrupts a confirmed run, the server back-dates it at 150 ms ping\n");
    addTestActions();
    ArenaModule game;
    game.serverTick = [&](MapInstance& s, float) {
        auto* actions = me::actions::ActionsServerSystem::of(s);
        for (ClientId c : s.clients())
            for (const InputEvent& e : s.newInputs(c)) {
                if (e.channel == 4) actions->start(game.players[c], kSlash, e.time);
                if (e.channel == 5) actions->interrupt(game.players[c], 3, e.time);
            }
    };
    int step = 0;  // 1: start, 2: interrupt
    NetTime started = kNoNetTime, cutAt = kNoNetTime;
    bool cutAtOnce = false;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || step == 0) return;
        const EntityId own = game.players[c.id()];
        auto* actions = me::actions::ActionsClientSystem::of(c);
        const uint32_t v = 1;
        if (step == 1) {
            c.recordInput(4, &v, 4);
            started = actions->predictStart(own, kSlash, c.netNow());
        } else {
            c.recordInput(5, &v, 4);
            cutAt = c.netNow();
            actions->predictInterrupt(own, 3, cutAt);
            cutAtOnce = actions->timeline().at(own, cutAt + 1) == nullptr;
        }
        step = 0;
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15});
    SC_CHECK(sc.start());
    sc.run(2.0);
    step = 1;
    sc.run(0.5);  // confirmed by now (0.15 s round trip); the slash is 0.6 s long
    step = 2;
    sc.run(0.6);
    auto* actions = me::actions::ActionsClientSystem::of(sc.client(0));
    auto* server = me::actions::ActionsServerSystem::of(sc.instance());
    const EntityId own = game.players[sc.client(0).id()];
    const auto* serverRun = server->timeline().startedBy(own, started + 1);
    const auto* clientRun = actions->timeline().startedBy(own, started + 1);
    std::printf("  cut at %.3f s of the run: at once on the owner %d, server end %.3f s, client end %.3f s\n",
                netTimeToSeconds(cutAt - started), cutAtOnce ? 1 : 0,
                serverRun ? netTimeToSeconds(serverRun->end - started) : -1.0, clientRun ? netTimeToSeconds(clientRun->end - started) : -1.0);
    SC_CHECK(cutAtOnce);
    SC_CHECK(serverRun && serverRun->start == started && serverRun->end == cutAt && serverRun->interrupted == 3);
    SC_CHECK(clientRun && clientRun->end == cutAt && clientRun->interrupted == 3);
}

// The action's clip starts with the action (its time from the action's start on every machine, a start that came
// late enters at the right phase), and the action's events go out once: the server its gameplay events, every
// client all of them.
void testActionClipAndEvents() {
    std::printf("actions: the clip from the action's start, events once\n");
    using namespace me::actions;
    addTestActions();
    ActionDef withClip = *ActionLibrary::instance().get(kSlash);
    withClip.clip = 0x1234;
    withClip.clipName = "Attack";
    withClip.clipSpeed = 1.5f;
    ActionEventDef early = withClip.events.front();  // its moment is behind already when the late start arrives
    early.name = "early";
    early.nameHash = 0;
    early.time = 40 * kNetMillisecond;
    early.server = true;
    withClip.events.insert(withClip.events.begin(), early);
    constexpr uint64_t kClipped = 0x5A5A000000000003ull;
    ActionLibrary::instance().add(kClipped, withClip);
    ArenaModule game;
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        const ComponentId player = s.world().registry().idOf("MultiEngine.AnimationPlayer");
        if (player != kInvalidComponent) s.world().add(player, e);
    };
    Scenario sc(game, {.clients = 2, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 10});
    sc.setNet(1, {.latencyMs = 75, .jitterMs = 15});
    SC_CHECK(sc.start());
    sc.run(2.0);
    const ComponentId playerId = sc.instance().world().registry().idOf("MultiEngine.AnimationPlayer");
    SC_CHECK(playerId != kInvalidComponent);
    if (playerId == kInvalidComponent) return;
    // events: count them in every world
    struct Count {
        int hit = 0, whoosh = 0, early = 0;
    };
    Count server, clients[2];
    auto subscribe = [](World& w, Count& c) {
        const int32_t type = w.events().find(kActionEventName);
        if (type < 0) return;
        w.events().subscribe(static_cast<uint32_t>(type), [&c](const void* data) {
            const auto* ev = static_cast<const ActionEvent*>(data);
            if (std::strcmp(ev->name, "hit") == 0) ++c.hit;
            if (std::strcmp(ev->name, "whoosh") == 0) ++c.whoosh;
            if (std::strcmp(ev->name, "early") == 0) ++c.early;
        }, "test");
    };
    subscribe(sc.instance().world(), server);
    for (int i = 0; i < 2; ++i) subscribe(sc.client(i).world(), clients[i]);
    auto* actions = ActionsServerSystem::of(sc.instance());
    const EntityId hero = game.players[sc.client(0).id()];
    // started 120 ms in the past (an input that arrived late): the clip is already 120 ms * 1.5 in
    const NetTime start = actions->start(hero, kClipped, sc.instance().netNow() - 120 * kNetMillisecond);
    sc.run(1.5);
    const uint32_t rate = sc.instance().tickRate();
    auto clipTimeAt = [&](const AnimationPlayer& p, Tick t) { return p.startTime + static_cast<double>(t - p.startTick) / rate * p.speed; };
    const auto* sp = static_cast<const AnimationPlayer*>(sc.instance().world().get(playerId, hero));
    SC_CHECK(sp && (sp->flags & kAnimationExplicitStart) && std::string(sp->clip) == "Attack");
    if (sp) {
        const Tick t = sp->startTick + 10;
        const double expected = netTimeToSeconds(tickToTime(t, rate) - start) * 1.5;
        SC_CHECK(std::abs(clipTimeAt(*sp, t) - expected) < 1e-4);
        for (int i = 0; i < 2; ++i) {
            const auto* cp = static_cast<const AnimationPlayer*>(sc.client(i).world().get(playerId, hero));
            SC_CHECK(cp && cp->startTick == sp->startTick && cp->startTime == sp->startTime);
        }
    }
    std::printf("  events: server hit %d whoosh %d; client 0 hit %d whoosh %d; client 1 hit %d whoosh %d\n", server.hit, server.whoosh, clients[0].hit,
                clients[0].whoosh, clients[1].hit, clients[1].whoosh);
    SC_CHECK(server.early == 1);
    SC_CHECK(server.hit == 1 && server.whoosh == 0);  // the server: gameplay events only
    // the owner shows its entity now: the start arrived late, a short way back is still played (150 ms)
    SC_CHECK(clients[0].hit == 1 && clients[0].whoosh == 1);
    // the other client shows it behind: everything at its moment
    SC_CHECK(clients[1].hit == 1 && clients[1].whoosh == 1);
}

// The server starts another action (a death) just before the owner's predicted one reaches it, and never starts the
// prediction: the owner drops it as soon as it sees the server's newer run (not after the timeout) and shows the
// server's clip, although the AnimationPlayer the server replicated came before its own prediction overwrote it (E25).
void testRejectedPredictionReplaysServerClip() {
    std::printf("actions: a rejected prediction gives the clip back to the server's run at 150 ms ping\n");
    using namespace me::actions;
    addTestActions();
    ActionDef attack = *ActionLibrary::instance().get(kSlash);
    attack.clip = 0x1234;
    attack.clipName = "Attack";
    ActionDef death = *ActionLibrary::instance().get(kSlash);
    death.clip = 0x1235;
    death.clipName = "Death";
    death.length = 3 * kNetSecond;
    constexpr uint64_t kAttackClip = 0x5A5A000000000004ull, kDeathClip = 0x5A5A000000000005ull;
    ActionLibrary::instance().add(kAttackClip, attack);
    ActionLibrary::instance().add(kDeathClip, death);
    ArenaModule game;
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        const ComponentId player = s.world().registry().idOf("MultiEngine.AnimationPlayer");
        if (player != kInvalidComponent) s.world().add(player, e);
    };
    bool press = false;
    NetTime predictedAt = kNoNetTime;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || !press) return;
        press = false;
        predictedAt = c.netNow();
        ActionsClientSystem::of(c)->predictStart(game.players[c.id()], kAttackClip, predictedAt);
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75});
    SC_CHECK(sc.start());
    sc.run(2.0);
    const ComponentId playerId = sc.instance().world().registry().idOf("MultiEngine.AnimationPlayer");
    SC_CHECK(playerId != kInvalidComponent);
    if (playerId == kInvalidComponent) return;
    const EntityId own = game.players[sc.client(0).id()];
    // the server's death is on its way to the owner (75 ms) when the owner predicts its attack (the server never
    // starts it: dead)
    ActionsServerSystem::of(sc.instance())->start(own, kDeathClip, sc.instance().netNow());
    sc.run(0.02);
    press = true;
    sc.run(0.02);
    auto* actions = ActionsClientSystem::of(sc.client(0));
    const auto* during = static_cast<const AnimationPlayer*>(sc.client(0).world().get(playerId, own));
    SC_CHECK(during && std::string(during->clip) == "Attack");  // the prediction shows at once
    sc.run(0.2);  // well before the timeout (1.5 round trips + 0.15 s)
    const auto* after = static_cast<const AnimationPlayer*>(sc.client(0).world().get(playerId, own));
    const auto* run = actions->timeline().at(own, sc.client(0).netNow());
    std::printf("  rejected %llu, clip '%s', run %s\n", static_cast<unsigned long long>(actions->stats().rejected), after ? after->clip : "-",
                run && run->action == kDeathClip ? "death" : "other");
    SC_CHECK(actions->stats().rejected == 1);
    SC_CHECK(after && std::string(after->clip) == "Death");
    SC_CHECK(run && run->action == kDeathClip);
}

// ---------------------------------------------------------------- actions drive the character controller (E27)

// Test actions whose root motion moves the CharacterController (rootMotion.drive): a dash of 3 m in 0.28 s to the
// direction in the param, a launch (an impulse of 7 m/s up), a knockback of 1.5 m backwards over 0.5 s.
constexpr uint64_t kDriveIds = 0x5A5A000000000000ull;
constexpr uint64_t kDash = kDriveIds | 0xD1;
constexpr uint64_t kLaunch = kDriveIds | 0xD2;
constexpr uint64_t kKnockback = kDriveIds | 0xD3;
constexpr float kLaunchPeak = 49.0f / (2.0f * 9.81f);  // v^2 / 2g
constexpr float kHalfPi = 1.5707963f;

void addDriveActions() {
    using namespace me::actions;
    addTestActions();  // the tags
    auto add = [](uint64_t id, const char* text) {
        ActionDef def;
        std::string error;
        SC_CHECK(parseActionJson(nlohmann::json::parse(text), def, &error));
        ActionLibrary::instance().add(id, def);
    };
    add(kDash, R"({"length": 0.4, "rootMotion": {"source": "manual", "keys": [[0, 0,0,0, 0], [0.28, 0,0,-3, 0], [0.4, 0,0,-3, 0]],
                   "drive": {"mode": "controller", "range": [0, 0.28], "horizontal": "curve", "direction": "param", "control": 0}}})");
    add(kLaunch, R"({"length": 0.8, "rootMotion": {"source": "none",
                     "drive": {"horizontal": "none", "direction": "facing", "impulses": [{"time": 0, "velocity": [0, 7, 0], "set": true}]}}})");
    add(kKnockback, R"({"length": 0.5, "rootMotion": {"source": "manual", "keys": [[0, 0,0,0, 0], [0.5, 0,0,1.5, 0]],
                        "drive": {"direction": "start"}}})");
}

// A floor, a CharacterController per player; the owner presses (records an input with the action and its param, and
// predicts the start at its time), the server starts it from that input at the input's time (unless it refuses).
struct DriveGame {
    ArenaModule game;
    uint64_t pressAction = 0;
    uint32_t pressParam = 0;
    bool press = false;
    bool refuse = false;    // the server does not start what the input asks for
    int serverStarts = 0;
    DriveGame() {
        game.serverStart = [](MapInstance& s) {
            World& w = s.world();
            const EntityId ground = w.create();
            w.add<Transform>(ground)->position = {0, -1, 0};
            Collider* col = w.add<Collider>(ground);
            *col = Collider{};
            col->size = {400, 1, 400};
            col->center = {0, 0.5f, 0};
            w.add<AlwaysRelevant>(ground);
        };
        game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { *s.world().add<CharacterController>(e) = CharacterController{}; };
        game.clientTick = [this](ClientHost& c, int index, float) {
            if (index != 0 || !press || c.predictedEntity() == kInvalidEntity) return;
            press = false;
            const uint32_t data[2] = {static_cast<uint32_t>(pressAction & 0xFFFFFFFFu), pressParam};
            c.recordInput(4, data, 8);
            me::actions::ActionsClientSystem::of(c)->predictStart(c.predictedEntity(), pressAction, c.netNow(), 0, pressParam);
        };
        game.serverTick = [this](MapInstance& s, float) {
            auto* actions = me::actions::ActionsServerSystem::of(s);
            for (ClientId c : s.clients())
                for (const InputEvent& e : s.newInputs(c)) {
                    if (e.channel != 4 || refuse) continue;
                    actions->start(game.players[c], kDriveIds | e.u(0), e.time, 0, e.u(1));
                    ++serverStarts;
                }
        };
    }
};

// The drive as a pure function: the source and the compiled file keep it; windows of any size add up to the whole
// curve in the param's direction; an impulse fires exactly once (also when the first window comes late); a run the
// server's final steps passed by is left out.
void testActionDriveEvaluation() {
    std::printf("actions drive: the format, windows, impulses, directions\n");
    using namespace me::actions;
    addDriveActions();
    auto dash = ActionLibrary::instance().get(kDash);
    auto launch = ActionLibrary::instance().get(kLaunch);
    SC_CHECK(dash && launch && dash->drive.enabled && launch->drive.enabled);
    if (!dash || !launch) return;
    SC_CHECK(dash->drive.direction == ActionDrive::Direction::Param && dash->drive.range.end == 280'000 && dash->drive.horizontal && !dash->drive.vertical);
    SC_CHECK(launch->drive.impulses.size() == 1 && launch->drive.impulses[0].set && !launch->drive.horizontal);
    // the source again, and the compiled file (v3)
    ActionDef again;
    SC_CHECK(parseActionJson(actionToJson(*dash), again) && again.drive.enabled && again.drive.range.end == dash->drive.range.end &&
             again.drive.direction == ActionDrive::Direction::Param && again.rootMotion.size() == dash->rootMotion.size());
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_realtime_drive.action";
    ActionDef back;
    SC_CHECK(writeActionFile(file, *launch, nullptr) && readActionFile(file, back, nullptr));
    SC_CHECK(back.drive.enabled && back.drive.impulses.size() == 1 && back.drive.impulses[0].velocity.y == 7.0f && back.drive.impulses[0].set &&
             !back.drive.horizontal && back.drive.direction == ActionDrive::Direction::Facing);
    std::filesystem::remove(file);
    // a direction in the param survives its 16 bits
    for (float yaw : {0.0f, 1.0f, -2.0f, 3.1f}) SC_CHECK(std::abs(std::remainder(paramDirection(directionParam(yaw, 7)) - yaw, 6.2831853f)) < 1e-3f);
    SC_CHECK((directionParam(0.5f, 7) >> 16) == 7);

    // windows of uneven size from before the start to after the end add up to the curve, turned to +X
    ActionTimeline timeline;
    const EntityId e = 5;
    ActionState s;
    s.action = kDash;
    s.start = 1'000'000;
    s.end = s.start + dash->length;
    s.param = directionParam(-kHalfPi);  // forward (-sin yaw, -cos yaw) = +X
    s.sequence = 1;
    timeline.record(e, s);
    Vec3 moved;
    DriveMemo memo;
    int driven = 0;
    std::mt19937 rng(3);
    std::uniform_int_distribution<int> size(4'000, 30'000);
    for (NetTime t = s.start - 50'000; t < s.end + 50'000;) {
        const NetTime next = t + size(rng);
        MoveDriveQuery q;
        q.entity = e;
        q.from = t;
        q.to = next;
        q.dt = 1.0f / 60.0f;
        MoveDrive d;
        if (evaluateDrive(timeline, q, memo, d)) {
            ++driven;
            if (d.flags & MoveDrive::Horizontal) moved = moved + d.velocity * q.dt;
            SC_CHECK((d.flags & MoveDrive::NoJump) != 0);
        }
        t = next;
    }
    std::printf("  dash over %d windows: (%.4f, %.4f, %.4f)\n", driven, moved.x, moved.y, moved.z);
    SC_CHECK(std::abs(moved.x - 3.0f) < 1e-3f && std::abs(moved.z) < 1e-3f && memo.run == s.start);
    // the launch: its impulse once, whether the first window covers the start or comes 100 ms late
    for (NetTime late : {NetTime(0), NetTime(100'000)}) {
        ActionTimeline tl;
        ActionState ls = s;
        ls.action = kLaunch;
        ls.end = ls.start + launch->length;
        tl.record(e, ls);
        DriveMemo m;
        int impulses = 0;
        for (NetTime t = ls.start - 20'000 + late; t < ls.end; t += 16'667) {
            MoveDriveQuery q;
            q.entity = e;
            q.from = t;
            q.to = t + 16'667;
            q.dt = 1.0f / 60.0f;
            MoveDrive d;
            evaluateDrive(tl, q, m, d);
            if (d.flags & MoveDrive::Impulse) {
                ++impulses;
                SC_CHECK(d.impulseSet && d.impulse.y == 7.0f);
            }
        }
        SC_CHECK(impulses == 1);
    }
    // the owner's client: the server's final steps went past the start without entering it: rejected, nothing drives
    {
        MoveDriveQuery q;
        q.entity = e;
        q.from = s.start + 10'000;
        q.to = s.start + 26'667;
        q.dt = 1.0f / 60.0f;
        q.confirmedTime = s.start + 5'000;
        q.confirmedFinal = true;
        DriveMemo m;
        MoveDrive d;
        SC_CHECK(!evaluateDrive(timeline, q, m, d));
        q.confirmedFinal = false;  // not final: the server may still start it late
        SC_CHECK(evaluateDrive(timeline, q, m, d));
        q.confirmedFinal = true;
        q.confirmed.run = s.start;  // the server entered it
        m = {};
        SC_CHECK(evaluateDrive(timeline, q, m, d));
    }
}

// The owner dashes at 150 ms ping (jitter, loss): it moves at once on its screen, the server moves it the same 3 m a
// ping later, and the prediction is never corrected.
void testDrivenDashAt150() {
    std::printf("actions drive: a dash at 150 ms ping, predicted without corrections\n");
    addDriveActions();
    DriveGame g;
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    SC_CHECK(own != kInvalidEntity);
    if (own == kInvalidEntity) return;
    World& sw = sc.instance().world();
    const uint64_t corrections = client.predictionStats().corrections;
    float worstDiff = 0.0f;
    for (float yaw : {-kHalfPi, 2.0f, 0.0f}) {
        const Vec3 c0 = client.world().get<Transform>(own)->position, s0 = sw.get<Transform>(own)->position;
        g.pressAction = kDash;
        g.pressParam = me::actions::directionParam(yaw);
        g.press = true;
        sc.run(0.05);
        const Vec3 c1 = client.world().get<Transform>(own)->position, s1 = sw.get<Transform>(own)->position;
        sc.run(1.0);
        const Vec3 c2 = client.world().get<Transform>(own)->position, s2 = sw.get<Transform>(own)->position;
        const Vec3 dir{-std::sin(yaw), 0.0f, -std::cos(yaw)};
        auto along = [&](Vec3 a, Vec3 b) { return (b.x - a.x) * dir.x + (b.z - a.z) * dir.z; };
        const float diff = std::sqrt(distanceSq(c2, s2));
        worstDiff = std::max(worstDiff, diff);
        std::printf("  yaw %.2f: after 50 ms client %.2f m, server %.2f m; in the end client %.3f m, server %.3f m, apart %.3f m\n", yaw,
                    along(c0, c1), along(s0, s1), along(c0, c2), along(s0, s2), diff);
        // at once on the owner's screen: the press's frame predicts the start, the next frame's step moves (a whole
        // step: 3 m / 0.28 s / 60 Hz = 0.18 m), the shown pose is that step's
        SC_CHECK(along(c0, c1) > 0.12f);
        SC_CHECK(std::abs(along(s0, s1)) < 0.01f);  // the server a ping later
        SC_CHECK(std::abs(along(c0, c2) - 3.0f) < 0.05f);
        SC_CHECK(std::abs(along(s0, s2) - 3.0f) < 0.05f);
        SC_CHECK(diff < 0.05f);
    }
    MapInstance::PlayerTelemetry t;
    sc.instance().telemetry(client.id(), t);
    std::printf("  corrections %llu, predicted driven steps %llu, the server's %llu, commands held %llu\n",
                static_cast<unsigned long long>(client.predictionStats().corrections - corrections),
                static_cast<unsigned long long>(client.predictionStats().drivenSteps), static_cast<unsigned long long>(t.drivenSteps),
                static_cast<unsigned long long>(t.commandsHeld));
    SC_CHECK(client.predictionStats().corrections == corrections);
    SC_CHECK(client.predictionStats().drivenSteps >= 3 * 16 && t.drivenSteps >= 3 * 16);
    SC_CHECK(g.serverStarts == 3);
}

// A launch (an impulse up) at 150 ms ping: the same height on the owner's screen and on the server, no corrections.
void testDrivenLaunchAt150() {
    std::printf("actions drive: a launch at 150 ms ping, the same height, no corrections\n");
    addDriveActions();
    DriveGame g;
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    if (own == kInvalidEntity) {
        SC_CHECK(own != kInvalidEntity);
        return;
    }
    World& sw = sc.instance().world();
    const uint64_t corrections = client.predictionStats().corrections;
    const float ground = sw.get<Transform>(own)->position.y;
    for (int i = 0; i < 2; ++i) {
        g.pressAction = kLaunch;
        g.press = true;
        float clientPeak = -1e9f, serverPeak = -1e9f;
        for (int f = 0; f < 120; ++f) {
            sc.step();
            clientPeak = std::max(clientPeak, client.world().get<Transform>(own)->position.y - ground);
            serverPeak = std::max(serverPeak, sw.get<Transform>(own)->position.y - ground);
        }
        std::printf("  peak: client %.3f m, server %.3f m (v^2/2g %.3f m)\n", clientPeak, serverPeak, kLaunchPeak);
        SC_CHECK(std::abs(clientPeak - kLaunchPeak) < 0.05f);
        SC_CHECK(std::abs(serverPeak - kLaunchPeak) < 0.03f);
        sc.run(0.5);
    }
    std::printf("  corrections %llu\n", static_cast<unsigned long long>(client.predictionStats().corrections - corrections));
    SC_CHECK(client.predictionStats().corrections == corrections);
}

// E36: an action whose drive leaves the height to the physics (an impulse up, gravity) is swept where the entity
// really was (sweepAt): the owner's client where it showed itself, the server from its history on the owner's axis
// (what the player saw), stopping where the owner's commands end. The baked placement (ActionDef::sweep from the
// start) stays at the start's height.
void testSweepAtFollowsPhysics() {
    std::printf("actions sweepAt: volumes where the entity was (an impulse up, 150 ms ping)\n");
    using namespace me::actions;
    addDriveActions();
    constexpr uint64_t kLeapSlash = kDriveIds | 0xD4;
    {
        ActionDef def;
        std::string error;
        SC_CHECK(parseActionJson(nlohmann::json::parse(R"({"length": 0.6,
            "rootMotion": {"source": "none", "drive": {"horizontal": "none", "direction": "facing",
                           "impulses": [{"time": 0, "velocity": [0, 7, 0], "set": true}]}},
            "volumes": [{"name": "blade", "bone": "hand", "radius": 0.1, "from": [0, 0, 0], "to": [0, 0, -1],
                         "samples": [[0, 0, 1, -0.5, 0, 1, -1.5], [0.6, 0, 1, -0.5, 0, 1, -1.5]]}]})"),
                                   def, &error));
        ActionLibrary::instance().add(kLeapSlash, def);
    }
    DriveGame g;
    g.game.spawnAt = [](ClientId) { return Vec3{0, 0, 0}; };
    const auto spawned = g.game.playerSpawned;
    g.game.playerSpawned = [spawned](MapInstance& s, ClientId c, EntityId e) {
        spawned(s, c, e);
        s.world().add<NetFidelity>(e)->reach = 2.5f;
    };
    const auto started = g.game.serverStart;
    g.game.serverStart = [started](MapInstance& s) {  // someone close: the player is in a group, the history keeps it
        started(s);
        World& w = s.world();
        const EntityId other = w.create();
        w.add<Transform>(other)->position = {3, 0, 0};
        w.add<NetFidelity>(other)->reach = 2.5f;
    };
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    if (own == kInvalidEntity) {
        SC_CHECK(own != kInvalidEntity);
        return;
    }
    const ActionsServerSystem* server = ActionsServerSystem::of(sc.instance());
    const ActionsClientSystem* actions = ActionsClientSystem::of(client);
    const uint32_t blade = fnv1a32("blade");
    const PositionAt clientWhere = [&](NetTime t, WorldPosition& at) { return actions->positionAt(own, t, at); };
    const PositionAt serverWhere = [&](NetTime t, WorldPosition& at) { return server->positionAt(own, t, at); };
    g.pressAction = kLeapSlash;
    g.press = true;
    float clientWorst = 0.0f, serverWorst = 0.0f, bakedLeast = 1e9f;
    int clientChecks = 0, serverChecks = 0, waited = 0;
    NetTime shownAt = 0;  // the netNow() of the previous frame, where the client showed its entity then
    Transform shown;
    for (int f = 0; f < 70; ++f) {
        sc.step();
        // the owner's client: the run at the phase of the previous frame, where it showed itself then
        if (const ActionRecord* r = actions->timeline().at(own, shownAt); shownAt != 0 && r && r->action == kLeapSlash) {
            std::vector<PlacedCapsule> placed;
            NetTime known = 0;
            if (sweepAt(*r, blade, shownAt - r->start, shownAt - r->start, clientWhere, placed, known) && placed.size() == 1) {
                clientWorst = std::max(clientWorst, std::abs(placed[0].a.y - (shown.position.y + 1.0f)));
                ++clientChecks;
            }
            std::vector<Capsule> baked;
            if (shownAt - r->start > 200'000 && r->def->sweep(blade, shownAt - r->start, shownAt - r->start, baked) && !baked.empty())
                bakedLeast = std::min(bakedLeast, std::abs(r->origin.y + baked[0].a.y - (shown.position.y + 1.0f)));
        }
        shownAt = client.sampleTransform(own, shown) ? client.netNow() : 0;
        // the server: the whole run so far, each capsule over where the owner's client showed itself at that phase
        const NetTime serverNow = sc.instance().netNow();
        if (const ActionRecord* r = server->timeline().startedBy(own, serverNow); r && r->action == kLeapSlash && r->start < serverNow) {
            const NetTime to = std::min(serverNow, r->end) - r->start;
            std::vector<PlacedCapsule> placed;
            NetTime known = 0;
            SC_CHECK(sweepAt(*r, blade, 0, to, serverWhere, placed, known));
            if (known < to) ++waited;
            for (const PlacedCapsule& c : placed) {
                // the history keeps a sample per tick (several commands when they arrive together) and interpolates
                // linearly: around the impulse's kink it is off by up to a few steps' rise, in flight by millimetres
                WorldPosition seen;
                if (c.phase < 100'000 || actions->positionAt(own, r->start + c.phase, seen) != PositionKnown::Yes) continue;
                serverWorst = std::max(serverWorst, std::abs(c.a.y - (seen.y + 1.0f)));
                ++serverChecks;
            }
        }
    }
    std::printf("  client: %d checks, worst %.3f m; server: %d checks, worst %.3f m, waited for commands %d times; baked: off by >= %.2f m\n",
                clientChecks, clientWorst, serverChecks, serverWorst, waited, bakedLeast);
    SC_CHECK(clientChecks > 20 && clientWorst < 0.01f);
    SC_CHECK(serverChecks > 20 && serverWorst < 0.05f);
    SC_CHECK(waited > 0);          // at 150 ms the server's now is past the owner's last command
    SC_CHECK(bakedLeast > 0.5f);   // what the baked volume alone would have judged
}

// The server knocks the player back (game code, no input): the owner learns of it a ping later, so its prediction is
// corrected once or twice, blended on its screen; both end in the same place.
void testServerKnockback() {
    std::printf("actions drive: a knockback the server starts, corrected and blended\n");
    addDriveActions();
    DriveGame g;
    std::vector<float> shown;
    auto clientTick = g.game.clientTick;
    g.game.clientTick = [&](ClientHost& c, int index, float dt) {
        clientTick(c, index, dt);
        Transform t;
        if (index == 0 && c.predictedEntity() != kInvalidEntity && c.sampleTransform(c.predictedEntity(), t)) shown.push_back(t.position.z);
    };
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    if (own == kInvalidEntity) {
        SC_CHECK(own != kInvalidEntity);
        return;
    }
    World& sw = sc.instance().world();
    const uint64_t corrections = client.predictionStats().corrections;
    const Vec3 s0 = sw.get<Transform>(own)->position;
    const size_t from = shown.size();
    me::actions::ActionsServerSystem::of(sc.instance())->start(own, kKnockback);  // now, facing -Z: 1.5 m towards +Z
    sc.run(1.5);
    float worst = 0.0f;
    for (size_t i = from + 1; i < shown.size(); ++i) worst = std::max(worst, std::abs(shown[i] - shown[i - 1]));
    const Vec3 s1 = sw.get<Transform>(own)->position, c1 = client.world().get<Transform>(own)->position;
    const uint64_t made = client.predictionStats().corrections - corrections;
    std::printf("  server moved %.3f m, client and server apart %.3f m; corrections %llu, worst visible step %.3f m\n", s1.z - s0.z,
                std::sqrt(distanceSq(s1, c1)), static_cast<unsigned long long>(made), worst);
    SC_CHECK(std::abs((s1.z - s0.z) - 1.5f) < 0.05f);
    SC_CHECK(distanceSq(s1, c1) < 0.05f * 0.05f);
    SC_CHECK(made >= 1 && made <= 2);
    SC_CHECK(worst < 0.2f);
}

// A start the server refuses: the owner dashed on its screen; the server's first step past the input (it had seen the
// input) does not enter it, so one correction brings it back and nothing more.
void testRejectedDrive() {
    std::printf("actions drive: a dash the server refuses costs one correction\n");
    addDriveActions();
    DriveGame g;
    g.refuse = true;
    // the player has an ActionState (as a game's do): the client sees there that the server did not start the dash
    g.game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        World& w = s.world();
        *w.add<CharacterController>(e) = CharacterController{};
        w.add(w.registry().idOf(me::actions::kActionStateName), e);
    };
    Scenario sc(g.game, {.clients = 1, .tickRate = 60, .project = actionsProject()});
    sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    ClientHost& client = sc.client(0);
    const EntityId own = client.predictedEntity();
    if (own == kInvalidEntity) {
        SC_CHECK(own != kInvalidEntity);
        return;
    }
    World& sw = sc.instance().world();
    const uint64_t corrections = client.predictionStats().corrections;
    const Vec3 s0 = sw.get<Transform>(own)->position;
    g.pressAction = kDash;
    g.pressParam = me::actions::directionParam(-kHalfPi);
    g.press = true;
    sc.run(1.5);
    const Vec3 s1 = sw.get<Transform>(own)->position, c1 = client.world().get<Transform>(own)->position;
    const uint64_t made = client.predictionStats().corrections - corrections;
    auto* actions = me::actions::ActionsClientSystem::of(client);
    std::printf("  server moved %.3f m, apart %.3f m, corrections %llu, rejected %llu\n", std::sqrt(distanceSq(s0, s1)),
                std::sqrt(distanceSq(s1, c1)), static_cast<unsigned long long>(made), static_cast<unsigned long long>(actions->stats().rejected));
    SC_CHECK(distanceSq(s0, s1) < 0.01f * 0.01f);
    SC_CHECK(distanceSq(s1, c1) < 0.05f * 0.05f);
    SC_CHECK(made == 1);
    SC_CHECK(actions->stats().rejected == 1);
}

// The waiting rule at a 20 Hz server (several client packets per tick): with it, commands at or after an input wait
// for the tick in which game code started the action (held, counted), and nothing is corrected. Without it the server
// learns of a start late (after it moved the steps past it): the memo enters the run at its next step, the impulse is
// not lost nor doubled, and every late start costs at most one correction.
void testDriveWaitRuleAndLateStart() {
    std::printf("actions drive: commands wait for inputs; a late start (memo) without the rule\n");
    for (bool wait : {true, false}) {
        addDriveActions();  // the end of every session clears the actions it had
        DriveGame g;
        Scenario sc(g.game, {.clients = 1, .tickRate = 20, .project = actionsProject(), .commandsWaitForInputs = wait});
        sc.setNet(0, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
        SC_CHECK(sc.start());
        sc.run(2.0);
        ClientHost& client = sc.client(0);
        const EntityId own = client.predictedEntity();
        if (own == kInvalidEntity) {
            SC_CHECK(own != kInvalidEntity);
            return;
        }
        World& sw = sc.instance().world();
        const uint64_t corrections = client.predictionStats().corrections;
        const float ground = sw.get<Transform>(own)->position.y;
        int good = 0;
        const int launches = 6;
        for (int i = 0; i < launches; ++i) {
            g.pressAction = kLaunch;
            g.press = true;
            float serverPeak = -1e9f;
            for (int f = 0; f < 90; ++f) {
                sc.step();
                serverPeak = std::max(serverPeak, sw.get<Transform>(own)->position.y - ground);
            }
            if (std::abs(serverPeak - kLaunchPeak) < 0.03f) ++good;
            sc.run(0.4 + 0.013 * i);  // the presses fall on other moments of the server's ticks
        }
        const uint64_t made = client.predictionStats().corrections - corrections;
        MapInstance::PlayerTelemetry t;
        sc.instance().telemetry(client.id(), t);
        const Vec3 s1 = sw.get<Transform>(own)->position, c1 = client.world().get<Transform>(own)->position;
        std::printf("  %s: %d of %d launches at the full height on the server, corrections %llu, commands held %llu, apart %.3f m\n",
                    wait ? "waiting" : "not waiting", good, launches, static_cast<unsigned long long>(made),
                    static_cast<unsigned long long>(t.commandsHeld), std::sqrt(distanceSq(s1, c1)));
        SC_CHECK(good == launches);  // never lost, never doubled
        SC_CHECK(distanceSq(s1, c1) < 0.05f * 0.05f);
        if (wait) {
            SC_CHECK(made == 0);
            SC_CHECK(t.commandsHeld > 0);
        } else {
            SC_CHECK(made >= 1);  // some starts were late at 20 Hz: one correction each at most
            SC_CHECK(made <= static_cast<uint64_t>(launches));
            SC_CHECK(t.commandsHeld == 0);
        }
    }
}

// ---------------------------------------------------------------- stage 4: groups, history, view tiers

// Groups form from reach, merge (the older id stays), split (the part with the longest member keeps the id), and
// hints keep a pair together; entities without NetFidelity are never in one.
void testGroupsFormMergeSplit() {
    std::printf("groups: forming, merging, splitting, hints\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    reg.finalize();
    World w(reg);
    auto add = [&](Vec3 p, bool fidelity) {
        const EntityId e = w.create();
        w.add<Transform>(e)->position = p;
        if (fidelity) w.add<NetFidelity>(e)->reach = 2.5f;
        return e;
    };
    const EntityId a = add({0, 0, 0}, true), b = add({4, 0, 0}, true), c = add({30, 0, 0}, true), d = add({1, 0, 0}, false);
    NetGroups groups;
    const ComponentId fid = reg.idOf(kNetFidelityName), tr = reg.idOf(kTransformName);
    Tick tick = 1;
    groups.update(w, fid, tr, tick++);
    const uint32_t ab = groups.groupOf(a);
    SC_CHECK(ab != 0 && groups.groupOf(b) == ab && groups.groupOf(c) == 0 && groups.groupOf(d) == 0);
    // c comes close: one group, the older id
    w.get<Transform>(c)->position = {9, 0, 0};
    groups.update(w, fid, tr, tick++);
    SC_CHECK(groups.groupOf(c) == ab && groups.groups().size() == 1);
    // hysteresis: 9.5 m from b is past 8 m (2.5 + 2.5 + 3) but within 8 * 1.25: still together
    w.get<Transform>(c)->position = {13.5f, 0, 0};
    groups.update(w, fid, tr, tick++);
    SC_CHECK(groups.groupOf(c) == ab);
    // a goes far away: a and the rest split; the part with the longest members (a and b were first) keeps the id: b's
    w.get<Transform>(a)->position = {-50, 0, 0};
    groups.update(w, fid, tr, tick++);
    SC_CHECK(groups.groupOf(a) == 0 && groups.groupOf(b) == ab && groups.groupOf(c) == ab);
    // a hint brings a back for a while
    groups.hint(a, b, tick + 2);
    groups.update(w, fid, tr, tick++);
    SC_CHECK(groups.groupOf(a) == ab);
    tick += 5;
    groups.update(w, fid, tr, tick++);
    SC_CHECK(groups.groupOf(a) == 0);
    std::printf("  merges %llu, splits %llu, groups made %llu\n", static_cast<unsigned long long>(groups.stats().merges),
                static_cast<unsigned long long>(groups.stats().splits), static_cast<unsigned long long>(groups.stats().created));
}

// The history: interpolation on the server's axis, the owner's axis, shapes in the past (overlap, sweep).
void testStateHistory() {
    std::printf("history: states and shapes in the past\n");
    StateHistory h(64);
    const EntityId e = 7, f = 8;
    for (int i = 0; i < 100; ++i) {  // 60 Hz, moving 1 m/s along x; the owner's commands 80 ms ahead of the server
        const NetTime t = i * 16'667;
        h.record(e, t, t + 80'000, {static_cast<float>(i) / 60.0f, 0, 0}, Quat{}, 0);
        h.record(f, t, kNoNetTime, {5, 0, 0}, Quat{}, 0);
    }
    h.setShape(e, HistoryShape{});
    h.setShape(f, HistoryShape{});
    HistoryState s;
    SC_CHECK(h.tryGet(e, 50 * 16'667 + 8'333, HistoryAxis::Server, s));
    SC_CHECK(std::abs(s.position.x - 50.5f / 60.0f) < 1e-3f);
    SC_CHECK(h.tryGet(e, 50 * 16'667 + 80'000, HistoryAxis::Owner, s) && std::abs(s.position.x - 50.0f / 60.0f) < 1e-3f);
    NetTime oldest, newest;
    SC_CHECK(h.span(e, oldest, newest) && newest - oldest == 63 * 16'667);  // 64 kept
    std::vector<EntityId> hits;
    h.overlap({{5, 1, 0}, {5, 1, 0}, 0.2f}, 90 * 16'667, HistoryAxis::Server, hits);
    SC_CHECK(hits.size() == 1 && hits[0] == f);
    EntityId hit = kInvalidEntity;
    float t = 0.0f;
    SC_CHECK(h.sweep({10, 1, 0}, {0, 1, 0}, 0.1f, 90 * 16'667, HistoryAxis::Server, hit, t) && hit == f && t > 0.4f && t < 0.6f);
}

// Every client shows all members of a group with one delay; a watcher far away sees it Observing (a bigger delay);
// it comes close and the group becomes Engaged for it: its delay shrinks by playing faster, never jumping. The server
// knows the delays clients reported.
void testGroupViews() {
    std::printf("view tiers: one delay per group, Observing -> Engaged without jumps\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{c == 3 ? 40.0f : 4.0f * static_cast<float>(c - 1), 0.0f, 0.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    Scenario sc(game, {.clients = 3, .tickRate = 60});  // the packages: me.netcode registers NetFidelity
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(4.0);
    const EntityId p0 = game.players[sc.client(0).id()], p1 = game.players[sc.client(1).id()], p2 = game.players[sc.client(2).id()];
    const uint32_t group = sc.instance().groupOf(p0);
    SC_CHECK(group != 0 && sc.instance().groupOf(p1) == group && sc.instance().groupOf(p2) == 0);
    // client 2 watches from 40 m: Observing; the players in the group: Engaged
    SC_CHECK(sc.instance().viewTier(sc.client(2).id(), group) == ViewTier::Observing);
    SC_CHECK(sc.instance().viewTier(sc.client(0).id(), group) == ViewTier::Engaged);
    const GroupViews& watcher = sc.client(2).groupViews();
    const NetTime observing = watcher.groupDelay(group);
    NetTime d0 = 0, d1 = 0;
    SC_CHECK(watcher.delayOf(p0, 0, d0) && watcher.delayOf(p1, 0, d1) && d0 == d1);
    // the server has what client 2 reported (to the millisecond)
    const NetTime reported = sc.instance().viewOffset(sc.client(2).id(), group, sc.client(2).netNow());
    std::printf("  watcher (150 ms): Observing delay %.1f ms (target %.1f), reported %.1f ms\n", observing * 1e-3, watcher.targetDelay(group) * 1e-3,
                reported * 1e-3);
    SC_CHECK(std::llabs(reported - observing) <= 1'500);
    for (int i = 0; i < 2; ++i) {
        const GroupViews& v = sc.client(i).groupViews();
        std::printf("  client %d (Engaged): delay %.1f ms (target %.1f)\n", i, v.groupDelay(group) * 1e-3, v.targetDelay(group) * 1e-3);
        SC_CHECK(v.groupDelay(group) > 0 && v.groupDelay(group) < observing);
    }
    // the watcher walks up to the group: Engaged; its view of the group moves faster for a while, never jumps
    sc.instance().world().get<Transform>(p2)->position = {12, 0, 0};
    double worstRate = 1.0, bestRate = 1.0;
    NetTime lastView = sc.client(2).viewTime(p0);
    double lastTime = sc.time();
    for (int i = 0; i < 120; ++i) {
        sc.step();
        const NetTime view = sc.client(2).viewTime(p0);
        const double rate = static_cast<double>(view - lastView) / ((sc.time() - lastTime) * 1e6);
        worstRate = std::max(worstRate, rate);
        bestRate = std::min(bestRate, rate);
        lastView = view;
        lastTime = sc.time();
    }
    const uint32_t merged = sc.instance().groupOf(p2);
    std::printf("  after walking up: tier %d, delay %.1f ms; playback between %.2fx and %.2fx\n",
                static_cast<int>(sc.instance().viewTier(sc.client(2).id(), group)), watcher.groupDelay(group) * 1e-3, bestRate, worstRate);
    SC_CHECK(sc.instance().viewTier(sc.client(2).id(), group) == ViewTier::Engaged);
    SC_CHECK(merged == group);  // within reach now: the third entity joined the group, which kept its id
    // Never a jump: the playback rate and the clock's slew at their limits at once, and the rounding of a frame's two or
    // three whole microseconds.
    constexpr double kRounding = 3e-6 * 60.0;
    SC_CHECK(worstRate <= 1.25 + 0.05 + kRounding && bestRate >= 0.8 - 0.05 - kRounding);
    SC_CHECK(watcher.groupDelay(group) < observing);
}

// Entities without NetFidelity cost nothing: no groups, no history, nothing sent.
void testNoGroupsNoCost() {
    std::printf("groups: nothing for a game without NetFidelity\n");
    ArenaModule game;
    Scenario sc(game, {.clients = 2, .tickRate = 60, .loadPackages = false});
    SC_CHECK(sc.start());
    sc.run(2.0);
    SC_CHECK(sc.instance().groups() == nullptr);
    SC_CHECK(sc.instance().history().entities() == 0);
    SC_CHECK(sc.client(0).groupViews().groups().empty());
}

// ---------------------------------------------------------------- lag compensation of hitscan (network-security.md, stage 3)

// A player with a 100 ms ping shoots at a moving target where its screen showed it: the server, rewinding the target to
// the shooter's view time, counts the hit, although the target is far from there by the time the shot arrives. A claimed
// view time a second back is clamped (the shot at where the target was then misses), and an entity without a group is
// recorded because it has a HistoryShape.
void testHitscanLagCompensation() {
    std::printf("lag compensation: a hitscan shot hits where the shooter saw the target\n");
    ArenaModule game;
    game.spawnAt = [](ClientId) { return Vec3{0.0f, 0.0f, 0.0f}; };
    EntityId target = kInvalidEntity;
    float serverTime = 0.0f;
    game.serverStart = [&](MapInstance& s) {
        target = s.world().create();
        s.world().add<Transform>(target)->position = {0, 0, 10};
        *s.world().add<HistoryShape>(target) = HistoryShape{};  // radius 0.4, 1.8 tall: no NetFidelity, no group
    };
    game.serverTick = [&](MapInstance& s, float dt) {
        serverTime += dt;
        if (Transform* t = s.world().get<Transform>(target)) t->position.x = 10.0f * serverTime;  // 10 m/s along x
    };
    struct Shot {
        bool taken = false;
        NetTime shotTime = 0, viewTime = 0;
        float aimX = 0;
    } shot;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || shot.taken || c.netNow() < 1500 * kNetMillisecond || target == kInvalidEntity) return;
        Transform t;
        if (!c.sampleTransform(target, t)) return;
        shot.taken = true;
        shot.shotTime = c.netNow();
        shot.viewTime = c.viewTime(target);
        shot.aimX = t.position.x;
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .network = {.latencyMs = 50}});
    SC_CHECK(sc.start());
    sc.client(0).enableRealtime();
    SC_CHECK(sc.runUntil([&] { return shot.taken; }, 5.0));
    sc.run(0.1);  // the shot "arrives" (an RPC or an input would take ~50 ms)
    MapInstance& s = sc.instance();
    SC_CHECK(s.history().recording(target));
    const ClientId shooter = sc.client(0).id();
    const float nowX = s.world().get<Transform>(target)->position.x;
    std::printf("  shown at x %.2f, now at x %.2f, rewound %.0f ms\n", shot.aimX, nowX,
                static_cast<double>(shot.shotTime - shot.viewTime) / static_cast<double>(kNetMillisecond));
    SC_CHECK(nowX - shot.aimX > 1.0f);  // without compensation the shot misses by far

    PastRay ray;
    ray.shooter = shooter;
    ray.shotTime = shot.shotTime;
    ray.viewTime = shot.viewTime;
    ray.origin = {shot.aimX, 1.0f, 0.0f};
    ray.direction = {0, 0, 1};
    ray.maxDistance = 30.0f;
    ray.ignore = game.players.count(shooter) ? game.players[shooter] : kInvalidEntity;
    PastHit hit;
    SC_CHECK(s.raycastPast(ray, hit));
    SC_CHECK(hit.entity == target && !hit.world);
    SC_CHECK(std::abs(hit.distance - 9.6f) < 0.05f);  // the capsule's front (z 10 - 0.4)
    SC_CHECK(std::abs(static_cast<double>(hit.time - shot.viewTime)) < 1.0 * kNetMillisecond);

    // the same shot aimed where the target is now misses in the past
    PastRay atNow = ray;
    atNow.origin.x = nowX;
    SC_CHECK(!s.raycastPast(atNow, hit));

    // a view time claimed a second back is clamped: where the target was then is not where the shot looks
    PastRay cheat = ray;
    cheat.viewTime = shot.shotTime - 1000 * kNetMillisecond;
    SC_CHECK(shot.shotTime - s.pastTimeFor(cheat, target) <= 250 * kNetMillisecond);
    HistoryState then;
    SC_CHECK(s.history().tryGet(target, cheat.viewTime, HistoryAxis::Server, then));
    cheat.origin.x = then.position.x;
    SC_CHECK(!s.raycastPast(cheat, hit));
    // a wall (the physics world, now) between the shooter and the target stops the shot
    const EntityId wall = s.world().create();
    s.world().add<Transform>(wall)->position = {shot.aimX, 0.0f, 5.0f};
    s.world().add<Collider>(wall)->size = {2.0f, 4.0f, 0.5f};
    sc.run(0.05);
    SC_CHECK(s.raycastPast(ray, hit));
    SC_CHECK(hit.world && hit.entity == wall && std::abs(hit.distance - 4.75f) < 0.05f);
    // somebody with a history (a body as thick as a player's) in front of the wall does not open it
    s.world().get<Transform>(wall)->position.z = 7.0f;
    const EntityId guard = s.world().create();
    s.world().add<Transform>(guard)->position = {shot.aimX, 0.0f, 4.0f};
    s.world().add<Collider>(guard)->size = {2.0f, 4.0f, 0.8f};
    *s.world().add<HistoryShape>(guard) = HistoryShape{.radius = 0.1f};
    sc.run(0.3);
    PastRay beside = ray;
    beside.origin.x = shot.aimX + 0.5f;  // through the guard's collider, past its capsule
    SC_CHECK(s.raycastPast(beside, hit));
    SC_CHECK(hit.world && hit.entity == wall && std::abs(hit.distance - 6.75f) < 0.05f);
    s.world().destroy(guard);
    sc.run(0.05);
    PastRay throughWalls = ray;
    throughWalls.worldLayers = 0;
    SC_CHECK(s.raycastPast(throughWalls, hit) && hit.entity == target);
    // a shot from the future is moved back to the server's now
    PastRay future = ray;
    future.shotTime = s.netNow() + 5000 * kNetMillisecond;
    SC_CHECK(s.pastTimeFor(future, target) <= s.netNow());
}

// ---------------------------------------------------------------- stage 5: judging interactions

constexpr uint32_t kHitType = 0;
constexpr uint32_t kOutcomeHit = 1, kOutcomeBlocked = 2, kOutcomeNothing = 3;
constexpr uint16_t kBlockChannel = 5;
constexpr NetTime kBlockWindow = 150 * kNetMillisecond;

ProjectSettings interactionsProject() {
    ProjectSettings p = actionsProject();
    p.packages.enabled["me.interactions"] = true;
    me::interactions::InteractionsSettings s;
    s.types.push_back({"Hit", me::interactions::JudgePolicy::TargetView, 200.0f, 0, 500.0f});
    p.set(s);
    return p;
}

// The game's rule (both sides): blocked when the judge pressed block within 150 ms before it saw the contact; nothing
// when the source's action was interrupted before the contact in the judge's view.
me::interactions::InteractionResult blockRule(const me::interactions::InteractionContext& c, const std::function<void(NetTime, NetTime, const std::function<void(const InputEvent&)>&)>& inputs) {
    me::interactions::InteractionResult r;
    if (c.sourceInterrupted && !c.sourceInterruptedAfterView) {
        r.outcome = kOutcomeNothing;
        return r;
    }
    bool blocked = false;
    if (c.judge != kNoClient)
        inputs(c.judgeTime - kBlockWindow, c.judgeTime, [&](const InputEvent& e) {
            if (e.channel == kBlockChannel) blocked = true;
        });
    r.outcome = blocked ? kOutcomeBlocked : kOutcomeHit;
    return r;
}

void installRule(MapInstance& s) {
    auto* server = me::interactions::InteractionsServer::of(s);
    if (!server) return;
    server->setResolver(kHitType, [&s](const me::interactions::InteractionContext& c) {
        return blockRule(c, [&](NetTime from, NetTime to, const std::function<void(const InputEvent&)>& f) {
            if (const InputBuffer* in = s.inputs(c.judge)) in->forEachInRange(from, to, f);
        });
    });
}
void installRule(ClientHost& client) {
    auto* system = me::interactions::InteractionsClient::of(client);
    if (!system) return;
    system->setResolver(kHitType, [&client](const me::interactions::InteractionContext& c) {
        return blockRule(c, [&](NetTime from, NetTime to, const std::function<void(const InputEvent&)>& f) { client.inputStream().forEachInRange(from, to, f); });
    });
}

// TargetView at 20, 80 and 150 ms ping (jitter 15 ms, loss 2 %): an AI attacker swings at three players; each presses
// block at a random moment around when it sees the blow land. The block counts exactly when it was within the window on
// the player's own screen; the player's client predicts the same result at once.
void testTargetViewJudging() {
    std::printf("interactions: TargetView at 20/80/150 ms, the judge's prediction\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{4.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    EntityId attacker = kInvalidEntity;
    struct Attack {
        EntityId target;
        NetTime contact;
        bool requested = false;
    };
    std::vector<Attack> attacks;
    std::mt19937 rng(11);
    NetTime nextRound = 0;
    bool attacking = false;
    game.serverStart = [&](MapInstance& s) {
        attacker = s.world().create();
        s.world().add<Transform>(attacker)->position = {6, 0, 2};
        s.world().add<NetFidelity>(attacker)->reach = 6.0f;  // reaches everyone: one group
        installRule(s);
    };
    game.serverTick = [&](MapInstance& s, float) {
        const NetTime now = s.netNow();
        if (attacking && now >= nextRound) {
            nextRound = now + 450 * kNetMillisecond;
            for (auto [c, e] : game.players) attacks.push_back({e, now + 300 * kNetMillisecond});
        }
        auto* judge = me::interactions::InteractionsServer::of(s);
        if (!judge) return;
        for (Attack& a : attacks)
            if (!a.requested && now >= a.contact) {
                a.requested = true;
                judge->request(attacker, a.target, kHitType, a.contact);
            }
    };
    // the players: each presses block once per attack, at the moment its own view of the attacker reaches the contact
    // plus an offset (-280..+80 ms, not within 4 ms of the window's edges)
    struct Press {
        size_t attack;
        NetTime offset;
        bool done = false;
        NetTime pressedAt = 0, sawAt = 0;
    };
    std::vector<std::vector<Press>> presses(3);
    std::vector<size_t> seenAttacks(3, 0);
    std::vector<std::unordered_map<uint64_t, uint32_t>> serverOutcome(3);
    game.clientTick = [&](ClientHost& c, int index, float) {
        auto& mine = presses[static_cast<size_t>(index)];
        const EntityId own = game.players.count(c.id()) ? game.players[c.id()] : kInvalidEntity;
        size_t& seen = seenAttacks[static_cast<size_t>(index)];
        for (size_t i = seen; i < attacks.size(); ++i, ++seen)
            if (attacks[i].target == own) {
                NetTime offset;
                do offset = static_cast<NetTime>(static_cast<int64_t>(rng() % 360'000) - 280'000);
                while (std::llabs(offset) < 4'000 || std::llabs(offset + kBlockWindow) < 4'000);
                mine.push_back({i, offset});
            }
        const NetTime view = c.viewTime(attacker);
        for (Press& p : mine) {
            if (p.done) continue;
            const NetTime contact = attacks[p.attack].contact;
            // the moment this client sees the contact: its view of the attacker reaching it (now - delay)
            const NetTime sees = c.netNow() + (contact - view);
            if (c.netNow() >= sees + p.offset) {
                const uint32_t v = 1;
                c.recordInput(kBlockChannel, &v, 4);
                p.done = true;
                p.pressedAt = c.netNow();
                p.sawAt = sees;
            }
        }
    };
    Scenario sc(game, {.clients = 3, .tickRate = 60, .project = interactionsProject()});
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    SC_CHECK(me::interactions::InteractionsServer::of(sc.instance()) != nullptr);
    if (!me::interactions::InteractionsServer::of(sc.instance())) return;
    for (int i = 0; i < 3; ++i) installRule(sc.client(i));
    // the server's results, by interaction
    int32_t type = sc.instance().world().events().find(me::interactions::kInteractionResolvedName);
    std::vector<me::interactions::InteractionResolved> results;
    if (type >= 0)
        sc.instance().world().events().subscribe(static_cast<uint32_t>(type), [&](const void* d) {
            results.push_back(*static_cast<const me::interactions::InteractionResolved*>(d));
        }, "test");
    sc.run(4.0);  // connected, grouped, delays settled
    attacking = true;
    sc.run(60.0);
    attacking = false;
    sc.run(2.0);
    // what each player should have got: blocked when its press was within the window before it saw the contact
    int expectedOk = 0, total = 0, atLimit = 0;
    for (const auto& r : results) {
        if (!r.inputsComplete) ++atLimit;
        for (int i = 0; i < 3; ++i) {
            const EntityId own = game.players[sc.client(i).id()];
            if (r.target != own) continue;
            for (const Press& p : presses[static_cast<size_t>(i)])
                if (attacks[p.attack].target == own && attacks[p.attack].contact == r.contact && p.done) {
                    // where the press really was on the player's screen (the frame after the planned moment)
                    const NetTime pressed = p.pressedAt - p.sawAt;
                    if (std::llabs(pressed) < 3'000 || std::llabs(pressed + kBlockWindow) < 3'000) continue;  // too close to an edge to tell
                    const bool shouldBlock = pressed <= 0 && pressed >= -kBlockWindow;
                    ++total;
                    if ((r.outcome == kOutcomeBlocked) == shouldBlock) ++expectedOk;
                    else
                        std::printf("    client %d: offset %+.1f ms, saw at %+.1f ms of the server's judge time, pressed %+.1f ms of it, outcome %u\n", i,
                                    p.offset * 1e-3, (p.sawAt - r.judgeTime) * 1e-3, (p.pressedAt - r.judgeTime) * 1e-3, r.outcome);
                }
        }
    }
    std::printf("  %zu resolved (%d at the limit); as the players saw them: %d of %d (%.2f %%)\n", results.size(), atLimit, expectedOk, total,
                total ? 100.0 * expectedOk / total : 0.0);
    for (int i = 0; i < 3; ++i) {
        const auto& s = me::interactions::InteractionsClient::of(sc.client(i))->stats();
        const double match = s.predicted ? 100.0 * static_cast<double>(s.matched) / static_cast<double>(s.predicted) : 0.0;
        std::printf("  client %d (%s ping): judged %llu, predicted %llu, matched %llu (%.2f %%), corrected %llu, late %llu\n", i,
                    i == 0 ? "20 ms" : i == 1 ? "80 ms" : "150 ms", static_cast<unsigned long long>(s.judged), static_cast<unsigned long long>(s.predicted),
                    static_cast<unsigned long long>(s.matched), match, static_cast<unsigned long long>(s.corrected), static_cast<unsigned long long>(s.late));
        SC_CHECK(s.judged > 100);
        SC_CHECK(match >= 99.0);
        SC_CHECK(s.late * 100 <= s.judged * 5);  // predicted before the server's result nearly always
    }
    SC_CHECK(total > 300);
    SC_CHECK(expectedOk * 100 >= total * 99);
}

// A lag switch: the target's packets are held back past the compensation limit. The interaction is resolved at the
// limit without its inputs: the block does not count.
void testLagSwitchJudging() {
    std::printf("interactions: inputs held back past the limit do not count\n");
    ArenaModule game;
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    EntityId attacker = kInvalidEntity;
    std::vector<me::interactions::InteractionResolved> results;
    game.serverStart = [&](MapInstance& s) {
        attacker = s.world().create();
        s.world().add<Transform>(attacker)->position = {4, 0, 2};
        s.world().add<NetFidelity>(attacker)->reach = 6.0f;
        installRule(s);
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .project = interactionsProject()});
    sc.setNet(0, {.latencyMs = 30});
    SC_CHECK(sc.start());
    installRule(sc.client(0));
    const int32_t type = sc.instance().world().events().find(me::interactions::kInteractionResolvedName);
    sc.instance().world().events().subscribe(static_cast<uint32_t>(type), [&](const void* d) {
        results.push_back(*static_cast<const me::interactions::InteractionResolved*>(d));
    }, "test");
    sc.run(3.0);
    const EntityId target = game.players[sc.client(0).id()];
    // the player blocks in time on its screen, but its packets do not leave for 600 ms
    const NetTime contact = sc.instance().netNow();
    me::interactions::InteractionsServer::of(sc.instance())->request(attacker, target, kHitType, contact);
    sc.setNet(0, {.latencyMs = 30, .lossPercent = 100});
    sc.run(0.05);
    const uint32_t v = 1;
    sc.client(0).recordInput(kBlockChannel, &v, 4);
    sc.run(0.55);
    sc.setNet(0, {.latencyMs = 30});
    sc.run(0.5);
    SC_CHECK(results.size() == 1);
    if (!results.empty()) {
        std::printf("  outcome %u (1 hit, 2 blocked), inputs complete %d\n", results[0].outcome, results[0].inputsComplete);
        SC_CHECK(results[0].outcome == kOutcomeHit && results[0].inputsComplete == 0);
    }
}

// 1v1v1: A swings at B; C interrupts A. The interruption counts against the blow only when it came before the moment
// of contact (in B's view, the same order as on the server's axis); after it, the blow lands (a trade).
void testThreeWayCausality() {
    std::printf("interactions: 1v1v1, an interruption before or after the contact\n");
    addTestActions();
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{3.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    game.serverStart = [&](MapInstance& s) { installRule(s); };
    std::vector<me::interactions::InteractionResolved> results;
    Scenario sc(game, {.clients = 3, .tickRate = 60, .project = interactionsProject()});
    sc.setNet(0, {.latencyMs = 40, .jitterMs = 10});
    sc.setNet(1, {.latencyMs = 75, .jitterMs = 15});
    sc.setNet(2, {.latencyMs = 10, .jitterMs = 5});
    SC_CHECK(sc.start());
    for (int i = 0; i < 3; ++i) installRule(sc.client(i));
    const int32_t type = sc.instance().world().events().find(me::interactions::kInteractionResolvedName);
    sc.instance().world().events().subscribe(static_cast<uint32_t>(type), [&](const void* d) {
        results.push_back(*static_cast<const me::interactions::InteractionResolved*>(d));
    }, "test");
    sc.run(3.0);
    const EntityId a = game.players[sc.client(0).id()], b = game.players[sc.client(1).id()];
    auto* actions = me::actions::ActionsServerSystem::of(sc.instance());
    auto* judge = me::interactions::InteractionsServer::of(sc.instance());
    for (int round = 0; round < 2; ++round) {
        // A's slash lands 250 ms after it starts; the server requests the hit at that moment
        const NetTime start = actions->start(a, kSlash);
        sc.run(0.25);
        const NetTime contact = start + 250 * kNetMillisecond;
        judge->request(a, b, kHitType, contact);
        // C's interruption of A, judged (as C saw it) to have happened 30 ms before or after the contact
        sc.run(0.02);
        actions->interrupt(a, 7, contact + (round == 0 ? -30 : 30) * kNetMillisecond);
        sc.run(1.0);
    }
    SC_CHECK(results.size() == 2);
    if (results.size() == 2) {
        std::printf("  interrupted 30 ms before the contact: outcome %u; 30 ms after: outcome %u\n", results[0].outcome, results[1].outcome);
        SC_CHECK(results[0].outcome == kOutcomeNothing);  // never landed in B's view
        SC_CHECK(results[1].outcome == kOutcomeHit);      // landed first: it counts
    }
}

// An AI target (no client): TargetView becomes ServerTime: resolved at once, nothing waited for.
void testAiServerTime() {
    std::printf("interactions: an AI party is judged on the server's time\n");
    ArenaModule game;
    EntityId npc = kInvalidEntity;
    game.serverStart = [&](MapInstance& s) {
        npc = s.world().create();
        s.world().add<Transform>(npc)->position = {2, 0, 0};
        installRule(s);
    };
    std::vector<me::interactions::InteractionResolved> results;
    Scenario sc(game, {.clients = 1, .tickRate = 60, .project = interactionsProject()});
    SC_CHECK(sc.start());
    const int32_t type = sc.instance().world().events().find(me::interactions::kInteractionResolvedName);
    sc.instance().world().events().subscribe(static_cast<uint32_t>(type), [&](const void* d) {
        results.push_back(*static_cast<const me::interactions::InteractionResolved*>(d));
    }, "test");
    sc.run(1.0);
    const EntityId player = game.players[sc.client(0).id()];
    me::interactions::InteractionsServer::of(sc.instance())->request(player, npc, kHitType, sc.instance().netNow() - kNetMillisecond);
    sc.step();
    SC_CHECK(results.size() == 1);
    if (!results.empty()) SC_CHECK(results[0].policy == static_cast<uint8_t>(me::interactions::JudgePolicy::ServerTime) && results[0].judge == 0);
}

// ---------------------------------------------------------------- stage 6: projectiles

ProjectSettings projectilesProject() {
    ProjectSettings p = interactionsProject();
    p.packages.enabled["me.projectiles"] = true;
    return p;
}

// The path is a function of time: every client computes the server's positions exactly, with no traffic while it flies.
void testProjectilePaths() {
    std::printf("projectiles: the same path everywhere, nothing sent while they fly\n");
    ArenaModule game;
    Scenario sc(game, {.clients = 2, .tickRate = 60, .project = projectilesProject()});
    sc.setNet(0, {.latencyMs = 10});
    sc.setNet(1, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.run(2.0);
    auto* server = me::projectiles::ProjectilesServer::of(sc.instance());
    SC_CHECK(server != nullptr);
    if (!server) return;
    std::vector<uint32_t> ids;
    std::mt19937 rng(5);
    for (int i = 0; i < 2000; ++i) {
        me::projectiles::BallisticSpec s;
        s.origin = {static_cast<float>(rng() % 100) - 50.0f, 50.0f, static_cast<float>(rng() % 100) - 50.0f};
        s.velocity = {static_cast<float>(rng() % 20) - 10.0f, static_cast<float>(rng() % 10), static_cast<float>(rng() % 20) - 10.0f};
        s.drag = (i % 2) ? 0.3f : 0.0f;
        s.maxLifetime = 3.0f;
        ids.push_back(server->spawn(s));
    }
    sc.run(0.5);  // the starts arrive
    const uint64_t bytesBefore = server->stats().bytes;
    const uint64_t reliableBefore = sc.instance().stats().reliableBytes;
    sc.run(1.5);
    const uint64_t sentWhileFlying = server->stats().bytes - bytesBefore;
    const uint64_t reliableWhileFlying = sc.instance().stats().reliableBytes - reliableBefore;
    // the same positions on every machine (the same function of the same numbers)
    int differ = 0, known = 0;
    for (int c = 0; c < 2; ++c) {
        const auto* client = me::projectiles::ProjectilesClient::of(sc.client(c));
        for (uint32_t id : ids) {
            const auto* sp = server->pool().find(id);
            const auto* cp = client ? client->pool().find(id) : nullptr;
            if (!sp || !cp) continue;
            ++known;
            const auto& a = sp->segments[0];
            const auto& b = cp->segments[0];  // field by field: the struct has padding
            const bool same = a.start == b.start && a.owner == b.owner && std::memcmp(&a.origin, &b.origin, sizeof(Vec3)) == 0 &&
                              std::memcmp(&a.velocity, &b.velocity, sizeof(Vec3)) == 0;
            for (NetTime t = sp->segments[0].start; t < sp->end; t += 77'777)
                if (!same || sp->position(t).x != cp->position(t).x || sp->position(t).y != cp->position(t).y || sp->position(t).z != cp->position(t).z)
                    ++differ;
        }
    }
    std::printf("  2000 flying: %llu bytes sent in 1.5 s of flight (reliable stream %llu); %d paths compared, %d positions differ\n",
                static_cast<unsigned long long>(sentWhileFlying), static_cast<unsigned long long>(reliableWhileFlying), known, differ);
    SC_CHECK(sentWhileFlying == 0);
    SC_CHECK(known > 3000);
    SC_CHECK(differ == 0);
}

// A projectile flies at a player who deflects it on its own screen: the hit is judged as the player saw the projectile
// (its place on the player's time axis, from the path), the deflection (a new course, the player its new owner)
// reaches every client, and a client that hears of it late catches the new course up smoothly.
void testProjectileDeflect() {
    std::printf("projectiles: deflected as the target saw it, a new owner everywhere\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{0.0f, 0.0f, 10.0f * static_cast<float>(c)}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        s.world().add<NetFidelity>(e)->reach = 2.5f;
        *s.world().add<HistoryShape>(e) = HistoryShape{};
    };
    EntityId shooter = kInvalidEntity;
    game.serverStart = [&](MapInstance& s) {
        shooter = s.world().create();
        s.world().add<Transform>(shooter)->position = {20, 0, 10};
        s.world().add<NetFidelity>(shooter)->reach = 25.0f;  // one group with the players
        auto* judge = me::interactions::InteractionsServer::of(s);
        judge->setResolver(kHitType, [&s](const me::interactions::InteractionContext& c) {
            me::interactions::InteractionResult r;
            r.outcome = kOutcomeHit;
            if (const InputBuffer* in = s.inputs(c.judge))
                in->forEachInRange(c.judgeTime - 300 * kNetMillisecond, c.judgeTime, [&](const InputEvent& e) {
                    if (e.channel == kBlockChannel) r.outcome = kOutcomeBlocked;  // deflected
                });
            return r;
        });
    };
    std::vector<me::interactions::InteractionResolved> results;
    Scenario sc(game, {.clients = 2, .tickRate = 60, .project = projectilesProject()});
    sc.setNet(0, {.latencyMs = 40, .jitterMs = 10});
    sc.setNet(1, {.latencyMs = 75, .jitterMs = 15});
    SC_CHECK(sc.start());
    MapInstance& s = sc.instance();
    const int32_t type = s.world().events().find(me::interactions::kInteractionResolvedName);
    auto* projectiles = me::projectiles::ProjectilesServer::of(s);
    s.world().events().subscribe(static_cast<uint32_t>(type), [&](const void* d) {
        const auto& r = *static_cast<const me::interactions::InteractionResolved*>(d);
        results.push_back(r);
        const uint32_t id = static_cast<uint32_t>(r.data[0]) | 0;  // (the request's payload is not in the result)
        (void)id;
    }, "test");
    sc.run(3.0);
    const EntityId target = game.players[sc.client(0).id()];
    // the target presses deflect 100 ms before the projectile reaches it on its screen (~0.5 s of flight at 40 m/s)
    me::projectiles::BallisticSpec spec;
    spec.origin = {20, 1, 10};
    spec.velocity = {-40, 0, 0};
    spec.gravity = {0, 0, 0};
    spec.radius = 0.1f;
    spec.maxLifetime = 2.0f;
    spec.owner = shooter;
    spec.interaction = kHitType;
    const uint32_t id = projectiles->spawn(spec);
    const NetTime arrives = projectiles->pool().find(id)->segments[0].start + 500 * kNetMillisecond;  // x = 0
    bool pressed = false;
    for (int i = 0; i < 120 && results.empty(); ++i) {
        ClientHost& c = sc.client(0);
        const NetTime sees = c.netNow() + (arrives - c.viewTime(shooter));
        if (!pressed && c.netNow() >= sees - 100 * kNetMillisecond) {
            const uint32_t v = 1;
            c.recordInput(kBlockChannel, &v, 4);
            pressed = true;
        }
        sc.step();
    }
    SC_CHECK(results.size() == 1);
    if (results.empty()) return;
    const auto r = results[0];  // a copy: the deflected projectile may hit the shooter later (more results)
    std::printf("  contact at %+.1f ms of the path's 0.5 s, the target saw it %.1f ms later; outcome %u (2: deflected)\n",
                (r.contact - arrives) * 1e-3, (r.judgeTime - r.contact) * 1e-3, r.outcome);
    SC_CHECK(r.outcome == kOutcomeBlocked);
    SC_CHECK(std::llabs(r.contact - arrives) < 40 * kNetMillisecond);  // where the path met the target, not where it was later
    // the game deflects it: a new course from the contact, the target its owner
    SC_CHECK(projectiles->redirect(id, {40, 0, 0}, target, r.contact));
    sc.run(0.5);
    for (int i = 0; i < 2; ++i) {
        const auto* cp = me::projectiles::ProjectilesClient::of(sc.client(i))->pool().find(id);
        if (cp)
            std::printf("  client %d: %d segments, the last from %+.1f ms of the contact, owner %u (target %u)\n", i, cp->segmentCount,
                        (cp->segments[cp->segmentCount - 1].start - r.contact) * 1e-3, cp->segments[cp->segmentCount - 1].owner, target);
        SC_CHECK(cp && cp->segmentCount == 2 && cp->segments[1].owner == target && cp->segments[1].start == r.contact);
        const auto& ps = me::projectiles::ProjectilesClient::of(sc.client(i))->stats();
        std::printf("  client %d: went on from %.2f m away, %.0f ms behind its new axis (made up at 1.25x)\n", i, ps.lastCatchUp, ps.lastLagMs);
        SC_CHECK(ps.lastCatchUp < 1.0f);
    }
}

// Hits of players whose time is behind the server's: somebody close to a wall is hit before the wall is, a slow
// projectile that passes through a player asks once, and a player far from the shooter hears of a projectile that comes.
void testProjectileHits() {
    std::printf("projectiles: a player in front of a wall, a slow pass, a far target\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{c == 1 ? 0.0f : -250.0f, 0.0f, 10.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        s.world().add<NetFidelity>(e)->reach = 2.5f;
        *s.world().add<HistoryShape>(e) = HistoryShape{};
    };
    EntityId shooter = kInvalidEntity;
    game.serverStart = [&](MapInstance& s) {
        shooter = s.world().create();
        s.world().add<Transform>(shooter)->position = {20, 0, 10};
        me::interactions::InteractionsServer::of(s)->setResolver(kHitType, [](const me::interactions::InteractionContext&) {
            me::interactions::InteractionResult r;
            r.outcome = kOutcomeHit;
            return r;
        });
    };
    Scenario sc(game, {.clients = 2, .tickRate = 60, .project = projectilesProject()});
    sc.setNet(0, {.latencyMs = 75});
    sc.setNet(1, {.latencyMs = 20});
    SC_CHECK(sc.start());
    sc.run(3.0);
    MapInstance& s = sc.instance();
    auto* projectiles = me::projectiles::ProjectilesServer::of(s);
    const EntityId near = game.players[sc.client(0).id()];
    const float x = s.world().get<Transform>(near)->position.x;
    SC_CHECK(std::abs(x) < 1.0f);  // (client 0 is the one at the center)
    std::vector<std::pair<NetTime, EntityId>> hits;
    std::vector<uint8_t> ends;
    s.world().events().subscribe(static_cast<uint32_t>(s.world().events().find(me::interactions::kInteractionResolvedName)), [&](const void* d) {
        const auto& r = *static_cast<const me::interactions::InteractionResolved*>(d);
        hits.push_back({r.contact, r.target});
    }, "test");
    s.world().events().subscribe(static_cast<uint32_t>(s.world().events().find(me::projectiles::kProjectileEndedName)), [&](const void* d) {
        ends.push_back(static_cast<const me::projectiles::ProjectileEnded*>(d)->reason);
    }, "test");
    me::projectiles::BallisticSpec spec;
    spec.origin = {20, 1, 10};
    spec.velocity = {-60, 0, 0};
    spec.gravity = {0, 0, 0};
    spec.radius = 0.1f;
    spec.maxLifetime = 2.0f;
    spec.owner = shooter;
    spec.interaction = kHitType;

    // slowly through the player and on
    spec.origin.x = x + 3.0f;
    spec.velocity.x = -4.0f;
    const uint32_t slow = projectiles->spawn(spec);
    sc.run(1.8);
    SC_CHECK(projectiles->pool().find(slow) != nullptr);
    SC_CHECK(hits.size() == 1 && hits[0].second == near);
    sc.run(1.0);
    SC_CHECK(hits.size() == 1 && ends.size() == 1 && ends[0] == 3);
    hits.clear();
    ends.clear();

    // a wall right behind the player: the player is hit, then the wall
    const EntityId wall = s.world().create();
    s.world().add<Transform>(wall)->position = {x - 1.5f, 0.0f, 10.0f};
    s.world().add<Collider>(wall)->size = {0.5f, 4.0f, 60.0f};
    sc.run(0.1);
    spec.origin.x = 20.0f;
    spec.velocity.x = -60.0f;
    const uint32_t fast = projectiles->spawn(spec);
    sc.run(1.0);
    std::printf("  in front of a wall: %zu hit(s), %zu end(s)\n", hits.size(), ends.size());
    SC_CHECK(hits.size() == 1 && hits[0].second == near);
    SC_CHECK(ends.size() == 1 && ends[0] == 1 && !projectiles->pool().find(fast));
    // nobody there: the wall ends it at once
    ends.clear();
    spec.origin.z = 32.0f;
    projectiles->spawn(spec);
    sc.run(0.45);
    SC_CHECK(ends.size() == 1 && ends[0] == 1);

    // to the player 250 m away, past the first one: known to both from the start
    s.world().destroy(wall);
    sc.run(0.05);
    spec.origin = {20, 1, 20};
    spec.velocity.x = -120.0f;
    spec.maxLifetime = 3.0f;
    const uint32_t far = projectiles->spawn(spec);
    sc.run(0.5);
    for (int i = 0; i < 2; ++i) SC_CHECK(me::projectiles::ProjectilesClient::of(sc.client(i))->pool().find(far) != nullptr);
}

// ---------------------------------------------------------------- stage 7: presentation

// Watchers of a fight: three players at 20/80/150 ms are attacked and judge (TargetView); a fourth player stands close
// (Engaged) and a fifth watches from afar (Observing). Every client stops the two parties elastically from the moment
// the contact shows until the result (50..250 ms). The Engaged watcher gets the result before the stop ends nearly
// always; the Observing one mostly before the contact even shows, and neither ever sees a corrected result (they do
// not predict).
void testWatchersSeeResults() {
    std::printf("presentation: watchers get the result within the elastic stop\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) {
        if (c == 4) return Vec3{6.0f, 0.0f, 9.0f};    // close: Engaged
        if (c == 5) return Vec3{6.0f, 0.0f, 60.0f};   // far: Observing
        return Vec3{4.0f * static_cast<float>(c), 0.0f, 0.0f};
    };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    EntityId attacker = kInvalidEntity;
    std::vector<std::pair<EntityId, NetTime>> attacks;
    bool attacking = false;
    NetTime nextRound = 0;
    game.serverStart = [&](MapInstance& s) {
        attacker = s.world().create();
        s.world().add<Transform>(attacker)->position = {6, 0, 2};
        s.world().add<NetFidelity>(attacker)->reach = 6.0f;
        installRule(s);
    };
    game.serverTick = [&](MapInstance& s, float) {
        auto* judge = me::interactions::InteractionsServer::of(s);
        if (!judge) return;
        const NetTime now = s.netNow();
        if (attacking && now >= nextRound) {
            nextRound = now + 450 * kNetMillisecond;
            for (int i = 1; i <= 3; ++i) attacks.push_back({game.players[static_cast<ClientId>(i)], now + 300 * kNetMillisecond});
        }
        for (auto& [target, contact] : attacks)
            if (contact != 0 && now >= contact) {
                judge->request(attacker, target, kHitType, contact);
                contact = 0;
            }
    };
    Scenario sc(game, {.clients = 5, .tickRate = 60, .project = interactionsProject()});
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(3, {.latencyMs = 40, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(4, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    // every client: an elastic stop of the parties from the contact until the result
    std::vector<uint64_t> corrected(5, 0);
    for (int i = 0; i < 5; ++i) {
        ClientHost& c = sc.client(i);
        installRule(c);
        auto* ic = me::interactions::InteractionsClient::of(c);
        World& w = c.world();
        const int32_t contact = w.events().find(me::interactions::kInteractionContactName);
        w.events().subscribe(static_cast<uint32_t>(contact), [ic](const void* d) {
            const auto& e = *static_cast<const me::interactions::InteractionContact*>(d);
            const EntityId parties[2] = {e.source, e.target};
            ic->stopUntilResolved(parties, 50 * kNetMillisecond, 250 * kNetMillisecond, e.id);
        }, "test");
        const int32_t resolved = w.events().find(me::interactions::kInteractionResolvedName);
        w.events().subscribe(static_cast<uint32_t>(resolved), [&corrected, i](const void* d) {
            if (static_cast<const me::interactions::InteractionResolved*>(d)->corrected) ++corrected[static_cast<size_t>(i)];
        }, "test");
    }
    sc.run(4.0);
    const EntityId p1 = game.players[1];
    const uint32_t group = sc.instance().groupOf(p1);
    SC_CHECK(sc.instance().viewTier(sc.client(3).id(), group) == ViewTier::Engaged);
    SC_CHECK(sc.instance().viewTier(sc.client(4).id(), group) == ViewTier::Observing);
    attacking = true;
    sc.run(40.0);
    attacking = false;
    sc.run(2.0);
    for (int i = 3; i < 5; ++i) {
        const auto& s = me::interactions::InteractionsClient::of(sc.client(i))->stats();
        const double covered = s.contactsShown ? 100.0 * static_cast<double>(s.resultBeforeContact + s.resultWithinStop) / static_cast<double>(s.contactsShown) : 0.0;
        const double before = s.contactsShown ? 100.0 * static_cast<double>(s.resultBeforeContact) / static_cast<double>(s.contactsShown) : 0.0;
        const uint64_t later = s.contactsShown - s.resultBeforeContact;
        std::printf("  %s watcher (%s ping, delay %.0f ms): %llu contacts shown; result before the contact %.1f %%, within the stop %.1f %% "
                    "(average wait %.0f ms); corrections seen %llu\n",
                    i == 3 ? "Engaged" : "Observing", i == 3 ? "80 ms" : "150 ms", sc.client(i).groupViews().groupDelay(group) * 1e-3,
                    static_cast<unsigned long long>(s.contactsShown), before, covered, later ? s.waitedMs / static_cast<double>(later) : 0.0,
                    static_cast<unsigned long long>(corrected[static_cast<size_t>(i)]));
        SC_CHECK(s.contactsShown > 200);
        SC_CHECK(corrected[static_cast<size_t>(i)] == 0);
        if (i == 3) SC_CHECK(covered >= 95.0);
    }
}

// ---------------------------------------------------------------- stage 8: security and telemetry

// A client that claims to see its group later than it does (a view delay of 800 ms: "I had not seen the blow yet")
// gets at most what its measured lag allows; an honest client's reports are taken as they are. Telemetry counts it.
void testInflatedViewOffset() {
    std::printf("security: an inflated view delay is cut down to what the lag allows\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{4.0f * static_cast<float>(c - 1), 0.0f, 0.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) { s.world().add<NetFidelity>(e)->reach = 2.5f; };
    uint32_t fakeGroup = 0;
    game.clientTick = [&](ClientHost& c, int index, float) {
        if (index != 0 || fakeGroup == 0) return;
        const uint32_t report[2] = {fakeGroup, 800'000};  // the engine's report: group, delay in us
        c.recordInput(kInputChannelViewOffset, report, 8);
    };
    Scenario sc(game, {.clients = 2, .tickRate = 60});
    sc.setNet(0, {.latencyMs = 40, .jitterMs = 10});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 10});
    SC_CHECK(sc.start());
    sc.run(4.0);
    const ClientId cheater = sc.client(0).id(), honest = sc.client(1).id();
    const uint32_t group = sc.instance().groupOf(game.players[cheater]);
    SC_CHECK(group != 0 && sc.instance().groupOf(game.players[honest]) == group);
    fakeGroup = group;
    sc.run(3.0);
    MapInstance& s = sc.instance();
    const NetTime most = s.maxViewOffset(cheater, ViewTier::Engaged);
    const NetTime claimed = s.viewOffset(cheater, group, sc.client(0).netNow());
    const NetTime moment = s.netNow() - 200 * kNetMillisecond;
    const NetTime judged = s.judgeTime(cheater, group, moment) - moment;
    MapInstance::PlayerTelemetry tc, th;
    SC_CHECK(s.telemetry(cheater, tc) && s.telemetry(honest, th));
    std::printf("  claimed 800 ms, taken %.1f ms (its lag allows %.1f ms); a judge's view %.1f ms after the moment; "
                "reports cut down: cheater %llu, honest %llu\n",
                claimed * 1e-3, most * 1e-3, judged * 1e-3, static_cast<unsigned long long>(tc.offsetsLimited),
                static_cast<unsigned long long>(th.offsetsLimited));
    SC_CHECK(claimed <= most && judged <= most);
    SC_CHECK(most < 250 * kNetMillisecond);
    SC_CHECK(tc.offsetsLimited > 100 && th.offsetsLimited == 0);
}

// Inputs back-dated by a modified client (a block "pressed" 400 ms ago, sent after the blow was seen): the server
// moves the time up to what the player's lag allows (and never before an input it already has), so the block lands
// after the judged moment. Unit level: the input buffer reading a hand-made packet.
void testBackdatedInputs() {
    std::printf("security: back-dated inputs are moved up to the plausible range\n");
    InputBuffer buffer;
    InputTimeLimits limits;
    limits.maxAge = 150 * kNetMillisecond;  // the player's measured lag + 4 x jitter + 50 ms
    limits.future = 30 * kNetMillisecond;
    auto packet = [](NetTime covered, uint32_t first, std::initializer_list<NetTime> backs) {
        BitWriter w;
        w.writeVarInt(covered);
        w.writeVarUInt(first);
        w.writeVarUInt(static_cast<uint32_t>(backs.size()));
        for (NetTime back : backs) {
            w.writeVarUInt(static_cast<uint64_t>(back));
            w.writeVarUInt(5);  // the block channel
            w.writeU8(4);
            const uint32_t v = 1;
            w.writeBytes(&v, 4);
        }
        return w;
    };
    const NetTime now = 10 * kNetSecond;
    // an honest input 20 ms old, then the cheat: covered now, the event claims 400 ms ago
    BitWriter a = packet(now, 0, {20 * kNetMillisecond});
    BitReader ra(a.bytes());
    SC_CHECK(buffer.read(ra, now, limits));
    BitWriter b = packet(now + 100 * kNetMillisecond, 1, {400 * kNetMillisecond});
    BitReader rb(b.bytes());
    SC_CHECK(buffer.read(rb, now + 100 * kNetMillisecond, limits));
    const auto& fresh = buffer.takeNew();
    SC_CHECK(fresh.size() == 2);
    if (fresh.size() != 2) return;
    const NetTime claimed = now + 100 * kNetMillisecond - 400 * kNetMillisecond;
    std::printf("  claimed %+.0f ms, taken %+.0f ms (now %+.0f ms; the limit 150 ms), clamped flag %d\n", (claimed - now) * 1e-3,
                (fresh[1].time - now) * 1e-3, 100.0, (fresh[1].flags & kInputEventClamped) != 0);
    SC_CHECK((fresh[1].flags & kInputEventClamped) != 0);
    SC_CHECK(fresh[1].time >= now + 100 * kNetMillisecond - limits.maxAge);
    SC_CHECK(fresh[1].time >= fresh[0].time);
    SC_CHECK(buffer.stats().clamped == 1);
}

// A client whose clock runs 30 % fast (a speed hack): its inputs never get later than now + 30 ms anyway; the server
// reports it (two windows of 3 s in a row more than 3 % fast). Clients with an honest clock and a poor connection
// (jitter 15 ms, loss 2 %) are never suspected.
void testFastClockDetected() {
    std::printf("security: a fast clock is detected, a poor connection is not\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{4.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    Scenario sc(game, {.clients = 3, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 10, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(1, {.latencyMs = 40, .jitterMs = 15, .lossPercent = 2});
    sc.setNet(2, {.latencyMs = 75, .jitterMs = 15, .lossPercent = 2});
    SC_CHECK(sc.start());
    for (int i = 0; i < 3; ++i) sc.client(i).enableRealtime();
    sc.run(12.0);
    MapInstance::PlayerTelemetry t;
    for (int i = 0; i < 3; ++i) {
        SC_CHECK(sc.instance().telemetry(sc.client(i).id(), t));
        SC_CHECK(!t.fastClock && t.fastClockWindows == 0);
    }
    sc.setClockRate(1, 1.3);
    sc.run(10.0);
    for (int i = 0; i < 3; ++i) {
        SC_CHECK(sc.instance().telemetry(sc.client(i).id(), t));
        std::printf("  client %d: clock %.3fx, fast windows %u, suspected %d, furthest ahead %.0f ms\n", i, t.clockRate, t.fastClockWindows,
                    t.fastClock ? 1 : 0, t.maxAheadMs);
        SC_CHECK(t.fastClock == (i == 1));
    }
    std::printf("  %s\n", sc.instance().telemetryJson()["aggregate"].dump().c_str());
}

// The rate of a channel (10 a second, 2 at once) and a validator of the game (refuses the value 666): what is over
// the rate or refused is in no tick's inputs, in no range a judge reads, and counted in the telemetry.
void testInputRateAndValidator() {
    std::printf("security: a channel's rate and the game's validator\n");
    ArenaModule game;
    game.spawnAt = [](ClientId c) { return Vec3{4.0f * static_cast<float>(c), 0.0f, 0.0f}; };
    std::map<uint16_t, int> kept;
    int refusedSeen = 0;
    std::vector<uint32_t> refuse;
    game.serverStart = [](MapInstance& s) { s.setInputRate(3, 10.0f, 2.0f); };
    game.serverTick = [&](MapInstance& s, float) {
        for (ClientId c : s.clients()) {
            refuse.clear();
            for (const InputEvent& e : s.newInputs(c))
                if (e.channel == 4 && e.u(0) == 666) refuse.push_back(e.seq);  // the game's validator
            for (uint32_t seq : refuse) SC_CHECK(s.rejectInput(c, seq));
            for (const InputEvent& e : s.newInputs(c)) {
                ++kept[e.channel];
                if (e.channel == 4 && e.u(0) == 666) ++refusedSeen;
            }
        }
    };
    bool recording = false;
    int frame = 0, sentBad = 0;
    game.clientTick = [&](ClientHost& c, int, float) {
        if (!recording) return;
        const uint32_t one = 1, bad = 666, v = (++frame & 1) ? bad : one;
        if (v == bad) ++sentBad;
        c.recordInput(3, &one, 4);  // 60 a second
        c.recordInput(4, &v, 4);    // every other one refused
    };
    Scenario sc(game, {.clients = 1, .tickRate = 60, .loadPackages = false});
    sc.setNet(0, {.latencyMs = 40, .jitterMs = 10, .lossPercent = 2});
    SC_CHECK(sc.start());
    sc.client(0).enableRealtime();
    sc.run(1.0);
    recording = true;
    sc.run(2.0);
    recording = false;
    sc.run(0.5);
    const ClientId c = sc.client(0).id();
    int inRange = 0;
    sc.instance().inputs(c)->forEachInRange(0, INT64_MAX, [&](const InputEvent& e) {
        if (e.channel == 4 && e.u(0) == 666) ++inRange;
    });
    MapInstance::PlayerTelemetry t;
    SC_CHECK(sc.instance().telemetry(c, t));
    std::printf("  channel 3 (10/s, 2 at once): %d of %d kept, %llu over the rate; channel 4: %d kept, %llu refused, %d refused in a "
                "tick or a range\n",
                kept[3], frame, static_cast<unsigned long long>(t.rateLimited), kept[4], static_cast<unsigned long long>(t.rejected), refusedSeen + inRange);
    SC_CHECK(kept[3] >= 20 && kept[3] <= 25);  // 2 at once + 10 a second over 2 s
    SC_CHECK(kept[3] + static_cast<int>(t.rateLimited) == frame);
    SC_CHECK(kept[4] == frame - sentBad && t.rejected == static_cast<uint64_t>(sentBad));
    SC_CHECK(refusedSeen == 0 && inRange == 0);
}

// ---------------------------------------------------------------- determinism: the number of threads

// Four players, each in a map instance of their own (Personal), each attacked by an AI swordsman (TargetView: the
// player judges, pressing block at moments drawn from its own seed) and shot at by an archer. The same run with the
// instances ticked on one thread and on four: every resolution (outcome, judge's moment, completeness of its inputs),
// every projectile's path and every recorded state of the history must be identical, bit for bit.
struct DeterminismRun {
    std::vector<std::string> resolutions;  // per instance (by its player), in order
    std::vector<uint64_t> paths;            // a hash of every projectile's positions over its flight
    std::vector<uint64_t> history;          // a hash of the recorded states
    uint32_t threads = 0;
};

DeterminismRun runFights(uint32_t threads) {
    DeterminismRun out;
    ArenaModule game;
    game.spawnAt = [](ClientId) { return Vec3{0.0f, 0.0f, 0.0f}; };
    game.playerSpawned = [](MapInstance& s, ClientId, EntityId e) {
        s.world().add<NetFidelity>(e)->reach = 2.5f;
        s.world().add<HistoryShape>(e)->radius = 0.4f;
    };
    struct Fight {
        EntityId attacker = kInvalidEntity, archer = kInvalidEntity;
        std::vector<std::pair<EntityId, NetTime>> blows;
        NetTime nextBlow = 0, nextArrow = 0;
    };
    std::mutex mutex;
    std::unordered_map<const MapInstance*, Fight> fights;
    auto fightOf = [&](const MapInstance& s) -> Fight& {
        std::lock_guard lock(mutex);
        return fights[&s];
    };
    game.serverStart = [&](MapInstance& s) {
        Fight& f = fightOf(s);
        World& w = s.world();
        f.attacker = w.create();
        w.add<Transform>(f.attacker)->position = {0, 0, 1.5f};
        w.add<NetFidelity>(f.attacker)->reach = 6.0f;
        f.archer = w.create();
        w.add<Transform>(f.archer)->position = {0, 0, -20};
        installRule(s);
    };
    game.serverTick = [&](MapInstance& s, float) {
        auto* judge = me::interactions::InteractionsServer::of(s);
        auto* projectiles = me::projectiles::ProjectilesServer::of(s);
        if (!judge || !projectiles || s.clients().empty()) return;
        Fight& f = fightOf(s);
        const EntityId player = s.viewerOf(s.clients()[0]);
        if (player == kInvalidEntity) return;
        const NetTime now = s.netNow();
        if (now >= f.nextBlow) {
            f.nextBlow = now + 450 * kNetMillisecond;
            f.blows.push_back({player, now + 300 * kNetMillisecond});
        }
        for (auto& [target, contact] : f.blows)
            if (contact != 0 && now >= contact) {
                judge->request(f.attacker, target, kHitType, contact);
                contact = 0;
            }
        if (now >= f.nextArrow) {
            f.nextArrow = now + 700 * kNetMillisecond;
            me::projectiles::BallisticSpec spec;
            spec.origin = {0, 1, -20};
            spec.velocity = {0.3f, 2.0f, 30.0f};
            spec.gravity = {0, -9.81f, 0};
            spec.drag = 0.05f;
            spec.radius = 0.1f;
            spec.maxLifetime = 1.5f;
            spec.owner = f.archer;
            spec.interaction = kHitType;
            projectiles->spawn(spec);
        }
    };
    // each player presses block at moments drawn from its own seed (the client frames run in one order)
    std::vector<std::mt19937> rngs;
    std::vector<double> nextPress;
    game.clientTick = [&](ClientHost& c, int index, float) {
        const double t = c.clientTime();
        if (t < nextPress[static_cast<size_t>(index)]) return;
        std::uniform_real_distribution<double> gap(0.15, 0.6);
        nextPress[static_cast<size_t>(index)] = t + gap(rngs[static_cast<size_t>(index)]);
        const uint32_t v = 1;
        c.recordInput(kBlockChannel, &v, 4);
    };
    for (int i = 0; i < 4; ++i) {
        rngs.emplace_back(1000u + static_cast<uint32_t>(i));
        nextPress.push_back(3.0);
    }
    PlayMap arena = PlayMap::fromScene("Arena", R"({"entities": []})");
    arena.map.policy = InstancingPolicy::Personal;  // an instance per player: four at once
    Scenario sc(game, {.clients = 4, .tickRate = 60, .network = {.latencyMs = 40}, .project = projectilesProject(), .instanceThreads = threads,
                       .maps = {arena}});
    SC_CHECK(sc.start());
    for (int i = 0; i < 4; ++i) {
        sc.setNet(i, {.latencyMs = 10.0 + 25.0 * i});  // 20, 70, 120, 170 ms ping (no jitter or loss: the order of packets is fixed)
        installRule(sc.client(i));
    }
    for (int i = 0; i < 60 * 12; ++i) {
        sc.step();
        out.threads = std::max(out.threads, sc.server().tickThreads());
    }
    // what each instance decided, by its player (instances are created in the order the players arrive)
    for (int i = 0; i < 4; ++i) {
        MapInstance* s = sc.server().instance(sc.client(i).instanceId());
        if (!s) continue;
        std::string text;
        if (const auto* judge = me::interactions::InteractionsServer::of(*s)) {
            std::vector<const me::interactions::LogEntry*> entries;
            for (const auto& e : judge->log()) entries.push_back(&e);
            std::sort(entries.begin(), entries.end(), [](auto* a, auto* b) { return a->context.id < b->context.id; });
            for (const auto* e : entries)
                text += std::to_string(e->context.id) + ":" + std::to_string(e->result.outcome) + "@" + std::to_string(e->context.judgeTime) + "/" +
                        std::to_string(e->context.contact) + (e->context.inputsComplete ? "c" : "l") + " ";
        }
        out.resolutions.push_back(text);
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](const void* p, size_t n) {
            for (size_t k = 0; k < n; ++k) h = (h ^ static_cast<const uint8_t*>(p)[k]) * 1099511628211ull;
        };
        if (const auto* projectiles = me::projectiles::ProjectilesServer::of(*s))
            for (const auto& p : projectiles->pool().all())
                for (NetTime t = p.segments[0].start; t <= std::min(p.end, p.segments[0].start + kNetSecond); t += 10 * kNetMillisecond) {
                    const Vec3 v = p.position(t);
                    mix(&v, sizeof(v));
                }
        out.paths.push_back(h);
        h = 1469598103934665603ull;
        const NetTime now = s->netNow();
        std::vector<EntityId> recorded;
        s->history().forEachEntity([&](EntityId e) { recorded.push_back(e); });
        std::sort(recorded.begin(), recorded.end());
        for (EntityId e : recorded)
            for (NetTime t = now - 500 * kNetMillisecond; t <= now; t += 5 * kNetMillisecond) {
                HistoryState st;
                if (s->history().tryGet(e, t, HistoryAxis::Server, st)) mix(&st.position, sizeof(st.position));
            }
        out.history.push_back(h);
    }
    return out;
}

void testThreadCountDeterminism() {
    std::printf("determinism: the same fights on 1 and on 4 threads\n");
    const DeterminismRun one = runFights(1), four = runFights(4);
    size_t resolutions = 0;
    for (const std::string& r : one.resolutions) resolutions += static_cast<size_t>(std::count(r.begin(), r.end(), ' '));
    std::printf("  threads %u / %u; %zu resolutions in 4 instances; identical: resolutions %d, projectile paths %d, history %d\n", one.threads,
                four.threads, resolutions, one.resolutions == four.resolutions, one.paths == four.paths, one.history == four.history);
    SC_CHECK(one.threads == 1 && four.threads == 4);
    SC_CHECK(one.resolutions.size() == 4 && resolutions > 80);
    SC_CHECK(one.resolutions == four.resolutions);
    SC_CHECK(one.paths == four.paths);
    SC_CHECK(one.history == four.history);
}

}  // namespace

int main(int argc, char** argv) {
    me::navtest::installCrashReport();  // a crash prints its stack
    // realtime_tests [part of a test's name]: only those
    struct Test {
        const char* name;
        void (*run)();
    };
    static const Test tests[] = {
        {"testPerClientNetwork", testPerClientNetwork},
        {"testClockConvergence", testClockConvergence},
        {"testInputStreamWatermark", testInputStreamWatermark},
        {"testInputTimeLimits", testInputTimeLimits},
        {"testPredictedComponent", testPredictedComponent},
        {"testPredictionCorrection", testPredictionCorrection},
        {"testCharacterAt150", testCharacterAt150},
        {"testActionEvaluation", testActionEvaluation},
        {"testActionAim", testActionAim},
        {"testActionReplication", testActionReplication},
        {"testPredictedActionStart", testPredictedActionStart},
        {"testPredictedInterruptAfterConfirm", testPredictedInterruptAfterConfirm},
        {"testRejectedPredictionReplaysServerClip", testRejectedPredictionReplaysServerClip},
        {"testActionDriveEvaluation", testActionDriveEvaluation},
        {"testDrivenDashAt150", testDrivenDashAt150},
        {"testDrivenLaunchAt150", testDrivenLaunchAt150},
        {"testSweepAtFollowsPhysics", testSweepAtFollowsPhysics},
        {"testServerKnockback", testServerKnockback},
        {"testRejectedDrive", testRejectedDrive},
        {"testDriveWaitRuleAndLateStart", testDriveWaitRuleAndLateStart},
        {"testActionClipAndEvents", testActionClipAndEvents},
        {"testGroupsFormMergeSplit", testGroupsFormMergeSplit},
        {"testStateHistory", testStateHistory},
        {"testGroupViews", testGroupViews},
        {"testNoGroupsNoCost", testNoGroupsNoCost},
        {"testHitscanLagCompensation", testHitscanLagCompensation},
        {"testTargetViewJudging", testTargetViewJudging},
        {"testLagSwitchJudging", testLagSwitchJudging},
        {"testThreeWayCausality", testThreeWayCausality},
        {"testAiServerTime", testAiServerTime},
        {"testProjectilePaths", testProjectilePaths},
        {"testProjectileDeflect", testProjectileDeflect},
        {"testProjectileHits", testProjectileHits},
        {"testWatchersSeeResults", testWatchersSeeResults},
        {"testInflatedViewOffset", testInflatedViewOffset},
        {"testBackdatedInputs", testBackdatedInputs},
        {"testFastClockDetected", testFastClockDetected},
        {"testInputRateAndValidator", testInputRateAndValidator},
        {"testThreadCountDeterminism", testThreadCountDeterminism},
    };
    for (const Test& t : tests)
        if (argc < 2 || std::strstr(t.name, argv[1])) t.run();
    return report("realtime_tests");
}
