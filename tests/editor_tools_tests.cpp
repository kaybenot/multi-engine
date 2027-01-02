// Tests of the editor's tool registry (me/editor/EditorTools.h) and the MCP server's JSON-RPC
// handling (editor/src/mcp/McpServer.h), without a window: tools are plain functions here and
// the "main thread" is this test's loop calling pump().
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iterator>
#include <fstream>
#include <map>
#include <set>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <regex>
#include <cctype>
#include <cstring>

#include <SDL3/SDL_surface.h>
#include <nlohmann/json.hpp>

#include "ComponentTree.h"
#include "DocumentRecovery.h"
#include "DotNetSdk.h"
#include "EditScene.h"
#include "EditorSettings.h"
#include "EngineFeatures.h"
#include "EngineUpdate.h"
#include "FontFiles.h"
#include "GameIcon.h"
#include "LayeredLit.h"
#include "LibraryImports.h"
#include "GameBuild.h"
#include "me/world/Builtins.h"
#include "ProjectLayout.h"
#include "ProjectScan.h"
#include "ProjectTools.h"
#include "ScenePalette.h"
#include "SceneService.h"
#include "SelectionService.h"
#include "StandardLitGraph.h"
#include "ToolRegistryImpl.h"
#include "UnusedEditor.h"
#include "code/CodeEditor.h"
#include "code/LspClient.h"
#include "mcp/McpServer.h"
#include "me/editor/AssetDocument.h"
#include "me/runtime/ProjectSettings.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorTask.h"
#include "me/editor/LongWork.h"
#include "me/editor/Undo.h"
#include "me/editor/EditorUi.h"
#include "me/editor/NodeCanvas.h"
#include "me/assets/AssetDatabase.h"
#include "me/assets/Material.h"
#include "me/assets/Scene.h"
#include "me/core/ContentPackage.h"
#include "me/core/VirtualFiles.h"
#include "me/packages/Package.h"
#include "me/editor/Platform.h"
#include "me/editor/OrmMap.h"
#include "me/editor/StandardLit.h"
#include "me/editor/TextureNames.h"
#include "me/editor/I18n.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingSettings.h"
#include "me/testing/Check.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__)
#include <sys/xattr.h>
#endif

using namespace me;
using namespace me::editor;
using nlohmann::json;

