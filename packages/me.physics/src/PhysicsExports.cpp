// The C functions the package's C# assembly (MultiEngine.Physics) calls with [DllImport("me.physics")].
// A package exposes its native code to C# this way: plain C entry points, plain data.
#include <cstring>

#include "me/core/Export.h"
#include "me/physics/JoltPhysics.h"
#include "me/physics/PhysicsWorld.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

using namespace me;

// host: MapInstance* (a server world, isServer != 0) or ClientHost*. layerMask: bit n = layer n.
// outHit7 = point xyz, normal xyz, distance. 1 = hit.
extern "C" ME_EXPORT int32_t mePhysicsRaycast(void* host, int32_t isServer, const float* origin3, const float* direction3, float maxDistance,
                                               uint32_t ignore, uint32_t layerMask, float* outHit7, uint32_t* outEntity) {
    if (!host) return 0;
    PhysicsWorld* physics = isServer ? static_cast<MapInstance*>(host)->physics() : static_cast<ClientHost*>(host)->physics();
    RaycastHit hit;
    if (!physics || !physics->raycast({origin3[0], origin3[1], origin3[2]}, {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    const float values[7] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance};
    std::memcpy(outHit7, values, sizeof(values));
    *outEntity = hit.entity;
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
                                                  uint32_t ignore, uint32_t layerMask, float* outHit7, uint32_t* outEntity) {
    PhysicsWorld* physics = physicsOf(host, isServer);
    RaycastHit hit;
    if (!physics || !physics->sphereCast({origin3[0], origin3[1], origin3[2]}, radius, {direction3[0], direction3[1], direction3[2]}, maxDistance, hit, ignore, layerMask))
        return 0;
    const float values[7] = {hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance};
    std::memcpy(outHit7, values, sizeof(values));
    *outEntity = hit.entity;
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
