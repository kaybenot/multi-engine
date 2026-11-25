#pragma once
// The Animation window's preview in the edit world: a clip shown on the selected entity (and the parts
// of its tree) at the window's time, without the scene changing. Fields the clip drives get the clip's
// values; their own values are remembered and put back when the preview ends (another entity selected,
// the window closed, play mode) and whenever the editor reads the scene (undo steps, saving, play, a
// prefab made of the entity: EditorContext::setScenePreview). Bones are posed through
// anim::PoseOverrides (the edit world has no animation system). Nothing goes to the scene's undo.
//
// A field the user changes while it is previewed (the Inspector, a gizmo) is reported by takeEdits():
// the window turns it into a key (Record) or into the field's own value (otherwise).
#include <array>
#include <memory>
#include <string>
#include <vector>

#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipSource.h"
#include "me/animation/PropertyAnimation.h"
#include "me/world/World.h"

namespace me::editor {

class EditorContext;

class ClipPreview {
public:
    explicit ClipPreview(EditorContext& context);
    ~ClipPreview();

    // Starts (or keeps) previewing on `root` of the edit world; ends the preview of another entity first.
    void begin(EntityId root);
    // Puts every value back and stops posing.
    void end();
    bool active() const { return root_ != kInvalidEntity; }
    EntityId root() const { return root_; }

    // The clip to show (compiled here; call when the source changed).
    void setClip(const anim::ClipSource& source);
    // Shows the clip at `time` (seconds). Cheap when nothing changed.
    void show(float time);
    float time() const { return time_; }

    // The skeleton of the root's Model (null: no bones) and the local pose shown now.
    const anim::Skeleton* skeleton() const { return skeleton_.get(); }
    const std::vector<anim::BoneTransform>& pose() const { return pose_; }
    // A bone in world space as shown now (false: no such bone).
    bool boneWorld(int bone, anim::Mat34& out) const;
    anim::Mat34 rootMatrix() const;  // the root's Transform as a matrix (no scale on rotation axes)
    // The clip's bones at another time (onion skin, trajectories, mirroring a clip); false: no skeleton or clip.
    bool poseAt(float time, std::vector<anim::BoneTransform>& out);
    float clipLength() const;

    // A field the user changed while it was shown (the clip's value was overwritten).
    struct Edit {
        uint64_t target = 0;
        std::string component, field;
        int8_t axis = -1;
        anim::PropertyType type = anim::PropertyType::Float;
        float value[4] = {};
        uint64_t raw = 0;
    };
    // Record on: edits are kept for takeEdits() (keys). Off: an edited field keeps the new value as its own
    // (what the scene saves), at once, so a scene step taken in the same frame has it.
    void setRecording(bool on) { recording_ = on; }
    std::vector<Edit> takeEdits();
    // The own value of a field the clip drives (a field Record just added: the scene keeps what it had).
    void setOriginalFor(uint64_t target, const std::string& component, const std::string& field, int axis, const uint8_t* bytes);
    // Before the editor reads the scene: the fields' own values (and edits noted); after: the clip again.
    void hideFromScene();
    void showInScene();
    // The value a slot wrote last (the editor's Inspector shows the world, so it shows these).
    const anim::EntityProperties& properties() const { return props_; }

private:
    void detectEdits();
    void writeFields();
    EditorContext& context_;
    EntityId root_ = kInvalidEntity;
    std::shared_ptr<anim::AnimationClipSet> clip_;
    std::shared_ptr<const anim::Skeleton> skeleton_;
    uint64_t mesh_ = 0;
    uint64_t generation_ = 0;  // AnimationAssets' when the skeleton was looked up
    std::vector<int> boneMap_;
    std::vector<anim::BoneTransform> pose_;
    anim::EntityProperties props_;
    anim::AttachmentIndex tree_;
    std::vector<std::array<uint8_t, 16>> written_;  // per slot: what it wrote last
    std::vector<Edit> edits_;
    float time_ = -1.0f;
    bool dirty_ = true;
    bool hidden_ = false;
    bool recording_ = false;
    uint64_t frame_ = 0;
};

}  // namespace me::editor
