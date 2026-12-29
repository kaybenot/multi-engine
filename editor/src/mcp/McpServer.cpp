#include "McpServer.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>
#include <future>
#include <random>

#include "me/core/EngineVersion.h"
#include "me/core/Log.h"
#include "me/core/Version.h"
#include "me/editor/Platform.h"

#ifdef _WIN32
#include <process.h>
#define ME_GETPID _getpid
#else
#include <unistd.h>
#define ME_GETPID getpid
#endif

namespace me::editor::mcp {
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string base64(const std::string& in) {
    static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        const uint32_t v = (uint32_t(uint8_t(in[i])) << 16) | (uint32_t(uint8_t(in[i + 1])) << 8) | uint8_t(in[i + 2]);
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += table[(v >> 6) & 63];
        out += table[v & 63];
    }
    if (i < in.size()) {
        uint32_t v = uint32_t(uint8_t(in[i])) << 16;
        if (i + 1 < in.size()) v |= uint32_t(uint8_t(in[i + 1])) << 8;
        out += table[(v >> 18) & 63];
        out += table[(v >> 12) & 63];
        out += i + 1 < in.size() ? table[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string randomId() {
    static std::mutex m;
    static std::mt19937_64 rng{std::random_device{}() ^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())};
    std::lock_guard lock(m);
    char buf[33];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(rng()), static_cast<unsigned long long>(rng()));
    return buf;
}

json rpcError(const json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

json rpcResult(const json& id, json result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; }

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool startsWith(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

// Browsers send Origin: only pages served from this computer (and editor webviews) may talk to us.
bool allowedOrigin(const std::string& origin) {
    if (origin.empty() || origin == "null") return true;
    const std::string o = lower(origin);
    for (const char* ok : {"http://localhost", "https://localhost", "http://127.0.0.1", "https://127.0.0.1", "http://[::1]", "vscode-webview://", "vscode-file://"})
        if (startsWith(o, ok)) {
            const size_t len = std::strlen(ok);
            if (o.size() == len || o[len] == ':' || o[len] == '/' || ok[std::strlen(ok) - 1] == '/') return true;
        }
    return false;
}

// DNS rebinding: a web page's own host name pointed at 127.0.0.1 still sends its own Host.
bool allowedHost(const std::string& host) {
    if (host.empty()) return true;
    const std::string h = lower(host);
    return startsWith(h, "127.0.0.1") || startsWith(h, "localhost") || startsWith(h, "[::1]");
}

const char* kResourcePrefix = "multi-engine://docs/";

}  // namespace

const std::vector<std::string>& McpServer::supportedProtocols() {
    static const std::vector<std::string> versions = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
    return versions;
}

McpServer::McpServer(ToolRegistry& tools, std::string instructions) : tools_(tools), instructions_(std::move(instructions)) {}

McpServer::~McpServer() { stop(); }

bool McpServer::start(uint16_t port, bool tryNext, std::string* error) {
    stop();
    std::string firstError;
    for (int attempt = 0; attempt < (tryNext ? 10 : 1); ++attempt) {
        std::string e;
        if (http_.start(static_cast<uint16_t>(port + attempt), [this](const HttpRequest& r, HttpConnection& c) { handleHttp(r, c); }, &e)) {
            if (attempt > 0) logWarn("MCP: port {} is in use, using {}", port, http_.port());
            seenToolsVersion_ = tools_.version();
            writeDiscovery();
            return true;
        }
        if (firstError.empty()) firstError = e;
    }
    if (error) *error = firstError;
    return false;
}

void McpServer::stop() {
    if (!http_.running()) return;
    removeDiscovery();
    http_.stop();
    std::lock_guard lock(mutex_);
    sessions_.clear();
}

void McpServer::setOptions(Options options) {
    {
        std::lock_guard lock(mutex_);
        options_ = std::move(options);
        ++optionsVersion_;
    }
    ++listVersion_;
    http_.notifyAll();
}

void McpServer::setPrompts(std::vector<Prompt> prompts) {
    std::lock_guard lock(mutex_);
    prompts_ = std::move(prompts);
}

std::vector<McpServer::Prompt> McpServer::loadPrompts(const fs::path& folder) {
    std::vector<Prompt> out;
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(folder, ec))
        if (e.path().extension() == ".md") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    auto trim = [](std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
        size_t start = s.find_first_not_of(" \t");
        return start == std::string::npos ? std::string() : s.substr(start);
    };
    for (const fs::path& file : files) {
        std::ifstream in(file, std::ios::binary);
        Prompt p;
        p.name = file.stem().string();
        std::string line;
        bool header = false, first = true;
        while (std::getline(in, line)) {
            const std::string t = trim(line);
            if (first && t == "---") {
                header = true;
                first = false;
                continue;
            }
            first = false;
            if (header) {
                if (t == "---") {
                    header = false;
                    continue;
                }
                const size_t colon = t.find(':');
                if (colon == std::string::npos) continue;
                const std::string key = trim(t.substr(0, colon)), value = trim(t.substr(colon + 1));
                if (key == "title") p.title = value;
                else if (key == "description") p.description = value;
                else if (key.rfind("arg ", 0) == 0) {
                    PromptArgument a;
                    a.name = trim(key.substr(4));
                    a.description = value;
                    const std::string mark = "(required)";
                    if (a.description.size() >= mark.size() && a.description.compare(a.description.size() - mark.size(), mark.size(), mark) == 0) {
                        a.required = true;
                        a.description = trim(a.description.substr(0, a.description.size() - mark.size()));
                    }
                    p.arguments.push_back(std::move(a));
                }
                continue;
            }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            p.text += line + "\n";
        }
        while (!p.text.empty() && (p.text.back() == '\n' || p.text.front() == '\n')) {
            if (p.text.back() == '\n') p.text.pop_back();
            else p.text.erase(p.text.begin());
        }
        if (!p.text.empty()) out.push_back(std::move(p));
    }
    return out;
}

McpServer::Options McpServer::options() const {
    std::lock_guard lock(mutex_);
    return options_;
}

void McpServer::setDiscoveryFiles(std::vector<fs::path> files, json extra) {
    if (running()) removeDiscovery();
    discoveryFiles_ = std::move(files);
    discoveryExtra_ = std::move(extra);
    if (running()) writeDiscovery();
}

void McpServer::setDiscoveryExtra(json extra) {
    discoveryExtra_ = std::move(extra);
    if (running()) writeDiscovery();
}

void McpServer::writeDiscovery() {
    json j = discoveryExtra_.is_object() ? discoveryExtra_ : json::object();
    j["url"] = url();
    j["port"] = port();
    j["pid"] = ME_GETPID();
    const std::string text = j.dump(2);
    for (const fs::path& file : discoveryFiles_) {
        if (file.empty()) continue;
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        // written next to it and renamed: a reader never sees half a file. A reader that has it open (the stdio bridge
        // looking for editors) can make the rename fail for a moment: again, and in the end written in place.
        const fs::path temp = file.parent_path() / (file.filename().string() + ".tmp" + std::to_string(ME_GETPID()));
        {
            std::ofstream out(temp, std::ios::binary | std::ios::trunc);
            out << text;
        }
        bool renamed = false;
        for (int attempt = 0; attempt < 20 && !renamed; ++attempt) {
            fs::rename(temp, file, ec);
            renamed = !ec;
            if (!renamed) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!renamed) {
            fs::remove(temp, ec);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << text;
        }
    }
}

void McpServer::removeDiscovery() {
    for (const fs::path& file : discoveryFiles_) {
        if (file.empty()) continue;
        // another editor may have written it since: only ours is removed
        std::ifstream in(file);
        const json j = json::parse(in, nullptr, false);
        in.close();
        std::error_code ec;
        if (j.is_object() && j.value("port", 0) == port() && j.value("pid", 0) == static_cast<int>(ME_GETPID())) fs::remove(file, ec);
    }
}

void McpServer::update() {
    const uint64_t v = tools_.version();
    if (v != seenToolsVersion_) {
        seenToolsVersion_ = v;
        ++listVersion_;
        http_.notifyAll();
    }
}

std::vector<McpServer::SessionInfo> McpServer::sessions() const {
    std::lock_guard lock(mutex_);
    std::vector<SessionInfo> out;
    for (const auto& [id, s] : sessions_) out.push_back(s);
    std::sort(out.begin(), out.end(), [](const SessionInfo& a, const SessionInfo& b) { return a.lastSeen > b.lastSeen; });
    return out;
}

bool McpServer::everyoneLeft() const {
    std::lock_guard lock(mutex_);
    bool left = someoneLeft_;
    for (const auto& [id, s] : sessions_) {
        if (s.streaming || !s.streamed) return false;
        left = true;
    }
    return left;
}

std::string McpServer::clientName(const std::string& sessionId) const {
    std::lock_guard lock(mutex_);
    auto it = sessions_.find(sessionId);
    return it == sessions_.end() ? std::string("MCP client") : it->second.client;
}

bool McpServer::allowed(const ToolDesc& tool) const {
    std::lock_guard lock(mutex_);
    if (options_.disabledTools.count(tool.name)) return false;
    return !options_.readOnly || tool.readOnly;
}

// ============================================================================ HTTP

void McpServer::handleHttp(const HttpRequest& req, HttpConnection& conn) {
    const std::string origin = req.header("origin");
    if (!allowedOrigin(origin) || !allowedHost(req.header("host"))) {
        conn.respond({.status = 403, .contentType = "text/plain", .body = "Forbidden: the editor only accepts local clients."});
        return;
    }
    std::vector<std::pair<std::string, std::string>> headers;
    if (!origin.empty()) {
        headers.push_back({"Access-Control-Allow-Origin", origin});
        headers.push_back({"Access-Control-Allow-Headers", "Content-Type, Accept, Authorization, Mcp-Session-Id, Mcp-Protocol-Version, Last-Event-ID"});
        headers.push_back({"Access-Control-Expose-Headers", "Mcp-Session-Id"});
        headers.push_back({"Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS"});
    }
    if (req.method == "OPTIONS") {
        conn.respond({.status = 204, .contentType = "text/plain", .body = {}, .headers = headers});
        return;
    }
    const bool endpoint = req.path == "/mcp" || req.path == "/mcp/";
    if (!endpoint) {
        if (req.method == "GET" && req.path == "/") {
            conn.respond({.status = 200,
                          .contentType = "text/plain; charset=utf-8",
                          .body = "Multi Engine editor - MCP server (Model Context Protocol).\nEndpoint: " + url() + "\n",
                          .headers = headers});
        } else {
            conn.respond({.status = 404, .contentType = "text/plain", .body = "Not found: the MCP endpoint is /mcp", .headers = headers});
        }
        return;
    }
    const std::string sessionId = req.header("mcp-session-id");
    if (sessionId.size() > 128) {
        conn.respond({.status = 400, .contentType = "text/plain", .body = "Bad session id", .headers = headers});
        return;
    }
    if (req.method == "GET") {
        if (lower(req.header("accept")).find("text/event-stream") == std::string::npos) {
            conn.respond({.status = 405, .contentType = "text/plain", .body = "GET opens an event stream (Accept: text/event-stream)", .headers = headers});
            return;
        }
        stream(req, conn, sessionId);
        return;
    }
    if (req.method == "DELETE") {
        {
            std::lock_guard lock(mutex_);
            if (sessions_.erase(sessionId)) someoneLeft_ = true;
        }
        conn.respond({.status = 200, .contentType = "text/plain", .body = {}, .headers = headers});
        return;
    }
    if (req.method != "POST") {
        conn.respond({.status = 405, .contentType = "text/plain", .body = "Use POST, GET or DELETE", .headers = headers});
        return;
    }
    const json message = json::parse(req.body, nullptr, false);
    if (message.is_discarded()) {
        conn.respond({.status = 400, .body = rpcError(nullptr, -32700, "Parse error: the body is not JSON").dump(), .headers = headers});
        return;
    }
    {
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(sessionId); it != sessions_.end()) it->second.lastSeen = std::chrono::system_clock::now();
    }
    std::string created;
    const json answer = handleMessage(message, sessionId, &created);
    if (!created.empty()) headers.push_back({"Mcp-Session-Id", created});
    if (answer.is_null()) {
        conn.respond({.status = 202, .contentType = "application/json", .body = {}, .headers = headers});
        return;
    }
    conn.respond({.status = 200, .contentType = "application/json", .body = answer.dump(-1, ' ', false, json::error_handler_t::replace), .headers = headers});
}

