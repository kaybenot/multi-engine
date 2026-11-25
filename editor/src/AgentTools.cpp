// Tools for an AI assistant that works with the editor in the background (docs/design/agent-mode.md): the window
// (editor_window), later the editor's state and UI as JSON and virtual input.
#include <algorithm>

#include <SDL3/SDL_video.h>

#include "EditorApp.h"
#include "me/core/Log.h"

namespace me::editor {

using nlohmann::json;

void EditorApp::registerAgentTools() {
    tools_.add({
        .name = "editor_window",
        .title = "Editor window and background mode",
        .description =
            "The editor's own window on the user's desktop and the background mode. With action 'status' (default) it only "
            "reads: mode ('background' when the editor was started for an AI assistant with --background, else 'normal'), "
            "window ('hidden', 'minimized', 'visible', 'focused'), drawing ('window', 'offscreen' or 'nothing'), the frame "
            "limits (fps active / idle), whether sound is off and whether native dialogs may open. In the background the "
            "window stays hidden and every tool works (screenshots, play mode, the UI tools): there is no need to show it. "
            "'show' puts it on the user's screen WITHOUT taking the focus from what they are doing (a full-screen game "
            "stays in front) - only do it when the user asked to see the editor; activate = true also brings it to the "
            "front. 'hide' takes it off the screen again, 'restore' un-minimizes it, 'minimize' minimizes it. activeFps / "
            "idleFps change the background's frame limits for this session (active: play mode, tasks, tool calls; idle: "
            "nothing happens), muted turns the sound of play mode off or on.",
        .input = ToolSchema()
                     .choice("action", "What to do (default status)", {"status", "show", "hide", "restore", "minimize"})
                     .boolean("activate", "show / restore: also take the focus and come to the front (default false)")
                     .integer("activeFps", "Background: frames per second while something happens (5..240)")
                     .integer("idleFps", "Background: frames per second while nothing happens (1..60)")
                     .boolean("muted", "Sound of play mode and previews off (true) or on (false)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string action = args.string("action", "status");
                const bool activate = args.boolean("activate", false);
                if (args.has("activeFps")) agent_.activeFps = static_cast<int>(std::clamp<int64_t>(args.integer("activeFps"), 5, 240));
                if (args.has("idleFps")) agent_.idleFps = static_cast<int>(std::clamp<int64_t>(args.integer("idleFps"), 1, 60));
                if (args.has("muted")) agent_.muted = args.boolean("muted", agent_.muted);
                if (action == "show" || action == "restore") {
                    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
                    app_->show(activate);
                    if (activate) SDL_RaiseWindow(window_);
                } else if (action == "hide") {
                    app_->hide();
                } else if (action == "minimize") {
                    SDL_MinimizeWindow(window_);
                } else if (action != "status") {
                    throw ToolError("action must be status, show, hide, restore or minimize.");
                }
                SDL_SyncWindow(window_);  // the state below is the new one
                return ToolResult::json(windowStatus());
            },
    });
}

}  // namespace me::editor
