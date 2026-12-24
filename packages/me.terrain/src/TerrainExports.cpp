// The C functions the package's C# assembly (MultiEngine.Terrain) calls with [DllImport("me.terrain")].
#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/terrain/TerrainChanges.h"
#include "me/terrain/TerrainStore.h"

using namespace me;

namespace {
World* worldOf(void* host, int32_t isServer) {
    if (!host) return nullptr;
    (void)isServer;
    return &worldHostOf(host)->hostWorld();
}
}  // namespace

// out8: height, normal xyz, slope (degrees), weight of the strongest layer, hole (0/1), 0.
// outInfo: entity, strongest layer. 1 = a terrain is there.
extern "C" ME_EXPORT int32_t meTerrainSample(void* host, int32_t isServer, const float* position3, int32_t withLayers, float* out8,
                                              uint32_t* outInfo2) {
    World* world = worldOf(host, isServer);
    if (!world) return 0;
    const TerrainSample s = sampleTerrain(*world, {position3[0], position3[1], position3[2]}, withLayers != 0);
    if (!s.found) return 0;
    const float values[8] = {s.height, s.normal.x, s.normal.y, s.normal.z, s.slope, s.weights[s.layer], s.hole ? 1.0f : 0.0f, 0.0f};
    std::memcpy(out8, values, sizeof(values));
    outInfo2[0] = s.entity;
    outInfo2[1] = s.layer;
    return 1;
}

// Starts loading the terrains around a point. 1 = all of them are in memory.
extern "C" ME_EXPORT int32_t meTerrainLoad(void* host, int32_t isServer, const float* position3, float reach) {
    World* world = worldOf(host, isServer);
    return !world || loadTerrains(*world, {position3[0], position3[1], position3[2]}, reach) ? 1 : 0;
}

// The 16 layer weights at a position (0 = no terrain).
extern "C" ME_EXPORT int32_t meTerrainWeights(void* host, int32_t isServer, const float* position3, float* out16) {
    World* world = worldOf(host, isServer);
    if (!world) return 0;
    const TerrainSample s = sampleTerrain(*world, {position3[0], position3[1], position3[2]}, true);
    if (!s.found) return 0;
    std::memcpy(out16, s.weights, sizeof(s.weights));
    return 1;
}

// The name of a layer of the terrain entity's material (UTF-8, zero terminated). Returns its length, -1 if none.
extern "C" ME_EXPORT int32_t meTerrainLayerName(void* host, int32_t isServer, uint32_t entity, int32_t layer, char* buffer, int32_t capacity) {
    World* world = worldOf(host, isServer);
    if (!world || layer < 0 || capacity <= 0) return -1;
    const ComponentId terrainId = world->registry().idOf(kTerrainName);
    if (const auto* t = terrainId != kInvalidComponent ? static_cast<const Terrain*>(world->get(terrainId, entity)) : nullptr) {
        auto m = TerrainStore::instance().material(t->material);
        if (static_cast<size_t>(layer) >= m->layers.size()) return -1;
        const std::string& name = m->layers[static_cast<size_t>(layer)].name;
        const int32_t n = std::min<int32_t>(static_cast<int32_t>(name.size()), capacity - 1);
        std::memcpy(buffer, name.data(), static_cast<size_t>(n));
        buffer[n] = 0;
        return n;
    }
    return -1;
}

// A ray against the terrains only. out4: point xyz, distance; outEntity. 1 = hit.
extern "C" ME_EXPORT int32_t meTerrainRaycast(void* host, int32_t isServer, const float* origin3, const float* direction3, float maxDistance,
                                               float* out4, uint32_t* outEntity) {
    World* world = worldOf(host, isServer);
    if (!world) return 0;
    const Vec3 o{origin3[0], origin3[1], origin3[2]};
    Vec3 d{direction3[0], direction3[1], direction3[2]};
    const float len = std::sqrt(lengthSq(d));
    if (len < 1e-8f) return 0;
    d = d * (1.0f / len);
    float t = 0.0f;
    uint32_t e = 0;
    if (!raycastTerrain(*world, o, d, maxDistance, t, e)) return 0;
    const Vec3 p = o + d * t;
    out4[0] = p.x;
    out4[1] = p.y;
    out4[2] = p.z;
    out4[3] = t;
    *outEntity = e;
    return 1;
}

// Changes the ground (TerrainEdit::Kind). values4: radius, softness, amount, 0. Returns the m3 (or m2) changed; NaN: not a server.
extern "C" ME_EXPORT float meTerrainEdit(void* host, int32_t kind, const float* position3, const float* values4, int32_t layer) {
    WorldHost* h = worldHostOf(host);
    if (!h || !h->hostIsServer()) return std::nanf("");
    auto* changes = h->findHostSystem<TerrainChanges>();
    if (!changes || kind < 0 || kind > static_cast<int32_t>(TerrainEdit::Kind::Restore)) return 0.0f;
    TerrainEdit e;
    e.kind = static_cast<TerrainEdit::Kind>(kind);
    e.position = {position3[0], position3[1], position3[2]};
    e.radius = values4[0];
    e.softness = values4[1];
    e.amount = values4[2];
    e.layer = layer;
    return changes->edit(h->hostWorld(), e);
}
