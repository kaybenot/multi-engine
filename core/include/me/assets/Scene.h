#pragma once
// Scenes and prefabs: human-readable JSON, components and fields referenced by NAME (not by
// numeric id), so files survive adding/removing/reordering components in code. Unknown
// components or fields are skipped with a warning instead of failing the whole load.
//
//   { "version": 1,
//     "entities": [
//       { "components": {
//           "MultiEngine.Name":      { "text": "Goblin spawner" },
//           "MultiEngine.Transform": { "position": [10, 0, 5], "yaw": 0, ... },
//           "Game.Shared.Spawner":   { "Prefab": "a1b2c3d4e5f60718", "MaxAlive": 5 } } } ] }
//
// A prefab file is the same thing with exactly one entity.
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/world/World.h"

namespace me::scene {

inline constexpr int kVersion = 1;

// withIds: also store the entity id ("id"), so a reload can keep the same ids (editor undo,
// stable references between entities). Games loading a scene normally ignore stored ids.
nlohmann::json saveEntity(const World& world, EntityId entity, bool withId = false);
nlohmann::json saveWorld(const World& world, bool withIds = false);  // all entities, sorted by id

// Creates a new entity from saved data. Returns kInvalidEntity on malformed input.
// keepId: use the stored "id" if it is free (otherwise a new id is assigned).
EntityId loadEntity(World& world, const nlohmann::json& data, std::vector<std::string>* warnings = nullptr,
                    bool keepId = false);
// Adds every entity of a scene to `world`.
bool loadWorld(World& world, const nlohmann::json& scene, std::vector<EntityId>* created = nullptr,
               std::vector<std::string>* warnings = nullptr, bool keepIds = false);

// One field as it is written in scene files (numbers, [x, y, z], asset ids as hex text, ...), and
// back. setFieldValue returns false when the value does not fit the field (nothing is written).
nlohmann::json fieldValue(const FieldDesc& field, const uint8_t* fieldData);
bool setFieldValue(const FieldDesc& field, const nlohmann::json& value, uint8_t* fieldData);

bool readJson(const std::filesystem::path& path, nlohmann::json& out, std::string* error = nullptr);
bool writeJson(const std::filesystem::path& path, const nlohmann::json& data, std::string* error = nullptr);

// Prefab instantiation with a small cache (reloads a prefab when its file changes).
// Used by the server at run time (e.g. a C# spawner calling World.Instantiate).
EntityId instantiatePrefab(World& world, AssetDatabase& assets, AssetId prefab, Vec3 position, float yaw,
                           std::string* error = nullptr);

}  // namespace me::scene
