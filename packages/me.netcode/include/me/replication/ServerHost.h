#pragma once
#include <atomic>
#include <functional>
#include <mutex>

#include <nlohmann/json.hpp>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/net/BitStream.h"
#include "me/net/RateLimit.h"
#include "me/maps/Maps.h"
#include "me/net/Transport.h"
#include "me/replication/MapInstance.h"
#include "me/replication/Protocol.h"
#include "me/replication/RpcRegistry.h"
#include "me/replication/WorkerPool.h"

namespace me {

// Game code of the whole server process rather than of one map instance (C#: GlobalSystem):
// chat, parties, matchmaking, moving players between maps. It has a world of its own, never
// replicated: state shared by that code.
class IProcessListener {
public:
    virtual ~IProcessListener() = default;
    virtual void onStart() {}
    virtual void onTick(float /*dt*/) {}           // every server tick, before the instances
    virtual void onIdle() {}                       // a paused server: no tick (code after an await may go on)
    virtual void onClientConnected(ClientId) {}    // handshake done, before it enters a map
    virtual void onClientDisconnected(ClientId) {}
    // Every RPC from a player (the player's instance gets it too).
    virtual void onRpc(ClientId /*from*/, RpcId, std::span<const uint8_t> /*payload*/) {}
    // A player asks to pause (or resume) the server (C#: Session.RequestPause): 1 = yes, 0 = no,
    // -1 = no opinion (the default rule: yes for the host of a local game, no for everyone else).
    virtual int onPauseRequest(ClientId /*from*/, bool /*pause*/) { return -1; }
};

// The authoritative server process. It owns the network: connections, the handshake, and which
// map instance each player is in. The game itself runs in map instances (MapInstance.h); every
// player is in exactly one of them, and the ServerHost routes the player's messages there.
//
// Each tick():
//   1. reads network messages: handshakes here, acks / movement commands / RPCs go to the
//      player's instance,
//   2. ticks every instance (characters, gameplay, physics, replication) side by side on worker
//      threads (ServerSettings::instanceThreads); an instance is on one thread at a time, and
//      instances without players tick every emptyTickInterval-th tick,
//   3. does what the instances asked of the process meanwhile, instance by instance in order:
//      their packets, moving players, opening / closing / locking instances, kicks,
//   4. sends.
// While the server is paused (setPaused) only 1. and 4. happen: the world, game code, physics and the
// tick counter stand still; handshakes, RPC handlers and what they send go on.
// So while an instance ticks the process does not change: game code can read it (instance
// summaries, players, maps) from any instance, and what it asks happens after the tick (transfer
// returns whether the request was taken; a move that turns out impossible is logged). The result
// does not depend on the number of threads.
class ServerHost final : public IInstanceHost {
public:
    ServerHost(ITransport& transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
               ServerSettings settings = {});
    ~ServerHost() override;
    ServerHost(const ServerHost&) = delete;
    ServerHost& operator=(const ServerHost&) = delete;

    // Game code of the whole process (IProcessListener) and its world; start() calls its onStart.
    void setProcessListener(std::unique_ptr<IProcessListener> listener) { process_ = std::move(listener); }
    void start();
    World& processWorld() { return processWorld_; }

    // How the process prepares a new instance before its first tick (packages' hooks, the map's
    // scenes, the game's listener, start()) and what it does before one is destroyed.
    using InstanceCallback = std::function<void(MapInstance&)>;
    void setInstanceCallbacks(InstanceCallback setup, InstanceCallback teardown);

    // The maps the server runs (instancing policies, player limits, the default map). Without
    // them every map is Shared and new players join the first instance. Must outlive the server.
    void setMaps(const MapRegistry* maps) { maps_ = maps; }
    const MapRegistry* maps() const { return maps_; }

    // Where a new player goes instead of the default map (the editor's play mode: a start map per test
    // client). Null result: the default map.
    using JoinPlacement = std::function<MapInstance*(ClientId client, ConnectionId connection)>;
    void setJoinPlacement(JoinPlacement placement) { joinPlacement_ = std::move(placement); }

