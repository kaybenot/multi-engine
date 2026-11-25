// The editor in the background for an AI assistant (docs/design/agent-mode.md): the main loop's frame plan
// (the window or offscreen frames, the frame limit), the wake-up of the loop when a tool call comes in, and what
// may not happen while nobody looks (native dialogs, other programs' windows, sound, the system clipboard).
//
// Normal mode is unchanged: the window is shown, frames go to it (vsync), and only a minimized window that a tool
// call needs frames from (a screenshot) draws offscreen for that time.
#include <algorithm>
#include <chrono>

#include <SDL3/SDL_video.h>
#include <imgui.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "me/core/Log.h"

namespace me::editor {

using nlohmann::json;
using Clock = std::chrono::steady_clock;

json& mcpSettings(EditorSettings& settings);  // McpWindow.cpp

void EditorApp::initAgentMode() {
    const json& s = mcpSettings(settings_);
    agent_.activeFps = options_.activeFps > 0 ? std::clamp(options_.activeFps, 5, 240) : std::clamp(s.value("backgroundActiveFps", 30), 5, 240);
    agent_.idleFps = options_.idleFps > 0 ? std::clamp(options_.idleFps, 1, 60) : std::clamp(s.value("backgroundIdleFps", 8), 1, 60);
    agent_.unfocusedFps = std::clamp(s.value("unfocusedFps", 0), 0, 240);
    agent_.muted = options_.background && s.value("backgroundMuted", true);
    // a tool call queued for the main thread ends the frame limiter's wait at once
    tools_.setWake([this] {
        {
            std::lock_guard lock(agent_.wakeMutex);
            agent_.woken = true;
        }
        agent_.wakeCv.notify_one();
    });
    if (!options_.background) return;
    setCrashMessageQuiet(true);  // a crash: the report file, no message box
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // never touch the user's cursor
    logInfo("background mode: offscreen {}x{}, {} / {} fps (active / idle), sound {}", options_.backgroundWidth, options_.backgroundHeight,
            agent_.activeFps, agent_.idleFps, agent_.muted ? "off" : "on");
}

bool EditorApp::nativeDialogsAllowed() const {
    // the background: only while the window is on screen (then the user sees the dialog)
    return !options_.background || (app_ && !app_->hidden() && !app_->minimized());
}

void EditorApp::blockedAction(const std::string& what) {
    logInfo("background mode: not opened: {}", what);
    std::lock_guard lock(agent_.wakeMutex);
    if (agent_.blocked.size() < 32) agent_.blocked.push_back(what);
}

std::vector<std::string> EditorApp::takeBlocked() {
    std::lock_guard lock(agent_.wakeMutex);
    std::vector<std::string> out;
    out.swap(agent_.blocked);
    return out;
}

bool EditorApp::framesWanted() const { return agent_.frameNeeded || !screenshots_.empty(); }

bool EditorApp::agentBusy() const {
    if (session_ && !paused_) return true;  // the game runs: smooth enough to play and to watch
    if (loadTask_ || buildState_.load() == 1 || packageBuildState_.load() == 1 || gameBuildState_.load() == 1 || toolWarmup_) return true;
    if (!screenshots_.empty() || !playWatches_.empty() || agent_.frameNeeded) return true;
    if (tools_.pendingCalls() > 0) return true;
    if (Clock::now() - tools_.lastCallTime() < std::chrono::seconds(2)) return true;  // the agent is at work
    // the window shown and used: as smooth as the active rate
    return window_ && (SDL_GetWindowFlags(window_) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_INPUT_FOCUS)) == SDL_WINDOW_INPUT_FOCUS;
}

EditorApp::FramePlan EditorApp::planFrame() {
    FramePlan plan;
    agent_.frameStart = Clock::now();
    const bool hidden = app_->hidden();
    const bool minimized = !hidden && app_->minimized();
    const bool onScreen = !hidden && !minimized;

    bool offscreen = false;
    int width = 0, height = 0;
    float scale = 1.0f;
    if (!onScreen) {
        if (options_.background) {
            offscreen = true;
            width = options_.backgroundWidth;
            height = options_.backgroundHeight;
        } else if (framesWanted()) {  // a minimized editor draws for a tool call: at the size it has on screen
            offscreen = true;
            app_->windowSize(width, height, scale);
            if (width <= 0 || height <= 0) {
                width = 1600;
                height = 900;
                scale = 1.0f;
            }
        } else {
            plan.draw = false;  // as before: nothing is drawn while minimized
            plan.minFrameMs = 16;
        }
    }
    if (offscreen) {
        if (!app_->offscreen() || app_->offscreenWidth() != width || app_->offscreenHeight() != height) {
            if (!app_->setOffscreen(true, width, height, scale)) {
                plan.draw = !minimized && !hidden;
                plan.minFrameMs = 16;
            }
        }
    } else if (app_->offscreen() && plan.draw) {
        app_->setOffscreen(false);
    }

    // nobody looks at a hidden editor: no native windows, a clipboard of its own
    const bool quiet = options_.background && !onScreen;
    if (quiet != externalWindowsBlocked()) {
        if (quiet) setExternalWindowsBlocked(true, [this](const std::string& what) { blockedAction(what); });
        else setExternalWindowsBlocked(false);
    }
    app_->setPrivateClipboard(quiet);

    // the frame limit
    if (options_.background) {
        plan.minFrameMs = std::max(plan.minFrameMs, 1000 / std::max(1, agentBusy() ? agent_.activeFps : agent_.idleFps));
    } else if (agent_.unfocusedFps > 0 && onScreen && !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS)) {
        plan.minFrameMs = std::max(plan.minFrameMs, 1000 / agent_.unfocusedFps);
    }
    return plan;
}

void EditorApp::afterFrame() {}

void EditorApp::waitForWork(int milliseconds) {
    const auto deadline = agent_.frameStart + std::chrono::milliseconds(milliseconds);
    std::unique_lock lock(agent_.wakeMutex);
    agent_.wakeCv.wait_until(lock, deadline, [this] { return agent_.woken; });
    agent_.woken = false;
}

json EditorApp::windowStatus() const {
    const SDL_WindowFlags flags = window_ ? SDL_GetWindowFlags(window_) : 0;
    const char* state = (flags & SDL_WINDOW_HIDDEN) ? "hidden" : (flags & SDL_WINDOW_MINIMIZED) ? "minimized" : (flags & SDL_WINDOW_INPUT_FOCUS) ? "focused" : "visible";
    int w = 0, h = 0;
    float scale = 1.0f;
    app_->windowSize(w, h, scale);
    json out{{"mode", options_.background ? "background" : "normal"},
             {"window", state},
             {"drawing", app_->offscreen() ? "offscreen" : ((flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) ? "nothing" : "window")},
             {"windowSize", {w, h}},
             {"muted", agent_.muted},
             {"nativeDialogs", nativeDialogsAllowed()},
             {"privateClipboard", app_->privateClipboard()},
             {"gpu", gpuName()}};
    if (app_->offscreen()) out["offscreenSize"] = {app_->offscreenWidth(), app_->offscreenHeight()};
    if (options_.background) {
        out["fps"] = {{"active", agent_.activeFps}, {"idle", agent_.idleFps}, {"now", agentBusy() ? "active" : "idle"}};
    } else if (agent_.unfocusedFps > 0) {
        out["fps"] = {{"unfocused", agent_.unfocusedFps}};
    }
    return out;
}

}  // namespace me::editor
