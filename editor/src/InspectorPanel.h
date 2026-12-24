#pragma once
// The Inspector window (Inspector.cpp): the selected entity's components (edit mode and play mode) or the selected file.
// The selected prefab file is edited here too: its root entity lives in a small world of its own and is written back when
// something changed. A prefab instance's overrides are InspectorPrefab.cpp.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

#include "PanelContext.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"
#include "me/editor/EditorPackage.h"

namespace me {
class World;
struct ComponentDesc;
struct FieldDesc;
}  // namespace me

namespace me::editor {

class AssetPicker;
class PrefabService;
class UndoStack;

class InspectorPanel final : public Panel {
public:
    InspectorPanel(PanelContext& context, AssetPicker& assets, PrefabService& prefabs);
    ~InspectorPanel() override;
    struct Host {
        // How a package shows a field of its component, then the C# attributes ([Range], [Tooltip], ...).
        std::function<void(const ComponentDesc& desc, const FieldDesc& field, const uint8_t* data, FieldWidget& widget)> customizeField;
        std::function<void(const ComponentDesc& desc, const FieldDesc& field, FieldWidget& widget)> managedFieldHints;
        // C# ComponentInspector<T> for a component; `replaced`: draw no default fields. True: changed.
        std::function<bool(World& world, EntityId e, const ComponentDesc& desc, bool& replaced)> managedInspector;
        std::function<UndoStack&(const std::filesystem::path& file)> fileUndo;  // the history of a file (and its .meta)
        std::function<void()> newComponent;                                     // the dialog for a new C# component
        std::function<void(AssetId asset)> placeAsset;                          // in front of the Scene view's camera
        std::function<void(AssetId model)> prefabFromModel;
        std::function<void(const std::filesystem::path& file)> openPrefab;      // in the Scene view
        std::function<void(const std::filesystem::path& folder)> showFolder;    // in the Project window
        std::function<void(const std::string& map)> showMap;                    // in Project Settings > Maps ("" = none selected)
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

    // How a field is shown (degrees, color, enum, ...): core components, then packages, then C# attributes.
    FieldWidget fieldWidget(const ComponentDesc& desc, const FieldDesc& field, const uint8_t* data) const;
    // A component's fields, shared by the scene, prefab and play inspectors (and event values in the Events window:
    // showSync = false). Returns true if changed.
    bool drawFields(const ComponentDesc& desc, uint8_t* data, const uint8_t* serverData, bool readOnly, bool showSync = true);

    // ---- the prefab file being edited (the selected one)
    void openPrefabFile(const std::filesystem::path& file);
    void savePrefabFile();   // when something changed; every instance follows
    void closePrefabFile();  // saved first
    void prefabFileMoved(const std::filesystem::path& from, const std::filesystem::path& to) {
        if (prefabFile_ == from) prefabFile_ = to;
    }
    // Its world is made of the known component types: they go away and come back when the scripts were built.
    void releasePrefabWorld();
    void reloadPrefabFile() {
        if (!prefabFile_.empty()) openPrefabFile(std::filesystem::path(prefabFile_));
    }
    const std::filesystem::path& prefabFile() const { return prefabFile_; }

private:
    void drawEntity(EntityId e);
    void drawPlayEntity();
    void drawFile();
    void drawPrefabFile();
    // Icon, name field, id and chips (server / client only, prefab, folder) of an entity.
    void drawEntityHeader(World& world, EntityId e, bool editable, const char* where);
    // Components of one entity with add / remove (scene + prefab). Returns true if changed.
    bool drawEditableComponents(World& world, EntityId e, const nlohmann::json* missing, const std::function<void(const std::string&)>& removeMissing);
    // Below a Model's fields: no mesh (nothing is drawn), no material or a broken one (the error material), a mesh that is
    // not imported (the error mesh).
    void drawModelProblems(const World& world, EntityId e);
    // A component's "..." menu (reset, copy / paste values, edit script, remove).
    bool drawComponentMenu(World& world, EntityId e, const ComponentDesc& desc, bool& remove);
    void drawPrefabInstanceBar(EntityId e);  // which prefab, its overrides: revert, apply, unpack

    AssetPicker& assets_;
    PrefabService& prefabs_;
    Host host_;
    std::string componentFilter_;         // the "Add Component" popup
    nlohmann::json componentClipboard_;  // Copy values / Paste values of a component

    // the prefab file
    std::unique_ptr<World> prefabWorld_;
    EntityId prefabEntity_ = kInvalidEntity;
    nlohmann::json prefabMissing_;
    nlohmann::json prefabData_;  // the whole file: its other entities and links are written back as they were
    std::filesystem::path prefabFile_;
    bool prefabChanged_ = false;

    // an instance of a prefab in the scene
    const nlohmann::json* instancePrefab_ = nullptr;    // drawFields: the prefab components of the entity shown
    bool instanceRoot_ = false;                        // its position and rotation are its own (root, attached)
    std::string applyComponent_, applyField_;          // "Apply to prefab" chosen on a field (done after drawing)
    uint64_t listsRevision_ = ~0ull, listsPrefabs_ = 0;  // the bar's lists, worked out once per change of the scene or a prefab
    EntityId listsEntity_ = kInvalidEntity;
    nlohmann::json lists_;                             // the instance's entities as saved (with their links)
};

}  // namespace me::editor
