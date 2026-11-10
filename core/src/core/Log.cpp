#include "me/core/Log.h"

#include <atomic>
#include <cstdio>
#include <mutex>

namespace me {
namespace {
std::atomic<LogSink> g_sink{nullptr};
std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
std::mutex g_mutex;

void defaultSink(LogLevel level, std::string_view msg) {
    static const char* names[] = {"debug", "info", "warn", "ERROR"};
    std::lock_guard lock(g_mutex);
    FILE* out = level >= LogLevel::Warn ? stderr : stdout;
    std::fprintf(out, "[%s] %.*s\n", names[static_cast<int>(level)], static_cast<int>(msg.size()), msg.data());
    std::fflush(out);
}
}  // namespace

void setLogSink(LogSink sink) { g_sink = sink; }
void setLogLevel(LogLevel minLevel) { g_level = static_cast<int>(minLevel); }
LogLevel logLevel() { return static_cast<LogLevel>(g_level.load()); }

void logMessage(LogLevel level, std::string_view message) {
    if (static_cast<int>(level) < g_level.load()) return;
    LogSink sink = g_sink.load();
    (sink ? sink : defaultSink)(level, message);
}

}  // namespace me
