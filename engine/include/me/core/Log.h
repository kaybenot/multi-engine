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