namespace {

// Calls a tool from another thread while this one pumps (like an MCP connection and the editor).
ToolResult callPumping(EditorToolRegistry& reg, const std::string& name, json args, int maxFrames = 500) {
    std::atomic<bool> done{false};
    ToolResult result;
    std::thread caller([&] {
        result = reg.callAndWait(name, std::move(args), "test");
        done = true;
    });
    for (int i = 0; i < maxFrames && !done; ++i) {
        reg.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    caller.join();
    return result;
}

void addTestTools(EditorToolRegistry& reg, ToolReply* deferred) {
    reg.add({
        .name = "math_add",
        .title = "Add",
        .description = "a + b",
        .input = ToolSchema().number("a", "first", true).number("b", "second", true),
        .readOnly = true,
        .handler = [](const ToolArgs& args, ToolCall&) { return ToolResult::json({{"sum", args.number("a") + args.number("b")}}); },
    });
    reg.add({
        .name = "fails",
        .description = "throws",
        .handler = [](const ToolArgs&, ToolCall&) -> ToolResult { throw ToolError("bad input"); },
    });
    reg.add({
        .name = "worker",
        .description = "runs on a worker",
        .thread = ToolThread::Worker,
        .handler =
            [](const ToolArgs&, ToolCall&) {
                return ToolResult::text("worker");
            },
    });
    reg.add({
        .name = "later",
        .description = "answers on a later frame",
        .timeoutSeconds = 1,
        .handler =
            [deferred](const ToolArgs&, ToolCall& call) {
                *deferred = call.defer();
                return ToolResult{};
            },
    });
}

void testRegistry() {
    EditorToolRegistry reg;
    ToolReply deferred;
    addTestTools(reg, &deferred);
    CHECK(reg.list().size() == 4);
    CHECK(reg.find("math_add") && reg.find("math_add")->package == "editor");

    // invalid names are refused
    const uint64_t v = reg.version();
    reg.add({.name = "bad name!", .handler = [](const ToolArgs&, ToolCall&) { return ToolResult{}; }});
    CHECK(!reg.find("bad name!"));
    CHECK(reg.version() == v);

    ToolResult r = callPumping(reg, "math_add", {{"a", 2}, {"b", 3.5}});
    CHECK(!r.isError);
    CHECK(r.structured.value("sum", 0.0) == 5.5);

    r = callPumping(reg, "math_add", {{"a", 2}});
    CHECK(r.isError && r.joinedText().find("'b'") != std::string::npos);

    r = callPumping(reg, "math_add", {{"a", "x"}, {"b", 1}});
    CHECK(r.isError);

    r = callPumping(reg, "fails", json::object());
    CHECK(r.isError && r.joinedText() == "bad input");

    // an argument the tool does not have is told, not silently ignored
    r = callPumping(reg, "math_add", {{"a", 2}, {"b", 3}, {"c", 4}});
    CHECK(!r.isError && r.structured.value("sum", 0.0) == 5.0 && r.joinedText().find("no argument c") != std::string::npos);

    // names that would leave ProjectSettings/ or that a file cannot have
    CHECK(ProjectSettings::validSectionName("Game") && ProjectSettings::validSectionName("My Game 2"));
    CHECK(!ProjectSettings::validSectionName("") && !ProjectSettings::validSectionName("../Game") && !ProjectSettings::validSectionName("a\\b") &&
          !ProjectSettings::validSectionName("..") && !ProjectSettings::validSectionName("a?"));

    // a choice: any case, but only from the list
    EditorToolRegistry choices;
    choices.add({
        .name = "shape",
        .description = "a choice",
        .input = ToolSchema().property("shape", {{"type", "string"}, {"enum", {"Box", "Sphere"}}}).integer("count", "how many"),
        .handler = [](const ToolArgs& args, ToolCall&) { return ToolResult::text(args.string("shape", "none") + std::to_string(args.integer("count", 1))); },
    });
    CHECK(callPumping(choices, "shape", {{"shape", "sphere"}}).joinedText() == "Sphere1");
    CHECK(callPumping(choices, "shape", json::object()).joinedText() == "none1");
    r = callPumping(choices, "shape", {{"shape", "Spere"}});
    CHECK(r.isError && r.joinedText().find("Box, Sphere") != std::string::npos);
    CHECK(callPumping(choices, "shape", {{"count", 1e300}}).isError);

    r = callPumping(reg, "nope", json::object());
    CHECK(r.isError && r.joinedText().find("Unknown tool") != std::string::npos);

    r = callPumping(reg, "worker", json::object());
    CHECK(!r.isError && r.joinedText() == "worker");

    // deferred: answered a few frames later
    std::atomic<bool> done{false};
    ToolResult later;
    reg.call("later", json::object(), "test", [&](ToolResult res) {
        later = std::move(res);
        done = true;
    });
    reg.pump();  // runs the handler, which defers
    CHECK(!done);
    deferred.finish(ToolResult::text("finally"));
    deferred.finish(ToolResult::text("twice"));  // ignored
    CHECK(done && later.joinedText() == "finally");

    // deferred and never answered: the timeout answers
    done = false;
    reg.call("later", json::object(), "test", [&](ToolResult res) {
        later = std::move(res);
        done = true;
    });
    for (int i = 0; i < 200 && !done; ++i) {
        reg.pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(done && later.isError);

    // the activity log
    const auto calls = reg.recentCalls();
    CHECK(calls.size() >= 7);
    CHECK(!calls.empty() && calls.back().tool == "later");

    // package tools go away with the package
    reg.setOwner("me.test");
    reg.add({.name = "pkg_tool", .description = "x", .handler = [](const ToolArgs&, ToolCall&) { return ToolResult::text("pkg"); }});
    reg.setOwner("editor");
    CHECK(reg.find("pkg_tool") && reg.find("pkg_tool")->package == "me.test");
    reg.removeOwner("me.test");
    CHECK(!reg.find("pkg_tool"));
    CHECK(reg.find("math_add"));

    reg.shutdown();
    r = reg.callAndWait("math_add", {{"a", 1}, {"b", 1}});
    CHECK(r.isError);
}

void testArgsAndResults() {
    ToolArgs args({{"i", "42"}, {"f", 1.5}, {"b", "true"}, {"v", {1, 2, 3}}, {"o", {{"x", 4}, {"y", 5}, {"z", 6}}}, {"s", {"a", "b"}}});
    CHECK(args.integer("i") == 42);
    CHECK(args.number("f") == 1.5);
    CHECK(args.boolean("b", false));
    CHECK(args.vec3("v").y == 2.0f);
    CHECK(args.vec3("o").z == 6.0f);
    CHECK(args.strings("s").size() == 2);
    CHECK(args.string("missing", "x") == "x");
    bool threw = false;
    try {
        (void)args.vec3("f");
    } catch (const ToolError&) {
        threw = true;
    }
    CHECK(threw);

    // 32-bit floats are written with 7 significant digits, tiny values as 0
    ToolResult r = ToolResult::json({{"p", {5.449999809265137, -2.2351731132630448e-08}}});
    CHECK(r.joinedText().find("5.45") != std::string::npos);
    CHECK(r.joinedText().find("e-08") == std::string::npos);
    // compact: no indentation, a list of objects one per line
    CHECK(r.joinedText() == "{\"p\":[5.45,0.0]}");
    CHECK(compactJson({{"items", {{{"a", 1}}, {{"a", 2}}}}, {"n", 2}}) == "{\"items\":[\n{\"a\":1},\n{\"a\":2}\n],\"n\":2}");

    ToolSchema s = ToolSchema().string("name", "n", true).vec3("pos", "p");
    CHECK(s.schema()["required"][0] == "name");
    CHECK(s.schema()["properties"]["pos"]["maxItems"] == 3);
}

void testMcpProtocol() {
    EditorToolRegistry reg;
    ToolReply deferred;
    addTestTools(reg, &deferred);
    mcp::McpServer server(reg, "test instructions");

    // the JSON-RPC part runs on a "connection" thread while this one pumps
    auto send = [&](const json& message, const std::string& session, std::string* created = nullptr) {
        json answer;
        std::atomic<bool> done{false};
        std::thread t([&] {
            answer = server.handleMessage(message, session, created);
            done = true;
        });
        for (int i = 0; i < 500 && !done; ++i) {
            reg.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        t.join();
        return answer;
    };

    std::string session;
    json init = send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                      {"params", {{"protocolVersion", "2025-06-18"}, {"clientInfo", {{"name", "tester"}, {"version", "9"}}}}}},
                     "", &session);
    CHECK(init["result"]["protocolVersion"] == "2025-06-18");
    CHECK(init["result"]["capabilities"]["tools"]["listChanged"] == true);
    CHECK(init["result"]["instructions"] == "test instructions");
    CHECK(session.size() == 32);
    CHECK(server.sessions().size() == 1 && server.sessions()[0].client == "tester 9");

    // an unknown protocol version gets the newest one
    json init2 = send({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "initialize"}, {"params", {{"protocolVersion", "1999-01-01"}}}}, "");
    CHECK(init2["result"]["protocolVersion"] == mcp::McpServer::supportedProtocols().front());

    CHECK(send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, session).is_null());
    CHECK(send({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "ping"}}, session)["result"].is_object());

    json list = send({{"jsonrpc", "2.0"}, {"id", 4}, {"method", "tools/list"}}, session);
    CHECK(list["result"]["tools"].size() == 4);
    bool annotated = false;
    for (const json& t : list["result"]["tools"])
        if (t["name"] == "math_add") annotated = t["annotations"]["readOnlyHint"] == true && t["inputSchema"]["required"].size() == 2;
    CHECK(annotated);

    // what counts as use of the editor (UnusedEditor.h): lists and pings, which clients send by themselves, do not
    const uint64_t before = server.requests();
    send({{"jsonrpc", "2.0"}, {"id", 4}, {"method", "ping"}}, session);
    CHECK(server.requests() == before);
    CHECK(!server.everyoneLeft());  // connected, without a stream that would tell when it goes

    json call = send({{"jsonrpc", "2.0"}, {"id", 5}, {"method", "tools/call"}, {"params", {{"name", "math_add"}, {"arguments", {{"a", 1}, {"b", 2}}}}}}, session);
    CHECK(call["id"] == 5);
    CHECK(server.requests() == before + 1);
    CHECK(call["result"]["isError"] == false);
    CHECK(call["result"]["content"][0]["type"] == "text");
    CHECK(call["result"]["content"][0]["text"].get<std::string>().find("3") != std::string::npos);

    json failed = send({{"jsonrpc", "2.0"}, {"id", 6}, {"method", "tools/call"}, {"params", {{"name", "fails"}}}}, session);
    CHECK(failed["result"]["isError"] == true);

    json unknown = send({{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"}, {"params", {{"name", "nope"}}}}, session);
    CHECK(unknown["error"]["code"] == -32602);

    CHECK(send({{"jsonrpc", "2.0"}, {"id", 8}, {"method", "no/such"}}, session)["error"]["code"] == -32601);

    // read-only mode hides and refuses tools that change things
    mcp::McpServer::Options o;
    o.readOnly = true;
    server.setOptions(o);
    list = send({{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/list"}}, session);
    CHECK(list["result"]["tools"].size() == 1);
    json refused = send({{"jsonrpc", "2.0"}, {"id", 10}, {"method", "tools/call"}, {"params", {{"name", "worker"}}}}, session);
    CHECK(refused["result"]["isError"] == true);

    // prompts: listed with their arguments, {{argument}} filled in, required arguments checked
    mcp::McpServer::Prompt prompt;
    prompt.name = "greet";
    prompt.description = "Say hello";
    prompt.arguments = {{"who", "Whom to greet", true}};
    prompt.text = "Hello {{who}}!";
    server.setPrompts({prompt});
    CHECK(init["result"]["capabilities"].contains("prompts"));
    json prompts = send({{"jsonrpc", "2.0"}, {"id", 20}, {"method", "prompts/list"}}, session);
    CHECK(prompts["result"]["prompts"].size() == 1 && prompts["result"]["prompts"][0]["arguments"][0]["required"] == true);
    json got = send({{"jsonrpc", "2.0"}, {"id", 21}, {"method", "prompts/get"}, {"params", {{"name", "greet"}, {"arguments", {{"who", "world"}}}}}}, session);
    CHECK(got["result"]["messages"][0]["content"]["text"] == "Hello world!");
    CHECK(send({{"jsonrpc", "2.0"}, {"id", 22}, {"method", "prompts/get"}, {"params", {{"name", "greet"}}}}, session)["error"]["code"] == -32602);

    {
        const auto dir = std::filesystem::temp_directory_path() / "me_prompts_test";
        std::filesystem::create_directories(dir);
        std::ofstream(dir / "make_thing.md", std::ios::binary) << "---\r\ntitle: Make\r\ndescription: Makes a thing\r\n"
                                                                    "arg what: What to make (required)\r\narg how: How\r\n---\r\n\r\nMake {{what}} {{how}}.\r\n";
        auto loaded = mcp::McpServer::loadPrompts(dir);
        CHECK(loaded.size() == 1);
        if (!loaded.empty()) {
            CHECK(loaded[0].name == "make_thing" && loaded[0].title == "Make" && loaded[0].description == "Makes a thing");
            CHECK(loaded[0].arguments.size() == 2 && loaded[0].arguments[0].required && !loaded[0].arguments[1].required);
            CHECK(loaded[0].arguments[0].description == "What to make");
            CHECK(loaded[0].text == "Make {{what}} {{how}}.");
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // a batch
    json batch = send(json::array({{{"jsonrpc", "2.0"}, {"id", 11}, {"method", "ping"}}, {{"jsonrpc", "2.0"}, {"method", "notifications/x"}}}), session);
    CHECK(batch.is_array() && batch.size() == 1);
    reg.shutdown();
}

}  // namespace


// Where files belong (ProjectLayout.h): C# only in the Scripts/ areas, content only in Assets/.
void testProjectLayout() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_layout_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "Scripts" / "Shared", ec);
    Project project;
    project.name = "Test";
    project.root = root;

    CHECK(guessScriptArea("public sealed class A : ServerSystem {}") == ScriptArea::Server);
    CHECK(guessScriptArea("public sealed class A : ClientSystem {}") == ScriptArea::Client);
    CHECK(guessScriptArea("using MultiEngine.Editor;\n[EditorWindow(\"Tools/X\")] class W : EditorWindow {}") == ScriptArea::Editor);
    CHECK(guessScriptArea("[Component] public partial struct H : IComponent {}") == ScriptArea::Shared);
    CHECK(guessScriptArea("static class Util {}") == ScriptArea::None);

    CHECK(scriptAreaOf(project, root / "Scripts" / "Server" / "A.cs") == ScriptArea::Server);
    CHECK(scriptAreaOf(project, root / "Scripts" / "A.cs") == ScriptArea::None);  // directly in Scripts/: compiles nowhere
    CHECK(scriptAreaOf(project, root / "Packages" / "com.x" / "Scripts" / "Editor" / "T.cs") == ScriptArea::Editor);
    CHECK(scriptAreaOf(project, root / "Assets" / "Samples" / "p" / "s" / "Scripts" / "Client" / "C.cs") == ScriptArea::Client);

    fs::path suggested;
    const std::string server = "class S : ServerSystem {}";
    CHECK(!layoutProblem(project, root / "Assets" / "S.cs", &server, &suggested).empty());
    CHECK(suggested == root / "Scripts" / "Server" / "S.cs");
    CHECK(!layoutProblem(project, root / "Scripts" / "Client" / "S.cs", &server, &suggested).empty());
    CHECK(suggested == root / "Scripts" / "Server" / "S.cs");
    CHECK(layoutProblem(project, root / "Scripts" / "Server" / "Deep" / "S.cs", &server, &suggested).empty());
    const std::string component = "[Component] public partial struct Cam : IComponent {}";
    CHECK(layoutProblem(project, root / "Scripts" / "Client" / "Cam.cs", &component, &suggested).empty());  // client-side data is fine
    CHECK(!layoutProblem(project, root / "Scripts" / "Editor" / "Cam.cs", &component, &suggested).empty());
    CHECK(!layoutProblem(project, root / "Scripts" / "Tree.fbx", nullptr, &suggested).empty());
    CHECK(suggested == root / "Assets" / "Models" / "Tree.fbx");
    CHECK(layoutProblem(project, root / "Assets" / "Anything" / "Tree.fbx", nullptr, &suggested).empty());

    // a misplaced file is found; a model in Assets/ itself is only a suggestion
    { std::ofstream(root / "Scripts" / "Shared" / "Loose.cs") << "class L : ServerSystem {}"; }
    fs::create_directories(root / "Assets", ec);
    { std::ofstream(root / "Assets" / "Rock.obj") << "v 0 0 0"; }
    // not the game's: a service with its own .csproj (C# and images in wwwroot) and the project's documentation
    fs::create_directories(root / "Services" / "AccountService" / "wwwroot", ec);
    { std::ofstream(root / "Services" / "AccountService" / "AccountService.csproj") << "<Project Sdk=\"Microsoft.NET.Sdk.Web\"/>"; }
    { std::ofstream(root / "Services" / "AccountService" / "Program.cs") << "class P {}"; }
    { std::ofstream(root / "Services" / "AccountService" / "wwwroot" / "logo.png") << "png"; }
    fs::create_directories(root / "Docs" / "Screenshots", ec);
    { std::ofstream(root / "Docs" / "Screenshots" / "hub.png") << "png"; }
    const auto issues = checkProjectLayout(project);
    bool foundCs = false, foundTip = false, foundOther = false;
    for (const LayoutIssue& i : issues) {
        if (i.file.filename() == "Loose.cs") foundCs = i.error && i.suggested == root / "Scripts" / "Server" / "Loose.cs";
        if (i.file.filename() == "Rock.obj") foundTip = !i.error && i.suggested == root / "Assets" / "Models" / "Rock.obj";
        foundOther |= i.file.filename() == "Program.cs" || i.file.filename() == "logo.png" || i.file.filename() == "hub.png";
    }
    CHECK(foundCs);
    CHECK(foundTip);
    CHECK(!foundOther);

    // Game.Editor: the project file and its entry in the solution (once)
    fs::create_directories(root / "engine" / "templates" / "project" / "Scripts" / "Editor", ec);
    { std::ofstream(root / "engine" / "templates" / "project" / "Scripts" / "Editor" / "Game.Editor.csproj") << "<Project><RootNamespace>{{NAMESPACE}}</RootNamespace></Project>"; }
    { std::ofstream(project.solution(), std::ios::binary) << "Project(\"x\") = \"Game.Shared\"\r\nEndProject\r\nGlobal\r\n\tGlobalSection(ProjectConfigurationPlatforms) = postSolution\r\n\tEndGlobalSection\r\nEndGlobal\r\n"; }
    std::string error;
    CHECK(ensureEditorScriptsProject(root / "engine", project, &error));
    CHECK(ensureEditorScriptsProject(root / "engine", project, &error));
    std::ifstream sln(project.solution(), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(sln)), std::istreambuf_iterator<char>());
    size_t count = 0;
    for (size_t pos = 0; (pos = text.find("Game.Editor.csproj", pos)) != std::string::npos; ++pos) ++count;
    CHECK(count == 1);
    CHECK(text.find("Debug|Any CPU.Build.0") != std::string::npos);
    std::ifstream csproj(root / "Scripts" / "Editor" / "Game.Editor.csproj");
    const std::string proj((std::istreambuf_iterator<char>(csproj)), std::istreambuf_iterator<char>());
    CHECK(proj.find("<RootNamespace>Test</RootNamespace>") != std::string::npos);
    fs::remove_all(root, ec);
}

// The Hierarchy's folders: saved with the scene, renamed / removed with their entities, undoable.
void testSceneFolders() {
    EditScene scene;
    const EntityId a = scene.createEntity("A"), b = scene.createEntity("B");
    EntityMeta m;
    m.folder = "Enemies/Goblins";
    scene.setMeta(a, m);
    m.folder = "Enemies";
    m.hidden = true;
    scene.setMeta(b, m);
    scene.commit();
    CHECK(scene.folders() == (std::vector<std::string>{"Enemies", "Enemies/Goblins"}));

    // rename with an element of folders() as the argument (it changes while renaming)
    scene.renameFolder(scene.folders()[0], "Monsters");
    CHECK(scene.meta(a).folder == "Monsters/Goblins");
    CHECK(scene.meta(b).folder == "Monsters");
    CHECK(scene.folders() == (std::vector<std::string>{"Monsters", "Monsters/Goblins"}));

    // save / load keeps folders, also empty ones; hidden stays
    scene.addFolder("Empty/Inner");
    const json saved = scene.save();
    scene.load(saved);
    CHECK(scene.meta(a).folder == "Monsters/Goblins");
    CHECK(scene.meta(b).hidden);
    CHECK(std::find(scene.folders().begin(), scene.folders().end(), "Empty/Inner") != scene.folders().end());

    // removing a folder moves its content up
    scene.removeFolder(scene.folders()[std::find(scene.folders().begin(), scene.folders().end(), "Monsters") - scene.folders().begin()]);
    CHECK(scene.meta(a).folder == "Goblins");
    CHECK(scene.meta(b).folder.empty());

    // a copy keeps the folder, not hidden / locked
    const EntityId c = scene.duplicate(b);
    CHECK(c != kInvalidEntity && !scene.meta(c).hidden);

    // undo goes back to the last committed state (before the renames)
    scene.commit();
    CHECK(scene.undo());
    CHECK(scene.meta(a).folder == "Enemies/Goblins");
}

// The cells of a streaming map edited as one scene: all of them, or a region; saved back per cell.
void testSceneCells() {
    namespace fs = std::filesystem;
    const fs::path folder = fs::temp_directory_path() / "me_test_cells" / "World.cells";
    std::error_code ec;
    fs::remove_all(folder.parent_path(), ec);
    EditScene scene;
    CHECK(scene.loadCells(folder, 100.0f, nullptr));  // a new map: no cells yet
    CHECK(scene.editingCells() && scene.world().entityCount() == 0);
    const ComponentId transformId = scene.registry().idOf(kTransformName);
    auto place = [&](const char* name, Vec3 p) {
        const EntityId e = scene.createEntity(name);
        static_cast<Transform*>(scene.world().get(transformId, e))->position = p;
        return e;
    };
    place("A", {10, 0, 10});    // cell 0, 0
    place("B", {150, 0, 10});   // cell 1, 0
    const EntityId c = place("C", {-50, 0, 250});  // cell -1, 2
    std::string error;
    CHECK(scene.saveFile(scene.file(), &error));
    CHECK(fs::exists(folder / "0_0.cell") && fs::exists(folder / "1_0.cell") && fs::exists(folder / "-1_2.cell") && fs::exists(folder / "global.cell"));
    CellIndex index;
    CHECK(index.read(folder) && index.cells.size() == 3 && index.cellSize == 100.0f);

    // A region: only cell (0, 0) and the global part.
    const CellRegion region{{0, 0}, {0, 0}};
    CHECK(scene.loadCells(folder, 100.0f, &region));
    CHECK(scene.world().entityCount() == 1 && scene.loadedCells().size() == 1);
    // A moves into a cell that is not loaded: it is added to that cell's file; (0, 0) is then empty and goes.
    EntityId a = kInvalidEntity;
    scene.world().forEachEntity([&](EntityId e) { a = e; });
    static_cast<Transform*>(scene.world().get(transformId, a))->position = {160, 0, 20};
    scene.markChanged();
    CHECK(scene.saveFile(scene.file(), &error));
    CHECK(!fs::exists(folder / "0_0.cell"));
    CHECK(loadCell(folder, CellCoord{1, 0})["entities"].size() == 2);
    CHECK(index.read(folder) && index.cells.size() == 2 && index.find(CellCoord{1, 0})->entities == 2);
    // Everything again: three entities in two cells.
    CHECK(scene.loadCells(folder, 100.0f, nullptr));
    CHECK(scene.world().entityCount() == 3 && scene.loadedCells().size() == 2);
    (void)c;
    // "Save As" a scene file: no longer the cells.
    CHECK(scene.saveFile(folder.parent_path() / "Flat.scene", &error) && !scene.editingCells());
    fs::remove_all(folder.parent_path(), ec);
}

// Themes: JSON round trip.
void testThemes() {
    const auto& builtins = ui::builtinThemes();
    CHECK(builtins.size() >= 4);
    ui::Theme t = builtins[1];
    t.name = "Mine";
    t.fontSize = 18.0f;
    t.colors[ImGuiCol_WindowBg] = ImVec4(0.2f, 0.4f, 0.6f, 1.0f);
    ui::Theme back;
    CHECK(ui::themeFromJson(ui::themeToJson(t), back));
    CHECK(back.name == "Mine" && back.fontSize == 18.0f);
    CHECK(std::abs(back.colors[ImGuiCol_WindowBg].y - 0.4f) < 0.01f);
    CHECK(!ui::themeFromJson(json::object(), back));
}

// The real locale files: the same English key translated differently by the editor and by a
// package ("Edit", "Volume", ...) keeps the editor's text in the editor and the package's text in
// that package (packages/<id>/locales is the domain of tr() in packages/<id>/editor).
static void testTranslationDomains() {
    namespace fs = std::filesystem;
    const fs::path root = ME_SOURCE_DIR;
    auto strings = [](const fs::path& file) {
        std::map<std::string, std::string> out;
        std::ifstream in(file, std::ios::binary);
        json j = json::parse(in, nullptr, false);
        if (j.is_object() && j.contains("strings") && j["strings"].is_object())
            for (const auto& [en, text] : j["strings"].items())
                if (text.is_string() && !text.get<std::string>().empty()) out[en] = text.get<std::string>();
        return out;
    };
    std::vector<LocaleFolder> folders = {{"", root / "editor" / "locales"}};
    for (const auto& e : fs::directory_iterator(root / "packages"))
        if (fs::exists(e.path() / "locales" / "pl.json")) folders.push_back({e.path().filename().string(), e.path() / "locales"});
    loadLanguages(folders);
    setLanguage("pl");
    CHECK(language() == "pl");

    const auto editor = strings(root / "editor" / "locales" / "pl.json");
    CHECK(editor.size() > 500);
    size_t wrongEditor = 0, wrongPackage = 0, collisions = 0;
    for (const auto& [en, text] : editor)
        if (text != tr(en.c_str())) ++wrongEditor;
    for (const auto& [id, folder] : folders) {
        if (id.empty()) continue;
        for (const auto& [en, text] : strings(folder / "pl.json")) {
            if (text != trIn(id.c_str(), en.c_str())) ++wrongPackage;
            if (auto it = editor.find(en); it != editor.end() && it->second != text) {
                ++collisions;
                std::printf("  %-14s \"%s\": editor \"%s\", package \"%s\"\n", id.c_str(), en.c_str(), it->second.c_str(), text.c_str());
            }
        }
    }
    std::printf("  %zu editor texts, %zu keys translated differently by a package\n", editor.size(), collisions);
    CHECK(wrongEditor == 0);   // no package changes an editor text
    CHECK(wrongPackage == 0);  // and every package sees its own
    // a text only a package translates still reaches the editor (menu items a package adds)
    CHECK(std::string(tr("Blend Tree (1D)")) != "Blend Tree (1D)");
    setLanguage("en");
    CHECK(std::string(tr("Edit")) == "Edit");
}

// New projects by game type (Player > Game type): the setting, and AGENTS.md in the matching variant
// (first sentence, how the game starts and saves), with no placeholder left.
static void testNewProjectGameTypes() {
    namespace fs = std::filesystem;
    const fs::path parent = fs::temp_directory_path() / "me_editor_tests_projects";
    std::error_code ec;
    fs::remove_all(parent, ec);
    auto read = [](const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    struct Case {
        const char* name;
        GameType type;
        const char* expect;   // in AGENTS.md
        const char* setting;  // ProjectSettings/Player.json
    } cases[] = {{"OnlineGame", GameType::Multiplayer, "dedicated, authoritative server", "multiplayer"},
                 {"SoloGame", GameType::Singleplayer, "single-player game", "singleplayer"},
                 {"BothGame", GameType::Both, "plays alone", "both"}};
    for (const Case& c : cases) {
        Project project;
        std::string error;
        CHECK(createProject(ME_SOURCE_DIR, parent, c.name, c.type, project, &error));
        if (!error.empty()) std::printf("  %s\n", error.c_str());
        CHECK(project.settings.player.gameType == c.type);
        const std::string agents = read(parent / c.name / "AGENTS.md");
        CHECK(agents.find(c.expect) != std::string::npos);
        CHECK(agents.find("{{") == std::string::npos);
        CHECK(agents.find("## Starting and saving the game") != std::string::npos);
        CHECK(agents.find(kAiGuideBegin) != std::string::npos && agents.find(kAiGuideEnd) != std::string::npos);  // filled on open
        const json player = json::parse(read(parent / c.name / "ProjectSettings" / "Player.json"), nullptr, false);
        CHECK(player.is_object() && player.value("gameType", std::string()) == c.setting);
        Project loaded;
        CHECK(Project::load(parent / c.name, loaded, &error) && loaded.settings.player.gameType == c.type);
    }
    // A new project looks good from the start: a sun, and a sky volume with the project's own Day.volume (its id is
    // made with the project and written to the .meta). Every ready-made look is a valid profile.
    std::vector<std::string> dayIds;
    for (const char* name : {"OnlineGame", "SoloGame"}) {
        const fs::path volumes = parent / name / "Assets" / "Volumes";
        for (const char* look : {"Day", "Sunset", "Night", "Interior"}) {
            const json file = json::parse(read(volumes / (std::string(look) + ".volume")), nullptr, false);
            VolumeProfile profile;
            std::vector<std::string> warnings;
            profile.read(file, &warnings);
            CHECK(warnings.empty());
            for (const std::string& w : warnings) std::printf("  %s: %s\n", look, w.c_str());
            EnvironmentSettings env;
            applyVolumeProfile(env, profile, 1.0f);
            CHECK(env.sky.type == static_cast<int32_t>(SkyType::Physical) && env.exposure.mode == static_cast<int32_t>(ExposureMode::Automatic));
            CHECK(env.tonemapping.mode != static_cast<int32_t>(TonemapMode::None) && env.ambientOcclusion.intensity > 0.0f);
        }
        const json meta = json::parse(read(volumes / "Day.volume.meta"), nullptr, false);
        CHECK(meta.is_object() && AssetDatabase::idFromString(meta.value("guid", std::string())) != 0);
        CHECK(meta.is_object() && meta.value("type", std::string()) == AssetDatabase::typeName(AssetType::VolumeProfile));
        const json sceneFile = json::parse(read(parent / name / "Assets" / "Scenes" / "Main.scene"), nullptr, false);
        CHECK(sceneFile.is_object() && sceneFile.contains("entities"));
        int suns = 0, skies = 0;
        if (sceneFile.is_object())
            for (const json& e : sceneFile.value("entities", json::array())) {
                const json& components = e["components"];
                if (components.contains(kDirectionalLightName)) ++suns;
                if (!components.contains(kVolumeName)) continue;
                ++skies;
                CHECK(components[kVolumeName].value("profile", std::string()) == meta.value("guid", std::string()));
            }
        CHECK(suns == 1 && skies == 1);
        dayIds.push_back(meta.value("guid", std::string()));
    }
    CHECK(dayIds[0] != dayIds[1]);
    // the singleplayer variant tells how to start and save a local game
    std::string text = "{{GAME_INTRO}}\n{{GAME_START}}";
    fillAiGuide(text, "Solo", GameType::Singleplayer);
    CHECK(text.find("Session.StartLocal") != std::string::npos && text.find("SaveGames.SaveAsync") != std::string::npos);
    fs::remove_all(parent, ec);
}

// The presets of new projects (templates/project-presets.json): each makes a project whose settings, packages and volume
// profiles are what the preset says, with no key the engine does not know, and has a Polish name and description.
static void testProjectPresets() {
    namespace fs = std::filesystem;
    const fs::path engine = ME_SOURCE_DIR, parent = fs::temp_directory_path() / "me_editor_tests_presets";
    std::error_code ec;
    fs::remove_all(parent, ec);
    std::string error;
    const std::vector<ProjectPreset> presets = loadProjectPresets(engine, &error);
    if (!error.empty()) std::printf("  %s\n", error.c_str());
    CHECK(presets.size() >= 4 && presets.front().id == kDefaultProjectPreset);
    PackageCatalog catalog;
    catalog.scanEngine(engine / "packages", {});
    json polish;
    CHECK(scene::readJson(engine / "editor" / "locales" / "pl.json", polish, &error));
    // every key of a patch must be one the settings have (levels of a list by name)
    const std::function<bool(const json&, const json&)> known = [&](const json& patch, const json& full) {
        for (const auto& [key, value] : patch.items()) {
            json at;
            if (full.is_array()) {
                for (const json& item : full)
                    if (item.value("name", std::string()) == key) at = item;
            } else if (full.is_object() && full.contains(key)) {
                at = full[key];
            }
            if (at.is_null() || (value.is_object() && !known(value, at))) {
                std::printf("  not a setting: %s\n", key.c_str());
                return false;
            }
            if (!value.is_object() && value.type() != at.type() && !(value.is_number() && at.is_number())) return false;
        }
        return true;
    };
    for (const ProjectPreset& p : presets) {
        std::printf("  %s\n", p.id.c_str());
        CHECK(!p.what.empty() && !p.when.empty());
        CHECK(polish["strings"].contains(p.name) && polish["strings"].contains(p.what));
        Project made, project;
        CHECK(createProject(engine, parent, p.id, GameType::Multiplayer, made, &error, p.id));
        CHECK(Project::load(parent / p.id, project, &error));
        for (const auto& [name, values] : p.settings.items()) {
            CHECK(name == RenderingSettings::kSection);  // another section: check its keys here too
            const json saved = project.settings.get<RenderingSettings>().write();
            CHECK(known(values, saved));
            json again = saved;
            CHECK(patchSettings(again, values, saved).empty() && again == saved);  // what it asked for is what was saved
        }
        for (const auto& [id, on] : p.packages) CHECK(catalog.find(id) && project.settings.packages.enabled.at(id) == on);
        for (const auto& [path, values] : p.files.items()) {
            json file;
            CHECK(scene::readJson(project.root / path, file, &error));
            json again = file;
            again.merge_patch(values);
            CHECK(again == file);
            VolumeProfile profile;
            std::vector<std::string> warnings;
            profile.read(file, &warnings);
            CHECK(warnings.empty() && profile.overrides.size() > 5);
        }
        std::ifstream in(project.root / "AGENTS.md", std::ios::binary);
        const std::string agents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(agents.find("preset **" + p.id + "**") != std::string::npos && agents.find("{{") == std::string::npos);
        // the render path of a preset works: its package is on
        if (project.settings.get<RenderingSettings>().renderPath == RenderPath::Deferred) CHECK(project.settings.packages.enabled["me.render.deferred"]);
    }
    CHECK(!fs::exists(parent / "standard" / "ProjectSettings" / "Rendering.json"));  // follows the engine's defaults
    Project project;
    CHECK(Project::load(parent / "realistic", project, &error));
    CHECK(project.settings.get<RenderingSettings>().renderPath == RenderPath::Deferred);
    CHECK(Project::load(parent / "stylized", project, &error));
    const RenderingSettings stylized = project.settings.get<RenderingSettings>();
    CHECK(stylized.qualityLevels.size() == 4 && stylized.qualityLevels[2].antiAliasing == AntiAliasing::MSAA4 &&
          stylized.qualityLevels[0].antiAliasing == AntiAliasing::FXAA);
    // a preset that is not there: a reason with the ones that are, and no folder left behind
    CHECK(!createProject(engine, parent, "Nothing", GameType::Both, project, &error, "vr"));
    CHECK(error.find("standard, realistic") != std::string::npos && !fs::exists(parent / "Nothing"));
    // an older project that gets its AGENTS.md later: nobody knows its preset
    std::string text = "{{BASE_SETTINGS}}";
    fillAiGuide(text, "Old", GameType::Both);
    CHECK(text.find("preset") == std::string::npos && text.find("starting point") != std::string::npos);
    fs::remove_all(parent, ec);
}

// The API and documentation tools for AI assistants without the editor (Engine.Tools api, api-overview, docs),
// run the way the editor's MCP tools run them (engineToolsCommand): only the packages a project uses, the others
// on request and marked, the overview file, the documentation pages.
static void testEngineToolsForAi() {
    namespace fs = std::filesystem;
    const fs::path engine = ME_SOURCE_DIR;
    std::error_code ec;
    if (!fs::exists(engine / "bin" / "tools" / "Engine.Tools.dll", ec)) {
        std::printf("  skipped: bin/tools/Engine.Tools.dll is not built (build.bat)\n");
        return;
    }
    const fs::path parent = fs::temp_directory_path() / "me_editor_tests_ai";
    fs::remove_all(parent, ec);
    Project project;
    std::string error;
    CHECK(createProject(engine, parent, "AiGame", GameType::Singleplayer, project, &error));
    project.settings.packages.enabled["me.ui"] = false;  // a package the project does not use
    CHECK(project.saveSettings(&error));
    auto run = [&](std::vector<std::string> args, int* code = nullptr) {
        args.insert(args.end(), {"--engine", engine.string(), "--project", project.root.string()});
        std::string out;
        const int exit = runCaptured(engineToolsCommand(engine, args), [&](std::string_view line) {
            out.append(line);
            out.push_back('\n');
        });
        if (code) *code = exit;
        return out;
    };
    int code = -1;
    std::string out = run({"api", "World"}, &code);
    CHECK(code == 0 && out.find("type MultiEngine.World  [core") != std::string::npos);
    out = run({"api", "Ui"});
    CHECK(out.find("more in packages this project does not use") != std::string::npos);
    CHECK(out.find("[me.ui]") == std::string::npos);
    out = run({"api", "Ui", "--all"});
    CHECK(out.find("(package me.ui is disabled)") != std::string::npos);
    out = run({"api", "save games slot"});
    CHECK(out.find("[core]") != std::string::npos);  // results name their package

    const fs::path overview = project.root / "Library" / "AI" / "api-overview.md";
    run({"api-overview", "--out", overview.string()}, &code);
    std::ifstream in(overview, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(code == 0 && text.find("## Core (Engine.Managed)") != std::string::npos);
    CHECK(text.find("(me.ui)") == std::string::npos && text.find("(me.physics)") != std::string::npos);
    CHECK(text.find("`Session`") != std::string::npos);
    CHECK(text.size() / 4 < 12000);  // a few thousand tokens
    out = run({"api-overview", "me.ui"});
    CHECK(out.find("UI (me.ui) (not used by this project)") != std::string::npos);

    out = run({"docs", "list", "--json"}, &code);
    const json pages = json::parse(out, nullptr, false);
    CHECK(code == 0 && pages.is_object() && pages.contains("pages"));
    bool manual = false, disabledMarked = false;
    if (pages.is_object() && pages.contains("pages"))
        for (const json& p : pages["pages"]) {
            manual |= p.value("id", std::string()) == "manual/09-single-and-multiplayer";
            disabledMarked |= p.value("id", std::string()).rfind("packages/me.ui/", 0) == 0 && p.value("packageDisabled", false);
        }
    CHECK(manual && disabledMarked);
    out = run({"docs", "read", "manual/02-scripting"}, &code);
    CHECK(code == 0 && out.rfind("# ", 0) == 0);
    run({"docs", "read", "manual/no-such-page"}, &code);
    CHECK(code == 1);
    fs::remove_all(parent, ec);
}

// The generated part of AGENTS.md: between its markers only (the rest, "This project" included, stays as the
// user wrote it), appended to a file from before the markers, and nothing written when nothing changed.
static void testAiGuideSection() {
    namespace fs = std::filesystem;
    AiGuideFacts facts;
    facts.engineVersion = "0.4.0";
    facts.gameType = GameType::Singleplayer;
    facts.startMode = StartMode::Menu;
    facts.packages = {{"me.netcode", "Netcode", "The authoritative server and its clients", {"packages/me.netcode/index"}},
                      {"me.physics", "Physics", "Rigid bodies | colliders", {}}};
    const std::string section = aiGuideSection(facts);
    CHECK(section.rfind(kAiGuideBegin, 0) == 0 && section.find(kAiGuideEnd) != std::string::npos);
    CHECK(section.find("Multi Engine 0.4.0") != std::string::npos && section.find("**singleplayer**") != std::string::npos &&
          section.find("**menu**") != std::string::npos);
    CHECK(section.find("| `me.netcode` Netcode | The authoritative server and its clients | `packages/me.netcode/index` |") != std::string::npos);
    CHECK(section.find("Rigid bodies   colliders") != std::string::npos);  // no table cell broken by '|'
    CHECK(section.find("Library/AI/api-overview.md") != std::string::npos && section.find("Engine.Tools.dll api") != std::string::npos);
    CHECK(section.find("Do not guess the engine's API") != std::string::npos);
    CHECK(section == aiGuideSection(facts));  // the same facts, the same text
    // the engine's logo: on the start screen, else in the menu
    CHECK(section.find("The start screen shows it") != std::string::npos && section.find("Engine Logo") == std::string::npos);
    facts.engineLogo = false;
    CHECK(aiGuideSection(facts).find("the main menu\n  has to show it") != std::string::npos);
    facts.engineLogo = true;

    // markers: only what is between them changes
    const std::string mine = "# Game\n\nMy intro.\n\n" + std::string(kAiGuideBegin) + "\nOLD-GENERATED-TEXT\n" + kAiGuideEnd + "\n\n## This project\n\nMy notes.\n";
    const std::string merged = mergeAiGuideSection(mine, section);
    CHECK(merged.rfind("# Game\n\nMy intro.\n\n", 0) == 0);
    CHECK(merged.find("OLD-GENERATED-TEXT") == std::string::npos && merged.find("## This project\n\nMy notes.\n") != std::string::npos);
    CHECK(mergeAiGuideSection(merged, section) == merged);
    // a file from before the markers: the section is added at the end, nothing removed
    const std::string legacy = "# Old game\n\n## This project\n\nKeep me.";
    const std::string added = mergeAiGuideSection(legacy, section);
    CHECK(added.rfind(legacy, 0) == 0 && added.find(kAiGuideBegin) > legacy.size());
    CHECK(mergeAiGuideSection(added, section) == added);

    // the file: written once, then left alone; a project without AGENTS.md is not given one
    const fs::path root = fs::temp_directory_path() / "me_editor_tests_agents";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    CHECK(!updateAiGuide(root, facts) && !fs::exists(root / "AGENTS.md", ec));
    { std::ofstream(root / "AGENTS.md", std::ios::binary) << "# Game\r\n\r\n## This project\r\n\r\nNotes.\r\n"; }
    CHECK(updateAiGuide(root, facts));
    CHECK(!updateAiGuide(root, facts));  // unchanged: not written
    std::ifstream in(root / "AGENTS.md", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("Notes.\r\n") != std::string::npos && text.find("## Engine and packages (generated)\r\n") != std::string::npos);
    CHECK(text.find("\r\n") != std::string::npos && text.find("\n") == text.find("\r\n") + 1);  // stays CRLF
    facts.gameType = GameType::Multiplayer;  // the game type changed: the section follows
    CHECK(updateAiGuide(root, facts));
    in.close();
    fs::remove_all(root, ec);
}

// The hub's "Modified": the newest file of the project's own folders, not the .meproject alone, and never what
// the engine or the game writes (Library/, Saved/, Builds/).
static void testProjectLastChange() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_editor_tests_last_change";
    std::error_code ec;
    fs::remove_all(root, ec);
    for (const char* dir : {"Assets/Maps", "Scripts/Shared", "Library", "Saved"}) fs::create_directories(root / dir, ec);
    auto write = [&](const fs::path& file, fs::file_time_type when) {
        std::ofstream(file) << "x";
        fs::last_write_time(file, when, ec);
    };
    const auto base = fs::file_time_type::clock::now() - std::chrono::hours(48);
    write(root / "Game.meproject", base);
    CHECK(projectLastChange(root / "Game.meproject") == base);  // nothing else yet
    write(root / "Assets" / "Maps" / "Town.map", base + std::chrono::hours(5));
    write(root / "Scripts" / "Shared" / "Hero.cs", base + std::chrono::hours(9));
    write(root / "Library" / "Engine.props", base + std::chrono::hours(30));  // the editor's: not a change
    write(root / "Saved" / "prefs.json", base + std::chrono::hours(31));     // the game's: neither
    CHECK(projectLastChange(root / "Game.meproject") == base + std::chrono::hours(9));
    fs::remove_all(root, ec);
}

// The window got focus back: files changed outside the editor are noticed (added, edited, removed, moved, their .meta),
// what the engine or the game writes is not, and without a change nothing more is read.
static void testProjectScan() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_editor_tests_project_scan";
    std::error_code ec;
    fs::remove_all(root, ec);
    for (const char* dir : {"game/Assets/Library", "game/Scripts/Shared/obj", "game/Library", "game/Saved", "game/Builds", "game/.git", "shaders/lib"})
        fs::create_directories(root / dir, ec);
    const fs::path game = root / "game";
    auto write = [](const fs::path& file, const char* text) { std::ofstream(file, std::ios::binary) << text; };
    write(game / "Assets" / "a.txt", "one");
    write(game / "Scripts" / "Shared" / "Hero.cs", "class Hero {}");
    write(root / "shaders" / "lib" / "light.slang", "x");
    uint64_t known = 0;
    // whether the files differ from the last look
    auto changed = [&] {
        const ProjectScan scan = scanProject(game, {root / "shaders", root / "missing"}, known, 7);
        CHECK(scan.assetsRevision == 7 && scan.stamp != 0);
        const bool different = scan.stamp != known;
        CHECK(scan.assets.entries.empty() == !different);  // the asset index is read only after a change
        known = scan.stamp;
        return different;
    };
    CHECK(changed());   // the first look
    CHECK(!changed());
    write(game / "Library" / "x.mesh", "x");
    write(game / "Saved" / "save.json", "x");
    write(game / "Builds" / "Game.exe", "x");
    write(game / ".git" / "index", "x");
    write(game / "Scripts" / "Shared" / "obj" / "Hero.g.cs", "x");
    CHECK(!changed());  // the engine's, the game's and the tools' own files
    write(game / "Assets" / "Library" / "b.txt", "x");  // (a folder of the game's that is only called so)
    CHECK(changed());
    write(game / "Assets" / "a.txt", "longer");
    CHECK(changed());
    fs::last_write_time(game / "Assets" / "a.txt", fs::file_time_type::clock::now() - std::chrono::hours(3), ec);  // same size
    CHECK(changed());
    write(game / "Assets" / "a.txt.meta", "{}");  // import settings
    CHECK(changed());
    fs::rename(game / "Assets" / "a.txt", game / "Assets" / "c.txt", ec);
    CHECK(changed());
    fs::remove(game / "Assets" / "c.txt", ec);
    CHECK(changed());
    write(game / "Scripts" / "Shared" / "Hero.cs", "class Hero { int hp; }");
    CHECK(changed());
    write(root / "shaders" / "lib" / "light.slang", "xy");
    CHECK(changed());
    CHECK(!changed());
    fs::remove_all(root, ec);
}

// EditorTask (me/editor/EditorTask.h): main-thread slices, worker steps, waiting a frame, failing, cancelling,
// progress and timings; then opening a new project the way the editor does it, without a window: the steps
// that do not draw (project file, asset scan on a worker, import refresh, the startup scene read on a worker
// and applied on the "main thread") run to the end with every step timed.
static void testEditorTask() {
    using namespace std::chrono_literals;
    using R = EditorTask::Result;
    using W = EditorTask::Where;
    {
        EditorTask task("slices");
        int slices = 0;
        std::atomic<bool> workerRan{false};
        std::thread::id workerThread;
        int waits = 0;
        task.add("main", W::Main, [&](EditorTask& t) {
            t.setStepProgress(++slices / 4.0f);
            return slices < 4 ? R::More : R::Done;
        });
        task.add("worker", W::Worker, [&](EditorTask&) {
            workerThread = std::this_thread::get_id();
            std::this_thread::sleep_for(20ms);
            workerRan = true;
            return R::Done;
        }, 2.0f);
        task.add("wait", W::Main, [&](EditorTask&) { return ++waits < 3 ? R::Wait : R::Done; });
        CHECK(task.progress() == 0.0f && !task.finished());
        int frames = 0;
        while (task.pump(50ms) && frames < 1000) {
            ++frames;
            std::this_thread::sleep_for(1ms);
        }
        CHECK(task.succeeded());
        CHECK(slices == 4 && workerRan && waits == 3);
        CHECK(workerThread != std::this_thread::get_id());
        CHECK(frames >= 3);  // Wait gives the frame back (and the worker is polled across frames)
        CHECK(task.progress() == 1.0f);
        CHECK(task.timings().size() == 3 && task.timings()[0].slices == 4 && task.timings()[1].totalMs >= 15.0);
    }
    {
        EditorTask task("fails");
        bool after = false;
        task.add("ok", W::Main, [](EditorTask&) { return R::Done; });
        task.add("bad", W::Worker, [](EditorTask& t) {
            t.fail("disk full");
            return R::Done;
        });
        task.add("never", W::Main, [&](EditorTask&) {
            after = true;
            return R::Done;
        });
        task.runToEnd();
        CHECK(task.failed() && task.error() == "disk full" && !after);
    }
    {
        EditorTask task("throws");
        task.add("bad", W::Main, [](EditorTask&) -> R { throw std::runtime_error("broken file"); });
        task.runToEnd();
        CHECK(task.failed() && task.error() == "broken file");
    }
    {
        // cancelling: between steps, and in a cancellable step that is not done; never inside a step that is not
        EditorTask task("cancel");
        int locked = 0, open = 0;
        task.add("locked", W::Main, [&](EditorTask&) { return ++locked < 3 ? R::More : R::Done; }, 1.0f, false);
        task.add("open", W::Main, [&](EditorTask&) {
            ++open;
            return R::More;
        });
        task.pump(0ms);  // one slice of "locked"
        CHECK(!task.canCancel());
        task.requestCancel();
        task.runToEnd();
        CHECK(task.cancelled() && locked == 3 && open == 0);
    }
    // a new project opened without the editor's window
    namespace fs = std::filesystem;
    const fs::path parent = fs::temp_directory_path() / "me_editor_tests_open";
    std::error_code ec;
    fs::remove_all(parent, ec);
    Project created;
    std::string error;
    CHECK(createProject(ME_SOURCE_DIR, parent, "Opened", GameType::Multiplayer, created, &error));
    Project project;
    AssetDatabase assets;
    EditScene scene;
    scene.rebuildTypes(nullptr, nullptr);
    fs::path startup;
    json sceneData;
    EditorTask task("Opened");
    task.add("project", W::Main, [&](EditorTask& t) {
        if (!Project::load(created.root, project, &error)) t.fail(error);
        return R::Done;
    });
    task.add("scan", W::Worker, [&](EditorTask& t) {
        if (!assets.open(project.root, &error)) t.fail(error);
        return R::Done;
    });
    task.add("import", W::Worker, [&](EditorTask&) {
        assets.refresh();
        if (!project.startupScene.empty()) startup = project.root / project.startupScene;
        if (!startup.empty() && !scene::readJson(startup, sceneData, &error)) sceneData = nullptr;
        return R::Done;
    });
    task.add("scene", W::Main, [&](EditorTask& t) {
        if (startup.empty()) return R::Done;
        if (!scene.loadData(sceneData, startup, &error)) t.fail(error);
        return R::Done;
    });
    int frames = 0;
    while (task.pump(16ms) && frames < 5000) {
        ++frames;
        std::this_thread::sleep_for(1ms);
    }
    CHECK(task.succeeded());
    if (!task.succeeded()) std::printf("  %s\n", task.error().c_str());
    CHECK(task.timings().size() == 4);
    CHECK(assets.isOpen() && !assets.all().empty());
    CHECK(startup.empty() || scene.file() == startup);
    assets.close();
    fs::remove_all(parent, ec);
}

// Every rectangle the editor and its packages draw takes its corner rounding from the theme (ui::rounding(),
// ImGui's style) and never from a number in the code: otherwise a square theme gets round corners somewhere.
// Checks the rounding argument of AddRect / AddRectFilled / PathRect / AddImageRounded / drawAssetPicture and the
// value of PushStyleVar(ImGuiStyleVar_*Rounding) in editor/ and packages/*/editor. An argument with a number other
// than 0 and no rounding in it ("3.0f", "box.y * 0.5f") fails, unless the line (or the one above) says
// "rounding-ok" with the reason (e.g. the shape of an icon glyph).
static void testRoundingFromTheme() {
    namespace fs = std::filesystem;
    const fs::path root = ME_SOURCE_DIR;
    std::vector<fs::path> folders = {root / "editor" / "src", root / "editor" / "include"};
    std::error_code ec;
    for (const auto& p : fs::directory_iterator(root / "packages", ec))
        if (fs::is_directory(p.path() / "editor", ec)) folders.push_back(p.path() / "editor");
    struct Call {
        const char* name;
        int argument;  // 0-based index of the rounding argument
    };
    const Call calls[] = {{"AddRect(", 3}, {"AddRectFilled(", 3}, {"PathRect(", 2}, {"AddImageRounded(", 6}, {"drawAssetPicture(", 3}};
    // the arguments of a call starting at `open` (just after its '('); empty when the call does not close
    auto argumentsAt = [](const std::string& text, size_t open) {
        std::vector<std::string> args(1);
        int depth = 0;
        for (size_t i = open; i < text.size(); ++i) {
            const char c = text[i];
            if (c == '(' || c == '{' || c == '[') ++depth;
            if (c == ')' || c == '}' || c == ']') {
                if (depth == 0) return args;
                --depth;
            }
            if (c == ',' && depth == 0) args.emplace_back();
            else args.back() += c;
        }
        return std::vector<std::string>{};
    };
    auto literalRounding = [](std::string arg) {
        // what is inside rounding(...) is its own business (a chip's height, ...)
        for (size_t at = arg.find("rounding("); at != std::string::npos; at = arg.find("rounding(", at + 9)) {
            size_t end = at + 9;
            for (int depth = 1; end < arg.size() && depth > 0; ++end) depth += arg[end] == '(' ? 1 : arg[end] == ')' ? -1 : 0;
            arg.replace(at + 9, end - 1 - (at + 9), "");
        }
        // rounding(...), style.FrameRounding, a rounding variable: fine when only scaled (x zoom), not when a number is added
        if (arg.find("ounding") != std::string::npos)
            return std::regex_search(arg, std::regex(R"([+-]\s*(0*[1-9][0-9]*\.?[0-9]*|0*\.[0-9]*[1-9][0-9]*)f?)"));
        // a number other than 0 (0, 0.0f, 0.f are fine)
        for (size_t i = 0; i < arg.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(arg[i])) || (i > 0 && (std::isalnum(static_cast<unsigned char>(arg[i - 1])) || arg[i - 1] == '_'))) continue;
            size_t j = i;
            double value = 0;
            while (j < arg.size() && (std::isdigit(static_cast<unsigned char>(arg[j])) || arg[j] == '.')) ++j;
            try {
                value = std::stod(arg.substr(i, j - i));
            } catch (...) {
            }
            if (value != 0.0) return true;
            i = j;
        }
        return false;
    };
    int offenders = 0, checked = 0;
    for (const fs::path& folder : folders)
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string ext = it->path().extension().string();
            if (ext != ".cpp" && ext != ".h") continue;
            std::ifstream in(it->path(), std::ios::binary);
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto lineOf = [&](size_t at) { return 1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n'); };
            auto exempt = [&](size_t at) {
                const size_t lineStart = text.rfind('\n', at);
                const size_t prevStart = lineStart == std::string::npos || lineStart == 0 ? 0 : text.rfind('\n', lineStart - 1);
                const size_t lineEnd = text.find('\n', at);
                const std::string around = text.substr(prevStart == std::string::npos ? 0 : prevStart,
                                                       (lineEnd == std::string::npos ? text.size() : lineEnd) - (prevStart == std::string::npos ? 0 : prevStart));
                return around.find("rounding-ok") != std::string::npos;
            };
            auto report = [&](size_t at, const std::string& what) {
                ++offenders;
                std::printf("  %s:%lld: rounding not from the theme: %s\n", pathToUtf8(it->path().lexically_relative(root)).c_str(),
                            static_cast<long long>(lineOf(at)), what.c_str());
            };
            for (const Call& call : calls)
                for (size_t at = text.find(call.name); at != std::string::npos; at = text.find(call.name, at + 1)) {
                    if (at > 0 && (std::isalnum(static_cast<unsigned char>(text[at - 1])) || text[at - 1] == '_')) continue;  // e.g. myAddRect(
                    const std::vector<std::string> args = argumentsAt(text, at + std::strlen(call.name));
                    if (args.size() <= static_cast<size_t>(call.argument)) continue;  // no rounding given: square
                    if (text.compare(at > 5 ? at - 5 : 0, 5, "void ") == 0 || args[0].find("const ") != std::string::npos) continue;  // a declaration
                    ++checked;
                    const std::string& arg = args[static_cast<size_t>(call.argument)];
                    if (literalRounding(arg) && !exempt(at)) report(at, std::string(call.name) + arg + ")");
                }
            const std::string push = "PushStyleVar(ImGuiStyleVar_";
            for (size_t at = text.find(push); at != std::string::npos; at = text.find(push, at + 1)) {
                const std::vector<std::string> args = argumentsAt(text, at + std::strlen("PushStyleVar("));
                if (args.size() < 2 || args[0].find("Rounding") == std::string::npos) continue;
                ++checked;
                if (literalRounding(args[1]) && !exempt(at)) report(at, args[0] + " = " + args[1]);
            }
        }
    std::printf("  %d rounded shapes checked\n", checked);
    CHECK(checked > 50);
    CHECK(offenders == 0);
}

// Node canvas containers (VFX contexts): where a dragged row lands. The index is counted in the list without the row,
// so moving a row down within its own container does not skip a place.
static void testCanvasRowDrop() {
    using me::editor::canvasRowDropIndex;
    const std::vector<float> middles = {10.0f, 30.0f, 50.0f};  // three rows
    CHECK(canvasRowDropIndex(middles, 0.0f, -1) == 0);          // from another container: above the first
    CHECK(canvasRowDropIndex(middles, 20.0f, -1) == 1);
    CHECK(canvasRowDropIndex(middles, 60.0f, -1) == 3);         // at the end
    CHECK(canvasRowDropIndex({}, 5.0f, -1) == 0);               // an empty container
    CHECK(canvasRowDropIndex(middles, 40.0f, 0) == 1);          // the first row moved below the second
    CHECK(canvasRowDropIndex(middles, 60.0f, 0) == 2);          // ... to the end
    CHECK(canvasRowDropIndex(middles, 0.0f, 2) == 0);           // the last row moved to the top
    CHECK(canvasRowDropIndex(middles, 40.0f, 2) == 2);          // dropped where it is: stays
    CHECK(canvasRowDropIndex(middles, 20.0f, 1) == 1);          // the same for a row in the middle
}

// A node canvas measures its nodes at zoom 1 whatever the zoom is: values typed on a node must not slide over the names
// of its inputs when the graph is zoomed out.
static void testCanvasZoomLayout() {
    struct Host : NodeCanvasHost {
        void canvasNodes(std::vector<CanvasNode>& nodes) override {
            CanvasNode n;
            n.id = 1;
            n.title = "Random Range with a long title";
            CanvasPort in;
            in.name = "A long input name";
            in.inlineWidth = 60.0f;
            n.ins.push_back(in);
            nodes.push_back(n);
        }
        void canvasLinks(std::vector<CanvasLink>&) override {}
        void moveNodes(const std::set<CanvasNodeId>&, float, float) override {}
        void bringToFront(CanvasNodeId) override {}
        bool connect(CanvasPin, CanvasPin) override { return false; }
        CanvasPin detachInput(CanvasPin) override { return {}; }
        void deleteLink(const CanvasLink&) override {}
        void disconnectNodes(const std::set<CanvasNodeId>&) override {}
        void deleteNodes(const std::set<CanvasNodeId>&) override {}
        void copyNodes(const std::set<CanvasNodeId>&) override {}
        std::set<CanvasNodeId> paste(float, float) override { return {}; }
        void requestUndo() override {}
        void requestRedo() override {}
        void requestSave() override {}
        void openSearch(float, float, CanvasPin) override {}
    } host;
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;  // (nothing is drawn: no texture is ever made)
    NodeCanvas canvas;
    float width[2] = {}, value[2] = {};  // graph units at zoom 1 and 0.5
    for (int k = 0; k < 2; ++k) {
        CanvasView view;
        view.zoom = k == 0 ? 1.0f : 0.5f;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(1000, 600));
        ImGui::Begin("graph");
        canvas.draw(host, view, false);
        if (const CanvasNodeLayout* l = canvas.layout(1)) {
            width[k] = (l->max.x - l->min.x) / view.zoom;
            value[k] = (l->inValues[0].x - l->min.x) / view.zoom;
        }
        ImGui::End();
        ImGui::EndFrame();
    }
    CHECK(width[0] > 0.0f && std::abs(width[1] - width[0]) < 1.0f);
    CHECK(value[0] > 0.0f && std::abs(value[1] - value[0]) < 1.0f);
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(before);
}

