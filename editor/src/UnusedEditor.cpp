#include "UnusedEditor.h"

#include <algorithm>

#include "me/editor/LongWork.h"

namespace me::editor {

UnusedEditor::Close UnusedEditor::update(double seconds, const Limits& limits, bool busy, uint64_t requests, bool everyoneLeft) {
    // a frame that took long is not time without use: the editor was importing, or the computer slept
    seconds = std::clamp(seconds, 0.0, 2.0);
    if (busy || requests != requests_) {
        requests_ = requests;
        restart();
        return Close::No;
    }
    idle_ += seconds;
    gone_ = everyoneLeft ? gone_ + seconds : 0.0;
    if (limits.disconnected > 0 && gone_ >= limits.disconnected * 60.0) return Close::Disconnected;
    if (limits.idle > 0 && idle_ >= limits.idle * 60.0) return Close::Idle;
    return Close::No;
}

// ---- LongWork (me/editor/LongWork.h)

namespace {
std::vector<const LongWork*>& runningWork() {
    static std::vector<const LongWork*> list;
    return list;
}
}  // namespace

void LongWork::running(bool now) {
    if (now == running_) return;
    running_ = now;
    if (now) runningWork().push_back(this);
    else std::erase(runningWork(), this);
}

std::vector<std::string> LongWork::all() {
    std::vector<std::string> names;
    for (const LongWork* w : runningWork()) names.push_back(w->name_);
    return names;
}

}  // namespace me::editor
