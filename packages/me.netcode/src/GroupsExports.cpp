// The C functions behind the C# API of high-fidelity groups, view tiers and the history (Engine.Managed/Net/Groups.cs),
// called with [DllImport("me.netcode")]. host: MapInstance* (isServer != 0) or ClientHost*.
#include <cstring>

#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;

namespace {
// The layout C# mirrors (MultiEngine.HistoryState): 48 bytes.
struct NativeHistoryState {
    int64_t time;
    float position[3];
    float rotation[4];
    uint32_t flags;
    int32_t exact;
    uint32_t pad;
};
static_assert(sizeof(NativeHistoryState) == 48, "mirrored in C# (HistoryState)");
struct NativePastHit {
    uint32_t entity;
    float point[3];
    float distance;
    int32_t world;
    int64_t time;
};
static_assert(sizeof(NativePastHit) == 32, "mirrored in C# (PastHit)");
}  // namespace

// The group of an entity (0: none). Server: the server's groups; client: the groups as this client shows them.
extern "C" ME_EXPORT uint32_t meNetGroupOf(void* host, int32_t isServer, uint32_t entity) {
    if (!host) return 0;
    if (isServer) return static_cast<MapInstance*>(host)->groupOf(entity);
    return static_cast<ClientHost*>(host)->groupViews().groupOf(entity);
}

// The members of a group into out (at most max); returns how many there are.
extern "C" ME_EXPORT uint32_t meNetGroupMembers(void* host, int32_t isServer, uint32_t group, uint32_t* out, uint32_t max) {
    if (!host) return 0;
    std::span<const EntityId> members;
    if (isServer) {
        const NetGroups* groups = static_cast<MapInstance*>(host)->groups();
        const NetGroup* g = groups ? groups->find(group) : nullptr;
        if (g) members = g->members;
    } else {
        for (const ClientGroup& g : static_cast<ClientHost*>(host)->groupViews().groups())
            if (g.id == group) members = g.members;
    }
    for (uint32_t i = 0; i < max && i < members.size(); ++i) out[i] = members[i];
    return static_cast<uint32_t>(members.size());
}

extern "C" ME_EXPORT void meNetGroupHint(void* host, uint32_t a, uint32_t b, float seconds) {
    if (host) static_cast<MapInstance*>(host)->hintGroup(a, b, seconds);
}

// Server: the tier a player sees a group with; client: this client's tier of the group.
extern "C" ME_EXPORT int32_t meNetViewTier(void* host, int32_t isServer, uint32_t client, uint32_t group) {
    if (!host) return 0;
    if (isServer) return static_cast<int32_t>(static_cast<MapInstance*>(host)->viewTier(client, group));
    return static_cast<int32_t>(static_cast<ClientHost*>(host)->groupViews().tier(group));
}

// Server: the delay a player showed a group with at its time `time`; client: this client's delay of the group now.
extern "C" ME_EXPORT int64_t meNetViewOffset(void* host, int32_t isServer, uint32_t client, uint32_t group, int64_t time) {
    if (!host) return 0;
    if (isServer) return static_cast<MapInstance*>(host)->viewOffset(client, group, time);
    return static_cast<ClientHost*>(host)->groupViews().groupDelay(group);
}

// Server: when a player saw a moment of a group (its clock).
extern "C" ME_EXPORT int64_t meNetJudgeTime(void* host, uint32_t client, uint32_t group, int64_t moment) {
    return host ? static_cast<MapInstance*>(host)->judgeTime(client, group, moment) : moment;
}

// Client: the time this client shows an entity at.
extern "C" ME_EXPORT int64_t meNetViewTimeOf(void* host, uint32_t entity) {
    return host ? static_cast<ClientHost*>(host)->viewTime(entity) : 0;
}

// Server: the state of an entity in the past (axis 0 server, 1 owner). 1 = found.
extern "C" ME_EXPORT int32_t meNetHistoryState(void* host, uint32_t entity, int64_t time, int32_t axis, NativeHistoryState* out) {
    if (!host || !out) return 0;
    HistoryState s;
    if (!static_cast<MapInstance*>(host)->history().tryGet(entity, time, axis ? HistoryAxis::Owner : HistoryAxis::Server, s)) return 0;
    std::memset(out, 0, sizeof(*out));
    out->time = s.time;
    out->position[0] = s.position.x;
    out->position[1] = s.position.y;
    out->position[2] = s.position.z;
    out->rotation[0] = s.rotation.x;
    out->rotation[1] = s.rotation.y;
    out->rotation[2] = s.rotation.z;
    out->rotation[3] = s.rotation.w;
    out->flags = s.flags;
    out->exact = s.exact ? 1 : 0;
    return 1;
}

