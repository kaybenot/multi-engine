// The C functions the package's C# assembly (MultiEngine.Actions) calls with [DllImport("me.actions")].
// host: MapInstance* (isServer != 0) or ClientHost*.
#include <cstring>

#include "me/actions/Actions.h"
#include "me/core/Export.h"
#include "me/core/Hash.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;
using namespace me::actions;

namespace {
const ActionTimeline* timelineOf(void* host, int32_t isServer) {
    if (!host) return nullptr;
    if (isServer) {
        ActionsServerSystem* s = ActionsServerSystem::of(*static_cast<MapInstance*>(host));
        return s ? &s->timeline() : nullptr;
    }
    ActionsClientSystem* c = ActionsClientSystem::of(*static_cast<ClientHost*>(host));
    return c ? &c->timeline() : nullptr;
}

// The layout C# mirrors (MultiEngine.ActionRun).
struct NativeRun {
    uint64_t action;
    int64_t start;
    int64_t end;
    float origin[3];
    float yaw;
    uint32_t seed;
    uint32_t param;
    uint16_t sequence;
    uint8_t interrupted;
    uint8_t pad;
    uint32_t aim;
};
static_assert(sizeof(NativeRun) == 56, "mirrored in C# (ActionRun)");
}  // namespace

// Starts an action: on the server at `at` (clamped to the back-date limit), on the owner's client predicted.
// Returns the start time used (kNoNetTime: no such action / entity).
extern "C" ME_EXPORT int64_t meActionsStart(void* host, int32_t isServer, uint32_t entity, uint64_t action, int64_t at, uint32_t seed,
                                            uint32_t param, uint32_t aim) {
    if (!host) return kNoNetTime;
    if (isServer) {
        ActionsServerSystem* s = ActionsServerSystem::of(*static_cast<MapInstance*>(host));
        return s ? s->start(entity, action, at, seed, param, aim) : kNoNetTime;
    }
    ClientHost* client = static_cast<ClientHost*>(host);
    ActionsClientSystem* c = ActionsClientSystem::of(*client);
    if (!c || !client->owns(entity)) return kNoNetTime;  // clients predict only their own entities
    return c->predictStart(entity, action, at, seed, param, aim);
}

extern "C" ME_EXPORT int32_t meActionsInterrupt(void* host, int32_t isServer, uint32_t entity, uint32_t reason, int64_t at) {
    if (!host) return 0;
    if (isServer) {
        ActionsServerSystem* s = ActionsServerSystem::of(*static_cast<MapInstance*>(host));
        return s && s->interrupt(entity, static_cast<uint8_t>(reason), at) ? 1 : 0;
    }
    ClientHost* client = static_cast<ClientHost*>(host);
    ActionsClientSystem* c = ActionsClientSystem::of(*client);
    if (!c || !client->owns(entity)) return 0;
    c->predictInterrupt(entity, static_cast<uint8_t>(reason), at == kNoNetTime ? client->netNow() : at);
    return 1;
}

// The run active on the entity at `time` (1) into out, or 0.
extern "C" ME_EXPORT int32_t meActionsRunAt(void* host, int32_t isServer, uint32_t entity, int64_t time, NativeRun* out) {
    const ActionTimeline* t = timelineOf(host, isServer);
    const ActionRecord* r = t ? t->at(entity, time) : nullptr;
    if (!r) return 0;
    if (out) {
        std::memset(out, 0, sizeof(*out));
        out->action = r->action;
        out->start = r->start;
        out->end = r->end;
        out->origin[0] = r->origin.x;
        out->origin[1] = r->origin.y;
        out->origin[2] = r->origin.z;
        out->yaw = r->yaw;
        out->seed = r->seed;
        out->param = r->param;
        out->sequence = r->sequence;
        out->interrupted = r->interrupted;
        out->aim = r->aim;
    }
    return 1;
}

