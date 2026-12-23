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

// host: MapInstance* (a server world, isServer != 0) or ClientHost*. layerMask: bit n = layer n.
// outHit7 = point xyz, normal xyz, distance; outEntity2 = whose body, whose collider. 1 = hit.
extern "C" ME_EXPORT int32_t mePhysicsRaycast(void* host, int32_t isServer, const float* origin3, const float* direction3, float maxDistance,
                                               uint32_t ignore, uint32_t layerMask, float* outHit7, uint32_t* outEntity2) {
    if (!host) return 0;
    PhysicsWorld* physics = isServer ? static_cast<MapInstance*>(host)->physics() : static_cast<ClientHost*>(host)->physics();
    RaycastHit hit;
    if (!physics || !physics->raycast({origin3[0], origin3[1], origin3[2]}, {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    const float values[7] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance};
    std::memcpy(outHit7, values, sizeof(values));
    outEntity2[0] = hit.entity;
    outEntity2[1] = hit.part;
    return 1;
}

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
extern "C" ME_EXPORT int32_t mePhysicsOverlapSphere(void* host, int32_t isServer, const float* center3, float radius, uint32_t ignore,
                                                     uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    return static_cast<int32_t>(physics->overlapSphere({center3[0], center3[1], center3[2]}, radius, out, static_cast<size_t>(capacity), ignore, layerMask));
}

// rotation4: x, y, z, w.
extern "C" ME_EXPORT int32_t mePhysicsOverlapBox(void* host, int32_t isServer, const float* center3, const float* halfExtents3, const float* rotation4,
                                                  uint32_t ignore, uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    return static_cast<int32_t>(physics->overlapBox({center3[0], center3[1], center3[2]}, {halfExtents3[0], halfExtents3[1], halfExtents3[2]},
                                                    Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]}, out, static_cast<size_t>(capacity), ignore,
                                                    layerMask));
}

// Like mePhysicsRaycast, with a sphere of `radius` moving along the ray. 1 = hit.
extern "C" ME_EXPORT int32_t mePhysicsSphereCast(void* host, int32_t isServer, const float* origin3, float radius, const float* direction3, float maxDistance,
                                                  uint32_t ignore, uint32_t layerMask, float* outHit7, uint32_t* outEntity2) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    RaycastHit hit;
    if (!physics || !physics->sphereCast({origin3[0], origin3[1], origin3[2]}, radius, {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    const float values[7] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance};
    std::memcpy(outHit7, values, sizeof(values));
    outEntity2[0] = hit.entity;
    outEntity2[1] = hit.part;
    return 1;
}

// ---- curves (Spline components): Splines in C#

namespace {
// The curve of an entity's spline and where that entity is; null when it has none.
std::shared_ptr<const SplineCurve> splineOf(void* host, int32_t isServer, uint32_t entity, Transform& at) {
    if (!host) return nullptr;
    const World& world = isServer ? static_cast<MapInstance*>(host)->world() : static_cast<ClientHost*>(host)->world();
    if (const auto* transform = world.get<Transform>(entity)) at = *transform;
    at.rotation = normalize(at.rotation);
    auto* physics = dynamic_cast<JoltPhysicsWorld*>(physicsOf(host, isServer));
    return physics ? physics->splineCurve(world, entity) : splineCurve(world, entity);
}
}  // namespace

// Its length in meters; 0 = the entity has no curve.
extern "C" ME_EXPORT float mePhysicsSplineLength(void* host, int32_t isServer, uint32_t entity) {
    Transform at;
    const auto curve = splineOf(host, isServer, entity, at);
    return curve ? curve->length() : 0.0f;
}

// The place `distance` meters along it, in world space: outPlace10 = position xyz, rotation xyzw (looking along the curve), tangent xyz. 1 = found.
extern "C" ME_EXPORT int32_t mePhysicsSplinePlace(void* host, int32_t isServer, uint32_t entity, float distance, float* outPlace10) {
    Transform at;
    const auto curve = splineOf(host, isServer, entity, at);
    if (!curve) return 0;
    const SplinePlace place = curve->at(distance);
    const Vec3 position = at.position + rotate(at.rotation, place.position), tangent = rotate(at.rotation, place.tangent);
    const Quat rotation = normalize(at.rotation * place.rotation());
    const float values[10] = {position.x, position.y, position.z, rotation.x, rotation.y, rotation.z, rotation.w, tangent.x, tangent.y, tangent.z};
    std::memcpy(outPlace10, values, sizeof(values));
    return 1;
}

// Meters along it to the place nearest to a point in world space; 0 without a curve.
extern "C" ME_EXPORT float mePhysicsSplineClosest(void* host, int32_t isServer, uint32_t entity, const float* point3) {
    Transform at;
    const auto curve = splineOf(host, isServer, entity, at);
    return curve ? curve->closest(rotate(conjugate(at.rotation), Vec3{point3[0], point3[1], point3[2]} - at.position)) : 0.0f;
}

namespace {
constexpr int32_t kHitFloats = 7;  // point xyz, normal xyz, distance
// The hits of a query into the arrays C# gives (hits: kHitFloats each).
int32_t writeHits(const std::vector<RaycastHit>& found, size_t n, float* hits, uint32_t* entities) {
    for (size_t i = 0; i < n; ++i) {
        const RaycastHit& h = found[i];
        const float values[kHitFloats] = {h.point.x, h.point.y, h.point.z, h.normal.x, h.normal.y, h.normal.z, h.distance};
        std::memcpy(hits + i * kHitFloats, values, sizeof(values));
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

// Every collider along a ray, nearest first: outHits7 and outEntities have room for `capacity` hits. Returns how many.
extern "C" ME_EXPORT int32_t mePhysicsRaycastAll(void* host, int32_t isServer, const float* origin3, const float* direction3, float maxDistance,
                                                  uint32_t ignore, uint32_t layerMask, float* outHits7, uint32_t* outEntities, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0) return 0;
    std::vector<RaycastHit>& found = hitBuffer(capacity);
    const size_t n = physics->raycastAll(vec3(origin3), vec3(direction3), maxDistance, found.data(), static_cast<size_t>(capacity), ignore, layerMask);
    return writeHits(found, n, outHits7, outEntities);
}

// A collider's shape moved along a ray. collider: MultiEngine.Collider, the same layout as me::Collider (colliderSize: checked).
extern "C" ME_EXPORT int32_t mePhysicsCastCollider(void* host, int32_t isServer, const void* collider, int32_t colliderSize, const float* position3,
                                                    const float* rotation4, const float* direction3, float maxDistance, uint32_t ignore, uint32_t layerMask,
                                                    float* outHits7, uint32_t* outEntities, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0 || colliderSize != static_cast<int32_t>(sizeof(Collider))) return 0;
    std::vector<RaycastHit>& found = hitBuffer(capacity);
    const size_t n = physics->castCollider(*static_cast<const Collider*>(collider), vec3(position3), Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]},
                                           vec3(direction3), maxDistance, found.data(), static_cast<size_t>(capacity), ignore, layerMask);
    return writeHits(found, n, outHits7, outEntities);
}