// Fonts of the editor's own UI (Preferences > Appearance): what a font file has inside, the list of a folder, damaged
// files, the saved choice.
static void testFontFiles() {
    namespace fs = std::filesystem;
    const fs::path fonts = fs::path(ME_SOURCE_DIR) / "packages" / "me.graphics" / "fonts";
    const std::vector<FontFace> sans = readFontFile(fonts / "DejaVuSans.ttf"), mono = readFontFile(fonts / "DejaVuSansMono.ttf");
    CHECK(sans.size() == 1 && sans[0].family == "DejaVu Sans" && !sans[0].monospace && !sans[0].bold && !sans[0].italic && sans[0].weight == 400);
    CHECK(mono.size() == 1 && mono[0].family == "DejaVu Sans Mono" && mono[0].monospace);

    std::ifstream in(fonts / "DejaVuSans.ttf", std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    const fs::path folder = fs::temp_directory_path() / "me_editor_tests_fonts";
    std::error_code ec;
    fs::remove_all(folder, ec);
    fs::create_directories(folder / "sub");
    const auto write = [&](const fs::path& name, const std::string& bytes) { std::ofstream(folder / name, std::ios::binary) << bytes; };
    const auto number = [](uint32_t v) { return std::string{static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)}; };
    write("sub/Sans.TTF", data);
    write("copy.ttf", data);
    write("cut.ttf", data.substr(0, data.size() / 2));
    write("text.ttf", "not a font");
    write("empty.otf", "");
    write("huge.ttc", "ttcf" + number(0x00010000) + number(0xFFFFFFFF) + number(0xFFFFFFF0));
    write("readme.txt", data);
    CHECK(readFontFile(folder / "cut.ttf").empty() && readFontFile(folder / "text.ttf").empty() && readFontFile(folder / "empty.otf").empty());
    CHECK(readFontFile(folder / "huge.ttc").empty() && readFontFile(folder / "missing.ttf").empty());
    for (size_t at = 0; at < 12 + 16 * 20; ++at) {  // damaged headers: refused or read, never out of bounds (sanitizers)
        std::string broken = data;
        broken[at] = static_cast<char>(broken[at] ^ 0xFF);
        write("broken.ttf", broken);
        readFontFile(folder / "broken.ttf");
    }
    fs::remove(folder / "broken.ttf");
    fs::copy_file(fonts / "DejaVuSansMono.ttf", folder / "sub" / "Mono.ttf");
    const std::vector<FontFace> list = listFonts({folder, folder / "nothing here"});
    CHECK(list.size() == 2 && list[0].family == "DejaVu Sans" && list[1].family == "DejaVu Sans Mono");  // a family once, by name
    fs::remove_all(folder, ec);

    std::vector<FontFace> faces(3);
    faces[0].bold = true, faces[0].weight = 700;
    faces[1].weight = 300;
    faces[2].weight = 400, faces[2].index = 2;
    CHECK(regularFace(faces)->index == 2 && regularFace({}) == nullptr);
    CHECK(!systemFontFolders().empty());

    const FontChoice choice{"C:/Fonts/a.ttc", 3, "A"};
    CHECK(FontChoice::fromJson(choice.toJson()) == choice);
    CHECK(FontChoice::fromJson(FontChoice{}.toJson()) == FontChoice{} && FontChoice::fromJson("Arial") == FontChoice{});
}

