// me.steam against a stand-in of Steam's library (FakeSteam.cpp): starting and what can go wrong, versions of interfaces,
// messages for C#, and two players connected over Steam's network (friends only, long messages, a full send buffer, kicks).
//   steam_tests <the stand-in>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "FakeSteam.h"
#include "SteamFlat.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/steam/SteamApi.h"
#include "me/steam/SteamTransport.h"

namespace me {
std::unique_ptr<Package> createSteamPackage();
}
using namespace me;
using steam::SteamApi;
using steam::SteamStatus;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x)                                                         \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(x)) {                                                      \
            ++g_failed;                                                  \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); \
        }                                                                \
    } while (0)

FakeSteamControl* g_steam = nullptr;
void (*g_post)(int32_t, const void*, int32_t) = nullptr;

// Before the stand-in is loaded: the system would find it by its name.
void testNoLibrary() {
    std::printf("without the library\n");
    SteamApi& api = SteamApi::instance();
    std::string error;
    // no library: said where it was looked for, and nothing else happens
    steam::SteamSettings settings;
    settings.sdkPath = "/no/such/sdk";
    settings.appId = 480;
    api.configure(settings);
    CHECK(!api.start(&error) && api.status() == SteamStatus::NoLibrary);
    CHECK(error.find(SteamApi::libraryName()) != std::string::npos && error.find("/no/such/sdk") != std::string::npos);
    CHECK(!api.running() && api.userId() == 0 && !api.function("SteamAPI_InitFlat") && !api.interfaceOf("SteamFriends"));
    api.pump();
    CHECK(!steam::listenSteam({}, true, &error) && !steam::connectSteam(1, &error) && error.find("Steamworks SDK") != std::string::npos);

}

void testStart(const std::string& library) {
    std::printf("starting\n");
    SteamApi& api = SteamApi::instance();
    std::string error;
    steam::SteamSettings settings;
    settings.appId = 480;
    // the library is there, Steam is not; started later it works without starting the game again
    settings.library = library;
    settings.restartThroughSteam = true;
    api.configure(settings);
    g_steam->running = false;
    CHECK(!api.start(&error) && api.status() == SteamStatus::NoSteam);
    g_steam->running = true;
    g_steam->owned = false;
    CHECK(!api.start(&error) && api.status() == SteamStatus::Refused && error.find("no license") != std::string::npos);
    g_steam->owned = true;
    CHECK(api.start(&error) && api.start(&error) && g_steam->initialized == 1 && api.problem().empty());
    CHECK(api.userId() == g_steam->user);
    CHECK(std::getenv("SteamAppId") && std::string(std::getenv("SteamAppId")) == "480");
    // interfaces: the newest the library has, asked for once
    CHECK(api.interfaceOf("SteamFriends") && api.interfaceOf("SteamNetworkingSockets") && api.interfaceOf("SteamFriends") == api.interfaceOf("SteamFriends"));
    CHECK(!api.interfaceOf("SteamNoSuchThing") && !api.function("SteamAPI_NoSuchThing"));

    // messages: kept in order for whoever reads them
    CHECK(api.nextMessageSize() == 0);
    g_post(337, "abc", 3);
    g_post(331, "", 0);
    api.pump();
    SteamApi::Message message;
    CHECK(api.nextMessageSize() == 3 && api.nextMessage(message) && message.id == 337 && message.data.size() == 3 && message.data[1] == 'b');
    CHECK(api.nextMessage(message) && message.id == 331 && message.data.empty() && !api.nextMessage(message));
    for (int i = 0; i < 5000; ++i) g_post(1000 + i, "", 0);
    api.pump();
    CHECK(api.nextMessage(message) && message.id > 1000);  // nobody read them: the oldest are gone, not all memory
    while (api.nextMessage(message)) {}

    api.stop();
    CHECK(!api.running() && g_steam->shutdowns == 1);
    g_steam->restart = true;
    CHECK(!api.start(&error) && api.status() == SteamStatus::Restarting);
    api.stop();
    g_steam->restart = false;
}

// What the game client does before it makes its window.
void testBeforeGraphics(const std::string& library) {
    std::printf("before the graphics\n");
    SteamApi& api = SteamApi::instance();
    const std::unique_ptr<Package> package = createSteamPackage();
    auto* hook = dynamic_cast<IBeforeGraphics*>(package.get());
    CHECK(hook);
    if (!hook) return;
    steam::SteamSettings settings;
    settings.library = library;
    api.configure(settings);
    CHECK(hook->beforeGraphics() && !api.running());  // no app id: Steam is not this package's
    settings.appId = 480;
    settings.restartThroughSteam = true;
    api.configure(settings);
    g_steam->running = false;
    CHECK(hook->beforeGraphics() && !api.running());  // no Steam: the game goes on
    g_steam->running = true;
#ifdef _WIN32
    CHECK(!std::getenv("ENABLE_VK_LAYER_VALVE_steam_overlay_1"));
#endif
    const int before = g_steam->initialized;
    CHECK(hook->beforeGraphics() && api.running() && api.start() && g_steam->initialized == before + 1);  // C# starts it again: once
#ifdef _WIN32
    const char* layer = std::getenv("ENABLE_VK_LAYER_VALVE_steam_overlay_1");
    CHECK(layer && std::string(layer) == "1");
#endif
    api.stop();
    g_steam->restart = true;
    CHECK(!hook->beforeGraphics());  // Steam starts the game again: this one ends
    api.stop();
    g_steam->restart = false;
}

