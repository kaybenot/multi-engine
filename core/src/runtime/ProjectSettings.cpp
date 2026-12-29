#include "me/runtime/ProjectSettings.h"

#include <algorithm>
#include <cmath>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/core/Json.h"

namespace me {
namespace fs = std::filesystem;
using nlohmann::json;

const char* gameTypeName(GameType type) {
    switch (type) {
        case GameType::Singleplayer: return "singleplayer";
        case GameType::Both: return "both";
        default: return "multiplayer";
    }
}

bool gameTypeFromName(std::string_view name, GameType& out) {
    if (name == "multiplayer") out = GameType::Multiplayer;
    else if (name == "singleplayer") out = GameType::Singleplayer;
    else if (name == "both") out = GameType::Both;
    else return false;
    return true;
}

const char* startModeName(StartMode mode) { return mode == StartMode::Menu ? "menu" : "auto"; }

bool startModeFromName(std::string_view name, StartMode& out) {
    if (name == "auto") out = StartMode::Auto;
    else if (name == "menu") out = StartMode::Menu;
    else return false;
    return true;
}

namespace {

json loadingScreenJson(const LoadingScreenSettings& s) {
    return {{"document", s.document ? AssetDatabase::idToString(s.document) : std::string()},
            {"builtIn", s.builtIn}, {"fadeIn", s.fadeIn}, {"fadeOut", s.fadeOut}, {"longestWait", s.longestWait},
            {"pauseLocalGame", s.pauseLocalGame}, {"shareScreen", s.shareScreen},
            {"frameMs", s.frameMs}, {"coveredFrameMs", s.coveredFrameMs}, {"tickShare", s.tickShare},
            {"answerTimeout", s.answerTimeout}, {"loadingTimeout", s.loadingTimeout}};
}
void loadingScreenFrom(const json& j, LoadingScreenSettings& s) {
    if (!j.is_object()) return;
    std::string document;
    jsonRead(j, "document", document);
    s.document = document.empty() ? 0 : AssetDatabase::idFromString(document);
    jsonRead(j, "builtIn", s.builtIn);
    jsonRead(j, "pauseLocalGame", s.pauseLocalGame);
    jsonRead(j, "shareScreen", s.shareScreen);
    // times: not negative; what a frame's or tick's work gets: more than nothing, or it would never be done
    auto number = [&](const char* key, float& value, float least) {
        float read = value;
        jsonRead(j, key, read);
        if (std::isfinite(read)) value = std::max(read, least);
    };
    number("fadeIn", s.fadeIn, 0.0f);
    number("fadeOut", s.fadeOut, 0.0f);
    number("longestWait", s.longestWait, 0.0f);
    number("frameMs", s.frameMs, 0.1f);
    number("coveredFrameMs", s.coveredFrameMs, 0.1f);
    number("tickShare", s.tickShare, 0.001f);
    number("answerTimeout", s.answerTimeout, 0.0f);
    number("loadingTimeout", s.loadingTimeout, 0.0f);
}

json playerJson(const PlayerSettings& s) {
    json j = {{"productName", s.productName}, {"company", s.company},       {"version", s.version},
              {"icon", s.icon ? AssetDatabase::idToString(s.icon) : std::string()},
              {"windowWidth", s.windowWidth}, {"windowHeight", s.windowHeight}, {"fullscreen", s.fullscreen},
              {"vsync", s.vsync}, {"hdr", s.hdr}, {"hdrPaperWhite", s.hdrPaperWhite}, {"hdrPeak", s.hdrPeak}, {"hdrUi", s.hdrUi},
              {"frameRateLimit", s.frameRateLimit}, {"prefsInGameFolder", s.prefsInGameFolder}, {"debugHudInBuilds", s.debugHudInBuilds},
              {"infoLineInBuilds", s.infoLineInBuilds},
              {"remoteProfiler", s.remoteProfiler}, {"remoteProfilerPort", s.remoteProfilerPort},
              {"packContent", s.packContent}, {"contentCompression", s.contentCompression},
              {"webThreads", s.webThreads},
              {"gameType", gameTypeName(s.gameType)}, {"startMode", startModeName(s.startMode)},
              {"hostCoop", s.hostCoop}, {"loadingScreen", loadingScreenJson(s.loadingScreen)},
              {"startScreen", {{"engineLogo", s.startScreen.engineLogo}, {"seconds", s.startScreen.seconds}}}};
    if (s.playStartModeSet) j["playStartMode"] = startModeName(s.playStartMode);  // absent: as startMode
    return j;
}
void playerFrom(const json& j, PlayerSettings& s) {
    if (auto it = j.find("loadingScreen"); it != j.end()) loadingScreenFrom(*it, s.loadingScreen);
    if (auto it = j.find("startScreen"); it != j.end() && it->is_object()) {
        jsonRead(*it, "engineLogo", s.startScreen.engineLogo);
        float seconds = s.startScreen.seconds;
        jsonRead(*it, "seconds", seconds);
        if (std::isfinite(seconds)) s.startScreen.seconds = std::max(seconds, 1.0f);
    }
    jsonRead(j, "productName", s.productName);
    jsonRead(j, "company", s.company);
    jsonRead(j, "version", s.version);
    std::string icon = s.icon ? AssetDatabase::idToString(s.icon) : std::string();
    jsonRead(j, "icon", icon);
    s.icon = icon.empty() ? 0 : AssetDatabase::idFromString(icon);
    jsonRead(j, "windowWidth", s.windowWidth);
    jsonRead(j, "windowHeight", s.windowHeight);
    jsonRead(j, "fullscreen", s.fullscreen);
    jsonRead(j, "vsync", s.vsync);
    jsonRead(j, "hdr", s.hdr);
    jsonRead(j, "hdrPaperWhite", s.hdrPaperWhite);
    jsonRead(j, "hdrPeak", s.hdrPeak);
    jsonRead(j, "hdrUi", s.hdrUi);
    for (float* nits : {&s.hdrPaperWhite, &s.hdrPeak, &s.hdrUi}) *nits = std::max(*nits, 0.0f);
    jsonRead(j, "frameRateLimit", s.frameRateLimit);
    s.frameRateLimit = std::max(s.frameRateLimit, 0);
    jsonRead(j, "prefsInGameFolder", s.prefsInGameFolder);
    jsonRead(j, "debugHudInBuilds", s.debugHudInBuilds);
    jsonRead(j, "infoLineInBuilds", s.infoLineInBuilds);
    jsonRead(j, "remoteProfiler", s.remoteProfiler);
    jsonRead(j, "remoteProfilerPort", s.remoteProfilerPort);
    jsonRead(j, "packContent", s.packContent);
    jsonRead(j, "contentCompression", s.contentCompression);
    jsonRead(j, "webThreads", s.webThreads);
    jsonRead(j, "hostCoop", s.hostCoop);
    s.contentCompression = std::clamp(s.contentCompression, 1, 19);
    if (auto it = j.find("gameType"); it != j.end() && it->is_string()) gameTypeFromName(it->get<std::string>(), s.gameType);
    if (auto it = j.find("startMode"); it != j.end() && it->is_string()) startModeFromName(it->get<std::string>(), s.startMode);
    if (auto it = j.find("playStartMode"); it != j.end() && it->is_string())
        s.playStartModeSet = startModeFromName(it->get<std::string>(), s.playStartMode);
    s.windowWidth = std::clamp(s.windowWidth, 320, 16384);
    s.windowHeight = std::clamp(s.windowHeight, 240, 16384);
}

// Packages renamed or split since earlier engine versions: old id -> new id.
const char* renamedPackage(const std::string& id) {
    if (id == "me.render.vulkan") return "me.graphics";
    return nullptr;
}

json packagesJson(const PackageSettings& s) {
    json enabled = json::object();
    for (const auto& [id, on] : s.enabled) enabled[id] = on;
    json installed = json::array();
    for (const auto& p : s.installed) {
        json ref{{"id", p.id}, {"source", p.source}};
        if (!p.publicKey.empty()) ref["publicKey"] = p.publicKey;
        installed.push_back(std::move(ref));
    }
    // Key names kept from engine 0.3 ("modules" / "packages"), so older projects open unchanged.
    json j{{"modules", enabled}, {"packages", installed}, {"registry", s.registry}};
    if (s.requireSigned) j["requireSigned"] = true;
    return j;
}
void packagesFrom(const json& j, PackageSettings& s) {
    if (!j.is_object()) return;
    if (auto it = j.find("modules"); it != j.end() && it->is_object()) {
        s.enabled.clear();
        for (const auto& [id, on] : it->items()) {
            if (!on.is_boolean()) continue;
            const char* renamed = renamedPackage(id);
            s.enabled[renamed ? renamed : id] = on.get<bool>();
        }
    }
    if (auto it = j.find("packages"); it != j.end() && it->is_array()) {
        s.installed.clear();
        for (const auto& p : *it) {
            if (!p.is_object() || !p.contains("id")) continue;
            PackageRef ref;
            jsonRead(p, "id", ref.id);
            jsonRead(p, "source", ref.source);
            jsonRead(p, "publicKey", ref.publicKey);
            if (!ref.id.empty()) s.installed.push_back(ref);
        }
    }
    jsonRead(j, "registry", s.registry);
    s.requireSigned = j.value("requireSigned", false);
}

struct Section {
    const char* name;
    json (*save)(const ProjectSettings&);
    void (*load)(const json&, ProjectSettings&);
};

// Sections of the core; every other one belongs to a package (ProjectSettings::get<T>()).
const Section kSections[] = {
    {"Player", [](const ProjectSettings& s) { return playerJson(s.player); }, [](const json& j, ProjectSettings& s) { playerFrom(j, s.player); }},
    {"Packages", [](const ProjectSettings& s) { return packagesJson(s.packages); }, [](const json& j, ProjectSettings& s) { packagesFrom(j, s.packages); }},
};

const Section* knownSection(std::string_view name) {
    for (const Section& s : kSections)
        if (name == s.name) return &s;
    return nullptr;
}

}  // namespace

ProjectSettings::ProjectSettings() = default;
ProjectSettings::~ProjectSettings() = default;

ProjectSettings::ProjectSettings(const ProjectSettings& o) : player(o.player), packages(o.packages), sections(o.sections) {}

ProjectSettings& ProjectSettings::operator=(const ProjectSettings& o) {
    player = o.player;
    packages = o.packages;
    sections = o.sections;
    markAllChanged();
    return *this;
}

json& ProjectSettings::section(const std::string& name) {
    markChanged(name);
    return sections[name];
}

bool ProjectSettings::load(const fs::path& folder, std::string* error) {
    markAllChanged();
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return true;  // nothing saved yet: defaults
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        json j;
        std::string err;
        if (!scene::readJson(entry.path(), j, &err)) {
            if (error) *error = err;  // keep going: one broken file should not lose the others
            continue;
        }
        const std::string name = entry.path().stem().string();
        if (const Section* s = knownSection(name)) s->load(j, *this);
        else sections[name] = j;
    }
    return true;
}

