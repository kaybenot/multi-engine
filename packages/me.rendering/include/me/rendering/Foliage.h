#pragma once
// Foliage: many copies of one mesh (grass, bushes, trees, rocks) drawn without an entity each. An
// entity with a Foliage component points at a .foliage file - the copies' positions, rotations and
// sizes, relative to the entity's position - and the renderer draws them as instances of one mesh
// (one draw call per mesh part). Streaming maps put one Foliage entity per cell (Static).
//
//   { "version": 1, "instances": [ [x, y, z, yaw, scale], ... ] }
//
// The editor makes them from selected entities that show the same model (Hierarchy > Convert to Foliage).
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "me/core/Types.h"

namespace me {

struct Foliage {
    uint64_t instances = 0;      // AssetId of the .foliage file
    uint64_t mesh = 0;           // AssetId of the model every instance shows (0 = none: nothing is drawn)
    uint64_t material = 0x4D45'0001'0000'0001ull;  // a material; BuiltinMaterial::DefaultLit = the model's own, else default lit (0 = none)
    float maxDistance = 300.0f;  // m from the camera; farther instances are not drawn (0 = always)
    uint32_t castShadows = 1;
};
inline constexpr const char* kFoliageName = "MultiEngine.Foliage";

struct FoliageInstance {
    Vec3 position;  // relative to the entity's position
    float yaw = 0.0f;
    float scale = 1.0f;
};

bool readFoliage(const std::filesystem::path& file, std::vector<FoliageInstance>& out, std::string* error = nullptr);
bool writeFoliage(const std::filesystem::path& file, const std::vector<FoliageInstance>& instances, std::string* error = nullptr);

}  // namespace me
