// The C functions the package's C# assembly (MultiEngine.Water) calls with [DllImport("me.water")].
#include <cstring>

#include "me/core/Export.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/water/WaterSimulation.h"

using namespace me;

// The water's clock: the server's time (clients: at the interpolated render tick).
extern "C" ME_EXPORT double meWaterTime(void* host, int32_t isServer) {
    if (!host) return 0.0;
    return isServer ? static_cast<MapInstance*>(host)->time() : static_cast<ClientHost*>(host)->renderTime();
}

// out9: height, normal xyz, current xyz, depth, entity (as float bits). 1 = water found.
extern "C" ME_EXPORT int32_t meWaterSample(void* host, int32_t isServer, const float* position3, double time, float* out8, uint32_t* outEntity) {
    if (!host) return 0;
    World& world = isServer ? static_cast<MapInstance*>(host)->world() : static_cast<ClientHost*>(host)->world();
    if (time < 0.0) time = meWaterTime(host, isServer);
    const WaterSample s = sampleWater(world, {position3[0], position3[1], position3[2]}, time);
    if (!s.found) return 0;
    const float values[8] = {s.height, s.normal.x, s.normal.y, s.normal.z, s.current.x, s.current.y, s.current.z, s.depth};
    std::memcpy(out8, values, sizeof(values));
    *outEntity = static_cast<uint32_t>(s.entity);
    return 1;
}
