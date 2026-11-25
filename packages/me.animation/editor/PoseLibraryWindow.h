#pragma once
// The Pose Library window: a .poselib (named poses of a skeleton) as a grid of small pictures of the
// poses. A pose comes from the Animation window (every bone at its cursor, or the selected bone and the
// bones below it) and goes back into the clip open there as keys at the cursor, with a weight (a hand
// half closed) and mirrored if wanted. The library is a document of its own: undo / redo, Ctrl+S.
#include <filesystem>
#include <memory>
#include <string>

#include <imgui.h>

#include "me/animation/PoseTools.h"
#include "me/editor/AssetDocument.h"

namespace me::editor {

class EditorContext;
class AnimationWindow;

class PoseLibraryWindow {
public:
    PoseLibraryWindow(EditorContext& context, AnimationWindow& animation);
    void drawWindow(bool& open);
    void open(const std::filesystem::path& file);
    static std::filesystem::path create(const std::filesystem::path& folder);  // a new empty library file

private:
    void load(const std::filesystem::path& file);
    void drawThumbnail(const anim::LibraryPose& pose, ImVec2 size, bool selected);
    std::shared_ptr<const anim::Skeleton> thumbnailSkeleton() const;

    EditorContext& context_;
    AnimationWindow& animation_;
    std::filesystem::path path_;
    anim::PoseLibrary library_;
    bool loaded_ = false;
    std::string error_;
    AssetDocument doc_;
    int selected_ = -1;
    float weight_ = 1.0f;
    int renaming_ = -1;
    char rename_[64] = {};
};

}  // namespace me::editor
