#pragma once
// Window > General > History: the undo steps of the window focused before; a click goes back or forward to a step.
#include "PanelContext.h"

namespace me::editor {

class HistoryPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
};

}  // namespace me::editor
