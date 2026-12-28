// The editor in the background for an AI assistant (docs/design/agent-mode.md): the main loop's frame plan
// (the window or offscreen frames, the frame limit), the wake-up of the loop when a tool call comes in, and what
// may not happen while nobody looks (native dialogs, other programs' windows, sound, the system clipboard).
//
// Normal mode is unchanged: the window is shown, frames go to it (vsync), and only a minimized window that a tool
// call needs frames from (a screenshot) draws offscreen for that time.
#include <algorithm>
#include <chrono>
#include <cmath>

#include <SDL3/SDL_video.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "CrashHandler.h"
#include "EditorApp.h"
#include "LogBuffer.h"
#include "me/core/Log.h"
#include "me/editor/LongWork.h"
#include "mcp/McpServer.h"

namespace me::editor {

using nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;


void EditorApp::initAgentMode() {
    agent_.configure(options_.background, options_.activeFps, options_.idleFps, mcpSettings(settings_));
    readQuitLimits();
    // a tool call queued for the main thread ends the frame limiter's wait at once
    tools_.setWake([this] { agent_.wake(); });
    if (!options_.background) return;
    setCrashMessageQuiet(true);  // a crash: the report file, no message box
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;  // never touch the user's cursor
    logInfo("background mode: offscreen {}x{}, {} / {} fps (active / idle), sound {}", options_.backgroundWidth, options_.backgroundHeight,
            agent_.activeFps, agent_.idleFps, agent_.muted ? "off" : "on");
}

// ---- an editor nobody uses any more (UnusedEditor.h)

// The command line wins, then the user's own preferences: also when this editor has a settings folder of its own (its copy
// of them is from its first start). They are read again when they change.
void EditorApp::readQuitLimits() {
    UnusedEditor::Limits limits;
    EditorSettings user;
    const fs::path folder = options_.sharedUserDir.empty() ? options_.userDir : options_.sharedUserDir;
    if (user.load(folder / "settings.json")) {
        const json& s = mcpSettings(user);
        limits.idle = std::max(0.0, s.value("backgroundQuitMinutes", limits.idle));
        limits.disconnected = std::max(0.0, s.value("backgroundQuitDisconnectedMinutes", limits.disconnected));
    }
    if (options_.quitIdleMinutes >= 0) limits.idle = options_.quitIdleMinutes;
    if (options_.quitDisconnectedMinutes >= 0) limits.disconnected = options_.quitDisconnectedMinutes;
    agent_.quitLimits = limits;
    quitLimitsRead_ = Clock::now();
}

bool EditorApp::usersEditor() const { return !options_.background || (app_ && !app_->hidden()); }

void EditorApp::updateUnused() {
    if (!options_.background || agentTest_ || quit_ || quitAfter_ > 0.0f) return;
    const auto now = Clock::now();
    const double seconds = unusedChecked_ == Clock::time_point{} ? 0.0 : std::chrono::duration<double>(now - unusedChecked_).count();
    unusedChecked_ = now;
    if (now - quitLimitsRead_ > std::chrono::seconds(10)) readQuitLimits();
    // Its window on screen: the user looks at it, so it is theirs.
    const bool busy = usersEditor() || loadTask_ || build_.anyRunning() || projectSettings_.warmup() || packageManager_.installing() ||
                      tools_.pendingCalls() > 0 || !LongWork::all().empty();
    mcp::McpServer* server = aiAssistants_.server();
    const UnusedEditor::Close why = agent_.unused.update(seconds, agent_.quitLimits, busy, server ? server->requests() : 0, server && server->everyoneLeft());
    if (why != UnusedEditor::Close::No && !closeUnused(why)) agent_.unused.restart();
}

bool EditorApp::closeUnused(UnusedEditor::Close why) {
    if (projectOpen_) {
        if (play_.running()) stopPlay();
        const bool scene = scenes_.writeRecoveryCopy(true), rest = recovery_.writeCopies(true);
        if (!scene || !rest) {
            logWarn("{}", tr("No AI assistant uses this editor any more, but it stays open: its unsaved changes could not be kept."));
            return false;
        }
        keepRecovery_ = true;
    }
    logInfo("{}", why == UnusedEditor::Close::Disconnected
                      ? trf("Every AI assistant disconnected {:g} min ago: the editor in the background closes.", agent_.quitLimits.disconnected)
                      : trf("No AI assistant used this editor for {:g} min: the editor in the background closes.", agent_.quitLimits.idle));
    quit_ = true;
    return true;
}

// After a project was opened: what an editor that ended without being closed by anyone left unsaved. An assistant's editor
// goes on where the one that closed itself stopped; everything else is a question.
void EditorApp::checkRecovery() {
    takenBack_ = json::array();
    if (scenes_.checkRecovery(options_.background))
        takenBack_.push_back(edit_.file().empty() ? std::string("a scene without a file") : relativePath(edit_.file()));
    if (recovery_.check().empty()) return;
    if (!options_.background || !recovery_.leftUnused() || !recovery_.filesAreOlder()) {
        openModal(Modal::Recovery);  // one question about the scene and the windows
        return;
    }
    for (const DocumentRecovery::Copy& c : recovery_.found()) takenBack_.push_back(relativePath(c.file));
    recovery_.restore();
}

bool EditorApp::nativeDialogsAllowed() const {
    // not for an agent's click (it could not answer a native dialog); in the background only while the window is on
    // screen (then the user sees the dialog)
    if (agent_.actionRunning()) return false;
    return !options_.background || (app_ && !app_->hidden() && !app_->minimized());
}

bool EditorApp::framesWanted() const { return agent_.framesWanted() || !screenshots_.empty(); }

bool EditorApp::agentBusy() const {
    if (play_.running() && !play_.paused()) return true;  // the game runs: smooth enough to play and to watch
    if (loadTask_ || build_.anyRunning() || projectSettings_.warmup()) return true;
    if (!screenshots_.empty() || !playWatches_.empty() || agent_.frameNeeded || framesWanted()) return true;
    if (tools_.pendingCalls() > 0) return true;
    if (Clock::now() - tools_.lastCallTime() < std::chrono::seconds(2)) return true;  // the agent is at work
    // the window shown and used: as smooth as the active rate
    return window_ && (SDL_GetWindowFlags(window_) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_INPUT_FOCUS)) == SDL_WINDOW_INPUT_FOCUS;
}

