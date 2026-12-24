#pragma once
// Where plants stand. The ground is a grid of squares of Plant::spacing, counted from the world's origin; every square
// is one place, and everything about it - where in the square, whether it is taken, the plant's size and turn - comes
// from random numbers made of the plant's id, the square and the seed. So a place has the same plant on the server, on
// every client and in the editor, whatever part of the world is asked for and in whatever order, neighboring terrains
// continue each other, and a plant has a name (PlantKey) without being stored anywhere.
#include <cstdint>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/core/Types.h"

namespace me {

class TerrainData;
class TerrainMaterial;
class VegetationSet;
class VegetationMap;
struct Vegetation;

// Which plant of a terrain: the kind and its square.
struct PlantKey {
    uint32_t plant = 0;  // Plant::id
    int32_t x = 0, z = 0;
    bool operator==(const PlantKey&) const = default;
};

struct PlantInstance {
    Vec3 position;       // m from the terrain's corner, on the ground (sunk by Plant::sink)
    Quat rotation;
    float scale = 1.0f;
    float order = 0.0f;  // 0..1: far away, only those below the share that is drawn are
    uint32_t color = 0xFFFFFFFFu;  // sRGB RGBA8
    int32_t x = 0, z = 0;  // PlantKey
};

// Everything that decides where plants stand on one terrain. The pointers must stay valid during the call.
struct ScatterInput {
    const TerrainData* terrain = nullptr;  // or a coarser copy of it
    const TerrainMaterial* material = nullptr;
    const VegetationSet* set = nullptr;
    const VegetationMap* map = nullptr;    // nullptr: nothing painted
    Vec3 origin;                           // the terrain's corner in the world
    uint32_t seed = 1;
    float amount = 1.0f;
};

// The part of a terrain a call is about, in m from its corner: x0 <= x < x1.
struct ScatterRect {
    float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
};

// Appends the plants of set->plants[plant] in the rectangle, ordered by PlantInstance::order. Thread safe.
ME_EXPORT void scatterPlants(const ScatterInput& in, uint32_t plant, const ScatterRect& rect, std::vector<PlantInstance>& out);

}  // namespace me
