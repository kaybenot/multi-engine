// Tests of the editor's tool registry (me/editor/EditorTools.h) and the MCP server's JSON-RPC
// handling (editor/src/mcp/McpServer.h), without a window: tools are plain functions here and
// the "main thread" is this test's loop calling pump().
#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include <nlohmann/json.hpp>

#include "ToolRegistryImpl.h"
#include "mcp/McpServer.h"

using namespace me;
using namespace me::editor;
using nlohmann::json;

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond)                                                                   \
    do {                                                                              \
        ++g_checks;                                                                   \
        if (!(cond)) {                                                                \
            ++g_failures;                                                             \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                             \
    } while (0)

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

    json call = send({{"jsonrpc", "2.0"}, {"id", 5}, {"method", "tools/call"}, {"params", {{"name", "math_add"}, {"arguments", {{"a", 1}, {"b", 2}}}}}}, session);
    CHECK(call["id"] == 5);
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

int main() {
    struct Test {
        const char* name;
        void (*fn)();
    };
    const Test tests[] = {{"tool registry", testRegistry}, {"tool arguments and results", testArgsAndResults}, {"MCP protocol", testMcpProtocol}};
    for (const Test& t : tests) {
        const int before = g_failures;
        t.fn();
        std::printf("[ %s ] %s\n", g_failures == before ? " OK " : "FAIL", t.name);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
