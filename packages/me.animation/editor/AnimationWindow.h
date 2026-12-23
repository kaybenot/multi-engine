#pragma once
// The Animation window: makes and edits clips (.clip) of the selected entity. A time line with a ruler,
// the clip's tracks (the entity's and its parts' fields, bones as the skeleton's tree), keys as a
// dopesheet or as curves, events and markers, Record (changes in the Inspector or a gizmo become keys),
// bones posed in the Scene view. The clip shows on the entity in the edit world while the window
// edits it (ClipPreview: the scene does not change). In play mode it shows, read-only, what plays on the
// selected entity. Edits are kept until saved (Ctrl+S); undo / redo as in every document window.
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "ClipPreview.h"
#include "me/animation/ClipSource.h"
#include "me/animation/ClipTools.h"
#include "me/animation/PoseTools.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/Timeline.h"
#include "me/editor/EditorPackage.h"

namespace me::editor {

class EditorContext;

class AnimationWindow {
public:
    explicit AnimationWindow(EditorContext& context);
    ~AnimationWindow();

    void drawWindow(bool& open);
    // Opens a .clip (asks first when the current one has unsaved changes).
    void open(const std::filesystem::path& file);
    const std::filesystem::path& file() const { return path_; }
    void reloadIfShowing(const std::filesystem::path& file);
    void sceneOverlay(const SceneOverlay& view);
    // Posing bones in the Scene view: the "Pose bones" tool of the palette.
    void registerPaletteTools(ScenePalette& palette);
    void sceneTool(SceneToolInput& view);  // a click on a joint picks the tool
    void onPlayStarted();
    void onPlayStopped();
    void onSceneSaved();
    bool visible() const { return visible_; }
    // Tools (animation_preview): the clip on an entity at a time, now (values the tracks show into `values`).
    bool previewNow(EntityId entity, const std::filesystem::path& clip, float time, nlohmann::json& values, std::string* error);
    void stopPreview();
    float time() const { return time_; }

    // ---- posing (AnimationWindowPose.cpp; the Pose Library window uses these)
    // The clip's entity has bones the window can key now (a clip open, edit mode, a skinned model).
    bool canPose() const;
    const anim::Skeleton* skeleton() const { return preview_.skeleton(); }
    const std::vector<anim::BoneTransform>& shownPose() const { return preview_.pose(); }
    uint64_t poseModel() const;  // the model the clip is posed on (0: none)
    int selectedBone() const { return selectedBone_; }
    // The selected bone and the bones below it (empty: none selected).
    std::vector<int> selectedBranch() const;
    // A library pose keyed at the cursor, `weight` of the way from the pose shown (one undo step).
    void insertPose(const anim::LibraryPose& pose, float weight, bool mirrored);
    // Tools (animation_pose): the clip on an entity at a time, then one posing operation (mirror, IK, a bone moved
    // or turned with pins kept, a library pose inserted or captured); saved unless args.save is false.
    bool poseTool(EntityId entity, const std::filesystem::path& clip, const nlohmann::json& args, nlohmann::json& out, std::string& error);

private:
    // ---- what a key of the selection is
    using KeyRef = ui::CurveKeyRef;
    enum class Drag { None, Scrub, MoveKeys, ScaleKeys, Box, Event, Marker, Pan, LoopStart, LoopEnd };
    enum class View { Dopesheet, Curves };
    struct Row {
        int track = -1;
        int curve = -1;  // -1: the track's row (all its curves)
        int depth = 0;
        std::string label;
        bool header = false;  // a group (an entity, a component, a bone without its own channels)
        std::string group;    // its key in expanded_
    };

    void load(const std::filesystem::path& file);
    void draw();
    void drawPlayMode();
    void drawToolbar();
    void drawTimeline(float height);
    void drawRuler(ImDrawList* dl, ImVec2 origin, float width);
    void drawLanes(ImDrawList* dl, ImVec2 origin, float width);
    void drawRows(float width);
    void drawCurves(ImVec2 origin, ImVec2 size);
    void drawSidePanel();
    void drawAddProperty();
    void buildRows();
    void handleKeyboard();
    void advance();
    void updatePreview();
    void applyRecordedEdits();
    void recordUntracked();  // Record: a field without a track that changed gets one

    // ---- editing
    void changed(const char* step);  // the clip changed: undo step, preview
    void selectKeysAt(int track, float time, bool add);
    void deleteSelection();
    void copySelection();
    void pasteAtTime();
    void insertKeys(bool selectedOnly);  // K: keys at the cursor with the curves' values there
    void setKeyAtTime(int track, const float* values, uint32_t count, uint64_t raw = 0);
    int addFieldTrack(EntityId part, const std::string& component, const std::string& field, int axis, anim::PropertyType type);
    int addBoneTrack(const std::string& bone, anim::BoneChannel channel);
    void createClipForTarget();
    // tools for imports and motion capture (AnimationWindowTools.cpp)
    std::vector<int> toolTracks() const;  // the selected tracks (empty: all)
    void drawTools();
    void saveBaked();
    bool baseBone(const std::string& bone, float time, anim::BoneTransform& out) const;
    void drawTrackSettings(int track);  // a correction layer's track: mode, weight, range
    void saveCopy();
    // posing (AnimationWindowPose.cpp)
    void drawPosePanel();
    void drawPoseSettings();  // the bone, IK, pins: in the panel and in the tool's options
    bool bonesInScene() const;  // the skeleton is shown in the Scene view and its bones can be posed
    int jointAt(const SceneToolInput& view) const;  // the bone whose joint is under the mouse (-1: none)
    void boneTool(SceneToolInput& view);
    void drawBoneToolOptions();
    // Keys of `bones` at the cursor so the clip shows `pose` there (a bone whose value is as shown and that
    // has no track gets none; a correction layer gets offsets from its base).
    void keyBones(const std::vector<anim::BoneTransform>& pose, const std::vector<int>& bones);
    void posed(const char* step);  // after keyBones: undo step, preview
    bool poseByIk(int bone, Vec3 modelTarget);  // the bone's chain turned so it reaches the point
    void applyPins(const std::vector<int>& moved);    // pinned bones back where they were pinned
    std::vector<int> ikChain(int bone, int length) const;  // the bones that turn to move `bone`, top first
    const std::vector<int>& mirrorBones();
    void mirrorShownPose();
    void mirrorClip();
    void drawPoseOverlay(const SceneOverlay& view);  // onion skin, trajectory, pins
    bool pickOnTrajectory(SceneToolInput& view);     // a click on the trajectory moves the time there
    float snapTime(float t) const;
    bool selected(const KeyRef& k) const;
    void sortKeys();  // after a drag that may have crossed keys: order restored, the selection follows