void McpServer::stream(const HttpRequest&, HttpConnection& conn, const std::string& sessionId) {
    std::vector<std::pair<std::string, std::string>> headers;
    if (!sessionId.empty()) headers.push_back({"Mcp-Session-Id", sessionId});
    if (!conn.beginStream("text/event-stream", headers)) return;
    auto setStreaming = [&](bool on) {
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(sessionId); it != sessions_.end()) {
            SessionInfo& s = it->second;
            s.streams += on ? 1 : -1;
            s.streaming = s.streams > 0;
            s.streamed = true;
        }
    };
    setStreaming(true);
    uint64_t sent = listVersion_.load();
    conn.write(": connected\n\n");
    auto lastWrite = std::chrono::steady_clock::now();
    while (!conn.stopping()) {
        http_.wait(1000);
        if (conn.stopping()) break;
        const uint64_t now = listVersion_.load();
        if (now != sent) {
            sent = now;
            const json note{{"jsonrpc", "2.0"}, {"method", "notifications/tools/list_changed"}};
            if (!conn.write("event: message\ndata: " + note.dump() + "\n\n")) break;
            lastWrite = std::chrono::steady_clock::now();
        } else if (std::chrono::steady_clock::now() - lastWrite > std::chrono::seconds(20)) {
            if (!conn.write(": keep-alive\n\n")) break;  // also finds out when the client has gone
            lastWrite = std::chrono::steady_clock::now();
        }
    }
    setStreaming(false);
}

