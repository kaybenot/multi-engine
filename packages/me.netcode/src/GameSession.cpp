#include "me/runtime/GameSession.h"

#include <format>

#include "me/core/Log.h"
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
    if (setup_.gameType != GameType::Multiplayer && setup_.components) setSaveGameSchema(setup_.components->schemaHash());
    if (const MapDefinition* start = setup_.maps.defaultMap()) defaultMap_ = start->name;
}

GameSession::~GameSession() { end(); }

void GameSession::begin(StartMode mode, const std::string& address) {
    if (mode == StartMode::Auto && setup_.gameType == GameType::Singleplayer) startLocal(LocalGame{});
    else if (mode == StartMode::Auto && canConnect()) connect(address);
    else createClient();  // the game's menu decides
    apply();
}

bool GameSession::startLocal(ClientHost&, const LocalGame& game, std::string* error) { return startLocal(game, error); }
bool GameSession::connect(ClientHost&, const std::string& address, std::string* error) { return connect(address, error); }
void GameSession::leave(ClientHost&) { leave(); }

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
    const Request request = std::exchange(request_, Request::None);
    if (request == Request::None) return;
    // A client that has started connecting cannot go elsewhere: a new one (fresh game code). An
    // offline one (the menu) just goes, its game code keeps running.
    const bool reuse = client_ && client_->phase() == ClientHost::Phase::Offline && mode_ == SessionMode::None;
    saveLocalGame();  // leaving a local game: into its slot first, while the player is still in it
    if (!reuse) destroyClient();
    stopLocal();
    retryAt_ = -1.0;
    switch (request) {
        case Request::Local: {
            game_ = requestedGame_;
            std::string error;
            if (!startLocalServer(&error)) {
                logError("local game: {}", error);
                mode_ = SessionMode::None;
                break;
            }
            mode_ = SessionMode::Local;
            logInfo("local game: {}{}", game_.map.empty() ? std::string("default map") : game_.map,
                    game_.save.empty() ? std::string() : " (saved game " + game_.save + ")");
            break;
        }
        case Request::Remote:
            address_ = requestedAddress_;
            mode_ = SessionMode::Remote;
            logInfo("connecting to {}", address_);
            break;
        default: mode_ = SessionMode::None; break;
    }
    if (!client_) createClient();
    client_->setSettings(mode_ == SessionMode::Local ? setup_.localClient : setup_.remoteClient);
}

bool GameSession::startLocalServer(std::string* error) {
    if (!defaultMap_.empty()) setup_.maps.setDefault(game_.map.empty() ? defaultMap_ : game_.map);
    LocalServer::Settings settings;
    settings.server = setup_.localServer;
    settings.localAccount = true;
    settings.remoteSnapshotBudgetBytes = setup_.remoteSnapshotBudgetBytes;
    // LocalGame::save: the game's slot. Saved before: continued; otherwise a new game saved there later.
    const bool load = !game_.save.empty() && saveGameExists(game_.save);
    settings.openDefaultMap = !load;
    local_ = std::make_unique<LocalServer>(*setup_.module, *setup_.components, *setup_.rpcs, &setup_.maps, setup_.serverScenes, settings,
                                           setup_.packages);
    if (!local_->start()) {
        local_.reset();
        if (error) *error = "the server did not start";
        return false;
    }
    if (load) {
        nlohmann::json header, state;
        std::string why;
        std::vector<std::string> warnings;
        if (!readSaveGame(game_.save, &header, &state, &why) || !local_->server().restoreState(state, &warnings)) {
            logError("saved game {}: {} - a new game instead", game_.save, why.empty() && !warnings.empty() ? warnings.front() : why);
            ServerHost& server = local_->server();
            const MapDefinition* start = setup_.maps.defaultMap();
            if (server.instances().empty()) server.createInstance(start ? start->name : std::string("Main"));
        }
    }
    if (setup_.serverLoop == LocalServerLoop::Thread) local_->startThread();  // the saved game is in: it may tick now
    return true;
}

void GameSession::saveLocalGame() {
    if (mode_ != SessionMode::Local || !local_ || !local_->running() || game_.save.empty()) return;
    auto guard = local_->lock();  // its thread (LocalServerLoop::Thread) waits while the state is taken
    ServerHost& server = local_->server();
    std::string error;
    if (writeSaveGame(game_.save, server.saveHeader(game_.save, nlohmann::json::object()), server.captureState(), &error))
        logInfo("local game saved: {}", game_.save);
    else
        logError("local game: cannot save {}: {}", game_.save, error);
}

