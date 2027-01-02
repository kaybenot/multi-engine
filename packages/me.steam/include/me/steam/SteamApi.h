#pragma once
// The Steam client's library (steam_api64.dll / libsteam_api.so / .dylib), loaded when it is first needed from the
// developer's copy of the Steamworks SDK or from beside the game. One per process: only one part of a program may read
// Steam's messages. Everything is found by name (the library's flat C interface), so a newer SDK needs no new engine.
// Docs: docs/design/steam-and-discord.md.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me::steam {

// ProjectSettings/Steam.json.
struct SteamSettings {
    static constexpr const char* kSection = "Steam";
    uint32_t appId = 0;       // of the game on Steam (480: Valve's Spacewar, for tests)
    std::string sdkPath;      // the Steamworks SDK (its folder with redistributable_bin)
    std::string library;      // or the library itself
    bool networking = true;   // friends join over Steam's network
    bool friendsOnly = true;  // ... and only Steam friends of the host
    bool restartThroughSteam = false;  // a game started outside Steam starts again through it

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

enum class SteamStatus : int32_t {
    NotStarted = 0,
    Running = 1,
    NoLibrary = 2,   // the library is not on this computer
    NoSteam = 3,     // Steam is not running
    Refused = 4,     // Steam runs and said no (the app is not owned, a wrong app id)
    Restarting = 5,  // Steam starts the game again: this process should end
};

class SteamApi {
public:
    // Told about connections of ISteamNetworkingSockets that changed. Called while Steam's messages are read, on any
    // thread: keep the handle, look at it later.
    class ConnectionSink {
    public:
        virtual ~ConnectionSink() = default;
        virtual void connectionChanged(uint32_t connection) = 0;
    };
    // A message of Steam nobody here took: its number and its bytes (the callback structures of the SDK).
    struct Message {
        int32_t id = 0;
        std::vector<uint8_t> data;
    };

    static SteamApi& instance();

    void configure(const SteamSettings& settings);
    SteamSettings settings() const;

    // Loads the library and signs in to the running Steam client, once: further calls only say how it went. A start that
    // failed may be tried again (the player started Steam meanwhile). appId and libraries: beside the settings (sign-in,
    // package me.auth.steam, has its own).
    bool start(std::string* error = nullptr, uint32_t appId = 0, const std::vector<std::string>& libraries = {});
    void stop();
    // On Vulkan the overlay is a layer that is off unless an environment variable asks for it. Steam sets it for the games it
    // starts; this does for a game started by hand (on Windows: elsewhere the overlay needs more than that from Steam).
    void allowVulkanOverlay();
    bool running() const;
    SteamStatus status() const;
    std::string problem() const;  // why it does not run, for the developer

    uint64_t userId() const { return userId_; }  // SteamID64 of the player; 0 while not running

    // Reads Steam's messages. Once a frame, and whenever a part of the program waits for one.
    void pump();
    // The oldest message kept for others; false: none.
    bool nextMessage(Message& out);
    size_t nextMessageSize() const;

    // A function of the library by its flat name ("SteamAPI_ISteamFriends_GetPersonaName"); null when it has none or does
    // not run.
    void* function(const char* name) const;
    // An interface by its name ("SteamFriends"): the newest version the library has.
    void* interfaceOf(const char* name);

    void addSink(ConnectionSink* sink);
    void removeSink(ConnectionSink* sink);

    // The library's file name here, and where it is looked for.
    static const char* libraryName();
    static std::string librarySubfolder();  // in the SDK: "redistributable_bin/win64"
    std::vector<std::string> candidates(const std::vector<std::string>& more) const;

private:
    SteamApi() = default;
    bool load(const std::vector<std::string>& libraries, std::string& problem);
    void fail(SteamStatus status, std::string problem);

    mutable std::recursive_mutex mutex_;
    SteamSettings settings_;
    void* library_ = nullptr;
    SteamStatus status_ = SteamStatus::NotStarted;
    std::string problem_;
    uint64_t userId_ = 0;
    int32_t pipe_ = 0;
    std::deque<Message> messages_;
    std::vector<ConnectionSink*> sinks_;
    std::vector<std::pair<std::string, void*>> interfaces_;
    void (*runFrame_)(int32_t) = nullptr;
    bool (*nextCallback_)(int32_t, void*) = nullptr;
    void (*freeCallback_)(int32_t) = nullptr;
};

}  // namespace me::steam
