#include "me/steam/SteamApi.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include <nlohmann/json.hpp>

#include "SteamFlat.h"
#include "me/core/Json.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace me::steam {

namespace {

constexpr size_t kMaxKept = 4096;  // messages nobody reads (no C# asks for them): the oldest go

std::filesystem::path fromUtf8(const std::string& text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); }
std::string toUtf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string environment(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

// For the library, which reads it with the system's own functions.
void setEnvironment(const char* name, const std::string& value) {
#ifdef _WIN32
    SetEnvironmentVariableA(name, value.c_str());
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

}  // namespace

void SteamSettings::read(const nlohmann::json& j) {
    if (!j.is_object()) return;
    jsonRead(j, "appId", appId);
    jsonRead(j, "sdkPath", sdkPath);
    jsonRead(j, "library", library);
    jsonRead(j, "networking", networking);
    jsonRead(j, "friendsOnly", friendsOnly);
    jsonRead(j, "restartThroughSteam", restartThroughSteam);
}

nlohmann::json SteamSettings::write() const {
    return {{"appId", appId},           {"sdkPath", sdkPath},         {"library", library},
            {"networking", networking}, {"friendsOnly", friendsOnly}, {"restartThroughSteam", restartThroughSteam}};
}

SteamApi& SteamApi::instance() {
    static SteamApi api;
    return api;
}

void SteamApi::configure(const SteamSettings& settings) {
    std::scoped_lock guard(mutex_);
    settings_ = settings;
}
SteamSettings SteamApi::settings() const {
    std::scoped_lock guard(mutex_);
    return settings_;
}
bool SteamApi::running() const {
    std::scoped_lock guard(mutex_);
    return status_ == SteamStatus::Running;
}
SteamStatus SteamApi::status() const {
    std::scoped_lock guard(mutex_);
    return status_;
}
std::string SteamApi::problem() const {
    std::scoped_lock guard(mutex_);
    return problem_;
}

const char* SteamApi::libraryName() {
#if defined(_WIN32)
    return "steam_api64.dll";
#elif defined(__APPLE__)
    return "libsteam_api.dylib";
#else
    return "libsteam_api.so";
#endif
}

std::string SteamApi::librarySubfolder() {
#if defined(_WIN32)
    return "redistributable_bin/win64";
#elif defined(__APPLE__)
    return "redistributable_bin/osx";
#elif defined(__aarch64__)
    return "redistributable_bin/linuxarm64";
#else
    return "redistributable_bin/linux64";
#endif
}

std::vector<std::string> SteamApi::candidates(const std::vector<std::string>& more) const {
    std::vector<std::string> list = more;
    const auto inSdk = [](const std::string& sdk) { return toUtf8(fromUtf8(sdk) / librarySubfolder() / libraryName()); };
    if (!settings_.library.empty()) list.push_back(settings_.library);
    if (!settings_.sdkPath.empty()) list.push_back(inSdk(settings_.sdkPath));
    if (const std::string sdk = environment("ME_STEAMWORKS_SDK"); !sdk.empty()) list.push_back(inSdk(sdk));
    list.push_back(toUtf8(native::executableDirectory() / libraryName()));
    return list;
}

bool SteamApi::load(const std::vector<std::string>& libraries, std::string& problem) {
    if (library_) return true;
    std::string tried;
    for (const std::string& file : candidates(libraries)) {
        std::error_code ec;
        std::string why;
        const std::filesystem::path path = std::filesystem::absolute(fromUtf8(file), ec);
        if (std::filesystem::is_regular_file(path, ec)) {
            library_ = native::open(path, &why);
            if (library_) return true;
        }
        tried += (tried.empty() ? "" : "; ") + file + (why.empty() ? "" : " (" + why + ")");
    }
    library_ = native::open(libraryName(), nullptr);  // where the system looks
    if (library_) return true;
    problem = std::string(libraryName()) +
              " (Steamworks SDK) not found. Download the SDK from partner.steamgames.com and set Project Settings > Steam > SDK folder (or the "
              "environment variable ME_STEAMWORKS_SDK). Looked in: " +
              tried;
    return false;
}

void SteamApi::fail(SteamStatus status, std::string problem) {
    status_ = status;
    problem_ = std::move(problem);
}

bool SteamApi::start(std::string* error, uint32_t appId, const std::vector<std::string>& libraries) {
    std::scoped_lock guard(mutex_);
    if (status_ == SteamStatus::Running) return true;
    if (status_ != SteamStatus::Restarting) {
        std::string problem;
        const uint32_t app = appId ? appId : settings_.appId;
        const auto symbol = [&](const char* name) { return native::symbol(library_, name); };
        if (!load(libraries, problem)) {
            fail(SteamStatus::NoLibrary, std::move(problem));
        } else if (const auto restart = reinterpret_cast<bool (*)(uint32_t)>(symbol("SteamAPI_RestartAppIfNecessary"));
                   settings_.restartThroughSteam && app && restart && restart(app)) {
            fail(SteamStatus::Restarting, "Steam starts the game again");
        } else {
            // Steam tells a game it starts who it is; one started from the editor or by hand has to say it.
            if (app && environment("SteamAppId").empty()) {
                setEnvironment("SteamAppId", std::to_string(app));
                setEnvironment("SteamGameId", std::to_string(app));
            }
            int32_t result = flat::kInitOk;
            std::string text;
            if (const auto init = reinterpret_cast<int32_t (*)(char*)>(symbol("SteamAPI_InitFlat"))) {
                char message[1024] = {};
                result = init(message);
                message[sizeof(message) - 1] = 0;
                text = message;
            } else if (const auto old = reinterpret_cast<bool (*)()>(symbol("SteamAPI_Init"))) {  // before SDK 1.59
                result = old() ? flat::kInitOk : flat::kInitNoSteam;
            } else {
                result = -1;
                text = "the library has no SteamAPI_InitFlat";
            }
            const auto dispatchInit = reinterpret_cast<void (*)()>(symbol("SteamAPI_ManualDispatch_Init"));
            const auto pipe = reinterpret_cast<int32_t (*)()>(symbol("SteamAPI_GetHSteamPipe"));
            runFrame_ = reinterpret_cast<void (*)(int32_t)>(symbol("SteamAPI_ManualDispatch_RunFrame"));
            nextCallback_ = reinterpret_cast<bool (*)(int32_t, void*)>(symbol("SteamAPI_ManualDispatch_GetNextCallback"));
            freeCallback_ = reinterpret_cast<void (*)(int32_t)>(symbol("SteamAPI_ManualDispatch_FreeLastCallback"));
            if (result == flat::kInitNoSteam) {
                fail(SteamStatus::NoSteam, "Steam is not running (start Steam and sign in)");
            } else if (result != flat::kInitOk) {
                fail(SteamStatus::Refused, "Steam did not take the game (app id " + std::to_string(app) + "): " + (text.empty() ? "no reason given" : text));
            } else if (!dispatchInit || !pipe || !runFrame_ || !nextCallback_ || !freeCallback_) {
                fail(SteamStatus::NoLibrary, std::string(libraryName()) + " is too old (use a Steamworks SDK 1.57 or newer)");
            } else {
                dispatchInit();
                pipe_ = pipe();
                status_ = SteamStatus::Running;
                problem_.clear();
                const auto id = reinterpret_cast<uint64_t (*)(void*)>(symbol("SteamAPI_ISteamUser_GetSteamID"));
                void* user = interfaceOf("SteamUser");
                userId_ = id && user ? id(user) : 0;
                logInfo("steam: connected (app id {})", app);
            }
        }
    }
    if (status_ == SteamStatus::Running) return true;
    if (error) *error = problem_;
    return false;
}

void SteamApi::allowVulkanOverlay() {
#ifdef _WIN32
    constexpr const char* kLayer = "ENABLE_VK_LAYER_VALVE_steam_overlay_1";
    if (environment(kLayer).empty()) setEnvironment(kLayer, "1");
#endif
}

void SteamApi::stop() {
    std::scoped_lock guard(mutex_);
    if (status_ == SteamStatus::Running)
        if (const auto shutdown = reinterpret_cast<void (*)()>(native::symbol(library_, "SteamAPI_Shutdown"))) shutdown();
    status_ = SteamStatus::NotStarted;  // the library stays loaded: code may still point into it
    problem_.clear();
    userId_ = 0;
    messages_.clear();
    interfaces_.clear();
}

void SteamApi::pump() {
    std::scoped_lock guard(mutex_);
    if (status_ != SteamStatus::Running) return;
    runFrame_(pipe_);
    flat::CallbackMsg message{};
    while (nextCallback_(pipe_, &message)) {
        if (message.callback == flat::kConnectionStatusChanged) {
            uint32_t connection = 0;  // the first member; what follows is packed differently per platform and asked for instead
            if (message.param && message.size >= 4) std::memcpy(&connection, message.param, 4);
            for (ConnectionSink* sink : sinks_) sink->connectionChanged(connection);
        } else {
            if (messages_.size() >= kMaxKept) messages_.pop_front();
            Message& kept = messages_.emplace_back();
            kept.id = message.callback;
            if (message.param && message.size > 0) kept.data.assign(message.param, message.param + message.size);
        }
        freeCallback_(pipe_);
    }
}

bool SteamApi::nextMessage(Message& out) {
    std::scoped_lock guard(mutex_);
    if (messages_.empty()) return false;
    out = std::move(messages_.front());
    messages_.pop_front();
    return true;
}

size_t SteamApi::nextMessageSize() const {
    std::scoped_lock guard(mutex_);
    return messages_.empty() ? 0 : messages_.front().data.size();
}

void* SteamApi::function(const char* name) const {
    std::scoped_lock guard(mutex_);
    return status_ == SteamStatus::Running && name ? native::symbol(library_, name) : nullptr;
}

void* SteamApi::interfaceOf(const char* name) {
    std::scoped_lock guard(mutex_);
    if (status_ != SteamStatus::Running || !name) return nullptr;
    for (const auto& [known, pointer] : interfaces_)
        if (known == name) return pointer;
    // SteamAPI_SteamFriends_v018, SteamAPI_SteamNetworkingSockets_SteamAPI_v012: an SDK has one version of each
    void* pointer = nullptr;
    for (const char* middle : {"_v", "_SteamAPI_v"})
        for (int version = 99; version > 0 && !pointer; --version) {
            char symbol[160];
            std::snprintf(symbol, sizeof(symbol), "SteamAPI_%s%s%03d", name, middle, version);
            if (const auto accessor = reinterpret_cast<void* (*)()>(native::symbol(library_, symbol))) pointer = accessor();
        }
    if (!pointer) logWarn("steam: {} has no {}", libraryName(), name);
    interfaces_.emplace_back(name, pointer);
    return pointer;
}

void SteamApi::addSink(ConnectionSink* sink) {
    std::scoped_lock guard(mutex_);
    sinks_.push_back(sink);
}
void SteamApi::removeSink(ConnectionSink* sink) {
    std::scoped_lock guard(mutex_);
    std::erase(sinks_, sink);
}

}  // namespace me::steam
