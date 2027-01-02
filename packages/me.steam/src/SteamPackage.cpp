// Runtime object of package me.steam: its settings, and Steam's network for me.netcode (ITransportProvider).
#include "me/core/Log.h"
#include "me/net/TransportProvider.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/steam/SteamApi.h"
#include "me/steam/SteamTransport.h"

namespace me {

namespace {

class SteamPackage final : public Package, public ITransportProvider, public IBeforeGraphics {
public:
    ~SteamPackage() override { steam::SteamApi::instance().stop(); }

    void configure(const ProjectSettings& settings) override { steam::SteamApi::instance().configure(settings.get<steam::SteamSettings>()); }

    // Steam's overlay hooks into the graphics while the device is made, so Steam has to be there first. Without an app id
    // the game does not use Steam through this package. A start that fails here is tried again, and said, from C#.
    bool beforeGraphics() override {
        steam::SteamApi& api = steam::SteamApi::instance();
        if (api.settings().appId == 0) return true;
        if (api.start()) api.allowVulkanOverlay();
        if (api.status() != steam::SteamStatus::Restarting) return true;
        logInfo("steam: the game was started outside Steam and starts again through it");
        return false;
    }

    std::string_view scheme() const override { return steam::kScheme; }

    std::unique_ptr<ITransport> connect(const std::string& address, std::string* error) override {
        const uint64_t id = steam::steamIdOf(address);
        if (!id) {
            if (error) *error = "not a player on Steam: " + address;
            return nullptr;
        }
        if (!steam::SteamApi::instance().settings().networking) {
            if (error) *error = "joining over Steam is off (Project Settings > Steam > Play over Steam's network)";
            return nullptr;
        }
        return steam::connectSteam(id, error);
    }

    std::unique_ptr<ITransport> listen(const TransportListenOptions& options, std::string* error) override {
        steam::SteamApi& api = steam::SteamApi::instance();
        const steam::SteamSettings settings = api.settings();
        if (!settings.networking) return nullptr;
        std::string why;
        if (!api.start(&why)) {
            logInfo("local game: not open over Steam: {}", why);  // nothing wrong: a player without Steam
            return nullptr;
        }
        return steam::listenSteam(options, settings.friendsOnly, error);
    }
};

}  // namespace

std::unique_ptr<Package> createSteamPackage() { return std::make_unique<SteamPackage>(); }

}  // namespace me