    // A new running copy of `map` (setup callback included). group: the party (PerParty) or the
    // player (Personal) it belongs to; 0 = nobody.
    MapInstance& createInstance(std::string map, uint64_t group = 0);
    MapInstanceId openInstance(std::string_view map) override;  // createInstance of a known map (game code)
    // Where a player going to `map` belongs by the map's instancing policy: an open instance
    // (not locked, not full), or a new one. group: PerParty: the party (0: the player alone);
    // Personal: ignored (the player). Null for an unknown map, or Manual without an open instance.
    MapInstance* placeFor(std::string_view map, ClientId client, uint64_t group = 0);
    // Asked before an instance of `map` is made for a player who is on the way there. False: not yet (the map's files are
    // being read, the player's loading screen is coming up); the player stays where they are and it is asked again every
    // tick. Null: always at once.
    using MapReady = std::function<bool(ClientId client, const std::string& map)>;
    void setMapReady(MapReady ready) { mapReady_ = std::move(ready); }
    // New instances run their game code's OnStart in steps of this many milliseconds, one a tick (0: all of it at once): a
    // server in a game client, which draws frames between them. Players on the way there wait.
    void setStartBudget(double ms) { startBudget_ = ms; }
    bool starting() const;  // one of them is not finished
    void continueStarts();   // the next step of each (tick() does it too)
    // The rest of every start that is not finished, now.
    void finishStarts();
    // A locked instance takes no new players (placeFor skips it); its players stay.
    void setLocked(MapInstanceId id, bool locked) override;
    bool locked(MapInstanceId id) const;
    uint64_t groupOf(MapInstanceId id) const;
    // Destroys an instance (teardown callback included); its players are kicked.
    void closeInstance(MapInstanceId id) override;
    void closeAllInstances();  // shutdown: teardown callbacks, players are not told
    MapInstance* instance(MapInstanceId id);
    const std::vector<std::unique_ptr<MapInstance>>& instances() const { return instances_; }
    // The first instance created (play mode, tests). Null before any exists.
    MapInstance* defaultInstance() { return instances_.empty() ? nullptr : instances_.front().get(); }
    MapInstance* instanceOf(ClientId client);  // null while the player is between instances

    // Moves a player to another map, to an instance chosen by the map's policy (placeFor; group:
    // the party). The player's entity (its viewer, if the player owns it) goes along: saved and
    // destroyed here, loaded there with a new id, at the spawn point `spawn` (empty: the map's
    // first one; a map without spawn points: where it was). The client loads the map and confirms
    // (Ready); meanwhile the player is in no instance. False: no instance to go to.
    bool transfer(ClientId client, std::string_view map, uint64_t group = 0, std::string spawn = {}) override;
    // ...to this instance (Manual maps, the editor's Instances window).
    bool transferTo(ClientId client, MapInstanceId instance, std::string spawn = {}) override;
    std::vector<InstanceSummary> instanceSummaries() const override;
    const MapDefinition* mapDefinition(std::string_view map) const override { return maps_ ? maps_->find(map) : nullptr; }
    void sendRpcTo(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable) override;

    // Advances every instance by exactly one fixed step (1 / tickRate) (or none: an empty instance
    // between its ticks); closes instances that stayed empty longer than their map's emptyLifetime
    // (unless the map is persistent).
    void tick();
    // Threads that ticked instances in the last tick (1: one after another).
    uint32_t tickThreads() const { return tickThreads_; }

    // A local game: the server runs inside a game client (LocalServer). Game code asks with
    // Net.IsLocal; which player is the one at this computer: isHost.
    void setLocal(bool local) { local_ = local; }
    bool isLocal() const override { return local_; }
    // Which connections are the host of a local game (LocalServer: the ones in memory, not friends over ENet). Asked once,
    // when a connection opens; without it nobody is the host. Set before clients connect.
    using HostConnection = std::function<bool(ConnectionId connection)>;
    void setHostConnection(HostConnection host) { hostConnection_ = std::move(host); }
    // Still answers for a player who is leaving, while game code hears about it.
    bool isHost(ClientId client) const override;