// ============================================================================ JSON-RPC

json McpServer::handleMessage(const json& message, const std::string& sessionId, std::string* createdSession) {
    if (message.is_array()) {  // a batch (protocol 2025-03-26)
        if (message.empty()) return rpcError(nullptr, -32600, "Invalid request: empty batch");
        json answers = json::array();
        for (const json& m : message) {
            json a = handleOne(m, sessionId, createdSession);
            if (!a.is_null()) answers.push_back(std::move(a));
        }
        return answers.empty() ? json() : answers;
    }
    return handleOne(message, sessionId, createdSession);
}

json McpServer::handleOne(const json& message, const std::string& sessionId, std::string* createdSession) {
    if (!message.is_object()) return rpcError(nullptr, -32600, "Invalid request");
    const bool hasId = message.contains("id") && !message["id"].is_null();
    const json id = hasId ? message["id"] : json();
    if (!message.contains("method")) return json();  // a response to us (we never ask): nothing to do
    if (!message["method"].is_string()) return hasId ? rpcError(id, -32600, "Invalid request: no method") : json();
    const std::string method = message["method"].get<std::string>();
    const json params = message.contains("params") && message["params"].is_object() ? message["params"] : json::object();
    if (!hasId) return json();  // notifications (initialized, cancelled, ...): nothing to answer

    if (method == "initialize" || method == "tools/call" || method == "resources/read" || method == "prompts/get") ++requests_;

    try {
        if (method == "initialize") {
            const std::string requested = params.value("protocolVersion", std::string());
            const auto& versions = supportedProtocols();
            const std::string version = std::find(versions.begin(), versions.end(), requested) != versions.end() ? requested : versions.front();
            SessionInfo s;
            s.id = randomId();
            const json info = params.value("clientInfo", json::object());
            s.client = info.value("name", std::string("MCP client"));
            if (const std::string v = info.value("version", std::string()); !v.empty()) s.client += " " + v;
            s.protocol = version;
            s.started = s.lastSeen = std::chrono::system_clock::now();
            {
                std::lock_guard lock(mutex_);
                if (sessions_.size() > 64) {  // forget the oldest (clients that never said goodbye)
                    auto oldest = std::min_element(sessions_.begin(), sessions_.end(),
                                                   [](const auto& a, const auto& b) { return a.second.lastSeen < b.second.lastSeen; });
                    sessions_.erase(oldest);
                }
                sessions_[s.id] = s;
            }
            if (createdSession) *createdSession = s.id;
            logInfo("MCP: {} connected (protocol {})", s.client, version);
            return rpcResult(id, {{"protocolVersion", version},
                                  {"capabilities", {{"tools", {{"listChanged", true}}}, {"resources", {{"listChanged", false}}}, {"prompts", {{"listChanged", false}}}, {"logging", json::object()}}},
                                  {"serverInfo", {{"name", "multi-engine"}, {"title", "Multi Engine editor"}, {"version", kEngineVersion}}},
                                  {"instructions", instructions_}});
        }
        if (method == "ping") return rpcResult(id, json::object());
        if (method == "tools/list") return rpcResult(id, {{"tools", listTools()}});
        if (method == "tools/call") {
            if (!params.contains("name") || !params["name"].is_string()) return rpcError(id, -32602, "Invalid params: 'name' is required");
            const std::string name = params["name"].get<std::string>();
            if (!tools_.find(name)) return rpcError(id, -32602, "Unknown tool: " + name);
            return rpcResult(id, callTool(params, sessionId));
        }
        if (method == "resources/list") {
            const ToolResult r = tools_.callAndWait("docs_list", json::object(), clientName(sessionId));
            json list = json::array();
            if (r.structured.is_object())
                for (const json& p : r.structured.value("pages", json::array()))
                    list.push_back({{"uri", kResourcePrefix + p.value("id", std::string())},
                                    {"name", p.value("id", std::string())},
                                    {"title", p.value("title", std::string())},
                                    {"mimeType", "text/markdown"}});
            return rpcResult(id, {{"resources", std::move(list)}});
        }
        if (method == "resources/read") {
            const std::string uri = params.value("uri", std::string());
            if (!startsWith(uri, kResourcePrefix)) return rpcError(id, -32002, "Resource not found: " + uri);
            const ToolResult r = tools_.callAndWait("docs_read", {{"id", uri.substr(std::strlen(kResourcePrefix))}}, clientName(sessionId));
            if (r.isError) return rpcError(id, -32002, r.joinedText());
            return rpcResult(id, {{"contents", json::array({{{"uri", uri}, {"mimeType", "text/markdown"}, {"text", r.joinedText()}}})}});
        }
        if (method == "resources/templates/list") return rpcResult(id, {{"resourceTemplates", json::array()}});
        if (method == "prompts/list") {
            json list = json::array();
            std::lock_guard lock(mutex_);
            for (const Prompt& p : prompts_) {
                json args = json::array();
                for (const PromptArgument& a : p.arguments) args.push_back({{"name", a.name}, {"description", a.description}, {"required", a.required}});
                list.push_back({{"name", p.name}, {"title", p.title}, {"description", p.description}, {"arguments", std::move(args)}});
            }
            return rpcResult(id, {{"prompts", std::move(list)}});
        }
        if (method == "prompts/get") {
            const std::string name = params.value("name", std::string());
            const json values = params.value("arguments", json::object());
            std::lock_guard lock(mutex_);
            for (const Prompt& p : prompts_) {
                if (p.name != name) continue;
                std::string text = p.text;
                for (const PromptArgument& a : p.arguments) {
                    std::string value;
                    if (values.contains(a.name) && values[a.name].is_string()) value = values[a.name].get<std::string>();
                    else if (values.contains(a.name)) value = values[a.name].dump();
                    if (value.empty() && a.required) return rpcError(id, -32602, "Invalid params: argument '" + a.name + "' is required");
                    const std::string key = "{{" + a.name + "}}";
                    for (size_t at; (at = text.find(key)) != std::string::npos;) text.replace(at, key.size(), value);
                }
                return rpcResult(id, {{"description", p.description},
                                      {"messages", json::array({{{"role", "user"}, {"content", {{"type", "text"}, {"text", text}}}}})}});
            }
            return rpcError(id, -32602, "Invalid params: unknown prompt '" + name + "'");
        }
        if (method == "logging/setLevel") return rpcResult(id, json::object());
        if (method == "completion/complete") return rpcResult(id, {{"completion", {{"values", json::array()}}}});
        return rpcError(id, -32601, "Method not found: " + method);
    } catch (const std::exception& e) {
        return rpcError(id, -32603, std::string("Internal error: ") + e.what());
    }
}

