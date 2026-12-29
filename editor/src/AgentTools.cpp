// Tools for an AI assistant that works with the editor in the background (docs/design/agent-mode.md): the window
// (editor_window), the editor's state and UI as JSON (editor_state, editor_ui_tree), a picture of the UI
// (editor_screenshot), waiting on the editor's side (editor_wait).
#include <algorithm>
#include <fstream>
#include <thread>

#include <SDL3/SDL_video.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "EditorApp.h"
#include "LogBuffer.h"
#include "me/editor/LongWork.h"
#include "me/editor/AssetDocument.h"
#include "me/core/Log.h"
#include "me/net/HttpServer.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;
using Clock = std::chrono::steady_clock;

namespace {

std::string lowerText(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return needle.empty() || lowerText(haystack).find(lowerText(needle)) != std::string::npos;
}

// The popups open now (ImGui's stack): their visible titles.
std::vector<std::string> openPopupTitles() {
    std::vector<std::string> out;
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return out;
    for (const ImGuiPopupData& p : g->OpenPopupStack) {
        if (!p.Window) continue;
        std::string name = p.Window->Name;
        name = name.substr(0, name.find("##"));
        out.push_back(name.empty() ? std::string(p.Window->Name) : name);
    }
    return out;
}

const char* kWriteToHelp = "Also write the result as JSON to this file under Library/Automation/ of the project (e.g. 'state-before.json'), for "
                           "reports and comparisons. The answer is the same.";

}  // namespace

std::string EditorApp::writeAutomation(const ToolArgs& args, const json& value) {
    if (!args.has("writeTo")) return {};
    requireProject();
    std::string name = args.string("writeTo");
    const fs::path rel = pathFromUtf8(name);
    if (name.empty() || rel.is_absolute() || rel.has_root_name() || name.find("..") != std::string::npos)
        throw ToolError("writeTo is a file name (or sub/folder/name) inside Library/Automation/, e.g. 'state.json'.");
    fs::path file = project_.libraryDir() / "Automation" / rel;
    if (file.extension() != ".json") file += ".json";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) throw ToolError("Cannot write " + pathToUtf8(file));
    out << value.dump(2) << "\n";
    return relativePath(file);
}

json EditorApp::tasksState() const {
    json tasks = json::array();
    if (loadTask_)
        tasks.push_back({{"task", "Opening the project"}, {"title", loadTask_->title()}, {"step", loadTask_->currentStep()}, {"progress", loadTask_->progress()}});
    if (build_.scripts.job.running()) tasks.push_back({{"task", "Building the scripts (C#)"}});
    if (build_.packages.job.running()) tasks.push_back({{"task", "Building native packages (C++)"}});
    if (build_.game.job.running()) tasks.push_back({{"task", "Building the game"}});
    if (projectSettings_.warmup()) tasks.push_back({{"task", "Shader warm-up"}, {"progress", projectSettings_.warmup()->progress()}});
    if (playWarmup_ && playWarmup_->progress() < 1.0f) tasks.push_back({{"task", "Shader warm-up of play mode"}, {"progress", playWarmup_->progress()}});
    if (ctx_ && ctx_->pendingPipelines() > 0) tasks.push_back({{"task", "Compiling shaders (pipelines)"}, {"pending", ctx_->pendingPipelines()}});
    if (packageManager_.loadingRegistry()) tasks.push_back({{"task", "Loading the package registry"}});
    if (packageManager_.installing()) tasks.push_back({{"task", "Installing a package from the registry"}, {"package", packageManager_.installingId()}});
    for (const std::string& name : LongWork::all()) tasks.push_back({{"task", name}});  // bakes of packages
    return tasks;
}