EditorApp::FramePlan EditorApp::planFrame() {
    FramePlan plan;
    agent_.frameStarted();
    const bool hidden = app_->hidden();
    const bool minimized = !hidden && app_->minimized();
    const bool onScreen = !hidden && !minimized;

    bool offscreen = false;
    int width = 0, height = 0;
    float scale = 1.0f;
    // editor_screenshot: this frame is drawn offscreen (on screen too: at the window's size; that one frame is not shown)
    const bool shot = !agent_.shots.empty();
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
    const bool quiet = (options_.background && !onScreen) || agent_.actionRunning();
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
    agent_.resolveShotWindows();  // the shots of one window need its rectangle in this frame
    agent_.recorder.endFrame();
    ++agent_.uiFrames;
}

void EditorApp::afterFrame() {
    ++framesDrawn_;
    if (agentTest_) agentSelfTestFrame();
    agent_.finishShots(*app_, options_.background, &EditorApp::encodePng);
    if (!agent_.waits.empty()) updateUiWaits();
}

json EditorApp::windowStatus() const {
    const SDL_WindowFlags flags = window_ ? SDL_GetWindowFlags(window_) : 0;
    const char* state = (flags & SDL_WINDOW_HIDDEN) ? "hidden" : (flags & SDL_WINDOW_MINIMIZED) ? "minimized" : (flags & SDL_WINDOW_INPUT_FOCUS) ? "focused" : "visible";
    int w = 0, h = 0;
    float scale = 1.0f;
    app_->windowSize(w, h, scale);
    json out{{"mode", options_.background ? "background" : "normal"},
             {"build", buildConfig()},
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
        out["closesItself"] = {{"afterMinutesWithoutUse", agent_.quitLimits.idle},
                               {"afterMinutesDisconnected", agent_.quitLimits.disconnected},
                               {"secondsWithoutUse", std::round(agent_.unused.idleSeconds())}};
    } else if (agent_.unfocusedFps > 0) {
        out["fps"] = {{"unfocused", agent_.unfocusedFps}};
    }
    return out;
}

}  // namespace me::editor
