// editor.exe --self-test undo: the undo of every window, checked in the running editor.
//
// Opens every window the Window menu lists (the editor's, the packages', the project's C# windows) and documents of
// the packages, then in each: finds a widget that changes a value (the undo service sees every widget), changes it
// the way a user would (keyboard activation of the widget, typing), and presses Ctrl+Z and Ctrl+Y through ImGui's
// input queue. A window passes when the edit made an undo step that Ctrl+Z takes back and Ctrl+Y brings again, when it
// says it edits nothing undo follows (bindNone), or when it has nothing to edit in its current state. It fails when
// a value changed without an undo stack, when the edit made no step, or when Ctrl+Z / Ctrl+Y did not restore the
// data. Then the Project window's file operations (rename, delete) are undone and redone, and (with package
// me.animation) a clip previewed in the edit world is checked to leave the scene as it was.
//
// The report is JSON (--report, or Library/undo-selftest.json of the project); the editor quits with exit code 0
// when everything passed, 1 otherwise. build.bat test runs it on a new project made from the template.
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>

#include "EditorApp.h"
#include "ProjectTools.h"
#include "me/core/Log.h"
#include "me/world/Builtins.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

// C# windows of the test project: one with its own undo state, one that edits nothing undo follows.
constexpr const char* kTestWindows = R"(using System.Globalization;
using MultiEngine.Editor;

namespace UndoSelfTest;

[EditorWindow("Window/Undo Test/Own State")]
public sealed class OwnStateWindow : EditorWindow
{
    private bool _on;
    private float _speed = 1;

    protected override void OnGui()
    {
        Gui.Field("On", ref _on);
        Gui.Field("Speed", ref _speed);
    }

    protected override string? CaptureUndoState() => _on + ";" + _speed.ToString(CultureInfo.InvariantCulture);

    protected override void RestoreUndoState(string state)
    {
        var parts = state.Split(';');
        _on = parts[0] == "True";
        _speed = float.Parse(parts[1], CultureInfo.InvariantCulture);
    }
}

[EditorWindow("Window/Undo Test/View Only")]
public sealed class ViewOnlyWindow : EditorWindow
{
    private string _filter = "";
    private bool _compact;

    protected override WindowUndo UndoMode => WindowUndo.None;

    protected override void OnGui()
    {
        Gui.Field("Filter", ref _filter);
        Gui.Field("Compact", ref _compact);
    }
}
)";

const char* kEditorWindows[] = {"Viewport", "Game", "CodeEditor", "Inspector", "Hierarchy", "Content", "Console", "InputActions",
                                "PlaySettings", "Network", "Maps", "Instances", "Events", "Prefs", "PackageManager",
                                "BuildSettings", "ProjectSettings", "AiAssistants", "Preferences", "UndoHistory", "ProjectLayout"};

void pressChord(ImGuiKey key, bool shift, bool down) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, down);
    if (shift) io.AddKeyEvent(ImGuiMod_Shift, down);
    io.AddKeyEvent(key, down);
}

}  // namespace

struct EditorApp::UndoSelfTest {
    enum class Phase { WaitProject, Prepare, Open, Opened, Edit, Edited, Undone, Redone, Files, Preview, Finish };
    struct Target {
        enum class Kind { Window, Managed, Document } kind = Kind::Window;
        std::string id;      // window id (after ###), C# menu path, or the document's file
        fs::path file;
    };
    Phase phase = Phase::WaitProject;
    std::vector<Target> targets;
    size_t index = 0;
    int wait = 0;
    int frames = 0;
    double startTime = 0;
    std::vector<uint32_t> testedWindows;
    // the window being tested
    json result;
    uint32_t window = 0;
    UndoStack* stack = nullptr;
    UndoService::Editable item;
    std::vector<UndoService::Editable> candidates;  // the widgets tried in turn until one changes the data
    size_t candidate = 0;
    bool codeEditor = false;
    json tried = json::array();
    std::string before, after;
    size_t stepsBefore = 0;
    int attempt = 0;
    std::vector<std::function<void()>> script;  // one action per frame
    // files
    int fileStep = 0;
    fs::path file;
    json results = json::array();
    json files = json::array();
    // the animation preview (package me.animation)
    EntityId entity = kInvalidEntity;
    int previewStep = 0;
    std::string sceneBefore;
    size_t undoBefore = 0;
    Vec3 positionBefore;
    json preview = json::array();
    int failures = 0;
};

