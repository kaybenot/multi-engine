// editor_ui_action: an AI assistant clicks and types in the editor's UI without the real mouse and keyboard and without
// the window's focus (docs/design/agent-mode.md). An action is a list of steps, one per frame: a recording of the UI
// (UiRecorder.h) finds the target, then mouse moves, button and key events go into ImGui's input queue
// (ImGuiIO::Add*Event) - nothing reaches the operating system - and a last recording tells what changed.
//
// While an action runs the user's own mouse moves do not reach ImGui; a click, a key or the wheel of the user on the
// editor's window ends the action with an error ("the user is using the editor"): the user wins.
#include <algorithm>
#include <cctype>
#include <cfloat>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "EditorApp.h"
#include "LogBuffer.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/Log.h"

namespace me::editor {

using nlohmann::json;
using Clock = std::chrono::steady_clock;

struct AgentService::Action {
    ToolReply reply;
    json args;
    std::string action;
    std::deque<std::function<void(Action&)>> ops;  // one per frame
    int lastFrame = -1;
    bool waiting = false;  // a recording is on its way
    bool finished = false;
    UiRecording before, after;
    uint32_t targetId = 0;
    json targetBefore;
    float x = 0, y = 0;
    bool hovered = false, hoverChecked = false;
    std::string coveredBy;  // the window under the mouse when the target did not get it
    std::vector<ImGuiMouseButton> held;
    std::vector<ImGuiKey> heldKeys;
    std::vector<std::string> notes;
    uint64_t logAfter = 0;
    int frames = 0;
    Clock::time_point started;
};

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// "Ctrl", "Enter", "F5", "A", "Left" ... -> an ImGui key (ImGuiKey_None when unknown)
ImGuiKey keyNamed(const std::string& name) {
    const std::string n = lower(name);
    static const std::pair<const char*, ImGuiKey> aliases[] = {
        {"ctrl", ImGuiMod_Ctrl},        {"control", ImGuiMod_Ctrl},   {"shift", ImGuiMod_Shift},       {"alt", ImGuiMod_Alt},
        {"super", ImGuiMod_Super},      {"cmd", ImGuiMod_Super},      {"win", ImGuiMod_Super},         {"esc", ImGuiKey_Escape},
        {"return", ImGuiKey_Enter},     {"del", ImGuiKey_Delete},     {"left", ImGuiKey_LeftArrow},    {"right", ImGuiKey_RightArrow},
        {"up", ImGuiKey_UpArrow},       {"down", ImGuiKey_DownArrow}, {"pgup", ImGuiKey_PageUp},       {"pgdn", ImGuiKey_PageDown},
        {"ins", ImGuiKey_Insert},       {"bksp", ImGuiKey_Backspace}, {"plus", ImGuiKey_Equal},        {"minus", ImGuiKey_Minus},
    };
    for (const auto& [alias, key] : aliases)
        if (n == alias) return key;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
        if (lower(ImGui::GetKeyName(static_cast<ImGuiKey>(k))) == n) return static_cast<ImGuiKey>(k);
    return ImGuiKey_None;
}

// "Ctrl+Shift+Z" -> modifiers + key
bool parseChord(const std::string& text, std::vector<ImGuiKey>& mods, ImGuiKey& key, std::string* error) {
    mods.clear();
    key = ImGuiKey_None;
    size_t start = 0;
    while (start <= text.size()) {
        size_t plus = text.find('+', start);
        if (plus == start && plus != std::string::npos && plus + 1 == text.size()) plus = std::string::npos;  // "Ctrl++"
        std::string part = text.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        if (part.empty() && plus != std::string::npos) part = "+";
        const ImGuiKey k = keyNamed(part);
        if (k == ImGuiKey_None) {
            if (error) *error = "Unknown key '" + part + "' (examples: Enter, Escape, Tab, Delete, F5, A, Ctrl+S, Ctrl+Shift+Z, Up).";
            return false;
        }
        if (k & ImGuiMod_Mask_) mods.push_back(k);
        else key = k;
        if (plus == std::string::npos) break;
        start = plus + 1;
    }
    if (key == ImGuiKey_None && mods.empty()) {
        if (error) *error = "No key in '" + text + "'.";
        return false;
    }
    return true;
}

// the popups / windows of a recording, by key (for what an action opened or closed)
std::vector<std::string> popupKeys(const UiRecording& rec) {
    std::vector<std::string> out;
    for (const UiWindow& w : rec.windows)
        if (w.root < 0 && (w.kind == "modal" || w.kind == "popup" || w.kind == "menu" || w.kind == "combo"))
            out.push_back(w.title.empty() ? w.key : w.title);
    return out;
}
std::vector<std::string> windowKeys(const UiRecording& rec) {
    std::vector<std::string> out;
    for (const UiWindow& w : rec.windows)
        if (w.root < 0 && w.kind == "window" && w.onTop && w.key.rfind("##", 0) != 0) out.push_back(w.key);
    return out;
}
json minus(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    json out = json::array();
    for (const std::string& s : a)
        if (std::find(b.begin(), b.end(), s) == b.end()) out.push_back(s);
    return out;
}

int findById(const UiRecording& rec, uint32_t id) {
    for (int i = static_cast<int>(rec.items.size()) - 1; i >= 0; --i)
        if (rec.items[static_cast<size_t>(i)].id == id) return i;
    return -1;
}

}  // namespace

