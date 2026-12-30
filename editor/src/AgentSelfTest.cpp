// editor.exe --self-test agent: the agent mode (docs/design/agent-mode.md) checked in a running editor, the way an AI
// assistant uses it. The editor starts in the background (--background, a temporary user folder) with a new project
// made from the template; a thread of its own then calls the tools through McpServer::handleMessage (the JSON-RPC of an
// MCP client, without HTTP) and checks:
//   - no window was shown, frames are drawn offscreen;
//   - editor_ui_tree finds the main menu;
//   - an "unsaved changes" dialog shows in editor_state with its buttons, editor_ui_action answers it;
//   - editor_ui_action opens a window from a menu and changes a value in the Inspector (seen in the scene);
//   - view_screenshot and editor_screenshot work in the background;
//   - material_create makes a Standard Lit material when no shader is given;
//   - in play mode ui_interact and play_pointer click buttons of a UI document (the game's events and actions run);
//   - the background's frame limit holds while nothing happens.
// The report is JSON (--report, or Library/agent-selftest.json of the project); the editor quits with exit code 0 when
// everything passed, 1 otherwise. build.bat test runs it.
#include <algorithm>
#include <cmath>
#include <fstream>
#include <thread>

#include <SDL3/SDL_video.h>

#include "EditorApp.h"
#include "ProjectTools.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/editor/StandardLit.h"
#include "mcp/McpServer.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

struct EditorApp::AgentSelfTest {
    std::thread thread;
    std::atomic<bool> finished{false};
    std::mutex mutex;
    json checks = json::array();
    int failures = 0;
    std::string fatal;
};

namespace {

constexpr const char* kTestDocument = R"({
  "version": 1,
  "scaler": {"mode": "constantSize"},
  "root": {
    "type": "Panel", "name": "Root",
    "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "container": "column", "padding": [20, 20, 20, 20], "gap": 12},
    "children": [
      {"type": "Text", "name": "Status", "text": "idle"},
      {"type": "Button", "name": "Start", "text": "Start", "layout": {"size": [200, 48]},
       "on": {"click": [{"do": "setText", "target": "Status", "text": "started"}]}},
      {"type": "Button", "name": "Reset", "text": "Reset", "layout": {"size": [200, 48]},
       "on": {"click": [{"do": "setText", "target": "Status", "text": "reset"}]}}
    ]
  }
})";

}  // namespace

