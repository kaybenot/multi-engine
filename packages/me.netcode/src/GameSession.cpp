#include "me/runtime/GameSession.h"

#include <algorithm>
#include <format>

#include "me/core/JobSystem.h"  // kThreads
#include "me/core/Log.h"
#include "me/maps/MapFiles.h"
#include "me/netcode/NetcodeHooks.h"
#include "me/runtime/SaveGames.h"

namespace me {

namespace {
ISessionControl* g_sessionControl = nullptr;

// Keeps an offline client offline until the session has somewhere to go (a menu), then asks the
// game's own credential source (package me.auth), or connects without a credential.
class GatedCredentials final : public ICredentialSource {
public:
    GatedCredentials(std::function<bool()> open, std::unique_ptr<ICredentialSource> inner) : open_(std::move(open)), inner_(std::move(inner)) {}
    State poll(std::string& provider, std::vector<uint8_t>& credential) override {
        if (!open_()) return State::NeedsUser;
        return inner_ ? inner_->poll(provider, credential) : State::None;
    }
    void welcomed(const PlayerAccount& account, std::span<const uint8_t> ticket) override {
        if (inner_) inner_->welcomed(account, ticket);
    }
    void rejected(std::string_view code, std::string_view reason, std::string_view details) override {
        if (inner_) inner_->rejected(code, reason, details);
    }

private:
    std::function<bool()> open_;
    std::unique_ptr<ICredentialSource> inner_;
};

// Who a player other than the first is without package me.auth: in a local game the server knows them by their number
// (its players on this computer come through memory), in a friend's game by a guest id of their own.
class SeatCredentials final : public ICredentialSource {
public:
    SeatCredentials(std::function<SessionMode()> mode, int32_t number, std::unique_ptr<ICredentialSource> guest)
        : mode_(std::move(mode)), local_(localPlayerCredentials(number)), guest_(std::move(guest)) {}
    State poll(std::string& provider, std::vector<uint8_t>& credential) override {
        if (mode_() == SessionMode::Local) return local_->poll(provider, credential);
        return guest_ ? guest_->poll(provider, credential) : State::None;
    }

private:
    std::function<SessionMode()> mode_;
    std::unique_ptr<ICredentialSource> local_, guest_;
};
}  // namespace

std::unique_ptr<ICredentialSource> gatedCredentials(std::function<bool()> open, std::unique_ptr<ICredentialSource> inner) {
    return std::make_unique<GatedCredentials>(std::move(open), std::move(inner));
}

const char* sessionModeName(SessionMode mode) {
    switch (mode) {
        case SessionMode::Local: return "Local";
        case SessionMode::Remote: return "Remote";
        default: return "None";
    }
}

void setSessionControl(ISessionControl* control) { g_sessionControl = control; }
ISessionControl* sessionControl() { return g_sessionControl; }

GameSession::GameSession(Setup setup) : setup_(std::move(setup)) {
    seats_.push_back(std::make_unique<Seat>());
    first().screen.setSettings(setup_.loadingScreen);
    players_.setDevices(setup_.input);
    if (setup_.gameType != GameType::Multiplayer && setup_.components) setSaveGameSchema(setup_.components->schemaHash());
    if (const MapDefinition* start = setup_.maps.defaultMap()) defaultMap_ = start->name;
}

GameSession::~GameSession() { end(); }

void GameSession::begin(StartMode mode, const std::string& address) {
    if (mode == StartMode::Auto && setup_.gameType == GameType::Singleplayer) startLocal(LocalGame{});
    else if (mode == StartMode::Auto && canConnect()) connect(address);
    else leave();  // the game's menu decides
    apply();
}

bool GameSession::startLocal(ClientHost&, const LocalGame& game, std::string* error) { return startLocal(game, error); }
bool GameSession::connect(ClientHost&, const std::string& address, std::string* error) { return connect(address, error); }
void GameSession::leave(ClientHost& client) {
    if (const int32_t number = localPlayerNumber(client); number > 0) removeLocalPlayer(number);
    else leave();
}

int32_t GameSession::localPlayerNumber(const ClientHost& client) const {
    for (const auto& seat : seats_)
        if (seat->client.get() == &client) return seat->number;
    return 0;
}

ClientHost* GameSession::client(int32_t number) {
    for (const auto& seat : seats_)
        if (seat->number == number) return seat->client.get();
    return nullptr;
}

LoadingScreen* GameSession::loadingScreen(int32_t number) {
    for (const auto& seat : seats_)
        if (seat->number == number) return &seat->screen;
    return nullptr;
}

int32_t GameSession::addLocalPlayer(ClientHost&, int32_t gamepad, bool keyboardAndMouse, std::string*) {
    return addLocalPlayer(gamepad, keyboardAndMouse);
}
bool GameSession::removeLocalPlayer(ClientHost&, int32_t number) { return removeLocalPlayer(number); }

int32_t GameSession::addLocalPlayer(int32_t gamepad, bool keyboardAndMouse) {
    auto seat = std::make_unique<Seat>();
    seat->number = players_.add(gamepad, keyboardAndMouse).number;
    seat->screen.setSettings(setup_.loadingScreen);
    seat->retryAt = 0.0;  // in a game: a client at the next update
    logInfo("local player {} joined this screen", seat->number + 1);
    seats_.push_back(std::move(seat));
    return seats_.back()->number;
}

void GameSession::removeLeaving() {
    for (size_t i = 1; i < seats_.size();) {
        if (players_.find(seats_[i]->number)) {
            ++i;
            continue;
        }
        logInfo("local player {} left this screen", seats_[i]->number + 1);
        destroyClient(*seats_[i]);
        players_.erase(seats_[i]->number);
        seats_.erase(seats_.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

bool GameSession::startLocal(const LocalGame& game, std::string* error) {
    if (!canStartLocal()) {
        if (error) *error = "this game has no local server (Project Settings > Player > Game type: multiplayer)";
        return false;
    }
    if (!game.map.empty() && !setup_.maps.find(game.map)) {
        if (error) *error = "no map " + game.map + " in this game";
        return false;
    }
    request_ = Request::Local;
    requestedGame_ = game;
    return true;
}

bool GameSession::connect(const std::string& address, std::string* error) {
    if (!canConnect()) {
        if (error)
            *error = "this game does not play over the network (Project Settings > Player > Game type: singleplayer without Host co-op)";
        return false;
    }
    if (address.empty()) {
        if (error) *error = "no address";
        return false;
    }
    request_ = Request::Remote;
    requestedAddress_ = address;
    return true;
}

void GameSession::leave() { request_ = Request::Leave; }

bool GameSession::openToNetwork(ClientHost&, uint16_t port, std::string* error) { return openToNetwork(port, error); }
void GameSession::closeToNetwork(ClientHost&) { closeToNetwork(); }
bool GameSession::openToNetworkActive(const ClientHost&) const { return openToNetworkActive(); }
bool GameSession::networkReach(const ClientHost&, TransportReach& out) const { return networkReach(out); }

bool GameSession::openToNetwork(uint16_t port, std::string* error) {
    // Friends join with Session.Connect: a singleplayer game has it only with Player > Host co-op.
    if (setup_.gameType == GameType::Multiplayer || (setup_.gameType == GameType::Singleplayer && !setup_.hostCoop)) {
        if (error)
            *error = "host co-op is off: Project Settings > Player > Game type both, or singleplayer with Host co-op";
        return false;
    }
    if (!setup_.listenRemote) {
        if (error) *error = "this program cannot open a game to the network";
        return false;
    }
    // A local game requested in this frame starts at the next update: open it then.
    if (mode_ != SessionMode::Local || !local_ || !local_->running() || request_ != Request::None) {
        if (error) *error = "not in a local game (Session.StartLocal first)";
        return false;
    }
    if (local_->openToNetworkActive()) return true;
    std::string why;
    auto listener = setup_.listenRemote(port, &why);
    std::vector<std::unique_ptr<ITransport>> parts;
    for (ITransportProvider* provider : setup_.transportProviders) {
        std::string reason;
        if (auto part = provider->listen(setup_.providerListen, &reason)) parts.push_back(std::move(part));
        else if (!reason.empty()) logWarn("local game: friends cannot join over {}: {}", provider->scheme(), reason);
    }
    if (!parts.empty()) {
        if (!listener) logWarn("local game: friends can join only over {}: {}", setup_.transportProviders.front()->scheme(), why);
        parts.insert(parts.begin(), std::move(listener));
        listener = mergeServerTransports(std::move(parts));
    }
    if (!listener) {
        if (error) *error = why.empty() ? std::string("cannot listen on the network") : why;
        return false;
    }
    return local_->openToNetwork(std::move(listener), error);
}

void GameSession::closeToNetwork() {
    if (local_) local_->closeToNetwork();
}

void GameSession::apply() {
    awaitedMap_.clear();
    if (request_ == Request::Local && setup_.mapReady) {
        const MapDefinition* start = requestedGame_.map.empty() ? setup_.maps.find(defaultMap_) : setup_.maps.find(requestedGame_.map);
        if (!start) start = setup_.maps.defaultMap();
        if (start && !setup_.mapReady(start->name)) {
            awaitedMap_ = start->name;
            for (auto& seat : seats_) {
                seat->screen.beginMap(start->name);
                seat->screen.setMapDocument(start->loadingScreen);
                if (IMapFiles* files = mapFiles()) seat->screen.stage(LoadingStage::Files, std::min(files->prepare(start->name), 0.99f));
            }
            return;  // the request stays: asked again with the next update
        }
    }
    if (request_ == Request::None) {
        if (starting_) continueLocalGame();
        return;
    }
    // A client that has started connecting cannot go elsewhere: a new one (fresh game code). An
    // offline one (the menu) just goes, its game code keeps running.
    const bool reuse = first().client && first().client->phase() == ClientHost::Phase::Offline && mode_ == SessionMode::None;
    // Loading the start map and starting a local server stop the picture: behind the loading screen, if anybody sees it. A
    // menu that connects stays in sight until the server names the map.
    if (request_ == Request::Local || !reuse) {
        const MapDefinition* start = request_ == Request::Local && !requestedGame_.map.empty() ? setup_.maps.find(requestedGame_.map) : setup_.maps.find(defaultMap_);
        for (auto& seat : seats_) {
            if (seat->number != 0 && request_ == Request::Leave) continue;  // back in the menu only the first player has a client
            seat->screen.beginMap(start ? start->name : std::string());
            if (start) seat->screen.setMapDocument(start->loadingScreen);
        }
        const bool read = !kThreads || !watched() || clientMapRead(request_ == Request::Local ? start : setup_.maps.find(defaultMap_), reuse);
        if (!screensCover() || !read) return;  // the request stays: the next update asks again
    }
    const Request request = std::exchange(request_, Request::None);
    saveLocalGame();  // leaving a local game: into its slot first, while the player is still in it
    for (size_t i = 0; i < seats_.size(); ++i) {
        if (i > 0 || !reuse) destroyClient(*seats_[i]);
        seats_[i]->retryAt = -1.0;
        seats_[i]->offlineUpdates = 0;
        if (i > 0 && request == Request::Leave) seats_[i]->screen.cancelMap();
    }
    stopLocal();
    switch (request) {
        case Request::Local:
            game_ = requestedGame_;
            mode_ = SessionMode::None;
            starting_ = true;
            continueLocalGame();
            return;
        case Request::Remote:
            address_ = requestedAddress_;
            mode_ = SessionMode::Remote;
            logInfo("connecting to {}", address_);
            break;
        default: mode_ = SessionMode::None; break;
    }
    startClients();
}

// Whether the entities the next clients start with are read (reuse: the first player's client stays, with the map it has).
bool GameSession::clientMapRead(const MapDefinition* map, bool reuse) {
    if (!map || !setup_.clientScenes || (reuse && seats_.size() == 1)) return true;
    if (clientMap_ && clientMapName_ == map->name) return true;
    clientMapName_ = map->name;
    clientMap_ = setup_.clientScenes->request(map->name, MapPart::Client);
    return clientMap_ != nullptr;
}

double GameSession::startBudget() const { return watched() ? std::max<double>(setup_.loadingScreen.coveredFrameMs, 1.0) : 0.0; }

void GameSession::continueLocalGame() {
    if (!local_) makeLocalServer();
    if (local_->running()) {
        local_->server().continueStarts();
    } else {
        const MapDefinition* first = local_->settings().openDefaultMap ? setup_.maps.defaultMap() : nullptr;
        if (kThreads && watched() && first && !local_->prepare(first->name)) return;
        if (!local_->start()) {
            logError("local game: the server did not start");
            local_.reset();
            starting_ = false;
            for (auto& seat : seats_) seat->screen.cancelMap();
            startClients();
            return;
        }
        local_->server().setMapReady([this](ClientId client, const std::string& map) { return localMapReady(client, map); });
        if (!local_->settings().openDefaultMap) loadLocalGame();
    }
    if (local_->server().starting()) return;
    if (setup_.serverLoop == LocalServerLoop::Thread) local_->startThread();  // everything is there: it may tick now
    starting_ = false;
    mode_ = SessionMode::Local;
    logInfo("local game: {}{}", game_.map.empty() ? std::string("default map") : game_.map,
            game_.save.empty() ? std::string() : " (saved game " + game_.save + ")");
    startClients();
}

void GameSession::startClients() {
    if (!first().client) createClient(first());
    first().client->setSettings(mode_ == SessionMode::Local ? setup_.localClient : setup_.remoteClient);
    // the others on this screen come along; back in the menu only the first player has a client
    if (mode_ != SessionMode::None)
        for (size_t i = 1; i < seats_.size(); ++i) createClient(*seats_[i]);
    clientMap_.reset();
}

bool GameSession::screensCover() {
    return std::all_of(seats_.begin(), seats_.end(), [](const auto& seat) {
        return !seat->screen.presented() || !seat->screen.changingMap() || !seat->screen.covers() || seat->screen.covered();
    });
}

void GameSession::updateLoadingScreens() {
    if (starting_) return;
    for (auto& seat : seats_) {
        LoadingScreen& screen = seat->screen;
        ClientHost* client = seat->client.get();
        if (!client || !screen.changingMap()) continue;
        // A client that is in no game shows the start map (a menu, a login screen): nothing of it comes from a server. On
        // the way into a local game the screen stays, unless the player has to sign in first.
        if (!client->map().empty() || !client->awaitedMap().empty() || request_ != Request::None) continue;
        if (mode_ == SessionMode::Local && !client->closed() &&
            (client->phase() != ClientHost::Phase::Offline || ++seat->offlineUpdates < 5))
            continue;
        for (const LoadingStage stage : {LoadingStage::Files, LoadingStage::Scenes, LoadingStage::View}) screen.stage(stage, 1.0f);
    }
}

// Alone in a local game: the world waits until the player sees it (after a change of map; not while the game's code waits
// for something, which may be the server).
void GameSession::holdLocalGame() {
    if (starting_ || !local_ || !local_->running()) return;
    bool hold = setup_.loadingScreen.pauseLocalGame && mode_ == SessionMode::Local && first().client;
    for (const auto& seat : seats_)
        if (hold && seat->client) hold = waitsBehindLoadingScreen(*seat->client);
    local_->holdUnlessShared(hold);
}

// Before the server of this game makes an instance of a map for a player (their client hears of the move when it is
// there): the files are read and the player's screen covers the picture, because placing the map and starting its game
// code happen between two frames.
bool GameSession::localMapReady(ClientId client, const std::string& map) {
    if (!watched()) return true;
    if (local_->threaded()) return local_->prepare(map);  // on the server's thread: no frame waits for it, and the screens are not its
    local_->server().setStartBudget(startBudget());
    const auto seat = std::find_if(seats_.begin(), seats_.end(), [&](const auto& s) { return s->client && s->client->id() == client; });
    if (seat == seats_.end()) return !kThreads || local_->prepare(map);  // a friend who plays along
    LoadingScreen& screen = (*seat)->screen;
    if (!screen.changingMap() || screen.map() != map) {
        screen.beginMap(map);
        if (const MapDefinition* def = setup_.maps.find(map)) screen.setMapDocument(def->loadingScreen);
    }
    const bool covered = !screen.covers() || screen.covered();
    return kThreads ? local_->prepare(map) && covered : covered;
}

void GameSession::makeLocalServer() {
    if (!defaultMap_.empty()) setup_.maps.setDefault(game_.map.empty() ? defaultMap_ : game_.map);
    LocalServer::Settings settings;
    settings.server = setup_.localServer;
    settings.localAccount = true;
    settings.remoteSnapshotBudgetBytes = setup_.remoteSnapshotBudgetBytes;
    // LocalGame::save: the game's slot. Saved before: continued; otherwise a new game saved there later.
    settings.openDefaultMap = game_.save.empty() || !saveGameExists(game_.save);
    settings.startBudgetMs = startBudget();
    local_ = std::make_unique<LocalServer>(*setup_.module, *setup_.components, *setup_.rpcs, &setup_.maps, setup_.serverScenes, settings,
                                           setup_.packages);
}

// The game in the slot, into the server that just started.
void GameSession::loadLocalGame() {
    nlohmann::json header, state;
    std::string why;
    std::vector<std::string> warnings;
    if (readSaveGame(game_.save, &header, &state, &why) && local_->server().restoreState(state, &warnings)) return;
    // the new game is saved into this slot: what is there may still be loaded by another version of the game
    const std::filesystem::path kept = setAsideSaveGame(game_.save);
    logError("saved game {}: {} - a new game instead{}", game_.save, why.empty() && !warnings.empty() ? warnings.front() : why,
             kept.empty() ? std::string() : " (the old one is kept as " + kept.filename().string() + ")");
    ServerHost& server = local_->server();
    const MapDefinition* start = setup_.maps.defaultMap();
    if (server.instances().empty()) server.createInstance(start ? start->name : std::string("Main"));
}

void GameSession::saveLocalGame() {
    if (mode_ != SessionMode::Local || !local_ || !local_->running() || game_.save.empty()) return;
    auto guard = local_->lock();  // its thread (LocalServerLoop::Thread) waits while the state is taken
    ServerHost& server = local_->server();
    server.finishStarts();
    std::string error;
    if (writeSaveGame(game_.save, server.saveHeader(game_.save, nlohmann::json::object()), server.captureState(), &error))
        logInfo("local game saved: {}", game_.save);
    else
        logError("local game: cannot save {}: {}", game_.save, error);
}

void GameSession::stopLocal() {
    starting_ = false;
    if (!local_) return;
    local_->stop();
    local_.reset();
}

std::unique_ptr<ITransport> GameSession::openTransport(std::string* error) {
    if (mode_ == SessionMode::Local && local_) return local_->connect();
    if (ITransportProvider* provider = mode_ == SessionMode::Remote ? transportProviderFor(setup_.transportProviders, address_) : nullptr)
        return provider->connect(address_, error);
    if (mode_ == SessionMode::Remote && setup_.connectRemote) return setup_.connectRemote(address_, error);
    if (error) *error = "nowhere to connect";
    return nullptr;
}

std::unique_ptr<ICredentialSource> GameSession::seatCredentials(const Seat& seat) {
    if (auto credentials = setup_.module->createCredentialSource(*seat.client, seat.number)) return credentials;  // package me.auth
    // Without it a game with host co-op sends this player's guest id: a friend's game knows them again.
    std::string guestId = seat.number == 0 ? setup_.guestId : std::string();
    if (seat.number != 0 && canOpenToNetwork()) guestId = setup_.guestIdOf ? setup_.guestIdOf(seat.number) : newGuestId();
    std::unique_ptr<ICredentialSource> guest = guestId.empty() || !canOpenToNetwork() ? nullptr : guestCredentials(guestId);
    if (seat.number == 0) return guest;
    return std::make_unique<SeatCredentials>([this] { return mode_; }, seat.number, std::move(guest));
}

void GameSession::createClient(Seat& seat) {
    if (seat.client) return;
    seat.retryAt = -1.0;
    auto factory = [this](std::string* error) { return openTransport(error); };
    seat.client = std::make_unique<ClientHost>(ClientHost::TransportFactory(factory), *setup_.components, *setup_.rpcs,
                                               mode_ == SessionMode::Local ? setup_.localClient : setup_.remoteClient);
    ClientHost& client = *seat.client;
    client.setLoadingScreen(&seat.screen);
    if (LocalPlayer* player = players_.find(seat.number)) {  // what the last client asked of the window ended with it
        player->input.cursorMode = kCursorFree;
        player->input.textInput = 0;
        if (setup_.input) client.setInput(players_.inputOf(*player));
    }
    notifyClientCreated(setup_.packages, client);
    client.setMapGate(setup_.mapReady);
    client.setMapScenes(setup_.clientScenes, setup_.mapPlaced);
    if (setup_.prepareClient) setup_.prepareClient(client);
    // Before the game code starts: the start map's camera is there in OnStart (also behind a menu).
    const MapDefinition* start = !game_.map.empty() && mode_ == SessionMode::Local ? setup_.maps.find(game_.map) : setup_.maps.defaultMap();
    if (start) client.preloadMap(start->name, clientMapName_ == start->name ? clientMap_ : nullptr);
    client.setCredentialSource(gatedCredentials([this] { return mode_ != SessionMode::None; }, seatCredentials(seat)));
    client.setListener(setup_.module->createClientListener(client, seat.number));
}

void GameSession::destroyClient(Seat& seat) {
    if (!seat.client) return;
    if (setup_.destroyClient) setup_.destroyClient(*seat.client);
    notifyClientDestroyed(setup_.packages, *seat.client);
    seat.client.reset();
}

void GameSession::destroyClients() {
    for (size_t i = 0; i < seats_.size(); ++i) destroyClient(*seats_[i]);
}

void GameSession::update(float dt) {
    time_ += dt;
    removeLeaving();
    for (auto& seat : seats_) seat->screen.update(dt);
    apply();
    for (size_t i = 0; i < seats_.size(); ++i) {  // (game code that starts here may add players)
        Seat& seat = *seats_[i];
        if (!seat.client && seat.retryAt >= 0.0 && time_ >= seat.retryAt && (seat.number == 0 || mode_ != SessionMode::None)) createClient(seat);
    }
    players_.beginFrame();
    if (setup_.input)
        for (auto& seat : seats_)
            if (LocalPlayer* player = players_.find(seat->number); player && seat->client) seat->client->setInput(players_.inputOf(*player));
    const bool afterCommands = setup_.serverLoop == LocalServerLoop::AfterCommands && local_ && first().client;
    if (local_ && !starting_ && !afterCommands) local_->update(dt);  // the server first: the clients see this frame's ticks (no-op on its thread)
    // (their code may add players to this screen: they get a client in the next update)
    const size_t seats = seats_.size();
    for (size_t i = 0; i < seats; ++i)
        if (ClientHost* client = seats_[i]->client.get()) client->update(dt);
    // AfterCommands: the commands these updates sent are ticked at once, and the frame shows their result
    if (afterCommands && local_->update(dt) > 0)
        for (size_t i = 0; i < seats; ++i)
            if (ClientHost* client = seats_[i]->client.get(); client && !client->closed()) client->receive();
    players_.endFrame();
    updateLoadingScreens();
    holdLocalGame();
    if (request_ != Request::None) return;
    for (size_t i = 0; i < seats; ++i) {
        Seat& seat = *seats_[i];
        if (!seat.client || !seat.client->closed()) continue;
        // Kicked, refused, or the server went away: a new client (offline first) a bit later.
        // A refused sign-in does not loop: me.auth keeps the new client offline (its login screen).
        seat.lastClose = seat.client->closeReason();
        destroyClient(seat);
        seat.retryAt = time_ + setup_.reconnectDelay;
    }
}

void GameSession::end() {
    saveLocalGame();  // quitting a local game keeps it, like leaving it
    destroyClients();
    stopLocal();
    mode_ = SessionMode::None;
    request_ = Request::None;
}

std::string GameSession::status() const {
    if (!awaitedMap_.empty()) return "getting the map " + awaitedMap_;
    const std::string where = mode_ == SessionMode::Local ? std::string("local game") : address_;
    const ClientHost* client = first().client.get();
    if (!client) {
        if (mode_ == SessionMode::None) return "offline";
        return (first().lastClose.empty() ? std::string("disconnected") : first().lastClose) + " - reconnecting...";
    }
    if (mode_ == SessionMode::None) return "menu";
    if (client->connected()) {
        const PlayerAccount& account = client->account();
        if (mode_ == SessionMode::Local) {
            if (!local_ || !local_->openToNetworkActive()) return where;
            return std::format("{}, open to the network ({} connected)", where, local_->remoteConnections());
        }
        return account.displayName.empty() ? std::format("{}  player {}", where, client->id()) : std::format("{}  {}", where, account.displayName);
    }
    if (client->phase() == ClientHost::Phase::Offline) return "signing in...";
    return mode_ == SessionMode::Local ? std::string("starting the local game...") : "connecting to " + where + "...";
}

}  // namespace me
