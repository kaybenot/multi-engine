// The C functions behind the C# network time and input stream API (managed/Engine.Managed/Net/NetTime.cs,
// Inputs.cs), called with [DllImport("me.netcode")]. host: MapInstance* (isServer != 0) or ClientHost*.
#include <algorithm>
#include <cstring>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;

namespace {
// The layout C# mirrors (MultiEngine.InputEvent): 32 bytes.
struct NativeInputEvent {
    int64_t time;
    uint32_t seq;
    uint16_t channel;
    uint8_t flags;
    uint8_t size;
    uint8_t data[kInputEventBytes];
};
static_assert(sizeof(NativeInputEvent) == 32, "mirrored in C# (InputEvent)");

void copyEvent(const InputEvent& e, NativeInputEvent& out) {
    out.time = e.time;
    out.seq = e.seq;
    out.channel = e.channel;
    out.flags = e.flags;
    out.size = e.size;
    std::memcpy(out.data, e.data, sizeof(out.data));
}
}  // namespace

// The network time now: the instance's (server) or the client's estimate of it.
extern "C" ME_EXPORT int64_t meNetNow(void* host, int32_t isServer) {
    if (!host) return 0;
    if (isServer) return static_cast<MapInstance*>(host)->netNow();
    ClientHost* client = static_cast<ClientHost*>(host);
    client->enableRealtime();  // asked for: keep it synchronized from now on
    return client->netNow();
}

extern "C" ME_EXPORT uint32_t meNetTickRate(void* host, int32_t isServer) {
    if (!host) return 0;
    return isServer ? static_cast<MapInstance*>(host)->tickRate() : static_cast<ClientHost*>(host)->tickRate();
}

// Clients: the clock's state. out4 = round trip ms (smoothed), its best in the window, jitter ms, samples.
// Returns 1 when synchronized.
extern "C" ME_EXPORT int32_t meNetClock(void* host, float* out4) {
    if (!host) return 0;
    ClientHost* client = static_cast<ClientHost*>(host);
    client->enableRealtime();
    const ClockSync& c = client->clock();
    if (out4) {
        out4[0] = static_cast<float>(c.rttMs());
        out4[1] = static_cast<float>(c.minRttMs());
        out4[2] = static_cast<float>(c.jitterMs());
        out4[3] = static_cast<float>(c.samples());
    }
    return c.synced() ? 1 : 0;
}

// Clients: records an input event at the client's network time. Returns 1, or 0 when the oldest unconfirmed event
// had to be dropped.
extern "C" ME_EXPORT int32_t meNetRecordInput(void* host, uint32_t channel, const uint8_t* data, uint32_t size) {
    if (!host || channel > 0xFFFF) return 0;
    return static_cast<ClientHost*>(host)->recordInput(static_cast<uint16_t>(channel), data,
                                                         static_cast<uint8_t>(size > kInputEventBytes ? kInputEventBytes : size))
               ? 1
               : 0;
}

// Servers: every input of `client` up to this time is here (kNoNetTime: none yet).
extern "C" ME_EXPORT int64_t meNetInputWatermark(void* host, uint32_t client) {
    if (!host) return kNoNetTime;
    const InputBuffer* inputs = static_cast<MapInstance*>(host)->inputs(client);
    return inputs ? inputs->watermark() : kNoNetTime;
}

// Servers: the events that arrived for this tick, into out (at most max); returns how many there are (may be more
// than max).
extern "C" ME_EXPORT uint32_t meNetInputNew(void* host, uint32_t client, NativeInputEvent* out, uint32_t max) {
    if (!host) return 0;
    const std::span<const InputEvent> fresh = static_cast<MapInstance*>(host)->newInputs(client);
    for (uint32_t i = 0; i < max && i < fresh.size(); ++i) copyEvent(fresh[i], out[i]);
    return static_cast<uint32_t>(fresh.size());
}

// Servers: the events kept with a time in [from, to], into out (at most max); returns how many matched.
extern "C" ME_EXPORT uint32_t meNetInputRange(void* host, uint32_t client, int64_t from, int64_t to, NativeInputEvent* out, uint32_t max) {
    if (!host) return 0;
    const InputBuffer* inputs = static_cast<MapInstance*>(host)->inputs(client);
    if (!inputs) return 0;
    uint32_t n = 0;
    inputs->forEachInRange(from, to, [&](const InputEvent& e) {
        if (n < max) copyEvent(e, out[n]);
        ++n;
    });
    return n;
}

