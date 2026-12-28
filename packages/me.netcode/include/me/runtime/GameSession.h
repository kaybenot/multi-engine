#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "me/maps/Maps.h"
#include "me/net/TransportProvider.h"
#include "me/netcode/NetworkSettings.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/GameModule.h"
#include "me/runtime/LoadingScreen.h"
#include "me/runtime/LocalServer.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/Session.h"

namespace me {
class PackageSet;
}

namespace me {

// The session of a game client: its ClientHost (one per person on this screen, see below) and, in a local
// game, the server it runs in its own process (LocalServer). The game client's main loop calls update() every frame; the game's
// code asks for a local game, a connection or leaving (ISessionControl, C#: Session), and the
// request is carried out at the start of the next update.
//
//   begin(Auto):  singleplayer: a local game on the default map; multiplayer / both: connect
//   begin(Menu):  an offline client: the game's code runs (its menu) until it asks for something
//
// A local game with a slot (LocalGame::save) continues the saved game in it when there is one, and is
// saved there when it ends (leaving, another game, quitting).
//
// The client stays offline until it has somewhere to go (its credential source is gated), so a
// menu works with and without package me.auth. A closed connection (kicked, the server went away)
// is tried again after reconnectDelay, as a new client (fresh game code, offline first).
//
// Several people on one screen (LocalPlayers.h, C#: LocalPlayers): each has a client of their own, so each has a
// connection, an account and a world, online as in a local game. client() is the first player's; the session goes
// where that one goes: in a menu only the first player has a client, the others get theirs when a game starts and
// lose them when it ends. A player whose connection closes is tried again without the others.
class GameSession final : public ISessionControl {
public:
    struct Setup {
        IGameModule* module = nullptr;
        const ComponentRegistry* components = nullptr;
        const RpcRegistry* rpcs = nullptr;
        const PackageSet* packages = nullptr;
        MapRegistry maps;                      // the game's maps (copied: a local game may start elsewhere)
        LocalServer::SceneSource serverScenes;  // the scenes a local server loads into its map instances
        GameType gameType = GameType::Multiplayer;
        // Player > Host co-op: a singleplayer game may be opened to friends, who join with connect (type both may anyway).
        bool hostCoop = false;
        // Network > Local game > Server loop: where and when the local server ticks.
        LocalServerLoop serverLoop = LocalServerLoop::Frame;
        // Host co-op without package me.auth: the id this player is known by in friends' games (loadOrCreateGuestId),
        // sent when joining one. Empty: a new guest account in every game.
        std::string guestId;
        // The same for the other people on this screen (number 1, 2, ...). Null: a new guest account in every game.
        std::function<std::string(int32_t number)> guestIdOf;
        ServerSettings localServer;   // serverSettings(project, true)
        ClientSettings localClient;   // clientSettings(project, true)
        ClientSettings remoteClient;  // clientSettings(project)
        // Opens a connection to "host[:port]" (ENet in the game client). Null: no remote play.
        std::function<std::unique_ptr<ITransport>(const std::string& address, std::string* error)> connectRemote;
        // Host co-op: listens for friends on a port (ENet in the game client; port 0: the project's
        // Network port). Null: a local game cannot be opened to the network.
        std::function<std::unique_ptr<ITransport>(uint16_t port, std::string* error)> listenRemote;
        // Networks of platforms (Steam: package me.steam), for connect("<scheme>:...") and beside listenRemote. A game
        // opened to friends takes them over every one that is there; a port that cannot be opened is then only a warning.
        std::vector<ITransportProvider*> transportProviders;
        TransportListenOptions providerListen;
        // Players who join a local game over the network: unreliable bytes per tick each (Network >
        // snapshotBudgetBytes; the local player keeps localServer.snapshotBudgetBytes).
        uint32_t remoteSnapshotBudgetBytes = 1200;
        // The window's devices, shared out between the players on this screen (null: prepareClient sets the input).
        InputState* input = nullptr;
        // Whether everything a map needs is on this computer (ClientHost::MapGate; null: always). A local game on a map
        // whose files are not there starts once they are; what was played until then goes on.
        std::function<bool(const std::string& map)> mapReady;
        // The client part of the maps (ClientHost::setMapScenes). Null: clients without maps of their own.
        MapScenes* clientScenes = nullptr;
        ClientHost::MapPlaced mapPlaced;
        // Prepares a new client before its game code starts (packages' hooks).
        std::function<void(ClientHost&)> prepareClient;
        // Before a client goes away (packages' hooks).
        std::function<void(ClientHost&)> destroyClient;
        float reconnectDelay = 3.0f;  // s
        LoadingScreenSettings loadingScreen;  // Player > Loading screen
    };

    explicit GameSession(Setup setup);
    ~GameSession() override;
    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    // The game starts (see above). address: where Auto connects ("host:port").
    void begin(StartMode mode, const std::string& address);
    // Every frame: carries out requests, ticks the local server, then updates the client (server loop Frame).
    // AfterCommands: the client first (its commands go out), then the server's ticks, then the client takes their
    // state (ClientHost::receive) for this frame's picture. Thread: the server ticks on its own thread meanwhile.
    void update(float dt);
    // Ends everything (the program quits): the client, then the local server.
    void end();