    // ---- coordinates
    float timeToX(float t) const { return axis_.x(t); }
    float xToTime(float x) const { return static_cast<float>(axis_.time(x)); }

    // ---- the target
    EntityId target() const;
    std::vector<std::filesystem::path> clipsOfTarget() const;

    EditorContext& context_;
    ClipPreview preview_;
    std::filesystem::path path_;
    anim::ClipSource clip_;
    bool loaded_ = false;
    std::string error_;
    AssetDocument doc_;
    EntityId root_ = kInvalidEntity;  // the entity the clip plays on
    bool follow_ = true;              // play mode: follow the selection
    EntityId followed_ = kInvalidEntity;
    bool visible_ = false;
    bool playMode_ = false;

    // playback
    float time_ = 0.0f;
    bool playing_ = false;
    float speed_ = 1.0f;
    bool loopPreview_ = true;
    float loopStart_ = 0.0f, loopEnd_ = -1.0f;  // -1: the clip's length
    double lastFrame_ = -1.0;
    bool recording_ = false;
    bool previewInScene_ = true;  // the clip shows on the entity in the Scene view
    bool showBones_ = true;
    // Record: the animatable fields of the entity's tree as they were last frame (fields without a track)
    struct FieldShot {
        EntityId entity = kInvalidEntity;
        std::string component, field;
        anim::PropertyType type = anim::PropertyType::Float;
        uint32_t size = 0;
        uint8_t bytes[16] = {};
    };
    std::vector<FieldShot> shots_;
    EntityId shotsRoot_ = kInvalidEntity;
    bool frames_ = false;  // the ruler in frames (else seconds)
    bool snap_ = true;

    // view
    View view_ = View::Dopesheet;
    // The time axis (me/editor/Timeline.h): zoom, pan and the ruler are those of every timeline of the editor.
    TimelineView axis_;
    bool fitTime_ = true;  // show the whole clip at the next frame
    float timelineX_ = 0.0f, timelineWidth_ = 1.0f;
    ui::CurveView curves_;  // the curves of the selected tracks (me/editor/CurveEditor.h)
    std::string search_;
    std::vector<std::string> expanded_;  // groups and tracks shown open
    std::vector<Row> rows_;
    bool rowsDirty_ = true;
    float nameWidth_ = 230.0f;

    // selection and dragging
    std::vector<KeyRef> selection_;
    std::vector<int> selectedTracks_;
    int selectedEvent_ = -1, selectedMarker_ = -1;
    Drag drag_ = Drag::None;
    ImVec2 dragStart_{};
    float dragTime_ = 0.0f;
    std::vector<anim::CurveKey> dragOriginal_;  // the selection's keys when the drag began
    struct Clip {  // copied keys: relative to the earliest
        std::string track;
        int curve = 0;
        anim::CurveKey key;
    };
    std::vector<Clip> clipboard_;
    int selectedBone_ = -1;
    int boneOperation_ = 1;  // the bone's gizmo: 0 move, 1 rotate, 2 scale
    bool gizmoActive_ = false;
    Mat4 gizmoMatrix_ = Mat4::identity();
    bool addPropertyOpen_ = false;
    struct ToolState {
        float positionCm = 0.2f, angle = 0.25f, value = 0.001f;
        anim::ReduceResult preview;
        bool previewed = false;
        float strength = 0.5f;
        int radius = 2;
        int loopFrames = 6;
        float factor = 1.0f;
        float footHeightCm = 4.0f, footSpeed = 0.25f;
        std::string stepEvent;
        std::string footReport;
    } tool_;
    // posing
    struct Pin {
        int bone = -1;
        Vec3 world;  // where it stays (world space)
    };
    std::vector<Pin> pins_;
    bool ik_ = false;
    int ikLength_ = 2;  // bones turned by IK (2: two-bone with a pole, more: FABRIK)
    bool onion_ = false;
    int onionCount_ = 2, onionStep_ = 4;  // ghosts on each side, frames apart
    bool trajectory_ = false;
    std::vector<Vec3> trajectoryPoints_;  // world space, one per frame
    std::vector<float> trajectoryTimes_;
    anim::LibraryPose poseClipboard_;
    std::vector<int> mirrorMap_;
    uint64_t mirrorModel_ = 0;
};

}  // namespace me::editor