bool EditorApp::userInputEvent(const SDL_Event& e) {
    switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_TEXT_INPUT: return true;
        default: return false;
    }
}

void EditorApp::finishAgentAction(AgentAction& a, const std::string& error) {
    if (a.finished) return;
    a.finished = true;
    ImGuiIO& io = ImGui::GetIO();
    for (ImGuiMouseButton b : a.held) io.AddMouseButtonEvent(b, false);  // nothing stays pressed
    for (ImGuiKey k : a.heldKeys) io.AddKeyEvent(k, false);
    a.held.clear();
    a.heldKeys.clear();
    agent_.virtualMouse = false;
    agent_.barUntil = Clock::now() + std::chrono::seconds(3);
    if (!error.empty()) {
        json details{{"error", error}};
        if (!a.targetBefore.is_null()) details["target"] = a.targetBefore;
        const std::vector<std::string> blocked = agent_.takeBlocked();
        if (!blocked.empty()) details["notOpened"] = blocked;
        ToolResult r = ToolResult::error(error);
        if (details.size() > 1) r.addText(compactJson(details));
        a.reply.finish(std::move(r));
        return;
    }
    json out{{"action", a.action}, {"frames", a.frames}, {"seconds", std::chrono::duration<double>(Clock::now() - a.started).count()}};
    if (!a.targetBefore.is_null()) {
        out["target"] = a.targetBefore;
        if (a.hoverChecked) out["hovered"] = a.hovered;  // false: something covered it (a popup), or it does not take the mouse
        if (const int t = findById(a.before, a.targetId); a.hoverChecked && !a.hovered && !a.coveredBy.empty() && t >= 0 &&
                                                            a.before.windows[static_cast<size_t>(a.before.items[static_cast<size_t>(t)].window)].key != a.coveredBy)
            out["mouseWasOver"] = a.coveredBy;  // the window on top at that point covers the target
        const int now = findById(a.after, a.targetId);
        if (now >= 0) {
            json after = a.after.itemJson(now);
            json changed = json::object();
            for (const char* field : {"value", "checked", "open", "disabled", "label"})
                if (after.value(field, json()) != a.targetBefore.value(field, json())) changed[field] = after.value(field, json());
            if (!changed.empty()) out["changed"] = std::move(changed);
            out["after"] = std::move(after);
        } else {
            out["targetGone"] = true;  // the widget is not drawn any more (its popup closed, the window changed)
        }
    } else {
        out["at"] = {a.x, a.y};
    }
    const json opened = minus(popupKeys(a.after), popupKeys(a.before)), closed = minus(popupKeys(a.before), popupKeys(a.after));
    if (!opened.empty()) out["popupsOpened"] = opened;
    if (!closed.empty()) out["popupsClosed"] = closed;
    const json wOpened = minus(windowKeys(a.after), windowKeys(a.before)), wClosed = minus(windowKeys(a.before), windowKeys(a.after));
    if (!wOpened.empty()) out["windowsOpened"] = wOpened;
    if (!wClosed.empty()) out["windowsClosed"] = wClosed;
    // a dialog that is open now: what it asks; a tooltip shown now (hover)
    for (const UiWindow& w : a.after.windows) {
        if (w.root < 0 && w.kind == "modal" && !w.text.empty()) out["dialog"] = {{"title", w.title}, {"text", w.text}};
        if (w.kind == "tooltip" && !w.text.empty()) out["tooltip"] = w.text;
    }
    json errors = json::array();
    LogBuffer::instance().forEach([&](const LogBuffer::Line& l) {
        if (l.seq > a.logAfter && l.level >= LogLevel::Error && errors.size() < 10) errors.push_back(l.text.substr(0, 300));
    });
    if (!errors.empty()) out["newErrors"] = std::move(errors);
    const std::vector<std::string> blocked = agent_.takeBlocked();
    if (!blocked.empty()) out["notOpened"] = blocked;  // a native dialog or another program's window was not opened
    if (!a.notes.empty()) out["notes"] = a.notes;
    a.reply.finish(ToolResult::json(out));
}