json EditorApp::windowsState() const {
    json list = json::array();
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return list;
    ImGuiWindow* nav = g->NavWindow ? (g->NavWindow->RootWindow ? g->NavWindow->RootWindow : g->NavWindow) : nullptr;
    for (ImGuiWindow* w : g->Windows) {
        if (w->Flags & (ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_Popup | ImGuiWindowFlags_NoInputs)) continue;  // (NoInputs: overlays)
        if ((w->Flags & ImGuiWindowFlags_ChildWindow) && !w->DockIsActive) continue;  // a docked window is a child of its dock node
        if (!w->Active || w->DockNodeAsHost) continue;  // not drawn this frame, or the dock space behind the windows
        const std::string name = w->Name;
        if (name.rfind("Debug##", 0) == 0 || name == "##MainMenuBar" || name == "##agentBar" || name.rfind("WindowOverViewport_", 0) == 0) continue;
        const size_t ids = name.find("###");
        const std::string title = name.substr(0, name.find("##"));
        json e{{"window", ids == std::string::npos ? title : name.substr(ids + 3)}, {"title", title}};
        const bool shown = !w->Hidden && !w->SkipItems && !w->Collapsed;
        e["onTop"] = shown;  // false: a tab behind another one, or collapsed (editor_focus_window brings it to the front)
        if (w->DockIsActive) e["docked"] = true;
        if (w == nav) e["focused"] = true;
        if (w->Collapsed) e["collapsed"] = true;
        e["rect"] = {std::round(w->Pos.x), std::round(w->Pos.y), std::round(w->Size.x), std::round(w->Size.y)};
        list.push_back(std::move(e));
    }
    return list;
}

json EditorApp::popupsState(const UiRecording& rec) const {
    json list = json::array();
    for (size_t i = 0; i < rec.windows.size(); ++i) {
        const UiWindow& w = rec.windows[i];
        if (w.root >= 0 || (w.kind != "modal" && w.kind != "popup" && w.kind != "menu" && w.kind != "combo")) continue;
        json buttons = json::array(), fields = json::array();
        std::vector<uint32_t> seen;
        for (int index : w.items) {
            const UiItem& it = rec.items[static_cast<size_t>(index)];
            if (std::find(seen.begin(), seen.end(), it.id) != seen.end() || it.clipped) continue;
            seen.push_back(it.id);
            if (it.type == "button" || it.type == "menuItem" || it.type == "option" || it.type == "menu" || it.type == "selectable") {
                json b{{"label", it.displayLabel}, {"path", it.path}};
                if (it.disabled) b["disabled"] = true;
                if (it.status & ImGuiItemStatusFlags_Checkable) b["checked"] = (it.status & ImGuiItemStatusFlags_Checked) != 0;
                if (buttons.size() < 60) buttons.push_back(std::move(b));
            } else if (it.type == "field" || it.type == "checkbox" || it.type == "combo") {
                if (fields.size() < 30) fields.push_back(rec.itemJson(index));
            }
        }
        json p{{"kind", w.kind}, {"title", w.title}, {"window", w.key}};
        if (!w.opener.empty()) p["openedBy"] = w.opener;
        if (!w.text.empty()) p["text"] = w.text;
        p["buttons"] = std::move(buttons);
        if (!fields.empty()) p["fields"] = std::move(fields);
        list.push_back(std::move(p));
    }
    return list;
}

