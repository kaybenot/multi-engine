#pragma once
// Window > Analysis > Prefs: the local settings (Prefs in C#) of play mode, one file of Saved/Prefs as a key / value
// table. Edits are written to the file at once; the window has its own undo history per file.
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "PanelContext.h"
#include "me/editor/Undo.h"

namespace me::editor {

class PrefsPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    void forgetHistory() { undo_.forget(); }  // a project closes: the next one's history starts empty

private:
    void restore(const nlohmann::json& state);  // undo / redo: the values of the file as they were

    std::string file_;        // file name in Saved/Prefs ("Client0.json")
    nlohmann::json values_;   // its content as shown
    std::filesystem::file_time_type time_{};
    std::string error_;
    std::string editKey_;     // key whose value is being edited
    std::vector<char> editBuffer_;
    char newKey_[128] = {};
    char newValue_[512] = {};
    float checkTimer_ = 0;
    SnapshotUndo undo_{"Prefs", [this] { return nlohmann::json{{"file", file_}, {"values", values_}}; },
                       [this](const nlohmann::json& s) { restore(s); }};
};

}  // namespace me::editor
