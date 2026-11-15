// The C functions the package's C# assembly (MultiEngine.Physics) calls with [DllImport("me.physics")].
// A package exposes its native code to C# this way: plain C entry points, plain data.
#include <cstring>

#include "me/core/Export.h"
#include "me/physics/PhysicsWorld.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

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