// The curves of a timeline (ui::CurveView) with a mouse: selecting, moving keys between their neighbours, tangents, a
// box, a normalized curve that keeps its scale while a key is dragged.
static void testCurveView() {
    struct Point {
        float x, y, slope;
        bool operator==(const Point&) const = default;
    };
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    std::vector<Point> points;
    bool locked = false;
    ui::CurveView view;
    std::vector<ui::CurveKeyRef> selection;
    ui::CurveView::Result seen;  // everything a gesture reported
    TimelineView axis;
    axis.pxPerSecond = 100.0f;
    const ImVec2 origin(100, 100), size(500, 216);  // 200 pixels of values between the pads
    const auto frame = [&](ImVec2 mouse, bool down) {
        io.AddMousePosEvent(mouse.x, mouse.y);
        io.AddMouseButtonEvent(0, down);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("curves", nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        axis.begin(origin, ImVec2(origin.x + size.x, origin.y + size.y), 5.0);
        ui::CurveView::Curve curve;
        curve.track = 7;
        curve.curve = 1;
        curve.locked = locked;
        curve.keyCount = static_cast<int>(points.size());
        curve.key = [&](int k) {
            const Point& p = points[static_cast<size_t>(k)];
            return ui::CurveView::Key{p.x, p.y, p.slope, p.slope, true};
        };
        curve.evaluate = [&](float) { return points.front().y; };
        ui::CurveView::Edit edit;
        edit.move = [&](const ui::CurveKeyRef& k, float x, float y) { points[static_cast<size_t>(k.key)].x = x, points[static_cast<size_t>(k.key)].y = y; };
        edit.turn = [&](const ui::CurveKeyRef& k, bool, float slope) { points[static_cast<size_t>(k.key)].slope = slope; };
        const ui::CurveView::Result r = view.draw("canvas", axis, 5.0f, {curve}, selection, edit, origin, size);
        seen.moved |= r.moved, seen.turned |= r.turned, seen.finished |= r.finished;
        if (r.clicked) seen.clicked = true, seen.clickedX = r.clickedX;
        ImGui::End();
        ImGui::EndFrame();
    };
    // a press at one place, released at another
    const auto drag = [&](ImVec2 from, ImVec2 to) {
        seen = {};
        frame(from, false);
        frame(from, true);
        frame(ImVec2((from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f), true);
        frame(to, true);
        frame(to, false);
    };
    // values 0..10 fitted with a tenth above and below: 12 units on 200 pixels
    const auto at = [&](float x, float y) { return ImVec2(origin.x + x * 100.0f, origin.y + 208.0f - (y + 1.0f) / 12.0f * 200.0f); };
    const auto reset = [&] {
        points = {{1, 0, 0}, {2, 5, 0}, {3, 5, 0}, {4, 10, 0}};
        selection.clear();
        view.fit();
        frame(ImVec2(0, 0), false);
        frame(ImVec2(0, 0), false);
    };
    const auto ref = [](int key) { return ui::CurveKeyRef{7, 1, key}; };

    reset();
    drag(at(2, 5), at(2.5f, 8));  // one key in time and value
    CHECK(seen.moved && seen.finished && !seen.clicked && selection == std::vector{ref(1)});
    CHECK(std::abs(points[1].x - 2.5f) < 0.02f && std::abs(points[1].y - 8.0f) < 0.05f && points[2] == (Point{3, 5, 0}));

    reset();
    drag(at(2, 5), at(4.8f, 5));  // stops before the next key
    CHECK(points[1].x < points[2].x && points[1].x > 2.99f);

    reset();
    selection = {ref(2), ref(1)};  // two neighbours, picked in any order: they move together, up to the key after them
    drag(at(2, 5), at(2.5f, 5));
    CHECK(std::abs(points[1].x - 2.5f) < 0.02f && std::abs(points[2].x - 3.5f) < 0.02f);
    drag(ImVec2(at(2.5f, 5).x, at(2.5f, 5).y), at(4.9f, 5));
    CHECK(points[1].x < points[2].x && points[2].x < points[3].x);

    reset();
    drag(at(1.5f, 7), at(3.5f, 3));  // a box around the middle keys changes nothing but the selection
    CHECK((selection == std::vector{ref(1), ref(2)}) && !seen.moved && !seen.finished && !seen.clicked);
    drag(at(2.5f, 9), at(2.5f, 9));  // a click on empty space
    CHECK(selection.empty() && seen.clicked && std::abs(seen.clickedX - 2.5f) < 0.02f);

    reset();
    selection = {ref(1)};
    const ImVec2 handle(at(2, 5).x + 50.0f, at(2, 5).y);  // flat: 50 pixels to the right
    drag(handle, ImVec2(handle.x, handle.y - 50.0f));     // 45 degrees up on the screen
    CHECK(seen.turned && seen.finished && !seen.moved && std::abs(points[1].slope - 6.0f) < 0.1f);  // 3 units in half a second

    reset();
    locked = true;
    drag(at(2, 5), at(2.5f, 8));  // selected, not moved
    CHECK(selection == std::vector{ref(1)} && points[1] == (Point{2, 5, 0}));
    locked = false;

    // normalized: 0..10 is drawn as 0..1 (with 0.1 around it); a key dragged past the top must not rescale the curve
    view.normalized = true;
    reset();
    const auto atUnit = [&](float x, float y) { return ImVec2(origin.x + x * 100.0f, origin.y + 208.0f - (y + 0.1f) / 1.2f * 200.0f); };
    drag(atUnit(4, 1), atUnit(4, 1.05f));
    CHECK(std::abs(points[3].y - 10.5f) < 0.06f);

    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(before);
}

// Inspector > Add Component and the Component menu list the component types as a tree: "Game (C#)" with the game's
// groups ([Component(Category = "Combat/Weapons")]), then the engine's groups; no category = "Other". A search
// flattens the tree (name, type name or group path). The category is the editor's only: the schema hash ignores it.
// Undo: a SnapshotUndo stack (steps, names, no empty steps, limit, revision) and the scene's step names. The service's
// routing of Ctrl+Z to windows needs a running editor: editor.exe --self-test undo (build.bat test).
static void testUndoStacks() {
    using nlohmann::json;
    int value = 1;
    int restores = 0;
    SnapshotUndo stack("Test", [&] { return json(value); }, [&](const json& j) {
        value = j.get<int>();
        ++restores;
    }, 3);
    CHECK(std::find(undoService().stacks().begin(), undoService().stacks().end(), &stack) != undoService().stacks().end());
    stack.reset();
    CHECK(!stack.canUndo() && !stack.canRedo());

    value = 2;
    stack.edited("Change \"Speed\"");  // a widget
    stack.changed("Double Speed");      // code names it: wins
    CHECK(stack.pending() && stack.undoCount() == 1 && stack.undoName() == "Double Speed");
    stack.idle();
    CHECK(!stack.pending() && stack.undoCount() == 1 && stack.undoName() == "Double Speed");
    const uint64_t revision = stack.revision();

    stack.changed();  // nothing changed: no step
    stack.commit();
    CHECK(stack.undoCount() == 1 && stack.revision() == revision);

    CHECK(stack.undo() && value == 1 && restores == 1);
    CHECK(stack.canRedo() && stack.redoName() == "Double Speed" && stack.revision() != revision);
    CHECK(stack.redo() && value == 2);
    CHECK(!stack.redo());

    // a new edit after an undo drops what could be redone; at most `limit` steps
    CHECK(stack.undo() && value == 1);
    for (int i = 0; i < 5; ++i) {
        value = 10 + i;
        stack.changed();
        stack.commit();
    }
    CHECK(!stack.canRedo() && stack.undoCount() == 3);
    while (stack.undo()) {}
    CHECK(value == 11);  // the oldest step kept
    CHECK(stack.fingerprint() == "11");

    // forget(): the history starts again on the next bind (here: the next edit)
    stack.forget();
    CHECK(!stack.started() && !stack.canUndo());
    value = 40;
    stack.edited("x");  // no state from before: the history starts here
    CHECK(stack.started() && !stack.pending());

    // the scene's steps carry names: the first explicit one, or a widget's
    EditScene scene;
    scene.resetHistory();
    scene.createEntity("A");
    scene.commit();
    CHECK(scene.undoCount() == 1 && scene.undoName() == tr("Create Entity"));
    scene.nameStep("Change \"Position\"");
    scene.commit();  // no change after the widget's name: it is dropped
    CHECK(scene.undoCount() == 1);
    const EntityId b = scene.createEntity("B");
    scene.markChanged("Spawn Wave");
    scene.commit();
    CHECK(scene.undoName() == "Spawn Wave");
    CHECK(scene.undo() && !scene.world().alive(b) && scene.redoName() == "Spawn Wave");
    CHECK(scene.undoName() == tr("Create Entity"));
}

// A window with a document: a button that changes its data without telling anyone still makes an undo step; one that
// changes nothing (and a file chosen in a combo box) leaves nothing unsaved, so no question comes for nothing.
static void testClicksInDocuments() {
    using nlohmann::json;
    ImGuiContext* before = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280, 720);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    {
        json types = {"Hit", "Parry", "Dodge"};
        json saved;
        AssetDocument document;
        document.bind({.snapshot = [&] { return types; }, .restore = [&](const json& j) { types = j; }, .save = [&](std::string*) {
                           saved = types;
                           return true;
                       }});
        document.opened();
        ImVec2 remove, look;
        const auto frame = [&](ImVec2 mouse, bool down) {
            io.AddMousePosEvent(mouse.x, mouse.y);
            io.AddMouseButtonEvent(0, down);
            ImGui::NewFrame();
            undoService().beginFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::Begin(document.title("Types", "TypesTest").c_str());
            document.handleShortcuts();
            if (ImGui::Button("Remove type...")) types.erase(1);
            remove = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            ImGui::Button("Look");
            look = ImVec2((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
            ImGui::End();
            undoService().endFrame(!ImGui::IsAnyItemActive());
            ImGui::EndFrame();
        };
        const auto click = [&](ImVec2 at) {
            frame(at, false);
            frame(at, false);
            frame(at, true);
            frame(at, false);
        };
        frame(ImVec2(-1, -1), false);
        frame(ImVec2(-1, -1), false);

        click(look);
        CHECK(!document.canUndo() && !document.unsaved());
        click(remove);
        CHECK(types == json({"Hit", "Dodge"}) && document.undoStack().undoCount() == 1 && document.undoStack().undoName() == "Remove type");
        CHECK(document.name() == "Types");
        std::vector<AssetDocument*> unsaved = AssetDocument::allUnsaved();
        CHECK(std::find(unsaved.begin(), unsaved.end(), &document) != unsaved.end());
        CHECK(document.undo() && types == json({"Hit", "Parry", "Dodge"}));
        CHECK(document.redo() && document.save() && saved == json({"Hit", "Dodge"}) && !document.unsaved());

        // a widget that was used and changed nothing: the question is not asked
        document.undoStack().edited("Clip");
        bool ran = false;
        document.guard([&] { ran = true; });
        CHECK(ran && !document.dirty());
        // a change: it waits for the answer
        types.push_back("Block");
        document.changed();
        ran = false;
        document.guard([&] { ran = true; });
        CHECK(!ran && document.dirty());
    }
    CHECK(AssetDocument::all().empty());  // a closed document is forgotten
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(before);
}

static void testDocumentRecovery() {
    namespace fs = std::filesystem;
    using nlohmann::json;
    const fs::path root = fs::temp_directory_path() / "me_document_recovery";
    fs::remove_all(root);
    fs::create_directories(root / "Assets");
    const fs::path file = root / "Assets" / "Door.clip", copies = root / "Library" / "Recovery" / "documents.recovery.json";
    std::ofstream(file) << "{}";
    struct Window {  // one that is always there, or one made for its file
        json data = json::object();
        fs::path shown;
        AssetDocument document;
        Window(const char* kind, bool opens) {
            document.bind({.snapshot = [this] { return data; }, .restore = [this](const json& j) { data = j; }, .save = [](std::string*) { return true; }});
            if (opens) document.recoverable(kind, [this] { return shown; }, [this](const fs::path& f, const json&) { show(f); });
            else document.recoverable(kind, [this] { return shown; });
        }
        void show(const fs::path& f) {
            shown = f;
            data = {{"length", 1}};
            document.opened();
        }
    };
    int seconds = 60;
    std::unique_ptr<Window> graph;
    const auto host = [&] {
        return DocumentRecovery::Host{.projectFolder = [&] { return root; }, .autosaveSeconds = [&] { return seconds; }, .openFile = [&](const fs::path& f) {
                                          graph = std::make_unique<Window>("Graph", false);
                                          graph->show(f);
                                      }};
    };
    {
        DocumentRecovery recovery;
        recovery.setHost(host());
        Window clip("Clip", true), other("Graph", false);
        clip.show(file);
        other.show(file);
        recovery.update(100);
        CHECK(!fs::exists(copies));  // nothing unsaved
        clip.data["length"] = 2;
        clip.document.changed();
        other.data["length"] = 3;
        other.document.changed();
        recovery.update(30);
        CHECK(!fs::exists(copies));
        recovery.update(31);
        CHECK(fs::exists(copies));
        CHECK(other.document.save());  // its copy goes at once: it must not come back over the saved file
        recovery.update(0.1f);
        DocumentRecovery next;
        next.setHost(host());
        CHECK(next.check().size() == 1 && next.found()[0].kind == "Clip" && next.found()[0].state["length"] == 2);
        CHECK(clip.document.save());
        recovery.update(0.1f);
        CHECK(!fs::exists(copies));

        clip.data["length"] = 4;
        clip.document.changed();
        other.data["length"] = 5;
        other.document.changed();
        seconds = 0;  // no copies now and then, but one when the editor crashes
        recovery.update(1000);
        CHECK(!fs::exists(copies));
        recovery.writeCopies();
        CHECK(fs::exists(copies));
    }
    {  // the next start: both windows ask for the same file, each gets its own changes
        DocumentRecovery recovery;
        recovery.setHost(host());
        Window clip("Clip", true);
        CHECK(recovery.check().size() == 2);
        recovery.update(100);
        recovery.removeCopies();  // closed without an answer: asked again
        CHECK(fs::exists(copies) && recovery.check().size() == 2);
        recovery.restore();
        recovery.update(0.1f);
        CHECK(clip.data["length"] == 4 && clip.document.unsaved());
        CHECK(graph && graph->data["length"] == 5 && graph->document.unsaved());
        CHECK(clip.document.undo() && clip.data["length"] == 1);  // back to the file
        CHECK(!fs::exists(copies) && recovery.check().empty());
        graph.reset();
    }
    fs::remove_all(root);
}

// The code editor's scripts are kept too, and what an editor that closed itself for want of use leaves behind.
static void testRecoveryUnused() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_recovery_unused";
    fs::remove_all(root);
    fs::create_directories(root / "Scripts");
    const fs::path script = root / "Scripts" / "Door.cs", other = root / "Scripts" / "Wall.cs";
    const fs::path copies = root / "Library" / "Recovery" / "documents.recovery.json";
    std::ofstream(script) << "class Door {}\n";
    std::ofstream(other) << "class Wall {}\n";
    const auto host = [&](CodeEditor& code) {
        return DocumentRecovery::Host{.projectFolder = [&] { return root; },
                                      .autosaveSeconds = [] { return 60; },
                                      .openFile = [](const fs::path&) {},
                                      .unsavedScripts = [&code] { return code.unsavedFiles(); },
                                      .scriptText = [&code](const fs::path& f) { return code.textOf(f); },
                                      .restoreScript = [&code](const fs::path& f, const std::string& text) { return code.restoreText(f, text); }};
    };
    const std::string changed = "class Door { int open; }\n// zażółć\n";
    {
        CodeEditor code;
        DocumentRecovery recovery;
        recovery.setHost(host(code));
        CHECK(recovery.writeCopies(true) && !fs::exists(copies));  // nothing unsaved: nothing to keep, and that is fine
        CHECK(code.restoreText(script, changed) && code.hasUnsaved());
        recovery.update(61);
        CHECK(fs::exists(copies));  // now and then, as for the windows
        CHECK(code.saveAll());
        recovery.update(0.1f);
        CHECK(!fs::exists(copies));
        std::ofstream(script) << "class Door {}\n";
        CHECK(code.restoreText(script, changed + "// more\n"));
        CHECK(recovery.writeCopies(true) && fs::exists(copies));
    }
    {
        CodeEditor code;
        DocumentRecovery recovery;
        recovery.setHost(host(code));
        CHECK(recovery.check().size() == 1 && recovery.leftUnused() && recovery.filesAreOlder());
        fs::last_write_time(script, fs::last_write_time(copies) + std::chrono::seconds(5));
        CHECK(!recovery.filesAreOlder());  // the file changed since: a question, not an answer
        // nobody answers, another script is changed, and this editor closes itself too: both are asked about next time
        CHECK(code.restoreText(other, "class Wall { int height; }\n"));
        CHECK(!recovery.writeCopies());  // (a crash meanwhile keeps the copies of the question)
        CHECK(recovery.writeCopies(true));
        CHECK(fs::exists(copies.parent_path() / "documents.unanswered.json"));
    }
    {
        CodeEditor code;
        DocumentRecovery recovery;
        recovery.setHost(host(code));
        CHECK(recovery.check().size() == 2);
        recovery.restore();
        CHECK(code.unsavedFiles().size() == 2 && code.textOf(script) == changed + "// more\n" && code.textOf(other) == "class Wall { int height; }\n");
        std::ifstream in(script);
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "class Door {}\n");  // the file is untouched
    }

    // ---- the scene: a file, and the open cells of a streaming map
    Project project;
    project.name = "Test";
    project.root = root;
    int asked = 0;
    const auto setUp = [&](SceneService& scenes) {
        scenes.setHost({.project = [&]() -> const Project* { return &project; }, .playing = [] { return false; }, .autosaveSeconds = [] { return 60; },
                        .opened = {}, .saved = {}, .ask = [&](SceneService::Prompt) { ++asked; }});
    };
    const fs::path sceneFile = root / "Assets" / "Main.scene", cells = root / "Assets" / "World.cells";
    fs::create_directories(root / "Assets");
    SelectionService selection;
    {
        SceneService scenes(selection);
        setUp(scenes);
        scenes.scene().createEntity("Saved");
        CHECK(scenes.scene().saveFile(sceneFile));
        CHECK(scenes.writeRecoveryCopy(true) && !fs::exists(scenes.recoveryFile()));
        scenes.scene().createEntity("Unsaved");
        CHECK(scenes.writeRecoveryCopy(true) && fs::exists(scenes.recoveryFile()));
    }
    {
        SceneService scenes(selection);
        setUp(scenes);
        CHECK(scenes.open(sceneFile) && scenes.checkRecovery(true) && asked == 0);  // back at once, unsaved
        CHECK(scenes.scene().world().entityCount() == 2 && scenes.scene().dirty() && scenes.scene().file() == sceneFile);
        scenes.scene().createEntity("More");
        CHECK(scenes.writeRecoveryCopy(true));
    }
    {
        SceneService scenes(selection);
        setUp(scenes);
        fs::last_write_time(sceneFile, fs::last_write_time(scenes.recoveryFile()) + std::chrono::seconds(5));
        CHECK(scenes.open(sceneFile) && !scenes.checkRecovery(true) && asked == 1 && scenes.recoveryLeftUnused());  // the file is newer
        CHECK(scenes.scene().world().entityCount() == 1);
        // nobody answers, and the scene is changed and saved: the copy the question is about is still there
        scenes.scene().createEntity("Other");
        CHECK(scenes.writeRecoveryCopy() && scenes.save());
        CHECK(!fs::exists(scenes.recoveryFile()) && fs::exists(scenes.recoveryCandidate()));
    }
    {
        SceneService scenes(selection);
        setUp(scenes);
        CHECK(scenes.open(sceneFile) && !scenes.checkRecovery(true) && asked == 2);
        CHECK(scenes.scene().world().entityCount() == 2);
        CHECK(scenes.restoreRecovery() && scenes.scene().world().entityCount() == 3 && scenes.save());
        CHECK(!fs::exists(scenes.recoveryFile()) && !scenes.checkRecovery(true) && asked == 2);
    }
    {
        SceneService scenes(selection);
        setUp(scenes);
        const CellRegion region{{0, 0}, {1, 1}};
        CHECK(scenes.scene().loadCells(cells, 100.0f, &region));
        scenes.scene().createEntity("In a cell");
        CHECK(scenes.writeRecoveryCopy(true));
    }
    {
        SceneService scenes(selection);
        setUp(scenes);
        CHECK(scenes.checkRecovery(true) && scenes.scene().editingCells() && scenes.scene().cellSize() == 100.0f);
        CHECK(scenes.scene().cellRegion() && scenes.scene().cellRegion()->max == (CellCoord{1, 1}));
        CHECK(scenes.scene().world().entityCount() == 1 && scenes.scene().dirty());
        CHECK(scenes.save() && !fs::is_empty(cells));  // back into the map's files
    }
    fs::remove_all(root);
}

static void testUnusedEditor() {
    using Close = UnusedEditor::Close;
    const UnusedEditor::Limits limits;
    CHECK(limits.idle == 10.0 && limits.disconnected == 3.0);
    // Seconds of frames until it closes (0: not within an hour)
    const auto run = [](UnusedEditor& e, const UnusedEditor::Limits& l, bool busy, uint64_t requests, bool left, Close expected) {
        for (int s = 1; s <= 3600; ++s)
            if (const Close c = e.update(1.0, l, busy, requests, left); c != Close::No) return c == expected ? s : -1;
        return 0;
    };
    UnusedEditor e;
    CHECK(run(e, limits, false, 0, false, Close::Idle) == 600);
    e = {};
    CHECK(run(e, limits, false, 0, true, Close::Disconnected) == 180);
    e = {};
    CHECK(run(e, limits, true, 0, true, Close::Idle) == 0);  // a build or a bake runs
    CHECK(run(e, limits, false, 0, false, Close::Idle) == 600);  // counted from its end
    e = {};
    for (int s = 0; s < 599; ++s) e.update(1.0, limits, false, 7, false);
    CHECK(e.update(1.0, limits, false, 8, false) == Close::No && e.idleSeconds() == 0);  // a request
    for (int s = 0; s < 179; ++s) e.update(1.0, limits, false, 8, true);
    CHECK(e.update(1.0, limits, false, 8, false) == Close::No);  // an assistant connected again
    CHECK(run(e, limits, false, 8, true, Close::Disconnected) == 180);
    e = {};
    CHECK(e.update(8 * 3600.0, limits, false, 0, true) == Close::No && e.idleSeconds() <= 2.0);  // the computer slept
    e = {};
    CHECK(run(e, {.idle = 0, .disconnected = 0}, false, 0, true, Close::Idle) == 0);  // never
    CHECK(run(e, {.idle = 0, .disconnected = 1}, false, 0, true, Close::Disconnected) > 0);

    CHECK(LongWork::all().empty());
    {
        LongWork bake("Baking"), second("Baking more");
        bake.running(true);
        bake.running(true);
        second.running(true);
        CHECK(LongWork::all() == (std::vector<std::string>{"Baking", "Baking more"}));
        bake.running(false);
        CHECK(LongWork::all().size() == 1);
    }
    CHECK(LongWork::all().empty());  // the package went away with it
}

static void testComponentTree() {
    struct Weapon {
        int damage;
    };
    struct Ammo {
        int count;
    };
    struct Loot {
        int gold;
    };
    struct Light {
        float intensity;
    };
    auto build = [](const char* weaponCategory) {
        auto reg = std::make_unique<ComponentRegistry>();
        reg->add<Weapon>("Game.Weapon", {ME_FIELD(Weapon, damage, Int, Reliable)});
        reg->add<Ammo>("Game.Ammo", {ME_FIELD(Ammo, count, Int, Reliable)});
        reg->add<Loot>("Game.Loot", {ME_FIELD(Loot, gold, Int, Reliable)});
        reg->add<Light>("MultiEngine.TestLight", {ME_FIELD(Light, intensity, Float, Reliable)});
        reg->setCategory("Game.Weapon", weaponCategory);
        reg->setCategory("Game.Ammo", "Combat/Weapons");
        reg->setCategory("MultiEngine.TestLight", "Rendering/Lights");
        reg->finalize();
        return reg;
    };
    const auto reg = build("Combat/Weapons");
    const ComponentTreeNode tree = componentTree(*reg, {});
    CHECK(tree.groups.size() == 2 && tree.groups[0].key == "game");  // the game first, then the engine's groups
    const ComponentTreeNode& game = tree.groups[0];
    CHECK(game.groups.size() == 2 && game.groups[0].name == "Combat" && game.groups[1].name == "Other");  // "Other" last
    CHECK(game.groups[0].groups.size() == 1 && game.groups[0].groups[0].name == "Weapons" && game.groups[0].groups[0].items.size() == 2);
    CHECK(game.groups[0].groups[0].key == "game/Combat/Weapons");
    CHECK(game.groups[1].items.size() == 1 && game.groups[1].items[0]->name == "Game.Loot");
    bool rendering = false;
    for (const ComponentTreeNode& g : tree.groups)
        if (g.key == "engine/Rendering") rendering = g.groups.size() == 1 && g.groups[0].name == "Lights" && g.groups[0].items.size() == 1;
    CHECK(rendering);
    CHECK(tree.count() == 4);
    // search: by group path too, in tree order
    const std::vector<const ComponentDesc*> weapons = searchComponentTree(tree, "weapons");
    CHECK(weapons.size() == 2 && weapons[0]->name == "Game.Ammo");
    CHECK(searchComponentTree(tree, "loot").size() == 1 && searchComponentTree(tree, "").size() == 4);
    CHECK(componentGroupPath(*weapons[0], false) == "Game (C#) / Combat / Weapons");
    // a filter leaves components out (e.g. those the entity has)
    CHECK(componentTree(*reg, [](const ComponentDesc& d) { return d.name != "Game.Loot"; }).groups[0].groups.size() == 1);
    // moving a component to another group changes nothing the network or saved scenes see
    const auto moved = build("Inventory");
    CHECK(moved->schemaHash() == reg->schemaHash());
    CHECK(reg->get(reg->idOf("Game.Weapon")).category == "Combat/Weapons" && moved->get(moved->idOf("Game.Weapon")).category == "Inventory");
}

// The Scene view's tool palette (ScenePalette.cpp): one active tool, the default, availability, a tool's own
// switch waiting for its callback, a package's tools removed with it (and a failing one switched off).
static void testScenePalette() {
    EditorScenePalette palette;
    palette.setGuard([](const char*, const std::function<void()>& fn) {
        try {
            fn();
            return true;
        } catch (...) {
            return false;
        }
    });
    std::vector<std::string> faulted;
    palette.setFaulted([&](const std::string& owner) { faulted.push_back(owner); });
    std::string log;
    auto tool = [&](const char* id, const char* group) {
        PaletteTool t;
        t.id = id;
        t.group = group;
        t.activate = [&log, id = std::string(id)] { log += "+" + id; };
        t.deactivate = [&log, id = std::string(id)] { log += "-" + id; };
        return t;
    };
    palette.add(tool("move", "Transform"));
    palette.add(tool("rotate", "Transform"));
    palette.setDefault("move");
    palette.activateDefault();
    CHECK(palette.active() == "move");

    bool terrain = false;
    palette.setOwner("pkg");
    PaletteTool sculpt = tool("pkg.sculpt", "Terrain");
    sculpt.available = [&] { return terrain; };
    palette.add(sculpt);
    PaletteTool hop = tool("pkg.hop", "Terrain");
    hop.activate = [&] { palette.activate("rotate"); };  // a switch from inside a callback: after it returned
    palette.add(hop);
    palette.setOwner("editor");

    log.clear();
    CHECK(!palette.activate("pkg.sculpt"));  // not available
    CHECK(palette.active() == "move" && log.empty());
    terrain = true;
    CHECK(palette.activate("pkg.sculpt"));
    CHECK(palette.active() == "pkg.sculpt" && log == "-move+pkg.sculpt");
    CHECK(palette.activate("pkg.sculpt") && log == "-move+pkg.sculpt");  // already active: nothing
    terrain = false;
    palette.update();  // no longer available: back to the default
    CHECK(palette.active() == "move" && log == "-move+pkg.sculpt-pkg.sculpt+move");

    CHECK(palette.activate("pkg.hop"));
    CHECK(palette.active() == "rotate");

    terrain = true;
    palette.activate("pkg.sculpt");
    palette.removeOwner("pkg");  // the package is switched off: its active tool is told, the default comes back
    CHECK(palette.active() == "move");
    CHECK(!palette.activate("pkg.sculpt"));

    PaletteTool broken = tool("bad.tool", "Bad");
    broken.activate = [] { throw std::runtime_error("broken"); };
    palette.setOwner("bad");
    palette.add(broken);
    palette.setOwner("editor");
    palette.activate("bad.tool");
    CHECK(faulted.size() == 1 && faulted[0] == "bad");
    CHECK(palette.active() == "move");
    CHECK(!palette.activate("bad.tool"));
}

// Standard Skin and Layered Lit had one id up to 0.11.0: each has its own now, and a project's materials keep the graph they point at.
void testSkinBesideLayeredLit() {
    namespace fs = std::filesystem;
    using me::AssetDatabase;
    using me::AssetId;
    using me::shadergraph::ensureLayeredLit;
    using me::shadergraph::kLayeredLitId;
    using me::shadergraph::layeredLitId;
    constexpr me::SurfaceType kSkin = me::SurfaceType::Skin;
    const fs::path root = fs::temp_directory_path() / "me_skin_layered_test", shaders = root / "Assets/Shaders";
    const fs::path skinFile = shaders / "Standard Skin.shadergraph", layeredFile = shaders / "Layered Lit.shadergraph";
    std::error_code ec;
    std::string error;
    const auto setId = [](const fs::path& file, AssetId id) {
        fs::path meta = file;
        meta += ".meta";
        std::ofstream(meta, std::ios::binary) << nlohmann::json{{"guid", AssetDatabase::idToString(id)}, {"type", "shader graph"}}.dump();
    };
    const auto write = [&](AssetDatabase& assets, bool skin) { CHECK(skin ? ensureSurfaceGraph(assets, kSkin, &error) : ensureLayeredLit(assets, &error)); };
    // An empty project, or one of an earlier engine: with one of the graphs, which has the id both had.
    enum class Earlier { None, Skin, Layered };
    const auto project = [&](AssetDatabase& assets, Earlier earlier) {
        assets.close();
        fs::remove_all(root, ec);
        fs::create_directories(root / "Assets", ec);
        CHECK(assets.open(root, &error));
        if (earlier == Earlier::None) return;
        write(assets, earlier == Earlier::Skin);
        setId(earlier == Earlier::Skin ? skinFile : layeredFile, kStandardSkinId);
        assets.refresh();
    };
    // Both graphs are in the project and each kind of material points at its own, also after the project was opened again.
    const auto apart = [&](AssetDatabase& assets, const char* skinName = "Standard Skin", const char* layeredName = "Layered Lit") {
        const AssetId skin = surfaceGraphId(assets, kSkin), layered = layeredLitId(assets);
        for (int i = 0; i < 2; ++i) {
            const me::AssetInfo *s = assets.find(skin), *l = assets.find(layered);
            CHECK(skin != layered && s && l && s->path.stem() == skinName && l->path.stem() == layeredName);
            CHECK(surfaceGraphId(assets, kSkin) == skin && layeredLitId(assets) == layered);
            CHECK(surfaceTypeOfGraph(assets, skin) == kSkin && !surfaceTypeOfGraph(assets, layered));
            bool written = false;
            CHECK(ensureSurfaceGraph(assets, kSkin, &error, &written) && ensureLayeredLit(assets, &error, &written) && !written);
            assets.close();
            CHECK(assets.open(root, &error));
        }
    };
    AssetDatabase assets;
    for (const bool skinFirst : {true, false}) {  // a new project
        project(assets, Earlier::None);
        write(assets, skinFirst);
        write(assets, !skinFirst);
        apart(assets);
        CHECK(surfaceGraphId(assets, kSkin) == kStandardSkinId && layeredLitId(assets) == kLayeredLitId);
    }
    project(assets, Earlier::Skin);
    CHECK(surfaceGraphId(assets, kSkin) == kStandardSkinId && surfaceTypeOfGraph(assets, kStandardSkinId) == kSkin);
    write(assets, false);
    apart(assets);
    CHECK(surfaceGraphId(assets, kSkin) == kStandardSkinId);

    project(assets, Earlier::Layered);
    CHECK(layeredLitId(assets) == kStandardSkinId && !surfaceTypeOfGraph(assets, kStandardSkinId));
    write(assets, false);  // (not a second one)
    CHECK(layeredLitId(assets) == kStandardSkinId && !assets.find(kLayeredLitId));
    write(assets, true);
    apart(assets);
    CHECK(layeredLitId(assets) == kStandardSkinId);
    const AssetId skin = surfaceGraphId(assets, kSkin);
    CHECK(assets.remove(layeredFile, &error) && surfaceGraphId(assets, kSkin) == skin && surfaceTypeOfGraph(assets, skin) == kSkin);  // its materials stay

    // renamed: known by its nodes
    project(assets, Earlier::Layered);
    CHECK(assets.move(layeredFile, shaders / "Ground.shadergraph", &error));
    write(assets, true);
    apart(assets, "Standard Skin", "Ground");
    project(assets, Earlier::Skin);
    CHECK(assets.move(skinFile, shaders / "Face.shadergraph", &error));
    write(assets, false);
    apart(assets, "Face");

    // both files with the same id, brought together from two projects: one got a new id, which materials may use by now
    project(assets, Earlier::None);
    write(assets, true);
    write(assets, false);
    setId(skinFile, kStandardSkinId);
    setId(layeredFile, kStandardSkinId);
    assets.refresh();
    const AssetId skinHas = assets.ensure(skinFile), layeredHas = assets.ensure(layeredFile);
    apart(assets);
    CHECK(surfaceGraphId(assets, kSkin) == skinHas && layeredLitId(assets) == layeredHas);
    assets.close();
    fs::remove_all(root, ec);
}

// Standard Lit: written once with its fixed id; an edited file stays as it is.
void testStandardLit() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs::temp_directory_path() / "me_standard_lit_test";
    fs::remove_all(root, ec);
    fs::create_directories(root / "Assets", ec);
    std::string error;
    {
        me::AssetDatabase assets;
        bool created = false;
        CHECK(assets.open(root, &error) && !assets.find(kStandardLitId));
        CHECK(ensureStandardLit(assets, &error, &created) && created);
        created = false;
        CHECK(ensureStandardLit(assets, &error, &created) && !created);
    }
    const fs::path file = root / "Assets/Shaders/Standard Lit.shadergraph";
    CHECK(fs::file_size(file, ec) > 0);
    std::ofstream(file, std::ios::binary) << "{}";
    me::AssetDatabase assets;
    CHECK(assets.open(root, &error) && ensureStandardLit(assets, &error));
    const me::AssetInfo* info = assets.find(kStandardLitId);
    CHECK(info && info->path.filename() == "Standard Lit.shadergraph" && fs::file_size(file, ec) == 2);
    // the graph of an earlier engine, as it was or saved again by the editor (moved nodes, notes): the current one. Changed: kept.
    const auto read = [&] { return nlohmann::json::parse(std::ifstream(file, std::ios::binary)); };
    const auto has = [](const nlohmann::json& graph, const char* reference) {
        for (const auto& p : graph["properties"])
            if (p.value("reference", "") == reference) return true;
        return false;
    };
    for (const char* earlier : kEarlierGraphs) {
        nlohmann::json old = nlohmann::json::parse(earlier);
        CHECK(!has(old, "_OrmMap"));
        old["nodes"][0]["pos"] = {1, 2};
        old["notes"] = nlohmann::json::array();
        std::ofstream(file, std::ios::binary) << old.dump(2);
        bool written = false;
        CHECK(ensureStandardLit(assets, &error, &written) && written && has(read(), "_OrmMap") && has(read(), "_EmissionMap"));
        written = false;
        CHECK(ensureStandardLit(assets, &error, &written) && !written);
        old["properties"][4]["value"][0] = 0.5;
        std::ofstream(file, std::ios::binary) << old.dump(2);
        CHECK(ensureStandardLit(assets, &error, &written) && !written && !has(read(), "_OrmMap"));
    }
    assets.close();
    fs::remove_all(root, ec);

    // the siblings for material types: the properties of Standard Lit and those of the type, each with an id of its own
    {
        fs::create_directories(root / "Assets", ec);
        me::AssetDatabase types;
        CHECK(types.open(root, &error) && surfaceGraphId(types, me::SurfaceType::Standard) == kStandardLitId && !surfaceTypeOfGraph(types, 5));
        const struct {
            me::SurfaceType type;
            const char *file, *property;
        } graphs[] = {{me::SurfaceType::Skin, "Standard Skin", "_Subsurface"},      {me::SurfaceType::Leaves, "Standard Leaves", "_Translucency"},
                      {me::SurfaceType::ClearCoat, "Standard Clear Coat", "_Coat"}, {me::SurfaceType::Cloth, "Standard Cloth", "_SheenColor"},
                      {me::SurfaceType::Glass, "Standard Glass", "_Transmission"}};
        for (const auto& g : graphs) {
            bool written = false;
            CHECK(ensureSurfaceGraph(types, g.type, &error, &written) && written && surfaceTypeOfGraph(types, surfaceGraphId(types, g.type)) == g.type);
            const me::AssetInfo* asset = types.find(surfaceGraphId(types, g.type));
            CHECK(asset && asset->path.stem() == g.file);
            if (!asset) continue;
            const nlohmann::json graph = nlohmann::json::parse(std::ifstream(asset->path, std::ios::binary));
            CHECK(has(graph, g.property) && has(graph, "_BaseMap") && has(graph, "_OrmMap") && graph["settings"].value("surface", "") == surfaceTypeId(g.type));
            written = false;
            CHECK(ensureSurfaceGraph(types, g.type, &error, &written) && !written);
        }
        types.close();
        fs::remove_all(root, ec);
    }

    // numbers that would hide a map
    me::MaterialFile m;
    m.textures["_OrmMap"] = 5;
    setValuesForMaps(m);
    CHECK(m.values.at("_Metallic")[0] == 1.0f && m.values.at("_Smoothness")[0] == 0.0f && !m.values.contains("_EmissionColor"));
    resetValuesForMap(m, "_OrmMap");
    CHECK(m.values.empty());
    m.textures = {{"_EmissionMap", 6}, {"_OrmMap", 5}};
    m.values["_Metallic"] = {0.5f, 0, 0, 0};
    setValuesForMaps(m);
    CHECK(m.values.at("_Metallic")[0] == 0.5f && m.values.at("_EmissionColor")[2] == 1.0f);
}

