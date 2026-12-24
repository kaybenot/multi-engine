#pragma once
// Vegetation as a component (package me.vegetation): on the entity of a Terrain, it covers that terrain with the plants
// of a set (VegetationSet.h). The server and every client work out the same plants from it; none of them is an entity.
#include <cstdint>

#include "me/core/Export.h"

namespace me {

class ComponentRegistry;

struct Vegetation {
    uint64_t set = 0;           // AssetId of the .vegetation file
    uint64_t map = 0;           // AssetId of the .vegmap file with what was painted on this terrain (0: nothing)
    uint32_t seed = 1;          // other places for the same plants; neighbors with one seed continue each other
    float amount = 1.0f;        // 0..1: multiplies the amount of every plant
    float distance = 1.0f;      // multiplies the distances plants are drawn to
    uint32_t collision = 1;     // plants with collision have it on this terrain
};
inline constexpr const char* kVegetationName = "MultiEngine.Vegetation";

ME_EXPORT void registerVegetationComponents(ComponentRegistry& registry);

}  // namespace me
