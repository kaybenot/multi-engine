#pragma once
#include <format>
#include <string_view>

namespace me {

enum class LogLevel : int { Debug = 0, Info = 1, Warn = 2, Error = 3 };

// The editor (or a game) can redirect all engine logs, e.g. into a console panel.
using LogSink = void (*)(LogLevel level, std::string_view message);

void setLogSink(LogSink sink);       // nullptr = default (stdout/stderr)
void setLogLevel(LogLevel minLevel);
LogLevel logLevel();
void logMessage(LogLevel level, std::string_view message);

// While it exists, what this thread logs starts with "[name] ": the code of a map instance logs
// "[Dungeon_Crypt#2] ...". Scopes nest (the innermost wins); `name` must outlive the scope.
class LogContext {
public:
    explicit LogContext(const char* name);
    ~LogContext();
    LogContext(const LogContext&) = delete;
    LogContext& operator=(const LogContext&) = delete;

private:
    const char* previous_;
};

template <class... A>
void logDebug(std::format_string<A...> fmt, A&&... args) {
    if (logLevel() <= LogLevel::Debug) logMessage(LogLevel::Debug, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void logInfo(std::format_string<A...> fmt, A&&... args) {
    if (logLevel() <= LogLevel::Info) logMessage(LogLevel::Info, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void logWarn(std::format_string<A...> fmt, A&&... args) {
    if (logLevel() <= LogLevel::Warn) logMessage(LogLevel::Warn, std::format(fmt, std::forward<A>(args)...));
}
template <class... A>
void logError(std::format_string<A...> fmt, A&&... args) {
    logMessage(LogLevel::Error, std::format(fmt, std::forward<A>(args)...));
}

}  // namespace me