bool EditorApp::prepareUndoSelfTest() {
    if (options_.selfTest == "agent") return prepareAgentSelfTest();  // AgentSelfTest.cpp
    if (options_.selfTest != "undo") {
        logError("unknown self-test '{}' (known: undo, agent)", options_.selfTest);
        return false;
    }
    selfTest_ = std::make_shared<UndoSelfTest>();
    if (options_.project.empty()) {  // a new project from the template, in the temp folder
        std::error_code ec;
        const fs::path parent = fs::temp_directory_path(ec) / "me-undo-selftest";
        fs::remove_all(parent, ec);
        fs::create_directories(parent, ec);
        Project created;
        std::string error;
        if (!createProject(options_.engineDir, parent, "UndoTest", GameType::Multiplayer, created, &error)) {
            logError("self-test: cannot create the test project: {}", error);
            return false;
        }
        options_.project = created.root;
    }
    std::error_code ec;
    fs::create_directories(options_.project / "Scripts" / "Editor", ec);
    std::ofstream(options_.project / "Scripts" / "Editor" / "UndoTestWindows.cs", std::ios::binary) << kTestWindows;
    // documents of the packages, as their Create menus make them (written by the editor's tools below) and files
    fs::create_directories(options_.project / "Assets" / "UndoTest", ec);
    std::ofstream(options_.project / "Assets" / "UndoTest" / "Notes.txt", std::ios::binary) << "undo self-test\n";
    std::ofstream(options_.project / "Scripts" / "Shared" / "UndoTestScript.cs", std::ios::binary)
        << "namespace UndoSelfTest;\n\npublic static class UndoTestScript\n{\n}\n";
    if (options_.selfTestReport.empty()) options_.selfTestReport = options_.project / "Library" / "undo-selftest.json";
    logInfo("self-test undo: project {}", pathToUtf8(options_.project));
    return true;
}

