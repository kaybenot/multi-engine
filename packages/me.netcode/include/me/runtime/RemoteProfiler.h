#pragma once
// The profiler of a running game client or dedicated server, from the editor (Profiler > Remote):
// recordings (the profiler package's, profiling::controller()) and the performance statistics
// (me/core/Performance.h), over HTTP with a token.
//
// Off unless the project allows it (Project Settings > Player > Remote profiler) or the game runs with
// --remote-profiler [port]. It listens on this computer only (127.0.0.1) unless --remote-profiler-bind
// says otherwise; every request needs the token the game prints at start and writes to
// Saved/remote-profiler.token.
//
//   POST /profiler {"command": "status"}            recording?, frames, the statistics' summary
//   POST /profiler {"command": "stats", "seconds": 5} every statistic: average, p95, p99, max
//   POST /profiler {"command": "start"}             starts recording
//   POST /profiler {"command": "stop"}              stops; the recording (.meprof JSON) in "capture"
#include <cstdint>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

namespace me {

class HttpServer;

class RemoteProfiler {
public:
    RemoteProfiler();
    ~RemoteProfiler();
    RemoteProfiler(const RemoteProfiler&) = delete;
    RemoteProfiler& operator=(const RemoteProfiler&) = delete;

    // frameTrack: the main loop's frames ("Client", "Server"). An empty token: a random one is made.
    bool start(uint16_t port, const std::string& bindAddress, std::string token, const char* frameTrack, std::string* error);
    void stop();
    uint16_t port() const;
    const std::string& token() const { return token_; }

    // The game side's options: true when it should start (Player > Remote profiler, or --remote-profiler).
    // Reads --remote-profiler [port] and --remote-profiler-bind ADDRESS from the command line.
    static bool wanted(int argc, char** argv, bool projectAllows, uint16_t& port, std::string& bindAddress);
    // How many arguments at argv[i] are its options (0: none).
    static int argumentCount(int argc, char** argv, int i);

private:
    nlohmann::json run(const nlohmann::json& command);
    std::unique_ptr<HttpServer> http_;
    std::string token_;
    std::string frameTrack_;
};

// The editor's side: one command. The answer, or {"ok": false, "error": "..."}.
nlohmann::json remoteProfilerRequest(const std::string& host, uint16_t port, const std::string& token, const nlohmann::json& command,
                                     int timeoutMs = 5000);

}  // namespace me