    // ISessionControl. The people on this screen go together: whoever's code starts, joins or opens a game does it for
    // all of them. Leaving is the exception: a player other than the first leaves alone (removeLocalPlayer).
    SessionMode mode(const ClientHost& client) const override { return mode_; }
    bool canStartLocal() const override { return setup_.gameType != GameType::Multiplayer; }
    bool canConnect() const override {
        return (setup_.gameType != GameType::Singleplayer || setup_.hostCoop) && setup_.connectRemote != nullptr;
    }
    // Host co-op: game type both, or singleplayer with Player > Host co-op (friends join with connect).
    bool canOpenToNetwork() const override {
        return (setup_.gameType == GameType::Both || (setup_.gameType == GameType::Singleplayer && setup_.hostCoop)) && setup_.listenRemote;
    }
    bool startLocal(ClientHost& client, const LocalGame& game, std::string* error) override;
    bool connect(ClientHost& client, const std::string& address, std::string* error) override;
    void leave(ClientHost& client) override;
    void quit() override { quitRequested_ = true; }
    bool openToNetwork(ClientHost& client, uint16_t port, std::string* error) override;
    void closeToNetwork(ClientHost& client) override;
    bool openToNetworkActive(const ClientHost& client) const override;
    bool networkReach(const ClientHost& client, TransportReach& out) const override;
    std::string connectedAddress(const ClientHost&) const override { return mode_ == SessionMode::Remote ? address_ : std::string(); }
    size_t networkPlayers(const ClientHost&) const override { return openToNetworkActive() ? local_->remoteConnections() : 0; }
    LocalPlayers* localPlayers(const ClientHost&) override { return &players_; }
    int32_t localPlayerNumber(const ClientHost& client) const override;
    ClientHost* localPlayerClient(const ClientHost&, int32_t number) override { return client(number); }
    int32_t addLocalPlayer(ClientHost& client, int32_t gamepad, bool keyboardAndMouse, std::string* error) override;
    bool removeLocalPlayer(ClientHost& client, int32_t number) override;
    bool quitRequested() const { return quitRequested_; }  // the game's code asked to close (Session.Quit)

    // The same requests without a client (the game client's command line, tests).
    bool startLocal(const LocalGame& game, std::string* error = nullptr);
    bool connect(const std::string& address, std::string* error = nullptr);
    void leave();
    bool openToNetwork(uint16_t port, std::string* error = nullptr);
    void closeToNetwork();
    bool openToNetworkActive() const { return local_ && local_->openToNetworkActive(); }
    bool networkReach(TransportReach& out) const { return local_ && local_->networkReach(out); }

    SessionMode mode() const { return mode_; }
    ClientHost* client() { return first().client.get(); }
    // The people on this screen, and the client of one (null: none now).
    LocalPlayers& localPlayers() { return players_; }
    ClientHost* client(int32_t number);
    int32_t addLocalPlayer(int32_t gamepad = LocalPlayer::kEveryGamepad, bool keyboardAndMouse = false);
    bool removeLocalPlayer(int32_t number) { return players_.remove(number); }
    LocalServer* localServer() { return local_.get(); }
    // The loading screen of a person on this screen (me/runtime/LoadingScreen.h): it stays while their clients come and go.
    // The program that shows it says so (LoadingScreen::present); then nothing that stops the picture starts before the
    // screen covers it. Null: no such player.
    LoadingScreen* loadingScreen(int32_t number = 0);
    // The map whose files a requested local game waits for ("" none; Setup::mapReady).
    const std::string& awaitedMap() const { return awaitedMap_; }
    const std::string& address() const { return address_; }  // Remote: where to
    const LocalGame& localGame() const { return game_; }     // Local: what was started
    // For people (the game client's overlay): "local game", "connecting to ...", "player 3", ...
    std::string status() const;

private:
    bool quitRequested_ = false;
    enum class Request : uint8_t { None, Local, Remote, Leave };  // Leave: also the menu a game starts with
    // The client of one player on this screen.
    struct Seat {
        int32_t number = 0;
        std::unique_ptr<ClientHost> client;
        double retryAt = -1.0;  // >= 0: a new client then
        std::string lastClose;
        LoadingScreen screen;
        int offlineUpdates = 0;  // in a game, but the client has not gone there yet (its player signs in)
    };
    Seat& first() { return *seats_.front(); }
    const Seat& first() const { return *seats_.front(); }
    void apply();
    void removeLeaving();
    bool screensCover();        // every person's screen covers the picture (or nobody shows it)
    void updateLoadingScreens();
    void holdLocalGame();       // LoadingScreenSettings::pauseLocalGame
    void createClient(Seat& seat);
    void destroyClient(Seat& seat);
    void destroyClients();
    std::unique_ptr<ICredentialSource> seatCredentials(const Seat& seat);
    void stopLocal();
    void saveLocalGame();  // a local game with a slot (LocalGame::save): written there
    // A local game starts over several updates while somebody looks at the loading screen: its files are read in the
    // background, its game code's OnStart runs in steps. At once when nobody does.
    void continueLocalGame();
    void makeLocalServer();
    void loadLocalGame();
    void startClients();  // after a request was carried out
    bool watched() const { return first().screen.presented(); }
    double startBudget() const;
    bool clientMapRead(const MapDefinition* map, bool reuse);
    bool localMapReady(ClientId client, const std::string& map);  // ServerHost::MapReady
    std::unique_ptr<ITransport> openTransport(std::string* error);

    Setup setup_;
    std::string defaultMap_;  // the game's default map (a local game may start in another)
    std::unique_ptr<LocalServer> local_;
    LocalPlayers players_;
    std::vector<std::unique_ptr<Seat>> seats_;  // the first player's always, the others' as they come
    SessionMode mode_ = SessionMode::None;
    std::string address_;
    LocalGame game_;
    Request request_ = Request::None;
    LocalGame requestedGame_;
    std::string awaitedMap_;
    bool starting_ = false;  // the local game is on the way (local_ without players)
    // The client part of the map new clients start in, read before they are made.
    std::string clientMapName_;
    std::shared_ptr<const PreparedMap> clientMap_;
    std::string requestedAddress_;
    double time_ = 0.0;
};

}  // namespace me