json EditorApp::editorState(const UiRecording& rec) {
    json out;
    out["window"] = windowStatus();
    if (loadTask_ || !projectOpen_) {
        out["project"] = nullptr;
        if (!projectOpen_ && !loadTask_) out["hint"] = "No project is open (the start screen): open a project with project_open (or create one with project_create).";
    }
    if (projectOpen_) {
        out["project"] = {{"name", project_.name}, {"folder", pathToUtf8(project_.root)}};
        json scene{{"file", edit_.file().empty() ? json(nullptr) : json(relativePath(edit_.file()))},
                   {"unsavedChanges", edit_.dirty()},
                   {"entities", edit_.world().entityCount()}};
        out["scene"] = std::move(scene);
        json documents = json::array();
        for (const AssetDocument* d : AssetDocument::all())
            if (d->dirty()) documents.push_back(d->name());
        if (!documents.empty()) out["unsavedWindows"] = std::move(documents);
        json selection = json::object();
        if (!selection_.showsFile()) {
            json entities = json::array();
            for (EntityId e : selectedEntities()) entities.push_back(e);
            selection["entities"] = std::move(entities);
        } else if (!selection_.file().empty()) {
            selection["file"] = relativePath(selection_.file());
        }
        out["selection"] = std::move(selection);
        json play{{"running", play_.running()}};
        if (play_.running()) {
            play["paused"] = play_.paused();
            play["clients"] = play_.session()->clientCount();
            play["time"] = play_.session()->time();
            play["gameClient"] = game_.clientIndex();
        }
        out["playMode"] = std::move(play);
        out["scripts"] = {{"building", build_.scripts.job.running()}, {"lastBuildFailed", build_.scripts.lastFailed}};
    }
    out["windows"] = windowsState();
    out["popups"] = popupsState(rec);
    out["tasks"] = tasksState();
    // what the console said: the last warnings / errors, and how many errors are new since the last editor_state
    json notes = json::array();
    int newErrors = 0;
    uint64_t lastSeq = agent_.stateErrorsSeq;
    std::vector<json> recent;
    LogBuffer::instance().forEach([&](const LogBuffer::Line& l) {
        if (l.level >= LogLevel::Error && l.seq > agent_.stateErrorsSeq) ++newErrors;
        if (l.level >= LogLevel::Warn) recent.push_back({{"level", l.level == LogLevel::Error ? "error" : "warning"}, {"text", l.text.substr(0, 300)}, {"seq", l.seq}});
        lastSeq = std::max(lastSeq, l.seq);
    });
    for (size_t i = recent.size() > 8 ? recent.size() - 8 : 0; i < recent.size(); ++i) notes.push_back(recent[i]);
    out["notifications"] = std::move(notes);
    out["newConsoleErrors"] = newErrors;
    agent_.stateErrorsSeq = lastSeq;
    const std::vector<std::string> blocked = agent_.takeBlocked();
    if (!blocked.empty()) out["notOpened"] = blocked;  // native windows the background did not open
    return out;
}

void EditorApp::updateUiWaits() {
    const auto now = Clock::now();
    const std::vector<std::string> popups = openPopupTitles();
    for (auto it = agent_.waits.begin(); it != agent_.waits.end();) {
        UiWait& w = *it;
        ++w.framesSeen;
        bool met = false;
        std::string what;
        if (w.until == "frames") {
            met = w.framesSeen >= w.frames;
        } else if (w.until == "tasksDone") {
            met = tasksState().empty() && !loadTask_;
        } else if (w.until == "popupOpen" || w.until == "popupClosed") {
            const auto match = std::find_if(popups.begin(), popups.end(), [&](const std::string& t) { return contains(t, w.text); });
            met = (w.until == "popupOpen") == (match != popups.end());
            if (met && match != popups.end()) what = *match;
        } else if (w.until == "log") {
            LogBuffer::instance().forEach([&](const LogBuffer::Line& l) {
                if (!met && l.seq > w.logAfter && contains(l.text, w.text)) {
                    met = true;
                    what = l.text.substr(0, 300);
                }
            });
        } else if (w.until == "windowShown") {
            for (const json& e : windowsState())
                if ((contains(e.value("window", std::string()), w.text) || contains(e.value("title", std::string()), w.text)) && e.value("onTop", false))
                    met = true, what = e.value("window", std::string());
        }
        const bool timedOut = !met && now >= w.deadline;
        if (!met && !timedOut) {
            ++it;
            continue;
        }
        json result{{"met", met},
                    {"until", w.until},
                    {"seconds", std::chrono::duration<double>(now - w.start).count()},
                    {"frames", w.framesSeen},
                    {"popups", popups},
                    {"tasks", tasksState()}};
        if (!what.empty()) result["matched"] = what;
        if (timedOut) result["timedOut"] = true;
        w.reply.finish(ToolResult::json(result));
        it = agent_.waits.erase(it);
    }
}

bool EditorApp::showClientInGameView(int index) {
    if (!play_.running() || index < 0 || index >= play_.session()->clientCount()) return false;
    game_.showClient(index);
    return true;
}

