#pragma once
// The Animator window: edits an animator controller (.animator) as a graph of states with
// transition arrows, its parameters, and the selected state's / transition's settings. Layers are
// tabs: each has a graph of its own over the same parameters, and its settings (blend, weight,
// weight parameter, bone mask). In play mode it shows the state the selected entity is in.
#include <filesystem>
#include <string>

#include "me/animation/AnimatorController.h"
#include "me/editor/AssetDocument.h"

namespace me::editor {

class EditorContext;

// Edits one .animator file. Changes are kept until saved (Ctrl+S; undo / redo, the unsaved
// marker and the question before they are lost come from AssetDocument).
class AnimatorWindow {
public:
    AnimatorWindow();
    void open(const std::filesystem::path& file);  // asks first when the current file has unsaved changes
    // The window (title with the unsaved marker); `open` = false asks before closing with unsaved changes.
    void drawWindow(EditorContext& context, bool& open);
    const std::filesystem::path& file() const { return path_; }
    void reloadIfShowing(const std::filesystem::path& file);

private:
    void load(const std::filesystem::path& file);
    void draw(EditorContext& context);
    void drawParameters();
    void drawLayerTabs();
    void drawLayerSettings();
    // The machine the graph shows: the base layer (the controller) or a layer's.
    anim::AnimatorController& m() { return layer_ == 0 ? c_ : c_.layers[static_cast<size_t>(layer_) - 1].machine; }
    void drawGraph(EditorContext& context);
    void drawSelection(EditorContext& context);
    bool drawMotionPicker(EditorContext& context, anim::AnimatorStateDef& state);
    int addState(const std::string& name, float x, float y);
    void removeState(int index);

    std::filesystem::path path_;
    anim::AnimatorController c_;
    bool loaded_ = false;
    std::string error_;
    int layer_ = 0;  // the layer shown (0: base)
    bool layerForced_ = false;
    int selectedState_ = -1;
    int selectedTransition_ = -1;
    int linkingFrom_ = -2;  // >= -1: drawing a transition from this state (-1 = Any State)
    float panX_ = 0, panY_ = 0;
    float anyX_ = -260, anyY_ = -120;  // where "Any State" is drawn (not saved)
    int dragging_ = -2;
    AssetDocument doc_;
};

}  // namespace me::editor
