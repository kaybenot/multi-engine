#pragma once
// Prefab instances in the editor (PrefabEditing.cpp, docs/design/nested-prefabs.md): the open scene and every scene and
// prefab file follow a prefab that changed, and an instance's overrides are reverted or written into its prefab.
//
// The format and the rules of instances are me/assets/PrefabInstances.h. This service draws nothing: the Inspector shows an
// instance and asks for what the user picked.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/PrefabInstances.h"
#include "me/core/Types.h"

namespace me {
struct Project;
}

namespace me::editor {

class EditorContext;
class PlayService;
class SceneService;
class SelectionService;

class PrefabService {
public:
    PrefabService(EditorContext& editor, SceneService& scenes, SelectionService& selection, PlayService& play);
    struct Host {
        std::function<const Project*()> project;  // the open project (null on the start screen, also while one opens)
        std::function<void(const std::filesystem::path& file)> fileWritten;  // applyOverrides() changed a prefab file
    };
    void setHost(Host host) { host_ = std::move(host); }

    // Prefabs as they resolve: nested ones brought up to date, every field of the components the editor knows.
    scene::PrefabLibrary& library() { return library_; }

    // ---- prefab files changed
    // Written by the editor, or on disk: the open scene and every scene and prefab file that holds instances of them
    // follow, nested prefabs first.
    void changed(const std::vector<AssetId>& prefabs);
    void updateAll();          // Assets > Update Prefab Instances
    void checkFiles(float dt);  // now and then: prefab files changed outside the editor
    uint64_t revision() const { return revision_; }  // goes up when instances followed their prefabs

    // ---- an instance in the open scene
    // The prefab entity an entity of the scene was placed from (its resolved components), or nullptr.
    const nlohmann::json* sourceOf(EntityId e);
    // Changes the lists of overrides of an instance's entity (or of all its entities) and rebuilds the instance: what the
    // lists no longer name comes back from the prefab.
    void editOverrides(EntityId e, bool wholeInstance, const std::function<void(scene::PrefabLink& link, bool root)>& edit);
    // Writes an instance's override into its prefab file: a field (component + field), a component the instance added
    // (field empty) or removed (remove). wholeInstance with an empty component: every override.
    bool applyOverrides(EntityId e, const std::string& component, const std::string& field, bool remove, bool wholeInstance = false);
    // False: a link between the scene's entities, which cannot be written into a prefab.
    static bool appliable(const std::string& component, const std::string& field);
    static bool splitPath(const std::string& path, std::string& component, std::string& field);  // "Game.Health.hp"
    void unpack(EntityId e);  // plain entities that no longer follow the prefab

private:
    // A prefab's entities with every field of the components the editor knows (instances compare against it).
    void normalize(nlohmann::json& prefab) const;
    // The files under Assets/ with instances of `changed` (all prefabs when `all`) brought up to date; returns how many
    // were written. Prefab files that changed on the way are added to `changed`.
    int updateFiles(std::vector<AssetId>& changed, bool all);
    const Project* project() const { return host_.project ? host_.project() : nullptr; }

    EditorContext& editor_;
    SceneService& scenes_;
    SelectionService& selection_;
    PlayService& play_;
    Host host_;
    scene::PrefabLibrary library_;
    float checkTimer_ = 0;
    uint64_t revision_ = 0;
};

}  // namespace me::editor