    // The snapshot budget of a player by its transport connection (fallback: ServerSettings::snapshotBudgetBytes).
    // A local game opened to friends (LocalServer::openToNetwork): no limit in memory, a limit over ENet.
    using ConnectionBudget = std::function<uint32_t(ConnectionId connection, uint32_t fallback)>;
    void setConnectionBudget(ConnectionBudget budget) { connectionBudget_ = std::move(budget); }
    uint32_t snapshotBudget(ClientId client, uint32_t fallback) const override;
    // The transport connection of a player (0: none), e.g. to tell an in-memory player from one over ENet.
    ConnectionId connectionOfClient(ClientId client) const;
    // Connections ServerSettings::limits do not apply to (a local game: its own player in memory, not friends over
    // ENet). Without it every connection is limited. Set before clients connect.
    using TrustedConnection = std::function<bool(ConnectionId connection)>;
    void setTrustedConnections(TrustedConnection trusted) { trusted_ = std::move(trusted); }
    // What the limits did to a player so far (tests, admin tools).
    struct AbuseStats {
        uint32_t malformed = 0;      // malformed messages, unknown message types and RPCs
        uint32_t rpcsDropped = 0;    // over ServerSettings::limits.rpcsPerSecond
        uint32_t messagesDropped = 0;  // over ServerSettings::limits.bytesPerSecond
        float strikes = 0.0f;        // points now (they fade)
    };
    bool abuseStats(ClientId client, AbuseStats& out) const;

    // Pause: no ticks (instances, global game code, physics, the tick counter) until resumed. Clients
    // are told (SimulationState): they keep drawing, their interpolation and prediction stop too.
    void setPaused(bool paused) override;
    bool paused() const override { return paused_; }
    // The server stands still like a paused one, but the game does not hear of it (Simulation.Paused stays as it is): a local
    // game whose player still sees the loading screen (GameSession, LoadingScreenSettings::pauseLocalGame).
    void setHeld(bool held);
    bool held() const { return held_; }
    // Time scale of the simulation: game code's dt, package systems (animation), physics. 1 = real time;
    // the tick rate stays (clients interpolate as usual), players' own characters keep their speed.
    void setTimeScale(float scale) override;
    float timeScale() const override { return timeScale_; }
    void sendServerStats(ClientId client, float interval) override;

    // ---- saved games (me/runtime/SaveGames.h)
    // The whole game, between ticks: every map instance (its world with entity ids, without what is
    // transient), the global world, where each player is and what they own (by account), the simulated
    // time. Players without an account (a server without an authenticator) are not in it.
    nlohmann::json captureState() const;
    // Replaces the game with a captured one, between ticks: every instance closes (game code stops), the
    // saved ones start with their saved worlds instead of their maps' scenes (MapInstance::restored), the
    // global world is replaced. Connected players move to their saved places and get their entity back
    // (C#: OnPlayerArrived); players who connect later find theirs (by account).
    bool restoreState(const nlohmann::json& state, std::vector<std::string>* warnings = nullptr);
    // The header of a saved game of this server (see SaveGames.h); `extra` adds fields (title, thumbnail).
    nlohmann::json saveHeader(std::string_view slot, const nlohmann::json& extra) const;
    // Game code's requests (IInstanceHost): captured / applied between ticks, files on a worker thread.
    uint64_t requestSave(std::string slot, nlohmann::json header) override;
    uint64_t requestLoad(std::string slot) override;
    int requestStatus(uint64_t token, std::string* error) override;

    const ServerSettings& settings() const { return settings_; }
    float tickInterval() const { return 1.0f / static_cast<float>(settings_.tickRate); }
    Tick currentTick() const { return tick_; }  // ticks since the process started

