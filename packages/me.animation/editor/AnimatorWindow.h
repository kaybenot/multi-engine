#pragma once
// The Animator window: edits an animator controller (.animator) as a graph of states with
// transition arrows, its parameters, and the selected state's / transition's settings. In play
// mode it shows the state the selected entity is in.
#include <filesystem>
#include <string>

#include "me/animation/AnimatorController.h"

namespace me::editor {

class EditorContext;

class AnimatorWindow {
public:
    void open(const std::filesystem::path& file);
    void draw(EditorContext& context);
    const std::filesystem::path& file() const { return path_; }
    void reloadIfShowing(const std::filesystem::path& file);

private:
    void save();
    void drawParameters();
    void drawGraph(EditorContext& context);
    void drawSelection(EditorContext& context);
    bool drawMotionPicker(EditorContext& context, anim::AnimatorStateDef& state);
    int addState(const std::string& name, float x, float y);
    void removeState(int index);

    std::filesystem::path path_;
    anim::AnimatorController c_;
    bool loaded_ = false;
    std::string error_;
    int selectedState_ = -1;
    int selectedTransition_ = -1;
    int linkingFrom_ = -2;  // >= -1: drawing a transition from this state (-1 = Any State)
    float panX_ = 0, panY_ = 0;
    float anyX_ = -260, anyY_ = -120;  // where "Any State" is drawn (not saved)
    int dragging_ = -2;
};

}  // namespace me::editor
