// The C functions the package's C# assembly (MultiEngine.Vegetation) calls with [DllImport("me.vegetation")].
#include <algorithm>
#include <cstring>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/vegetation/VegetationStore.h"

using namespace me;

// The plant nearest to a place. out8: position xyz, rotation xyzw, scale. outInfo4: terrain entity, plant id, square x and z.
// outMesh: the model's asset id. name: UTF-8, zero terminated, cut to the capacity. 1 = found.
extern "C" ME_EXPORT int32_t meVegetationNear(void* host, const float* position3, float radius, int32_t collidingOnly, float* out8, int32_t* outInfo4,
                                              uint64_t* outMesh, char* name, int32_t capacity) {
    if (!host || capacity <= 0) return 0;
    const PlantHit hit = plantNear(worldHostOf(host)->hostWorld(), {position3[0], position3[1], position3[2]}, radius, collidingOnly != 0);
    if (!hit.found) return 0;
    const float values[8] = {hit.position.x, hit.position.y, hit.position.z, hit.rotation.x, hit.rotation.y, hit.rotation.z, hit.rotation.w, hit.scale};
    std::memcpy(out8, values, sizeof(values));
    const int32_t info[4] = {static_cast<int32_t>(hit.entity), static_cast<int32_t>(hit.key.plant), hit.key.x, hit.key.z};
    std::memcpy(outInfo4, info, sizeof(info));
    *outMesh = hit.mesh;
    const size_t n = std::min(hit.name.size(), static_cast<size_t>(capacity) - 1);
    std::memcpy(name, hit.name.data(), n);
    name[n] = 0;
    return 1;
}