void GameSession::stopLocal() {
    if (!local_) return;
    local_->stop();
    local_.reset();
}

std::unique_ptr<ITransport> GameSession::openTransport(std::string* error) {
    if (mode_ == SessionMode::Local && local_) return local_->connect();
    if (mode_ == SessionMode::Remote && setup_.connectRemote) return setup_.connectRemote(address_, error);
    if (error) *error = "nowhere to connect";
    return nullptr;
}

void GameSession::createClient() {
    if (client_) return;
    auto factory = [this](std::string* error) { return openTransport(error); };
    client_ = std::make_unique<ClientHost>(ClientHost::TransportFactory(factory), *setup_.components, *setup_.rpcs,
                                           mode_ == SessionMode::Local ? setup_.localClient : setup_.remoteClient);
    notifyClientCreated(setup_.packages, *client_);
    if (setup_.prepareClient) setup_.prepareClient(*client_);
    // Before the game code starts: the start map's camera is there in OnStart (also behind a menu).
    const MapDefinition* start = !game_.map.empty() && mode_ == SessionMode::Local ? setup_.maps.find(game_.map) : setup_.maps.defaultMap();
    if (start) client_->preloadMap(start->name);
    // Without package me.auth a game with host co-op sends this player's guest id: a friend's game knows them again.
    std::unique_ptr<ICredentialSource> credentials = setup_.module->createCredentialSource(*client_, 0);
    if (!credentials && !setup_.guestId.empty() && canOpenToNetwork()) credentials = guestCredentials(setup_.guestId);
    client_->setCredentialSource(gatedCredentials([this] { return mode_ != SessionMode::None; }, std::move(credentials)));
    client_->setListener(setup_.module->createClientListener(*client_, 0));
}

void GameSession::destroyClient() {
    if (!client_) return;
    if (setup_.destroyClient) setup_.destroyClient(*client_);
    notifyClientDestroyed(setup_.packages, *client_);
    client_.reset();
}

void GameSession::update(float dt) {
    time_ += dt;
    apply();
    if (retryAt_ >= 0.0 && time_ >= retryAt_) {
        retryAt_ = -1.0;
        createClient();
    }
    const bool afterCommands = setup_.serverLoop == LocalServerLoop::AfterCommands && local_ && client_;
    if (local_ && !afterCommands) local_->update(dt);  // the server first: the client sees this frame's ticks (no-op on its thread)
    if (client_) {
        client_->update(dt);
        // AfterCommands: the commands this update sent are ticked at once, and the frame shows their result
        if (afterCommands && local_->update(dt) > 0 && !client_->closed()) client_->receive();
        if (client_->closed() && request_ == Request::None) {
            // Kicked, refused, or the server went away: a new client (offline first) a bit later.
            // A refused sign-in does not loop: me.auth keeps the new client offline (its login screen).
            lastClose_ = client_->closeReason();
            destroyClient();
            retryAt_ = time_ + setup_.reconnectDelay;
        }
    }
}

void GameSession::end() {
    saveLocalGame();  // quitting a local game keeps it, like leaving it
    destroyClient();
    stopLocal();
    mode_ = SessionMode::None;
    request_ = Request::None;
}

std::string GameSession::status() const {
    const std::string where = mode_ == SessionMode::Local ? std::string("local game") : address_;
    if (!client_) {
        if (mode_ == SessionMode::None) return "offline";
        return (lastClose_.empty() ? std::string("disconnected") : lastClose_) + " - reconnecting...";
    }
    if (mode_ == SessionMode::None) return "menu";
    if (client_->connected()) {
        const PlayerAccount& account = client_->account();
        if (mode_ == SessionMode::Local) {
            if (!local_ || !local_->openToNetworkActive()) return where;
            return std::format("{}, open to the network ({} connected)", where, local_->remoteConnections());
        }
        return account.displayName.empty() ? std::format("{}  player {}", where, client_->id()) : std::format("{}  {}", where, account.displayName);
    }
    if (client_->phase() == ClientHost::Phase::Offline) return "signing in...";
    return mode_ == SessionMode::Local ? std::string("starting the local game...") : "connecting to " + where + "...";
}

}  // namespace me
