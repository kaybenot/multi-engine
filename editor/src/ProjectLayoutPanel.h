#pragma once
// The Project Layout window (Tools > Check Project Layout): files that are not where they belong (ProjectLayout.h) and
// moving them there. The Project window shows how many there are.
#include <cstddef>
#include <future>
#include <vector>

#include "PanelContext.h"
#include "ProjectLayout.h"

namespace me::editor {

class ProjectLayoutPanel final : public Panel {
public:
    using Panel::Panel;
    void draw() override;
    void check();          // now, on this thread
    size_t misplaced();    // files in a wrong place; looks again every few seconds, on a worker
    void projectClosed();  // forgets what was found

private:
    std::vector<LayoutIssue> issues_;
    double checkedAt_ = -10.0;
    std::future<std::vector<LayoutIssue>> running_;  // misplaced()'s check
};

}  // namespace me::editor
