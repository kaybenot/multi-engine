#pragma once
// The editor's MCP server (Model Context Protocol, https://modelcontextprotocol.io): lets AI
// assistants (Claude Code, Claude Desktop through the stdio bridge, Cursor, VS Code, ...) use
// the editor's tools (ToolRegistry: the editor's own and those of the enabled packages) and
// read the documentation as resources.
//
// Transport: "Streamable HTTP" on http://127.0.0.1:<port>/mcp (this computer only):
//   POST  JSON-RPC requests -> JSON answers (one per request, or an array for a batch)
//   GET   an event stream for server notifications (the tool list changed)
//   DELETE ends a session
// Clients that only speak stdio use `Engine.Tools mcp`, which forwards stdin/stdout here.
//
// Tool calls wait on the connection's own thread; the tools themselves run where the registry
// puts them (usually the editor's main thread, between frames).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/net/HttpServer.h"
#include "me/editor/EditorTools.h"

namespace me::editor::mcp {

inline constexpr uint16_t kDefaultPort = 47100;

class McpServer {
public:
    struct Options {
        bool readOnly = false;               // only tools marked read-only are offered
        std::set<std::string> disabledTools; // switched off in the AI window
    };
    struct SessionInfo {
        std::string id;
        std::string client;    // "claude-code 2.1.3"
        std::string protocol;  // negotiated protocol version
        std::chrono::system_clock::time_point started, lastSeen;
        int calls = 0;
        bool streaming = false;  // has an open notification stream
        int streams = 0;         // how many (a client that connects again: the old one is noticed later)
        bool streamed = false;   // had one at some time: that it has none now means the client is gone
    };

    // A ready-made request the client offers to the user (Claude Code shows them as slash
    // commands: /mcp__multi-engine__<name>). {{argument}} in the text is replaced on prompts/get.
    struct PromptArgument {
        std::string name;
        std::string description;
        bool required = false;
    };
    struct Prompt {
        std::string name;  // "new_feature"
        std::string title;
        std::string description;
        std::vector<PromptArgument> arguments;
        std::string text;
    };

    McpServer(ToolRegistry& tools, std::string instructions);
    ~McpServer();

    // Starts on `port` (if busy and tryNext: the next free one of a few). Writes the discovery file.
    bool start(uint16_t port, bool tryNext, std::string* error);
    void stop();
    bool running() const { return http_.running(); }
    uint16_t port() const { return http_.port(); }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(port()) + "/mcp"; }

    void setOptions(Options options);
    Options options() const;

    void setPrompts(std::vector<Prompt> prompts);
    // Prompts from <folder>/*.md: a front matter block between "---" lines with "title:",
    // "description:" and one "arg <name>: <description>" line per argument ("(required)" at the
    // end makes it required), then the text. The file name is the prompt's name.
    static std::vector<Prompt> loadPrompts(const std::filesystem::path& folder);
    // Where the running server is written for the stdio bridge (and removed on stop): the editor's user folder
    // (mcp.json) and its file in the list of running editors (instances/<pid>.json, docs/design/agent-mode.md).
    // `extra` goes into every file (engine, project, background, ...); setDiscoveryExtra rewrites them.
    void setDiscoveryFile(std::filesystem::path file, nlohmann::json extra) { setDiscoveryFiles({std::move(file)}, std::move(extra)); }
    void setDiscoveryFiles(std::vector<std::filesystem::path> files, nlohmann::json extra);
    void setDiscoveryExtra(nlohmann::json extra);

    // Main thread, every frame: tells connected clients when the tool list changed.
    void update();

    std::vector<SessionInfo> sessions() const;

    // How many requests clients made that use the editor (tool calls, documents, a new connection; not pings or lists).
    uint64_t requests() const { return requests_.load(); }
    // Clients were connected and all of them have gone: they said goodbye (DELETE) or their notification stream ended. A
    // client that never opened a stream counts as still there: nothing tells when it goes.
    bool everyoneLeft() const;

    // The JSON-RPC part, without HTTP (tests): one message or a batch in, the answer out
    // (null when there is nothing to answer, e.g. only notifications).
    nlohmann::json handleMessage(const nlohmann::json& message, const std::string& sessionId, std::string* createdSession);

    static const std::vector<std::string>& supportedProtocols();

private:
    void handleHttp(const HttpRequest& req, HttpConnection& conn);
    void stream(const HttpRequest& req, HttpConnection& conn, const std::string& sessionId);
    nlohmann::json handleOne(const nlohmann::json& message, const std::string& sessionId, std::string* createdSession);
    nlohmann::json callTool(const nlohmann::json& params, const std::string& sessionId);
    nlohmann::json listTools() const;
    bool allowed(const ToolDesc& tool) const;
    std::string clientName(const std::string& sessionId) const;
    void writeDiscovery();
    void removeDiscovery();

    ToolRegistry& tools_;
    std::string instructions_;
    HttpServer http_;
    mutable std::mutex mutex_;
    Options options_;
    std::map<std::string, SessionInfo> sessions_;
    bool someoneLeft_ = false;  // a client ended its session
    std::atomic<uint64_t> requests_{0};
    std::vector<Prompt> prompts_;
    std::atomic<uint64_t> listVersion_{0};  // tools_.version() + options changes, as last announced
    uint64_t optionsVersion_ = 0;
    uint64_t seenToolsVersion_ = 0;
    std::vector<std::filesystem::path> discoveryFiles_;
    nlohmann::json discoveryExtra_;
};

}  // namespace me::editor::mcp