// What textures are for, by their names
void testTextureNames() {
    struct Case {
        const char* file;
        TextureRole role;
        const char* set;
        bool guess = false;
    };
    const Case cases[] = {
        {"Crate_BaseColor.png", TextureRole::Color, "crate"},
        {"Crate_AlbedoTransparency.tga", TextureRole::Color, "crate"},
        {"brick_wall_nor_gl_4k.jpg", TextureRole::Normal, "brick_wall"},
        {"brick_wall_nor_dx_4k.jpg", TextureRole::NormalDirectX, "brick_wall"},
        {"brick_wall_arm_4k.jpg", TextureRole::Orm, "brick_wall"},
        {"Bricks001_4K-JPG_AmbientOcclusion.jpg", TextureRole::Occlusion, "bricks001"},
        {"Bricks001_4K-JPG_NormalGL.jpg", TextureRole::Normal, "bricks001"},
        {"T_Crate_ORM.png", TextureRole::Orm, "t_crate"},
        {"CrateOcclusionRoughnessMetallic.png", TextureRole::Orm, "crate"},
        {"Crate_MetallicSmoothness.png", TextureRole::MetallicSmoothness, "crate"},
        {"Crate Glossiness Map.png", TextureRole::Smoothness, "crate"},
        {"roughness.png", TextureRole::Roughness, ""},
        {"Crate_Emissive.png", TextureRole::Emission, "crate"},
        {"Scratched metal.png", TextureRole::Metallic, "scratched", true},
        {"Crate_n.png", TextureRole::Normal, "crate", true},
        {"n.png", TextureRole::Unknown, "n"},
        {"Armor.png", TextureRole::Unknown, "armor"},
        {"wood.png", TextureRole::Unknown, "wood"},
    };
    for (const Case& c : cases) {
        const TextureName name = parseTextureName(c.file);
        const bool same = name.role == c.role && name.guess == c.guess && name.set == c.set;
        CHECK(same);
        if (!same) std::printf("  %s: role %d, set '%s', guess %d\n", c.file, static_cast<int>(name.role), name.set.c_str(), name.guess);
    }
}