void EditorApp::updateAgentActions() {
    while (!agent_.actions.empty() && agent_.actions.front()->finished) agent_.actions.pop_front();
    if (agent_.actions.empty()) return;
    AgentAction& a = *agent_.actions.front();
    if (a.waiting || agent_.uiFrames <= a.lastFrame) return;  // one step per frame (a recording: when it is done)
    if (a.ops.empty()) {
        finishAgentAction(a, "");
        return;
    }
    auto op = std::move(a.ops.front());
    a.ops.pop_front();
    a.lastFrame = agent_.uiFrames;
    ++a.frames;
    op(a);
}

void EditorApp::drawAgentBar() {
    if (!agent_.actionRunning() && Clock::now() >= agent_.barUntil) return;
    if (!window_ || (SDL_GetWindowFlags(window_) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))) return;  // nobody would see it
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + 28.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##agentBar", nullptr, flags)) {
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("An AI assistant is using the editor"));
        ImGui::SameLine();
        if (ui::smallButton(tr("Stop"))) {
            for (auto& a : agent_.actions) finishAgentAction(*a, "Stopped by the user.");
            agent_.barUntil = {};
        }
    }
    ImGui::End();
}

void EditorApp::registerAgentActionTool() {
    // What ImGui does not see. The game's: keys, and the mouse while the game locked the cursor, when the Game view
    // has the input (GameView.cpp). An action's: the user's own clicks and keys on the editor's window end it, and
    // their mouse moves do not reach ImGui meanwhile.
    app_->setUiEventFilter([this](const SDL_Event& e) {
        if (game_.takesEvent(e)) return false;
        if (!agent_.actionRunning()) return true;
        if (userInputEvent(e)) {
            for (auto& a : agent_.actions) finishAgentAction(*a, "The user is using the editor (clicked or typed in its window): the action stopped. Try again later, "
                                                                   "or ask the user.");
            return true;
        }
        return e.type != SDL_EVENT_MOUSE_MOTION;
    });
    // the virtual mouse keeps its place over the platform backend's (a focused window with the mouse outside reports it)
    app_->setBeforeNewFrame([this] {
        if (agent_.virtualMouse) ImGui::GetIO().AddMousePosEvent(agent_.virtualMouseX, agent_.virtualMouseY);
    });

    tools_.add({
        .name = "editor_ui_action",
        .title = "Click / type in the editor's UI",
        .description =
            "Works the editor's UI like a user, with a virtual mouse and keyboard: nothing moves the real cursor, takes the "
            "window's focus or needs the window on screen (it works in the background). Target a widget by its 'path' or "
            "'id' from editor_ui_tree / editor_state (e.g. 'MainMenu/File', 'Inspector/Transform/Position[1]', a dialog's "
            "button 'Unsaved changes/Save'), by its label when that is unique, or give x, y (UI pixels, as in rect). "
            "Actions: click, doubleClick, rightClick (context menus), hover (shows the tooltip), drag (to = another target, or "
            "toX / toY; 'keys': modifiers held, e.g. 'Shift'), scroll (dy lines, + = up; 'keys': modifiers held, e.g. 'Ctrl' "
            "to zoom a timeline), type (text into the field that has the keyboard, or the target field), "
            "key ('Ctrl+S', 'Enter', 'Escape', 'Delete', 'F5'; with a target it is clicked first so its window gets the keys), "
            "select (option of a combo, or an item of the menu the target opens: target 'MainMenu/File', option 'Save "
            "Scene'), setValue (a field: the value typed in and confirmed with Enter; a check box: true / false; a combo: "
            "the option). Takes a few frames. Answers what was found, whether the mouse was over it, what changed (value, "
            "checked, open), popups and windows opened or closed, an open dialog's question, new console errors and native "
            "windows the background did not open (a file dialog: use the tool that takes a path instead). An ambiguous "
            "target answers with the candidates. Prefer the editor's own tools (scene_*, file_*, play_*) where they exist: "
            "this is for what only the UI does.",
        .input = ToolSchema()
                     .choice("action", "What to do",
                             {"click", "doubleClick", "rightClick", "hover", "drag", "scroll", "type", "key", "select", "setValue"}, true)
                     .string("target", "Widget: path (Window/.../Label), id (0x...), or a unique label")
                     .number("x", "Instead of a target: UI pixels from the left of the editor")
                     .number("y", "... from the top")
                     .string("to", "drag: the widget to drop on")
                     .number("toX", "drag: where to drop, UI pixels")
                     .number("toY", "")
                     .string("text", "type: the text")
                     .string("keys", "key: the key or chord, e.g. 'Ctrl+S'; scroll / drag: modifiers held meanwhile, e.g. 'Ctrl' or 'Shift'")
                     .string("option", "select: the option / menu item (label or path)")
                     .property("value", {{"description", "setValue: the new value (number, text or true/false)"}})
                     .number("dy", "scroll: lines (+ up, - down; default -3)"),
        .timeoutSeconds = 60,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                const std::string action = args.string("action");
                const bool hasTarget = args.has("target");
                if (!hasTarget && !(args.has("x") && args.has("y")) && action != "type" && action != "key")
                    throw ToolError("Give a target (path or id from editor_ui_tree) or x and y.");
                if (action == "drag" && !args.has("to") && !(args.has("toX") && args.has("toY"))) throw ToolError("drag needs 'to' or toX / toY.");
                if (action == "type" && !args.has("text")) throw ToolError("type needs 'text'.");
                if (action == "key" && !args.has("keys")) throw ToolError("key needs 'keys', e.g. 'Ctrl+S'.");
                if (action == "select" && !args.has("option")) throw ToolError("select needs 'option'.");
                if (action == "setValue" && !args.has("value")) throw ToolError("setValue needs 'value'.");
                std::vector<ImGuiKey> mods;
                ImGuiKey key = ImGuiKey_None;
                const bool heldKeys = (action == "scroll" || action == "drag") && args.has("keys");  // modifiers held meanwhile
                if (std::string error; (action == "key" || heldKeys) && !parseChord(args.string("keys"), mods, key, &error)) throw ToolError(error);
                if (heldKeys && key != ImGuiKey_None) throw ToolError("scroll / drag take modifier keys only ('Ctrl', 'Shift', 'Alt').");

                auto a = std::make_shared<AgentAction>();
                a->reply = call.defer();
                a->args = args.all();
                a->action = action;
                a->started = Clock::now();
                a->logAfter = LogBuffer::instance().lastSeq();
                AgentAction* self = a.get();
                std::weak_ptr<AgentAction> weak = a;

                // ---- the steps
                auto move = [this](float x, float y) {
                    return [this, x, y](AgentAction&) {
                        agent_.virtualMouse = true;
                        agent_.virtualMouseX = x;
                        agent_.virtualMouseY = y;
                        ImGui::GetIO().AddMousePosEvent(x, y);
                    };
                };
                // (twice: widgets that let others overlap them take the hover a frame later)
                auto checkHover = [](AgentAction& s) {
                    const ImGuiContext& g = *GImGui;
                    s.hoverChecked = true;
                    s.hovered = s.hovered || (s.targetId != 0 && (g.HoveredId == s.targetId || g.HoveredIdPreviousFrame == s.targetId));
                    if (!s.hovered && g.HoveredWindow) {
                        const ImGuiWindow* w = g.HoveredWindow->RootWindow ? g.HoveredWindow->RootWindow : g.HoveredWindow;
                        std::string name = w->Name;
                        const size_t ids = name.find("###");
                        s.coveredBy = ids == std::string::npos ? name.substr(0, name.find("##")) : name.substr(ids + 3);
                    }
                };
                auto button = [](ImGuiMouseButton b, bool down) {
                    return [b, down](AgentAction& s) {
                        ImGui::GetIO().AddMouseButtonEvent(b, down);
                        if (down) s.held.push_back(b);
                        else std::erase(s.held, b);
                    };
                };
                auto keys = [](std::vector<ImGuiKey> mods, ImGuiKey key, bool down) {
                    return [mods, key, down](AgentAction& s) {
                        ImGuiIO& io = ImGui::GetIO();
                        if (down) {
                            for (ImGuiKey m : mods) io.AddKeyEvent(m, true), s.heldKeys.push_back(m);
                            if (key != ImGuiKey_None) io.AddKeyEvent(key, true), s.heldKeys.push_back(key);
                        } else {
                            if (key != ImGuiKey_None) io.AddKeyEvent(key, false), std::erase(s.heldKeys, key);
                            for (ImGuiKey m : mods) io.AddKeyEvent(m, false), std::erase(s.heldKeys, m);
                        }
                    };
                };
                auto wait = [](AgentAction&) {};
                // the last recording, then the answer
                auto recordAfter = [this, weak](AgentAction& s) {
                    s.waiting = true;
                    agent_.recorder.request([weak](const UiRecording& rec) {
                        if (auto p = weak.lock()) {
                            p->after = rec;
                            p->waiting = false;
                        }
                    });
                };
                auto click = [=](AgentAction& s, ImGuiMouseButton b, int times) {
                    s.ops.push_back(move(s.x, s.y));
                    s.ops.push_back(checkHover);
                    s.ops.push_back(checkHover);
                    for (int i = 0; i < times; ++i) {
                        s.ops.push_back(button(b, true));
                        s.ops.push_back(button(b, false));
                    }
                };
                auto finishSteps = [=](AgentAction& s, int waitFrames) {
                    for (int i = 0; i < waitFrames; ++i) s.ops.push_back(wait);
                    s.ops.push_back(recordAfter);
                };

                // ---- 1. the UI as it is: find the target, then plan the steps
                a->ops.push_back([this, weak, args = args.all(), action, mods, key, move, checkHover, button, keys, wait, recordAfter, click,
                                  finishSteps](AgentAction& s) {
                    s.waiting = true;
                    agent_.recorder.request([this, weak, args, action, mods, key, move, checkHover, button, keys, wait, recordAfter, click,
                                         finishSteps](const UiRecording& rec) {
                        auto p = weak.lock();
                        if (!p || p->finished) return;
                        AgentAction& s = *p;
                        s.waiting = false;
                        s.before = rec;
                        const ToolArgs a(args);
                        // where: a widget, or a point
                        auto resolve = [&](const std::string& target, float& x, float& y, std::string& error) -> int {
                            std::string how;
                            const std::vector<int> found = rec.find(target, &how);
                            if (found.empty()) {
                                json near = json::array();
                                const std::string t = lower(target.substr(target.rfind('/') == std::string::npos ? 0 : target.rfind('/') + 1));
                                for (size_t i = 0; i < rec.items.size() && near.size() < 12; ++i)
                                    if (!t.empty() && lower(rec.items[i].displayLabel).find(t) != std::string::npos) near.push_back(rec.items[i].path);
                                error = "No widget '" + target + "' is drawn now." + (near.empty() ? std::string(" editor_ui_tree shows what is there.")
                                                                                                  : " Similar: " + near.dump());
                                return -1;
                            }
                            if (found.size() > 1) {
                                json list = json::array();
                                for (int i : found)
                                    if (list.size() < 12) list.push_back({{"path", rec.items[static_cast<size_t>(i)].path}, {"id", rec.itemJson(i)["id"]}});
                                error = "'" + target + "' matches " + std::to_string(found.size()) + " widgets (by " + how + "): give a path or an id. " + list.dump();
                                return -1;
                            }
                            const UiItem& it = rec.items[static_cast<size_t>(found[0])];
                            if (it.clipped) {
                                error = "'" + it.path + "' is scrolled out of view: scroll its window first (action scroll on a widget near it).";
                                return -1;
                            }
                            x = it.x + it.w * 0.5f;
                            y = it.y + it.h * 0.5f;
                            return found[0];
                        };
                        std::string error;
                        if (a.has("target")) {
                            const int t = resolve(a.string("target"), s.x, s.y, error);
                            if (t < 0) return finishAgentAction(s, error);
                            const UiItem& it = rec.items[static_cast<size_t>(t)];
                            s.targetId = it.id;
                            s.targetBefore = rec.itemJson(t);
                            if (it.disabled) return finishAgentAction(s, "'" + it.path + "' is disabled now (greyed out).");
                        } else if (a.has("x")) {
                            s.x = static_cast<float>(a.number("x"));
                            s.y = static_cast<float>(a.number("y", 0.0));
                        }
                        if (action == "click") click(s, ImGuiMouseButton_Left, 1), finishSteps(s, 2);
                        else if (action == "rightClick") click(s, ImGuiMouseButton_Right, 1), finishSteps(s, 2);
                        else if (action == "doubleClick") click(s, ImGuiMouseButton_Left, 2), finishSteps(s, 2);
                        else if (action == "hover") {
                            s.ops.push_back(move(s.x, s.y));
                            s.ops.push_back(checkHover);
                            s.ops.push_back(checkHover);
                            finishSteps(s, 24);  // tooltips wait for the mouse to rest (about 0.5 s)
                        } else if (action == "drag") {
                            float tx = static_cast<float>(a.number("toX", 0.0)), ty = static_cast<float>(a.number("toY", 0.0));
                            if (a.has("to") && resolve(a.string("to"), tx, ty, error) < 0) return finishAgentAction(s, error);
                            s.ops.push_back(move(s.x, s.y));
                            s.ops.push_back(checkHover);
                            if (!mods.empty()) s.ops.push_back(keys(mods, ImGuiKey_None, true));
                            s.ops.push_back(button(ImGuiMouseButton_Left, true));
                            for (int i = 1; i <= 6; ++i) {
                                const float f = static_cast<float>(i) / 6.0f;
                                s.ops.push_back(move(s.x + (tx - s.x) * f, s.y + (ty - s.y) * f));
                            }
                            s.ops.push_back(wait);
                            s.ops.push_back(button(ImGuiMouseButton_Left, false));
                            if (!mods.empty()) s.ops.push_back(keys(mods, ImGuiKey_None, false));
                            finishSteps(s, 2);
                        } else if (action == "scroll") {
                            const float dy = static_cast<float>(a.number("dy", -3.0));
                            s.ops.push_back(move(s.x, s.y));
                            if (!mods.empty()) s.ops.push_back(keys(mods, ImGuiKey_None, true));
                            s.ops.push_back([dy](AgentAction&) { ImGui::GetIO().AddMouseWheelEvent(0.0f, dy); });
                            if (!mods.empty()) s.ops.push_back(wait), s.ops.push_back(keys(mods, ImGuiKey_None, false));
                            finishSteps(s, 2);
                        } else if (action == "type" || action == "key") {
                            if (s.targetId) click(s, ImGuiMouseButton_Left, 1), s.ops.push_back(wait);
                            if (action == "type") {
                                const std::string text = a.string("text");
                                s.ops.push_back([text](AgentAction&) { ImGui::GetIO().AddInputCharactersUTF8(text.c_str()); });
                            } else {
                                s.ops.push_back(keys(mods, key, true));
                                s.ops.push_back(keys(mods, key, false));
                            }
                            finishSteps(s, 2);
                        } else if (action == "select" || action == "setValue") {
                            const UiItem* it = s.targetId ? &rec.items[static_cast<size_t>(findById(rec, s.targetId))] : nullptr;
                            const json& value = a.get("value");
                            const bool chooses = action == "select" || (it && (it->type == "combo" || it->type == "menu"));
                            if (action == "setValue" && it && it->type == "checkbox") {
                                const bool want = value.is_boolean() ? value.get<bool>() : (value.is_string() && lower(value.get<std::string>()) == "true");
                                const bool now = (it->status & ImGuiItemStatusFlags_Checked) != 0;
                                if (want != now) click(s, ImGuiMouseButton_Left, 1);
                                else s.notes.push_back("already " + std::string(want ? "checked" : "unchecked"));
                                finishSteps(s, 2);
                            } else if (chooses) {
                                const std::string option = action == "select" ? a.string("option")
                                                                              : (value.is_string() ? value.get<std::string>() : value.dump());
                                click(s, ImGuiMouseButton_Left, 1);
                                s.ops.push_back(wait);
                                // the list is open now: find the option in it, then click it
                                s.ops.push_back([this, weak, option, move, checkHover, button, wait, recordAfter](AgentAction& s2) {
                                    s2.waiting = true;
                                    agent_.recorder.request([this, weak, option, move, checkHover, button, wait, recordAfter](const UiRecording& open) {
                                        auto q = weak.lock();
                                        if (!q || q->finished) return;
                                        AgentAction& s3 = *q;
                                        s3.waiting = false;
                                        int pick = -1;
                                        json options = json::array();
                                        for (size_t i = 0; i < open.items.size(); ++i) {
                                            const UiItem& o = open.items[i];
                                            const UiWindow& w = open.windows[static_cast<size_t>(o.window)];
                                            if (w.kind != "combo" && w.kind != "menu" && w.kind != "popup") continue;
                                            if (o.type == "item" && o.displayLabel.empty()) continue;
                                            options.push_back(o.displayLabel);
                                            if (pick < 0 && (lower(o.displayLabel) == lower(option) || lower(o.path) == lower(option))) pick = static_cast<int>(i);
                                        }
                                        if (pick < 0) {
                                            ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);  // close what was opened
                                            s3.heldKeys.push_back(ImGuiKey_Escape);
                                            return finishAgentAction(s3, "No option '" + option + "' in the list that opened. Options: " + options.dump());
                                        }
                                        const UiItem& o = open.items[static_cast<size_t>(pick)];
                                        s3.notes.push_back("chose " + o.path);
                                        s3.ops.push_back(move(o.x + o.w * 0.5f, o.y + o.h * 0.5f));
                                        s3.ops.push_back(button(ImGuiMouseButton_Left, true));
                                        s3.ops.push_back(button(ImGuiMouseButton_Left, false));
                                        s3.ops.push_back(wait);
                                        s3.ops.push_back(wait);
                                        s3.ops.push_back(recordAfter);
                                    });
                                });
                            } else {
                                // a field: Ctrl+click makes drags / sliders take typed text too, then all of it is replaced
                                const std::string text = value.is_string() ? value.get<std::string>() : value.dump();
                                s.ops.push_back(move(s.x, s.y));
                                s.ops.push_back(checkHover);
                                s.ops.push_back(keys({ImGuiMod_Ctrl}, ImGuiKey_None, true));
                                s.ops.push_back(button(ImGuiMouseButton_Left, true));
                                s.ops.push_back(button(ImGuiMouseButton_Left, false));
                                s.ops.push_back(keys({ImGuiMod_Ctrl}, ImGuiKey_None, false));
                                s.ops.push_back(wait);
                                s.ops.push_back(keys({ImGuiMod_Ctrl}, ImGuiKey_A, true));
                                s.ops.push_back(keys({ImGuiMod_Ctrl}, ImGuiKey_A, false));
                                s.ops.push_back([text](AgentAction&) { ImGui::GetIO().AddInputCharactersUTF8(text.c_str()); });
                                s.ops.push_back(keys({}, ImGuiKey_Enter, true));
                                s.ops.push_back(keys({}, ImGuiKey_Enter, false));
                                finishSteps(s, 2);
                            }
                        } else {
                            finishAgentAction(s, "Unknown action '" + action + "'.");
                        }
                    });
                });
                (void)self;
                agent_.actions.push_back(std::move(a));
                return ToolResult{};
            },
    });
}

}  // namespace me::editor