extern "C" ME_EXPORT int32_t mePhysicsOverlapCollider(void* host, int32_t isServer, const void* collider, int32_t colliderSize, const float* position3,
                                                       const float* rotation4, uint32_t ignore, uint32_t layerMask, uint32_t* out, int32_t capacity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    if (!physics || capacity <= 0 || colliderSize != static_cast<int32_t>(sizeof(Collider))) return 0;
    return static_cast<int32_t>(physics->overlapCollider(*static_cast<const Collider*>(collider), vec3(position3),
                                                         Quat{rotation4[0], rotation4[1], rotation4[2], rotation4[3]}, out, static_cast<size_t>(capacity),
                                                         ignore, layerMask));
}

// Server only, like the rest below. kind: me::BodyPush. point3: null = the center of mass.
extern "C" ME_EXPORT void mePhysicsPush(void* server, uint32_t entity, uint32_t kind, const float* value3, const float* point3) {
    PhysicsWorld* physics = physicsOf(server, 1);
    if (!physics || kind > static_cast<uint32_t>(BodyPush::AngularImpulse)) return;
    const Vec3 point = point3 ? vec3(point3) : Vec3{};
    physics->push(entity, static_cast<BodyPush>(kind), vec3(value3), point3 ? &point : nullptr);
}

extern "C" ME_EXPORT void mePhysicsExplode(void* server, const float* center3, float radius, float impulse, float lift, uint32_t ignore, uint32_t layerMask) {
    if (PhysicsWorld* physics = physicsOf(server, 1)) physics->explode(vec3(center3), radius, impulse, lift, ignore, layerMask);
}

extern "C" ME_EXPORT void mePhysicsSetSleeping(void* server, uint32_t entity, int32_t sleeping) {
    if (PhysicsWorld* physics = physicsOf(server, 1)) physics->setSleeping(entity, sleeping != 0);
}

// out11: mass, center of mass xyz, velocity xyz, angular velocity xyz, 1 = sleeping. 0: not a dynamic body (yet).
extern "C" ME_EXPORT int32_t mePhysicsBodyState(void* server, uint32_t entity, float* out11) {
    PhysicsWorld* physics = physicsOf(server, 1);
    BodyState s;
    if (!physics || !physics->bodyState(entity, s)) return 0;
    const float values[11] = {s.mass,       s.centerOfMass.x,    s.centerOfMass.y,    s.centerOfMass.z,    s.velocity.x, s.velocity.y,
                              s.velocity.z, s.angularVelocity.x, s.angularVelocity.y, s.angularVelocity.z, s.sleeping ? 1.0f : 0.0f};
    std::memcpy(out11, values, sizeof(values));
    return 1;
}
