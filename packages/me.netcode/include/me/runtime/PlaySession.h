#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/maps/CellStreamer.h"
#include "me/maps/Maps.h"
#include "me/net/LoopbackTransport.h"
#include "me/runtime/GameModule.h"
#include "me/runtime/LocalServer.h"
#include "me/runtime/ProjectSettings.h"
#include "me/runtime/Session.h"
#include "me/world/Builtins.h"

namespace me {
class PackageSet;
}

namespace me {

// A map of a play session, with its scenes as JSON (the editor passes the open scene with its
// unsaved changes). Entity ids stored in the scenes are kept (the editor's selection carries over).
// A map instance loads the scenes (without their ClientOnly entities and decoration); every client
// creates their ClientOnly entities and loads their Static ones itself.
struct PlayMap {
    MapDefinition map;
    std::vector<std::string> scenesJson;  // in the order of map.scenes
    // A streaming map: its cells (me/maps/MapCells.h). The server loads them all, clients stream them
    // around their camera (CellStreamer). Null: not streaming.
    std::shared_ptr<const CellSplit> cells;

    static PlayMap fromScene(std::string name, std::string sceneJson);  // a Shared map of one scene
};

struct PlaySettings {
    int clientCount = 1;
    std::vector<PlayMap> maps;  // may be empty (an empty world)
    std::string startMap;       // where players start; empty = the first map
    // Per test client (by index): "Map" (by the map's policy) or "Map#2" (its 2nd instance, opened if
    // needed); empty or missing = startMap.
    std::vector<std::string> clientStartMaps;
    NetConditions network;  // simulated lag / jitter / loss between server and clients
    ServerSettings server;
    ClientSettings client;
    PositionEncoding positions;  // Network > World size
    uint64_t seed = 1;
    // Without package me.auth test clients play as the account "local", like the player of a local
    // game (gameType singleplayer / both). False: no accounts (a networked game without me.auth).
    bool localAccount = false;
    // Player > Game type and Start mode: how test clients start and what the game's code hears from
    // Session (C#). Play mode stands in for the build: the play server is the local server of a
    // local game and the dedicated server of a networked one (see PlaySession's ISessionControl).
    GameType gameType = GameType::Multiplayer;
    StartMode startMode = StartMode::Auto;
    bool hostCoop = false;  // Player > Host co-op: a singleplayer game's Session.Connect joins the play server too
    // Network > Local game > Server loop afterCommands (a singleplayer game): the clients first, then the server's
    // ticks, then the clients take the new state (as GameSession does). The loop thread ticks in the frame here.
    bool ticksAfterCommands = false;
    LoadingScreenSettings loadingScreen;  // Player > Loading screen
};

// What the editor runs when you press Play: one server and N clients in the same process,
// each with its own World, talking through an in-memory network. Nothing is shared between
// them except the (immutable) type registries — exactly like separate machines.
// The server is a LocalServer, the same one a local game (gameType singleplayer / both) runs in
// the game client; play mode adds test clients and simulated network conditions.
// `packages` (the project's active packages) add components and hook into every world
// (NetcodeHooks); it must outlive the session.
//
// Session (C#) in play mode (ISessionControl): play mode stands in for what the build would do.
//  - Start mode Auto: test clients join the play server at once, as Local (singleplayer) or Remote
//    (multiplayer, both: the built client would connect); Menu: they stay offline (None) until their
//    code calls StartLocal (Local) or Connect (Remote: the address is ignored, the play server stands
//    in for the dedicated server).
//  - Net.IsLocal of the play server: singleplayer true, multiplayer false, both: as the last request, but a client
//    that connects while another one plays a local game joins that game (host co-op), so it stays true.
//  - Net.IsHost: the first test client that starts a local game; the others stand in for friends who joined it. When it
//    leaves, the next one to start a local game is the host.
//  - Leave: that test client starts again offline (fresh game code, Mode None), like a game client
//    going back to its menu; the play server keeps running (Stop ends play mode).
//  - More people on a test client's screen (addLocalPlayer): each is one more test client, which goes where player 0's
//    goes: it exists while that one is in a game.
//  - StartLocal with a saved game (LocalGame::save) loads it into the play server (every test client
//    goes to its saved place); Leave saves the game there first, like a local game.
class PlaySession final : public ISessionControl {
public:
    PlaySession(IGameModule& module, PlaySettings settings, const PackageSet* modules = nullptr);
    ~PlaySession() override;

    bool start();
    void stop();
    bool running() const { return running_; }

    // Advance by one frame. The server runs fixed ticks (catching up if dt is large);
    // clients update once per frame, like a real game loop.
    void update(float dt);

    ServerHost& server() { return local_->server(); }
    LocalServer& localServer() { return *local_; }
    int clientCount() const { return static_cast<int>(clients_.size()); }
    ClientHost& client(int index) { return *clients_[index]; }
    int addClient();
    void removeClient(int index);  // and the other people on its screen

    // ---- several people on a test client's screen (me/runtime/LocalPlayers.h; C#: LocalPlayers): each is a client of
    // the session too (client(i)), next to the one whose screen it is, which is player 0 there.
    int screenOf(int index) const;  // the client whose screen it plays on (itself for player 0)
    std::vector<int> screenClients(int index) const;  // the clients of that screen now, by player number
    LocalPlayers& screenPlayers(int index);
    // The loading screen of a client (me/runtime/LoadingScreen.h). Whoever shows it says so (LoadingScreen::present); the
    // others wait for nothing.
    LoadingScreen& loadingScreen(int index);
    // The devices of the screen's window (the Game view), shared out between its players. Null: none.
    void setScreenInput(int index, InputState* input);

