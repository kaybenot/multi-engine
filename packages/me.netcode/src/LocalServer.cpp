#include "me/runtime/LocalServer.h"

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"

namespace me {

namespace {
// Takes every player at once with the same account: a local game without package me.auth.
class LocalAuthenticator final : public IServerAuthenticator {
public:
    explicit LocalAuthenticator(ServerHost& server) : server_(server) {}
    void begin(const AuthRequest& request) override {
        AuthDecision decision;
        decision.accepted = true;
        decision.account = localPlayerAccount();
        server_.completeAuth(request.client, decision);
    }

private:
    ServerHost& server_;
};
}  // namespace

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

    server_ = std::make_unique<ServerHost>(serverTransport(), components_, rpcs_, settings_.server);
    server_->setLocal(settings_.local);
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
        network_.reset();
        return;
    }
    server_->closeAllInstances();
    notifyServerDestroyed(packages_, *server_);
    server_.reset();
    network_.reset();
}

std::unique_ptr<ITransport> LocalServer::connect() { return network_ ? network_->connect() : nullptr; }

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