std::string EditorApp::applyPointer(const json& step) {
    if (!play_.running()) throw ToolError("Play mode is not running (play_start).");
    if (!step.is_object()) throw ToolError("A pointer step is an object: {\"action\": \"click\", \"x\": 0.5, \"y\": 0.5}.");
    const int client = static_cast<int>(step.value("client", static_cast<int64_t>(game_.clientIndex())));
    if (client < 0 || client >= play_.session()->clientCount()) throw ToolError("client must be 0.." + std::to_string(play_.session()->clientCount() - 1));
    std::string note;
    if (client != game_.clientIndex()) {  // the game's UI and its view size are those of the client in the Game view
        game_.showClient(client);
        note = " (the Game view shows client" + std::to_string(client) + " now)";
    }
    ClientHost& host = play_.session()->client(client);
    const std::string action = step.value("action", std::string("click"));
    const bool pixels = step.value("pixels", false);
    const float w = std::max(game_.size().x, 1.0f), h = std::max(game_.size().y, 1.0f);
    auto at = [&](const char* kx, const char* ky, float& x, float& y) {
        if (!step.contains(kx) || !step.contains(ky) || !step[kx].is_number() || !step[ky].is_number())
            throw ToolError(std::string("give ") + kx + " and " + ky + (pixels ? " (pixels of the Game view)" : " (0..1 across the Game view, 0,0 = top left)"));
        x = step[kx].get<float>();
        y = step[ky].get<float>();
        if (!pixels) x *= w, y *= h;
    };
    const std::string buttonName = step.value("button", std::string("left"));
    const int button = buttonName == "right" ? kMouseRight : buttonName == "middle" ? kMouseMiddle : kMouseLeft;
    using Step = ClientHost::SimulatedStep;
    using Kind = Step::Kind;
    auto move = [&](float x, float y) { host.queueSimulated({Kind::Move, x, y}); };
    auto press = [&](bool down) {
        Step s{Kind::Button};
        s.code = button;
        s.down = down;
        host.queueSimulated(s);
    };
    const std::string who = "client" + std::to_string(client) + " pointer";
    char where[64];
    if (action == "release") {
        host.queueSimulated({Kind::Release});
        return who + ": released (the player's mouse again)" + note;
    }
    float x = 0, y = 0;
    at("x", "y", x, y);
    std::snprintf(where, sizeof(where), " at %.0f, %.0f px", x, y);
    if (action == "move") {
        move(x, y);
    } else if (action == "click") {
        move(x, y);
        press(true);
        press(false);
    } else if (action == "down" || action == "up") {
        move(x, y);
        press(action == "down");
    } else if (action == "drag") {
        float tx = 0, ty = 0;
        at("toX", "toY", tx, ty);
        const int steps = static_cast<int>(std::clamp<int64_t>(step.value("steps", static_cast<int64_t>(8)), 1, 600));
        move(x, y);
        press(true);
        for (int i = 1; i <= steps; ++i) move(x + (tx - x) * static_cast<float>(i) / static_cast<float>(steps), y + (ty - y) * static_cast<float>(i) / static_cast<float>(steps));
        press(false);
    } else if (action == "scroll") {
        move(x, y);
        host.queueSimulated({Kind::Wheel, 0.0f, step.value("dy", -1.0f)});
    } else {
        throw ToolError("action must be move, click, down, up, drag, scroll or release.");
    }
    return who + ": " + action + where + note;
}

