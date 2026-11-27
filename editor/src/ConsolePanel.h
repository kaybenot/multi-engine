#pragma once
// The Console window: the editor's log (engine, C#, builds) with a level filter. Double-click on a compiler
// message ("File.cs(12,5): error ...") opens the file there.
#include "PanelContext.h"

namespace me::editor {

class ConsolePanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;

private:
    bool autoScroll_ = true;
    int minLevel_ = 1;  // LogLevel: lines below it are not shown
};

}  // namespace me::editor
