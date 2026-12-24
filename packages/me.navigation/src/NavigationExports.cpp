// The C functions the package's C# assembly (MultiEngine.Navigation) calls with [DllImport("me.navigation")].
// host: MapInstance* (isServer != 0) or ClientHost*. Results: 1 = yes / found, 0 = no, -1 = no navigation
// here (meNavError says why: a client without the mesh, a map that was not baked, an unknown agent type).
#include <algorithm>
#include <cstring>
#include <string>

#include "me/core/Export.h"
#include "me/navigation/NavigationClient.h"
#include "me/navigation/NavigationSystem.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

using namespace me;

namespace {

// What a query runs on: the instance's (or client's) query of an agent type and a filter.
struct Target {
    nav::NavQuery* query = nullptr;
    nav::AreaFilter filter;
};

bool target(void* host, int32_t isServer, uint32_t agentType, uint32_t areaMask, Target& out) {
    if (!host) return false;
    if (isServer) {
        auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
        if (!system) return false;
        out.query = system->gameplayQuery(agentType);
        out.filter = system->filter(agentType, areaMask);
    } else {
        auto* client = static_cast<ClientHost*>(host)->findSystem<NavigationClient>();
        if (!client) return false;
        out.query = client->query(agentType);
        out.filter = client->filter(areaMask);
    }
    return out.query != nullptr;
}

void write3(float* out, Vec3 v) {
    out[0] = v.x;
    out[1] = v.y;
    out[2] = v.z;
}
// Positions are the six floats of a WorldPosition (C#: a pointer to one).
void write6(float* out, const WorldPosition& p) {
    write3(out, p);
    write3(out + 3, p.rest);
}

}  // namespace

// Why queries return -1 (UTF-8 into buffer, returns its length).
extern "C" ME_EXPORT int32_t meNavError(void* host, int32_t isServer, uint32_t agentType, char* buffer, int32_t capacity) {
    std::string message;
    if (!host) {
        message = "Navigation needs a world (call it from a system)";
    } else if (isServer) {
        auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
        if (!system) message = "the navigation package is not running in this map instance";
        else if (agentType >= system->settings().agentTypes.size()) message = "no agent type " + std::to_string(agentType) + " (Project Settings > Navigation)";
        else if (!system->agentMesh(agentType)) message = "no navigation mesh for agent type " + system->settings().agentTypes[agentType].name + ": " + system->loadError();
    } else {
        auto* client = static_cast<ClientHost*>(host)->findSystem<NavigationClient>();
        if (!client) message = "the navigation mesh is not loaded on clients: switch on Project Settings > Navigation > Navigation mesh on clients";
        else message = client->error(agentType);
    }
    if (message.empty()) message = "navigation is not available here";
    const auto n = static_cast<int32_t>(std::min<size_t>(message.size(), capacity > 0 ? static_cast<size_t>(capacity) : 0));
    if (n > 0) std::memcpy(buffer, message.data(), static_cast<size_t>(n));
    return n;
}

extern "C" ME_EXPORT int32_t meNavSamplePosition(void* host, int32_t isServer, const float* position6, float maxDistance, uint32_t agentType, uint32_t areaMask,
                                                  float* outPoint6, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavPoint p;
    if (!t.query->samplePosition(worldPosition(position6), maxDistance, t.filter, p)) return 0;
    write6(outPoint6, p.position);
    *outPoly = p.poly;
    *outArea = p.area;
    return 1;
}

extern "C" ME_EXPORT int32_t meNavRandomPoint(void* host, int32_t isServer, const float* center6, float radius, uint32_t agentType, uint32_t areaMask, uint32_t seed,
                                               float* outPoint6, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavPoint p;
    uint32_t state = seed ? seed : 1u;
    if (!t.query->randomPointInRadius(worldPosition(center6), radius, t.filter, state, p)) return 0;
    write6(outPoint6, p.position);
    *outPoly = p.poly;
    *outArea = p.area;
    return 1;
}

// outHit4: normal xyz, distance.
extern "C" ME_EXPORT int32_t meNavRaycast(void* host, int32_t isServer, const float* origin6, const float* direction3, float maxDistance, uint32_t agentType,
                                           uint32_t areaMask, float* outPoint6, float* outHit4, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavHit h;
    if (!t.query->raycast(worldPosition(origin6), Vec3{direction3[0], direction3[1], direction3[2]}, maxDistance, t.filter, h)) return 0;
    write6(outPoint6, h.position);
    write3(outHit4, h.normal);
    outHit4[3] = h.distance;
    *outPoly = h.poly;
    *outArea = h.area;
    return 1;
}

// 1 = an edge stopped the line, 0 = it got there (or the start is not on the mesh: poly 0).
extern "C" ME_EXPORT int32_t meNavLinecast(void* host, int32_t isServer, const float* a6, const float* b6, uint32_t agentType, uint32_t areaMask, float* outPoint6,
                                            float* outHit4, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavHit h;
    const bool blocked = t.query->linecast(worldPosition(a6), worldPosition(b6), t.filter, h);
    write6(outPoint6, h.position);
    write3(outHit4, h.normal);
    outHit4[3] = h.distance;
    *outPoly = h.poly;
    *outArea = h.area;
    return blocked ? 1 : 0;
}

// Corners as WorldPositions (six floats each) into outCorners6 (capacity corners). Returns how many.
extern "C" ME_EXPORT int32_t meNavFindPath(void* host, int32_t isServer, const float* a6, const float* b6, uint32_t agentType, uint32_t areaMask, float* outCorners6,
                                            int32_t capacity, int32_t* outComplete) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    *outComplete = 0;
    if (capacity < 2) return 0;
    static thread_local std::vector<WorldPosition> corners;
    corners.resize(static_cast<size_t>(capacity));
    nav::PathResult result = nav::PathResult::None;
    const int n = t.query->findPath(worldPosition(a6), worldPosition(b6), t.filter, corners.data(), capacity, &result);
    for (int i = 0; i < n; ++i) write6(outCorners6 + 6 * i, corners[static_cast<size_t>(i)]);
    *outComplete = result == nav::PathResult::Complete ? 1 : 0;
    return n;
}

// Server: puts an agent somewhere else at once (its path continues from there).
extern "C" ME_EXPORT int32_t meNavWarp(void* host, uint32_t entity, const float* position6) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->warp(entity, worldPosition(position6));
    return 1;
}

// Server: an agent waiting on a NavLink gets off at its end.
extern "C" ME_EXPORT int32_t meNavCompleteLink(void* host, uint32_t entity) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->completeLink(entity);
    return 1;
}

// Server: switches the polygons of a NavModifier volume off (0) or on (1) in this map instance.
extern "C" ME_EXPORT int32_t meNavSetAreaEnabled(void* host, uint32_t volume, int32_t enabled) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->setAreaEnabled(volume, enabled != 0);
    return 1;
}

// Server: the mesh around a place is made again from what is there now, in the background.
extern "C" ME_EXPORT int32_t meNavRebuild(void* host, const float* center6, float radius) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->rebuild(worldPosition(center6), radius);
    return 1;
}

extern "C" ME_EXPORT int32_t meNavIsAreaEnabled(void* host, uint32_t volume) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    return system->areaEnabled(volume) ? 1 : 0;
}