void EditorApp::registerAgentTools() {
    tools_.add({
        .name = "play_pointer",
        .title = "Simulate the mouse in play mode",
        .description =
            "Plays the mouse for one client of running play mode, without the real mouse and without the Game view's focus "
            "(works in the background): the game's code reads it (Input.MousePosition, mouse buttons, input actions bound "
            "to the mouse - e.g. click-to-move through the screen to the world) and so does the game's UI (package me.ui). "
            "x, y: 0..1 across the Game view (0,0 = top left), or pixels with pixels = true. action: move, click (press and "
            "release), down / up (hold a button), drag (to toX, toY in 'steps' frames), scroll (dy notches, + = up), release "
            "(the player's mouse again; it stays simulated at its last place until then). One step per frame, in order. "
            "The client is shown in the Game view (its UI and view size count). For a UI element by name use ui_interact; "
            "for timed scenarios give play_run 'inputs' with {at, pointer: {...these arguments}}.",
        .input = ToolSchema()
                     .choice("action", "What to do (default click)", {"move", "click", "down", "up", "drag", "scroll", "release"})
                     .number("x", "0..1 from the left of the Game view (pixels with pixels = true)")
                     .number("y", "0..1 from the top")
                     .number("toX", "drag: where to")
                     .number("toY", "")
                     .integer("steps", "drag: frames the move takes (default 8)")
                     .number("dy", "scroll: notches, + up / away (default -1)")
                     .choice("button", "left (default), right or middle", {"left", "right", "middle"})
                     .boolean("pixels", "x / y are pixels of the Game view instead of 0..1")
                     .integer("client", "Client index 0, 1, ... (default: the client in the Game view)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                requireProject();
                return ToolResult::json({{"done", applyPointer(args.all())}, {"viewSize", {game_.size().x, game_.size().y}}});
            },
    });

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
            "nothing happens), muted turns the sound of play mode off or on. closesItself: an editor in the background that is not "
            "used closes after that many minutes without a tool call (0: never); close it with editor_quit when you are done.",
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

    tools_.add({
        .name = "editor_state",
        .title = "The editor's state",
        .description =
            "What the editor shows and does right now, as JSON - use it instead of a screenshot of the desktop to find out what "
            "is going on: the window and mode (background or on screen), the project and the open scene (file, unsaved "
            "changes), windows with unsaved changes of their file (unsavedWindows), the selection, play mode, the editor's windows ('window' is the id other tools take; onTop = false: a "
            "tab behind another one), open popups and dialogs with their title, text, buttons and fields (e.g. an 'Unsaved "
            "changes' question: answer it with editor_ui_action click on a button's path), running tasks with progress "
            "(opening the project, script / game builds, shader compiles), the last warnings and errors of the console and "
            "how many errors are new since the previous editor_state, and native windows the background did not open "
            "(notOpened). Records one frame (a few ms). For the widgets of a window: editor_ui_tree.",
        .input = ToolSchema().string("writeTo", kWriteToHelp),
        .readOnly = true,
        .timeoutSeconds = 30,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                ToolReply reply = call.defer();
                const json argsCopy = args.all();
                agent_.recorder.request([this, reply, argsCopy](const UiRecording& rec) {
                    try {
                        json state = editorState(rec);
                        const std::string written = writeAutomation(ToolArgs(argsCopy), state);
                        if (!written.empty()) state["writtenTo"] = written;
                        reply.finish(ToolResult::json(state));
                    } catch (const ToolError& e) {
                        reply.finish(ToolResult::error(e.what()));
                    }
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "editor_ui_tree",
        .title = "The editor's widgets",
        .description =
            "The widgets of the editor's windows as JSON, as they are drawn right now: for every button, check box, field "
            "(input / drag / slider: 'value' is the text it shows), combo (value = what is chosen), tree node, header, tab, "
            "menu and menu item its 'path' (Window/Section/.../Label - give it to editor_ui_action), 'id' (stable while the "
            "window shows the same thing), type, label, rect [x, y, width, height] in UI pixels of the editor (0,0 = top "
            "left), and its state (checked, open, disabled, hovered, active, clipped = scrolled out of view). Popups, menus "
            "and combo lists that are open are windows of their own (openedBy). Covers every window: the editor's, the "
            "packages' and C# editor windows. Ask for one window ('Inspector', 'Hierarchy', 'MainMenu', ... - editor_state "
            "lists them) to keep the answer small. Windows behind others (tabs) are not drawn and have no widgets: "
            "editor_focus_window first. Records one frame.",
        .input = ToolSchema()
                     .string("window", "Only this window: its id or title (default: every window drawn)")
                     .integer("maxItems", "At most this many widgets (default 400)")
                     .integer("maxDepth", "Levels under the window (tree nodes, headers; default 8)")
                     .boolean("visibleOnly", "Leave out widgets scrolled out of view (default true)")
                     .string("writeTo", kWriteToHelp),
        .readOnly = true,
        .timeoutSeconds = 30,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                ToolReply reply = call.defer();
                const json argsCopy = args.all();
                agent_.recorder.request([this, reply, argsCopy](const UiRecording& rec) {
                    try {
                        const ToolArgs a(argsCopy);
                        int window = -1;
                        if (a.has("window")) {
                            window = rec.findWindow(a.string("window"));
                            if (window < 0) {
                                json names = json::array();
                                for (const UiWindow& w : rec.windows)
                                    if (w.root < 0 && w.kind != "tooltip") names.push_back(w.key);
                                throw ToolError("No window '" + a.string("window") + "' is drawn now. Drawn: " + names.dump() +
                                                " (a tab behind another one is not drawn: editor_focus_window brings it to the front).");
                            }
                        }
                        json tree = rec.toJson(window, static_cast<int>(std::clamp<int64_t>(a.integer("maxItems", 400), 1, 5000)),
                                               static_cast<int>(std::clamp<int64_t>(a.integer("maxDepth", 8), 0, 32)), a.boolean("visibleOnly", true));
                        const std::string written = writeAutomation(a, tree);
                        if (!written.empty()) tree["writtenTo"] = written;
                        reply.finish(ToolResult::json(tree));
                    } catch (const ToolError& e) {
                        reply.finish(ToolResult::error(e.what()));
                    }
                });
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "editor_screenshot",
        .title = "Screenshot of the editor's UI",
        .description =
            "A PNG picture of the whole editor UI, or of one of its windows ('window': an id or title from editor_state), "
            "drawn offscreen - it works while the editor runs in the background or is minimized, and never shows anything on "
            "the user's screen. Use it when the look matters (layout, colors, what a custom window draws); to find out what "
            "is open or what a widget says, editor_state / editor_ui_tree are faster and exact. The Scene / Game view alone: "
            "view_screenshot.",
        .input = ToolSchema()
                     .string("window", "Only this window (default: the whole editor)")
                     .integer("maxWidth", "Scale down to at most this width in pixels (default 1600)"),
        .readOnly = true,
        .timeoutSeconds = 20,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                auto shot = std::make_shared<EditorShot>();
                shot->window = args.string("window", "");
                shot->maxWidth = static_cast<uint32_t>(std::clamp<int64_t>(args.integer("maxWidth", 1600), 64, 4096));
                shot->reply = call.defer();
                agent_.shots.push_back(std::move(shot));
                return ToolResult{};
            },
    });

    tools_.add({
        .name = "editor_wait",
        .title = "Wait in the editor",
        .description =
            "Waits on the editor's side until something happens, instead of calling editor_state again and again: "
            "until = 'tasksDone' (no build, bake, project opening, shader compile or warm-up runs), 'popupOpen' / 'popupClosed' "
            "(a popup, menu or dialog whose title contains 'text' - any when text is empty), 'log' (a console line "
            "containing 'text' after this call), 'windowShown' (a window whose id or title contains 'text' is drawn on "
            "top), 'frames' (this many frames were drawn). Answers with met = true, or met = false and timedOut after "
            "timeoutSeconds (default 30, at most 600), plus the open popups and running tasks.",
        .input = ToolSchema()
                     .choice("until", "What to wait for", {"tasksDone", "popupOpen", "popupClosed", "log", "windowShown", "frames"}, true)
                     .string("text", "popup / log / windowShown: the text to look for (case-insensitive)")
                     .integer("frames", "frames: how many (default 1)")
                     .number("timeoutSeconds", "Give up after this long (default 30)"),
        .readOnly = true,
        .timeoutSeconds = 610,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                UiWait w;
                w.until = args.string("until");
                w.text = args.string("text", "");
                w.frames = static_cast<int>(std::clamp<int64_t>(args.integer("frames", 1), 1, 100000));
                w.logAfter = LogBuffer::instance().lastSeq();
                w.start = Clock::now();
                w.deadline = w.start + std::chrono::milliseconds(static_cast<int64_t>(std::clamp(args.number("timeoutSeconds", 30.0), 0.05, 600.0) * 1000.0));
                if (w.until == "log" && w.text.empty()) throw ToolError("until = 'log' needs the text to wait for.");
                w.reply = call.defer();
                agent_.waits.push_back(std::move(w));
                return ToolResult{};
            },
    });

    registerAgentActionTool();  // editor_ui_action (AgentInput.cpp)
    registerBuiltClientTools();
}

