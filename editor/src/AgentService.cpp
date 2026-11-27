#include "AgentService.h"

#include <algorithm>

#include <imgui.h>
#include <imgui_internal.h>

#include "me/core/Log.h"
#include "me/render/AppWindow.h"

namespace me::editor {

using nlohmann::json;

void AgentService::configure(bool background, int activeFpsFlag, int idleFpsFlag, const json& s) {
    activeFps = activeFpsFlag > 0 ? std::clamp(activeFpsFlag, 5, 240) : std::clamp(s.value("backgroundActiveFps", 30), 5, 240);
    idleFps = idleFpsFlag > 0 ? std::clamp(idleFpsFlag, 1, 60) : std::clamp(s.value("backgroundIdleFps", 8), 1, 60);
    unfocusedFps = std::clamp(s.value("unfocusedFps", 0), 0, 240);
    muted = background && s.value("backgroundMuted", true);
}

void AgentService::settingsChanged(bool background, int activeFpsFlag, int idleFpsFlag, const json& s) {
    unfocusedFps = std::clamp(s.value("unfocusedFps", 0), 0, 240);
    if (background && activeFpsFlag <= 0) activeFps = std::clamp(s.value("backgroundActiveFps", 30), 5, 240);
    if (background && idleFpsFlag <= 0) idleFps = std::clamp(s.value("backgroundIdleFps", 8), 1, 60);
}

void AgentService::waitForWork(int milliseconds) {
    const auto deadline = frameStart_ + std::chrono::milliseconds(milliseconds);
    std::unique_lock lock(wakeMutex_);
    wakeCv_.wait_until(lock, deadline, [this] { return woken_; });
    woken_ = false;
}

void AgentService::wake() {
    {
        std::lock_guard lock(wakeMutex_);
        woken_ = true;
    }
    wakeCv_.notify_one();
}

void AgentService::blocked(const std::string& what) {
    logInfo("background mode: not opened: {}", what);
    std::lock_guard lock(wakeMutex_);
    if (blocked_.size() < 32) blocked_.push_back(what);
}

std::vector<std::string> AgentService::takeBlocked() {
    std::lock_guard lock(wakeMutex_);
    std::vector<std::string> out;
    out.swap(blocked_);
    return out;
}

void AgentService::resolveShotWindows() {
    // the shots of one window need its rectangle in this frame
    for (const auto& shot : shots) {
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
}

void AgentService::finishShots(render::AppWindow& window, bool background, const EncodePng& encodePng) {
    if (shots.empty()) return;
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    const bool read = window.offscreen() && window.readFrame(rgba, width, height);
    const float scale = window.offscreenWidth() > 0 ? static_cast<float>(width) / static_cast<float>(window.offscreenWidth()) : 1.0f;
    for (const auto& shot : shots) {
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
                                                     (background ? " (drawn offscreen: the editor runs in the background)" : "")));
    }
    shots.clear();
}

}  // namespace me::editor
