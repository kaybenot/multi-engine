#include "me/runtime/LocalServer.h"

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"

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
        decision.account = remote ? guestPlayerAccount(request.client) : localPlayerAccount();
        server_.completeAuth(request.client, decision);
    }

private:
    ServerHost& server_;
};
}  // namespace

// GUESS (first version): a guest's account is new for every connection, so a friend who joins again
// (or a saved game) does not get their character back. A stable id kept by the friend's client is
// listed in the design doc's open questions.
PlayerAccount guestPlayerAccount(ClientId client) {
    PlayerAccount account;
    account.accountId = "guest-" + std::to_string(client);
    account.displayName = "Guest " + std::to_string(client);
    account.provider = "guest";
    account.claimsJson = "{}";
    return account;
}

PlayerAccount localPlayerAccount() {
    PlayerAccount account;
    account.accountId = "local";
    account.displayName = "Player";
    account.provider = "local";
    account.claimsJson = "{}";
    return account;
}

LocalServer::LocalServer(IGameModule& module, const ComponentRegistry& components, const RpcRegistry& rpcs, const MapRegistry* maps,
                         SceneSource scenes, Settings settings, const PackageSet* packages)
    : module_(module), components_(components), rpcs_(rpcs), maps_(maps), scenes_(std::move(scenes)), settings_(std::move(settings)),
      packages_(packages) {}

LocalServer::~LocalServer() { stop(); }

bool LocalServer::start() {
    if (server_) return true;
    ME_PROFILE_SCOPE("Local server: start");
    network_ = std::make_unique<LoopbackNetwork>(settings_.seed);
    network_->setConditions(settings_.network);
    time_ = accumulator_ = 0.0;

    joined_ = std::make_unique<JoinedTransport>(network_->server());
    server_ = std::make_unique<ServerHost>(serverTransport(), components_, rpcs_, settings_.server);
    server_->setLocal(settings_.local);
    // The player of this game is in memory: no limits; friends over ENet get the server's limits.
    server_->setTrustedConnections([](ConnectionId connection) { return !JoinedTransport::isRemote(connection); });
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
                size_t entities = 0;
                std::vector<std::string> warnings;
                scenes_(instance.map(), [&](const nlohmann::json& scene) {
                    std::vector<EntityId> created;
                    scene::loadWorld(instance.world(), serverPart(scene, components_), &created, &warnings, true);
                    entities += created.size();
                });
                for (const auto& w : warnings) logWarn("{}: {}", instance.name(), w);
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
    if (!server_) {
        joined_.reset();
        network_.reset();
        return;
    }
    server_->closeAllInstances();
    notifyServerDestroyed(packages_, *server_);
    server_.reset();
    joined_.reset();  // friends over the network are disconnected (their client tries again later)
    network_.reset();
}

std::unique_ptr<ITransport> LocalServer::connect() { return network_ ? network_->connect() : nullptr; }

bool LocalServer::openToNetwork(std::unique_ptr<ITransport> listener, std::string* error) {
    if (!server_ || !joined_) {
        if (error) *error = "the local server is not running";
        return false;
    }
    if (!listener) {
        if (error && error->empty()) *error = "no network transport";
        return false;
    }
    joined_->attach(std::move(listener));
    logInfo("local game: open to the network");
    return true;
}

void LocalServer::closeToNetwork() {
    if (!joined_ || !joined_->attached()) return;
    const size_t players = joined_->remoteConnections();
    joined_->detach();  // the server sees them disconnect on its next tick
    logInfo("local game: closed to the network ({} connection(s) dropped)", players);
}

void LocalServer::update(float dt) {
    if (!server_) return;
    time_ += dt;
    network_->setTime(time_);
    const double step = server_->tickInterval();
    accumulator_ += dt;
    int steps = 0;
    while (accumulator_ >= step && steps < 8) {  // cap catch-up after a hitch
        ME_PROFILE_SCOPE("Server tick");
        server_->tick();
        accumulator_ -= step;
        ++steps;
    }
    if (steps == 8) accumulator_ = 0.0;
}

}  // namespace me
