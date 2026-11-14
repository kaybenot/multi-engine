#include "me/runtime/PlaySession.h"

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/world/Builtins.h"

namespace me {

PlaySession::PlaySession(IGameModule& module, PlaySettings settings, const PackageSet* modules)
    : module_(module), modules_(modules), settings_(settings) {}

PlaySession::~PlaySession() { stop(); }

bool PlaySession::start() {
    if (running_) return true;
    ME_PROFILE_SCOPE("Play: start");
    registerBuiltins(components_);
    if (modules_) modules_->registerComponents(components_);
    if (!module_.registerTypes(components_, rpcs_)) {
        logError("play: module '{}' failed to register its types", module_.name());
        return false;
    }
    components_.finalize();
    logInfo("play: {} components, {} rpcs, schema {:#018x}", components_.count(), rpcs_.count(),
            combinedSchemaHash(components_, rpcs_));

    network_ = std::make_unique<LoopbackNetwork>(settings_.seed);
    network_->setConditions(settings_.network);

    server_ = std::make_unique<ServerHost>(network_->server(), components_, rpcs_, settings_.server);
    notifyServerCreated(modules_, *server_);
    if (!settings_.sceneJson.empty()) {
        try {
            scene_ = nlohmann::json::parse(settings_.sceneJson);
        } catch (const std::exception& e) {
            scene_ = nullptr;
            logError("play: invalid scene: {}", e.what());
        }
    }
    // Every map instance: the packages attach to it, the scene becomes its initial state (clients
    // receive it through replication and create its ClientOnly and Static entities themselves, see
    // addClient()), then the game code starts.
    server_->setInstanceCallbacks(
        [this](MapInstance& instance) {
            notifyInstanceCreated(modules_, instance);
            if (scene_.is_object()) {
                std::vector<EntityId> created;
                std::vector<std::string> warnings;
                scene::loadWorld(instance.world(), serverPart(scene_, components_), &created, &warnings, true);
                for (const auto& w : warnings) logWarn("scene: {}", w);
                logInfo("play: scene loaded into {} ({} entities)", instance.name(), created.size());
            }
            instance.setListener(module_.createServerListener(instance));
            instance.start();
        },
        [this](MapInstance& instance) { notifyInstanceDestroyed(modules_, instance); });
    server_->createInstance("Main");

    for (int i = 0; i < settings_.clientCount; ++i) addClient();
    running_ = true;
    return true;
}

int PlaySession::addClient() {
    auto client = std::make_unique<ClientHost>(network_->connect(), components_, rpcs_, settings_.client);
    notifyClientCreated(modules_, *client);
    if (scene_.is_object()) loadClientPart(client->world(), scene_);  // before game code starts: cameras are there for OnStart
    client->setListener(module_.createClientListener(*client, nextClientIndex_++));
    clients_.push_back(std::move(client));
    return static_cast<int>(clients_.size()) - 1;
}

void PlaySession::removeClient(int index) {
    if (index < 0 || index >= clientCount()) return;
    notifyClientDestroyed(modules_, *clients_[index]);
    clients_.erase(clients_.begin() + index);  // destroying the endpoint disconnects it
}

void PlaySession::stop() {
    if (!running_ && !server_) return;
    // Clients first (they hold transports into the network), then the server, then the network.
    for (auto& c : clients_) notifyClientDestroyed(modules_, *c);
    if (server_) {
        server_->closeAllInstances();
        notifyServerDestroyed(modules_, *server_);
    }
    clients_.clear();
    server_.reset();
    network_.reset();
    running_ = false;
}

void PlaySession::update(float dt) {
    if (!running_) return;
    time_ += dt;
    network_->setTime(time_);

    const double step = server_->tickInterval();
    serverAccumulator_ += dt;
    int steps = 0;
    while (serverAccumulator_ >= step && steps < 8) {  // cap catch-up after a hitch
        ME_PROFILE_SCOPE("Server tick");
        server_->tick();
        serverAccumulator_ -= step;
        ++steps;
    }
    if (steps == 8) serverAccumulator_ = 0.0;

    for (auto& c : clients_) {
        ME_PROFILE_SCOPE("Client update");
        c->update(dt);
    }
}

}  // namespace me