// Servers: the players with inputs in this tick, into out (at most max); returns how many there are.
extern "C" ME_EXPORT uint32_t meNetInputPlayers(void* host, uint32_t* out, uint32_t max) {
    if (!host) return 0;
    MapInstance* instance = static_cast<MapInstance*>(host);
    uint32_t n = 0;
    for (ClientId c : instance->clients())
        if (!instance->newInputs(c).empty()) {
            if (n < max) out[n] = c;
            ++n;
        }
    return n;
}

// Servers: refuses an input of this tick (a validator of the game said no). 1: refused.
extern "C" ME_EXPORT int32_t meNetInputReject(void* host, uint32_t client, uint32_t seq) {
    return host && static_cast<MapInstance*>(host)->rejectInput(client, seq) ? 1 : 0;
}

// Servers: a game channel's own rate limit for every player (events per second, 0: none).
extern "C" ME_EXPORT void meNetInputRate(void* host, uint32_t channel, float perSecond, float burst) {
    if (host && channel < kInputChannelEngine) static_cast<MapInstance*>(host)->setInputRate(static_cast<uint16_t>(channel), perSecond, burst);
}

// The layout C# mirrors (MultiEngine.PlayerTelemetry).
struct NativeTelemetry {
    uint32_t client;
    float rttMs, rttJitterMs, lossPercent, inputLagMs, inputJitterMs;
    uint64_t inputs, duplicates, gaps, lostInputs, clamped, rateLimited, rejected, offsetsLimited;
    double clockRate;
    uint32_t fastClockWindows;
    int32_t fastClock;
    float maxAheadMs;
    uint32_t pad;
    uint64_t judged, judgedAtLimit;
};
static_assert(sizeof(NativeTelemetry) == 128, "mirrored in C# (PlayerTelemetry)");

// Servers: what the server measured of a player. 1: known.
extern "C" ME_EXPORT int32_t meNetTelemetry(void* host, uint32_t client, NativeTelemetry* out) {
    if (!host || !out) return 0;
    MapInstance::PlayerTelemetry t;
    if (!static_cast<MapInstance*>(host)->telemetry(client, t)) return 0;
    *out = NativeTelemetry{t.client, t.rttMs, t.rttJitterMs, t.lossPercent, t.inputLagMs, t.inputJitterMs, t.inputs, t.duplicates, t.gaps,
                           t.lostInputs, t.clamped, t.rateLimited, t.rejected, t.offsetsLimited, t.clockRate, t.fastClockWindows,
                           t.fastClock ? 1 : 0, t.maxAheadMs, 0, t.judged, t.judgedAtLimit};
    return 1;
}

// Servers: every player and the instance's aggregates as JSON, into buffer (UTF-8, ends with 0); returns the bytes
// needed with the 0 (more than capacity: call again with a bigger buffer).
extern "C" ME_EXPORT uint32_t meNetTelemetryJson(void* host, char* buffer, uint32_t capacity) {
    if (!host) return 0;
    const std::string text = static_cast<MapInstance*>(host)->telemetryJson().dump();
    const uint32_t need = static_cast<uint32_t>(text.size() + 1);
    if (buffer && capacity >= need) std::memcpy(buffer, text.c_str(), need);
    return need;
}

// Servers: how late a player's inputs arrive. out3 = lag ms, jitter ms, gaps so far.
extern "C" ME_EXPORT void meNetInputLag(void* host, uint32_t client, float* out3) {
    if (!host || !out3) return;
    MapInstance* instance = static_cast<MapInstance*>(host);
    const MapInstance::InputLag lag = instance->inputLag(client);
    const InputBuffer* inputs = instance->inputs(client);
    out3[0] = lag.ms;
    out3[1] = lag.jitterMs;
    out3[2] = inputs ? static_cast<float>(inputs->stats().gaps) : 0.0f;
}

// ---------------------------------------------------------------- predicted game code (C# [PredictedStep])

namespace {
struct NativePredictionStep {
    int64_t index;
    int64_t start;
    int64_t end;
    uint32_t entity;
    uint32_t owner;
    int32_t replay;
    int32_t provisional;
};
static_assert(sizeof(NativePredictionStep) == 40, "mirrored in C# (PredictionRunner.NativePredictionStep)");

// The steps of the last meNetPredictionBegin (one world at a time per thread).
thread_local std::vector<PredictionStep> t_steps;

PredictionStep fromNative(const NativePredictionStep& n) {
    PredictionStep s;
    s.index = n.index;
    s.start = n.start;
    s.end = n.end;
    s.entity = n.entity;
    s.owner = n.owner;
    s.replay = n.replay != 0;
    s.provisional = n.provisional != 0;
    return s;
}
}  // namespace