// Occlusion, roughness and metallic images in one
void testOrmMaps() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_orm_map_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    // a smooth ramp from left to right
    const auto ramp = [&](const char* name, int size, bool alphaToo) {
        std::vector<uint8_t> pixels(static_cast<size_t>(size) * static_cast<size_t>(size) * 4, 255);
        for (int i = 0; i < size * size; ++i)
            for (int c = 0; c < (alphaToo ? 4 : 3); ++c) pixels[static_cast<size_t>(i * 4 + c)] = static_cast<uint8_t>((i % size) * 255 / (size - 1));
        SDL_Surface* s = SDL_CreateSurfaceFrom(size, size, SDL_PIXELFORMAT_RGBA32, pixels.data(), size * 4);
        CHECK(s && SDL_SavePNG(s, (root / name).string().c_str()));
        SDL_DestroySurface(s);
        return root / name;
    };
    OrmSources sources;
    sources.occlusion.file = ramp("small.png", 4, false);
    sources.roughness.file = ramp("large.png", 16, true);
    sources.roughness.channel = 3;
    sources.roughness.invert = true;
    sources.height = OrmSource{root / "large.png"};
    std::string error;
    CHECK(writeOrmMap(sources, root / "orm.png", &error));
    SDL_Surface* loaded = SDL_LoadPNG((root / "orm.png").string().c_str());
    SDL_Surface* s = loaded ? SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32) : nullptr;
    CHECK(s && s->w == 16 && s->h == 16);
    if (s) {
        const auto* pixels = static_cast<const uint8_t*>(s->pixels);
        for (int x = 0; x < 16; ++x) {
            const uint8_t* p = pixels + 7 * s->pitch + x * 4;
            CHECK(p[1] == 255 - x * 255 / 15 && p[2] == 255 && p[3] == x * 255 / 15);
            CHECK(x == 0 || p[0] >= p[-4]);
        }
        CHECK(pixels[0] == 0 && pixels[15 * 4] == 255 && pixels[8 * 4] > 100 && pixels[8 * 4] < 180);
        SDL_DestroySurface(s);
    }
    SDL_DestroySurface(loaded);
    std::ofstream(root / "broken.png") << "not a picture";
    sources.metallic.file = root / "broken.png";
    CHECK(!writeOrmMap(sources, root / "none.png", &error) && error.find("broken.png") != std::string::npos && !fs::exists(root / "none.png"));
    fs::remove_all(root, ec);
}