// Server: the entities whose history shape touches a capsule (a == b: a sphere) at `time`; returns how many.
extern "C" ME_EXPORT uint32_t meNetHistoryOverlap(void* host, const float* a3, const float* b3, float radius, int64_t time, int32_t axis,
                                                  uint32_t ignore, uint32_t* out, uint32_t max) {
    if (!host) return 0;
    thread_local std::vector<EntityId> hits;
    static_cast<MapInstance*>(host)->history().overlap({{a3[0], a3[1], a3[2]}, {b3[0], b3[1], b3[2]}, radius}, time,
                                                       axis ? HistoryAxis::Owner : HistoryAxis::Server, hits, ignore);
    for (uint32_t i = 0; i < max && i < hits.size(); ++i) out[i] = hits[i];
    return static_cast<uint32_t>(hits.size());
}

// Server: the first entity a moving sphere touches at `time`: out2 = entity, fraction of the way (as float bits).
extern "C" ME_EXPORT int32_t meNetHistorySweep(void* host, const float* from3, const float* to3, float radius, int64_t time, int32_t axis,
                                               uint32_t ignore, uint32_t* entity, float* t) {
    if (!host) return 0;
    EntityId hit = kInvalidEntity;
    float u = 1.0f;
    const bool found = static_cast<MapInstance*>(host)->history().sweep({from3[0], from3[1], from3[2]}, {to3[0], to3[1], to3[2]}, radius, time,
                                                                      axis ? HistoryAxis::Owner : HistoryAxis::Server, hit, u, ignore);
    if (entity) *entity = hit;
    if (t) *t = u;
    return found ? 1 : 0;
}

// Server: lag compensation: what a hitscan shot hit as the shooter saw the world (MapInstance::raycastPast). 1 = a hit.
extern "C" ME_EXPORT int32_t meNetHistoryRaycast(void* host, uint32_t shooter, int64_t shotTime, int64_t viewTime, const float* origin3,
                                                 const float* direction3, float maxDistance, float radius, uint32_t ignore,
                                                 uint32_t worldLayers, NativePastHit* out) {
    if (!host || !origin3 || !direction3) return 0;
    PastRay ray;
    ray.shooter = shooter;
    ray.shotTime = shotTime;
    ray.viewTime = viewTime;
    ray.origin = {origin3[0], origin3[1], origin3[2]};
    ray.direction = {direction3[0], direction3[1], direction3[2]};
    ray.maxDistance = maxDistance;
    ray.radius = radius;
    ray.ignore = ignore;
    ray.worldLayers = worldLayers;
    PastHit hit;
    const bool found = static_cast<MapInstance*>(host)->raycastPast(ray, hit);
    if (out) {
        std::memset(out, 0, sizeof(*out));
        out->entity = hit.entity;
        out->point[0] = hit.point.x;
        out->point[1] = hit.point.y;
        out->point[2] = hit.point.z;
        out->distance = hit.distance;
        out->world = hit.world ? 1 : 0;
        out->time = hit.time;
    }
    return found ? 1 : 0;
}

// Server: add a timeline event to an entity's history (game code: "parried at", "stunned at").
extern "C" ME_EXPORT void meNetHistoryEvent(void* host, uint32_t entity, int64_t time, uint32_t kind, uint64_t data) {
    if (host) static_cast<MapInstance*>(host)->history().addEvent(entity, time, kind, data);
}

// An elastic stop of an entity on this client's screen (Presentation.HitStop): at least `minimum`, at most `maximum`
// us; with a token (an interaction's number) until releaseHold(token) after the minimum. On the server: nothing.
extern "C" ME_EXPORT void meNetHold(void* host, uint32_t entity, int64_t minimum, int64_t maximum, uint64_t token) {
    if (!host) return;
    static_cast<ClientHost*>(host)->holdEntity(entity, minimum, maximum, token);
}
