#pragma once
// The Play settings window: the test clients of play mode and where they start, the simulated network, time, and building
// the scripts. The values are PlayService's; the window has their undo history.
#include <nlohmann/json.hpp>

#include "PanelContext.h"
#include "me/editor/Undo.h"

namespace me {
struct NetConditions;
}

namespace me::editor {

class PlaySettingsPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    SnapshotUndo& undo() { return undo_; }

private:
    bool drawNetConditions(const char* id, NetConditions& c);  // presets and sliders; true: changed
    void drawClientStartMaps();                                // where each test client starts
    nlohmann::json state() const;
    void restore(const nlohmann::json& state);

    SnapshotUndo undo_{"Play settings", [this] { return state(); }, [this](const nlohmann::json& s) { restore(s); }};
};

}  // namespace me::editor
