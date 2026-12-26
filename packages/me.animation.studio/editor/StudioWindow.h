#pragma once
// The Animation Studio window: character animation in one place (docs/design/animation-studio.md).
//
//   +---------------------------------------------------------------------------+
//   | toolbar: model, rig, clip | Select / Move (IK) / Rotate / Capsules | Sym | Limits | Key |
//   +-----------+-------------------------------------------+-------------------+
//   | picker    |                                           | inspector         |
//   | sets      |     viewport (its own preview world)      |  bone, joint      |
//   | outliner  |                                           |  limit, rig       |
//   +-----------+-------------------------------------------+-------------------+
//   | timeline: play, time, keys of the clip and of the selected bone            |
//   +---------------------------------------------------------------------------+
//
// The model is posed in a preview world of its own (PosePreview), so the scene never changes. Dragging a joint moves
// it with IK within the rig's joint limits (Shift: ignore them, Ctrl: the whole body follows); Rotate turns the bone.
// Pins keep bones in place, symmetry mirrors what changed. Poses become keys of the open .clip (auto-key, or K). The
// clip and the rig are one document: one undo history, Ctrl+S saves both, and a saved rig is baked at once into the
// skeletons of the models that use it.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include "PosePreview.h"
#include "me/animation/ClipSequence.h"
#include "me/animation/ClipSource.h"
#include "me/animation/CurveTools.h"
#include "me/animation/HitCapsules.h"
#include "me/animation/Inertialization.h"
#include "me/animation/PoseTools.h"
#include "me/animation/Rig.h"
#include "me/animation/RigPosing.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/Timeline.h"

namespace me::editor {

class EditorContext;

class StudioWindow {
public:
    explicit StudioWindow(EditorContext& context);
    ~StudioWindow();

    void drawWindow(bool& open);
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex);
    // Opens a .rig (its model when it names one) or a .clip (on the model shown, or the rig's model).
    void openRig(const std::filesystem::path& file);
    void openClip(const std::filesystem::path& file);
    void showModel(uint64_t model);

private:
    enum class Tool { Select, Move, Rotate, Capsules };

    // ---- the document (StudioWindow.cpp)
    void bindDocument();
    nlohmann::json snapshot() const;
    void restore(const nlohmann::json& state);
    bool saveFiles(std::string* error);
    void changed(const char* step);
    void loadModelRig();
    void applyRigToSkeleton();  // the rig's limits onto the shown skeleton (live, before saving)
    void recompile();           // the clip compiled for showing
    void samplePose();          // the pose at the cursor (unless an edit is not keyed yet)
    void keyBones(const std::vector<int>& bones);  // keys of these bones at the cursor, from the shown pose
    void keyAll();                                 // every bone that differs from the clip (K)
    void deleteKeysAt(const std::vector<int>& bones);
    void newClip();
    // Clip and rig files changed by something else (an AI tool, the Animation window, git) are read again; unsaved edits
    // win. drawWindow() looks once a second.
    void reloadChanged();
    void rememberFiles();  // the files are as read or written now
    std::vector<int> selectedSet() const;  // the selected bone, or every bone of the selected set
    bool canPose() const;
    void poseEdited(const std::vector<int>& changed);  // after a drag / an inspector edit: auto-key or remember

    // ---- panels (StudioPanels.cpp)
    void drawToolbar();
    void drawPicker(float height);
    void drawOutliner();
    void drawInspector();
    void drawLimitEditor(int bone);
    void drawRigPanel();
    void drawTimeline(float height);
    void handleShortcuts();
    std::vector<uint64_t> skinnedModels() const;

    // ---- keys, curves, poses (StudioCurves.cpp)
    std::vector<int> editTracks() const;    // the tracks of the selected bones (none selected: every track)
    std::vector<float> editTimes() const;   // the selected key times, else the cursor
    void applyPreset(anim::EasePreset preset);
    void insertBreakdownAtCursor();
    void toSpline();
    void drawEaseMenu();
    void drawKeyRows(ImDrawList* dl, ImVec2 origin, ImVec2 avail, float x0, float width, float length);
    void drawCurveEditor(ImVec2 min, ImVec2 max, float x0);
    void deleteCurveKeys();  // the selected keys of the curve editor
    void fitTimeline();      // the whole clip and every value of the curves
    void drawRotationMode(int bone);  // the inspector: Euler / quaternion, Euler filter
    void drawPoseLibrary();
    void drawShapesPanel();           // the inspector: the model's blend shapes at the cursor, a slider keys one
    int shapeTrack(const std::string& shape) const;  // the clip's track of a blend shape (-1: none)
    void drawClipPanel();             // the inspector: the clip's import source (Replace / Keep mine) and region
    void replaceFromTake();           // the converted clip made again from its model's take as imported now
    void applyPoseEdit(const std::vector<anim::BoneTransform>& pose);  // a whole-pose change (library, mirror)
    void afterKeyEdit(const char* step);  // undo step, recompile, the pose at the cursor