namespace {

// One request to a built client's automation endpoint (runtime/client/Automation.h). Throws ToolError.
json askClient(const fs::path& file, json body, int timeoutMs = 25000) {
    std::ifstream in(file);
    const json info = json::parse(in, nullptr, false);
    if (!info.is_object() || !info.contains("port"))
        throw ToolError("The client's automation endpoint is not up yet (it starts with the game): try again in a moment.");
    HttpRequest req;
    req.method = "POST";
    req.path = "/";
    req.headers["authorization"] = "Bearer " + info.value("token", std::string());
    req.headers["content-type"] = "application/json";
    req.body = body.dump();
    HttpResponse res;
    std::string error;
    if (!httpRequest("127.0.0.1", static_cast<uint16_t>(info.value("port", 0)), req, res, timeoutMs, &error))
        throw ToolError("The client did not answer (" + error + "): has it exited? build_client_status / game_log.");
    const json answer = json::parse(res.body, nullptr, false);
    if (res.status != 200) throw ToolError(answer.is_object() ? answer.value("error", res.body) : res.body);
    return answer;
}

}  // namespace

void EditorApp::registerBuiltClientTools() {
    // the endpoint file of a client (any thread)
    auto endpoint = [this](const ToolArgs& args) {
        const int client = static_cast<int>(args.integer("client", 0));
        const std::map<int, std::filesystem::path> endpoints = build_.clientEndpoints();
        auto it = endpoints.find(client);
        if (it == endpoints.end()) {
            std::string known;
            for (const auto& [index, file] : endpoints) known += (known.empty() ? "" : ", ") + std::to_string(index);
            throw ToolError(endpoints.empty()
                                ? "No built client runs in the background: game_build with run = true and background = true starts them."
                                : "No client " + std::to_string(client) + " (running: " + known + ").");
        }
        return it->second;
    };
    const char* clientArg = "Which client (0, 1, ... in the order they were started; default 0)";

    tools_.add({
        .name = "game_log",
        .title = "Log of the built game",
        .description = "The last lines a built game's processes wrote: the dedicated server ('server') and the clients ('client0', ...) "
                       "started by game_build with run = true and background = true (a client also writes its own log file, read "
                       "here). Use it to see why a client did not connect or what the server logged.",
        .input = ToolSchema().string("process", "'server' or 'client0', 'client1', ... (default: all)").integer("lines", "How many last lines (default 60)"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                const std::string want = args.string("process", "");
                const size_t lines = static_cast<size_t>(std::clamp<int64_t>(args.integer("lines", 60), 1, 2000));
                json out = json::object();
                for (const RunningGame& g : build_.running) {
                    const std::string name = g.server ? "server" : g.clientIndex >= 0 ? "client" + std::to_string(g.clientIndex) : g.label;
                    if (!want.empty() && want != name) continue;
                    std::vector<std::string> text;
                    if (!g.logFile.empty()) {  // a client: its log file
                        std::ifstream in(g.logFile);
                        for (std::string line; std::getline(in, line);) text.push_back(line);
                    } else if (g.log) {
                        std::lock_guard lock(g.log->mutex);
                        text.assign(g.log->lines.begin(), g.log->lines.end());
                    }
                    if (text.size() > lines) text.erase(text.begin(), text.end() - static_cast<std::ptrdiff_t>(lines));
                    out[name] = {{"running", true}, {"lines", text}};
                    if (!g.log && g.logFile.empty()) out[name]["note"] = "started with a window (not in the background): its output is not captured";
                }
                if (out.empty()) throw ToolError(want.empty() ? "No game process runs (game_build with run = true)." : "No process '" + want + "'.");
                return ToolResult::json(out);
            },
    });

    tools_.add({
        .name = "build_client_status",
        .title = "Status of a built client",
        .description = "Whether a client of the built game (started in the background by game_build) runs, is connected, which map, its "
                       "frame rate and view size, held input actions, and the operations its automation endpoint offers.",
        .input = ToolSchema().integer("client", clientArg),
        .thread = ToolThread::Worker,
        .readOnly = true,
        .handler = [endpoint](const ToolArgs& args, ToolCall&) { return ToolResult::json(askClient(endpoint(args), {{"op", "status"}})); },
    });

    tools_.add({
        .name = "build_client_input",
        .title = "Input for a built client",
        .description = "Plays the player in a client of the built game (background): an input action like play_input (action, mode "
                       "press / hold / value / release / releaseAll, x, y, seconds), or the mouse like play_pointer with pointer = "
                       "{action: move / click / down / up / drag / scroll / release, x, y (0..1 of the view, or pixels = true), toX, toY, "
                       "dy, button}.",
        .input = ToolSchema()
                     .integer("client", clientArg)
                     .string("action", "Input action ('Player/Jump' or 'Jump')")
                     .choice("mode", "press (default), hold, value, release, releaseAll", {"press", "hold", "value", "release", "releaseAll"})
                     .number("x", "value: X")
                     .number("y", "value: Y")
                     .number("seconds", "press / hold / value: how long")
                     .object("pointer", "The simulated mouse instead (play_pointer's arguments)"),
        .thread = ToolThread::Worker,
        .handler =
            [endpoint](const ToolArgs& args, ToolCall&) {
                json body = args.has("pointer") ? args.get("pointer") : args.all();
                body["op"] = args.has("pointer") ? "pointer" : "input";
                body.erase("client");
                return ToolResult::json(askClient(endpoint(args), body));
            },
    });

    tools_.add({
        .name = "build_client_ui",
        .title = "UI of a built client",
        .description = "The game's UI (package me.ui) in a client of the built game (background). Without action: every element with "
                       "type, name, rect (view pixels), text, value, checked, visible, focused (like ui_status). With element + action: "
                       "uses it like ui_interact (click, toggle, setValue, setText with submit, select with option, focus, navigate with "
                       "direction) through the client's simulated mouse and keyboard, then answers with the element's state and the UI "
                       "events it caused.",
        .input = ToolSchema()
                     .integer("client", clientArg)
                     .string("element", "Element name or path")
                     .choice("action", "What to do (omit to list)", {"click", "toggle", "setValue", "setText", "select", "focus", "navigate"})
                     .number("value", "setValue")
                     .string("text", "setText")
                     .boolean("submit", "setText: press Enter afterwards")
                     .property("option", {{"description", "select: text or index"}})
                     .choice("direction", "navigate", {"up", "down", "left", "right", "submit", "cancel"})
                     .integer("entity", "Only this UI document"),
        .thread = ToolThread::Worker,
        .timeoutSeconds = 40,
        .handler =
            [endpoint](const ToolArgs& args, ToolCall&) {
                const fs::path file = endpoint(args);
                if (!args.has("action")) return ToolResult::json(askClient(file, {{"op", "ui_status"}}));
                json body = args.all();
                body.erase("client");
                body["op"] = "ui_interact";
                json first = askClient(file, body);
                const uint64_t from = first.value("lastEvent", uint64_t{0});
                for (int again = 0; first.value("again", false) && again < 3; ++again) {  // a dropdown opened: then its option
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    first = askClient(file, body);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(400));  // the steps run on the client's frames
                json status = askClient(file, {{"op", "ui_status"}});
                json element = nullptr;
                for (const json& doc : status.value("documents", json::array()))
                    for (const json& e : doc.value("elements", json::array()))
                        if (e.value("name", std::string()) == args.string("element", "")) element = e;
                const json events = askClient(file, {{"op", "ui_events"}, {"after", from}});
                return ToolResult::json({{"action", args.string("action")}, {"after", element}, {"uiEvents", events.value("events", json::array())}});
            },
    });

    tools_.add({
        .name = "build_client_screenshot",
        .title = "Screenshot of a built client",
        .description = "A PNG picture of what a client of the built game (started in the background by game_build) shows: the scene and "
                       "the game's UI, drawn offscreen.",
        .input = ToolSchema().integer("client", clientArg).integer("maxWidth", "Scale down to at most this width (default 1280)"),
        .thread = ToolThread::Worker,
        .readOnly = true,
        .handler =
            [endpoint](const ToolArgs& args, ToolCall&) {
                const json shot = askClient(endpoint(args), {{"op", "screenshot"}, {"maxWidth", args.integer("maxWidth", 1280)}});
                const std::string b64 = shot.value("png", std::string());
                std::string bytes;  // base64 -> bytes
                bytes.reserve(b64.size() * 3 / 4);
                uint32_t acc = 0;
                int bits = 0;
                for (char c : b64) {
                    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
                    if (v < 0) continue;
                    acc = (acc << 6) | static_cast<uint32_t>(v);
                    bits += 6;
                    if (bits >= 8) {
                        bits -= 8;
                        bytes.push_back(static_cast<char>((acc >> bits) & 0xFF));
                    }
                }
                return ToolResult::image(std::move(bytes), "image/png",
                                         std::to_string(shot.value("width", 0)) + "x" + std::to_string(shot.value("height", 0)) + " PNG of client" +
                                             std::to_string(args.integer("client", 0)) + " of the built game");
            },
    });
}

}  // namespace me::editor
