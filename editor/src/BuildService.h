#pragma once
// Builds started from the editor (docs/design/architecture-audit.md, stage 6: the services of EditorApp).
//
// Three things are built on worker threads while the editor keeps drawing: the project's C# scripts (dotnet build),
// the game (File > Build: GameBuild.h) and the C++ of project packages (CMake against the engine's SDK). Each is a
// BuildJob: a worker whose result the main thread takes between frames. The service owns the jobs, what a build
// leaves behind (messages, errors, what waits for it) and the game processes started after a build.
//
// What a build consists of and what follows it (loading the new scripts, starting the game) is the editor's
// business: EditorApp starts game and package builds with job.start() and reacts to takeResult().
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "GameBuild.h"
#include "me/editor/Platform.h"

namespace me {
struct Project;
}

namespace me::editor {

// One job at a time on a worker thread. The main thread starts it, asks whether it runs and takes its result once.
class BuildJob {
public:
    BuildJob() = default;
    ~BuildJob() { wait(); }
    BuildJob(const BuildJob&) = delete;
    BuildJob& operator=(const BuildJob&) = delete;

    bool running() const { return state_.load() == kRunning; }
    // Runs `work` on a worker (its return value: succeeded). False when a job runs already. A result nobody took
    // is dropped.
    bool start(std::function<bool()> work);
    // The result of a job that finished since the last call (true: succeeded), once; the worker is joined.
    std::optional<bool> takeResult();
    void wait();     // blocks until the worker is done; its result stays to be taken
    void discard();  // waits and forgets the result (the project closes)

private:
    enum : int { kIdle = 0, kRunning = 1, kSucceeded = 2, kFailed = 3 };
    std::thread thread_;
    std::atomic<int> state_{kIdle};
};

class BuildService {
public:
    using Waiter = std::function<void(bool ok)>;

    // ---- the project's C# scripts
    struct Scripts {
        BuildJob job;
        std::atomic<int> errors{0};  // of the running / last build
        bool lastFailed = false;
        std::atomic<bool> sdkMissing{false};  // the last build did not start: no .NET SDK that can build the scripts
        bool playAfter = false;      // Play was asked for while the build ran: play mode starts when it is done
        // watching the script files (a change starts a build when Preferences say so)
        float pollTimer = 0;
        std::filesystem::file_time_type stamp{};  // the newest file seen; {}: build at the next poll
        std::vector<Waiter> waiters;              // tool calls waiting for the build (scripts_build, play_start)
        void notify(bool ok);                     // runs the waiters (they may add new ones)
        // The compiler's errors and warnings of the last build (the worker adds them).
        std::vector<std::string> messages() const;
        void clearMessages();
        void addMessage(std::string_view line);

    private:
        mutable std::mutex mutex_;
        std::vector<std::string> messages_;
    } scripts;
    // dotnet build of the project's solution; its output goes to the log (errors and warnings also to
    // scripts.messages()). False when a build runs already.
    bool startScripts(const Project& project);

    // ---- the game (File > Build)
    struct Game {
        BuildJob job;
        std::string error;          // why the last build failed
        bool runAfter = false;      // Build And Run: start the server and the clients when it is built
        bool afterScripts = false;  // waits for the script build that runs now
        int target = hostPlatformIndex();  // index into gamePlatforms()
        int built = 0;              // the target of the running / last build (Build Settings may choose another meanwhile)
        bool serverOnly = false;
        bool inBackground = false;  // game_build(background): the next Run starts the game without windows
        std::string addClientGraphics;  // Build Settings: the graphics of the next "+ client"
        std::vector<Waiter> waiters;    // tool calls waiting for the build (game_build)
        void notify(bool ok);
        bool busy() const { return job.running() || afterScripts; }
    } game;

    // ---- C++ of project packages
    struct NativePackages {
        BuildJob job;
        std::atomic<bool> needsRestart{false};  // a package in use was rebuilt next to the loaded library
        std::vector<std::string> building;      // the ids of the running / last build
        std::vector<Waiter> waiters;            // tool calls waiting for the build (packages_build)
        void notify(bool ok);
        // The compiler's errors and warnings of the last build (the worker adds them).
        std::vector<std::string> messages() const;
        void clearMessages();
        void addMessage(std::string_view line);

    private:
        mutable std::mutex mutex_;
        std::vector<std::string> messages_;
    } packages;

    bool anyRunning() const { return scripts.job.running() || game.job.running() || packages.job.running(); }

    // ---- game processes started from the editor (Build And Run, Build Settings)
    struct GameLog {  // the captured output of a game process started in the background
        std::mutex mutex;
        std::deque<std::string> lines;
    };
    struct RunningGame {  // server / client started from the editor
        std::string label;
        std::unique_ptr<ChildProcess> process;
        bool server = false;
        // the background (docs/design/agent-mode.md): no windows; the server's output captured, a client's log file and
        // its automation endpoint (build_client_* tools)
        std::shared_ptr<GameLog> log;
        std::filesystem::path logFile, automationFile;
        int clientIndex = -1;
    };
    std::vector<RunningGame> running;
    void addRunning(RunningGame game);  // (a background client's automation file becomes its endpoint)
    void stopRunning();                 // terminates them all
    // Forgets the processes that exited; onExit(game) for each, before it goes.
    void reapExited(const std::function<void(const RunningGame&)>& onExit);
    // build_client_* (worker threads): the automation files of the running background clients, by client index
    std::map<int, std::filesystem::path> clientEndpoints() const;

private:
    mutable std::mutex endpointsMutex_;
    std::map<int, std::filesystem::path> endpoints_;
};

}  // namespace me::editor
