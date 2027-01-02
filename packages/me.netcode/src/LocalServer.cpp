#include "me/runtime/LocalServer.h"

#include <monocypher.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <random>

#include "me/assets/Scene.h"
#include "me/core/JobSystem.h"  // kThreads
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/runtime/LocalPlayers.h"

namespace me {

namespace {
// Takes every player at once: a local game without package me.auth. The player in memory always has the
// same account ("local"), so a saved game finds them again; friends who came over the network
// (openToNetwork) are guests.
class LocalAuthenticator final : public IServerAuthenticator {
public:
    explicit LocalAuthenticator(ServerHost& server) : server_(server) {}
    void begin(const AuthRequest& request) override {
        AuthDecision decision;
        decision.accepted = true;
        const bool remote = JoinedTransport::isRemote(server_.connectionOfClient(request.client));
        if (!remote) {
            // the others on this screen say which one they are (localPlayerCredentials)
            int32_t number = 0;
            if (request.provider == kLocalPlayerProvider)
                std::from_chars(reinterpret_cast<const char*>(request.credential.data()),
                                reinterpret_cast<const char*>(request.credential.data()) + request.credential.size(), number);
            decision.account = localPlayerAccount(number);
            server_.completeAuth(request.client, decision);
            return;
        }
        // A friend over the network: their client's guest id (guestCredentials) makes the account stable, so they
        // get their character back after joining again or after the host loads a saved game.
        std::string_view id;
        if (request.provider == kGuestProvider)
            id = std::string_view(reinterpret_cast<const char*>(request.credential.data()), request.credential.size());
        if (!id.empty() && !validGuestId(id)) {
            decision.accepted = false;
            decision.code = reject::kAuthFailed;
            decision.reason = "malformed guest id";
            server_.completeAuth(request.client, decision);
            return;
        }
        decision.account = guestPlayerAccount(request.client, id);
        // The same id twice at once (one PC, two game windows): the second one is refused, as a second login.
        for (ClientId other : server_.clients()) {
            const PlayerAccount* account = server_.accountOf(other);
            if (!id.empty() && account && account->accountId == decision.account.accountId) {
                decision.accepted = false;
                decision.code = reject::kDuplicateLogin;
                decision.reason = "this guest is already in the game";
                break;
            }
        }
        server_.completeAuth(request.client, decision);
    }

private:
    ServerHost& server_;
};
}  // namespace

PlayerAccount guestPlayerAccount(ClientId client, std::string_view guestId) {
    PlayerAccount account;
    if (guestId.empty()) {  // a client without a guest id (an older one, a test): new for every connection
        account.accountId = "guest-" + std::to_string(client);
        account.displayName = "Guest " + std::to_string(client);
    } else {
        // A hash of the id, never the id itself: whoever knows a guest's id can play as them, and game code may show
        // account ids to other players.
        uint8_t hash[32];
        crypto_blake2b(hash, sizeof(hash), reinterpret_cast<const uint8_t*>(guestId.data()), guestId.size());
        static constexpr char kHex[] = "0123456789abcdef";
        std::string hex;
        for (int i = 0; i < 10; ++i) {
            hex += kHex[hash[i] >> 4];
            hex += kHex[hash[i] & 15];
        }
        account.accountId = "guest:" + hex;
        account.displayName = "Guest " + hex.substr(0, 4);
    }
    account.provider = kGuestProvider;
    account.claimsJson = "{}";
    return account;
}

bool validGuestId(std::string_view id) {
    if (id.size() < 16 || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    });
}

std::string newGuestId() {
    std::random_device device;
    static constexpr char kHex[] = "0123456789abcdef";
    std::string id;
    for (int i = 0; i < 32; ++i) id += kHex[device() & 15u];
    return id;
}

std::string loadOrCreateGuestId(const std::filesystem::path& file) {
    if (file.empty()) return newGuestId();
    std::error_code ec;
    if (std::ifstream in(file); in) {
        std::string id;
        std::getline(in, id);
        while (!id.empty() && (id.back() == '\r' || id.back() == ' ')) id.pop_back();
        if (validGuestId(id)) return id;
    }
    std::string id = newGuestId();
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::trunc);
    if (out) out << id << '\n';
    if (!out) logWarn("guest id: cannot write {} (a new id next time)", file.string());
    return id;
}

namespace {
class GuestCredentials final : public ICredentialSource {
public:
    explicit GuestCredentials(std::string id) : id_(std::move(id)) {}
    State poll(std::string& provider, std::vector<uint8_t>& credential) override {
        provider = kGuestProvider;
        credential.assign(id_.begin(), id_.end());
        return State::Ready;
    }

private:
    std::string id_;
};
}  // namespace

