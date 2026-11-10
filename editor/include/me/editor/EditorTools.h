#pragma once
// Editor tools: named operations with JSON arguments and a text / JSON / image result that
// programs outside the editor can call. The MCP server (package me.mcp) offers them to AI
// assistants (Claude, Cursor, VS Code, ...), but nothing here is tied to MCP: a tool is just
// "a name, a description, the shape of its arguments and a function".
//
// The editor registers its own tools (scene, components, assets, scripts, play mode, builds,
// console, screenshots of the scene view, documentation) and every package adds the ones for
// what it does in EditorPackage::registerTools():
//
//   void registerTools(ToolRegistry& tools) override {
//       tools.add({
//           .name = "physics_raycast",
//           .title = "Raycast",
//           .description = "Casts a ray in the edited scene and returns the first collider it hits.",
//           .input = ToolSchema()
//                        .vec3("origin", "Start point (world units, metres)", true)
//                        .vec3("direction", "Direction (normalized for you)", true)
//                        .number("maxDistance", "How far to look (default 1000)"),
//           .readOnly = true,
//           .handler = [this](const ToolArgs& args, ToolCall&) {
//               Hit hit = raycast(args.vec3("origin"), args.vec3("direction"), args.number("maxDistance", 1000));
//               return ToolResult::json({{"hit", hit.entity != 0}, {"entity", hit.entity}, {"distance", hit.distance}});
//           },
//       });
//   }
//
// A package's tools are removed when it is switched off. Tools of C# code (packages and the
// game's own scripts) are written with [EditorTool] in C# (MultiEngine.Editor.EditorToolAttribute)
// and appear here after every script build.
//
// Threads: handlers run on the main thread by default, between frames, so they may use
// everything the editor and EditorContext offer. A slow tool (database, network, git) sets
// `thread = ToolThread::Worker` and must then touch only thread-safe things.
// A tool that needs a few frames (a screenshot, waiting for a build) calls ToolCall::defer()
// and finishes the call later with ToolReply::finish().
//
// Names: letters, digits, '_' and '-', at most 64 characters, prefixed with the area
// ("scene_", "git_", "db_"). Descriptions are for an AI that knows nothing about the engine:
// say what the tool does, units, what it returns and when to use it instead of another tool.
// Errors: throw ToolError("what is wrong and how to fix it") or return ToolResult::error().
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Math.h"

namespace me::editor {

// JSON Schema of a tool's arguments (an object with named properties), built in code.
class ToolSchema {
public:
    ToolSchema();

    ToolSchema& string(const char* name, const char* description, bool required = false);
    ToolSchema& integer(const char* name, const char* description, bool required = false);
    ToolSchema& number(const char* name, const char* description, bool required = false);
    ToolSchema& boolean(const char* name, const char* description, bool required = false);
    // A string from a fixed list.
    ToolSchema& choice(const char* name, const char* description, std::vector<std::string> values, bool required = false);
    // [x, y, z] (3 numbers).
    ToolSchema& vec3(const char* name, const char* description, bool required = false);
    // An array of strings / integers / objects.
    ToolSchema& stringArray(const char* name, const char* description, bool required = false);
    ToolSchema& integerArray(const char* name, const char* description, bool required = false);
    // Any JSON object (described in `description`), e.g. component values.
    ToolSchema& object(const char* name, const char* description, bool required = false);
    // Anything else: a property with a schema of one's own.
    ToolSchema& property(const char* name, nlohmann::json schema, bool required = false);
    // A whole schema written elsewhere (e.g. generated from C# parameters).
    static ToolSchema fromJson(nlohmann::json schema);

    const nlohmann::json& schema() const { return schema_; }

private:
    ToolSchema& add(const char* name, nlohmann::json schema, bool required);
    nlohmann::json schema_;
};

// Thrown by a handler: the call ends with this message as an error the caller can read (and
// fix, so say what was expected).
class ToolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// JSON as tools return it: compact, lists of objects one object per line.
std::string compactJson(const nlohmann::json& value);

// The arguments of a call, with typed getters. A missing required argument or a wrong type
// throws ToolError naming the argument.
class ToolArgs {
public:
    explicit ToolArgs(nlohmann::json args);

