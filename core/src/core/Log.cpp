#include "me/core/Log.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace me {
namespace {
std::atomic<LogSink> g_sink{nullptr};
std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
std::mutex g_mutex;
thread_local const char* t_context = nullptr;  // LogContext
FILE* g_file = nullptr;                         // setLogFile (under g_mutex)

void defaultSink(LogLevel level, std::string_view msg) {
    static const char* names[] = {"debug", "info", "warn", "ERROR"};
    std::lock_guard lock(g_mutex);
    FILE* out = level >= LogLevel::Warn ? stderr : stdout;
    std::fprintf(out, "[%s] %.*s\n", names[static_cast<int>(level)], static_cast<int>(msg.size()), msg.data());
    std::fflush(out);
    if (g_file) {
        std::fprintf(g_file, "[%s] %.*s\n", names[static_cast<int>(level)], static_cast<int>(msg.size()), msg.data());
        std::fflush(g_file);  // a crash right after still leaves the line
    }
}
}  // namespace

bool setLogFile(const char* utf8Path) {
    std::lock_guard lock(g_mutex);
    if (g_file) std::fclose(g_file);
    g_file = nullptr;
    if (!utf8Path || !*utf8Path) return true;
#ifdef _WIN32
    // UTF-8 path: the folder of a game may have any name
    const std::filesystem::path path(std::u8string(reinterpret_cast<const char8_t*>(utf8Path)));
    g_file = _wfopen(path.c_str(), L"w");
#else
    g_file = std::fopen(utf8Path, "w");
#endif
    return g_file != nullptr;
}

void setLogSink(LogSink sink) { g_sink = sink; }
void setLogLevel(LogLevel minLevel) { g_level = static_cast<int>(minLevel); }
LogLevel logLevel() { return static_cast<LogLevel>(g_level.load()); }

void logMessage(LogLevel level, std::string_view message) {
    if (static_cast<int>(level) < g_level.load()) return;
    LogSink sink = g_sink.load();
    // (C# code names its world itself: "[Dungeon#2] ..." is not prefixed twice)
    if (t_context && !(message.size() > 2 && message[0] == '[' && message.substr(1).starts_with(t_context) &&
                       message.substr(1 + std::char_traits<char>::length(t_context)).starts_with("]"))) {
        const std::string prefixed = std::string("[") + t_context + "] " + std::string(message);
        (sink ? sink : defaultSink)(level, prefixed);
        return;
    }
    (sink ? sink : defaultSink)(level, message);
}

LogContext::LogContext(const char* name) : previous_(t_context) { t_context = name; }
LogContext::~LogContext() { t_context = previous_; }

}  // namespace me
