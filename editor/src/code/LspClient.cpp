#include "LspClient.h"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstring>

#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;
using Json = nlohmann::json;

// ============================================================================ URIs

std::string pathToUri(const fs::path& path) {
    std::string p = pathToUtf8(path.lexically_normal());
    std::replace(p.begin(), p.end(), '\\', '/');
    std::string out = "file://";
    if (!p.empty() && p[0] != '/') out += '/';  // D:/x -> file:///D:/x
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

fs::path uriToPath(const std::string& uri) {
    std::string p = uri;
    if (p.rfind("file://", 0) == 0) p = p.substr(7);
    // percent-decoding (UTF-8 bytes)
    std::string decoded;
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '%' && i + 2 < p.size() && std::isxdigit(static_cast<unsigned char>(p[i + 1])) && std::isxdigit(static_cast<unsigned char>(p[i + 2]))) {
            decoded += static_cast<char>(std::stoi(p.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else {
            decoded += p[i];
        }
    }
    // /D:/x -> D:/x
    if (decoded.size() >= 3 && decoded[0] == '/' && std::isalpha(static_cast<unsigned char>(decoded[1])) && decoded[2] == ':') decoded.erase(0, 1);
    return pathFromUtf8(decoded).lexically_normal();
}

bool samePath(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    std::wstring x = a.lexically_normal().make_preferred().wstring(), y = b.lexically_normal().make_preferred().wstring();
    if (x.size() != y.size()) return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (std::towlower(x[i]) != std::towlower(y[i])) return false;
    return true;
#else
    return a.lexically_normal() == b.lexically_normal();
#endif
}

// ============================================================================ client

LspClient::LspClient() = default;

LspClient::~LspClient() { stop(); }

bool LspClient::start(const std::string& program, const std::vector<std::string>& args, const fs::path& root, const Json& initializationOptions,
                      std::string* error) {
    stop();
    process_ = std::make_unique<PipeProcess>();
    if (!process_->start(program, args, root, error)) {
        process_.reset();
        state_ = State::Failed;
        return false;
    }
    stopping_ = false;
    errorLines_.clear();
    state_ = State::Starting;
    readerDone_ = false;
    reader_ = std::thread([this] { readLoop(); });
    errorReader_ = std::thread([this] { errorLoop(); });

    Json params = {
        {"processId", nullptr},
        {"rootUri", pathToUri(root)},
        {"rootPath", pathToUtf8(root)},
        {"capabilities",
         {
             {"general", {{"positionEncodings", {"utf-8", "utf-16"}}}},
             {"textDocument",
              {
                  {"synchronization", {{"didSave", true}}},
                  {"completion", {{"completionItem", {{"snippetSupport", true}, {"documentationFormat", {"markdown", "plaintext"}}}}}},
                  {"hover", {{"contentFormat", {"markdown", "plaintext"}}}},
                  {"signatureHelp", {{"signatureInformation", {{"documentationFormat", {"markdown"}}, {"parameterInformation", {{"labelOffsetSupport", true}}}}}}},
                  {"publishDiagnostics", {{"relatedInformation", false}, {"codeDescriptionSupport", true}}},
                  {"semanticTokens", {{"requests", {{"full", true}}}, {"formats", {"relative"}}}},
                  {"rename", {{"prepareSupport", true}}},
              }},
             {"workspace", {{"didChangeWatchedFiles", {{"dynamicRegistration", false}}}}},
         }},
        {"initializationOptions", initializationOptions},
        {"clientInfo", {{"name", "Multi Engine Editor"}}},
    };
    // `initialize` goes out right away; everything else waits for its answer
    int id = nextId_++;
    pending_[id] = [this](const Json& result, const Json* error) {
        if (error || !result.is_object()) {
            logError("C# language server: initialize failed: {}", error ? error->dump() : "no result");
            state_ = State::Failed;
            return;
        }
        capabilities_ = result.value("capabilities", Json::object());
        state_ = State::Ready;
        send({{"jsonrpc", "2.0"}, {"method", "initialized"}, {"params", Json::object()}});
        for (auto& message : beforeReady_) send(message);
        beforeReady_.clear();
    };
    send({{"jsonrpc", "2.0"}, {"id", id}, {"method", "initialize"}, {"params", std::move(params)}});
    return true;
}

void LspClient::stop() {
    if (!process_) return;
    stopping_ = true;
    if (state_ == State::Ready) {
        send({{"jsonrpc", "2.0"}, {"id", nextId_++}, {"method", "shutdown"}, {"params", nullptr}});
        send({{"jsonrpc", "2.0"}, {"method", "exit"}, {"params", nullptr}});
    }
    process_->closeInput();
    if (!process_->wait(1500)) process_->terminate();
    if (reader_.joinable()) reader_.join();
    if (errorReader_.joinable()) errorReader_.join();
    process_.reset();
    pending_.clear();
    beforeReady_.clear();
    {
        std::lock_guard lock(inboxMutex_);
        inbox_.clear();
    }
    state_ = State::Stopped;
}

bool LspClient::crashed() {
    if (!process_ || stopping_) return false;
    if (readerDone_ && state_ != State::Stopped) return true;
    return false;
}

std::string LspClient::errorOutput() const {
    std::string out;
    for (const std::string& line : errorLines_) {
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

int LspClient::request(const std::string& method, Json params, Callback callback) {
    int id = nextId_++;
    if (callback) pending_[id] = std::move(callback);
    Json message = {{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
    if (state_ == State::Ready) send(message);
    else if (state_ == State::Starting) beforeReady_.push_back(std::move(message));
    else pending_.erase(id);
    return id;
}

void LspClient::notify(const std::string& method, Json params) {
    Json message = {{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}};
    if (state_ == State::Ready) send(message);
    else if (state_ == State::Starting) beforeReady_.push_back(std::move(message));
}

void LspClient::cancel(int id) {
    if (pending_.erase(id) && state_ == State::Ready) notify("$/cancelRequest", {{"id", id}});
}

void LspClient::send(const Json& message) {
    if (!process_) return;
    std::string body = message.dump(-1, ' ', false, Json::error_handler_t::replace);
    std::string header = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    if (!process_->write(header.data(), header.size()) || !process_->write(body.data(), body.size())) {
        if (!stopping_) logWarn("C# language server: cannot write to the server");
    }
}

void LspClient::poll(const NotificationHandler& onNotification) {
    std::deque<Json> messages;
    {
        std::lock_guard lock(inboxMutex_);
        messages.swap(inbox_);
    }
    for (Json& message : messages) {
        const bool hasId = message.contains("id") && !message["id"].is_null();
        const bool hasMethod = message.contains("method");
        if (hasMethod && hasId) {
            // a request from the server (configuration, progress, ...): answer with nothing
            send({{"jsonrpc", "2.0"}, {"id", message["id"]}, {"result", nullptr}});
            continue;
        }
        if (hasMethod) {
            if (onNotification) onNotification(message["method"].get<std::string>(), message.value("params", Json()));
            continue;
        }
        if (!hasId || !message["id"].is_number_integer()) continue;
        auto it = pending_.find(message["id"].get<int>());
        if (it == pending_.end()) continue;  // cancelled
        Callback callback = std::move(it->second);
        pending_.erase(it);
        try {
            if (message.contains("error")) callback(Json(), &message["error"]);
            else callback(message.value("result", Json()), nullptr);
        } catch (const std::exception& e) {
            logError("C# language server: handling a response failed: {}", e.what());
        }
    }
}

void LspClient::readLoop() {
    std::string buffer;
    char chunk[16384];
    size_t contentLength = 0;
    bool haveHeader = false;
    while (true) {
        size_t n = process_->readOutput(chunk, sizeof(chunk));
        if (n == 0) break;
        buffer.append(chunk, n);
        while (true) {
            if (!haveHeader) {
                size_t end = buffer.find("\r\n\r\n");
                if (end == std::string::npos) break;
                contentLength = 0;
                size_t pos = 0;
                while (pos < end) {
                    size_t lineEnd = buffer.find("\r\n", pos);
                    std::string line = buffer.substr(pos, lineEnd - pos);
                    if (line.size() > 15 && (line.compare(0, 15, "Content-Length:") == 0 || line.compare(0, 15, "content-length:") == 0))
                        contentLength = static_cast<size_t>(std::stoul(line.substr(15)));
                    pos = lineEnd + 2;
                }
                buffer.erase(0, end + 4);
                haveHeader = true;
            }
            if (buffer.size() < contentLength) break;
            Json message = Json::parse(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(contentLength), nullptr, false);
            buffer.erase(0, contentLength);
            haveHeader = false;
            if (message.is_discarded()) continue;
            std::lock_guard lock(inboxMutex_);
            inbox_.push_back(std::move(message));
        }
    }
    readerDone_ = true;
}

void LspClient::errorLoop() {
    std::string pending;
    char chunk[4096];
    while (true) {
        size_t n = process_->readError(chunk, sizeof(chunk));
        if (n == 0) break;
        pending.append(chunk, n);
        for (size_t nl; (nl = pending.find('\n')) != std::string::npos;) {
            std::string line = pending.substr(0, nl);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty()) {
                logDebug("[C# server] {}", line);
                errorLines_.push_back(line);
                if (errorLines_.size() > 30) errorLines_.pop_front();
            }
            pending.erase(0, nl + 1);
        }
    }
}

}  // namespace me::editor
