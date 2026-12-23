#pragma once
// The terrains of a world without their data: which entity is where, how large, between what heights. A world
// of thousands of terrains side by side is listed, searched and culled with this; only the terrains somebody
// needs are loaded (TerrainStore.h).
#include <cstdint>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainStore.h"

namespace me {

class World;

struct TerrainTile {
    uint32_t entity = 0;
    Vec3 origin;  // world position of the corner
    Terrain terrain;
    TerrainInfo info;
    bool contains(float x, float z) const { return x >= origin.x && z >= origin.z && x <= origin.x + info.size && z <= origin.z + info.size; }
    // m on the ground plane from a point to the terrain's square (0: over it).
    float distance(Vec3 p) const;
};

// Every terrain of the world, in entity order (missing files are left out).
ME_EXPORT std::vector<TerrainTile> terrainTiles(const World& world);
// The terrain whose square contains x / z: the first one in entity order. Fast in a world of any size (an index
// per world and thread, made again when terrains come, go or move).
ME_EXPORT bool terrainTileAt(const World& world, float x, float z, TerrainTile& out);

}  // namespace me