bool EditorApp::prepareAgentSelfTest() {
    agentTest_ = std::make_shared<AgentSelfTest>();
    setLanguage("en");  // the checks read labels
    if (options_.project.empty()) {  // a new project from the template, in the temp folder
        std::error_code ec;
        const fs::path parent = fs::temp_directory_path(ec) / "me-agent-selftest";
        fs::remove_all(parent, ec);
        fs::create_directories(parent, ec);
        Project created;
        std::string error;
        if (!createProject(options_.engineDir, parent, "AgentTest", GameType::Multiplayer, created, &error)) {
            logError("self-test agent: cannot create the test project: {}", error);
            return false;
        }
        options_.project = created.root;
    }
    if (options_.selfTestReport.empty()) options_.selfTestReport = options_.project / "Library" / "agent-selftest.json";
    logInfo("self-test agent: project {}", pathToUtf8(options_.project));
    AgentSelfTest* t = agentTest_.get();
    t->thread = std::thread([this, t] {
        auto check = [t](const std::string& name, bool ok, json detail = nullptr) {
            std::lock_guard lock(t->mutex);
            json c{{"check", name}, {"ok", ok}};
            if (!detail.is_null()) c["detail"] = std::move(detail);
            t->checks.push_back(std::move(c));
            if (!ok) {
                ++t->failures;
                logError("self-test agent: {} FAILED", name);
            } else {
                logInfo("self-test agent: {} ok", name);
            }
        };
        try {
            // an MCP session, as a client opens it
            int id = 0;
            std::string session;
            aiAssistants_.server()->handleMessage({{"jsonrpc", "2.0"}, {"id", ++id}, {"method", "initialize"},
                                 {"params", {{"protocolVersion", "2025-06-18"}, {"capabilities", json::object()}, {"clientInfo", {{"name", "self-test"}, {"version", "1"}}}}}},
                                "", &session);
            aiAssistants_.server()->handleMessage({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, session, nullptr);
            json lastImage;
            // a tool's answer: its JSON (structured content, else the text parsed); errors throw
            auto call = [&](const std::string& tool, json args = json::object(), bool mayFail = false) -> json {
                const json res = aiAssistants_.server()->handleMessage({{"jsonrpc", "2.0"}, {"id", ++id}, {"method", "tools/call"}, {"params", {{"name", tool}, {"arguments", args}}}},
                                                     session, nullptr);
                const json result = res.value("result", json::object());
                std::string text;
                lastImage = nullptr;
                for (const json& c : result.value("content", json::array())) {
                    if (c.value("type", std::string()) == "text") text += c.value("text", std::string());
                    if (c.value("type", std::string()) == "image") lastImage = c;
                }
                if (result.value("isError", false) || res.contains("error")) {
                    if (mayFail) return json{{"error", text.empty() ? res.dump() : text}};
                    throw std::runtime_error(tool + ": " + (text.empty() ? res.dump() : text));
                }
                if (result.contains("structuredContent")) return result["structuredContent"];
                const json parsed = json::parse(text, nullptr, false);
                return parsed.is_discarded() ? json{{"text", text}} : parsed;
            };
            // the project open, the scripts built
            const auto start = std::chrono::steady_clock::now();
            for (;;) {
                const json info = call("project_info");
                if (info.value("projectOpen", false) && !info.value("scripts", json::object()).value("building", false)) break;
                if (std::chrono::steady_clock::now() - start > std::chrono::minutes(5)) throw std::runtime_error("the project did not open");
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
            }

            // 1. nothing on the user's screen
            const json win = call("editor_window");
            check("window hidden, frames offscreen", win.value("window", "") == "hidden" && win.value("drawing", "") == "offscreen" && win.value("mode", "") == "background", win);

            // 2. the main menu as data
            const json menu = call("editor_ui_tree", {{"window", "MainMenu"}});
            std::vector<std::string> paths;
            for (const json& w : menu.value("windows", json::array()))
                for (const json& it : w.value("items", json::array())) paths.push_back(it.value("path", ""));
            auto has = [&](const char* p) { return std::find(paths.begin(), paths.end(), p) != paths.end(); };
            check("editor_ui_tree: main menu", has("MainMenu/File") && has("MainMenu/Edit") && has("MainMenu/Window"), paths);

            // 3. a dialog: unsaved changes, then New Scene
            const json box = call("scene_create_entity", {{"name", "Box"}, {"components", {{"Transform", {{"position", {0, 0, 0}}}}}}});
            const int64_t boxId = box.value("id", int64_t{0});
            call("editor_ui_action", {{"action", "select"}, {"target", "MainMenu/File"}, {"option", "New Scene"}});
            const json state = call("editor_state");
            json dialog;
            for (const json& p : state.value("popups", json::array()))
                if (p.value("kind", "") == "modal") dialog = p;
            std::string cancel;
            for (const json& b : dialog.value("buttons", json::array()))
                if (b.value("label", "") == "Cancel") cancel = b.value("path", "");
            check("editor_state: the unsaved-changes dialog with its buttons", !dialog.is_null() && dialog.value("buttons", json::array()).size() >= 3 && !cancel.empty(), dialog);
            if (!cancel.empty()) {
                const json closed = call("editor_ui_action", {{"action", "click"}, {"target", cancel}});
                check("editor_ui_action: the dialog answered", closed.value("popupsClosed", json::array()).size() == 1, closed);
            }

            // 4. a window from a menu, a value in the Inspector
            const json opened = call("editor_ui_action", {{"action", "select"}, {"target", "MainMenu/File"}, {"option", "Build Settings..."}});
            const json openedList = opened.value("windowsOpened", json::array());
            check("editor_ui_action: a window opened from a menu", std::find(openedList.begin(), openedList.end(), "BuildSettings") != openedList.end(), opened);
            call("scene_select", {{"id", boxId}});
            call("editor_focus_window", {{"id", "Inspector"}});
            call("editor_wait", {{"until", "frames"}, {"frames", 3}});
            const json set = call("editor_ui_action", {{"action", "setValue"}, {"target", "Inspector/Transform/Position[1]"}, {"value", 4.5}}, true);
            const json entity = call("scene_get_entity", {{"id", boxId}});
            const json position = entity.value("components", json::object()).value("MultiEngine.Transform", json::object()).value("position", json::array());
            check("editor_ui_action: Inspector value in the scene", position.size() == 3 && std::fabs(position[1].get<double>() - 4.5) < 1e-3, json{{"action", set}, {"position", position}});

            // 5. pictures in the background
            call("view_screenshot", {{"maxWidth", 320}});
            check("view_screenshot in the background", !lastImage.is_null() && lastImage.value("data", std::string()).size() > 100);
            call("editor_screenshot", {{"maxWidth", 640}});
            check("editor_screenshot in the background", !lastImage.is_null() && lastImage.value("data", std::string()).size() > 100);

            // 6. a material: without a shader it is Standard Lit, by name Layered Lit
            const auto shaderOf = [&](json args) {
                const json made = call("material_create", std::move(args), true);
                if (!made.contains("path")) return made.dump();  // the tool's error
                std::ifstream file(options_.project / fs::path(made.value("path", std::string())));
                const json material = json::parse(file, nullptr, false);
                return material.is_object() ? material.value("shader", std::string()) : made.dump();
            };
            const std::string standard = AssetDatabase::idToString(kStandardLitId);
            const json values{{"_BaseColor", {0.95, 0.95, 0.95, 1}}, {"_Metallic", {1, 0, 0, 0}}};
            const std::string plain = shaderOf({{"path", "Assets/Materials/AgentPlain.mat"}, {"values", values}});
            const std::string empty = shaderOf({{"path", "Assets/Materials/AgentEmpty.mat"}, {"shader", ""}});
            const std::string typed = shaderOf({{"path", "Assets/Materials/AgentTyped.mat"}, {"type", "standard"}});
            check("material_create: Standard Lit without a shader", plain == standard && empty == standard && typed == standard,
                  json{{"plain", plain}, {"empty", empty}, {"typed", typed}});
            const std::string layered = shaderOf({{"path", "Assets/Materials/AgentLayered.mat"}, {"shader", "Layered Lit"}});
            check("material_create: Layered Lit by name", layered.size() == 16 && layered != standard, layered);
            const std::string relief = shaderOf({{"path", "Assets/Materials/AgentRelief.mat"}, {"shader", "Standard Relief"}});
            check("material_create: Standard Relief by name", relief == AssetDatabase::idToString(kStandardReliefId), relief);

            // 7. the game's UI in play mode: ui_interact, play_pointer
            call("ui_document", {{"path", "Assets/UI/AgentSelfTest.meui"}, {"content", json::parse(kTestDocument)}});
            call("scene_create_entity", {{"name", "HUD"}, {"components", {{"UiDocument", {{"document", "Assets/UI/AgentSelfTest.meui"}}}, {"ClientOnly", json::object()}}}});
            call("play_start", {{"clients", 1}});
            json clicked;
            bool clickEvent = false;
            for (int i = 0; i < 30 && !clickEvent; ++i) {  // (the loading screen lies over the game's UI at first and takes no clicks)
                call("editor_wait", {{"until", "frames"}, {"frames", 10}});
                clicked = call("ui_interact", {{"element", "Start"}, {"action", "click"}}, true);
                for (const json& e : clicked.value("uiEvents", json::array())) clickEvent |= e.value("event", "") == "click" && e.value("element", "") == "Start";
            }
            auto statusText = [&]() -> std::pair<std::string, json> {
                const json ui = call("ui_status");
                json reset;
                std::string status;
                float scale = 1.0f;
                for (const json& doc : ui.value("documents", json::array())) {
                    scale = doc.value("scale", 1.0f);
                    std::vector<json> stack{doc.value("root", json::object())};
                    while (!stack.empty()) {
                        json n = stack.back();
                        stack.pop_back();
                        if (n.value("name", "") == "Status") status = n.value("text", "");
                        if (n.value("name", "") == "Reset") reset = n, reset["scale"] = scale;
                        for (const json& c : n.value("children", json::array())) stack.push_back(c);
                    }
                }
                return {status, reset};
            };
            auto [afterClick, reset] = statusText();
            check("ui_interact: a button clicked through the simulated mouse", clickEvent && afterClick == "started", json{{"answer", clicked}, {"status", afterClick}});
            if (!reset.is_null()) {
                const json r = reset.value("rect", json::array({0, 0, 0, 0}));
                const float s = reset.value("scale", 1.0f);
                const float x = (r[0].get<float>() + r[2].get<float>() * 0.5f) * s, y = (r[1].get<float>() + r[3].get<float>() * 0.5f) * s;
                call("play_pointer", {{"action", "click"}, {"x", x}, {"y", y}, {"pixels", true}});
                call("editor_wait", {{"until", "frames"}, {"frames", 8}});
                call("play_pointer", {{"action", "release"}});
            }
            const std::string afterPointer = statusText().first;
            check("play_pointer: a button clicked at its pixels", afterPointer == "reset", json{{"status", afterPointer}});
            call("play_stop");

            // 8. the frame limit while nothing happens (no tool call for a while: idle)
            std::this_thread::sleep_for(std::chrono::milliseconds(2600));
            const int before = framesDrawn_.load();
            std::this_thread::sleep_for(std::chrono::seconds(2));
            const int frames = framesDrawn_.load() - before;
            const int limit = agent_.idleFps * 2 + 2;
            check("frame limit while idle", frames > 0 && frames <= limit, json{{"framesIn2s", frames}, {"atMost", limit}});

            const json end = call("editor_window");
            check("still no window at the end", end.value("window", "") == "hidden", end);
        } catch (const std::exception& e) {
            std::lock_guard lock(t->mutex);
            t->fatal = e.what();
            ++t->failures;
            logError("self-test agent: {}", e.what());
        }
        t->finished = true;
    });
    return true;
}

void EditorApp::agentSelfTestFrame() {
    AgentSelfTest& t = *agentTest_;
    if (!t.finished || quit_) return;
    if (t.thread.joinable()) t.thread.join();
    json report{{"checks", t.checks}, {"failures", t.failures}};
    if (!t.fatal.empty()) report["error"] = t.fatal;
    std::error_code ec;
    fs::create_directories(options_.selfTestReport.parent_path(), ec);
    std::ofstream(options_.selfTestReport, std::ios::binary | std::ios::trunc) << report.dump(2) << "\n";
    logInfo("self-test agent: {} ({} failures), report {}", t.failures ? "FAILED" : "passed", t.failures, pathToUtf8(options_.selfTestReport));
    exitCode_ = t.failures ? 1 : 0;
    if (play_.running()) stopPlay();
    edit_.resetHistory();  // nothing to save or recover
    quit_ = true;
}

}  // namespace me::editor
