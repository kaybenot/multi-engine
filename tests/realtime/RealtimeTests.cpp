// Scenario tests of fast networked interactions (docs/design/realtime-interactions.md). Run: realtime_tests
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "Scenario.h"
#include "me/core/Hash.h"
#include "me/netcode/NetComponents.h"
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

}  // namespace

int main() {
    testPerClientNetwork();
    testClockConvergence();
    testInputStreamWatermark();
    testInputTimeLimits();
    testPredictedComponent();
    testPredictionCorrection();
    testCharacterAt150();
    return report("realtime_tests");
}