void EditorApp::undoSelfTestFrame() {
    UndoSelfTest& t = *selfTest_;
    ++t.frames;
    if (!t.script.empty()) {  // input of the frame
        auto action = std::move(t.script.front());
        t.script.erase(t.script.begin());
        action();
        return;
    }
    if (t.wait > 0) {
        --t.wait;
        return;
    }
    UndoService& undo = undoService();
    auto fail = [&](const std::string& why) {
        t.result["status"] = "FAIL";
        t.result["why"] = why;
        ++t.failures;
        logError("self-test undo: {} - {}", t.result.value("target", std::string()), why);
    };
    auto finishTarget = [&] {
        if (!t.result.contains("status")) t.result["status"] = "ok";
        t.results.push_back(t.result);
        ++t.index;
        t.phase = UndoSelfTest::Phase::Open;
    };
    auto focusTested = [&] {
        if (ImGuiWindow* w = ImGui::FindWindowByID(t.window)) ImGui::FocusWindow(w);
    };

    switch (t.phase) {
        case UndoSelfTest::Phase::WaitProject: {
            if (t.startTime == 0) t.startTime = ImGui::GetTime();
            const bool scriptsReady = std::any_of(managedMenus_.begin(), managedMenus_.end(),
                                                  [](const ManagedMenuItem& m) { return m.path.rfind("Window/Undo Test/", 0) == 0; });
            const bool waitedLong = ImGui::GetTime() - t.startTime > 180.0;
            if (!projectOpen_ || loadTask_ || build_.scripts.job.running() || (!scriptsReady && !waitedLong)) return;
            if (!scriptsReady) logWarn("self-test undo: the C# test windows did not appear (script build?)");
            t.phase = UndoSelfTest::Phase::Prepare;
            t.wait = 30;
            return;
        }
        case UndoSelfTest::Phase::Prepare: {
            // an entity for the Inspector, documents for the packages' editors
            t.entity = createEntity("Undo test");
            edit_.commit();
            auto tool = [&](const char* name, json args) {
                tools_.call(name, std::move(args), "self-test", [name](ToolResult r) {
                    if (r.isError) logWarn("self-test undo: {} failed: {}", name, r.joinedText());
                });
            };
            if (tools_.find("shadergraph_create")) tool("shadergraph_create", {{"path", "Assets/UndoTest/Test.shadergraph"}});
            if (tools_.find("vfx_create")) tool("vfx_create", {{"path", "Assets/UndoTest/Test.vfx"}, {"template", "Fire"}});
            // a clip moving the test entity: 0 -> 2 m along x in 1 s (the Animation window's document and preview)
            if (tools_.find("animation_clip"))
                tool("animation_clip", {{"path", "Assets/UndoTest/Test.clip"},
                                        {"entity", t.entity},
                                        {"length", 1.0},
                                        {"loop", false},
                                        {"tracks", json::array({{{"component", kTransformName},
                                                                 {"field", "position"},
                                                                 {"curves", json::array({json::array({json::array({0, 0}), json::array({1, 2})}),
                                                                                         json::array({json::array({0, 0})}), json::array({json::array({0, 0})})})}}})}});
            std::vector<UndoSelfTest::Target>& targets = t.targets;
            for (const char* id : kEditorWindows) targets.push_back({UndoSelfTest::Target::Kind::Window, id, {}});
            std::vector<WindowEntry> entries;
            forEachPackage("windows", [&](EditorPackage& m) { m.windows(entries); });
            for (const WindowEntry& w : entries) targets.push_back({UndoSelfTest::Target::Kind::Window, w.id, {}});
            for (const ManagedMenuItem& m : managedMenus_)
                if (m.window) targets.push_back({UndoSelfTest::Target::Kind::Managed, m.path, {}});
            for (const char* f : {"Assets/UndoTest/Test.shadergraph", "Assets/UndoTest/Test.vfx", "Assets/UndoTest/Test.clip", "Scripts/Shared/UndoTestScript.cs"})
                targets.push_back({UndoSelfTest::Target::Kind::Document, f, project_.root / f});
            t.phase = UndoSelfTest::Phase::Open;
            t.wait = 20;
            return;
        }
        case UndoSelfTest::Phase::Open: {
            if (t.index >= t.targets.size()) {
                t.phase = UndoSelfTest::Phase::Files;
                return;
            }
            const UndoSelfTest::Target& target = t.targets[t.index];
            t.result = json{{"target", target.id}};
            t.window = 0;
            t.stack = nullptr;
            t.attempt = 0;
            switch (target.kind) {
                case UndoSelfTest::Target::Kind::Window: focusWindow(target.id); break;
                case UndoSelfTest::Target::Kind::Managed: runManagedMenuItem(target.id); break;
                case UndoSelfTest::Target::Kind::Document:
                    if (!fs::exists(target.file)) {
                        t.result["status"] = "skipped";
                        t.result["why"] = "the document could not be created";
                        t.results.push_back(t.result);
                        ++t.index;
                        return;
                    }
                    openPath(target.file);
                    break;
            }
            t.phase = UndoSelfTest::Phase::Opened;
            t.wait = 8;
            return;
        }
        case UndoSelfTest::Phase::Opened: {
            const UndoSelfTest::Target& target = t.targets[t.index];
            const UndoService::WindowInfo* info = nullptr;
            if (target.kind == UndoSelfTest::Target::Kind::Window) {
                info = undo.windowNamed(target.id);
            } else if (target.kind == UndoSelfTest::Target::Kind::Document) {  // its editor takes the focus
                info = undo.window(undo.focusedWindow());
            } else {  // a C# window: the one that appeared
                for (const UndoService::WindowInfo* w : undo.windows()) {
                    const bool fresh = std::find(t.testedWindows.begin(), t.testedWindows.end(), w->id) == t.testedWindows.end();
                    const bool managed = w->name.find("###cs:") != std::string::npos;
                    if (!fresh || w->drawnFrame < 0) continue;
                    if (managed) info = w;
                }
            }
            if (!info) {
                fail("the window did not appear");
                finishTarget();
                return;
            }
            t.window = info->id;
            t.testedWindows.push_back(info->id);
            t.result["window"] = info->name;
            if (info->unboundEdits > 0 && !info->stack && !info->none) {
                fail("a widget changed a value but the window has no undo stack");
                finishTarget();
                return;
            }
            if (info->none) {
                t.result["status"] = "no undo (declared)";
                finishTarget();
                return;
            }
            if (!info->stack) {
                if (info->editables.empty()) t.result["status"] = "nothing to edit";
                else fail("editable widgets but no undo stack (UndoService::bind / bindNone)");
                finishTarget();
                return;
            }
            t.stack = info->stack;
            t.result["stack"] = t.stack->title();
            // what to edit: a check box, else a field; the code editor: its text
            // what to edit: check boxes first, then fields (a few, in the order drawn); the code editor: its text
            t.candidates.clear();
            t.candidate = 0;
            t.tried = json::array();
            for (const auto& e : info->editables)
                if (e.checkable && t.candidates.size() < 6) t.candidates.push_back(e);
            for (const auto& e : info->editables)
                if (e.inputable && !e.checkable && t.candidates.size() < 10) t.candidates.push_back(e);
            t.codeEditor = target.kind == UndoSelfTest::Target::Kind::Document && target.file.extension() == ".cs";
            if (t.candidates.empty() && !t.codeEditor) {
                t.result["status"] = "nothing to edit (in its current state)";
                finishTarget();
                return;
            }
            if (!t.candidates.empty()) t.item = t.candidates.front();
            t.phase = UndoSelfTest::Phase::Edit;
            return;
        }
        case UndoSelfTest::Phase::Edit: {
            t.before = t.stack->fingerprint();
            t.stepsBefore = t.stack->undoCount();
            const char typed = t.attempt == 0 ? '7' : '3';
            t.result["widget"] = t.codeEditor ? std::string("(text)") : t.item.label;
            if (t.codeEditor) {
                openPath(t.targets[t.index].file);  // the text area takes the keyboard
                for (int i = 0; i < 6; ++i) t.script.push_back([] {});  // its window takes the focus a few frames later
                t.script.push_back([] { ImGui::GetIO().AddInputCharacter('x'); });
            } else {
                focusTested();
            }
            if (t.codeEditor) {
            } else {
                // what a user does with the keyboard: activate the widget (a field enters text input, all selected),
                // type, leave it
                ImGuiContext& g = *GImGui;
                g.NavNextActivateId = t.item.id;
                g.NavNextActivateFlags = ImGuiActivateFlags_PreferInput;
                if (t.item.inputable && !t.item.checkable) {
                    t.script.push_back([typed] { ImGui::GetIO().AddInputCharacter(static_cast<unsigned>(typed)); });
                    t.script.push_back([] {
                        ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
                    });
                    t.script.push_back([] {
                        ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, false);
                        if (ImGui::GetActiveID() != 0) ImGui::ClearActiveID();
                    });
                }
            }
            t.phase = UndoSelfTest::Phase::Edited;
            t.wait = 6;
            return;
        }
        case UndoSelfTest::Phase::Edited: {
            t.after = t.stack->fingerprint();
            if (t.stack->undoCount() <= t.stepsBefore || t.after == t.before) {
                if (t.attempt == 0 && t.item.inputable && !t.item.checkable) {  // the value was already what was typed
                    t.attempt = 1;
                    t.phase = UndoSelfTest::Phase::Edit;
                    return;
                }
                t.tried.push_back(t.codeEditor ? std::string("(text)") : t.item.label);
                if (++t.candidate < t.candidates.size()) {  // a widget that changed nothing (a view option, a no-op): the next one
                    t.item = t.candidates[t.candidate];
                    t.attempt = 0;
                    t.phase = UndoSelfTest::Phase::Edit;
                    return;
                }
                t.result["tried"] = t.tried;
                t.result["state"] = t.before.substr(0, 160);
                t.result["steps"] = json::array({t.stepsBefore, t.stack->undoCount()});
                fail("no edit made an undo step (or changed nothing the stack captures)");
                finishTarget();
                return;
            }
            t.result["step"] = t.stack->undoName();
            if (!t.tried.empty()) t.result["changedNothing"] = t.tried;
            if (!t.codeEditor) focusTested();
            t.script.push_back([] { pressChord(ImGuiKey_Z, false, true); });
            t.script.push_back([] { pressChord(ImGuiKey_Z, false, false); });
            t.phase = UndoSelfTest::Phase::Undone;
            t.wait = 6;
            return;
        }
        case UndoSelfTest::Phase::Undone: {
            if (const std::string now = t.stack->fingerprint(); now != t.before) {
                size_t at = 0;
                while (at < now.size() && at < t.before.size() && now[at] == t.before[at]) ++at;
                const size_t from = at > 80 ? at - 80 : 0;
                t.result["expected"] = t.before.substr(from, 200);
                t.result["got"] = now.substr(from, 200);
                fail("Ctrl+Z did not bring the data back");
                finishTarget();
                return;
            }
            if (!t.codeEditor) focusTested();
            t.script.push_back([] { pressChord(ImGuiKey_Y, false, true); });
            t.script.push_back([] { pressChord(ImGuiKey_Y, false, false); });
            t.phase = UndoSelfTest::Phase::Redone;
            t.wait = 6;
            return;
        }
        case UndoSelfTest::Phase::Redone: {
            if (t.stack->fingerprint() != t.after) fail("Ctrl+Y did not redo the edit");
            t.stack->undo();  // leave the data as it was
            finishTarget();
            return;
        }
        case UndoSelfTest::Phase::Files: {
            // the Project window: rename and delete, each undone and redone with the keys
            auto check = [&](const char* what, bool ok) {
                t.files.push_back({{"check", what}, {"status", ok ? "ok" : "FAIL"}});
                if (!ok) {
                    ++t.failures;
                    logError("self-test undo: files - {}", what);
                }
            };
            const fs::path original = project_.assetsDir() / "UndoTest" / "Notes.txt";
            const fs::path renamed = project_.assetsDir() / "UndoTest" / "Renamed.txt";
            auto keys = [&](ImGuiKey key) {
                focusWindow("Content");
                t.script.push_back([key] { pressChord(key, false, true); });
                t.script.push_back([key] { pressChord(key, false, false); });
                t.wait = 4;
            };
            std::error_code ec;
            switch (t.fileStep++) {
                case 0: check("rename", renamePath(original, "Renamed") && fs::exists(renamed, ec)); keys(ImGuiKey_Z); return;
                case 1: check("Ctrl+Z after rename", fs::exists(original, ec) && !fs::exists(renamed, ec)); keys(ImGuiKey_Y); return;
                case 2: check("Ctrl+Y after rename", fs::exists(renamed, ec) && !fs::exists(original, ec)); keys(ImGuiKey_Z); return;
                case 3: deletePath(original); check("delete", !fs::exists(original, ec)); keys(ImGuiKey_Z); return;
                case 4: check("Ctrl+Z after delete", fs::exists(original, ec)); keys(ImGuiKey_Y); return;
                case 5: check("Ctrl+Y after delete", !fs::exists(original, ec)); keys(ImGuiKey_Z); return;
                case 6: check("Ctrl+Z after delete (again)", fs::exists(original, ec)); return;
                default: t.phase = UndoSelfTest::Phase::Preview; return;
            }
        }
        case UndoSelfTest::Phase::Preview: {
            // a clip previewed on an entity of the edit world (the Animation window): it shows, the scene stays as it was
            auto check = [&](const char* what, bool ok) {
                t.preview.push_back({{"check", what}, {"status", ok ? "ok" : "FAIL"}});
                if (!ok) {
                    ++t.failures;
                    logError("self-test undo: animation preview - {}", what);
                }
            };
            const Transform* tr = edit_.world().alive(t.entity) ? edit_.world().get<Transform>(t.entity) : nullptr;
            if (!tools_.find("animation_preview") || !tr || !fs::exists(project_.assetsDir() / "UndoTest" / "Test.clip")) {
                t.phase = UndoSelfTest::Phase::Finish;
                return;
            }
            auto call = [&](json args) {
                tools_.call("animation_preview", std::move(args), "self-test", [](ToolResult r) {
                    if (r.isError) logWarn("self-test undo: animation_preview failed: {}", r.joinedText());
                });
            };
            switch (t.previewStep++) {
                case 0:  // the Animation window may still preview the clip opened as a document above: the scene's own values first
                    call({{"stop", true}});
                    t.wait = 5;
                    return;
                case 1:
                    edit_.commit();
                    t.sceneBefore = edit_.save().dump();
                    t.undoBefore = edit_.undoCount();
                    t.positionBefore = tr->position;
                    call({{"entity", t.entity}, {"path", "Assets/UndoTest/Test.clip"}, {"time", 0.5}});
                    t.wait = 10;
                    return;
                case 2:
                    check("the clip shows in the edit world", std::fabs(tr->position.x - 1.0f) < 0.05f);
                    check("saving the scene sees its own values", edit_.save().dump() == t.sceneBefore);
                    edit_.commit();
                    check("no undo step", edit_.undoCount() == t.undoBefore);
                    check("the preview shows again after the scene was read", std::fabs(tr->position.x - 1.0f) < 0.05f);
                    call({{"stop", true}});
                    t.wait = 5;
                    return;
                default:
                    check("the entity's own values back after the preview", distanceSq(tr->position, t.positionBefore) < 1e-10f);
                    check("the scene after the preview is the scene before it", edit_.save().dump() == t.sceneBefore);
                    t.phase = UndoSelfTest::Phase::Finish;
                    return;
            }
        }
        case UndoSelfTest::Phase::Finish: {
            // windows that changed values without saying how undo follows them (the Debug warning)
            json warnings = json::array();
            for (const UndoService::WindowInfo* w : undo.windows())
                if (w->unboundEdits > 0 && !w->stack && !w->none) {
                    warnings.push_back(w->name);
                    ++t.failures;
                }
            json report{{"windows", t.results}, {"files", t.files}, {"animationPreview", t.preview}, {"windowsEditingWithoutUndo", warnings}, {"failures", t.failures}};
            std::error_code ec;
            fs::create_directories(options_.selfTestReport.parent_path(), ec);
            std::ofstream(options_.selfTestReport, std::ios::binary) << report.dump(2) << "\n";
            int passed = 0;
            for (const json& r : t.results)
                if (r.value("status", std::string()) != "FAIL") ++passed;
            logInfo("self-test undo: {} of {} windows passed, {} failure(s); report: {}", passed, t.results.size(), t.failures,
                    pathToUtf8(options_.selfTestReport));
            exitCode_ = t.failures == 0 ? 0 : 1;
            selfTest_.reset();
            quit_ = true;  // without asking to save: the test project is thrown away
            return;
        }
    }
}

}  // namespace me::editor
