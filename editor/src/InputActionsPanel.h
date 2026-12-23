#pragma once
// Window > General > Input Actions: the project's input actions (ProjectSettings/Input.json) edited graphically. Its undo
// history is that of the project settings.
#include <string>

#include <nlohmann/json_fwd.hpp>

#include "PanelContext.h"

namespace me::editor {

class InputActionsPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    // "Listen": the next control pressed anywhere in the editor ("Keyboard/Space") goes to the binding being edited.
    bool listening() const { return listening_; }
    void heard(const char* control) { heard_ = control; }

private:
    // A control of a binding (or composite part): a button that opens the list of controls that fit. True: changed.
    bool controlPicker(const char* id, nlohmann::json& owner, const char* key, const std::string& actionType, bool compositePart, bool modifierPart = false);

    int map_ = 0;
    int action_ = -1;
    int binding_ = -1;  // -1: the action itself is selected
    bool dirty_ = false;  // changed, saved when the edit is finished
    bool listening_ = false;
    std::string heard_;
    char controlFilter_[64] = {};
};

}  // namespace me::editor