    std::vector<ClientId> clients() const override;  // every connected player (handshake done), sorted
    void kick(ClientId client, std::string_view reason) override;  // Reject code "kicked"
    // Disconnects a client with a Reject of this code (Auth.h reject::k*), reason and details (JSON or "").
    void reject(ClientId client, std::string_view code, std::string_view reason, std::string_view details = {});

    // ---- authentication (me/replication/Auth.h)
    // Who may play. Without one every client is taken (no accounts). Set before clients connect.
    void setAuthenticator(std::unique_ptr<IServerAuthenticator> authenticator) { authenticator_ = std::move(authenticator); }
    IServerAuthenticator* authenticator() { return authenticator_.get(); }
    // The verdict on a client's Hello (IServerAuthenticator::begin). Any thread; applied at the start
    // of the next tick. A verdict for a client that has gone (or timed out) is ignored.
    void completeAuth(ClientId client, AuthDecision decision);
    const PlayerAccount* accountOf(ClientId client) const override;
    // Connections without Welcome yet (waiting for Hello or being verified).
    uint32_t pendingConnections() const;
    // ---- for map instances (IInstanceHost)
    void send(ClientId client, Channel channel, std::span<const uint8_t> data) override;
    uint32_t epochOf(ClientId client) const override;
    bool transportStats(ClientId client, TransportStats& out) const override;

private:
    enum class AuthStage : uint8_t { WaitingHello, Verifying, Done };
    struct Connection {
        ClientId id = kNoClient;
        ConnectionId connection = 0;
        bool welcomed = false;
        AuthStage stage = AuthStage::WaitingHello;
        Tick since = 0;          // the tick the current handshake stage started (timeouts)
        bool rejected = false;   // Reject sent, the disconnect is on its way: nothing more is read
        bool hasAccount = false;
        PlayerAccount account;
        MapInstanceId instance = kNoMapInstance;  // where the player is, or is going to (after the handshake)
        uint32_t epoch = 0;     // map changes so far (protocol: ChangeMap / Ready / Epoch)
        bool inTransit = false;  // ChangeMap sent, Ready not received yet: in no instance
        bool joined = false;     // has been in an instance (the next arrival is a transfer)
        nlohmann::json carried;  // the player's entity on its way (saveEntity), null if none
        std::string spawn;       // where it appears
        bool restoring = false;  // going to its place in a loaded saved game (restores_)
        float statsInterval = 0;  // sendServerStats: seconds between two, 0 = none
        double statsNext = 0;
        bool trusted = false;     // ServerSettings::limits do not apply (setTrustedConnections)
        bool host = false;        // the player of the local game (setHostConnection)
        TokenBucket rpcBudget, byteBudget;
        StrikeCounter strikes;
        AbuseStats abuse;
        bool warned = false;      // a dropped RPC or message was logged once
    };
    // performance statistics (me/core/Performance.h) after each tick; the chosen clients get them too
    void reportPerformance(double tickMs);
    struct PerfWindow {
        double start = -1;  // seconds (steady clock)
        uint32_t ticks = 0;
        uint64_t bytes = 0;
        float tickRate = 0, bytesPerClient = 0;
    } perfWindow_;

