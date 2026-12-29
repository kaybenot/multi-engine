#pragma once
// When an editor in the background closes itself because nobody uses it any more (docs/design/agent-mode.md): an AI assistant
// that started it often forgets it, and its session may stay open for days. Two limits: the time since the last request of
// an assistant, and a shorter one once every assistant that was connected has gone.
#include <cstdint>

namespace me::editor {

class UnusedEditor {
public:
    struct Limits {  // minutes; 0: never
        double idle = 10.0;
        double disconnected = 3.0;
        bool operator==(const Limits&) const = default;
    };
    enum class Close { No, Idle, Disconnected };

    // Once per frame with the time since the last one. busy: the editor may not close now (a build, a bake, a tool call that
    // runs, its window on screen); requests: how many the assistants have made so far; everyoneLeft: see McpServer.
    // Play mode is not "busy": a game somebody forgot to stop is what costs the most.
    Close update(double seconds, const Limits& limits, bool busy, uint64_t requests, bool everyoneLeft);
    // It could not close (the unsaved changes could not be kept): from the start.
    void restart() { idle_ = gone_ = 0; }
    double idleSeconds() const { return idle_; }

private:
    double idle_ = 0, gone_ = 0;
    uint64_t requests_ = 0;
};

}  // namespace me::editor
