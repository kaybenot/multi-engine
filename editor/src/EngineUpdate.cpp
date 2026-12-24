#include "EngineUpdate.h"

#include <algorithm>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/EngineVersion.h"
#include "me/core/JobSystem.h"
#include "me/editor/Git.h"
#include "me/editor/Platform.h"
#include "me/packages/Package.h"

namespace me::editor {
using nlohmann::json;

namespace {

constexpr const char* kManifest = "engine-release.json";

// The answer comes from the network: a field of another type counts as missing.
std::string text(const json& j, const char* key) {
    if (!j.is_object()) return {};
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// "MultiEngine-0.8.0-windows-x64.zip" -> "windows-x64"; empty: not an archive of that version
std::string archivePlatform(std::string_view file, const Version& version) {
    const std::string prefix = "MultiEngine-" + version.toString() + "-";
    if (!file.starts_with(prefix)) return {};
    file.remove_prefix(prefix.size());
    for (std::string_view end : {".zip", ".tar.gz"})
        if (file.ends_with(end)) return std::string(file.substr(0, file.size() - end.size()));
    return {};
}

// An installed engine is updated to an archive for this platform; one built from source to any release.
std::string updatePlatform() { return installedEngineDir().empty() ? std::string() : std::string(native::platformName()); }

Version thisVersion() {
    Version v;
    Version::parse(kEngineVersion, v);
    return v;
}

int64_t now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

// Where the releases are read from. ME_ENGINE_RELEASES (tests, a mirror): a URL (also file://) with releases.json and
// v<version>/engine-release.json under it, instead of GitHub.
struct Source {
    std::string releases, manifests;
};

Source releaseSource() {
    if (const char* base = std::getenv("ME_ENGINE_RELEASES"); base && *base) return {std::string(base) + "/releases.json", base};
    return {"https://api.github.com/repos/kaybenot/multi-engine/releases?per_page=30", std::string(kEngineRepository) + "/releases/download"};
}

bool download(const std::string& url, json& out, std::string& error) {
    std::string answer;
    if (GitClient::exec("curl -fsSL --connect-timeout 5 --max-time 15 " + GitClient::quote(url), answer) != 0) {
        while (!answer.empty() && answer.back() == '\n') answer.pop_back();
        error = answer.empty() ? "curl failed" : answer.substr(0, 200);
        return false;
    }
    out = json::parse(answer, nullptr, false);
    if (out.is_discarded()) error = "not JSON: " + url;
    return !out.is_discarded();
}

}  // namespace

bool EngineRelease::builtFor(std::string_view platform) const { return std::find(platforms.begin(), platforms.end(), platform) != platforms.end(); }

std::vector<EngineRelease> parseEngineReleases(const json& answer) {
    std::vector<EngineRelease> releases;
    if (!answer.is_array()) return releases;
    for (const json& j : answer) {
        EngineRelease r;
        const std::string tag = text(j, "tag_name");
        if (!tag.starts_with('v') || !Version::parse(std::string_view(tag).substr(1), r.version)) continue;
        if (j.value("draft", json()) == true || j.value("prerelease", json()) == true) continue;
        bool manifest = false;
        if (auto assets = j.find("assets"); assets != j.end() && assets->is_array())
            for (const json& a : *assets) {
                const std::string name = text(a, "name");
                manifest |= name == kManifest;
                if (std::string platform = archivePlatform(name, r.version); !platform.empty()) r.platforms.push_back(std::move(platform));
            }
        if (!manifest) continue;
        r.date = text(j, "published_at").substr(0, 10);
        r.url = std::string(kEngineRepository) + "/releases/tag/v" + r.version.toString();
        r.notes = text(j, "body");
        releases.push_back(std::move(r));
    }
    std::stable_sort(releases.begin(), releases.end(), [](const EngineRelease& a, const EngineRelease& b) { return a.version > b.version; });
    return releases;
}

EngineRequirements parseEngineRequirements(const json& manifest) {
    EngineRequirements r;
    if (!manifest.is_object()) return r;
    if (auto it = manifest.find("packageAbi"); it != manifest.end() && it->is_number_unsigned()) r.packageAbi = it->get<uint32_t>();
    if (auto it = manifest.find("requirements"); it != manifest.end()) r.dotnet = text(*it, "dotnet");
    return r;
}

std::vector<EngineRelease> newerReleases(const std::vector<EngineRelease>& releases, const Version& current, std::string_view platform) {
    std::vector<EngineRelease> newer;
    for (const EngineRelease& r : releases)
        if (r.version > current && (platform.empty() || r.builtFor(platform))) newer.push_back(r);
    return newer;
}

std::vector<std::string> releaseChanges(std::string_view notes) {
    std::vector<std::string> changes;
    bool open = false;  // the last one goes on in an indented line
    while (!notes.empty()) {
        const size_t end = notes.find('\n');
        std::string_view line = notes.substr(0, end);
        notes.remove_prefix(end == std::string_view::npos ? notes.size() : end + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        const size_t indent = std::min(line.find_first_not_of(" \t"), line.size());
        line.remove_prefix(indent);
        const bool item = line.starts_with("- ") || line.starts_with("* ");
        if (item) line.remove_prefix(2);
        if (line.empty()) {
            open = false;
        } else if (open && indent > 0 && !item) {
            changes.back().append(" ").append(line);
        } else {
            while (line.starts_with('#')) line.remove_prefix(1);
            while (line.starts_with(' ')) line.remove_prefix(1);
            if (!line.empty()) changes.emplace_back(line);
            open = item;
        }
    }
    return changes;
}

// ---- the kept answer: the fields of GitHub's own, so that one function reads both

json EngineReleaseList::toJson() const {
    json list = json::array();
    for (const EngineRelease& r : releases) {
        json assets = json::array({{{"name", kManifest}}});
        for (const std::string& p : r.platforms) assets.push_back({{"name", "MultiEngine-" + r.version.toString() + "-" + p + ".zip"}});
        list.push_back({{"tag_name", "v" + r.version.toString()}, {"published_at", r.date}, {"body", r.notes}, {"assets", std::move(assets)}});
    }
    return {{"source", source},
            {"checkedAt", checkedAt},
            {"releases", std::move(list)},
            {"manifest", {{"packageAbi", requirements.packageAbi}, {"requirements", {{"dotnet", requirements.dotnet}}}}}};
}

EngineReleaseList EngineReleaseList::fromJson(const json& j) {
    EngineReleaseList list;
    if (!j.is_object()) return list;
    list.source = text(j, "source");
    if (auto it = j.find("checkedAt"); it != j.end() && it->is_number_integer()) list.checkedAt = it->get<int64_t>();
    if (auto it = j.find("releases"); it != j.end()) list.releases = parseEngineReleases(*it);
    if (auto it = j.find("manifest"); it != j.end()) list.requirements = parseEngineRequirements(*it);
    return list;
}

// ---- the check

void EngineUpdateCheck::start(const std::filesystem::path& cacheFile, std::chrono::seconds maxAge) {
    if (job_.valid()) return;
    const Source source = releaseSource();
    if (json kept; list_.checkedAt == 0 && scene::readJson(cacheFile, kept)) {
        list_ = EngineReleaseList::fromJson(kept);
        if (list_.source != source.releases) list_ = {};
        newer_ = newerReleases(list_.releases, thisVersion(), updatePlatform());
    }
    error_.clear();
    const int64_t age = now() - list_.checkedAt;
    if (list_.checkedAt != 0 && age >= 0 && age < maxAge.count()) {
        done_ = true;
        return;
    }
    job_ = runAsync([source, cacheFile, platform = updatePlatform()] {
        Answer answer;
        json releases;
        if (!download(source.releases, releases, answer.error)) return answer;
        if (!releases.is_array()) {
            answer.error = "not a list of releases: " + source.releases;
            return answer;
        }
        answer.list.source = source.releases;
        answer.list.checkedAt = now();
        answer.list.releases = parseEngineReleases(releases);
        // what the update needs; without it (a failed download) the news is still worth telling
        if (const auto newer = newerReleases(answer.list.releases, thisVersion(), platform); !newer.empty()) {
            json manifest;
            std::string ignored;
            if (download(source.manifests + "/v" + newer.front().version.toString() + "/" + kManifest, manifest, ignored))
                answer.list.requirements = parseEngineRequirements(manifest);
        }
        std::error_code ec;
        std::filesystem::create_directories(cacheFile.parent_path(), ec);
        scene::writeJson(cacheFile, answer.list.toJson());
        return answer;
    });
}

bool EngineUpdateCheck::update() {
    if (job_.valid()) {
        if (job_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        Answer answer = job_.get();
        error_ = std::move(answer.error);
        if (error_.empty()) list_ = std::move(answer.list);
        newer_ = newerReleases(list_.releases, thisVersion(), updatePlatform());
    } else if (!done_) {
        return false;
    }
    done_ = false;
    auto waiters = std::move(waiters_);
    waiters_.clear();
    for (auto& w : waiters) w();
    return true;
}

}  // namespace me::editor
