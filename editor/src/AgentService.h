#pragma once
// The agent mode's state (docs/design/agent-mode.md; docs/design/architecture-audit.md, stage 6: the services of
// EditorApp): what the editor keeps so that an AI assistant can work with it through tool calls, also while its
// window is hidden.
//
//  - the frame rates of the background and the frame limiter's wait, which a tool call ends at once,
//  - what would have opened a native window and was not (reported with the next tool answer),
//  - the UI as data (UiRecorder) and the calls that need frames: editor_screenshot (Shot), editor_wait (Wait),
//    editor_ui_action (Action: virtual mouse and keyboard, one step per frame).
//
// The tools themselves (AgentTools.cpp, AgentInput.cpp) and the frame plan (AgentMode.cpp) are EditorApp's: they
// read the whole editor. This class holds their state and the parts that need nothing else.
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "UiRecorder.h"
#include "UnusedEditor.h"
#include "me/editor/EditorTools.h"

namespace me::render {
class AppWindow;
}

namespace me::editor {

class AgentService {
public:
    using Clock = std::chrono::steady_clock;

    // ---- settings (Preferences > AI Assistants; --active-fps / --idle-fps; the tool editor_window)
    bool muted = false;  // play mode and previews are silent (the background: on unless a tool turned it off)
    int activeFps = 30, idleFps = 8;
    UnusedEditor::Limits quitLimits;  // the background: when it closes itself for want of use (EditorApp::updateUnused)
    UnusedEditor unused;
    int unfocusedFps = 0;  // normal mode, opt-in: a limit while the window has no focus; 0 = none
    // At start: the command line's rates win over the preferences (`mcpSettings`); 0 = not given.
    void configure(bool background, int activeFpsFlag, int idleFpsFlag, const nlohmann::json& mcpSettings);
    // The preferences changed in the AI Assistants window.
    void settingsChanged(bool background, int activeFpsFlag, int idleFpsFlag, const nlohmann::json& mcpSettings);

    // ---- frames
    bool frameNeeded = false;  // a tool call needs a frame drawn even though the window is minimized
    UiRecorder recorder;       // the UI as data: one frame recorded on request
    int uiFrames = 0;          // UI frames drawn (an action's step waits for the next one)
    uint64_t stateErrorsSeq = 0;  // console errors after this line count as new in the next editor_state
    // A pending call of the agent needs frames drawn (the Scene / Game view's screenshots are the editor's).
    bool framesWanted() const { return frameNeeded || recorder.pending() || !shots.empty() || !waits.empty() || actionRunning(); }
    void frameStarted() { frameStart_ = Clock::now(); }
    // The frame limiter's wait: until `milliseconds` after the frame's start, or until wake().
    void waitForWork(int milliseconds);
    void wake();  // any thread: a tool call came in

    // ---- what was not opened since the last tool answer (dialogs, a browser, ...); any thread
    void blocked(const std::string& what);
    std::vector<std::string> takeBlocked();

    // ---- editor_screenshot: the next frame is drawn offscreen (also with the window on screen) and read back
    struct Shot {
        ToolReply reply;
        std::string window;  // "" = the whole editor
        uint32_t maxWidth = 1600;
        bool resolved = false;  // the window's rectangle is known (recorded in the frame)
        float x = 0, y = 0, w = 0, h = 0;
        std::string error;
    };
    std::vector<std::shared_ptr<Shot>> shots;
    // After the last window of a UI frame: the rectangles of the windows that shots ask for.
    void resolveShotWindows();
    // RGBA8 rows as PNG, scaled down to at most maxWidth (EditorApp::encodePng).
    using EncodePng = std::function<std::string(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, uint32_t maxWidth,
                                                uint32_t& outWidth, uint32_t& outHeight, std::string* error)>;
    // After the frame was submitted: reads it back and answers every shot.
    void finishShots(render::AppWindow& window, bool background, const EncodePng& encodePng);

    // ---- editor_wait: conditions checked after every frame
    struct Wait {
        ToolReply reply;
        std::string until, text;
        int frames = 0, framesSeen = 0;
        uint64_t logAfter = 0;
        Clock::time_point start, deadline;
        std::string writeTo;
    };
    std::vector<Wait> waits;

    // ---- editor_ui_action (AgentInput.cpp): virtual mouse and keyboard through ImGui's input queue
    struct Action;
    std::deque<std::shared_ptr<Action>> actions;
    bool actionRunning() const { return !actions.empty(); }
    bool virtualMouse = false;
    float virtualMouseX = 0, virtualMouseY = 0;
    Clock::time_point barUntil{};  // "an AI assistant is using the editor" stays a moment after

private:
    std::vector<std::string> blocked_;
    Clock::time_point frameStart_{};
    std::mutex wakeMutex_;  // guards blocked_ and woken_
    std::condition_variable wakeCv_;
    bool woken_ = false;
};

}  // namespace me::editor
