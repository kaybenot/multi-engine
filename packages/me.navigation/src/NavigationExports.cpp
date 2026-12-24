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
Vec3 read3(const float* p) { return {p[0], p[1], p[2]}; }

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

extern "C" ME_EXPORT int32_t meNavSamplePosition(void* host, int32_t isServer, const float* position3, float maxDistance, uint32_t agentType, uint32_t areaMask,
                                                  float* outPoint3, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavPoint p;
    if (!t.query->samplePosition(read3(position3), maxDistance, t.filter, p)) return 0;
    write3(outPoint3, p.position);
    *outPoly = p.poly;
    *outArea = p.area;
    return 1;
}

extern "C" ME_EXPORT int32_t meNavRandomPoint(void* host, int32_t isServer, const float* center3, float radius, uint32_t agentType, uint32_t areaMask, uint32_t seed,
                                               float* outPoint3, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavPoint p;
    uint32_t state = seed ? seed : 1u;
    if (!t.query->randomPointInRadius(read3(center3), radius, t.filter, state, p)) return 0;
    write3(outPoint3, p.position);
    *outPoly = p.poly;
    *outArea = p.area;
    return 1;
}

// outHit7: position xyz, normal xyz, distance.
extern "C" ME_EXPORT int32_t meNavRaycast(void* host, int32_t isServer, const float* origin3, const float* direction3, float maxDistance, uint32_t agentType,
                                           uint32_t areaMask, float* outHit7, uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavHit h;
    if (!t.query->raycast(read3(origin3), read3(direction3), maxDistance, t.filter, h)) return 0;
    write3(outHit7, h.position);
    write3(outHit7 + 3, h.normal);
    outHit7[6] = h.distance;
    *outPoly = h.poly;
    *outArea = h.area;
    return 1;
}

// 1 = an edge stopped the line, 0 = it got there (or the start is not on the mesh: poly 0).
extern "C" ME_EXPORT int32_t meNavLinecast(void* host, int32_t isServer, const float* a3, const float* b3, uint32_t agentType, uint32_t areaMask, float* outHit7,
                                            uint64_t* outPoly, uint32_t* outArea) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    nav::NavHit h;
    const bool blocked = t.query->linecast(read3(a3), read3(b3), t.filter, h);
    write3(outHit7, h.position);
    write3(outHit7 + 3, h.normal);
    outHit7[6] = h.distance;
    *outPoly = h.poly;
    *outArea = h.area;
    return blocked ? 1 : 0;
}

// Corners as x, y, z floats into outCorners (capacity corners). Returns how many.
extern "C" ME_EXPORT int32_t meNavFindPath(void* host, int32_t isServer, const float* a3, const float* b3, uint32_t agentType, uint32_t areaMask, float* outCorners,
                                            int32_t capacity, int32_t* outComplete) {
    Target t;
    if (!target(host, isServer, agentType, areaMask, t)) return -1;
    *outComplete = 0;
    if (capacity < 2) return 0;
    static thread_local std::vector<Vec3> corners;
    corners.resize(static_cast<size_t>(capacity));
    nav::PathResult result = nav::PathResult::None;
    const int n = t.query->findPath(read3(a3), read3(b3), t.filter, corners.data(), capacity, &result);
    for (int i = 0; i < n; ++i) write3(outCorners + 3 * i, corners[static_cast<size_t>(i)]);
    *outComplete = result == nav::PathResult::Complete ? 1 : 0;
    return n;
}

// Server: puts an agent somewhere else at once (its path continues from there).
extern "C" ME_EXPORT int32_t meNavWarp(void* host, uint32_t entity, const float* position3) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->warp(entity, read3(position3));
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
extern "C" ME_EXPORT int32_t meNavRebuild(void* host, const float* center3, float radius) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    system->rebuild(read3(center3), radius);
    return 1;
}

extern "C" ME_EXPORT int32_t meNavIsAreaEnabled(void* host, uint32_t volume) {
    if (!host) return -1;
    auto* system = static_cast<MapInstance*>(host)->findSystem<NavigationSystem>();
    if (!system) return -1;
    return system->areaEnabled(volume) ? 1 : 0;
}