    // ---- chaining clips: follows, lead-in, Match start, entry variants (StudioFollows.cpp)
    void drawFollowsPanel();  // the inspector
    const anim::AnimationClip* followClip(const anim::ClipFollow& f, std::shared_ptr<const anim::AnimationClipSet>& keep) const;
    // The pose of a clip this one follows, `before` seconds before it hands over (false: it could not be loaded).
    bool followPose(const anim::ClipFollow& f, float before, std::vector<anim::BoneTransform>& out) const;
    const anim::ClipEntry* entryFor(const anim::ClipFollow& f) const;
    void matchStart(const anim::ClipFollow& f);
    void makeEntryFrom(const anim::ClipFollow& f);
    void playLeadIn(int follow);
    void updateLeadIn(float dt);

    // ---- view aids and constraint tools: onion skin, trail, foot roll, look-at, props, IK channels (StudioTools.cpp)
    void poseAt(float time, std::vector<anim::BoneTransform>& out) const;  // the clip's pose with its IK channels
    void addGhosts();                  // onion skin and the clip before (follows) as ghost figures
    void addProps();                   // the clip's props at the cursor
    void drawTrail(ImDrawList* dl);    // the selected bone's path over the clip, its keys as dots
    int trailKeyAt(ImVec2 mouse) const;
    void drawViewOptions();            // the toolbar: onion skin, trail
    void drawControlsPanel(int bone);  // the inspector: foot roll, look-at, the IK channel of the chain ending here
    void drawPropsPanel();             // the inspector: props and their parent switches
    const anim::RigControl* lookAtControl(int bone) const;
    const anim::RigChain* chainEndingAt(int bone) const;

    // ---- sequences, exit poses, root motion (StudioSequence.cpp)
    void toggleExitPoseAtCursor();
    void drawExitPoses(ImDrawList* dl, float top, float height);  // markers on the ruler
    uint64_t openClipId() const;
    void rebuildSequence();
    // The pose of a step of the sequence at a time in it (clipOut: that step's compiled clip).
    bool sequencePose(int step, float local, std::vector<anim::BoneTransform>& out, const anim::AnimationClip** clipOut = nullptr) const;
    void showSequenceAt(float time, float dt, bool transitions);
    void updateSequence(float dt);
    void startSequencePlayback();
    void appendToSequence(uint64_t clip);
    void drawSequenceView(ImDrawList* dl, ImVec2 origin, ImVec2 avail, float x0, float width);
    void drawSequenceControls();  // the timeline's toolbar in the Sequence view
    Vec3 travelOffset() const;    // where root motion has moved the character (while playing with Show travel)
    void drawRootPath(ImDrawList* dl);
    void drawRootMotionPanel();   // the inspector's Clip section

    // ---- hit capsules of the rig (StudioCapsules.cpp)
    float capsuleMinRadius() const;
    std::vector<anim::BoneCapsule> capsulesOf(int bone) const;
    std::vector<anim::BoneCapsule> startCapsules(int bone) const;
    void applyCapsules(int bone, const std::vector<anim::BoneCapsule>& capsules);  // into the rig (and its mirror); no undo step
    int mirrorOf(int bone) const;
    void removeCapsule();             // Delete: the selected capsule
    void drawCapsulePanel(int bone);  // the inspector
    void drawCapsules(ImDrawList* dl);
    void capsuleHandles(const anim::PlacedCapsule& c, Vec3 (&out)[4]) const;
    int capsuleHandleAt(const anim::PlacedCapsule& c, ImVec2 mouse) const;
    const anim::PlacedCapsule* shownCapsule() const;  // the selected one as drawn (null: none)
    void capsuleTool();

    // ---- viewport (StudioViewport.cpp)
    void drawViewport(ImVec2 size);
    void drawOverlay();
    void beginDrag(int bone);
    void updateDrag();
    void endDrag();
    int pickBone(ImVec2 mouse) const;
    void togglePin(int bone);
    ImU32 boneColor(int bone) const;

    EditorContext& context_;
    PosePreview preview_;
    bool initTried_ = false;
    bool framed_ = false;

    // what is shown
    uint64_t model_ = 0;
    std::shared_ptr<const anim::Skeleton> imported_;  // the model's skeleton as imported
    anim::Skeleton skeleton_;                         // the same with the rig's limits as edited now
    std::vector<int> mirror_;
    std::vector<anim::Mat34> modelPose_;  // the shown pose in model space (this frame)

    // the document: the clip and the rig
    AssetDocument doc_;
    std::filesystem::path clipPath_, rigPath_;
    anim::ClipSource clip_;
    bool hasClip_ = false;
    anim::Rig rig_;
    bool hasRig_ = false;
    uint64_t rigId_ = 0;
    std::string status_;