std::unique_ptr<ICredentialSource> guestCredentials(std::string guestId) {
    if (!validGuestId(guestId)) return nullptr;
    return std::make_unique<GuestCredentials>(std::move(guestId));
}

PlayerAccount localPlayerAccount(int32_t number) {
    PlayerAccount account;
    account.accountId = number > 0 ? "local:" + std::to_string(number + 1) : "local";
    account.displayName = number > 0 ? "Player " + std::to_string(number + 1) : "Player";
    account.provider = "local";
    account.claimsJson = "{}";
    return account;
}

LocalServer::LocalServer(IGameModule& module, const ComponentRegistry& components, const RpcRegistry& rpcs, const MapRegistry* maps,
                         SceneSource scenes, Settings settings, const PackageSet* packages)
    : module_(module), components_(components), rpcs_(rpcs), maps_(maps), settings_(std::move(settings)), packages_(packages) {
    if (scenes)
        scenes_ = std::make_unique<MapScenes>(components_, [scenes = std::move(scenes)](const std::string& map, MapPart, const MapScenes::SceneSink& scene,
                                                                                       std::vector<std::string>&) { scenes(map, scene); });
}

LocalServer::~LocalServer() { stop(); }

bool LocalServer::prepare(const std::string& map) {
    if (!scenes_ || prepared_.contains(map)) return true;
    auto ready = scenes_->request(map, MapPart::Server);
    if (ready) prepared_.emplace(map, std::move(ready));
    return prepared_.contains(map);
}

bool LocalServer::start() {
    if (server_) return true;
    ME_PROFILE_SCOPE("Local server: start");
    network_ = std::make_unique<LoopbackNetwork>(settings_.seed);
    network_->setConditions(settings_.network);
    time_ = accumulator_ = 0.0;

    joined_ = std::make_unique<JoinedTransport>(network_->server());
    server_ = std::make_unique<ServerHost>(serverTransport(), components_, rpcs_, settings_.server);
    server_->setLocal(settings_.local);
    server_->setStartBudget(settings_.startBudgetMs);
    // The player of this game is in memory: no limits; friends over ENet get the server's limits.
    server_->setTrustedConnections([](ConnectionId connection) { return !JoinedTransport::isRemote(connection); });
    // Everyone at this computer is the host (Net.IsHost). Play mode, where everyone is in memory, picks one test client instead.
    server_->setHostConnection([](ConnectionId connection) { return !JoinedTransport::isRemote(connection); });
    // In memory no limit (server.snapshotBudgetBytes, usually 0); over the network the network's budget.
    server_->setConnectionBudget([remote = settings_.remoteSnapshotBudgetBytes](ConnectionId connection, uint32_t fallback) {
        return JoinedTransport::isRemote(connection) ? remote : fallback;
    });
    notifyServerCreated(packages_, *server_);
    if (maps_ && !maps_->empty()) server_->setMaps(maps_);
    // Every map instance: the packages attach to it, its map's scenes become its initial state (clients
    // receive them through replication and create their ClientOnly and Static entities themselves),
    // then the game code starts.
    server_->setInstanceCallbacks(
        [this](MapInstance& instance) {
            notifyInstanceCreated(packages_, instance);
            if (const nlohmann::json* saved = instance.restoredWorld()) {  // a loaded saved game: its world, its ids
                std::vector<EntityId> created;  // (another version's differences: ServerHost::restoreState reports them)
                scene::loadWorld(instance.world(), *saved, &created, nullptr, true);
                logInfo("{}: loaded from a saved game ({} entities)", instance.name(), created.size());
            } else if (scenes_) {
                auto node = prepared_.extract(instance.map());
                const std::shared_ptr<const PreparedMap> map = node ? std::move(node.mapped()) : scenes_->get(instance.map(), MapPart::Server);
                const size_t entities = map->place(instance.world(), true).size();
                for (const auto& w : map->warnings) logWarn("{}: {}", instance.name(), w);
                logInfo("{}: started ({} entities)", instance.name(), entities);
            }
            instance.setListener(module_.createServerListener(instance));
            instance.start();
        },
        [this](MapInstance& instance) { notifyInstanceDestroyed(packages_, instance); });
    // Game code of the whole process (C# GlobalSystem: chat, parties, matchmaking) starts first.
    server_->setProcessListener(module_.createProcessListener(*server_));
    // Who may play (package me.auth); without it everyone (a local game: as the player "local").
    if (auto authenticator = module_.createAuthenticator(*server_)) server_->setAuthenticator(std::move(authenticator));
    else if (settings_.localAccount) server_->setAuthenticator(std::make_unique<LocalAuthenticator>(*server_));
    server_->start();
    if (settings_.openDefaultMap) {
        const MapDefinition* start = maps_ ? maps_->defaultMap() : nullptr;
        server_->createInstance(start ? start->name : std::string("Main"));
    }
    return true;
}

