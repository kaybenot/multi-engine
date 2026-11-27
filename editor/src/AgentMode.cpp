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
#include <imgui_internal.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "LogBuffer.h"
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
    // not for an agent's click (it could not answer a native dialog); in the background only while the window is on
    // screen (then the user sees the dialog)
    if (agentActionRunning()) return false;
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

bool EditorApp::framesWanted() const {
    return agent_.frameNeeded || !screenshots_.empty() || uiRecorder_.pending() || !editorShots_.empty() || !uiWaits_.empty() ||
           agentActionRunning();
}

bool EditorApp::agentBusy() const {
    if (play_.running() && !play_.paused()) return true;  // the game runs: smooth enough to play and to watch
    if (loadTask_ || buildState_.load() == 1 || packageBuildState_.load() == 1 || gameBuildState_.load() == 1 || toolWarmup_) return true;
    if (!screenshots_.empty() || !playWatches_.empty() || agent_.frameNeeded || framesWanted()) return true;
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
    // editor_screenshot: this frame is drawn offscreen (on screen too: at the window's size; that one frame is not shown)
    const bool shot = !editorShots_.empty();
    if (shot && onScreen) {
        app_->windowSize(width, height, scale);
        offscreen = width > 0 && height > 0;
    }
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

    // nobody looks at a hidden editor: no native windows, a clipboard of its own (an agent's action: that clipboard too)
    const bool quiet = (options_.background && !onScreen) || agentActionRunning();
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

void EditorApp::endUiFrame() {
    // the shots of one window need its rectangle in this frame
    for (const auto& shot : editorShots_) {
        if (shot->resolved || shot->window.empty()) continue;
        shot->resolved = true;
        ImGuiContext& g = *GImGui;
        ImGuiWindow* found = nullptr;
        for (ImGuiWindow* w : g.Windows) {  // by the editor's id (after ###), the title, or a part of it
            if (!w->Active || ((w->Flags & ImGuiWindowFlags_ChildWindow) && !w->DockIsActive)) continue;  // (docked windows are children)
            const std::string name = w->Name;
            const size_t ids = name.find("###");
            const std::string key = ids == std::string::npos ? name.substr(0, name.find("##")) : name.substr(ids + 3);
            const std::string title = name.substr(0, name.find("##"));
            if (key == shot->window || title == shot->window) found = w;
            else if (!found && !shot->window.empty() && title.find(shot->window) != std::string::npos) found = w;
        }
        if (!found) {
            shot->error = "No window '" + shot->window + "' is on screen (editor_state lists the windows; a tab behind another one is not drawn: "
                          "editor_focus_window brings it to the front).";
            continue;
        }
        shot->x = found->Pos.x;
        shot->y = found->Pos.y;
        shot->w = found->Size.x;
        shot->h = found->Size.y;
    }
    uiRecorder_.endFrame();
    ++uiFrames_;
}

void EditorApp::afterFrame() {
    ++framesDrawn_;
    if (agentTest_) agentSelfTestFrame();
    if (!editorShots_.empty()) {
        std::vector<uint8_t> rgba;
        uint32_t width = 0, height = 0;
        const bool read = app_->offscreen() && app_->readFrame(rgba, width, height);
        const float scale = app_->offscreenWidth() > 0 ? static_cast<float>(width) / static_cast<float>(app_->offscreenWidth()) : 1.0f;
        for (const auto& shot : editorShots_) {
            if (!shot->error.empty()) {
                shot->reply.finish(ToolResult::error(shot->error));
                continue;
            }
            if (!read) {
                shot->reply.finish(ToolResult::error("The editor's frame could not be read (the graphics API cannot draw offscreen)."));
                continue;
            }
            std::vector<uint8_t> pixels;
            uint32_t w = width, h = height;
            if (!shot->window.empty()) {  // the window's rectangle, in pixels of the frame
                const auto x0 = static_cast<uint32_t>(std::clamp(shot->x * scale, 0.0f, static_cast<float>(width)));
                const auto y0 = static_cast<uint32_t>(std::clamp(shot->y * scale, 0.0f, static_cast<float>(height)));
                const auto x1 = static_cast<uint32_t>(std::clamp((shot->x + shot->w) * scale, 0.0f, static_cast<float>(width)));
                const auto y1 = static_cast<uint32_t>(std::clamp((shot->y + shot->h) * scale, 0.0f, static_cast<float>(height)));
                w = x1 > x0 ? x1 - x0 : 1;
                h = y1 > y0 ? y1 - y0 : 1;
                pixels.resize(size_t{w} * h * 4);
                for (uint32_t row = 0; row < h; ++row)
                    std::copy_n(rgba.data() + (size_t{y0 + row} * width + x0) * 4, size_t{w} * 4, pixels.data() + size_t{row} * w * 4);
            }
            uint32_t outW = 0, outH = 0;
            std::string error;
            std::string png = encodePng(shot->window.empty() ? rgba : pixels, w, h, shot->maxWidth, outW, outH, &error);
            if (png.empty()) shot->reply.finish(ToolResult::error("The screenshot failed: " + error));
            else
                shot->reply.finish(ToolResult::image(std::move(png), "image/png",
                                                     std::to_string(outW) + "x" + std::to_string(outH) + " PNG of " +
                                                         (shot->window.empty() ? std::string("the whole editor") : "the window " + shot->window) +
                                                         (options_.background ? " (drawn offscreen: the editor runs in the background)" : "")));
        }
        editorShots_.clear();
    }
    if (!uiWaits_.empty()) updateUiWaits();
}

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
