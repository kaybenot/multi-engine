#pragma once
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>

#include "me/core/Log.h"

namespace me::editor {

// Collects engine and C# log lines for the console panel (and still echoes them to stdout).
class LogBuffer {
public:
    struct Line {
        LogLevel level;
        std::string text;
        uint64_t seq = 0;  // 1, 2, 3, ... for the whole session (readers ask for "lines after N")
    };

    // One per process: defined in me.editor (EditorApp.cpp), not inline, so the executable that
    // installs the sink and the library that shows the console share it.
    static LogBuffer& instance();

    void install() { setLogSink(&LogBuffer::sink); }
    void uninstall() { setLogSink(nullptr); }

    template <class F>
    void forEach(F&& f) {
        std::lock_guard lock(mutex_);
        for (const Line& l : lines_) f(l);
    }
    void clear() {
        std::lock_guard lock(mutex_);
        lines_.clear();
    }
    size_t version() const { return version_; }
    uint64_t lastSeq() {
        std::lock_guard lock(mutex_);
        return seq_;
    }

private:
    static void sink(LogLevel level, std::string_view message) {
        LogBuffer& b = instance();
        {
            std::lock_guard lock(b.mutex_);
            b.lines_.push_back({level, std::string(message), ++b.seq_});
            while (b.lines_.size() > 5000) b.lines_.pop_front();
            ++b.version_;
        }
        static const char* names[] = {"debug", "info", "warn", "ERROR"};
        std::printf("[%s] %.*s\n", names[static_cast<int>(level)], static_cast<int>(message.size()), message.data());
    }

    std::mutex mutex_;
    std::deque<Line> lines_;
    size_t version_ = 0;
    uint64_t seq_ = 0;
};

}  // namespace me::editor
