#pragma once
// The scene being edited (edit mode): its own component registry + World, undo/redo, and
// components whose C# type is currently missing (script deleted, renamed or not compiled
// yet). Their data is kept and written back on save, so a failed build never loses data.
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/PrefabInstances.h"
#include "me/maps/MapCells.h"
#include "me/packages/Package.h"
#include "me/runtime/GameModule.h"
#include "me/world/World.h"

namespace me::editor {

// What the editor keeps about an entity besides its components (saved in the scene file under
// "editor"; the game never reads it): its folder in the Hierarchy, the prefab it was placed from
// (and its link to it: me/assets/PrefabInstances.h), and whether it is hidden / locked in the Scene view.
struct EntityMeta {
    std::string folder;  // "Enemies/Goblins"; empty = top level
    AssetId prefab = 0;  // placed from this prefab (Hierarchy: group by prefab)
    nlohmann::json link;  // the prefab link as saved (null: a plain entity, or an old unlinked copy)
    bool hidden = false;
    bool locked = false;
    bool empty() const { return folder.empty() && prefab == 0 && link.is_null() && !hidden && !locked; }
    std::optional<scene::PrefabLink> prefabLink() const { return link.is_null() ? std::nullopt : scene::prefabLinkFromJson(link); }
    void setPrefabLink(const scene::PrefabLink& l) {
        link = scene::prefabLinkToJson(l);
        prefab = l.asset;
    }
};

class EditScene {
public:
    EditScene();
    ~EditScene();

    // (Re)builds the registry from the engine builtins + the enabled engine modules + the game
    // module (both may be null) and reloads the current content into the new world (by
    // component and field names). Components that are gone are kept as missing data.
    void rebuildTypes(IGameModule* module, const PackageSet* modules = nullptr);

    ComponentRegistry& registry() { return *registry_; }
    World& world() { return *world_; }
    RpcRegistry& rpcs() { return *rpcs_; }

    // Scene file
    void clear();
    bool loadFile(const std::filesystem::path& file, std::string* error = nullptr);
    // loadFile() with the file already read (opening a project reads it on a worker thread).
    bool loadData(const nlohmann::json& data, const std::filesystem::path& file, std::string* error = nullptr);
    bool saveFile(const std::filesystem::path& file, std::string* error = nullptr);

    // Streaming maps (me/maps/MapCells.h): the cells of a map edited as one scene: their global part and
    // the cells in `region` (every cell without one). file() is then the cells folder, and saveFile()
    // with it writes the entities back per cell (one that moved goes to its new cell, loaded or not).
    bool loadCells(const std::filesystem::path& folder, float cellSize, const CellRegion* region, std::string* error = nullptr);
    bool editingCells() const { return cells_.active; }
    float cellSize() const { return cells_.cellSize; }
    const CellRegion* cellRegion() const { return cells_.active && cells_.hasRegion ? &cells_.region : nullptr; }
    const std::vector<CellCoord>& loadedCells() const { return cells_.loaded; }
    const std::filesystem::path& file() const { return file_; }
    void setFile(const std::filesystem::path& file) { file_ = file; }

    // Whole scene as JSON (with entity ids and missing components), for play mode / undo. The prefab instances'
    // lists of overrides are worked out against their prefabs as they are now (setPrefabSource).
    nlohmann::json save() const;
    void load(const nlohmann::json& scene, std::vector<std::string>* warnings = nullptr);

    // Prefab instances (me/assets/PrefabInstances.h). The source gives a prefab's resolved content.
    void setPrefabSource(scene::PrefabSource source) { prefabSource_ = std::move(source); }
    const scene::PrefabSource& prefabSource() const { return prefabSource_; }
    // Brings the instances of `scene` (save() from before a prefab changed: its lists of overrides are right) up
    // to the prefabs' current content and loads it when anything changed (an undo step). `only`: these prefabs.
    scene::PrefabSyncResult syncPrefabInstances(nlohmann::json scene, const std::unordered_set<AssetId>& only = {}, const std::string& stepName = {});
    // The open file is a prefab (opened in the Scene view to edit it): its root, written first.
    bool editingPrefab() const;
    EntityId prefabRoot() const { return prefabRoot_; }

    // Entities
    EntityId createEntity(const char* name);  // Transform + Name
    EntityId duplicate(EntityId e);
    void destroy(EntityId e);
    EntityId instantiate(const nlohmann::json& entityData, std::vector<std::string>* warnings = nullptr);
    nlohmann::json saveEntity(EntityId e) const;  // including missing components