    LoopbackNetwork& network() { return local_->network(); }
    // Every client without conditions of its own.
    void setNetworkConditions(const NetConditions& c) { local_->setNetworkConditions(c); }
    // One client's network (by its position, as client(index)); kept when it reconnects. The network simulator of
    // the editor's Game settings window, scenario tests.
    void setClientNetworkConditions(int index, const NetConditions& c);
    void clearClientNetworkConditions(int index);
    bool clientNetworkConditions(int index, NetConditions& out) const;
    // A client's clock runs `rate` times as fast as the server's (tests of clock synchronization and of a client
    // that speeds its clock up): its frames see dt * rate.
    void setClientClockRate(int index, double rate);
    double time() const { return local_ ? local_->time() : 0.0; }
    const ComponentRegistry& components() const { return components_; }
    const RpcRegistry& rpcs() const { return rpcs_; }

    // ISessionControl: what a test client's game code asks (C#: Session); see above.
    SessionMode mode(const ClientHost& client) const override;
    bool canStartLocal() const override { return settings_.gameType != GameType::Multiplayer; }
    bool canConnect() const override { return settings_.gameType != GameType::Singleplayer || settings_.hostCoop; }
    // As the built game says (C#: Session.CanOpenToNetwork); openToNetwork itself refuses: the test clients share one game.
    bool canOpenToNetwork() const override {
        return settings_.gameType == GameType::Both || (settings_.gameType == GameType::Singleplayer && settings_.hostCoop);
    }
    bool startLocal(ClientHost& client, const LocalGame& game, std::string* error) override;
    bool connect(ClientHost& client, const std::string& address, std::string* error) override;
    void leave(ClientHost& client) override;
    void quit() override;  // play mode keeps running (a built game closes): only noted in the log
    SessionMode clientMode(int index) const { return index >= 0 && index < clientCount() ? mode(*clients_[index]) : SessionMode::None; }
    LocalPlayers* localPlayers(const ClientHost& client) override;
    int32_t localPlayerNumber(const ClientHost& client) const override;
    int32_t firstPlayerIndex(const ClientHost& client) const override;
    ClientHost* localPlayerClient(const ClientHost& client, int32_t number) override;
    int32_t addLocalPlayer(ClientHost& client, int32_t gamepad, bool keyboardAndMouse, std::string* error) override;
    bool removeLocalPlayer(ClientHost& client, int32_t number) override;

private:
    struct TestClient {
        int index = 0;  // the test client's number (its listener, start map, link)
        SessionMode mode = SessionMode::None;
        std::string save;  // StartLocal's slot: loaded into the play server, saved there on Leave
        int screen = 0;       // the test client (its number) whose screen it plays on: itself, or player 0's
        int32_t player = 0;   // which player of that screen
    };
    // A test client's screen: who plays on it, and the test client number each of them always gets.
    struct Screen {
        LocalPlayers players;
        std::unordered_map<int32_t, int> clientOf;  // player number -> test client number
    };
    std::unordered_map<int, std::unique_ptr<LoadingScreen>> loading_;  // by test client number, as long as the session
    LoadingScreen& loadingScreenOf(int number);
    void holdPlayServer();  // LoadingScreenSettings::pauseLocalGame, as GameSession does
    void updateScreens();  // clients of players who joined or left a screen, their input
    void dropClient(int position);
    int positionOfIndex(int index) const;
    SessionMode initialMode() const;
    std::unique_ptr<ClientHost> makeClient(int index);
    int positionOf(const ClientHost& client) const;
    TestClient* stateOfIndex(int index);
    void restartLeaving();
    std::vector<TestClient> states_;  // parallel to clients_
    int hostIndex_ = -1;              // the test client that is the host of the local game (-1: none)
    std::unordered_map<int, std::unique_ptr<Screen>> screens_;  // by the number of player 0's test client
    std::vector<int> leaving_;        // test client numbers to start again offline (Leave)
    std::string pendingLoad_;         // a saved game StartLocal asked for, loaded before the next tick
    IGameModule& module_;
    const PackageSet* modules_;
    PlaySettings settings_;
    MapRegistry maps_;
    std::unordered_map<std::string, std::vector<nlohmann::json>> scenes_;  // map name -> its scenes, parsed (+ its cells, last)
    std::unordered_map<std::string, std::shared_ptr<const CellSplit>> cells_;  // streaming maps: their cells
    std::unique_ptr<MapScenes> clientScenes_;  // reads scenes_ on another thread
    bool mapReady(ClientId client, const std::string& map);  // ServerHost::MapReady
    std::unordered_map<ConnectionId, int> clientOfLink_;  // loopback link -> test client index
    std::unordered_map<int, NetConditions> clientNets_;    // test client index -> its own network
    std::unordered_map<int, double> clockRates_;           // test client index -> clock rate
    ConnectionId linkOfIndex(int clientIndex) const;
    ConnectionId linksMade_ = 0;
    // The start of a test client: clientStartMaps[index] ("Map" / "Map#2"), else startMap.
    std::string startOf(int clientIndex) const;
    MapInstance* placeTestClient(ClientId client, ConnectionId link);
    ComponentRegistry components_;
    RpcRegistry rpcs_;
    std::unique_ptr<LocalServer> local_;
    std::vector<std::unique_ptr<ClientHost>> clients_;
    int nextClientIndex_ = 0;
    bool running_ = false;
};

}  // namespace me
