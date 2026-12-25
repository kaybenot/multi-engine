// The C functions the package's C# assembly (MultiEngine.Physics) calls with [DllImport("me.physics")].
// A package exposes its native code to C# this way: plain C entry points, plain data.
#include <cstring>
#include <vector>

#include "me/core/Export.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsWorld.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

using namespace me;

namespace {
constexpr int32_t kHitFloats = 10;  // point (a WorldPosition), normal xyz, distance
void writeHit(const RaycastHit& h, float* out) {
    std::memcpy(out, &h.point, sizeof(h.point));
    const float values[4] = {h.normal.x, h.normal.y, h.normal.z, h.distance};
    std::memcpy(out + 6, values, sizeof(values));
}
}  // namespace

// Places in the world are WorldPositions here: six floats (origin6, center6, ...).

// host: MapInstance* (a server world, isServer != 0) or ClientHost*. layerMask: bit n = layer n.
// outHit10 = point xyz, normal xyz, distance; outEntity2 = whose body, whose collider. 1 = hit.
extern "C" ME_EXPORT int32_t mePhysicsRaycast(void* host, int32_t isServer, const float* origin6, const float* direction3, float maxDistance,
                                               uint32_t ignore, uint32_t layerMask, float* outHit10, uint32_t* outEntity2) {
    if (!host) return 0;
    PhysicsWorld* physics = isServer ? static_cast<MapInstance*>(host)->physics() : static_cast<ClientHost*>(host)->physics();
    RaycastHit hit;
    if (!physics || !physics->raycast(worldPosition(origin6), {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    writeHit(hit, outHit10);
    outEntity2[0] = hit.entity;
    outEntity2[1] = hit.part;
    return 1;
}

// The collision shape of a model, made in the background (hull: its convex hull); whether it is ready.
extern "C" ME_EXPORT void mePhysicsPreload(uint64_t mesh, int32_t hull) { preloadCollision(mesh, hull != 0); }
extern "C" ME_EXPORT int32_t mePhysicsIsLoaded(uint64_t mesh, int32_t hull) { return collisionLoaded(mesh, hull != 0) ? 1 : 0; }

// Server only: an impulse (N·s) on a dynamic body.
extern "C" ME_EXPORT void mePhysicsAddImpulse(void* server, uint32_t entity, const float* impulse3) {
    if (!server) return;
    if (PhysicsWorld* physics = static_cast<MapInstance*>(server)->physics()) physics->addImpulse(entity, {impulse3[0], impulse3[1], impulse3[2]});
}

namespace {
PhysicsWorld* physicsOf(void* host, int32_t isServer) {
    if (!host) return nullptr;
    return isServer ? static_cast<MapInstance*>(host)->physics() : static_cast<ClientHost*>(host)->physics();
}
}  // namespace

// Overlap queries: entity ids (sorted, each once) into out[0..capacity); returns how many were written.
extern "C" ME_EXPORT int32_t mePhysicsOverlapSphere(void* host, int32_t isServer, const float* center6, float radius, uint32_t ignore,
                                                     uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    return static_cast<int32_t>(physics->overlapSphere(worldPosition(center6), radius, out, static_cast<size_t>(capacity), ignore, layerMask));
}

// rotation4: x, y, z, w.
extern "C" ME_EXPORT int32_t mePhysicsOverlapBox(void* host, int32_t isServer, const float* center6, const float* halfExtents3, const float* rotation4,
                                                  uint32_t ignore, uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    return static_cast<int32_t>(physics->overlapBox(worldPosition(center6), {halfExtents3[0], halfExtents3[1], halfExtents3[2]},
                                                    Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]}, out, static_cast<size_t>(capacity), ignore,
                                                    layerMask));
}

// Like mePhysicsRaycast, with a sphere of `radius` moving along the ray. 1 = hit.
extern "C" ME_EXPORT int32_t mePhysicsSphereCast(void* host, int32_t isServer, const float* origin6, float radius, const float* direction3, float maxDistance,
                                                  uint32_t ignore, uint32_t layerMask, float* outHit10, uint32_t* outEntity2) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    RaycastHit hit;
    if (!physics || !physics->sphereCast(worldPosition(origin6), radius, {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    writeHit(hit, outHit10);
    outEntity2[0] = hit.entity;
    outEntity2[1] = hit.part;
    return 1;
}

namespace {
// The hits of a query into the arrays C# gives (hits: kHitFloats each).
int32_t writeHits(const std::vector<RaycastHit>& found, size_t n, float* hits, uint32_t* entities) {
    for (size_t i = 0; i < n; ++i) {
        const RaycastHit& h = found[i];
        writeHit(h, hits + i * kHitFloats);
        entities[2 * i] = h.entity;  // whose body, whose collider
        entities[2 * i + 1] = h.part;
    }
    return static_cast<int32_t>(n);
}
std::vector<RaycastHit>& hitBuffer(int32_t capacity) {
    thread_local std::vector<RaycastHit> buffer;  // no allocation per query once it has grown
    if (buffer.size() < static_cast<size_t>(capacity)) buffer.resize(static_cast<size_t>(capacity));
    return buffer;
}
Vec3 vec3(const float* v) { return {v[0], v[1], v[2]}; }
}  // namespace

// Every collider along a ray, nearest first: outHits10 and outEntities have room for `capacity` hits. Returns how many.
extern "C" ME_EXPORT int32_t mePhysicsRaycastAll(void* host, int32_t isServer, const float* origin6, const float* direction3, float maxDistance,
                                                  uint32_t ignore, uint32_t layerMask, float* outHits10, uint32_t* outEntities, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    std::vector<RaycastHit>& found = hitBuffer(capacity);
    const size_t n = physics->raycastAll(worldPosition(origin6), vec3(direction3), maxDistance, found.data(), static_cast<size_t>(capacity), ignore, layerMask);
    return writeHits(found, n, outHits10, outEntities);
}

// A collider's shape moved along a ray. collider: MultiEngine.Collider, the same layout as me::Collider (colliderSize: checked).
extern "C" ME_EXPORT int32_t mePhysicsCastCollider(void* host, int32_t isServer, const void* collider, int32_t colliderSize, const float* position6,
                                                    const float* rotation4, const float* direction3, float maxDistance, uint32_t ignore, uint32_t layerMask,
                                                    float* outHits10, uint32_t* outEntities, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0 || colliderSize != static_cast<int32_t>(sizeof(Collider))) return 0;
    std::vector<RaycastHit>& found = hitBuffer(capacity);
    const size_t n = physics->castCollider(*static_cast<const Collider*>(collider), worldPosition(position6), Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]},
                                           vec3(direction3), maxDistance, found.data(), static_cast<size_t>(capacity), ignore, layerMask);
    return writeHits(found, n, outHits10, outEntities);
}

