#pragma once
// The editor part of package me.actions: compiling and baking .action files, the Action window.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/actions/ActionAsset.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/Timeline.h"
#include "me/editor/Undo.h"

namespace me::actions {

bool readActionSource(const std::filesystem::path& file, ActionDef& out, nlohmann::json* source, std::string* error);
// Root motion and the volumes' samples from the action's clip (skeletonModel: the model whose skeleton poses it;
// 0: the clip's own file).
bool bakeAction(ActionDef& def, uint64_t skeletonModel, std::string* error);
bool compileActionFile(const std::filesystem::path& source, const std::filesystem::path& compiled, std::string* error);
// After a bake: the baked keys and source (actionToJson of the baked definition) into the source document's rootMotion;
// everything else there (the drive) stays as the author wrote it.
void copyBakedRootMotion(const nlohmann::json& baked, nlohmann::json& doc);
std::vector<AssetId> importOutdatedActions(AssetDatabase& assets, bool force);

// The Action window: the tracks and events of one .action on a timeline, its clip and volumes, undo, and a preview
// on the entity selected in the scene (posed by the clip at the playhead, with the volumes and the root motion path).
// The time axis is the editor's TimelineView (me/editor/Timeline.h): zoom, pan, the ruler, snapping and the keys
// are those of every timeline of the editor.
class ActionWindow {
public:
    explicit ActionWindow(editor::EditorContext& context);
    ~ActionWindow();
    // Shows the file; unsaved changes of the action shown now are asked about first (AssetDocument::guard).
    void open(const std::filesystem::path& file);
    // The file was written outside the window (a tool): shown again, unless the window has unsaved changes.
    void reloadIfShowing(const std::filesystem::path& file);
    void drawWindow(bool& open);
    void sceneOverlay(const editor::SceneOverlay& view);
    void stopPreview();
    const std::filesystem::path& file() const { return file_; }

private:
    void load();
    bool write(std::string* error);  // the document's save: the source file, then the importer compiles it
    void reparse();  // doc_ -> def_ (preview, ranges in microseconds)
    void drawProperties();
    bool drawDrive(nlohmann::json& root);  // rootMotion.drive
    bool drawAim();                        // aim
    void drawTimeline();
    void drawVolumes();
    void drawPreview2D();
    void bake();
    void updatePose();

    editor::EditorContext& context_;
    std::filesystem::path file_;
    nlohmann::json doc_;
    ActionDef def_;
    editor::AssetDocument document_;  // undo of doc_, the unsaved marker, Ctrl+S, the question before changes are lost
    float playhead_ = 0.0f;  // seconds
    bool playing_ = false;
    editor::TimelineView view_;  // zoom and scroll of the time axis
    bool fit_ = true;            // show the whole action at the next frame
    float dragOffset_ = 0.0f;    // dragging a range or an event: the mouse's time minus the dragged edge's
    // The times ranges and events stick to while one is dragged: every other range's edges, the events, the
    // playhead, the action's start and end (not the dragged thing's own).
    std::vector<double> snapEdges(int exceptTrack, int exceptRange, int exceptEvent) const;
    int selectedEvent_ = -1;
    int selectedTrack_ = -1;
    std::string message_;
    bool posed_ = false;
    EntityId posedEntity_ = kInvalidEntity;
};

}  // namespace me::actions