void LocalServer::stop() {
    stopThread();
    if (!server_) {
        joined_.reset();
        network_.reset();
        noteNetwork();
        return;
    }
    server_->closeAllInstances();
    notifyServerDestroyed(packages_, *server_);
    server_.reset();
    joined_.reset();  // friends over the network are disconnected (their client tries again later)
    network_.reset();
    noteNetwork();
}

std::unique_ptr<ITransport> LocalServer::connect() { return network_ ? network_->connect() : nullptr; }

bool LocalServer::openToNetwork(std::unique_ptr<ITransport> listener, std::string* error) {
    auto guard = lock();
    if (!server_ || !joined_) {
        if (error) *error = "the local server is not running";
        return false;
    }
    if (!listener) {
        if (error && error->empty()) *error = "no network transport";
        return false;
    }
    joined_->attach(std::move(listener));
    noteNetwork();
    logInfo("local game: open to the network");
    return true;
}

void LocalServer::noteNetwork() {
    open_.store(joined_ && joined_->attached(), std::memory_order_release);
    remotes_.store(joined_ ? joined_->remoteConnections() : 0, std::memory_order_release);
}

bool LocalServer::networkReach(TransportReach& out) const {
    const std::unique_lock server(mutex_, std::try_to_lock);
    const std::scoped_lock guard(reachMutex_);
    if (server.owns_lock()) {
        reach_ = {};
        reachKnown_ = joined_ && joined_->reach(reach_);
    }
    if (reachKnown_ && open_) out = reach_;
    return reachKnown_ && open_;
}

void LocalServer::holdUnlessShared(bool hold) {
    const std::unique_lock guard(mutex_, std::try_to_lock);
    if (guard.owns_lock() && server_) server_->setHeld(hold && joined_->remoteConnections() == 0);
}

void LocalServer::closeToNetwork() {
    auto guard = lock();
    if (!joined_ || !joined_->attached()) return;
    const size_t players = joined_->remoteConnections();
    joined_->detach();  // the server sees them disconnect on its next tick
    noteNetwork();
    logInfo("local game: closed to the network ({} connection(s) dropped)", players);
}

int LocalServer::update(float dt) {
    if (threaded()) return 0;  // its own thread ticks it
    auto guard = lock();
    return step(dt);
}

int LocalServer::step(float dt) {
    if (!server_) return 0;
    time_ += dt;
    network_->setTime(time_);
    const double interval = server_->tickInterval();
    accumulator_ += dt;
    int steps = 0;
    // cap catch-up after a hitch: 8 ticks, at high tick rates 0.15 s of them (many ticks a frame are normal there)
    const int most = std::max(8, static_cast<int>(std::ceil(0.15 / interval)));
    while (accumulator_ >= interval && steps < most) {
        ME_PROFILE_SCOPE("Server tick");
        server_->tick();
        accumulator_ -= interval;
        ++steps;
        if (server_->starting()) accumulator_ = 0.0;  // (one step of a map's start a frame, not to catch up)
    }
    if (steps == most) accumulator_ = 0.0;
    if (steps > 0) noteNetwork();
    ticks_.fetch_add(static_cast<uint64_t>(steps), std::memory_order_relaxed);
    return steps;
}

bool LocalServer::startThread() {
    if (!server_ || !kThreads) return false;  // (a page has no threads: update() goes on ticking it)
    if (threaded()) return true;
    {
        auto guard = lock();
        quit_ = false;
    }
    thread_ = std::thread([this] { threadMain(); });
    logInfo("local server: ticking on its own thread");
    return true;
}

void LocalServer::stopThread() {
    if (!thread_.joinable()) return;
    {
        auto guard = lock();
        quit_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void LocalServer::threadMain() {
    profiling::setThreadName("Local server");
    using Clock = std::chrono::steady_clock;
    auto last = Clock::now();
    std::unique_lock guard(mutex_);
    while (!quit_) {
        const auto now = Clock::now();
        // a long stop (a debugger, the system asleep) is one hitch: at most the catch-up of step()
        const float dt = std::min(std::chrono::duration<float>(now - last).count(), 1.0f);
        last = now;
        step(dt);
        // sleep until the next tick is due (the lock is free meanwhile: the client may save, open the game, ...)
        const double interval = server_ ? server_->tickInterval() : 0.05;
        const double wait = std::max(0.0, interval - accumulator_);
        wake_.wait_for(guard, std::chrono::duration<double>(wait), [this] { return quit_; });
    }
}

}  // namespace me
