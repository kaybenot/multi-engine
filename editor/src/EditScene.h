#pragma once
// The scene being edited (edit mode): its own component registry + World, undo/redo, and
// components whose C# type is currently missing (script deleted, renamed or not compiled
// yet). Their data is kept and written back on save, so a failed build never loses data.
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/packages/Package.h"
#include "me/runtime/GameModule.h"
#include "me/world/World.h"

namespace me::editor {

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
    bool saveFile(const std::filesystem::path& file, std::string* error = nullptr);
    const std::filesystem::path& file() const { return file_; }
    void setFile(const std::filesystem::path& file) { file_ = file; }

    // Whole scene as JSON (with entity ids and missing components), for play mode / undo.
    nlohmann::json save() const;
    void load(const nlohmann::json& scene, std::vector<std::string>* warnings = nullptr);

    // Entities
    EntityId createEntity(const char* name);  // Transform + Name
    EntityId duplicate(EntityId e);
    void destroy(EntityId e);
    EntityId instantiate(const nlohmann::json& entityData, std::vector<std::string>* warnings = nullptr);
    nlohmann::json saveEntity(EntityId e) const;  // including missing components

    // Missing (unknown) components of an entity: name -> saved fields
    const nlohmann::json* missing(EntityId e) const;
    void removeMissing(EntityId e, const std::string& component);

    // Undo / redo. Call markChanged() after every modification; commit() turns the pending
    // changes into one undo step (the editor calls it when no widget/gizmo drag is active).
    void markChanged() { pending_ = true; }
    void commit();
    bool undo();
    bool redo();
    bool canUndo() const { return !undo_.empty() || pending_; }
    bool canRedo() const { return !redo_.empty(); }
    void resetHistory();  // after load: current state = saved state
    // Back to the state of the last commit, dropping the changes made since (a tool that failed
    // half-way through a batch). Commit first what must be kept.
    void revert();

    bool dirty() const { return pending_ || committed_ != saved_; }

private:
    std::unique_ptr<ComponentRegistry> registry_;
    std::unique_ptr<RpcRegistry> rpcs_;
    std::unique_ptr<World> world_;
    std::unordered_map<EntityId, nlohmann::json> missing_;
    std::filesystem::path file_;

    std::vector<std::string> undo_, redo_;
    std::string committed_;  // state after the last commit
    std::string saved_;      // state when last loaded/saved
    bool pending_ = false;
};

}  // namespace me::editor