// A 64-bit Windows library that imports `names`, as small as one can be: the headers, one section, the import table.
std::string windowsLibrary(const std::vector<std::string>& names) {
    std::string data(0x400, '\0');
    const auto put = [&](size_t at, uint32_t v, size_t bytes) {
        if (data.size() < at + bytes) data.resize(at + bytes);
        for (size_t i = 0; i < bytes; ++i) data[at + i] = static_cast<char>(v >> (8 * i) & 0xFF);
    };
    data[0] = 'M';
    data[1] = 'Z';
    put(0x3C, 0x80, 4);
    put(0x80, 0x00004550, 4);      // "PE"
    put(0x84, 0x8664, 2);          // x64
    put(0x86, 1, 2);               // sections
    put(0x94, 240, 2);             // the optional header's size
    put(0x98, 0x20B, 2);           // PE32+
    put(0x98 + 108, 16, 4);        // data directories
    put(0x98 + 120, 0x2000, 4);    // the import table's place in memory
    const size_t section = 0x98 + 240;
    put(section + 8, 0x1000, 4);   // size and place in memory, then in the file
    put(section + 12, 0x2000, 4);
    put(section + 16, 0x1000, 4);
    put(section + 20, 0x400, 4);
    size_t text = (names.size() + 1) * 20;
    for (size_t i = 0; i < names.size(); ++i) {
        put(0x400 + i * 20 + 12, static_cast<uint32_t>(0x2000 + text), 4);
        if (data.size() < 0x400 + text) data.resize(0x400 + text);
        data += names[i] + '\0';
        text = data.size() - 0x400;
    }
    data.resize(0x1400);
    return data;
}

// Where a Web build finds the engine for the browser: in a release's web folder, else in the build folder of the sources.
void testWebEngine() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_web_engine_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto module = [&](const char* folder) {
        fs::create_directories(root / folder, ec);
        for (const char* file : {"dotnet.native.wasm", "MeWebModule.props"}) std::ofstream(root / folder / file) << "x";
    };
    CHECK(!webEngine(root, false).ready() && webEngine(root, false).module == root / "build" / "web" / "module");
    module("build/web-threads/module");
    CHECK(!webEngine(root, false).ready() && webEngine(root, true).ready());
    CHECK(webEngine(root, true).shaders == root / "build" / "web" / "shaders");
    module("web");
    CHECK(webEngine(root, false).ready() && webEngine(root, false).module == root / "web" && webEngine(root, false).shaders == root / "web" / "shaders");
    module("web/threads");
    CHECK(webEngine(root, true).module == root / "web" / "threads");
    fs::remove(root / "web" / "MeWebModule.props", ec);  // (the version of .NET it was linked with: no use without it)
    CHECK(!webEngine(root, false).ready());
    fs::remove_all(root, ec);
}

// What a Windows build of a game lacks is copied, and named when nobody has it
void testLibraryImports() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_library_imports_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    const auto write = [&](const char* file, const std::string& text) {
        fs::create_directories((root / file).parent_path(), ec);
        std::ofstream(root / file, std::ios::binary) << text;
    };
    write("game/Game.exe", windowsLibrary({"me.core.dll", "KERNEL32.dll", "api-ms-win-crt-heap-l1-1-0.dll"}));
    write("game/me.core.dll", windowsLibrary({"MSVCP140.dll", "VCRUNTIME140_THREADS.dll"}));
    write("game/msvcp140.dll", windowsLibrary({}));
    write("game/me.interactions.dll", windowsLibrary({"me.actions.dll", "vendor.dll"}));
    write("game/readme.txt", "not a library");
    write("game/broken.dll", "MZ");
    write("engine/me.actions.dll", windowsLibrary({"me.core.dll", "me.other.dll"}));
    write("plugins/me.other.dll", windowsLibrary({"kernel32.dll"}));
    write("system/kernel32.dll", "");
    write("system/KERNEL32.dll", "");  // (a file system that tells them apart)
    write("system/VCRUNTIME140_THREADS.dll", "");  // Visual Studio put it there: no part of Windows
    CHECK((importedLibraries(root / "game/me.interactions.dll") == std::vector<std::string>{"me.actions.dll", "vendor.dll"}));
    CHECK(importedLibraries(root / "game/broken.dll").empty() && importedLibraries(root / "game/readme.txt").empty() && importedLibraries(root / "none.dll").empty());
    std::vector<std::string> copied;
    const std::vector<std::string> missing =
        completeLibraries(root / "game", {root / "engine", root / "plugins"}, root / "system", [&](const std::string& line) { copied.push_back(line); });
    CHECK((copied == std::vector<std::string>{"me.actions.dll (needed by me.interactions.dll)", "me.other.dll (needed by me.actions.dll)"}));
    CHECK((missing == std::vector<std::string>{"VCRUNTIME140_THREADS.dll (needed by me.core.dll)", "vendor.dll (needed by me.interactions.dll)"}));
    CHECK(fs::exists(root / "game/me.actions.dll") && fs::exists(root / "game/me.other.dll"));
    fs::remove_all(root, ec);
}

// The icon of a game (Project Settings > Player > Icon): the sizes a build makes of one picture
void testGameIcon() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_game_icon_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const auto pixel = [](const IconPicture& p, int x, int y) {
        const uint8_t* c = &p.rgba[static_cast<size_t>(y * p.size + x) * 4];
        return std::vector<int>{c[0], c[1], c[2], c[3]};
    };

    // a picture that is not square: in the middle, between transparent margins
    std::vector<uint8_t> wide(256 * 128 * 4, 0);
    for (size_t i = 0; i < 256 * 128; ++i) {
        wide[i * 4] = 200;
        wide[i * 4 + 1] = 100;
        wide[i * 4 + 2] = 50;
        wide[i * 4 + 3] = 255;
    }
    SDL_Surface* s = SDL_CreateSurfaceFrom(256, 128, SDL_PIXELFORMAT_RGBA32, wide.data(), 256 * 4);
    CHECK(s && SDL_SavePNG(s, (root / "wide.png").string().c_str()));
    SDL_DestroySurface(s);
    IconPicture icon;
    std::string error;
    CHECK(readIcon(root / "wide.png", icon, &error) && icon.size == 256 && icon.rgba.size() == 256 * 256 * 4);
    if (icon.size != 256) return;
    CHECK(pixel(icon, 128, 10)[3] == 0 && pixel(icon, 128, 245)[3] == 0 && (pixel(icon, 0, 128) == std::vector<int>{200, 100, 50, 255}));

    // smaller: averages in which transparent pixels have no color; larger: the edges stay
    const IconPicture dots{2, {255, 0, 0, 255, 0, 255, 0, 0, 0, 255, 0, 0, 255, 0, 0, 255}};
    CHECK((pixel(scaledIcon(dots, 1), 0, 0) == std::vector<int>{255, 0, 0, 128}));
    const IconPicture large = scaledIcon(dots, 8);
    CHECK((pixel(large, 3, 3) == std::vector<int>{255, 0, 0, 255}) && pixel(large, 4, 3)[3] == 0 && pixel(large, 4, 4)[3] == 255);
    CHECK((pixel(scaledIcon(icon, 48), 24, 24) == std::vector<int>{200, 100, 50, 255}));  // (256 / 48 is no whole number)

    CHECK(writeIconPng(scaledIcon(icon, 64), root / "icon.png", &error));
    IconPicture again;
    CHECK(readIcon(root / "icon.png", again, &error) && again.size == 64 && (pixel(again, 32, 32) == std::vector<int>{200, 100, 50, 255}));

    // what a Windows executable stores: a directory that lists the pictures, bitmaps from the bottom row, 256 as a PNG
    IconResources stored;
    CHECK(iconResources(icon, stored, &error));
    CHECK(stored.group.size() == 6 + 14 * stored.images.size() && stored.group[2] == 1 && stored.group[4] == stored.images.size());
    std::set<int> sizes;
    for (size_t i = 0; i < stored.images.size() && stored.group.size() == 6 + 14 * stored.images.size(); ++i) {
        const uint8_t* entry = &stored.group[6 + 14 * i];
        const std::vector<uint8_t>& image = stored.images[i];
        const size_t size = entry[0] ? entry[0] : 256;
        sizes.insert(static_cast<int>(size));
        CHECK(entry[1] == entry[0] && entry[6] == 32 && entry[12] == i + 1);
        CHECK((entry[8] | entry[9] << 8 | entry[10] << 16) == static_cast<int>(image.size()));
        if (size == 256) {
            CHECK(image[1] == 'P' && image[2] == 'N' && image[3] == 'G');
            continue;
        }
        CHECK(image.size() == 40 + size * size * 4 + (size + 31) / 32 * 4 * size && image[0] == 40 && image[4] == size && image[8] == size * 2);
        CHECK(image[40 + 3] == 0);  // the margin
        const uint8_t* middle = &image[40 + (size / 2 * size + size / 2) * 4];
        CHECK(middle[0] == 50 && middle[1] == 100 && middle[2] == 200 && middle[3] == 255);
        const size_t mask = 40 + size * size * 4;
        CHECK(image[mask] == 0xFF && image[mask + size / 2 * ((size + 31) / 32 * 4)] == 0);  // transparent, then opaque
    }
    for (const int size : {16, 32, 48, 256}) CHECK(sizes.count(size) == 1);

    std::ofstream(root / "broken.png") << "not a picture";
    CHECK(!readIcon(root / "broken.png", again, &error) && error.find("broken.png") != std::string::npos);
    CHECK(!readIcon(root / "missing.png", again, &error));

    // in an executable, as the system reads it
#ifdef _WIN32
    wchar_t self[4096] = {};
    GetModuleFileNameW(nullptr, self, 4096);
    const fs::path exe = root / L"Gra \u017B\u00F3\u0142w.exe";
    CHECK(fs::copy_file(self, exe, ec));
    const auto hasManifest = [&] {
        const HMODULE module = LoadLibraryExW(exe.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
        const bool found = module && FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24) /* RT_MANIFEST */);
        if (module) FreeLibrary(module);
        return found;
    };
    const bool manifest = hasManifest();
    CHECK(ExtractIconExW(exe.c_str(), -1, nullptr, nullptr, 0) == 0);
    CHECK(setExecutableIcon(exe, icon, &error));
    CHECK(ExtractIconExW(exe.c_str(), -1, nullptr, nullptr, 0) == 1 && hasManifest() == manifest);
    for (const int size : {16, 48, 256}) {
        HICON shown = nullptr;
        CHECK(PrivateExtractIconsW(exe.c_str(), 0, size, size, &shown, nullptr, 1, 0) == 1 && shown);
        ICONINFO info{};
        if (shown && GetIconInfo(shown, &info)) {
            BITMAP bitmap{};
            CHECK(GetObjectW(info.hbmColor, sizeof bitmap, &bitmap) && bitmap.bmWidth == size);
            DeleteObject(info.hbmColor);
            DeleteObject(info.hbmMask);
        }
        if (shown) DestroyIcon(shown);
    }
    CHECK(!setExecutableIcon(root / "broken.png", icon, &error) && !error.empty());
#elif defined(__APPLE__)
    const fs::path exe = root / "Game";
    CHECK(fs::copy_file("/bin/echo", exe, ec));
    CHECK(setExecutableIcon(exe, icon, &error));
    CHECK(getxattr(exe.string().c_str(), "com.apple.ResourceFork", nullptr, 0, 0, 0) > 0);
#endif

    // the setting: an asset id in Player.json, none by default
    ProjectSettings settings;
    CHECK(settings.player.icon == 0 && settings.toJson()["Player"].value("icon", "?").empty());
    settings.fromJson({{"Player", {{"icon", "00c0ffee00c0ffee"}}}});
    CHECK(settings.player.icon == 0x00c0ffee00c0ffeeull);
    ProjectSettings read;
    read.fromJson(settings.toJson());
    CHECK(read.player.icon == settings.player.icon);
    read.fromJson({{"Player", {{"version", "2"}}}});  // a section without the key keeps it
    CHECK(read.player.icon == settings.player.icon);
    fs::remove_all(root, ec);
}

// A project from an older engine: only the target framework of its scripts changes
void testScriptsFramework() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "me_scripts_framework.props";
    const auto write = [&](const std::string& text) { std::ofstream(file, std::ios::binary) << text; };
    const auto read = [&] {
        std::ifstream in(file, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    };
    std::string from;
    write("<Project>\r\n  <TargetFramework>net8.0</TargetFramework> <!-- net8.0 -->\r\n</Project>\r\n");
    CHECK(updateScriptsFramework(file, 11, &from) && from == "net8.0");
    CHECK(read() == "<Project>\r\n  <TargetFramework>net11.0</TargetFramework> <!-- net8.0 -->\r\n</Project>\r\n");
    CHECK(!updateScriptsFramework(file, 11));  // done already
    for (const char* text : {"<TargetFramework>net12.0</TargetFramework>", "<TargetFramework>$(MyTarget)</TargetFramework>", "<Project />"}) {
        write(text);
        CHECK(!updateScriptsFramework(file, 11) && read() == text);
    }
    std::error_code ec;
    fs::remove(file, ec);
    CHECK(!updateScriptsFramework(file, 11));
}

// `dotnet --list-sdks`: the newest SDK decides, errors of dotnet are no SDK
void testDotNetSdks() {
    DotNetSdks none;
    addSdkLine(none, "'dotnet' is not recognized as an internal or external command,");
    addSdkLine(none, "");
    addSdkLine(none, "42");
    CHECK(none.newest.empty() && !none.enough());

    DotNetSdks old;
    for (const char* line : {"3.1.426 [C:\\Program Files\\dotnet\\sdk]", "7.0.120 [C:\\Program Files\\dotnet\\sdk]"}) addSdkLine(old, line);
    CHECK(old.newest == "7.0.120" && old.newestMajor == 7 && !old.enough());
    CHECK(dotNetSdkProblem(old).find("7.0.120") != std::string::npos);

    DotNetSdks enough = old;
    for (const char* line : {"9.0.100 [/usr/share/dotnet/sdk]", "9.0.321 [/usr/share/dotnet/sdk]", "11.0.100-rc.1 [/usr/share/dotnet/sdk]"}) addSdkLine(enough, line);
    CHECK(enough.newest == "11.0.100-rc.1" && enough.enough());
}

// Newer engine releases: GitHub's answer, what counts as newer, the list of changes, the answer kept in a file.
void testEngineUpdates() {
    const json answer = json::parse(R"([
        {"tag_name": "v0.8.0", "draft": false, "prerelease": false, "published_at": "2027-01-10T12:00:00Z", "body": "- Two\r\n- Three",
         "assets": [{"name": "engine-release.json"}, {"name": "MultiEngine-0.8.0-windows-x64.zip"}, {"name": "MultiEngine-0.8.0-linux-x64.tar.gz"}]},
        {"tag_name": "v0.10.0", "draft": false, "prerelease": false, "published_at": "2027-02-01T12:00:00Z", "body": null,
         "assets": [{"name": "engine-release.json"}, {"name": "MultiEngine-0.10.0-windows-x64.zip"}]},
        {"tag_name": "v0.7.0", "body": "- One", "assets": [{"name": "engine-release.json"}]},
        {"tag_name": "v0.11.0", "draft": true, "assets": [{"name": "engine-release.json"}]},
        {"tag_name": "v0.12.0", "prerelease": true, "assets": [{"name": "engine-release.json"}]},
        {"tag_name": "v0.13.0", "assets": []},
        {"tag_name": "nightly", "assets": [{"name": "engine-release.json"}]},
        {"tag_name": 5}, "text", null
    ])");
    const std::vector<EngineRelease> releases = parseEngineReleases(answer);
    CHECK(releases.size() == 3);
    if (releases.size() != 3) return;
    CHECK(releases[0].version.toString() == "0.10.0" && releases[1].version.toString() == "0.8.0" && releases[2].version.toString() == "0.7.0");
    CHECK(releases[1].date == "2027-01-10" && releases[1].builtFor("linux-x64") && !releases[0].builtFor("linux-x64"));
    CHECK(releases[1].url == "https://github.com/kaybenot/multi-engine/releases/tag/v0.8.0");
    CHECK(parseEngineReleases(json::parse(R"({"message": "API rate limit exceeded"})")).empty());

    CHECK(newerReleases(releases, {0, 7, 0}, "").size() == 2);
    const std::vector<EngineRelease> onLinux = newerReleases(releases, {0, 7, 0}, "linux-x64");  // 0.10.0 has no archive for it
    CHECK(onLinux.size() == 1 && onLinux[0].version.toString() == "0.8.0");
    CHECK(newerReleases(releases, {0, 10, 0}, "").empty());

    const std::vector<std::string> changes = releaseChanges("## Changes\r\n\n- One that\n  goes on\n* Two\nA sentence.\n");
    CHECK((changes == std::vector<std::string>{"Changes", "One that goes on", "Two", "A sentence."}));
    CHECK(releaseChanges("").empty());

    EngineReleaseList list{"https://example.com/releases", 1234, releases, parseEngineRequirements(json::parse(R"({"packageAbi": 60, "requirements": {"dotnet": "12.0"}})"))};
    const EngineReleaseList read = EngineReleaseList::fromJson(json::parse(list.toJson().dump()));
    CHECK(read.source == list.source && read.checkedAt == 1234 && read.releases.size() == 3);
    CHECK(read.requirements.dotnet == "12.0" && read.requirements.packageAbi == 60);
    if (read.releases.size() == 3)
        CHECK(read.releases[1].platforms == releases[1].platforms && read.releases[1].notes == releases[1].notes && read.releases[1].date == releases[1].date);
    CHECK(EngineReleaseList::fromJson(json::parse(R"({"checkedAt": "x", "releases": 3, "manifest": []})")).checkedAt == 0);
}

