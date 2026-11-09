#pragma once
// Git for the open project, through the git command line (whatever `git` is on PATH, with
// its credential helpers — e.g. Git Credential Manager signs in to GitHub in the browser).
// Commands run on a worker thread one after another; results are applied on the main thread
// in update(), so the UI never waits for git.
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace me::editor {

struct GitChange {
    std::string path;      // relative to the repository root, '/' separators
    char index = ' ';      // porcelain XY: staged status
    char worktree = ' ';   // working tree status ('?' = untracked)
    char code() const { return index == '?' ? '?' : (worktree != ' ' ? worktree : index); }  // M A D R ?
};

struct GitLogLine {
    std::string graph;  // "* | \\" part drawn by git
    std::string hash;   // empty for graph-only lines
    std::string refs;   // "HEAD -> main, origin/main"
    std::string subject;
    std::string author;
    std::string date;
};

struct GitState {
    bool available = false;    // git found on this machine
    bool isRepo = false;
    std::filesystem::path top;  // repository root (may be above the project folder)
    std::string branch;
    std::string upstream;       // e.g. origin/main ("" if none)
    int ahead = 0, behind = 0;
    std::string remoteUrl;      // origin
    bool hasCommits = false;
    std::vector<GitChange> changes;
    std::vector<GitLogLine> log;
    std::vector<std::string> branches;
};

class GitClient {
public:
    using Done = std::function<void(bool ok, const std::string& output)>;

    GitClient();
    ~GitClient();

    void open(const std::filesystem::path& projectRoot);
    void close();
    bool isOpen() const { return !root_.empty(); }

    // Runs `git <args>` in the project folder after anything queued before. onDone runs on the
    // main thread (in update()). The state is refreshed afterwards.
    void run(std::vector<std::string> args, std::string label, Done onDone = {});
    // Several commands as one step: stops at the first failure.
    void runSequence(std::vector<std::vector<std::string>> commands, std::string label, Done onDone = {});
    void refresh();
    // A command in another folder (e.g. "clone" from the project hub, with no project open).
    void runIn(const std::filesystem::path& dir, std::vector<std::string> args, std::string label, Done onDone = {});
    // Any other program (e.g. the GitHub CLI) on the same worker; the state is refreshed after.
    void runProgram(std::string commandLine, std::string label, Done onDone = {});

    void update();  // main thread: applies results and runs callbacks
    bool busy() const;
    const GitState& state() const { return state_; }
    const std::string& lastOutput() const { return lastOutput_; }
    const std::string& currentLabel() const { return label_; }

    // Change status of a file or folder (by absolute path): 0 if unchanged.
    char statusOf(const std::filesystem::path& absolute) const;

    // Writes text to a file under Library/ and returns its path (commit messages).
    std::filesystem::path writeTemp(const std::string& name, const std::string& text) const;

    // Runs any command line synchronously and returns its exit code + output (worker use).
    static int exec(const std::string& commandLine, std::string& output);
    static std::string quote(const std::string& arg);

private:
    struct Job {
        std::filesystem::path dir;  // empty = the project
        std::vector<std::vector<std::string>> commands;
        std::string label;
        Done onDone;
        bool refreshOnly = false;
        uint64_t generation = 0;
        std::string program;  // runProgram: a full command line instead of git commands  // project the job belongs to (results of a closed project are dropped)
    };
    struct Result {
        Job job;
        bool ok = false;
        std::string output;
        bool hasState = false;
        GitState state;
    };

    void worker();
    GitState readState(const std::filesystem::path& root) const;
    std::string commandLine(const std::vector<std::string>& args, const std::filesystem::path& dir) const;
    void rebuildStatusIndex();

    std::filesystem::path root_;
    GitState state_;
    std::unordered_map<std::string, char> statusIndex_;  // generic absolute path -> code (files and parent folders)
    std::string lastOutput_;
    std::string label_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;
    std::vector<Result> results_;
    bool running_ = false;
    bool stop_ = false;
    bool refreshQueued_ = false;
    uint64_t generation_ = 0;
    std::thread thread_;
};

// Turns a project folder into a repository: .gitignore / .gitattributes from the engine's
// project template (if missing), `git init -b main`, optionally a first commit of everything.
void initRepository(GitClient& git, const std::filesystem::path& projectRoot, const std::filesystem::path& engineDir, bool commit);

}  // namespace me::editor
