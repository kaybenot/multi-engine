#pragma once
// The Animation Preview window: a skinned model on a floor playing a clip or a blend tree (orbit,
// speed, loop, pause, frame by frame), the skeleton on top, the root's path and speed, two motions
// compared (side by side, or the second as a skeleton over the first) and the parameters of blend
// trees. It edits nothing (no undo); it renders only while it is shown.
#include <memory>
#include <vector>

#include "PosePreview.h"

namespace me::editor {

class EditorContext;

class PreviewWindow {
public:
    explicit PreviewWindow(EditorContext& context);
    void drawWindow(bool& open);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex);
    // What the Inspector's "Open in Preview" shows.
    void show(uint64_t model, const PreviewMotion& motion);
    float lastRenderMs() const { return preview_.lastRenderMs(); }
    uint64_t renders() const { return preview_.renders(); }

private:
    void drawToolbar();
    bool motionCombo(const char* id, PreviewMotion& motion);
    void bindMotions();
    void drawOverlays();
    std::vector<uint64_t> skinnedModels();

    EditorContext& context_;
    PosePreview preview_;
    bool initTried_ = false;
    uint64_t model_ = 0;
    std::shared_ptr<const anim::Skeleton> skeleton_;
    PreviewMotion a_, b_;
    MotionSampler sa_, sb_;
    bool compare_ = false;
    bool sideBySide_ = true;
    float time_ = 0.0f;
    bool playing_ = true;
    float speed_ = 1.0f;
    double last_ = -1.0;
    bool skeletonShown_ = false;
    bool trail_ = true;
    std::vector<uint64_t> models_;  // skinned models (refreshed when the list opens)
    bool framed_ = false;
};

}  // namespace me::editor
