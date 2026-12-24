#pragma once
// What is done with the entities of the edited scene as a whole (docs/design/architecture-audit.md, stage 6: the services
// of EditorApp): the selected ones are deleted, duplicated, put in a folder, hung on another entity. The Hierarchy, the
// Scene view, the menus and the tools of AI assistants share it. Nothing here runs in play mode.
//
// EditScene is the model, SelectionService what is selected. This service draws nothing.
#include <string>
#include <utility>
#include <vector>

#include "me/core/Types.h"

namespace me::editor {

class EditorContext;
class PlayService;
class SceneService;
class SelectionService;

class SceneEditing {
public:
    SceneEditing(EditorContext& editor, SceneService& scenes, SelectionService& selection, PlayService& play)
        : editor_(editor), scenes_(scenes), selection_(selection), play_(play) {}

    // ---- the selected entities
    void syncSelection();  // once a frame and before the selection is used as a list: it follows the edited world
    // A click on an entity (SelectionService::click); no folder is selected any more.
    void click(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order = nullptr);
    void deleteSelection();
    void duplicateSelection();  // the copies are selected

    // ---- folders of the Hierarchy
    // The folder selected there, "" = none: new entities go into it.
    const std::string& selectedFolder() const { return selectedFolder_; }
    void selectFolder(const std::string& folder) { selectedFolder_ = folder; }
    void folderRenamed(const std::string& from, const std::string& to) {
        if (selectedFolder_ == from) selectedFolder_ = to;
    }
    std::string newFolderName(const std::string& parent) const;  // "New Folder 2": not taken yet
    void moveToFolder(const std::vector<EntityId>& entities, const std::string& folder);
    void putInCurrentFolder(EntityId e);  // a new entity: the selected folder, or the one of the selected entity

    // ---- what can be done with entities
    // Selected entities that show the same model as one Foliage entity (package me.rendering), the copies in a .foliage file.
    bool convertToFoliage(const std::vector<EntityId>& entities);
    // Adds / removes the Static marker (package me.netcode) on edited entities (not on ServerOnly / ClientOnly ones).
    void setStatic(const std::vector<EntityId>& entities, bool isStatic);
    // Hangs the entities on `parent` (Attachment) where they are now; refuses loops.
    void attach(const std::vector<EntityId>& entities, EntityId parent);

    // ---- asked for in one window, done by another when it is drawn next
    void requestFocus() { focusRequested_ = true; }  // the Scene view's camera goes to the selected entity
    bool takeFocusRequest() { return std::exchange(focusRequested_, false); }
    void requestRename() { renameRequested_ = true; }  // the Inspector's name field gets the keyboard
    bool takeRenameRequest() { return std::exchange(renameRequested_, false); }

private:
    std::string currentCreateFolder() const;

    EditorContext& editor_;
    SceneService& scenes_;
    SelectionService& selection_;
    PlayService& play_;
    std::string selectedFolder_;
    bool focusRequested_ = false;
    bool renameRequested_ = false;
};

}  // namespace me::editor