// The whole check with files in place of GitHub (curl reads file:// URLs), then without them.
void testEngineUpdateCheck() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_engine_update_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    scene::writeJson(dir / "releases.json", json::parse(R"([{"tag_name": "v999.0.0", "published_at": "2030-01-01T00:00:00Z", "body": "- New", "assets":
        [{"name": "engine-release.json"}]}])"));
    scene::writeJson(dir / "v999.0.0" / "engine-release.json", json::parse(R"({"packageAbi": 999, "requirements": {"dotnet": "20.0"}})"));
    const std::string url = pathToUri(dir);
#ifdef _WIN32
    _putenv_s("ME_ENGINE_RELEASES", url.c_str());
#else
    setenv("ME_ENGINE_RELEASES", url.c_str(), 1);
#endif
    const auto finish = [](EngineUpdateCheck& check) {
        for (int i = 0; i < 3000; ++i) {
            if (check.update()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    };
    const std::filesystem::path kept = dir / "user" / "engine-releases.json";
    EngineUpdateCheck first;
    bool told = false;
    first.start(kept, std::chrono::hours(1));
    first.whenDone([&] { told = true; });
    CHECK(finish(first) && told && first.error().empty());
    CHECK(first.newer().size() == 1 && first.list().requirements.dotnet == "20.0" && first.list().requirements.packageAbi == 999);
    CHECK(!first.update());

    std::filesystem::remove(dir / "releases.json", ec);
    EngineUpdateCheck second;  // the kept answer is new enough: nothing is read
    second.start(kept, std::chrono::hours(1));
    CHECK(!second.running() && second.update() && second.newer().size() == 1);
    second.start(kept, std::chrono::seconds(0));  // asked again, without an answer: the last one stays
    CHECK(finish(second) && !second.error().empty() && second.newer().size() == 1);
    std::filesystem::remove_all(dir, ec);
}

std::string readSource(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Every packages/<id>/features.json against the engine: what it names exists, and no setting, volume effect or component
// is missing in it. A new one goes into a feature of its package, or into "notFeatures" when it is none.
void testEngineFeatureLists() {
    namespace fs = std::filesystem;
    const fs::path source = ME_SOURCE_DIR;
    json settings = ProjectSettings().toJson();
    settings["Rendering"] = RenderingSettings().write();
    std::set<std::string> ids, effects, named, components;
    std::string managed;  // the engine's C#
    std::vector<fs::path> code{source / "managed" / "Engine.Managed"};
    std::vector<EngineFeature> features;
    std::vector<std::string> problems;
    for (const auto& entry : fs::directory_iterator(source / "packages")) {
        const std::string package = entry.path().filename().string();
        code.push_back(entry.path() / "Managed");
        FeatureFile file;
        std::string error;
        if (!readFeatureFile(entry.path(), package, file, &error)) {
            if (!error.empty()) problems.push_back(error);
            continue;  // its package.json is its description
        }
        named.insert(file.notFeatures.begin(), file.notFeatures.end());
        for (EngineFeature& f : file.features) {
            if (!ids.insert(f.id).second) problems.push_back(f.id + ": two features have this id");
            for (const std::string& e : f.effects) effects.insert(e.substr(0, e.find('.')));
            named.insert(f.settings.begin(), f.settings.end());
            for (const std::string& c : f.components) named.insert(c.substr(0, c.find('.')));
            features.push_back(std::move(f));
        }
        static const std::regex registration("add<(\\w+)>\\(k\\w+Name");
        std::set<std::string> added;
        std::error_code noSources;  // a package of C# only
        for (const auto& src : fs::recursive_directory_iterator(entry.path() / "src", noSources)) {
            if (src.path().extension() != ".cpp") continue;
            const std::string text = readSource(src.path());
            for (std::sregex_iterator it(text.begin(), text.end(), registration), end; it != end; ++it) added.insert((*it)[1]);
        }
        for (const std::string& c : added)
            if (!named.count(c)) problems.push_back(package + "/features.json: the component " + c + " is in no feature");
        components.insert(added.begin(), added.end());
    }
    for (const fs::path& folder : code) {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (it->is_directory() && (name == "obj" || name == "bin")) it.disable_recursion_pending();
            else if (it->path().extension() == ".cs") managed += readSource(it->path());
        }
    }
    CHECK(features.size() > 50);

    // a setting of a C# page (ProjectSettingsPage): the page and the key are in the C#
    const auto managedSetting = [&](const std::string& path) {
        const size_t dot = path.find('.');
        const std::string section = path.substr(0, dot), key = dot == std::string::npos ? "" : path.substr(dot + 1);
        return !key.empty() && managed.find('"' + key + '"') != std::string::npos &&
               (managed.find("ProjectSettingsPage(\"" + section + "\")") != std::string::npos || managed.find("Section = \"" + section + "\")") != std::string::npos);
    };

    // what a feature names exists
    static const std::regex word("\\w+");
    for (const EngineFeature& f : features) {
        std::vector<std::string> paths = f.settings;
        for (const auto& [path, wanted] : f.on.items()) paths.push_back(path);
        if (!f.choice.empty()) paths.push_back(f.choice);
        for (const std::string& p : paths)
            if (featureSetting(settings, p).is_null() && !managedSetting(p)) problems.push_back(f.id + ": no setting " + p);
        for (const std::string& e : f.effects)
            if ((e.find('.') == std::string::npos ? findEnvironmentEffect(e) : findEnvironmentParam(e)) < 0) problems.push_back(f.id + ": no volume effect " + e);
        for (const std::string& c : f.components)
            if (!components.count(c.substr(0, c.find('.')))) problems.push_back(f.id + ": no component " + c);
        for (const auto* list : {&f.code, &f.playerOption})
            for (const std::string& token : *list)
                for (std::sregex_iterator it(token.begin(), token.end(), word), end; it != end; ++it)
                    if (managed.find(it->str()) == std::string::npos) problems.push_back(f.id + ": no C# " + token);
        for (const std::string& d : f.docs) {
            const size_t slash = d.rfind('/');
            const std::string page = d.substr(slash + 1) + ".md";
            if (!fs::exists(d.starts_with("manual/") ? source / "docs/manual/en" / page : source / d.substr(0, slash) / "Documentation~/en" / page))
                problems.push_back(f.id + ": no page " + d);
        }
        if (f.what.empty() || f.when.empty() || f.cost.empty() || f.what.size() > 260 || f.when.size() > 260 || f.cost.size() > 200)
            problems.push_back(f.id + ": what, when and cost are short texts");
    }

    // nothing of the engine is left out
    for (const EnvironmentEffect& e : environmentEffects())
        if (!effects.count(e.id)) problems.push_back(std::string("the volume effect ") + e.id + " is in no feature");
    auto check = [&](const std::string& prefix, const json& values) {
        for (const auto& [key, value] : values.items())
            if (!named.count(prefix + key)) problems.push_back("the setting " + prefix + key + " is in no feature");
    };
    json rendering = settings["Rendering"];
    check("Player.", settings["Player"]);
    check("quality.", rendering["qualityLevels"][0]);
    check("Rendering.shadows.", rendering["shadows"]);
    rendering.erase("qualityLevels");
    rendering.erase("shadows");
    check("Rendering.", rendering);

    for (const std::string& p : problems) std::printf("  %s\n", p.c_str());
    if (!problems.empty()) std::printf("  Fix it in packages/<id>/features.json: docs/manual/en/05-packages.md, \"What an AI assistant learns about it\".\n");
    CHECK(problems.empty());
}

void testEngineFeatureStates() {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "me_editor_tests_features";
    std::error_code ec;
    fs::remove_all(root, ec);
    auto write = [&](const char* path, const std::string& text) {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path, std::ios::binary) << text;
    };
    write("Assets/Scenes/Main.scene", R"({"version":4,"entities":[{"id":1,"components":{"MultiEngine.Volume":{"profile":")" + AssetDatabase::idToString(0x1234) +
                                          R"("},"MultiEngine.PointLight":{"cookie":"0","castShadows":1}}}]})");
    write("Assets/Volumes/Day.volume", R"({"version":1,"effects":{"ssgi":{"enabled":true},"fog":{"enabled":true,"volumetric":false},"vignette":{"intensity":0},"bloom":{"intensity":0.3,"active":false}}})");
    write("Assets/Volumes/Night.volume", R"({"version":1,"effects":{"clouds":{"enabled":true},"fog":{"enabled":true,"volumetric":true},"depthOfField":{"mode":"Off"}}})");
    write("Assets/broken.scene", "{");
    write("Scripts/Client/Menu.cs", "class Menu { void Shoot() { Decals.Place(m, p, n); GraphicsSettings.ScreenSpaceGI = null; MyRuntimeMeshes.Set(); } }");
    write("Scripts/Client/obj/Generated.cs", "RuntimeMeshes.Set");

    FeatureScan scan;
    scan.root = root;
    scan.profiles = {{0x1234, root / "Assets/Volumes/Day.volume"}, {0x99, root / "Assets/Volumes/Night.volume"}};
    const FeatureUsage usage = scanFeatureUsage(scan);
    CHECK(usage.effects.count("ssgi") && !usage.effects.count("vignette") && !usage.effects.count("bloom"));
    CHECK(usage.idleEffects.count("clouds") && !usage.idleEffects.count("depthOfField") && !usage.effects.count("clouds"));
    CHECK(usage.effects.count("fog") && !usage.effects.count("fog.volumetric") && usage.idleEffects.count("fog.volumetric"));
    CHECK(usage.components.count("PointLight") && usage.components.count("PointLight.castShadows") && !usage.components.count("PointLight.cookie"));
    CHECK(usage.scripts.size() == 1);
    // the scene in the editor counts as it is there, not as its file is
    scan.openFile = root / "Assets/Scenes/Main.scene";
    scan.openScene = json::parse(R"({"entities":[{"components":{"MultiEngine.Decal":{}}}]})");
    const FeatureUsage open = scanFeatureUsage(scan);
    CHECK(open.components.count("Decal") && !open.components.count("PointLight") && open.idleEffects.count("ssgi"));

    FeatureProject project;
    project.settings = {{"Rendering", RenderingSettings().write()}, {"Player", ProjectSettings().toJson()["Player"]}};
    project.enabledPackages = {"me.rendering"};
    auto state = [&](const char* package, const std::string& id, bool details = false) {
        FeatureFile file;
        CHECK(readFeatureFile(fs::path(ME_SOURCE_DIR) / "packages" / package, package, file));
        for (const EngineFeature& f : file.features)
            if (f.id == id) return featureJson(f, project, usage, details);
        CHECK(false);
        return json();
    };
    json f = state("me.rendering", "ssgi", true);
    CHECK(f["state"] == "on" && f["playerCanChoose"] == true && f["usedIn"].size() == 1);
    CHECK(f["settings"].contains("quality.ssgiQuality") && f["volumeEffects"]["ssgi"].contains("enabled"));
    f = state("me.rendering", "volumetricClouds");
    CHECK(f["state"] == "off" && f.contains("why") && !f.contains("settings"));
    CHECK(state("me.rendering", "msaa")["state"] == "off" && state("me.rendering", "antiAliasing")["now"] == "taa");
    CHECK(state("me.rendering", "decals")["state"] == "on" && state("me.rendering", "runtimeMeshes")["state"] == "off");
    CHECK(state("me.rendering", "lampShadows")["state"] == "on" && state("me.rendering", "lightPatterns")["state"] == "off");
    f = state("me.rendering", "frameRateLimit");
    CHECK(f["state"] == "off" && f["playerCanChoose"] == false);

    // a package without a features.json: its package.json says all, on or off
    EngineFeature plain;
    plain.package = "me.rendering";
    CHECK(featureJson(plain, project, usage, false)["state"] == "on");
    plain.package = "me.audio";
    CHECK(featureJson(plain, project, usage, false)["state"] == "off");

    // on in the scene, but the quality level says no
    json& rendering = project.settings["Rendering"];
    CHECK(patchSettings(rendering, json::parse(R"({"qualityLevels":{"*":{"ssgiQuality":0},"High":{"upscaler":"auto"}}})"), {}).empty());
    f = state("me.rendering", "ssgi");
    CHECK(f["state"] == "off" && f["why"][0] == "quality.ssgiQuality is 0");
    // a package that is off, then on without the vendor's files, with them, and on a graphics card that cannot
    f = state("me.upscaling.dlss", "dlss");
    CHECK(f["state"] == "off" && f["needs"].size() == 1);
    project.enabledPackages.push_back("me.upscaling.dlss");
    project.packageProblems["me.upscaling.dlss"] = "not downloaded";
    f = state("me.upscaling.dlss", "dlss");
    CHECK(f["state"] == "unavailable" && f["setUp"] == true && f["needs"][0] == "not downloaded");
    project.packageProblems.clear();
    CHECK(state("me.upscaling.dlss", "dlss")["state"] == "on");
    project.upscalerProblems["dlss"] = "Needs a GeForce RTX card.";
    CHECK(state("me.upscaling.dlss", "dlss")["state"] == "unavailable");
    fs::remove_all(root, ec);
}

// project_settings_set: lists of named objects by name
void testSettingsPatch() {
    const json full = json::parse(R"({"levels":[{"name":"Low","a":1,"b":1},{"name":"High","a":2,"b":2}],"numbers":[1,2],"on":true})");
    json section = json::object();  // nothing saved yet: the defaults are what is changed
    CHECK(patchSettings(section, json::parse(R"({"levels":{"High":{"a":5}}})"), full).empty());
    CHECK(section == json::parse(R"({"levels":[{"name":"Low","a":1,"b":1},{"name":"High","a":5,"b":2}]})"));
    CHECK(patchSettings(section, json::parse(R"({"levels":{"*":{"b":7}},"on":false})"), full).empty());
    CHECK(section == json::parse(R"({"levels":[{"name":"Low","a":1,"b":7},{"name":"High","a":5,"b":7}],"on":false})"));
    const json before = section;
    CHECK(patchSettings(section, json::parse(R"({"levels":{"Medium":{"a":1}}})"), full).find("Low, High") != std::string::npos && section == before);
    CHECK(!patchSettings(section, json::parse(R"({"numbers":{"1":3}})"), full).empty() && section == before);
    CHECK(patchSettings(section, json::parse(R"({"levels":[],"on":null})"), full).empty() && section == json::parse(R"({"levels":[]})"));
}

int main() {
    struct Test {
        const char* name;
        void (*fn)();
    };
    const Test tests[] = {{"tool registry", testRegistry},
                          {"tool arguments and results", testArgsAndResults},
                          {"MCP protocol", testMcpProtocol},
                          {"project layout", testProjectLayout},
                          {"scene folders", testSceneFolders},
                          {"cells of a streaming map", testSceneCells},
                          {"themes", testThemes},
                          {"translation domains", testTranslationDomains},
                          {"new projects by game type", testNewProjectGameTypes},
                          {"presets of new projects", testProjectPresets},
                          {"engine tools for AI assistants (no editor)", testEngineToolsForAi},
                          {"generated part of AGENTS.md", testAiGuideSection},
                          {"feature lists of the packages", testEngineFeatureLists},
                          {"state of features in a project", testEngineFeatureStates},
                          {"changing settings by name", testSettingsPatch},
                          {"project last change (hub)", testProjectLastChange},
                          {"files changed outside the editor", testProjectScan},
                          {"editor tasks, opening a project without a window", testEditorTask},
                          {"rounding comes from the theme", testRoundingFromTheme},
                          {"component groups (Add Component)", testComponentTree},
                          {"undo stacks", testUndoStacks},
                          {"undo of clicks, unsaved documents", testClicksInDocuments},
                          {"recovery copies of the windows that edit a file", testDocumentRecovery},
                          {"recovery of what an unused editor left: scripts, scene, cells", testRecoveryUnused},
                          {"an editor in the background closes for want of use", testUnusedEditor},
                          {"scene tool palette", testScenePalette},
                          {"node canvas: dropping a row into a container", testCanvasRowDrop},
                          {"node canvas: the layout does not depend on the zoom", testCanvasZoomLayout},
                          {"curve view: selecting, moving keys, tangents", testCurveView},
                          {"font files: families, fixed width, damaged files, the list", testFontFiles},
                          {"Standard Lit graph of a project", testStandardLit},
                          {"Standard Skin beside Layered Lit", testSkinBesideLayeredLit},
                          {"textures by their names", testTextureNames},
                          {"ORM maps", testOrmMaps},
                          {"icon of a game", testGameIcon},
                          {"libraries a game build needs", testLibraryImports},
                          {"the engine for the browser", testWebEngine},
                          {".NET SDKs on this computer", testDotNetSdks},
                          {"engine updates", testEngineUpdates},
                          {"engine update check", testEngineUpdateCheck},
                          {"scripts of a project from an older engine", testScriptsFramework}};
    for (const Test& t : tests) {
        const int before = g_failures;
        t.fn();
        std::printf("[ %s ] %s\n", g_failures == before ? " OK " : "FAIL", t.name);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