extern "C" ME_EXPORT int32_t mePhysicsOverlapCollider(void* host, int32_t isServer, const void* collider, int32_t colliderSize, const float* position6,
                                                       const float* rotation4, uint32_t ignore, uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0 || colliderSize != static_cast<int32_t>(sizeof(Collider))) return 0;
    return static_cast<int32_t>(physics->overlapCollider(*static_cast<const Collider*>(collider), worldPosition(position6),
                                                         Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]}, out, static_cast<size_t>(capacity),
                                                         ignore, layerMask));
}

// Server only, like the rest below. kind: me::BodyPush. point6: null = the center of mass.
extern "C" ME_EXPORT void mePhysicsPush(void* server, uint32_t entity, uint32_t kind, const float* value3, const float* point6) {
    PhysicsWorld* physics = physicsOf(server, 1);
    if (!physics || kind > static_cast<uint32_t>(BodyPush::AngularImpulse)) return;
    const WorldPosition point = point6 ? worldPosition(point6) : WorldPosition{};
    physics->push(entity, static_cast<BodyPush>(kind), vec3(value3), point6 ? &point : nullptr);
}

extern "C" ME_EXPORT void mePhysicsExplode(void* server, const float* center6, float radius, float impulse, float lift, uint32_t ignore, uint32_t layerMask) {
    if (PhysicsWorld* physics = physicsOf(server, 1)) physics->explode(worldPosition(center6), radius, impulse, lift, ignore, layerMask);
}

extern "C" ME_EXPORT void mePhysicsSetSleeping(void* server, uint32_t entity, int32_t sleeping) {
    if (PhysicsWorld* physics = physicsOf(server, 1)) physics->setSleeping(entity, sleeping != 0);
}

// out14: mass, center of mass (a WorldPosition), velocity xyz, angular velocity xyz, 1 = sleeping. 0: not a dynamic body (yet).
extern "C" ME_EXPORT int32_t mePhysicsBodyState(void* server, uint32_t entity, float* out14) {
    PhysicsWorld* physics = physicsOf(server, 1);
    BodyState s;
    if (!physics || !physics->bodyState(entity, s)) return 0;
    const Vec3 v = s.velocity, w = s.angularVelocity;
    const float values[7] = {v.x, v.y, v.z, w.x, w.y, w.z, s.sleeping ? 1.0f : 0.0f};
    out14[0] = s.mass;
    std::memcpy(out14 + 1, &s.centerOfMass, sizeof(s.centerOfMass));
    std::memcpy(out14 + 7, values, sizeof(values));
    return 1;
}
