#pragma once
// Terrains that a game makes from a recipe instead of reading a .terrain file of the project: the same recipe is the
// same ground on every computer. The id that comes back goes into Terrain::data and works like any other: the files
// (heights, coarser copies, collision) are made when the first of them is read and kept in a cache folder
// (me/assets/GeneratedAssets.h).
#include <cstdint>
#include <string>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

struct TerrainRecipe {
    std::string generator;      // TerrainGenerator::type, e.g. "me.terrain.graph"
    uint64_t source = 0;        // what it generates from, e.g. a .terraingraph file
    uint32_t seed = 1;
    Vec3 origin;                // world position of the terrain's corner
    float size = 1024.0f;       // m per side
    uint32_t resolution = 1025; // height samples per side (2^k + 1)
    uint32_t paintResolution = 0;  // texels per side for a material whose rules read masks (0: resolution - 1)
    uint64_t material = 0;      // the material those rules are of
    // m above the origin: heights are kept in 65536 steps between these and cut off beyond them. Terrains side by
    // side need the same two, or their edges differ by a step.
    float minHeight = -500.0f, maxHeight = 1500.0f;
};

// The id of the recipe's terrain: made known, nothing is generated yet. 0: there is no such source or generator.
// The id changes with everything in the recipe and with the contents of the source (and of a material with mask rules).
ME_EXPORT uint64_t generatedTerrain(const TerrainRecipe& recipe, std::string* error = nullptr);
// Makes its files now if they are not there (any thread). False: it cannot be generated.
ME_EXPORT bool makeGeneratedTerrain(uint64_t asset, std::string* error = nullptr);
// Gives back an id: once for every generatedTerrain() that returned it. When nobody has it any more it is forgotten (its
// files stay for the next time).
ME_EXPORT void forgetGeneratedTerrain(uint64_t asset);

struct TerrainInfo;
// What is known of a generated terrain before it is made. False: not a generated one.
ME_EXPORT bool generatedTerrainInfo(uint64_t asset, TerrainInfo& out);

}  // namespace me
