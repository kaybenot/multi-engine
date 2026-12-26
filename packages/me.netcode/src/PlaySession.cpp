#include "me/runtime/PlaySession.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/runtime/SaveGames.h"
#include "me/world/Builtins.h"

namespace me {

PlaySession::PlaySession(IGameModule& module, PlaySettings settings, const PackageSet* modules)
    : module_(module), modules_(modules), settings_(settings) {}

PlaySession::~PlaySession() { stop(); }

bool PlaySession::start() {
    if (running_) return true;
    ME_PROFILE_SCOPE("Play: start");
    registerBuiltins(components_, settings_.positions);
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
    server.local = settings_.gameType == GameType::Singleplayer;  // multiplayer: it stands in for the dedicated server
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
    clientScenes_ = std::make_unique<MapScenes>(
        components_, [this](const std::string& map, MapPart, const MapScenes::SceneSink& scene, std::vector<std::string>&) {
            const auto it = scenes_.find(map);
            if (it == scenes_.end()) return;
            // a streaming map: its scenes and the cells' global part (the cells come last in scenes_)
            const auto cells = cells_.find(map);
            const size_t count = cells == cells_.end() ? it->second.size() : it->second.size() - cells->second->cells.size();
            for (size_t i = 0; i < count; ++i) scene(it->second[i]);
        });
    local_->server().setMapReady([this](ClientId client, const std::string& map) { return mapReady(client, map); });
    // Test clients may start somewhere else (Play Settings: a map / an instance per client).
    local_->server().setJoinPlacement([this](ClientId client, ConnectionId link) { return placeTestClient(client, link); });

    // Every test client is in memory: the host is the one that started the local game.
    local_->server().setHostConnection([this](ConnectionId link) {
        const auto it = clientOfLink_.find(link);
        if (it == clientOfLink_.end()) return false;
        const TestClient* state = stateOfIndex(it->second);
        return state && state->screen == hostIndex_;  // everyone on the host's screen
    });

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
    if (const int at = positionOfIndex(clientIndex); at >= 0) clientIndex = states_[static_cast<size_t>(at)].screen;  // with their screen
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
    const int index = nextClientIndex_++;
    states_.push_back({index, initialMode(), {}, index, 0});
    screens_[index] = std::make_unique<Screen>();
    if (hostIndex_ < 0 && states_.back().mode == SessionMode::Local) hostIndex_ = index;
    clients_.push_back(makeClient(index));
    return static_cast<int>(clients_.size()) - 1;
}

SessionMode PlaySession::initialMode() const {
    if (settings_.startMode == StartMode::Menu) return SessionMode::None;
    return settings_.gameType == GameType::Singleplayer ? SessionMode::Local : SessionMode::Remote;
}

std::unique_ptr<ClientHost> PlaySession::makeClient(int index) {
    // The client connects once it has somewhere to go (Session: at once with Start mode Auto) and its
    // credential (me.auth; at once without it). The loopback network numbers links 1, 2, ... in the
    // order they connect, which is the order clients get their credentials.
    auto connect = [this, index](std::string*) -> std::unique_ptr<ITransport> {
        clientOfLink_[++linksMade_] = index;
        auto transport = local_->connect();
        if (auto it = clientNets_.find(index); it != clientNets_.end()) local_->network().setLinkConditions(linksMade_, it->second);
        return transport;
    };
    auto client = std::make_unique<ClientHost>(ClientHost::TransportFactory(connect), components_, rpcs_, settings_.client);
    client->setLoadingScreen(&loadingScreenOf(index));
    notifyClientCreated(modules_, *client);
    auto credentials = module_.createCredentialSource(*client, index);
    // without package me.auth the others on a screen have accounts of their own, as in a local game
    if (const TestClient* state = stateOfIndex(index); !credentials && state && state->player > 0)
        credentials = localPlayerCredentials(state->player);
    client->setCredentialSource(gatedCredentials(
        [this, index] {
            const TestClient* state = stateOfIndex(index);
            const TestClient* screen = state ? stateOfIndex(state->screen) : nullptr;
            return screen && screen->mode != SessionMode::None;
        },
        std::move(credentials)));
    // The client part of a map (ClientOnly and Static entities): the start map now, before game
    // code starts (cameras are there for OnStart), others when the server moves the client.
    client->setMaps(&maps_);  // packages find a map's files through it (its navigation mesh)
    client->setMapScenes(clientScenes_.get(), [this](ClientHost& host, const std::string& map) {
        if (auto cells = cells_.find(map); cells != cells_.end()) {
            const MapDefinition* def = maps_.find(map);
            host.setCellStreamer(std::make_unique<CellStreamer>(cellsFromMemory(cells->second, def ? def->streaming.cellSize : 256.0f)));
        }
    });
    if (std::string start = startOf(index); !start.empty()) client->preloadMap(start.substr(0, start.rfind('#')));
    client->setListener(module_.createClientListener(*client, index));
    return client;
}

void PlaySession::removeClient(int index) {
    if (index < 0 || index >= clientCount()) return;
    const TestClient state = states_[static_cast<size_t>(index)];
    if (state.player > 0) {  // one of several on a screen: only that player goes
        if (Screen* screen = screens_[state.screen].get()) screen->players.erase(state.player);
        dropClient(index);
        return;
    }
    if (state.index == hostIndex_) hostIndex_ = -1;
    for (int i = clientCount() - 1; i >= 0; --i)
        if (states_[static_cast<size_t>(i)].screen == state.index) dropClient(i);
    screens_.erase(state.index);
}

void PlaySession::dropClient(int position) {
    notifyClientDestroyed(modules_, *clients_[static_cast<size_t>(position)]);
    clients_.erase(clients_.begin() + position);  // destroying the endpoint disconnects it
    states_.erase(states_.begin() + position);
}

// ---- several people on a test client's screen

int PlaySession::positionOfIndex(int index) const {
    for (size_t i = 0; i < states_.size(); ++i)
        if (states_[i].index == index) return static_cast<int>(i);
    return -1;
}

int PlaySession::screenOf(int index) const {
    if (index < 0 || index >= clientCount()) return index;
    const int at = positionOfIndex(states_[static_cast<size_t>(index)].screen);
    return at < 0 ? index : at;
}

std::vector<int> PlaySession::screenClients(int index) const {
    std::vector<int> out;
    if (index < 0 || index >= clientCount()) return out;
    const int screen = states_[static_cast<size_t>(index)].screen;
    for (int i = 0; i < clientCount(); ++i)
        if (states_[static_cast<size_t>(i)].screen == screen) out.push_back(i);
    std::sort(out.begin(), out.end(), [this](int a, int b) { return states_[static_cast<size_t>(a)].player < states_[static_cast<size_t>(b)].player; });
    return out;
}

LocalPlayers& PlaySession::screenPlayers(int index) { return screens_.at(states_.at(static_cast<size_t>(index)).screen)->players; }

void PlaySession::setScreenInput(int index, InputState* input) {
    if (index < 0 || index >= clientCount()) return;
    screenPlayers(index).setDevices(input);
    if (input) return;
    for (int i : screenClients(index)) clients_[static_cast<size_t>(i)]->setInput(nullptr);
}

LocalPlayers* PlaySession::localPlayers(const ClientHost& client) {
    const int at = positionOf(client);
    return at < 0 ? nullptr : &screenPlayers(at);
}

int32_t PlaySession::localPlayerNumber(const ClientHost& client) const {
    const int at = positionOf(client);
    return at < 0 ? 0 : states_[static_cast<size_t>(at)].player;
}

int32_t PlaySession::firstPlayerIndex(const ClientHost& client) const {
    const int at = positionOf(client);
    return at < 0 ? 0 : states_[static_cast<size_t>(at)].screen;
}

ClientHost* PlaySession::localPlayerClient(const ClientHost& client, int32_t number) {
    for (int i : screenClients(positionOf(client)))
        if (states_[static_cast<size_t>(i)].player == number) return clients_[static_cast<size_t>(i)].get();
    return nullptr;
}

int32_t PlaySession::addLocalPlayer(ClientHost& client, int32_t gamepad, bool keyboardAndMouse, std::string* error) {
    LocalPlayers* players = localPlayers(client);
    if (!players) {
        if (error) *error = "not a client of this play session";
        return -1;
    }
    return players->add(gamepad, keyboardAndMouse).number;  // the client: updateScreens
}

bool PlaySession::removeLocalPlayer(ClientHost& client, int32_t number) {
    LocalPlayers* players = localPlayers(client);
    return players && players->remove(number);
}

LoadingScreen& PlaySession::loadingScreen(int index) { return loadingScreenOf(states_.at(static_cast<size_t>(index)).index); }

LoadingScreen& PlaySession::loadingScreenOf(int number) {
    std::unique_ptr<LoadingScreen>& screen = loading_[number];
    if (!screen) {
        screen = std::make_unique<LoadingScreen>();
        screen->setSettings(settings_.loadingScreen);
    }
    return *screen;
}

void PlaySession::holdPlayServer() {
    bool hold = settings_.loadingScreen.pauseLocalGame && settings_.gameType != GameType::Multiplayer && local_->server().isLocal();
    int screen = -1;  // everybody who plays sits at one screen, and all of them wait
    for (int i = 0; hold && i < clientCount(); ++i) {
        if (mode(*clients_[static_cast<size_t>(i)]) == SessionMode::None) continue;
        const int here = states_[static_cast<size_t>(i)].screen;
        hold = (screen < 0 || screen == here) && waitsBehindLoadingScreen(*clients_[static_cast<size_t>(i)]);
        screen = here;
    }
    local_->server().setHeld(hold && screen >= 0);
}

// As in a game (GameSession::localMapReady): a map opens once it is read, behind the screen of the player who goes there.
bool PlaySession::mapReady(ClientId client, const std::string& map) {
    bool watched = false;
    for (const auto& c : clients_) {
        LoadingScreen& screen = c->loadingScreen();
        if (!screen.presented()) continue;
        watched = true;
        if (c->id() != client || !local_->server().isLocal()) continue;  // (a dedicated server moves the player when it has the map)
        if (!screen.changingMap() || screen.map() != map) {
            screen.beginMap(map);
            if (const MapDefinition* def = maps_.find(map)) screen.setMapDocument(def->loadingScreen);
        }
        if (screen.covers() && !screen.covered()) {
            local_->prepare(map);
            return false;
        }
    }
    return !watched || local_->prepare(map);
}

void PlaySession::updateScreens() {
    for (auto& [owner, screen] : screens_) {
        const int first = positionOfIndex(owner);
        if (first < 0) continue;
        const bool inGame = states_[static_cast<size_t>(first)].mode != SessionMode::None;
        // who left, or the game they were in did
        for (int i = clientCount() - 1; i >= 0; --i) {
            const TestClient& state = states_[static_cast<size_t>(i)];
            if (state.screen == owner && state.player > 0 && (!inGame || !screen->players.find(state.player))) dropClient(i);
        }
        std::vector<int32_t> gone;
        for (const auto& player : screen->players.all())
            if (player->leaving) gone.push_back(player->number);
        for (int32_t number : gone) screen->players.erase(number);
        // who joined (their code starts here and may add players: they are next frame's)
        std::vector<int32_t> numbers;
        for (const auto& player : screen->players.all())
            if (player->number != 0 && inGame) numbers.push_back(player->number);
        for (const int32_t number : numbers) {
            auto [known, added] = screen->clientOf.try_emplace(number, nextClientIndex_);
            if (added) ++nextClientIndex_;
            const int index = known->second;
            if (positionOfIndex(index) >= 0) continue;
            LocalPlayer* player = screen->players.find(number);
            player->input.cursorMode = kCursorFree;
            player->input.textInput = 0;
            states_.push_back({index, SessionMode::None, {}, owner, number});
            clients_.push_back(makeClient(index));
            logInfo("play: player {} joined the screen of client {} (client {})", number + 1, owner, index);
        }
        screen->players.beginFrame();
        if (!screen->players.devices()) continue;
        for (size_t i = 0; i < states_.size(); ++i)
            if (states_[i].screen == owner)
                if (LocalPlayer* player = screen->players.find(states_[i].player)) clients_[i]->setInput(screen->players.inputOf(*player));
    }
}

// ---- Session (C#) of the test clients

int PlaySession::positionOf(const ClientHost& client) const {
    for (size_t i = 0; i < clients_.size(); ++i)
        if (clients_[i].get() == &client) return static_cast<int>(i);
    return -1;
}

PlaySession::TestClient* PlaySession::stateOfIndex(int index) {
    for (TestClient& s : states_)
        if (s.index == index) return &s;
    return nullptr;
}

SessionMode PlaySession::mode(const ClientHost& client) const {
    const int at = positionOf(client);
    if (at < 0) return SessionMode::None;
    const int screen = positionOfIndex(states_[at].screen);  // the people on a screen go together
    return screen < 0 ? SessionMode::None : states_[screen].mode;
}

bool PlaySession::startLocal(ClientHost& client, const LocalGame& game, std::string* error) {
    const int at = screenOf(positionOf(client));
    if (at < 0) return false;
    if (!canStartLocal()) {
        if (error) *error = "this game has no local server (Project Settings > Player > Game type: multiplayer)";
        return false;
    }
    if (states_[at].mode != SessionMode::None) {
        if (error) *error = "already in a game: Session.Leave first";
        return false;
    }
    if (!game.map.empty()) {
        if (!maps_.find(game.map)) {
            if (error) *error = "no map " + game.map + " in this game";
            return false;
        }
        const auto index = static_cast<size_t>(states_[at].index);
        if (settings_.clientStartMaps.size() <= index) settings_.clientStartMaps.resize(index + 1);
        settings_.clientStartMaps[index] = game.map;
    }
    states_[at].mode = SessionMode::Local;
    if (hostIndex_ < 0) hostIndex_ = states_[at].index;
    states_[at].save = game.save;
    if (!game.save.empty() && saveGameExists(game.save)) pendingLoad_ = game.save;  // between frames
    local_->server().setLocal(true);
    logInfo("play: client {} starts a local game{} (the play server stands in for its local server)", states_[at].index,
            game.map.empty() ? std::string() : " on " + game.map);
    return true;
}

bool PlaySession::connect(ClientHost& client, const std::string& address, std::string* error) {
    const int at = screenOf(positionOf(client));
    if (at < 0) return false;
    if (!canConnect()) {
        if (error)
            *error = "this game does not play over the network (Project Settings > Player > Game type: singleplayer without Host co-op)";
        return false;
    }
    if (states_[at].mode != SessionMode::None) {
        if (error) *error = "already in a game: Session.Leave first";
        return false;
    }
    states_[at].mode = SessionMode::Remote;
    // a local game is running: the client joins it, as a friend does (host co-op)
    if (settings_.gameType == GameType::Both && hostIndex_ < 0) local_->server().setLocal(false);
    logInfo("play: client {} connects to {} (the play server stands in for it)", states_[at].index, address.empty() ? "the server" : address);
    return true;
}

void PlaySession::quit() { logInfo("Session.Quit: a built game closes here; play mode keeps running (stop it with Stop)"); }

void PlaySession::leave(ClientHost& client) {
    const int at = positionOf(client);
    if (at < 0) return;
    if (const int32_t player = states_[at].player; player > 0) screenPlayers(at).remove(player);  // only this one
    else leaving_.push_back(states_[at].index);  // between frames: its code is running now
}

void PlaySession::restartLeaving() {
    for (const int index : std::exchange(leaving_, {})) {
        for (size_t at = 0; at < clients_.size(); ++at) {
            if (states_[at].index != index) continue;
            if (states_[at].mode == SessionMode::Local && !states_[at].save.empty()) {  // like a local game: saved first
                std::string error;
                ServerHost& server = local_->server();
                if (writeSaveGame(states_[at].save, server.saveHeader(states_[at].save, nlohmann::json::object()), server.captureState(), &error))
                    logInfo("play: saved game {} written", states_[at].save);
                else
                    logError("play: cannot save {}: {}", states_[at].save, error);
            }
            states_[at].save.clear();
            notifyClientDestroyed(modules_, *clients_[at]);
            loadingScreenOf(index).cancelMap();
            clients_[at].reset();  // disconnects; the server hears the player left
            states_[at].mode = SessionMode::None;
            if (hostIndex_ == index) hostIndex_ = -1;
            clients_[at] = makeClient(index);
            logInfo("play: client {} left the game (offline again)", index);
            break;
        }
    }
}

void PlaySession::stop() {
    if (!running_ && !local_) return;
    // Clients first (they hold transports into the network), then the server and its network. The
    // packages hear about the clients' end before the server's (as before the split into LocalServer).
    for (auto& c : clients_) notifyClientDestroyed(modules_, *c);
    if (local_ && local_->running()) local_->server().closeAllInstances();
    clients_.clear();
    states_.clear();
    screens_.clear();
    loading_.clear();
    leaving_.clear();
    hostIndex_ = -1;
    local_.reset();
    running_ = false;
}

void PlaySession::update(float dt) {
    if (!running_) return;
    for (auto& [index, screen] : loading_) screen->update(dt);
    restartLeaving();
    updateScreens();
    if (!pendingLoad_.empty()) {  // StartLocal with a saved game: into the play server, between frames
        const std::string slot = std::exchange(pendingLoad_, {});
        nlohmann::json header, state;
        std::string error;
        std::vector<std::string> warnings;
        if (!readSaveGame(slot, &header, &state, &error) || !local_->server().restoreState(state, &warnings))
            logError("play: cannot load saved game {}: {}", slot, error.empty() && !warnings.empty() ? warnings.front() : error);
    }
    const bool afterCommands = settings_.ticksAfterCommands;
    if (!afterCommands) local_->update(dt);  // the server first: clients see this frame's ticks
    for (size_t i = 0; i < clients_.size(); ++i) {
        ME_PROFILE_SCOPE("Client update");
        float clientDt = dt;
        if (!clockRates_.empty())
            if (auto it = clockRates_.find(states_[i].index); it != clockRates_.end()) clientDt = static_cast<float>(dt * it->second);
        clients_[i]->update(clientDt);
    }
    // afterCommands: the commands the clients just sent are ticked at once, and the frame shows the result
    if (afterCommands && local_->update(dt) > 0)
        for (auto& client : clients_) client->receive();
    for (auto& [owner, screen] : screens_) screen->players.endFrame();
    holdPlayServer();
}

ConnectionId PlaySession::linkOfIndex(int clientIndex) const {
    ConnectionId link = 0;  // the newest link of that test client (it may have reconnected)
    for (const auto& [l, index] : clientOfLink_)
        if (index == clientIndex && l > link) link = l;
    return link;
}

void PlaySession::setClientNetworkConditions(int position, const NetConditions& c) {
    if (position < 0 || position >= clientCount()) return;
    const int index = states_[static_cast<size_t>(position)].index;
    clientNets_[index] = c;
    if (const ConnectionId link = linkOfIndex(index)) local_->network().setLinkConditions(link, c);
}

void PlaySession::clearClientNetworkConditions(int position) {
    if (position < 0 || position >= clientCount()) return;
    const int index = states_[static_cast<size_t>(position)].index;
    clientNets_.erase(index);
    if (const ConnectionId link = linkOfIndex(index)) local_->network().clearLinkConditions(link);
}

bool PlaySession::clientNetworkConditions(int position, NetConditions& out) const {
    if (position < 0 || position >= clientCount()) return false;
    auto it = clientNets_.find(states_[static_cast<size_t>(position)].index);
    if (it == clientNets_.end()) return false;
    out = it->second;
    return true;
}

void PlaySession::setClientClockRate(int position, double rate) {
    if (position < 0 || position >= clientCount() || !(rate > 0.0)) return;
    const int index = states_[static_cast<size_t>(position)].index;
    if (rate == 1.0) clockRates_.erase(index);
    else clockRates_[index] = rate;
}

}  // namespace me
