#pragma once
// Language Server Protocol client: JSON-RPC over the stdin / stdout of a server process (the
// engine's C# language server, bin/tools/Engine.Tools.dll lsp).
//
// Threads: one reads the server's output, one its error stream (into the log). Everything the
// editor sees — responses (callbacks) and the server's notifications — is handed over in poll(),
// called once per frame on the main thread, so callbacks may touch the UI freely.
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/Platform.h"

namespace me::editor {

// file:///D:/Games/My%20Game/x.cs <-> path
std::string pathToUri(const std::filesystem::path& path);
std::filesystem::path uriToPath(const std::string& uri);
// Same file? (case-insensitive on Windows, after normalizing)
bool samePath(const std::filesystem::path& a, const std::filesystem::path& b);

class LspClient {
public:
    using Json = nlohmann::json;
    // result is null on error; error is null on success
    using Callback = std::function<void(const Json& result, const Json* error)>;
    using NotificationHandler = std::function<void(const std::string& method, const Json& params)>;

    enum class State { Stopped, Starting, Ready, Failed };

    LspClient();
    ~LspClient();

    // Starts the server and sends `initialize` (with UTF-8 positions). Requests made before the
    // server answered are queued and sent once it is ready.
    bool start(const std::string& program, const std::vector<std::string>& args, const std::filesystem::path& root,
               const Json& initializationOptions, std::string* error = nullptr);
    // shutdown + exit, then terminates the process if it does not leave by itself.
    void stop();

    State state() const { return state_; }
    bool ready() const { return state_ == State::Ready; }
    // The process ended (crashed) while it was supposed to run.
    bool crashed();
    // What the server wrote to its error stream, the last lines at most. Call it after stop().
    std::string errorOutput() const;
    const Json& capabilities() const { return capabilities_; }

    // Returns the request id (for cancel()).
    int request(const std::string& method, Json params, Callback callback);
    void notify(const std::string& method, Json params);
    // The callback is dropped and the server asked to stop working on it.
    void cancel(int id);

    // Main thread, every frame: runs callbacks and passes notifications to the handler.
    void poll(const NotificationHandler& onNotification);

private:
    void send(const Json& message);
    void readLoop();
    void errorLoop();

    std::unique_ptr<PipeProcess> process_;
    std::thread reader_;
    std::thread errorReader_;
    std::mutex inboxMutex_;
    std::deque<Json> inbox_;
    std::unordered_map<int, Callback> pending_;
    std::vector<Json> beforeReady_;  // messages waiting for the initialize response
    std::deque<std::string> errorLines_;  // written by errorReader_, read once it is joined
    std::atomic<State> state_{State::Stopped};
    std::atomic<bool> readerDone_{true};
    Json capabilities_;
    int nextId_ = 1;
    bool stopping_ = false;
};

}  // namespace me::editor
