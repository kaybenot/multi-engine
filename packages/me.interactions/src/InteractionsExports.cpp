// The C functions the package's C# assembly (MultiEngine.Interactions) calls with [DllImport("me.interactions")].
// host: MapInstance* (isServer != 0) or ClientHost*.
#include <cstring>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Export.h"
#include "me/interactions/Interactions.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;
using namespace me::interactions;

namespace {
// The layout C# mirrors (MultiEngine.InteractionContext): 160 bytes.
struct NativeContext {
    uint64_t id;
    int64_t contact;
    int64_t judgeTime;
    int64_t judgeDelay;
    int64_t sourceInterruptedAt;
    uint32_t type, source, target, judge, group;
    uint8_t policy, inputsComplete, hasSource, hasTarget, sourceInterrupted, sourceInterruptedAfterView, serverSide, payloadSize;
    float sourcePosition[3];
    float sourceRotation[4];
    float targetPosition[3];
    float targetRotation[4];
    uint8_t payload[kPayloadBytes];
    uint32_t pad;
};
static_assert(sizeof(NativeContext) == 160, "mirrored in C# (InteractionContext)");

void toNative(const InteractionContext& c, NativeContext& n) {
    std::memset(&n, 0, sizeof(n));
    n.id = c.id;
    n.contact = c.contact;
    n.judgeTime = c.judgeTime;
    n.judgeDelay = c.judgeDelay;
    n.sourceInterruptedAt = c.sourceInterruptedAt;
    n.type = c.type;
    n.source = c.source;
    n.target = c.target;
    n.judge = c.judge;
    n.group = c.group;
    n.policy = static_cast<uint8_t>(c.policy);
    n.inputsComplete = c.inputsComplete;
    n.hasSource = c.hasSourceState;
    n.hasTarget = c.hasTargetState;
    n.sourceInterrupted = c.sourceInterrupted;
    n.sourceInterruptedAfterView = c.sourceInterruptedAfterView;
    n.serverSide = c.serverSide;
    n.payloadSize = c.payload.size;
    const float s[7] = {c.sourceState.position.x, c.sourceState.position.y, c.sourceState.position.z, c.sourceState.rotation.x,
                        c.sourceState.rotation.y, c.sourceState.rotation.z, c.sourceState.rotation.w};
    const float t[7] = {c.targetState.position.x, c.targetState.position.y, c.targetState.position.z, c.targetState.rotation.x,
                        c.targetState.rotation.y, c.targetState.rotation.z, c.targetState.rotation.w};
    std::memcpy(n.sourcePosition, s, sizeof(float) * 3);
    std::memcpy(n.sourceRotation, s + 3, sizeof(float) * 4);
    std::memcpy(n.targetPosition, t, sizeof(float) * 3);
    std::memcpy(n.targetRotation, t + 3, sizeof(float) * 4);
    std::memcpy(n.payload, c.payload.bytes.data(), kPayloadBytes);
}

thread_local std::vector<InteractionContext> t_ready;

const char* policyText(JudgePolicy p) { return p == JudgePolicy::TargetView ? "TargetView" : p == JudgePolicy::SourceView ? "SourceView" : "ServerTime"; }
}  // namespace

// Server: an interaction to judge. Returns its number (0: unknown type or entity).
extern "C" ME_EXPORT uint64_t meInteractionsRequest(void* host, uint32_t source, uint32_t target, uint32_t type, int64_t contact, const uint8_t* payload,
                                                    uint32_t size) {
    if (!host) return 0;
    InteractionsServer* s = InteractionsServer::of(*static_cast<MapInstance*>(host));
    if (!s) return 0;
    return s->request(source, target, type, contact, std::span<const uint8_t>(payload, payload ? size : 0));
}

