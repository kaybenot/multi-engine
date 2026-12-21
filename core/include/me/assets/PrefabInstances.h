#pragma once
// Prefab instances: entities in a scene (or in another prefab: nested prefabs) that stay linked to the prefab they
// were placed from. A change to the prefab reaches every instance, except the values the instance changed itself
// (its overrides). Design: docs/design/nested-prefabs.md.
//
// Scenes stay self-contained: an instance's entities are stored in full, as before, so the game, the server and
// the streaming cells load them without knowing about prefabs. The link is editor data, next to the entity's
// folder:
//
//   { "id": 12,
//     "components": { ... the values as they are ... },
//     "editor": { "prefab": { "asset": "a1b2c3d4e5f60718",   the prefab
//                             "source": 3,                   the entity's stored id inside the prefab file
//                             "instance": 12,                the instance's root in this file (the root names itself)
//                             "overrides": ["MultiEngine.Transform.scale", "Game.Health.Max"],
//                             "added": ["Game.Loot"],        components the instance added
//                             "removed": ["Game.Patrol"],    the prefab's components the instance removed
//                             "removedParts": [5] } } }      (root only) prefab entities deleted from this instance
//
// Older files wrote "prefab": "<asset id>" (a copy, no link): read as a plain entity that remembers its prefab.
//
// The lists are worked out by comparing an instance with its prefab (updatePrefabOverrides), whenever the editor
// saves; syncPrefabInstances then rebuilds the instances from the prefab's current content, keeping what the lists
// name. Everything here works on scene JSON, so the same code updates the open scene, files on disk and the copies
// in a game build.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/world/World.h"