    // the compiled clip and the pose
    anim::AnimationClip compiled_;
    std::vector<int> trackMap_;
    bool compiledOk_ = false;
    std::vector<anim::BoneTransform> pose_;
    std::vector<int> unkeyed_;  // bones posed but not keyed yet (auto-key off)
    float time_ = 0.0f;
    bool playing_ = false;
    double lastFrame_ = -1.0;

    // editing
    Tool tool_ = Tool::Move;
    bool autoKey_ = true;
    bool symmetry_ = false;
    bool limits_ = true;
    int selectedBone_ = -1;
    int selectedSet_ = -1;
    std::string selectedShape_;  // a blend shape whose keys and curve the timeline shows (while no bone is selected)
    char shapeFilter_[64] = {};
    bool shapeDrag_ = false;     // a slider is held: one undo step when it is let go
    std::vector<anim::PosePin> pins_;
    std::string search_;
    int templateChoice_ = 1;  // humanoid

    // a drag in the viewport
    bool dragging_ = false;
    int dragBone_ = -1;
    Vec3 dragPlanePoint_, dragPlaneNormal_;
    Vec3 dragOffset_;  // the grabbed point minus the bone's position
    ImVec2 dragLastMouse_{};
    std::vector<anim::BoneTransform> dragStartPose_;
    std::vector<int> dragChanged_;

    // hit capsules
    std::vector<anim::PlacedCapsule> capsules_;    // as drawn this frame (model space)
    int selectedCapsule_ = 0;                      // of the selected bone's
    int capsuleDrag_ = -1;                         // the handle dragged: 0 and 1 the ends, 2 the middle, 3 the radius
    bool capsuleMoved_ = false;
    std::vector<anim::BoneCapsule> capsuleStart_;  // the bone's capsules when the drag began

    // keys and curves
    bool blocking_ = false;    // the clip shown stepped (a view: keys unchanged)
    bool curvesView_ = false;  // the timeline shows curves instead of key rows
    float breakdown_ = 0.5f;
    std::vector<float> selectedTimes_;  // selected key columns (times) on the timeline
    bool keyDragging_ = false;
    bool scrubbing_ = false;  // the timeline drag started on the ruler
    float keyDragStart_ = 0.0f;   // mouse time where the key drag began
    float keyDragOffset_ = 0.0f;  // snapped offset shown while dragging
    std::vector<int> keyDragTracks_;
    TimelineView axis_;          // of the clip's keys and curves
    bool wholeClip_ = true;      // the axis shows the whole clip whatever its length, until it is zoomed
    ui::CurveView curves_;
    bool wholeCurves_ = true;    // the curve editor shows every value, until it is zoomed
    bool curvesActive_ = false;  // the mouse holds something there: the view stays as it is
    int curvesBone_ = -1;        // whose curves were shown last
    std::string curvesShape_;
    std::vector<ui::CurveKeyRef> curveKeys_;  // the selected keys of the curve editor

    // playback with a lead-in (the end of a clip this one follows, then the hand-over)
    int leadFollow_ = -1;   // -1: plain playback
    float leadLeft_ = 0.0f; // seconds of the lead-in still to play
    float leadDt_ = 0.0f;
    anim::EntryCorrection leadEntry_;
    anim::Inertializer leadInertial_;
    std::vector<anim::BoneTransform> leadShown_, leadShownBefore_;

    // view aids
    bool onion_ = false;
    int onionBefore_ = 2, onionAfter_ = 2;
    bool onionKeys_ = true;  // ghosts at keys (else every onionFrames_ frames)
    int onionFrames_ = 5;
    bool trail_ = false;
    std::vector<float> trailKeyTimes_;
    std::vector<ImVec2> trailKeyScreen_;
    // controls
    float roll_ = 0.0f;  // the foot roll slider while it is dragged (degrees)
    std::vector<anim::BoneTransform> rollStart_;
    std::vector<int> rollChanged_;
    bool lookDrag_ = false;  // the drag turns a look-at control's bones
    Vec3 lookOrigin_, lookForward_, lookAim_;

    // the Sequence view: the chain of clips the follows links make, played with the game's transitions
    bool sequenceView_ = false;
    std::filesystem::file_time_type clipTime_{}, rigTime_{};  // of the files as last read or written
    double nextFileCheck_ = 0;
    bool sequenceDirty_ = true;
    std::vector<anim::SequenceStep> sequence_;
    float sequenceTime_ = 0.0f;
    int sequenceStep_ = -1;  // the step shown last (-1: none: the next one starts without a transition)
    float sequenceDt_ = 0.0f;
    anim::EntryCorrection sequenceEntry_;
    anim::Inertializer sequenceInertial_;
    std::vector<anim::BoneTransform> sequenceShown_, sequenceShownBefore_;
    mutable std::shared_ptr<const anim::AnimationClipSet> sequenceKeep_;
    // root motion
    bool showTravel_ = true;

    // pose libraries
    std::filesystem::path poseLibraryPath_;
    anim::PoseLibrary poseLibrary_;
    float poseWeight_ = 1.0f;
    std::string newPoseName_;
};

}  // namespace me::editor