// The interactions to resolve now (server: ready ones; client: the ones this client judges and has just seen).
// Computes them (call once per tick / frame), then meInteractionsGet copies them.
extern "C" ME_EXPORT uint32_t meInteractionsBegin(void* host, int32_t isServer) {
    t_ready.clear();
    if (!host) return 0;
    if (isServer) {
        if (auto* s = InteractionsServer::of(*static_cast<MapInstance*>(host))) s->takeReady(t_ready);
    } else if (auto* c = InteractionsClient::of(*static_cast<ClientHost*>(host))) {
        c->takeReady(t_ready);
    }
    return static_cast<uint32_t>(t_ready.size());
}

extern "C" ME_EXPORT uint32_t meInteractionsGet(NativeContext* out, uint32_t max) {
    const uint32_t n = std::min<uint32_t>(max, static_cast<uint32_t>(t_ready.size()));
    for (uint32_t i = 0; i < n; ++i) toNative(t_ready[i], out[i]);
    return n;
}

extern "C" ME_EXPORT void meInteractionsSubmit(void* host, int32_t isServer, uint64_t id, uint32_t outcome, uint32_t reason, const uint8_t* data,
                                               uint32_t size) {
    if (!host) return;
    InteractionResult r;
    r.outcome = outcome;
    r.reason = reason;
    r.data.size = static_cast<uint8_t>(std::min<uint32_t>(size, kPayloadBytes));
    if (data) std::memcpy(r.data.bytes.data(), data, r.data.size);
    if (isServer) {
        if (auto* s = InteractionsServer::of(*static_cast<MapInstance*>(host))) s->submit(id, r);
    } else if (auto* c = InteractionsClient::of(*static_cast<ClientHost*>(host))) {
        c->submit(id, r);
    }
}

// Server: the newest resolutions with their reasons (the interaction_log tool, the debugger), as JSON.
extern "C" ME_EXPORT uint32_t meInteractionsLog(void* host, uint32_t count, char* buffer, uint32_t capacity) {
    if (!host) return 0;
    const InteractionsServer* s = InteractionsServer::of(*static_cast<MapInstance*>(host));
    nlohmann::json out = nlohmann::json::array();
    if (s) {
        const auto& log = s->log();
        const size_t n = std::min<size_t>(count, log.size());
        for (size_t i = 0; i < n; ++i) {
            const size_t at = (s->logNext() + log.size() - 1 - i) % log.size();
            const LogEntry& e = log[at];
            out.push_back({{"id", e.context.id},
                           {"type", e.context.type},
                           {"policy", policyText(e.context.policy)},
                           {"source", e.context.source},
                           {"target", e.context.target},
                           {"contact", e.context.contact},
                           {"judge", e.context.judge},
                           {"judgeTime", e.context.judgeTime},
                           {"viewDelayMs", static_cast<double>(e.context.judgeDelay) * 1e-3},
                           {"inputsComplete", e.context.inputsComplete},
                           {"sourceInterrupted", e.context.sourceInterrupted},
                           {"outcome", e.result.outcome},
                           {"reason", e.result.reason},
                           {"resolvedAt", e.resolvedAt},
                           {"waitedMs", static_cast<double>(e.resolvedAt - e.context.contact) * 1e-3}});
        }
    }
    const std::string text = out.dump();
    if (buffer && capacity > text.size()) std::memcpy(buffer, text.c_str(), text.size() + 1);
    return static_cast<uint32_t>(text.size() + 1);
}

// Client: how its judged predictions went. out6 = judged, predicted, matched, corrected, late, resolved.
extern "C" ME_EXPORT void meInteractionsClientStats(void* host, uint64_t* out6) {
    if (!host || !out6) return;
    const InteractionsClient* c = InteractionsClient::of(*static_cast<ClientHost*>(host));
    if (!c) return;
    const auto& s = c->stats();
    const uint64_t v[6] = {s.judged, s.predicted, s.matched, s.corrected, s.late, s.resolved};
    std::memcpy(out6, v, sizeof(v));
}