    bool has(const char* name) const;
    std::string string(const char* name) const;
    std::string string(const char* name, const std::string& fallback) const;
    int64_t integer(const char* name) const;
    int64_t integer(const char* name, int64_t fallback) const;
    double number(const char* name) const;
    double number(const char* name, double fallback) const;
    bool boolean(const char* name, bool fallback) const;
    Vec3 vec3(const char* name) const;
    Vec3 vec3(const char* name, Vec3 fallback) const;
    std::vector<std::string> strings(const char* name) const;  // missing = empty
    // The argument as JSON (null when missing).
    const nlohmann::json& get(const char* name) const;
    const nlohmann::json& all() const { return args_; }

private:
    nlohmann::json args_;
};

// What a tool returns: content blocks (text, images) and, optionally, the same data as JSON
// (structured content, for clients that read it).
struct ToolContent {
    enum class Kind { Text, Image };
    Kind kind = Kind::Text;
    std::string text;      // Text
    std::string data;      // Image: the file's bytes (not base64)
    std::string mimeType;  // Image: "image/png", ...
};

struct ToolResult {
    std::vector<ToolContent> content;
    nlohmann::json structured;  // null = none
    bool isError = false;

    static ToolResult text(std::string text);
    // The value as compact JSON text (lists of objects one per line; floats with 7 digits) +
    // structured content (objects only).
    static ToolResult json(const nlohmann::json& value);
    static ToolResult error(std::string message);
    static ToolResult image(std::string bytes, std::string mimeType, std::string caption = {});

    ToolResult& addText(std::string text);
    ToolResult& addImage(std::string bytes, std::string mimeType);
    // All text blocks joined (logs, tests).
    std::string joinedText() const;
};

// A deferred call's answer: keep it (copyable) and call finish() once, from any thread.
class ToolReply {
public:
    ToolReply() = default;
    explicit ToolReply(std::function<void(ToolResult)> finish);
    void finish(ToolResult result) const;
    bool finished() const;
    explicit operator bool() const { return state_ != nullptr; }

private:
    struct State;
    std::shared_ptr<State> state_;
};

// One call while its handler runs.
class ToolCall {
public:
    ToolCall(std::string tool, std::string caller, ToolReply reply) : tool_(std::move(tool)), caller_(std::move(caller)), reply_(std::move(reply)) {}

    const std::string& tool() const { return tool_; }
    const std::string& caller() const { return caller_; }  // "Claude Code 2.1", "test", ...
    // Keeps the call open after the handler returns (its return value is ignored then): the
    // answer is given later with ToolReply::finish() (the caller waits up to the tool's timeout).
    ToolReply defer() {
        deferred_ = true;
        return reply_;
    }
    bool deferred() const { return deferred_; }

private:
    std::string tool_;
    std::string caller_;
    ToolReply reply_;
    bool deferred_ = false;
};

using ToolHandler = std::function<ToolResult(const ToolArgs& args, ToolCall& call)>;

enum class ToolThread : uint8_t {
    Main,    // between frames, on the editor's thread (default)
    Worker,  // on a thread of its own (slow work that only touches thread-safe things)
};

struct ToolDesc {
    std::string name;         // "scene_list_entities"
    std::string title;        // "List entities": short, for people
    std::string description;  // for the AI: what, units, result, when to use it
    ToolSchema input;
    ToolThread thread = ToolThread::Main;
    bool readOnly = false;     // changes nothing (lets clients run it without asking)
    bool destructive = false;  // may delete or overwrite work (files, commits, database rows)
    float timeoutSeconds = 60;  // the caller gives up after this long (deferred tools: set it)
    ToolHandler handler;
    std::string package;  // who added it ("editor", "me.physics", "csharp"): filled in by the registry
};

// A finished call, for the activity log of the MCP window.
struct ToolCallRecord {
    uint64_t id = 0;
    std::string tool;
    std::string caller;
    std::string arguments;  // JSON, shortened
    std::string summary;    // first line of the result, shortened
    bool ok = true;
    float milliseconds = 0;
    std::chrono::system_clock::time_point when;
};

class ToolRegistry {
public:
    virtual ~ToolRegistry() = default;

    // Adds a tool (replaces one with the same name). Invalid names are refused with a log line.
    virtual void add(ToolDesc tool) = 0;
    virtual void remove(const std::string& name) = 0;

    // Copies of the descriptions, sorted by name (any thread).
    virtual std::vector<std::shared_ptr<const ToolDesc>> list() const = 0;
    virtual std::shared_ptr<const ToolDesc> find(const std::string& name) const = 0;
    // Changes whenever tools are added or removed (any thread).
    virtual uint64_t version() const = 0;

    // Runs a tool from any thread; `done` gets the result exactly once (on some thread),
    // also for unknown tools, errors and timeouts.
    virtual void call(const std::string& name, nlohmann::json arguments, std::string caller, std::function<void(ToolResult)> done) = 0;
    // The same, waiting for the result (not on the main thread: main-thread tools would never run).
    ToolResult callAndWait(const std::string& name, nlohmann::json arguments, std::string caller = "local");

    // The last finished calls, newest last (any thread).
    virtual std::vector<ToolCallRecord> recentCalls() const = 0;
};

}  // namespace me::editor
