#pragma once
// The Hierarchy window (Hierarchy.cpp): the entities of the scene in folders (edit mode), or those of a play world. What is
// done with the entities is SceneEditing's.
#include <functional>
#include <string>
#include <vector>

#include "PanelContext.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Types.h"

namespace me {
class World;
}

namespace me::editor {

class HierarchyPanel final : public Panel {
public:
    using Panel::Panel;
    struct Host {
        std::function<void()> createEntityItems;  // the menu items that create an entity (shared with the Entity menu)
        std::function<void()> playWorldItems;     // ... that choose the play world to look at (shared with the Scene view)
        std::function<void(EntityId e)> createPrefab;    // the entity as a prefab file in the Project window's folder
        std::function<void(AssetId asset)> placeAsset;  // an asset dropped on the list: in front of the Scene view's camera
    };
    void setHost(Host host) { host_ = std::move(host); }

    void draw() override;

private:
    void drawEdit();
    void drawPlay();
    void drawEntityRow(World& world, EntityId e, const std::vector<EntityId>& order, bool showFolder);
    void drawEntityContextMenu(EntityId e);
    void renameFolder(const std::string& folder);  // its name field opens in place of the row

    Host host_;
    char filter_[64] = {};
    int group_ = 0;  // 0 folders, 1 prefab, 2 kind, 3 none
    std::string renamingFolder_;
    char folderNameBuffer_[128] = {};
    bool folderRenameFocus_ = false;
    int setAllFoldersOpen_ = -1;  // -1 keep, 0 collapse, 1 expand (applied for one frame)
};

}  // namespace me::editor