bool ProjectSettings::validSectionName(std::string_view name) {
    if (name.empty() || name.size() > 100 || name.front() == '.' || name.back() == '.' || name.back() == ' ') return false;
    return std::none_of(name.begin(), name.end(), [](char c) {
        return static_cast<unsigned char>(c) < 32 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos;
    });
}

bool ProjectSettings::save(const fs::path& folder, std::string* error) const {
    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) {
        if (error) *error = "cannot create " + folder.string() + ": " + ec.message();
        return false;
    }
    bool ok = true;
    for (const Section& s : kSections) ok &= scene::writeJson(folder / (std::string(s.name) + ".json"), s.save(*this), error);
    for (const auto& [name, j] : sections) {
        if (j.is_null()) continue;
        if (!validSectionName(name)) {
            if (error) *error = "not a name for a settings section: " + name;
            ok = false;
        } else {
            ok &= scene::writeJson(folder / (name + ".json"), j, error);
        }
    }
    return ok;
}

json ProjectSettings::toJson() const {
    json all = json::object();
    for (const Section& s : kSections) all[s.name] = s.save(*this);
    for (const auto& [name, j] : sections)
        if (!j.is_null()) all[name] = j;
    return all;
}

void ProjectSettings::fromJson(const json& all) {
    if (!all.is_object()) return;
    markAllChanged();
    for (const auto& [name, j] : all.items()) {
        if (const Section* s = knownSection(name)) s->load(j, *this);
        else if (j.is_object() && sections[name].is_object()) sections[name].update(j);  // keys not given keep their values
        else sections[name] = j;
    }
}

const json* ProjectSettings::findSection(const std::string& name) const {
    auto it = sections.find(name);
    return it == sections.end() ? nullptr : &it->second;
}

void addMissingSettings(nlohmann::json& section, const nlohmann::json& wanted) {
    if (section.is_null()) {
        section = wanted;
    } else if (section.is_object() && wanted.is_object()) {
        for (const auto& [key, value] : wanted.items()) addMissingSettings(section[key], value);
    } else if (section.is_array() && wanted.is_array()) {
        for (const auto& value : wanted) {
            const auto same = std::find_if(section.begin(), section.end(), [&](const nlohmann::json& have) {
                if (!value.is_object() || !have.is_object() || !value.contains("name")) return have == value;
                const auto name = have.find("name");
                return name != have.end() && *name == value["name"];
            });
            if (same == section.end()) section.push_back(value);
            else if (value.is_object()) addMissingSettings(*same, value);
        }
    }
}

}  // namespace me
