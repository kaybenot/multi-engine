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
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/world/World.h"

namespace me::scene {

// 2: physical light units (package me.rendering converts the lights of version 1 files).
// 3: Transform's yaw / pitch / roll became a rotation quaternion (converted by the core).
// 4: a Model's / Foliage's mesh and material of 0 mean "none" (package me.rendering turns the old 0, which
//    meant the cube and the mesh's own materials, into BuiltinMesh::Cube and BuiltinMaterial::DefaultLit).
inline constexpr int kVersion = 4;

// Converts the components of one saved entity ({"MultiEngine.PointLight": {...}, ...}) from
// version toVersion - 1 to toVersion. Packages register theirs when they are loaded; registering
// the same name twice keeps one.
using SceneUpgrader = std::function<void(nlohmann::json& components)>;
void registerSceneUpgrader(int toVersion, std::string name, SceneUpgrader upgrade);
// Brings a scene or prefab read from disk ({"version": n, "entities": [...]}) to kVersion. A
// file without a version counts as version 1. Done by readJson() for every scene-like file.
void upgradeScene(nlohmann::json& data);

// withIds: also store the entity id ("id"), so a reload can keep the same ids (editor undo,
// stable references between entities). Games loading a scene normally ignore stored ids.
// skipTransient: leave out what saved games do not keep (ComponentDesc::transient, kFieldTransient);
// scene files keep everything.
nlohmann::json saveEntity(const World& world, EntityId entity, bool withId = false, bool skipTransient = false);
nlohmann::json saveWorld(const World& world, bool withIds = false, bool skipTransient = false);  // all entities, sorted by id

// Creates a new entity from saved data. Returns kInvalidEntity on malformed input.
// keepId: use the stored "id" if it is free (otherwise a new id is assigned).
EntityId loadEntity(World& world, const nlohmann::json& data, std::vector<std::string>* warnings = nullptr,
                    bool keepId = false);
// Adds every entity of a scene to `world`.
bool loadWorld(World& world, const nlohmann::json& scene, std::vector<EntityId>* created = nullptr,
               std::vector<std::string>* warnings = nullptr, bool keepIds = false);

// The entities of a scene with their components as a world keeps them: made from the file on any thread (reading the
// text is nearly all of the work of loading a scene), then placed in a world on its own thread, which only copies.
// Knows the ids of components, so it belongs to the registry (finalized) it was made with.
class PreparedScene {
public:
    PreparedScene() = default;
    // Whether an entity of the file is wanted (a client's part, a server's part). Empty: every one.
    using Filter = std::function<bool(const nlohmann::json& entity)>;
    // warnings: what loadEntity() says about an entity; warningOf (optional) leaves some of them out.
    PreparedScene(const ComponentRegistry& registry, const nlohmann::json& scene, const Filter& wanted = {}, std::vector<std::string>* warnings = nullptr,
                  const std::function<bool(const nlohmann::json& entity, const std::string& warning)>& warningOf = {});

    size_t size() const { return entities_.size(); }
    // Like loadWorld(). keepIds: the stored ids where they are free. Otherwise every entity gets a new one, and what the
    // entities refer to in each other follows.
    std::vector<EntityId> place(World& world, bool keepIds) const;

private:
    struct Entity {
        EntityId stored = kInvalidEntity;
        uint32_t first = 0, count = 0;  // in components_
    };
    struct Component {
        ComponentId id = kInvalidComponent;
        size_t at = 0;  // in data_
    };
    std::vector<Entity> entities_;
    std::vector<Component> components_;
    std::vector<uint8_t> data_;
};

// One field as it is written in scene files (numbers, [x, y, z], asset ids as hex text, ...), and
// back. setFieldValue returns false when the value does not fit the field (nothing is written).
nlohmann::json fieldValue(const FieldDesc& field, const uint8_t* fieldData);
bool setFieldValue(const FieldDesc& field, const nlohmann::json& value, uint8_t* fieldData);

bool readJson(const std::filesystem::path& path, nlohmann::json& out, std::string* error = nullptr);
bool writeJson(const std::filesystem::path& path, const nlohmann::json& data, std::string* error = nullptr);

// A prefab is a small scene: its first entity is the root, the others usually hang on it with
// Attachment (a weapon, wheels, the parts of a building). Their stored ids ("id") only link them:
// loading gives them new ids and points every entity field inside the prefab (Attachment::parent, Joint::connected)
// to the new one.
// Returns the created entities, the root first.
std::vector<EntityId> loadPrefabEntities(World& world, const nlohmann::json& prefab, std::vector<std::string>* warnings = nullptr);
// An entity with everything attached to it (Attachment, at any depth) as a prefab: the root first, then its
// parts, with their ids, so loadPrefabEntities() rebuilds the whole thing in another world (a player's character
// with its weapon going to another map). `parts` (optional) gets the attached entities, without the root.
nlohmann::json saveEntityTree(const World& world, EntityId root, std::vector<EntityId>* parts = nullptr);
// Points the entity fields (kFieldEntity: Attachment::parent, Joint::connected, ...) of `created` from stored ids to
// the entities created for them. Ids of entities that were not stored with them stay as they are.
void remapEntityReferences(World& world, const std::vector<EntityId>& created, const std::unordered_map<EntityId, EntityId>& fromStored);

// Prefab instantiation with a small cache (reloads a prefab when its file changes).
// Used by the server at run time (e.g. a C# spawner calling World.Instantiate).
EntityId instantiatePrefab(World& world, AssetDatabase& assets, AssetId prefab, const WorldPosition& position, Quat rotation,
                           std::string* error = nullptr);

// Told about every prefab instantiatePrefab() placed (on the thread that placed it, any of the server's):
// the editor's Play mode records which prefabs the game spawns into which map, for the shader warm-up
// of that map in game builds (docs/design/pipeline-cache.md). nullptr: nobody is told.
using PrefabSpawnObserver = void (*)(const World& world, AssetId prefab);
void setPrefabSpawnObserver(PrefabSpawnObserver observer);

}  // namespace me::scene