extern "C" ME_EXPORT int32_t meActionsIsInWindow(void* host, int32_t isServer, uint32_t entity, int32_t tag, int64_t time) {
    const ActionTimeline* t = timelineOf(host, isServer);
    return t && isInWindow(*t, entity, tag, time) ? 1 : 0;
}

// The time a client shows an entity at (its own predicted entity: now; others behind). Servers: now.
extern "C" ME_EXPORT int64_t meActionsViewTime(void* host, int32_t isServer, uint32_t entity) {
    if (!host) return 0;
    if (isServer) return static_cast<MapInstance*>(host)->netNow();
    return static_cast<ClientHost*>(host)->viewTime(entity);
}

// --- the definitions (no world needed)

extern "C" ME_EXPORT int32_t meActionsTagIndex(const char* name) { return name ? ActionLibrary::instance().tagIndex(name) : -1; }

extern "C" ME_EXPORT int64_t meActionsLength(uint64_t action) {
    auto def = ActionLibrary::instance().get(action);
    return def ? def->length : -1;
}

extern "C" ME_EXPORT int32_t meActionsInWindowAt(uint64_t action, int32_t tag, int64_t phase) {
    auto def = ActionLibrary::instance().get(action);
    return def && def->inWindow(tag, phase) ? 1 : 0;
}

// The next range of a tag ending after `phase`: out2 = begin, end (phases). 1 = found.
extern "C" ME_EXPORT int32_t meActionsNextWindow(uint64_t action, int32_t tag, int64_t phase, int64_t* out2) {
    auto def = ActionLibrary::instance().get(action);
    PhaseRange r;
    if (!def || !def->nextWindow(tag, phase, r)) return 0;
    out2[0] = r.begin;
    out2[1] = r.end;
    return 1;
}

// Root motion from phase p0 to p1: out4 = x, y, z, yaw (in the entity's space at the start).
extern "C" ME_EXPORT int32_t meActionsRootMotion(uint64_t action, int64_t p0, int64_t p1, float* out4) {
    auto def = ActionLibrary::instance().get(action);
    if (!def) return 0;
    Vec3 d;
    float yaw;
    def->rootMotionDelta(p0, p1, d, yaw);
    out4[0] = d.x;
    out4[1] = d.y;
    out4[2] = d.z;
    out4[3] = yaw;
    return 1;
}

// The capsules a volume (by name) sweeps from phase p0 to p1, in the entity's space at the start: 7 floats each
// (a, b, radius). Returns how many (may be more than max).
extern "C" ME_EXPORT uint32_t meActionsSweep(uint64_t action, const char* volume, int64_t p0, int64_t p1, float* out, uint32_t max, uint32_t aim) {
    auto def = ActionLibrary::instance().get(action);
    if (!def || !volume) return 0;
    thread_local std::vector<Capsule> capsules;
    capsules.clear();
    if (!def->sweep(fnv1a32(volume), p0, p1, capsules, aim)) return 0;
    for (uint32_t i = 0; i < max && i < capsules.size(); ++i) {
        const Capsule& c = capsules[i];
        const float v[7] = {c.a.x, c.a.y, c.a.z, c.b.x, c.b.y, c.b.z, c.radius};
        std::memcpy(out + i * 7, v, sizeof(v));
    }
    return static_cast<uint32_t>(capsules.size());
}

