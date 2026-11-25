#pragma once
// The Inspector's small animation preview, one renderer for every file: a model's clips (the clip
// under the mouse plays; nothing hovered: paused), a .clip or a .blendtree on a model picked here.
#include <memory>
#include <string>

#include "PosePreview.h"

namespace me::editor {

class EditorContext;
class PreviewWindow;

class InspectorPreview {
public:
    explicit InspectorPreview(EditorContext& context);
    // A skinned model's clips with the preview; `openIn` gets "Open in Preview".
    void drawModel(const AssetInfo& model, PreviewWindow& openIn, bool& previewOpen);
    // A .clip or .blendtree (x, y: the tree's parameters) on the model picked for previews.
    void drawMotion(const AssetInfo& asset, float x, float y, PreviewWindow& openIn, bool& previewOpen);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) { preview_.renderOffscreen(cmd, frameIndex); }
    const PreviewMotion& motion() const { return motion_; }  // what it shows (the last clip under the mouse)

private:
    void ensureInit();
    void play(uint64_t model, const PreviewMotion& motion, bool advance);
    void drawImage();
    uint64_t pickModel();  // the model clips are previewed on (remembered in the package's preferences)

    EditorContext& context_;
    PosePreview preview_;
    bool initTried_ = false;
    MotionSampler sampler_;
    PreviewMotion motion_;
    uint64_t model_ = 0;
    std::shared_ptr<const anim::Skeleton> skeleton_;
    float time_ = 0.0f;
    double last_ = -1.0;
};

}  // namespace me::editor