struct Side {
    std::unique_ptr<ITransport> transport;
    std::vector<NetEvent> events;
    void step() {
        transport->update();
        NetEvent event;
        while (transport->poll(event)) events.push_back(event);
        transport->flush();
    }
    size_t count(NetEvent::Type type) const {
        size_t n = 0;
        for (const NetEvent& e : events) n += e.type == type ? 1 : 0;
        return n;
    }
    std::string last() const { return events.empty() ? "" : std::string(events.back().data.begin(), events.back().data.end()); }
};

std::vector<uint8_t> pattern(size_t size, uint32_t seed) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) data[i] = static_cast<uint8_t>((i * 31 + seed) >> 3);
    return data;
}

void testNetwork(const std::string& library) {
    std::printf("playing over Steam's network\n");
    CHECK(steam::steamIdOf("steam:76561197960287930") == 76561197960287930ull);
    for (const char* bad : {"steam:", "steam", "steam:12x", "steam:-1", "code:12", "steamy:12", "steam:99999999999999999999999"}) CHECK(steam::steamIdOf(bad) == 0);

    // through the package, as the game client uses it
    auto package = createSteamPackage();
    auto* provider = dynamic_cast<ITransportProvider*>(package.get());
    CHECK(provider && provider->scheme() == "steam");
    if (!provider) return;
    ProjectSettings project;
    project.section("Steam") = {{"appId", 480}, {"library", library}};
    package->configure(project);
    std::string error;
    TransportListenOptions options;
    options.maxConnections = 2;
    options.maxMessageBytes = 3 * 1024 * 1024;

    g_steam->running = false;
    CHECK(!provider->listen(options, &error) && error.empty());  // a player without Steam: nothing to warn about
    CHECK(!provider->connect("steam:12", &error) && error.find("not running") != std::string::npos);
    CHECK(!provider->connect("steam:me", &error) && error.find("steam:me") != std::string::npos);
    g_steam->running = true;

    Side host{provider->listen(options, &error), {}};
    CHECK(host.transport != nullptr);
    if (!host.transport) return;
    TransportReach reach;
    CHECK(host.transport->reach(reach) && reach.platformAddress == "steam:76561197960287930" && reach.publicAddress.empty());
    CHECK(g_steam->relayInits >= 1);

    // a stranger is turned away and told why
    g_steam->connectAs = 76561197960999999ull;
    Side stranger{provider->connect(reach.platformAddress, &error), {}};
    CHECK(stranger.transport != nullptr);
    for (int i = 0; i < 4; ++i) host.step(), stranger.step();
    CHECK(host.events.empty() && stranger.count(NetEvent::Type::Connected) == 0 && stranger.count(NetEvent::Type::Disconnected) == 1);
    CHECK(stranger.last().find("only friends") != std::string::npos);

    // a friend gets in
    g_steam->connectAs = g_steam->friendId;
    Side guest{provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), guest.step();
    CHECK(host.count(NetEvent::Type::Connected) == 1 && guest.count(NetEvent::Type::Connected) == 1);
    if (host.events.empty()) return;
    const ConnectionId friendId = host.events[0].connection;
    host.events.clear();
    guest.events.clear();

    // both channels, both ways, an empty message
    guest.transport->send(1, Channel::Reliable, pattern(5, 1));
    guest.transport->send(1, Channel::Unreliable, pattern(7, 2));
    host.transport->send(friendId, Channel::Reliable, {});
    host.step(), guest.step();
    CHECK(host.events.size() == 2 && host.events[0].channel == Channel::Reliable && host.events[0].data == pattern(5, 1) && host.events[0].connection == friendId);
    CHECK(host.events.size() == 2 && host.events[1].channel == Channel::Unreliable && host.events[1].data == pattern(7, 2));
    CHECK(guest.events.size() == 1 && guest.events[0].data.empty());
    TransportStats stats;
    CHECK(host.transport->stats(friendId, stats) && stats.roundTripMs == 42 && stats.lossPercent == 25 && stats.jitterMs == 3 && stats.bytesIn == 14);
    CHECK(!host.transport->stats(99, stats));

    // messages longer than Steam takes, more than its buffer holds, small ones between them: whole and in order
    host.events.clear();
    guest.events.clear();
    const size_t sizes[] = {2'500'000, 10, steam::flat::kMaxMessage - 1, steam::flat::kMaxMessage, 1'200'000, 3};
    for (uint32_t i = 0; i < 6; ++i) host.transport->send(friendId, i == 4 ? Channel::Unreliable : Channel::Reliable, pattern(sizes[i], i));
    for (int i = 0; i < 200 && guest.events.size() < 6; ++i) host.step(), guest.step();
    CHECK(guest.events.size() == 6);
    for (uint32_t i = 0; i < 6 && i < guest.events.size(); ++i)
        CHECK(guest.events[i].data == pattern(sizes[i], i) && guest.events[i].channel == (i == 4 ? Channel::Unreliable : Channel::Reliable));

    // too long for the host's limit: that player's connection ends, the other plays on
    Side second{provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), second.step();
    CHECK(host.count(NetEvent::Type::Connected) == 1);
    Side third{provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), third.step();
    CHECK(third.count(NetEvent::Type::Disconnected) == 1 && third.last().find("full") != std::string::npos);
    const ConnectionId secondId = host.events.empty() ? 0 : host.events.back().connection;
    host.events.clear();
    second.transport->send(1, Channel::Reliable, pattern(4 * 1024 * 1024, 5));
    for (int i = 0; i < 50; ++i) host.step(), second.step(), guest.step();
    CHECK(host.events.size() == 1 && host.events[0].type == NetEvent::Type::Disconnected && host.events[0].connection == secondId);
    CHECK(second.count(NetEvent::Type::Disconnected) == 1 && second.last().find("too long") != std::string::npos);
    guest.events.clear();
    host.events.clear();

    // a kick: what was sent before it arrives, then the end, once on each side
    host.transport->send(friendId, Channel::Reliable, pattern(20, 9));
    host.transport->disconnect(friendId);
    for (int i = 0; i < 4; ++i) host.step(), guest.step();
    CHECK(guest.events.size() == 2 && guest.events[0].data == pattern(20, 9) && guest.events[1].type == NetEvent::Type::Disconnected);
    CHECK(host.count(NetEvent::Type::Disconnected) == 1);
    host.transport->send(friendId, Channel::Reliable, pattern(1, 1));  // gone: nothing happens

    // a friend who leaves, a host who closes the game
    host.events.clear();
    guest = {provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), guest.step();
    guest.transport.reset();
    for (int i = 0; i < 4; ++i) host.step();
    CHECK(host.count(NetEvent::Type::Connected) == 1 && host.count(NetEvent::Type::Disconnected) == 1);
    guest = {provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), guest.step();
    host.transport.reset();
    for (int i = 0; i < 4; ++i) guest.step();
    CHECK(guest.count(NetEvent::Type::Disconnected) == 1 && guest.last().find("closed") != std::string::npos);
    // nobody there any more
    guest = {provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) guest.step();
    CHECK(guest.count(NetEvent::Type::Connected) == 0 && guest.count(NetEvent::Type::Disconnected) == 1 && guest.last().find("Timed out") != std::string::npos);
    guest.transport.reset();
    second.transport.reset();
    third.transport.reset();
    stranger.transport.reset();
    CHECK(g_steam->openConnections == 0 && g_steam->listenSockets == 0);
    CHECK(g_steam->received > 0 && g_steam->received == g_steam->released);  // every message given back

    // strangers too, when the game wants that; the network off
    project.section("Steam")["friendsOnly"] = false;
    package->configure(project);
    g_steam->connectAs = 76561197960999999ull;
    host = {provider->listen(options, &error), {}};
    guest = {provider->connect(reach.platformAddress, &error), {}};
    for (int i = 0; i < 4; ++i) host.step(), guest.step();
    CHECK(guest.count(NetEvent::Type::Connected) == 1);
    guest.transport.reset();
    host.transport.reset();
    project.section("Steam")["networking"] = false;
    package->configure(project);
    error.clear();
    CHECK(!provider->listen(options, &error) && error.empty() && !provider->connect("steam:12", &error) && !error.empty());
    const int before = g_steam->shutdowns;
    package.reset();
    CHECK(g_steam->shutdowns == before + 1 && !SteamApi::instance().running());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: steam_tests <stand-in of the Steam library>\n");
        return 2;
    }
    testNoLibrary();
    std::string error;
    void* library = native::open(std::filesystem::absolute(argv[1]), &error);
    const auto control = library ? reinterpret_cast<FakeSteamControl* (*)()>(native::symbol(library, "fakeSteamControl")) : nullptr;
    g_post = library ? reinterpret_cast<void (*)(int32_t, const void*, int32_t)>(native::symbol(library, "fakeSteamPost")) : nullptr;
    if (!control || !g_post) {
        std::printf("no stand-in: %s\n", error.c_str());
        return 2;
    }
    g_steam = control();
    testStart(argv[1]);
    testBeforeGraphics(argv[1]);
    testNetwork(argv[1]);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