// The steps to run now (computes them: call once per tick / frame), then meNetPredictionGet copies them.
extern "C" ME_EXPORT uint32_t meNetPredictionBegin(void* host, int32_t isServer) {
    t_steps.clear();
    if (!host) return 0;
    if (isServer) static_cast<MapInstance*>(host)->predictionSteps(t_steps);
    else static_cast<ClientHost*>(host)->predictionSteps(t_steps);
    return static_cast<uint32_t>(t_steps.size());
}

extern "C" ME_EXPORT uint32_t meNetPredictionGet(NativePredictionStep* out, uint32_t max) {
    const uint32_t n = std::min<uint32_t>(max, static_cast<uint32_t>(t_steps.size()));
    for (uint32_t i = 0; i < n; ++i) {
        const PredictionStep& s = t_steps[i];
        out[i] = {s.index, s.start, s.end, s.entity, s.owner, s.replay ? 1 : 0, s.provisional ? 1 : 0};
    }
    return n;
}

extern "C" ME_EXPORT void meNetPredictionStepDone(void* host, int32_t isServer, const NativePredictionStep* step) {
    if (!host || !step) return;
    const PredictionStep s = fromNative(*step);
    if (isServer) static_cast<MapInstance*>(host)->predictionStepDone(s);
    else static_cast<ClientHost*>(host)->predictionStepDone(s);
}

// The owner's inputs in [from, to] (server: what arrived; client: what it recorded), into out; returns how many.
extern "C" ME_EXPORT uint32_t meNetPredictionInputs(void* host, int32_t isServer, uint32_t owner, int64_t from, int64_t to,
                                                   NativeInputEvent* out, uint32_t max) {
    if (!host) return 0;
    uint32_t n = 0;
    auto take = [&](const InputEvent& e) {
        if (n < max) copyEvent(e, out[n]);
        ++n;
    };
    if (isServer) {
        if (const InputBuffer* inputs = static_cast<MapInstance*>(host)->inputs(owner)) inputs->forEachInRange(from, to, take);
    } else {
        static_cast<ClientHost*>(host)->inputStream().forEachInRange(from, to, take);
    }
    return n;
}

// Clients: predicted game code emits an event: 1 = the first time (send it), 0 = an earlier run of the step did.
extern "C" ME_EXPORT int32_t meNetPredictionEvent(void* host, uint32_t entity, int64_t step, uint32_t type, uint32_t ordinal) {
    if (!host) return 1;
    return static_cast<ClientHost*>(host)->predictionEvent({entity, type, step, ordinal}) ? 1 : 0;
}

namespace {
struct NativePredictionKey {
    int64_t step;
    uint32_t entity;
    uint32_t type;
    uint32_t ordinal;
    uint32_t confirmed;  // 1: confirmed, 0: rejected
};
static_assert(sizeof(NativePredictionKey) == 24, "mirrored in C# (PredictionRunner.NativeKey)");
thread_local std::vector<PredictionKey> t_rejected, t_confirmed;
}  // namespace

// Clients: predicted events rejected and confirmed since the last call, into out (rejected first); returns how many
// there are (call again with a bigger buffer when more: they are kept until taken).
extern "C" ME_EXPORT uint32_t meNetPredictionEffects(void* host, NativePredictionKey* out, uint32_t max) {
    if (!host) return 0;
    if (t_rejected.empty() && t_confirmed.empty()) static_cast<ClientHost*>(host)->takePredictionEffects(t_rejected, t_confirmed);
    const uint32_t total = static_cast<uint32_t>(t_rejected.size() + t_confirmed.size());
    if (total > max) return total;
    uint32_t n = 0;
    for (const PredictionKey& k : t_rejected) out[n++] = {k.step, k.entity, k.type, k.ordinal, 0};
    for (const PredictionKey& k : t_confirmed) out[n++] = {k.step, k.entity, k.type, k.ordinal, 1};
    t_rejected.clear();
    t_confirmed.clear();
    return n;
}

extern "C" ME_EXPORT int64_t meNetPredictionConfirmed(void* host, uint32_t entity) {
    return host ? static_cast<ClientHost*>(host)->predictionConfirmed(entity) : -1;
}