namespace me::scene {

struct PrefabLink {
    AssetId asset = 0;
    EntityId source = kInvalidEntity;    // the entity's stored id in the prefab
    EntityId instance = kInvalidEntity;  // the instance's root in this scene
    std::vector<std::string> overrides;  // "Component.field"
    std::vector<std::string> added;      // components only the instance has
    std::vector<std::string> removed;    // the prefab's components the instance removed
    std::vector<EntityId> removedParts;  // (root) prefab entities deleted from this instance
    bool linked() const { return asset != 0 && instance != kInvalidEntity; }
};

// entity["editor"]["prefab"], when it is a link (an object). The legacy string gives nullopt.
std::optional<PrefabLink> readPrefabLink(const nlohmann::json& entity);
void writePrefabLink(nlohmann::json& entity, const PrefabLink& link);
nlohmann::json prefabLinkToJson(const PrefabLink& link);
std::optional<PrefabLink> prefabLinkFromJson(const nlohmann::json& link);
// Removes the link (the entity becomes a plain copy that no longer follows the prefab).
void removePrefabLink(nlohmann::json& entity);

// A prefab's resolved content ({"entities": [...]}: every entity with an "id", the root first, nested instances
// up to date), or nullptr when the prefab is missing or unreadable.
using PrefabSource = std::function<const nlohmann::json*(AssetId)>;

// Two saved field values, numbers compared with the precision of a float (a file's 0.1 and a float field's 0.1f
// are the same value).
bool prefabValuesEqual(const nlohmann::json& a, const nlohmann::json& b);

// partial: the scene holds only part of its entities (some cells of a streaming map): an instance part that is not
// there may be in a cell that is not loaded, so nothing is created, recorded as removed or unlinked for its absence.
struct PrefabSyncOptions {
    bool partial = false;
};

// Works out every instance's lists (overrides, added, removed, removedParts) by comparing it with its prefab.
// Also unlinks entities whose instance root is gone and second copies of one prefab entity in an instance.
void updatePrefabOverrides(nlohmann::json& scene, const PrefabSource& prefabs, PrefabSyncOptions options = {});

struct PrefabSyncResult {
    bool changed = false;
    int instances = 0;   // instances looked at
    int updated = 0;     // entities whose components changed
    int created = 0;     // parts the prefab gained
    int deleted = 0;     // parts the prefab lost
    std::vector<std::string> warnings;
};
// Rebuilds every instance from its prefab's current content, keeping the instance's overrides and the lists'
// changes. `only`: just the instances of these prefabs (empty: all).
PrefabSyncResult syncPrefabInstances(nlohmann::json& scene, const PrefabSource& prefabs, PrefabSyncOptions options = {},
                                     const std::unordered_set<AssetId>& only = {});

// Adds a new instance of a prefab (its resolved content) to a scene: its entities with free ids, linked, the parts
// hanging on the new entities. Returns their ids, the root first.
std::vector<EntityId> addPrefabInstance(nlohmann::json& scene, AssetId asset, const nlohmann::json& prefab);

// The prefabs a file links to directly (its instances), without repeats.
std::vector<AssetId> linkedPrefabs(const nlohmann::json& scene);

// The entity ids of an instance in a scene: its root first.
std::vector<EntityId> prefabInstanceMembers(const nlohmann::json& scene, EntityId root);
// Clears an instance's lists: the next syncPrefabInstances() makes it the prefab again (except where it stands).
void clearPrefabOverrides(nlohmann::json& scene, EntityId root);
// Unlinks every entity of an instance.
void unpackPrefabInstance(nlohmann::json& scene, EntityId root);

// "Apply to prefab": writes one field's value into a prefab file's entity with stored id `source`. When that
// entity is itself an instance of a nested prefab, the field becomes one of its overrides there.
bool setPrefabFieldValue(nlohmann::json& prefab, EntityId source, const std::string& component, const std::string& field,
                         const nlohmann::json& value);
// The same for a whole component (added to the prefab's entity, or replaced), and for removing one.
bool setPrefabComponent(nlohmann::json& prefab, EntityId source, const std::string& component, const nlohmann::json& fields);
bool removePrefabComponent(nlohmann::json& prefab, EntityId source, const std::string& component);

// Puts the root of a prefab file first (loading treats the first entity as the root): `root` when it is there,
// otherwise the first entity that is not attached to another.
void putPrefabRootFirst(nlohmann::json& prefab, EntityId root);

// Reads prefab files and resolves them: nested instances brought up to date, every entity given a stable "id".
// Keeps what it read until the file changes (changedOnDisk) or forget() is called.
class PrefabLibrary {
public:
    using Locate = std::function<std::filesystem::path(AssetId)>;  // a prefab's file; empty: not a prefab
    // Called on a freshly read prefab's entities before use (the editor fills in every field from its registry,
    // so comparisons see the same values a saved instance has).
    using Normalize = std::function<void(nlohmann::json& prefab)>;

    explicit PrefabLibrary(Locate locate, Normalize normalize = {});

    const nlohmann::json* get(AssetId prefab);
    PrefabSource source() {
        return [this](AssetId id) { return get(id); };
    }
    // Reads the prefab again next time, and every cached prefab that nests it.
    void forget(AssetId prefab);
    void forgetAll() { cache_.clear(); }
    // The cached prefabs whose file changed since it was read.
    std::vector<AssetId> changedOnDisk() const;
    // `outer` is `inner` or contains an instance of it at any depth (placing inner into outer would loop).
    bool nests(AssetId outer, AssetId inner);
    // The last problem (a loop between prefabs, an unreadable file).
    const std::string& lastError() const { return error_; }

private:
    struct Entry {
        nlohmann::json data;
        std::filesystem::file_time_type time{};
        std::filesystem::path file;
        std::vector<AssetId> nested;
        bool ok = false;
    };
    Locate locate_;
    Normalize normalize_;
    std::unordered_map<AssetId, Entry> cache_;
    std::unordered_set<AssetId> resolving_;
    std::string error_;
};

// Brings the instances in one file up to date (a .scene or a .prefab; one .cell of a streaming map with `partial`)
// with the lists stored in it, and writes it back when anything changed.
PrefabSyncResult syncPrefabInstancesInFile(const std::filesystem::path& file, PrefabLibrary& prefabs, PrefabSyncOptions options = {},
                                           std::string* error = nullptr);

}  // namespace me::scene
