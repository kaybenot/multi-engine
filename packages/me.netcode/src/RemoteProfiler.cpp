#include "me/runtime/RemoteProfiler.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/net/HttpServer.h"

namespace me {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

json fail(const std::string& error) { return {{"ok", false}, {"error", error}}; }

// both strings in full, whatever they hold (no early exit on the first difference)
bool sameText(const std::string& a, const std::string& b) {
    unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

std::string randomToken() {
    std::random_device rd;
    std::ostringstream s;
    for (int i = 0; i < 4; ++i) s << std::hex << rd();
    return s.str();
}

}  // namespace

RemoteProfiler::RemoteProfiler() = default;
RemoteProfiler::~RemoteProfiler() { stop(); }

bool RemoteProfiler::start(uint16_t port, const std::string& bindAddress, std::string token, const char* frameTrack, std::string* error) {
    token_ = token.empty() ? randomToken() : std::move(token);
    frameTrack_ = frameTrack ? frameTrack : "";
    http_ = std::make_unique<HttpServer>();
    const bool ok = http_->start(
        port,
        [this](const HttpRequest& request, HttpConnection& connection) {
            auto answer = [&](int status, const json& body) { connection.respond({.status = status, .body = body.dump()}); };
            if (request.path != "/profiler") return answer(404, fail("the remote profiler is /profiler"));
            const std::string auth = request.header("authorization");
            if (auth.rfind("Bearer ", 0) != 0 || !sameText(auth.substr(7), token_)) return answer(401, fail("wrong or missing token"));
            json command = request.method == "GET" ? json{{"command", "status"}} : json::parse(request.body, nullptr, false);
            if (command.is_discarded() || !command.is_object()) return answer(400, fail("the body is not a JSON object"));
            try {
                answer(200, run(command));
            } catch (const std::exception& e) {
                answer(500, fail(e.what()));
            }
        },
        error, bindAddress);
    if (!ok) {
        http_.reset();
        return false;
    }
    logInfo("remote profiler on http://{}:{}/profiler (token {})", bindAddress, http_->port(), token_);
    return true;
}

void RemoteProfiler::stop() {
    if (http_) http_->stop();
    http_.reset();
}

uint16_t RemoteProfiler::port() const { return http_ ? http_->port() : 0; }

json RemoteProfiler::run(const json& command) {
    const std::string name = command.value("command", std::string());
    profiling::Controller* control = profiling::controller();
    if (name == "status") {
        return {{"ok", true},
                {"recording", control && control->recording()},
                {"profiler", control != nullptr},
                {"frameTrack", frameTrack_},
                {"frames", perf::frames()},
                {"summary", perf::summary(perf::framesIn(5.0))}};
    }
    if (name == "stats") {
        const uint32_t frames = perf::framesIn(std::clamp(command.value("seconds", 5.0), 0.1, 17.0));
        json stats = json::object();
        for (uint32_t i = 0; i < perf::count(); ++i) {
            const perf::MetricInfo& info = perf::info(static_cast<perf::MetricId>(i));
            perf::Stats s;
            if (!perf::stats(static_cast<perf::MetricId>(i), frames, s) || (s.max == 0 && s.min == 0)) continue;
            stats[info.name] = {{"module", info.group}, {"unit", perf::unitName(info.unit)}, {"average", s.average}, {"p95", s.p95},
                                {"p99", s.p99}, {"max", s.max}};
        }
        return {{"ok", true}, {"summary", perf::summary(frames)}, {"stats", std::move(stats)}};
    }
    if (!control) return fail("the profiler package (me.profiler) is not in this build");
    if (name == "start") {
        if (!control->recording()) control->start(frameTrack_.c_str(), static_cast<uint32_t>(std::clamp(command.value("maxFrames", 3600), 60, 100000)));
        return {{"ok", true}, {"recording", true}};
    }
    if (name == "stop") {
        if (!control->recording()) return fail("not recording");
        const fs::path file = fs::temp_directory_path() / ("me_remote_" + std::to_string(perf::frames()) + ".meprof");
        std::string error;
        if (!control->stop(file, &error)) return fail(error);
        std::ifstream in(file, std::ios::binary);
        json capture = json::parse(in, nullptr, false);
        in.close();
        std::error_code ec;
        fs::remove(file, ec);
        if (capture.is_discarded()) return fail("the recording could not be read back");
        return {{"ok", true}, {"capture", std::move(capture)}};
    }
    return fail("unknown command \"" + name + "\" (status, stats, start, stop)");
}

bool RemoteProfiler::wanted(int argc, char** argv, bool projectAllows, uint16_t& port, std::string& bindAddress) {
    bool on = projectAllows;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--remote-profiler") == 0) {
            on = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') port = static_cast<uint16_t>(std::atoi(argv[i + 1]));
        } else if (std::strcmp(argv[i], "--remote-profiler-bind") == 0 && i + 1 < argc) {
            bindAddress = argv[i + 1];
        }
    }
    return on;
}

int RemoteProfiler::argumentCount(int argc, char** argv, int i) {
    if (std::strcmp(argv[i], "--remote-profiler") == 0) return i + 1 < argc && argv[i + 1][0] != '-' ? 2 : 1;
    if (std::strcmp(argv[i], "--remote-profiler-bind") == 0) return i + 1 < argc ? 2 : 1;
    return 0;
}

json remoteProfilerRequest(const std::string& host, uint16_t port, const std::string& token, const json& command, int timeoutMs) {
    HttpRequest request;
    request.method = "POST";
    request.path = "/profiler";
    request.headers = {{"Authorization", "Bearer " + token}, {"Content-Type", "application/json"}};
    request.body = command.dump();
    HttpResponse response;
    std::string error;
    if (!httpRequest(host, port, request, response, timeoutMs, &error)) return fail(error);
    if (response.status == 401) return fail("the game refused the token");
    json body = json::parse(response.body, nullptr, false);
    if (body.is_discarded() || !body.is_object()) return fail("the game answered HTTP " + std::to_string(response.status) + " without JSON");
    return body;
}

}  // namespace me
