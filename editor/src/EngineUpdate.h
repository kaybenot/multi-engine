#pragma once
// Newer releases of the engine: the editor asks GitHub at start and says when there is one, with what changed, so that a
// person or an AI assistant can decide whether updating is worth it. It never downloads or installs anything: that is
// what Multi Engine Hub does (or git, for an engine built from source). See docs/design/releases.md.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Version.h"

namespace me::editor {

inline constexpr const char* kEngineRepository = "https://github.com/kaybenot/multi-engine";
inline constexpr const char* kHubUrl = "https://github.com/kaybenot/multi-engine-hub/releases/latest";

struct EngineRelease {
    Version version;
    std::string date;                    // "2026-12-24"
    std::string url;                     // the release's page
    std::string notes;                   // its text on GitHub (Markdown)
    std::vector<std::string> platforms;  // with an archive: "windows-x64", ...
    bool builtFor(std::string_view platform) const;
};

// What a release needs (its engine-release.json).
struct EngineRequirements {
    std::string dotnet;       // the oldest .NET SDK, "11.0"; empty: not known
    uint32_t packageAbi = 0;  // 0: not known
};

// The releases in an answer of GitHub's `GET /repos/<repo>/releases`, newest version first. Drafts, previews and releases
// without a manifest (engine-release.json) are left out.
std::vector<EngineRelease> parseEngineReleases(const nlohmann::json& answer);
EngineRequirements parseEngineRequirements(const nlohmann::json& manifest);
// The releases newer than `current`; platform: only those with an archive for it (empty: all, an engine built from source).
std::vector<EngineRelease> newerReleases(const std::vector<EngineRelease>& releases, const Version& current, std::string_view platform);
// The changes in a release's notes, one text each, without the list marks.
std::vector<std::string> releaseChanges(std::string_view notes);

// The answer of a check, also kept in a file, so that editors started one after another do not ask GitHub every time
// (without a token it answers 60 requests an hour).
struct EngineReleaseList {
    std::string source;                    // where it was read from
    int64_t checkedAt = 0;                 // seconds since 1970; 0: never
    std::vector<EngineRelease> releases;   // newest first
    EngineRequirements requirements;       // of the newest one this engine can be updated to

    nlohmann::json toJson() const;
    static EngineReleaseList fromJson(const nlohmann::json& j);
};

class EngineUpdateCheck {
public:
    // Reads the kept answer and, when it is older than `maxAge`, asks GitHub on a worker thread. A check that is running
    // already is not started again.
    void start(const std::filesystem::path& cacheFile, std::chrono::seconds maxAge);
    // Main thread, every frame: takes over a finished check. True once after every start().
    bool update();
    bool running() const { return job_.valid(); }
    void whenDone(std::function<void()> fn) { waiters_.push_back(std::move(fn)); }  // on the main thread, after update()

    const EngineReleaseList& list() const { return list_; }
    const std::string& error() const { return error_; }  // why GitHub could not be asked; list() is then the last answer
    // The releases newer than this engine that it can be updated to, newest first.
    const std::vector<EngineRelease>& newer() const { return newer_; }

private:
    struct Answer {
        EngineReleaseList list;
        std::string error;
    };
    std::future<Answer> job_;
    EngineReleaseList list_;
    std::vector<EngineRelease> newer_;
    std::string error_;
    bool done_ = false;  // the kept answer is new enough: update() reports it
    std::vector<std::function<void()>> waiters_;
};

}  // namespace me::editor