// The capsules a volume of the entity's run (the one that started at `start`) sweeps from phase p0 to p1, each placed
// where the entity really was at its phase (sweepAt; the server: its history on the owner's axis, a client: where it
// showed it), in world space: 7 floats (a, b, radius) and a phase each. knownTo: the last phase placed (later ones are
// not known yet). Returns how many (may be more than max); 0 with knownTo p0 - 1: no such run or volume.
extern "C" ME_EXPORT uint32_t meActionsSweepAt(void* host, int32_t isServer, uint32_t entity, int64_t start, const char* volume,
                                              int64_t p0, int64_t p1, float* out, int64_t* phases, uint32_t max, int64_t* knownTo) {
    if (knownTo) *knownTo = p0 - 1;
    const ActionTimeline* t = timelineOf(host, isServer);
    const ActionRecord* r = t ? t->startedBy(entity, start) : nullptr;
    if (!r || r->start != start || !volume) return 0;
    PositionAt where;
    if (isServer) {
        if (const ActionsServerSystem* s = ActionsServerSystem::of(*static_cast<MapInstance*>(host)))
            where = [s, entity](NetTime time, Vec3& at) { return s->positionAt(entity, time, at); };
    } else if (const ActionsClientSystem* c = ActionsClientSystem::of(*static_cast<ClientHost*>(host))) {
        where = [c, entity](NetTime time, Vec3& at) { return c->positionAt(entity, time, at); };
    }
    thread_local std::vector<PlacedCapsule> placed;
    placed.clear();
    NetTime known = p0 - 1;
    if (!sweepAt(*r, fnv1a32(volume), p0, p1, where, placed, known)) return 0;
    if (placed.size() > max) known = max > 0 ? placed[max - 1].phase : p0 - 1;  // known: only what was written
    if (knownTo) *knownTo = known;
    for (uint32_t i = 0; i < max && i < placed.size(); ++i) {
        const PlacedCapsule& c = placed[i];
        const float v[7] = {c.a.x, c.a.y, c.a.z, c.b.x, c.b.y, c.b.z, c.radius};
        std::memcpy(out + i * 7, v, sizeof(v));
        if (phases) phases[i] = c.phase;
    }
    return static_cast<uint32_t>(placed.size());
}

// Whether the action's root motion moves the CharacterController (rootMotion.drive).
extern "C" ME_EXPORT int32_t meActionsHasDrive(uint64_t action) {
    auto def = ActionLibrary::instance().get(action);
    return def && def->drive.enabled ? 1 : 0;
}

// A start's aim (pitch, yaw in radians) packed as ActionState.aim, and back.
extern "C" ME_EXPORT uint32_t meActionsPackAim(float pitch, float yaw) { return packAim(pitch, yaw); }
extern "C" ME_EXPORT void meActionsUnpackAim(uint32_t aim, float* out2) { unpackAim(aim, out2[0], out2[1]); }

// The aim limits of an action (out4: pitch min, max, yaw min, max); 0: it has no "aim".
extern "C" ME_EXPORT int32_t meActionsAimLimits(uint64_t action, float* out4) {
    auto def = ActionLibrary::instance().get(action);
    if (!def || !def->aim.enabled) return 0;
    out4[0] = def->aim.pitchMin;
    out4[1] = def->aim.pitchMax;
    out4[2] = def->aim.yawMin;
    out4[3] = def->aim.yawMax;
    return 1;
}

// The param of a start that carries a direction (drive direction "param"): the yaw in the low 16 bits (quantized as
// movement commands quantize a facing), game data in the high 16 bits.
extern "C" ME_EXPORT uint32_t meActionsDirectionParam(float yaw, uint32_t extra) { return directionParam(yaw, static_cast<uint16_t>(extra)); }
extern "C" ME_EXPORT float meActionsParamDirection(uint32_t param) { return paramDirection(param); }

// The events of an action: (phase, name) pairs, as JSON text into buffer; returns the length needed.
extern "C" ME_EXPORT uint32_t meActionsEvents(uint64_t action, char* buffer, uint32_t capacity) {
    auto def = ActionLibrary::instance().get(action);
    std::string text = "[";
    if (def)
        for (const ActionEventDef& e : def->events) {
            if (text.size() > 1) text += ",";
            text += "[" + std::to_string(e.time) + ",\"" + e.name + "\"," + (e.server ? "true" : "false") + "]";
        }
    text += "]";
    if (buffer && capacity > text.size()) std::memcpy(buffer, text.c_str(), text.size() + 1);
    return static_cast<uint32_t>(text.size() + 1);
}
