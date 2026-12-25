// The C functions the package's C# assembly (MultiEngine.Vegetation) calls with [DllImport("me.vegetation")].
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"
#include "me/vegetation/PlacedPlants.h"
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

// ---- plants a game places itself (Managed/Plants.cs)

namespace {

// The same bytes as Plants.Look in C#.
struct LookFromGame {
    uint64_t mesh, material;
    float drawDistance, shadowDistance, flatDistance, wind;
    float collisionRadius, collisionHeight;
    // grass
    float spacing, amount, height, width, bend, scaleMin, scaleMax, slopeMax, followGround;
    uint32_t blades, colorA, colorB;
};
static_assert(sizeof(LookFromGame) == 88);

float finiteOr(float v, float otherwise) { return std::isfinite(v) ? v : otherwise; }

Plant plantOf(const LookFromGame& look, PlantKind kind, const char* name) {
    Plant p;
    p.id = 1;  // (what tells patches apart is the seed)
    p.kind = kind;
    p.name = name ? name : "";
    p.mesh = look.mesh;
    p.material = look.material;
    p.drawDistance = finiteOr(look.drawDistance, 0.0f);
    p.shadowDistance = finiteOr(look.shadowDistance, 0.0f);
    p.impostorDistance = finiteOr(look.flatDistance, 0.0f);
    p.wind = finiteOr(look.wind, 0.0f);
    p.collisionRadius = std::max(finiteOr(look.collisionRadius, 0.0f), 0.0f);
    p.collisionHeight = std::max(finiteOr(look.collisionHeight, 0.0f), 0.0f);
    p.collision = kind == PlantKind::Model && p.collisionRadius > 0.0f;
    if (kind == PlantKind::Model) return p;
    p.spacing = finiteOr(look.spacing, 0.0f) > 0.0f ? std::max(look.spacing, 0.01f) : 0.0f;  // (0: refused)
    p.amount = std::clamp(finiteOr(look.amount, 0.0f), 0.0f, 1.0f);
    p.bladeHeight = std::max(finiteOr(look.height, 0.0f), 0.0f);
    p.bladeWidth = std::max(finiteOr(look.width, 0.0f), 0.0f);
    p.bend = finiteOr(look.bend, 0.0f);
    p.scaleMin = std::max(finiteOr(look.scaleMin, 1.0f), 0.0f);
    p.scaleMax = std::max(finiteOr(look.scaleMax, 1.0f), p.scaleMin);
    p.slopeMax = finiteOr(look.slopeMax, 90.0f);
    p.align = std::clamp(finiteOr(look.followGround, 0.0f), 0.0f, 1.0f);
    p.blades = std::max(look.blades, 1u);
    p.colorA = look.colorA;
    p.colorB = look.colorB;
    return p;
}

}  // namespace

// The name of the patch, 0: nothing was placed.
extern "C" ME_EXPORT uint64_t meVegetationPlace(void* host, uint32_t entity, const void* look, const char* name, const void* places, int32_t count) {
    if (!host || !look || !places || count <= 0) return 0;
    return PlacedPlants::instance().add(worldHostOf(host)->hostWorld(), entity, plantOf(*static_cast<const LookFromGame*>(look), PlantKind::Model, name),
                                        {static_cast<const PlantPlace*>(places), static_cast<size_t>(count)});
}

// ground3: x and z of the first sample, m between samples. amounts: nullptr or as many as heights.
extern "C" ME_EXPORT uint64_t meVegetationPlaceGrass(void* host, uint32_t entity, const void* look, const float* ground3, int32_t columns, int32_t rows, const float* heights,
                                                     const float* amounts, uint32_t seed) {
    if (!host || !look || !ground3 || !heights || columns < 2 || rows < 2) return 0;
    const size_t samples = static_cast<size_t>(columns) * static_cast<size_t>(rows);
    GroundGrid ground{ground3[0], ground3[1], ground3[2], static_cast<uint32_t>(columns), static_cast<uint32_t>(rows), {heights, heights + samples}, {}};
    if (amounts) ground.amounts.assign(amounts, amounts + samples);
    return PlacedPlants::instance().addGrass(worldHostOf(host)->hostWorld(), entity, plantOf(*static_cast<const LookFromGame*>(look), PlantKind::Grass, "Grass"), std::move(ground), seed);
}

extern "C" ME_EXPORT int32_t meVegetationRemovePlaced(uint64_t patch) { return PlacedPlants::instance().remove(patch) ? 1 : 0; }
extern "C" ME_EXPORT int32_t meVegetationHasPlaced(uint64_t patch) { return PlacedPlants::instance().has(patch) ? 1 : 0; }
