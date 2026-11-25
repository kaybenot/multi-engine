#pragma once
// The Retarget window: clips of one skeleton made into .clip files of another (Retarget.h). The source
// (a model file with clips, a BVH, ...) and the target model side by side in a preview, playing the same
// clip; the mode (bone names, humanoid, chains) and its tables; a profile (.retarget) to keep them; the
// humanoid description and the chains of a model saved in its .meta. Edits of the profile have undo.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "PosePreview.h"
#include "me/animation/Retarget.h"
#include "me/editor/Undo.h"

namespace me::editor {

class EditorContext;

// A model's humanoid description and bone chains, kept in its .meta.
struct ModelRig {
    anim::Humanoid humanoid;
    std::vector<anim::BoneChainDef> chains;
};
ModelRig readModelRig(const std::filesystem::path& model);
bool writeModelRig(const std::filesystem::path& model, const ModelRig& rig);

// Retargets clips of `source` onto `target` with a profile and writes them as .clip files into `folder`
// (keys reduced). Returns the files written; problems go to `errors`.
std::vector<std::filesystem::path> retargetToFiles(EditorContext& context, const anim::RetargetProfile& profile, const std::vector<std::string>& clips,
                                                   const std::filesystem::path& folder, std::vector<std::string>& errors);

class RetargetWindow {
public:
    explicit RetargetWindow(EditorContext& context);
    void drawWindow(bool& open);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) { preview_.renderOffscreen(cmd, frameIndex); }
    void openProfile(const std::filesystem::path& file);

private:
    void drawSetup();
    void drawNames();
    void drawHumanoid();
    void drawChains();
    void drawPreview();
    bool modelCombo(const char* id, uint64_t& model, bool withClips);
    bool boneCombo(const char* id, const anim::Skeleton* skeleton, std::string& bone);
    void loadRigs();
    void compute();  // the retargeted preview clip

    EditorContext& context_;
    anim::RetargetProfile profile_;
    std::filesystem::path profilePath_;
    SnapshotUndo undo_;
    std::shared_ptr<const anim::Skeleton> sourceSkeleton_, targetSkeleton_;
    std::vector<std::string> clips_;    // of the source
    std::vector<char> chosen_;          // which of them are retargeted
    int shown_ = 0;                     // the clip the preview plays
    std::shared_ptr<anim::AnimationClipSet> result_;  // the shown clip, retargeted
    std::string error_;
    bool dirty_ = true;
    PosePreview preview_;
    bool initTried_ = false;
    float time_ = 0.0f;
    double last_ = -1.0;
    std::string output_ = "Assets/Animations/Retargeted";
    std::string report_;
};

}  // namespace me::editor
