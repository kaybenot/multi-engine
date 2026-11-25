#pragma once
// The editor's ToolRegistry (me/editor/EditorTools.h): tools by name with their owner (the
// editor, a package, C#), a queue of calls for the main thread, worker threads for slow tools,
// timeouts and the log of recent calls.
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "me/editor/EditorTools.h"

namespace me::editor {

class EditorToolRegistry final : public ToolRegistry {
public:
    // Runs `fn` so that a crash or an exception in it does not take the editor down (EditorApp::guard).
    using Guard = std::function<bool(const char* what, const std::function<void()>& fn)>;

    EditorToolRegistry();
    ~EditorToolRegistry() override;

    void setGuard(Guard guard) { guard_ = std::move(guard); }
    // Called (on the caller's thread) when a call was queued for the main thread: wakes a main loop that
    // waits between frames (the editor in the background, docs/design/agent-mode.md).
    void setWake(std::function<void()> wake) { wake_ = std::move(wake); }
    // When the last call came in (any tool), and how many are queued or running now.
    std::chrono::steady_clock::time_point lastCallTime() const { return lastCall_.load(); }
    size_t pendingCalls() const;
    // Tools added from now on belong to `owner` (a package id; "editor" by default).
    void setOwner(std::string owner);
    // Removes every tool of `owner` (package switched off): fails its queued calls and waits for
    // its worker calls to end (their code is about to go away).
    void removeOwner(const std::string& owner);

    // Main thread, once per frame: runs the queued main-thread calls, ends timed-out calls.
    void pump();
    // The editor is closing: every pending call fails, new calls are refused, workers are joined.
    void shutdown();

    // ---- ToolRegistry
    void add(ToolDesc tool) override;
    void remove(const std::string& name) override;
    std::vector<std::shared_ptr<const ToolDesc>> list() const override;
    std::shared_ptr<const ToolDesc> find(const std::string& name) const override;
    uint64_t version() const override { return version_.load(); }
    void call(const std::string& name, nlohmann::json arguments, std::string caller, std::function<void(ToolResult)> done) override;
    std::vector<ToolCallRecord> recentCalls() const override;

    static bool validName(const std::string& name);
    // The tool running on the main thread now (empty: none): what it changes is an undo step named after it.
    const std::string& running() const { return running_; }

private:
    std::string running_;
    using Clock = std::chrono::steady_clock;
    struct Queued {
        std::shared_ptr<const ToolDesc> tool;
        nlohmann::json arguments;
        std::string caller;
        ToolReply reply;
    };
    struct Deadline {
        ToolReply reply;
        Clock::time_point at;
        std::string tool;
    };
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
        std::string owner;
    };

    void run(const ToolDesc& tool, const nlohmann::json& arguments, const std::string& caller, const ToolReply& reply, bool mainThread);
    void record(ToolCallRecord r);
    void joinFinishedWorkers(bool all, const std::string* owner = nullptr);

    mutable std::mutex mutex_;
    std::map<std::string, std::shared_ptr<const ToolDesc>> tools_;
    std::atomic<uint64_t> version_{1};
    std::string owner_ = "editor";
    std::vector<Queued> queue_;
    std::vector<Deadline> deadlines_;
    std::vector<Worker> workers_;
    std::deque<ToolCallRecord> records_;
    uint64_t nextRecord_ = 1;
    bool closed_ = false;
    Guard guard_;
    std::function<void()> wake_;
    std::atomic<Clock::time_point> lastCall_{Clock::time_point{}};
};

}  // namespace me::editor