    // Editor-only data of entities and the Hierarchy's folders (paths with '/', parents included).
    const EntityMeta& meta(EntityId e) const;
    void setMeta(EntityId e, const EntityMeta& meta);  // marks the scene changed
    const std::vector<std::string>& folders() const { return folders_; }
    void addFolder(const std::string& path);
    // Renames / moves a folder (its subfolders and entities follow).
    void renameFolder(const std::string& from, const std::string& to);
    // Removes a folder; its entities and subfolders move to the parent folder.
    void removeFolder(const std::string& path);

    // Missing (unknown) components of an entity: name -> saved fields
    const nlohmann::json* missing(EntityId e) const;
    void removeMissing(EntityId e, const std::string& component);

    // Undo / redo. Call markChanged() after every modification; commit() turns the pending
    // changes into one undo step (the editor calls it when no widget/gizmo drag is active).
    void markChanged() {
        pending_ = true;
        ++revision_;
    }
    // The same, naming the step ("Delete Entity"; translated). The first name given before the step ends wins over
    // the name of the widget that was edited (nameStep).
    void markChanged(const std::string& stepName) {
        markChanged();
        if (!stepName.empty() && !namedExplicitly_) {
            pendingName_ = stepName;
            namedExplicitly_ = true;
        }
    }
    // A name for the pending step when nothing names it (the label of the widget that was edited).
    void nameStep(const std::string& stepName) {
        if (pendingName_.empty()) pendingName_ = stepName;
    }
    // Grows with every change (markChanged(), load, clear): panels cache what they show by it.
    uint64_t revision() const { return revision_; }
    void commit();
    bool undo();
    bool redo();
    bool canUndo() const { return !undo_.empty() || pending_; }
    bool canRedo() const { return !redo_.empty(); }
    size_t undoCount() const { return undo_.size() + (pending_ ? 1 : 0); }
    size_t redoCount() const { return redo_.size(); }
    // Step names, translated: i = 0 is the one undo() / redo() takes now.
    std::string undoName(size_t i = 0) const;
    std::string redoName(size_t i = 0) const;
    void resetHistory();  // after load: current state = saved state
    // Back to the state of the last commit, dropping the changes made since (a tool that failed
    // half-way through a batch). Commit first what must be kept.
    void revert();

    bool dirty() const { return pending_ || committed_ != saved_; }

    // Data outside the scene that undo / redo follow too (EditorContext::addUndoParticipant).
    void addUndoParticipant(const std::string& key, std::function<nlohmann::json()> capture, std::function<void(const nlohmann::json&)> restore);
    void removeUndoParticipant(const std::string& key);
    // Values shown in the world that are not part of the scene (EditorContext::setScenePreview): hidden while the
    // scene is read (save(), saveEntity()).
    void setPreview(const std::string& key, std::function<void()> hide, std::function<void()> show);
    void removePreview(const std::string& key);

private:
    std::unique_ptr<ComponentRegistry> registry_;
    std::unique_ptr<RpcRegistry> rpcs_;
    std::unique_ptr<World> world_;
    std::unordered_map<EntityId, nlohmann::json> missing_;
    std::unordered_map<EntityId, EntityMeta> meta_;
    std::vector<std::string> folders_;  // sorted
    void normalizeFolders();
    std::filesystem::path file_;
    scene::PrefabSource prefabSource_;
    EntityId prefabRoot_ = kInvalidEntity;
    bool partialScene() const { return cells_.active && cells_.hasRegion; }
    void syncLoadedPrefabs(nlohmann::json& data, bool partial);
    struct CellsMode {
        bool active = false;
        float cellSize = 256.0f;
        bool hasRegion = false;
        CellRegion region;
        std::vector<CellCoord> loaded;
        MovedEntities moved;  // what the last save put into cells outside the region
    } cells_;

    std::vector<std::string> undo_, redo_;
    std::string committed_;  // state after the last commit
    // Undo participants: what they captured, step by step (parallel to undo_ / redo_).
    struct Participant {
        std::function<nlohmann::json()> capture;
        std::function<void(const nlohmann::json&)> restore;
    };
    std::unordered_map<std::string, Participant> participants_;
    struct Preview {
        std::function<void()> hide, show;
    };
    std::unordered_map<std::string, Preview> previews_;
    mutable int previewsHidden_ = 0;  // nesting of save() / saveEntity()
    // Hides the previews for as long as it lives (the outermost one does the work).
    struct HidePreviews {
        explicit HidePreviews(const EditScene& s);
        ~HidePreviews();
        const EditScene& scene;
    };
    std::vector<std::string> undoExtras_, redoExtras_;
    std::vector<std::string> undoNames_, redoNames_;  // parallel to undo_ / redo_
    std::string pendingName_;
    bool namedExplicitly_ = false;
    std::string committedExtras_;
    std::string captureExtras() const;
    void restoreExtras(const std::string& extras);
    std::string saved_;      // state when last loaded/saved
    bool pending_ = false;
    uint64_t revision_ = 0;
};

}  // namespace me::editor
