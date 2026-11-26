// Scenario tests of fast networked interactions (docs/design/realtime-interactions.md). Run: realtime_tests
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "Scenario.h"
#include "me/actions/Actions.h"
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
    std::filesystem::remove(file);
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
        int hit = 0, whoosh = 0;
    };
    Count server, clients[2];
    auto subscribe = [](World& w, Count& c) {
        const int32_t type = w.events().find(kActionEventName);
        if (type < 0) return;
        w.events().subscribe(static_cast<uint32_t>(type), [&c](const void* data) {
            const auto* ev = static_cast<const ActionEvent*>(data);
            if (std::strcmp(ev->name, "hit") == 0) ++c.hit;
            if (std::strcmp(ev->name, "whoosh") == 0) ++c.whoosh;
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
    SC_CHECK(server.hit == 1 && server.whoosh == 0);  // the server: gameplay events only
    // the owner shows its entity now: the start arrived late, a short way back is still played (150 ms)
    SC_CHECK(clients[0].hit == 1 && clients[0].whoosh == 1);
    // the other client shows it behind: everything at its moment
    SC_CHECK(clients[1].hit == 1 && clients[1].whoosh == 1);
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
    SC_CHECK(worstRate <= 1.25 + 0.05 && bestRate >= 0.8 - 0.05);  // never a jump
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

}  // namespace

int main() {
    testPerClientNetwork();
    testClockConvergence();
    testInputStreamWatermark();
    testInputTimeLimits();
    testPredictedComponent();
    testPredictionCorrection();
    testCharacterAt150();
    testActionEvaluation();
    testActionReplication();
    testPredictedActionStart();
    testActionClipAndEvents();
    testGroupsFormMergeSplit();
    testStateHistory();
    testGroupViews();
    testNoGroupsNoCost();
    return report("realtime_tests");
}
