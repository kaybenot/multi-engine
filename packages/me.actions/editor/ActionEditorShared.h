#pragma once
// The editor part of package me.actions: compiling and baking .action files, the Action window.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/actions/ActionAsset.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/Undo.h"

namespace me::actions {

bool readActionSource(const std::filesystem::path& file, ActionDef& out, nlohmann::json* source, std::string* error);
// Root motion and the volumes' samples from the action's clip (skeletonModel: the model whose skeleton poses it;
// 0: the clip's own file).
bool bakeAction(ActionDef& def, uint64_t skeletonModel, std::string* error);
bool compileActionFile(const std::filesystem::path& source, const std::filesystem::path& compiled, std::string* error);
std::vector<AssetId> importOutdatedActions(AssetDatabase& assets, bool force);

// The Action window: the tracks and events of one .action on a timeline, its clip and volumes, undo, and a preview
// on the entity selected in the scene (posed by the clip at the playhead, with the volumes and the root motion path).
class ActionWindow {
public:
    explicit ActionWindow(editor::EditorContext& context);
    ~ActionWindow();
    void open(const std::filesystem::path& file);
    void drawWindow(bool& open);
    void sceneOverlay(const editor::SceneOverlay& view);
    void stopPreview();
    const std::filesystem::path& file() const { return file_; }

private:
    void load();
    bool save();
    void reparse();  // doc_ -> def_ (preview, ranges in microseconds)
    void drawProperties();
    void drawTimeline();
    void drawVolumes();
    void drawPreview2D();
    void bake();
    void updatePose();

    editor::EditorContext& context_;
    std::filesystem::path file_;
    nlohmann::json doc_;
    ActionDef def_;
    std::unique_ptr<editor::SnapshotUndo> undo_;
    uint64_t savedRevision_ = 0;
    float playhead_ = 0.0f;  // seconds
    bool playing_ = false;
    float zoom_ = 1.0f;
    int selectedEvent_ = -1;
    int selectedTrack_ = -1;
    std::string message_;
    bool posed_ = false;
    EntityId posedEntity_ = kInvalidEntity;
};

}  // namespace me::actions