    void arrive(Connection& c);  // Ready: the player enters its instance
    // While instances tick: the queue of the instance this thread ticks (null otherwise: act now).
    std::vector<std::function<void()>>* deferred();
    MapInstance& createInstance(MapInstanceId id, std::string map, uint64_t group, const nlohmann::json* restored = nullptr);
    bool transferNow(ClientId client, std::string_view map, uint64_t group, std::string spawn);
    bool transferToNow(ClientId client, MapInstanceId instance, std::string spawn);
    MapInstance* findPlace(std::string_view map, ClientId client, uint64_t& group);  // placeFor() without making one
    struct Traveller {  // a player whose instance is not ready yet
        ClientId client = kNoClient;
        std::string map;                         // the instance its policy chooses...
        uint64_t group = 0;
        MapInstanceId instance = kNoMapInstance;  // ...or this one
        std::string spawn;
    };
    std::vector<Traveller> travellers_;
    void moveTravellers();  // every tick
    MapReady mapReady_;
    double startBudget_ = 0.0;
    void tickInstances();
    // Threads that tick map instances (and help with their systems' parallelFor, me/replication/WorkerPool.h).
    std::unique_ptr<WorkerPool> workers_;
    std::vector<std::vector<std::function<void()>>> deferred_;  // per ticking instance
    uint32_t tickThreads_ = 1;
    void handleEvent(NetEvent& ev);
    // Null, or what was wrong with the message (malformed, an unknown type or RPC): a strike (limits).
    const char* handleMessage(Connection& c, Channel ch, std::span<const uint8_t> data);
    // Adds strike points; at ServerSettings::limits.maxStrikes the client is removed. True: it was.
    bool strike(Connection& c, float points, const char* why);
    TrustedConnection trusted_;
    HostConnection hostConnection_;
    static double limitClock();  // seconds (steady clock) for the limits' budgets
    void handleHello(Connection& c, BitReader& r);
    void welcome(Connection& c, AuthDecision decision);  // the handshake succeeded: Welcome, then the start map
    void applyAuthDecisions();                           // the verdicts completeAuth queued
    void expireHandshakes();                             // helloTimeout / authTimeout
    std::unique_ptr<IServerAuthenticator> authenticator_;
    std::mutex authMutex_;
    std::vector<std::pair<ClientId, AuthDecision>> authDecisions_;
    std::unordered_map<ClientId, PlayerAccount> leaving_;  // while game code hears a player left
    ClientId leavingHost_ = kNoClient;                     // the same, when it is the host
    void dropClient(ConnectionId connection);
    Connection* connectionOf(ClientId id);

    ITransport& transport_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    ServerSettings settings_;
    uint64_t schemaHash_ = 0;
    InstanceCallback setup_, teardown_;
    JoinPlacement joinPlacement_;
    ConnectionBudget connectionBudget_;
    World processWorld_;
    std::unique_ptr<IProcessListener> process_;
    const MapRegistry* maps_ = nullptr;
    std::vector<std::unique_ptr<MapInstance>> instances_;
    struct Slot {  // what placement knows about an instance
        uint64_t group = 0;
        bool locked = false;
        float emptyFor = 0.0f;  // s without players
    };
    std::unordered_map<MapInstanceId, Slot> slots_;
    void closeEmptyInstances();
    std::atomic<MapInstanceId> nextInstanceId_{1};  // (openInstance may reserve one during the tick)

    Tick tick_ = 0;
    std::atomic<bool> local_{false};  // read by instances on worker threads
    std::atomic<bool> paused_{false};
    bool held_ = false;
    std::atomic<float> timeScale_{1.0f};
    void sendSimulationState(ConnectionId connection);  // paused, time scale, tick
    void broadcastSimulationState();
    void handlePauseRequest(Connection& c, bool pause);
    // ---- saved games (src/SaveGames.cpp)
    struct Restore {
        MapInstanceId instance = kNoMapInstance;
        EntityId entity = kInvalidEntity;                           // the player's entity (viewer) there
        std::vector<std::pair<MapInstanceId, EntityId>> owned;     // what the player owned, anywhere
    };
    std::unordered_map<std::string, Restore> restores_;  // account -> where a loaded game left the player
    void restorePlayer(Connection& c, MapInstance& to);   // arriving: owner of their entities, their entity back
    void sendChangeMap(Connection& c, MapInstance& to);
    struct Job;
    mutable std::mutex jobsMutex_;
    std::unordered_map<uint64_t, std::shared_ptr<Job>> jobs_;
    uint64_t nextJob_ = 1;
    void runJobs();  // between ticks: loads whose file has been read are applied
    void startSave(std::shared_ptr<Job> job);
    ClientId nextClientId_ = 1;
    std::unordered_map<ConnectionId, Connection> connections_;
    std::unordered_map<ClientId, ConnectionId> clientConnections_;
};

uint64_t combinedSchemaHash(const ComponentRegistry& components, const RpcRegistry& rpcs);

}  // namespace me
