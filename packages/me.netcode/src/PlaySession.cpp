#include "me/runtime/PlaySession.h"

#include <cstdlib>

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

    // The maps and their scenes.
    for (const PlayMap& m : settings_.maps) {
        std::vector<nlohmann::json>& scenes = scenes_[m.map.name];
        for (const std::string& text : m.scenesJson) {
            try {
                scenes.push_back(nlohmann::json::parse(text));
            } catch (const std::exception& e) {
                logError("play: map {}: invalid scene: {}", m.map.name, e.what());
            }
        }
        if (m.cells) {  // the server holds every cell; clients stream them (see addClient)
            scenes.push_back(m.cells->global);
            for (const auto& [c, cell] : m.cells->cells) scenes.push_back(cell);
            cells_[m.map.name] = m.cells;
        }
        maps_.add(m.map);
    }
    if (!settings_.startMap.empty() && !maps_.setDefault(settings_.startMap)) logWarn("play: no map {} to start in", settings_.startMap);

    // The server: the maps' scenes (as given: the editor passes the open scene with unsaved changes),
    // the packages, the game code (me.auth: the dev provider in play mode; without it everyone, without
    // accounts). The start map runs from the beginning (the editor shows its world before anyone joins).
    LocalServer::Settings server;
    server.server = settings_.server;
    server.network = settings_.network;
    server.seed = settings_.seed;
    server.localAccount = settings_.localAccount;
    local_ = std::make_unique<LocalServer>(
        module_, components_, rpcs_, &maps_,
        [this](const std::string& map, const LocalServer::SceneLoader& load) {
            if (auto it = scenes_.find(map); it != scenes_.end())
                for (const nlohmann::json& scene : it->second) load(scene);
        },
        server, modules_);
    if (!local_->start()) {
        local_.reset();
        return false;
    }
    // Test clients may start somewhere else (Play Settings: a map / an instance per client).
    local_->server().setJoinPlacement([this](ClientId client, ConnectionId link) { return placeTestClient(client, link); });

    for (int i = 0; i < settings_.clientCount; ++i) addClient();
    running_ = true;
    return true;
}

PlayMap PlayMap::fromScene(std::string name, std::string sceneJson) {
    PlayMap m;
    m.map.name = std::move(name);  // Shared, its one scene given as JSON (not a file)
    m.scenesJson.push_back(std::move(sceneJson));
    return m;
}

std::string PlaySession::startOf(int clientIndex) const {
    if (clientIndex >= 0 && clientIndex < static_cast<int>(settings_.clientStartMaps.size()) && !settings_.clientStartMaps[clientIndex].empty())
        return settings_.clientStartMaps[clientIndex];
    return maps_.defaultMap() ? maps_.defaultMap()->name : std::string();
}

MapInstance* PlaySession::placeTestClient(ClientId client, ConnectionId link) {
    auto it = clientOfLink_.find(link);
    if (it == clientOfLink_.end()) return nullptr;
    std::string map = startOf(it->second);
    int ordinal = 0;  // "Map#2": the map's 2nd instance
    if (const size_t hash = map.rfind('#'); hash != std::string::npos) {
        ordinal = std::atoi(map.c_str() + hash + 1);
        map.resize(hash);
    }
    if (!maps_.find(map)) return nullptr;
    ServerHost& server = local_->server();
    if (ordinal <= 0) return server.placeFor(map, client);
    std::vector<MapInstance*> mine;
    for (const auto& i : server.instances())
        if (i->map() == map) mine.push_back(i.get());
    while (static_cast<int>(mine.size()) < ordinal) mine.push_back(&server.createInstance(map));
    return mine[static_cast<size_t>(ordinal - 1)];
}

int PlaySession::addClient() {
    // The client connects once it has its credential (me.auth; at once without it). The loopback network
    // numbers links 1, 2, ... in the order they connect, which is the order clients get their credentials.
    const int index = nextClientIndex_;
    auto connect = [this, index](std::string*) -> std::unique_ptr<ITransport> {
        clientOfLink_[++linksMade_] = index;
        return local_->connect();
    };
    auto client = std::make_unique<ClientHost>(ClientHost::TransportFactory(connect), components_, rpcs_, settings_.client);
    notifyClientCreated(modules_, *client);
    client->setCredentialSource(module_.createCredentialSource(*client, index));
    // The client part of a map (ClientOnly and Static entities): the start map now, before game
    // code starts (cameras are there for OnStart), others when the server moves the client.
    client->setMapLoader([this](ClientHost& host, const std::string& map) {
        std::vector<EntityId> created;
        auto cells = cells_.find(map);
        if (auto it = scenes_.find(map); it != scenes_.end()) {
            // a streaming map: its scenes and the cells' global part now (the cells come last in scenes_)
            const size_t count = cells == cells_.end() ? it->second.size() : it->second.size() - cells->second->cells.size();
            for (size_t i = 0; i < count; ++i) {
                const std::vector<EntityId> part = loadClientPart(host.world(), it->second[i]);
                created.insert(created.end(), part.begin(), part.end());
            }
        }
        if (cells != cells_.end()) {
            const MapDefinition* def = maps_.find(map);
            host.setCellStreamer(std::make_unique<CellStreamer>(cellsFromMemory(cells->second, def ? def->streaming.cellSize : 256.0f)));
        }
        return created;
    });
    if (std::string start = startOf(nextClientIndex_); !start.empty()) client->preloadMap(start.substr(0, start.rfind('#')));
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
    if (!running_ && !local_) return;
    // Clients first (they hold transports into the network), then the server and its network. The
    // packages hear about the clients' end before the server's (as before the split into LocalServer).
    for (auto& c : clients_) notifyClientDestroyed(modules_, *c);
    if (local_ && local_->running()) local_->server().closeAllInstances();
    clients_.clear();
    local_.reset();
    running_ = false;
}

void PlaySession::update(float dt) {
    if (!running_) return;
    local_->update(dt);  // the server first: clients see this frame's ticks
    for (auto& c : clients_) {
        ME_PROFILE_SCOPE("Client update");
        c->update(dt);
    }
}

}  // namespace me