json McpServer::listTools() const {
    json list = json::array();
    for (const auto& tool : tools_.list()) {
        if (!allowed(*tool)) continue;
        json annotations{{"title", tool->title.empty() ? tool->name : tool->title}, {"readOnlyHint", tool->readOnly}, {"openWorldHint", false}};
        if (!tool->readOnly) annotations["destructiveHint"] = tool->destructive;
        list.push_back({{"name", tool->name},
                        {"title", tool->title.empty() ? tool->name : tool->title},
                        {"description", tool->description},
                        {"inputSchema", tool->input.schema()},
                        {"annotations", std::move(annotations)}});
    }
    return list;
}

json McpServer::callTool(const json& params, const std::string& sessionId) {
    const std::string name = params["name"].get<std::string>();
    const json arguments = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
    auto tool = tools_.find(name);
    auto toContent = [](const ToolResult& r) {
        json content = json::array();
        for (const ToolContent& c : r.content) {
            if (c.kind == ToolContent::Kind::Image) content.push_back({{"type", "image"}, {"data", base64(c.data)}, {"mimeType", c.mimeType}});
            else content.push_back({{"type", "text"}, {"text", c.text}});
        }
        if (content.empty()) content.push_back({{"type", "text"}, {"text", r.isError ? "Failed." : "Done."}});
        return json{{"content", std::move(content)}, {"isError", r.isError}};
    };
    if (!tool) return toContent(ToolResult::error("Unknown tool: " + name));
    if (!allowed(*tool)) {
        const bool readOnly = options().readOnly;
        return toContent(ToolResult::error(readOnly && !tool->readOnly
                                               ? "The editor is in read-only mode for AI assistants: '" + name + "' would change the project. The user can allow changes in Window > AI Assistants (MCP)."
                                               : "'" + name + "' is switched off in the editor (Window > AI Assistants (MCP))."));
    }
    {
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(sessionId); it != sessions_.end()) ++it->second.calls;
    }
    auto promise = std::make_shared<std::promise<ToolResult>>();
    auto future = promise->get_future();
    tools_.call(name, arguments, clientName(sessionId), [promise](ToolResult r) { promise->set_value(std::move(r)); });
    // the registry answers on its own timeout; this is only a safety net
    const auto limit = std::chrono::milliseconds(static_cast<int64_t>((std::max(tool->timeoutSeconds, 1.0f) + 10.0f) * 1000.0f));
    if (future.wait_for(limit) != std::future_status::ready) return toContent(ToolResult::error("The editor did not answer in time."));
    return toContent(future.get());
}

}  // namespace me::editor::mcp
