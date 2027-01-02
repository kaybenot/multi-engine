#pragma once
#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/net/BitStream.h"
#include "me/net/Transport.h"
#include "me/netcode/GroupViews.h"
#include "me/netcode/InputStream.h"
#include "me/netcode/MoveDrive.h"
#include "me/netcode/NetGroups.h"
#include "me/netcode/StateHistory.h"
#include "me/netcode/NetTime.h"
#include "me/netcode/PredictedState.h"
#include "me/physics/PhysicsWorld.h"
#include "me/runtime/WorldHost.h"
#include "me/replication/AdaptiveBudget.h"
#include "me/replication/Auth.h"
#include "me/replication/CrowdSheets.h"
#include "me/replication/HostSystem.h"
#include "me/replication/InterestGrid.h"
#include "me/replication/Protocol.h"
#include "me/replication/RpcRegistry.h"
#include "me/replication/SimulationCells.h"
#include "me/replication/SpawnPacer.h"
#include "me/world/World.h"

namespace me {

// A running copy of a map on a server (several may run the same map: channels, dungeons).
using MapInstanceId = uint32_t;
inline constexpr MapInstanceId kNoMapInstance = 0;

struct ServerSettings {
    uint32_t tickRate = 20;                // simulation + send rate (Hz)
    float interestRadius = 120.0f;         // entities closer than this are sent to a client (Relevance: per entity)
    float interestHysteresis = 1.15f;      // ...and dropped only beyond radius * hysteresis
    float gridCellSize = 64.0f;
    uint32_t snapshotBudgetBytes = 1200;   // unreliable bytes per client per tick (~MTU); 0: no limit (local games)
    uint32_t maxClients = 4096;
    // Loading screens (docs/design/loading-screens.md): s the server waits for a player's screen to cover the picture, and s
    // after which a player counts as playing whatever their client says (0: never).
    float loadingAnswerTimeout = 1.0f;
    float loadingTimeout = 60.0f;
    float workTickShare = 0.25f;  // of a tick, for work of game code cut into pieces (C#: Work.Yield)
    SimulationSettings simulation;         // sleeping cells, simulation level of detail
    // Instances tick side by side on this many threads (0: one per CPU core; 1: one after another
    // on the thread that calls ServerHost::tick). See ServerHost::tick.
    uint32_t instanceThreads = 0;
    uint32_t emptyTickInterval = 1;  // an instance without players ticks every Nth tick (1: every tick)
    // The handshake (me/replication/Auth.h): a new connection must send Hello within helloTimeout s,
    // its credential must be verified within authTimeout s; at most maxPendingConnections
    // connections may be waiting for either at a time (more are dropped at once).
    float helloTimeout = 10.0f;
    float authTimeout = 15.0f;
    uint32_t maxPendingConnections = 64;
    // The input stream (docs/design/realtime-interactions.md): an input may be at most this much older than the
    // server's time when it arrives (its time is moved up to that), and at most inputFutureMs later.
    float maxInputAgeMs = 500.0f;
    float inputFutureMs = 30.0f;
    // events per second of one game channel at most (0: no limit; MapInstance::setInputRate per channel), burst
    float inputRatePerSecond = 0.0f;
    float inputRateBurst = 8.0f;
    // A movement command waits (to the next tick) while game code has not seen every input up to its time: inputs that
    // arrived in this tick and are earlier than it (game code reads them after the characters moved), or a command later
    // than the input stream's watermark. What an input starts (an action that drives the character, MoveDrive.h) then
    // moves the same step the client predicted. Never longer than the player's maximum input age.
    bool commandsWaitForInputs = true;
    GroupSettings groups;  // high-fidelity groups, their history and view tiers
    // Many entities in view (docs/design/crowd-replication.md). Only for players with a snapshot budget: the player of
    // a local game (no limit, the network is in memory) gets every change every tick, in full.
    struct Crowd {
        // Numeric fields (Int, UInt, quantized Float / Vec3) go as differences to the value the client confirmed.
        bool deltaCompression = true;
        // Entities farther than this from the player are sent less often: the interval grows with the distance up to
        // farSendInterval ticks at the view distance (1: every tick everywhere). Entities in a
        // high-fidelity group, with a HistoryShape (lag compensation) or of the player itself are always sent every tick.
        float fullRateDistance = 40.0f;
        uint32_t farSendInterval = 3;
        // Priorities of component types (by name) over ComponentDesc::netPriority: when the budget runs out, entities
        // whose changed components have a higher priority go first.
        std::vector<std::pair<std::string, float>> priorities;
        // Entities with a CrowdMember component farther than this from a player go to that player simplified: only
        // their look (ComponentDesc::crowdLook and lookComponents), their places in sheets of everybody around
        // (CrowdSheets.h) every simplifiedInterval ticks, rounded to simplifiedPrecision m. simplifyDistance 0: only
        // the ones with a distance of their own. An interval grows while a player's budget has no room for the sheets.
        float simplifyDistance = 60.0f;
        uint32_t simplifiedInterval = 10;
        float simplifiedPrecision = 0.1f;
        std::vector<std::string> lookComponents;
    } crowd;
    // The snapshot budget follows what each player's connection takes (AdaptiveBudget.h): snapshotBudgetBytes is where it
    // starts. In kilobytes per second, whatever the tick rate; maxKilobytesPerSecond 0: no limit. Not for players
    // without a budget. (Off here, for code that sets up a server by hand; on in Project Settings > Network.)
    struct Adaptive {
        bool enabled = false;
        float minKilobytesPerSecond = 8.0f;
        float maxKilobytesPerSecond = 128.0f;
    } adaptiveBudget;
    // Many entities coming into a player's view at once (it joined, or walked into a city) are spawned over several ticks:
    // the closest and the ones with a higher priority first, as fast as the player's connection takes them
    // (SpawnPacer.h). Entities linked to each other (an Attachment, colliders of one body) come together; the player's own
    // ones, global ones and high-fidelity groups come at once. In kilobytes per second, whatever the tick rate:
    // where every flood starts, and at most (0: no limit). Not for players without a budget (in memory).
    struct Spawns {
        bool spread = true;
        float startKilobytesPerSecond = 80.0f;
        float maxKilobytesPerSecond = 512.0f;
    } spawns;
    // Limits against a client that floods or fuzzes the server (docs/design/network-security.md). They do not apply to
    // trusted connections (ServerHost::setTrustedConnections: the player of a local game).
    struct ClientLimits {
        float rpcsPerSecond = 60.0f;  // RPCs to the server per second per player (0: no limit); more are dropped
        float rpcBurst = 120.0f;      // ...and at once
        float bytesPerSecond = 256.0f * 1024.0f;  // what one connection may send a second (0: no limit); more is dropped
        float bytesBurst = 1024.0f * 1024.0f;     // ...and at once
        // Strikes: a malformed message, an unknown message type or RPC 5 points, a dropped RPC 1, a dropped reliable
        // message 2, a dropped unreliable one 0.5. They fade at strikeDecay a second; at maxStrikes the player is
        // removed (Reject code "protocol"). 0: never.
        float maxStrikes = 20.0f;
        float strikeDecay = 1.0f;
    } limits;
    // Lag compensation of hitscan shots (MapInstance::raycastPast; docs/design/network-security.md, stage 3).
    struct LagCompensation {
        float maxRewindMs = 250.0f;       // a shot never sees the world further back than this (a very high ping shoots late)
        float interpolationDelay = 0.1f;  // s: how far behind the server clients show entities outside groups
    } lagCompensation;
};

// A hitscan shot as the shooter saw it (MapInstance::raycastPast).
struct PastRay {
    ClientId shooter = kNoClient;
    NetTime shotTime = 0;     // the shooter's network time when it fired (an input's time); clamped to plausible
    NetTime viewTime = 0;     // the time the shooter's client showed entities outside groups at (C#: NetView.ViewTimeOf);
                              // clamped to what the shooter's lag allows. 0: the server's estimate
    WorldPosition origin;
    Vec3 direction;           // need not be normalized
    float maxDistance = 100.0f;
    float radius = 0.0f;      // > 0: a thick ray (a sphere swept along it)
    EntityId ignore = kInvalidEntity;  // the shooter's own entity
    uint32_t worldLayers = ~0u;        // physics layers that stop the shot (walls); 0: nothing stops it
};
struct PastHit {
    EntityId entity = kInvalidEntity;  // an entity with history (its capsule then), or what the world ray hit
    WorldPosition point;
    float distance = 0.0f;
    bool world = false;                // the shot stopped at the physics world (a wall), not at an entity's capsule
    NetTime time = 0;                  // the time the hit entity was rewound to (world: the shot's time)
};

// Gameplay hooks of one map instance. The C++ demo implements this directly; the C# bridge
// forwards to managed code (one C# server context per instance).
class IServerListener {
public:
    virtual ~IServerListener() = default;
    virtual void onStart() {}
    // onStart() in steps: does what fits into budgetMs (0: everything) and returns whether that was all; called again until
    // it was. A loading screen moves between them.
    virtual bool onStartStep(double /*budgetMs*/) {
        onStart();
        return true;
    }
    virtual void onClientConnected(ClientId) {}     // a player joined the game: it starts in this instance
    virtual void onClientDisconnected(ClientId) {}  // a player of this instance left the game
    // A player came from another instance (ServerHost::transfer), with its entity (its viewer,
    // loaded here with a new id; kInvalidEntity if it had none).
    virtual void onPlayerEntered(ClientId, EntityId /*playerEntity*/) {}
    // A player is moving to another instance; its entity still exists (it goes along after this).
    virtual void onPlayerLeft(ClientId) {}
    virtual void onRpc(ClientId /*from*/, RpcId, std::span<const uint8_t> /*payload*/) {}
    virtual void onTick(float /*dt*/) {}
    // The server is paused: no tick, but code waiting after an await may go on (C#: continuations).
    virtual void onIdle() {}
};

struct MapDefinition;

// A player entered a map instance: joined the game there, or came from another one (the event of
// the instance's world; C#: MultiEngine.PlayerEntered).
struct PlayerEntered {
    uint32_t player = 0;      // ClientId
    uint32_t entity = 0;      // the player's entity (its viewer), 0 if none yet
    bool transferred = false;  // came from another instance (false: joined the game)
};
// A player left a map instance: left the game, or went to another one (C#: MultiEngine.PlayerLeft).
struct PlayerLeft {
    uint32_t player = 0;
    bool disconnected = false;  // left the game (false: went to another instance)
};
// The player sees the game: the loading screen after they came into this map instance is gone (the event of the instance's
// world; C#: MultiEngine.PlayerLoaded). What the client says, or ServerSettings::loadingTimeout.
struct PlayerLoaded {
    uint32_t player = 0;
};
inline constexpr const char* kPlayerLoadedName = "MultiEngine.PlayerLoaded";
inline constexpr const char* kPlayerEnteredName = "MultiEngine.PlayerEntered";
inline constexpr const char* kPlayerLeftName = "MultiEngine.PlayerLeft";

// What a map instance needs from the process that runs it: a way to its players, and what game
// code may ask of the process (moving players, running other instances). An instance knows the
// process only through this, so it can later run in a process of its own.
class IInstanceHost {
public:
    struct InstanceSummary {
        MapInstanceId id = 0;
        std::string map;
        uint32_t players = 0;
        bool locked = false;
        uint64_t group = 0;  // party / player of PerParty and Personal instances
    };

    virtual ~IInstanceHost() = default;
    virtual void send(ClientId client, Channel channel, std::span<const uint8_t> data) = 0;
    virtual void kick(ClientId client, std::string_view reason) = 0;
    virtual uint32_t epochOf(ClientId client) const = 0;  // the map epoch of the player (protocol)
    // What the transport measures of the player's connection (round trip, loss); false: nothing known.
    virtual bool transportStats(ClientId /*client*/, TransportStats& /*out*/) const { return false; }
    // Who the player is (me/replication/Auth.h); null for a server without an authenticator.
    // Thread-safe while the instances tick (accounts only change between ticks).
    virtual const PlayerAccount* accountOf(ClientId /*client*/) const { return nullptr; }
    // The server runs inside a game client: a local game (gameType singleplayer / both). C#: Net.IsLocal.
    virtual bool isLocal() const { return false; }
    // The player at the computer the local game runs on, as opposed to friends who joined it over the network (host
    // co-op). Always false on a dedicated server. C#: Net.IsHost. Thread-safe while the instances tick.
    virtual bool isHost(ClientId /*client*/) const { return false; }
    // Unreliable bytes the player gets per tick (snapshots); `fallback` is the instance's own setting
    // (ServerSettings::snapshotBudgetBytes, 0: no limit). A local game opened to friends limits only the
    // players who come over the network. Thread-safe while the instances tick.
    virtual uint32_t snapshotBudget(ClientId /*client*/, uint32_t fallback) const { return fallback; }
    // Pause and time scale of the whole server (C#: Simulation.Paused / TimeScale). A change asked while
    // instances tick happens after the tick.
    virtual bool paused() const { return false; }
    virtual void setPaused(bool /*paused*/) {}
    virtual float timeScale() const { return 1.0f; }
    // Sends the server's performance statistics (tick time, tick rate, entities, players) to a player
    // every `interval` seconds (0 = stop): the client reads them as Stat.ServerTickTime and the others.
    // Off for everyone by default; the game decides who gets them (everyone, administrators).
    virtual void sendServerStats(ClientId /*client*/, float /*interval*/) {}
    virtual void setTimeScale(float /*scale*/) {}
    // Saved games (me/runtime/SaveGames.h, C# SaveGames.SaveAsync / LoadAsync): a request carried out between
    // ticks; 0 = refused. requestStatus: 0 pending, 1 done, -1 failed (error set).
    virtual uint64_t requestSave(std::string slot, nlohmann::json header);  // MapInstance.cpp: 0
    virtual uint64_t requestLoad(std::string /*slot*/) { return 0; }
    virtual int requestStatus(uint64_t /*token*/, std::string* /*error*/) { return -1; }

    // ---- the process (see ServerHost for what they do)
    virtual bool transfer(ClientId client, std::string_view map, uint64_t group = 0, std::string spawn = {}) = 0;
    virtual bool transferTo(ClientId client, MapInstanceId instance, std::string spawn = {}) = 0;
    virtual std::vector<InstanceSummary> instanceSummaries() const = 0;
    virtual MapInstanceId openInstance(std::string_view map) = 0;  // kNoMapInstance: unknown map
    virtual void closeInstance(MapInstanceId id) = 0;
    virtual void setLocked(MapInstanceId id, bool locked) = 0;
    virtual const MapDefinition* mapDefinition(std::string_view map) const = 0;  // null without maps
    virtual std::vector<ClientId> clients() const = 0;  // every player of the process
    // An RPC to a player wherever it is (global game code: chat, parties); sent right away.
    virtual void sendRpcTo(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable) = 0;
};

// One running copy of a map: its own World, physics, native systems, game code (listener),
// interest management, sleeping cells and the replication state of every player in it.
// Instances know nothing of each other: the ServerHost (the process) owns the network, routes
// each player's messages to the instance the player is in, and ticks the instances.
//
// Each tick():
//   1. moves characters: players by their commands (the same steps their client predicted),
//      NPCs by CharacterController.move (physics module) while their cell is awake,
//   2. runs gameplay (listener->onTick) and the packages' native systems,
//   3. simulates physics (rigid bodies) and writes the results into the components,
//   4. replicates: for every player in the instance, figures out which entities it should see
//      (AOI) and sends only what changed since the player last confirmed it, plus the state of
//      its own character after its last command (for prediction).
class MapInstance : public WorldHost {
public:
    MapInstance(IInstanceHost& host, MapInstanceId id, std::string map, const ComponentRegistry& components, const ServerSettings& settings);
    ~MapInstance();
    MapInstance(const MapInstance&) = delete;
    MapInstance& operator=(const MapInstance&) = delete;

    MapInstanceId id() const { return id_; }
    const std::string& map() const { return map_; }
    std::string name() const;  // "Main#1": map and instance id (logs, tools)
    // The profiler zone of its tick ("[Main#1] tick"); its code logs with the prefix "[Main#1]" (LogContext).
    const char* profileName() const { return profileName_; }

    void setListener(std::unique_ptr<IServerListener> listener);
    // Runs listener->onStart(). With a budget (ServerHost::setStartBudget) only its first step: ServerHost goes on with
    // the next ticks, and nobody enters and nothing ticks before started().
    void start();
    bool started() const { return started_; }
    void setStartBudget(double ms) { startBudget_ = ms; }
    // ---- loading screens of players of this instance (docs/design/loading-screens.md; C#: Net.LoadingScreen)
    // Asks for a loading screen until endLoading: of one player, or (kNoClient) of everybody here and everybody who comes
    // in meanwhile. Returns its number. A player who leaves the instance is free of it.
    uint64_t beginLoading(ClientId client, std::string text);
    void loadingProgress(uint64_t hold, float progress);
    void loadingText(uint64_t hold, std::string text);
    // The screens go once the players have the state of this tick and everything around the place where they are now.
    void endLoading(uint64_t hold);
    void endAllLoading();  // the game's code was reloaded: nobody is left to end them
    // Every player it is for sees nothing of the game now, or took longer than loadingAnswerTimeout to say so. True for
    // an unknown hold.
    bool loadingCovered(uint64_t hold) const;
    // The player does not see the game yet (or not now). False for players who are not here.
    bool isLoading(ClientId client) const;
    // The player has everything around the place where they came in.
    bool firstViewSent(ClientId client) const;
    // Somebody asks for a loading screen here.
    bool holdsLoading() const { return !loadingHolds_.empty(); }
    void handleLoadingState(ClientId client, BitReader& r);

    void idle();   // a paused server: calls listener->onIdle()
    // The instance was loaded from a saved game (C# SaveGames.Loaded): its world came from the save, not
    // from its map's scenes. restoredWorld(): that world, only while the instance is being set up.
    bool restored() const { return restored_; }
    const nlohmann::json* restoredWorld() const { return restoredWorld_; }
    void setRestoredWorld(const nlohmann::json* world) {
        restoredWorld_ = world;
        if (world) restored_ = true;
    }
    void tick();   // one fixed step (1 / tickRate); the network is received and flushed by the ServerHost
    // A paused server: sends what RPC handlers queued for players (no state, no tick).
    void flushMessages();

    World& world() { return world_; }
    const World& world() const { return world_; }
    // ---- WorldHost (me/runtime/WorldHost.h): what packages that are not about networking use of an instance
    World& hostWorld() override { return world_; }
    const World& hostWorld() const override { return world_; }
    bool hostIsServer() const override { return true; }
    double hostTime() const override { return time(); }
    bool hostPaused() const override;
    bool hostTransform(EntityId e, Transform& out) const override;
    PhysicsWorld* hostPhysics() const override { return physics_.get(); }
    std::string_view hostMap() const override { return map_; }
    void hostPlayers(std::vector<Vec3>& out) const override;
    void addHostSystem(std::unique_ptr<HostSystem> system) override { systems_.add(std::move(system)); }
    const SystemSchedule& hostSystems() const override { return systems_; }
    // Physics comes from the physics package (null when the project does not use it). Install it
    // before the first tick (NetcodeHooks::onInstanceCreated).
    PhysicsWorld* physics() { return physics_.get(); }
    void setPhysics(std::unique_ptr<PhysicsWorld> physics) { physics_ = std::move(physics); }
    // Native per-tick systems of packages (HostSystem.h): run every tick after the C# systems.
    void addSystem(std::unique_ptr<HostSystem> system) { systems_.add(std::move(system)); }
    // What drives characters besides their commands (me/netcode/MoveDrive.h; package me.actions: root motion of
    // actions). Asked before every movement step of a player (the command's window of time) and of an NPC (the tick).
    void setMoveDriveProvider(MoveDriveProvider provider) { driveProvider_ = std::move(provider); }
    template <class T>
    T* findSystem() const {
        return systems_.find<T>();
    }
    // The statistics of every system (HostSystem::describe) into `out`, a JSON object.
    void describeSystems(nlohmann::json& out) const {
        describeRealtime(out);  // high-fidelity groups and the history (nothing without NetFidelity entities)
        systems_.each([&](HostSystem& s) { s.describe(out); });
    }
    void describeRealtime(nlohmann::json& out) const;
    const ServerSettings& settings() const { return settings_; }
    float tickInterval() const { return 1.0f / static_cast<float>(settings_.tickRate); }
    Tick currentTick() const { return tick_; }
    double time() const { return static_cast<double>(tick_) * tickInterval(); }  // seconds since the instance started
    // Simulated seconds: the sum of every tick's dt (time scale applied; a paused server adds nothing).
    double simulationTime() const { return simulationTime_; }
    void setSimulationTime(double seconds) { simulationTime_ = seconds; }  // a loaded saved game

    // --- players (the ServerHost moves them in and out, and routes their messages here)
    void addMember(ClientId client);     // joined the game: listener->onClientConnected
    void removeMember(ClientId client);  // left the game: listener->onClientDisconnected
    // Came from another instance with its entity (already in this world): it becomes the viewer;
    // listener->onPlayerEntered.
    void arrive(ClientId client, EntityId playerEntity);
    void depart(ClientId client);  // goes to another instance: listener->onPlayerLeft
    bool hasMember(ClientId client) const { return members_.count(client) != 0; }
    void handleAck(ClientId client, Tick newest, uint32_t bits);
    void handleInput(ClientId client, BitReader& r);  // fails the reader on malformed input
    void handleTimeRequest(ClientId client, BitReader& r);  // answers at once (TimeResponse)
    void handleInputStream(ClientId client, BitReader& r);  // fails the reader on malformed input

    // --- network time and the input stream (docs/design/realtime-interactions.md)
    // The instance's network time "now": the time of the tick being simulated (and, between ticks, of the next one):
    // tickToTime(currentTick() + 1). The state the tick produces goes out with that number.
    NetTime netNow() const { return tickToTime(tick_ + 1, settings_.tickRate); }
    uint32_t tickRate() const { return settings_.tickRate; }
    // A player's inputs (null until it sent its first input stream packet).
    const InputBuffer* inputs(ClientId client) const;
    // The input events that became complete in this tick's receive (in order); empty without any.
    std::span<const InputEvent> newInputs(ClientId client) const;
    // How late a player's inputs arrive: the server's time minus the time the packet covers (smoothed), and its
    // variation. 0 until measured.
    struct InputLag {
        float ms = 0.0f;
        float jitterMs = 0.0f;
        uint64_t samples = 0;
    };
    InputLag inputLag(ClientId client) const;
    // The plausible range of a player's input times, from its measured lag (section 5 of the design).
    InputTimeLimits inputLimits(ClientId client) const;
    // A game channel's own rate limit for every player (events per second, 0: none; burst: how many at once).
    void setInputRate(uint16_t channel, float perSecond, float burst);
    // Refuses an input of this tick (a validator of the game said no): ThisTick, ranges and judges no longer see it.
    bool rejectInput(ClientId client, uint32_t seq);

    // --- telemetry (docs/design/realtime-interactions.md, stage 8): what the server measured of each player
    struct PlayerTelemetry {
        ClientId client = kNoClient;
        float rttMs = 0.0f, rttJitterMs = 0.0f, lossPercent = 0.0f;  // the transport's
        float inputLagMs = 0.0f, inputJitterMs = 0.0f;               // how late its inputs arrive
        uint64_t inputs = 0, duplicates = 0, gaps = 0, lostInputs = 0;
        uint64_t clamped = 0;       // input times moved into the plausible range (too old / from the future)
        uint64_t rateLimited = 0;   // over a channel's rate
        uint64_t rejected = 0;      // refused by the game's validators
        uint64_t offsetsLimited = 0;  // reported view delays bigger than its lag allows (cut down)
        double clockRate = 1.0;     // its clock against the server's (last window)
        uint32_t fastClockWindows = 0;
        bool fastClock = false;     // suspected: two windows in a row more than 3 % fast
        float maxAheadMs = 0.0f;    // the furthest its inputs claimed to be ahead of the server
        uint64_t judged = 0, judgedAtLimit = 0;  // interactions it judged; resolved at the limit without its inputs
        uint64_t commandsHeld = 0;  // ticks its movement commands waited for its inputs (ServerSettings::commandsWaitForInputs)
        uint64_t drivenSteps = 0;   // its movement steps a MoveDrive moved (root motion of actions)
        uint32_t snapshotBudget = 0;    // bytes a tick it gets now (0: no limit)
        float snapshotLossPercent = 0.0f;  // snapshots' packets that were lost lately (adaptive budget only)
        uint32_t entities = 0;          // entities it knows...
        uint32_t simplified = 0;        // ...of them far members of crowds, sent simplified
        uint32_t crowdInterval = 0;     // ticks between two places of a simplified one (0: none)
        uint32_t spawnsWaiting = 0;     // entities in view it does not have yet (ServerSettings::spawns)
    };
    bool telemetry(ClientId client, PlayerTelemetry& out) const;
    void forEachTelemetry(const std::function<void(const PlayerTelemetry&)>& f) const;
    // Every player and the aggregates of the instance (means, 95th percentiles, sums, suspects) as JSON.
    nlohmann::json telemetryJson() const;
    // Packages that judge interactions count them per judge here (telemetry).
    void countJudged(ClientId client, bool atLimit);

    // --- predicted game code (me/netcode/PredictedState.h)
    // The steps to run in this tick, in order (per entity, ascending): every step of a player's predicted entity
    // whose inputs are all here (or waited for too long). The runner (C# [PredictedStep], C++ tests) runs each one and
    // calls predictionStepDone; the owner gets the state after it with the next replication.
    void predictionSteps(std::vector<PredictionStep>& out);
    void predictionStepDone(const PredictionStep& step);
    const PredictedComponents& predictedComponents() const { return predicted_; }
    // A component the owner computes itself (not replicated to it after the spawn).
    bool predictedFor(ClientId client, EntityId e, ComponentId c) const;

    // --- high-fidelity groups, history and view tiers (me/netcode/NetGroups.h, StateHistory.h)
    // Null while no entity has NetFidelity (nothing is grouped, recorded or sent).
    const NetGroups* groups() const { return groups_.get(); }
    uint32_t groupOf(EntityId e) const { return groups_ ? groups_->groupOf(e) : 0; }
    // a and b belong to one group for `seconds` (a target lock, an interaction waiting to be judged).
    void hintGroup(EntityId a, EntityId b, float seconds);
    const StateHistory& history() const { return history_; }
    StateHistory& history() { return history_; }
    // How a player sees a group (the server decides; ViewTier::None: it does not see it).
    ViewTier viewTier(ClientId client, uint32_t group) const;
    // The delay the player showed the group with at its network time `clientTime` (what it reported in its input
    // stream, clamped to what its tier allows; before any report: the server's estimate).
    NetTime viewOffset(ClientId client, uint32_t group, NetTime clientTime) const;
    // When the player saw a moment of the group: the first time j of its clock with j - D(j) >= `moment`.
    NetTime judgeTime(ClientId client, uint32_t group, NetTime moment) const;
    // The range of delays a player's tier allows (security: a bigger report is clamped).
    NetTime maxViewOffset(ClientId client, ViewTier tier) const;
    // The owner's time of a player's last movement command the server processed (kNoNetTime: none).
    NetTime commandTime(ClientId client) const;
    // Lag compensation: what a hitscan shot hit as the shooter saw the world. Every entity with history (its HistoryShape)
    // is rewound to the time the shooter showed it at: a group member by the delay the shooter reported for its group, any
    // other one by the shot's viewTime, both clamped to what the shooter's measured lag allows and to
    // ServerSettings::lagCompensation.maxRewindMs. The physics world (now) stops the shot; bodies of entities with history
    // are passed through (their past capsule counts instead). False: nothing within maxDistance.
    bool raycastPast(const PastRay& ray, PastHit& out) const;
    // The time a shooter's view is rewound to for an entity (see raycastPast).
    NetTime pastTimeFor(const PastRay& ray, EntityId target) const;

    // --- packages' own messages (Msg::Extension): a record of a package (id: fnv1a32 of its id), queued with the
    // player's RPCs (after the replication of this tick: an entity spawned in it is known when the record arrives).
    void sendExtension(ClientId client, uint32_t extension, std::span<const uint8_t> data, bool reliable = true);
    // To every player that knows the entity (sees it).
    void sendExtensionNearby(EntityId entity, uint32_t extension, std::span<const uint8_t> data, bool reliable = true);
    using ExtensionHandler = std::function<void(ClientId from, BitReader& data)>;
    void setExtensionHandler(uint32_t extension, ExtensionHandler handler);
    void handleExtension(ClientId client, BitReader& r);  // ServerHost: a record from a player
    void handleRpc(ClientId from, RpcId id, std::span<const uint8_t> payload);

    // --- gameplay API
    void setViewer(ClientId client, EntityId entity);  // the entity whose position drives AOI
    EntityId viewerOf(ClientId client) const;
    void sendRpc(ClientId client, RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    // To every player that currently sees `center` (including its owner).
    void sendRpcNearby(EntityId center, RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    void broadcastRpc(RpcId id, std::span<const uint8_t> payload, bool reliable = true);  // every player in this instance
    // To every player whose viewer is within `radius` meters of `position` (on the ground plane, like the
    // interest management; radius <= 0: the instance's interest radius). Players without a viewer get it too:
    // they see everything. For things that happen at a place and are no entity: a sound, an effect.
    void sendRpcAround(Vec3 position, float radius, RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    void kick(ClientId client, std::string_view reason) { host_.kick(client, reason); }
    IInstanceHost& host() { return host_; }  // the process: moving players, other instances
    std::vector<ClientId> clients() const;  // the players in this instance, sorted
    bool knows(ClientId client, EntityId entity) const;  // is the entity replicated to that player?
    // Which parts of the world are simulated (sleeping cells, level of detail).
    const SimulationCells& simulation() const { return simulation_; }
    // Interest management index (replicated entities with a position).
    const InterestGrid& interest() const { return grid_; }

    // Fields that both sides compute the same way (package me.animation: a clip drives them from a tick both
    // know) are not sent while they are driven: `mask` = the component's field bits (0 = none, sent again). When
    // a mask is cleared, the fields differ from what the players last got, so their final values go out once.
    // A new player (spawn) still gets the whole component.
    void setDrivenFields(EntityId entity, ComponentId component, uint64_t mask);
    uint64_t drivenFields(EntityId entity, ComponentId component) const;
    size_t drivenCount() const { return driven_.size(); }

    struct Stats {
        uint64_t reliableBytes = 0;
        uint64_t unreliableBytes = 0;
        uint64_t snapshotsSent = 0;
        uint64_t snapshotsTruncated = 0;  // budget ran out; the rest goes next tick
        uint64_t deltaFields = 0;         // numeric fields sent as differences (crowd delta compression)
        uint64_t updatesDeferred = 0;     // entity updates held back by the distance-based send interval
        uint64_t crowdSheets = 0;         // sheets of far crowd members sent...
        uint64_t crowdPoses = 0;          // ...and the places in them
        uint64_t crowdBytes = 0;          // ...and their size (part of unreliableBytes)
        uint64_t spawns = 0;              // entities spawned at players
        uint64_t spawnsDeferred = 0;      // ...and how often one had to wait for the next tick
        float tickMs = 0.0f;         // how long the last tick took
        float tickMsAverage = 0.0f;  // smoothed over about a second
        // high-fidelity groups (0 without NetFidelity entities)
        uint32_t groups = 0;
        uint32_t groupMembers = 0;
        uint32_t historyEntities = 0;
        float groupsMs = 0.0f;   // building the groups, last tick
        float historyMs = 0.0f;  // recording the history, last tick
    };
    const Stats& stats() const { return stats_; }

private:
    struct CompShadow {
        std::vector<uint8_t> acked;         // unreliable fields: what the client confirmed
        Tick ackedTick = 0;
        // reliable fields: what we already sent (delivery is guaranteed); unreliable ones: the value sent last
        std::vector<uint8_t> reliableSent;
        std::vector<Tick> fieldTicks;       // per field: the snapshot tick whose value `acked` holds (0: none; delta baselines)
        std::vector<Tick> sentSince;        // per field: the first snapshot with the value sent last, 0 once it is confirmed
    };
    struct EntityView {
        Tick spawnTick = 0;
        bool isOwner = false;
        uint32_t starvation = 0;  // ticks with pending changes that did not fit into the budget
        Tick lastSent = 0;        // the last snapshot it was in (distance-based send interval)
        Tick quiet = 0;           // the last tick that found nothing to send, with everything confirmed (see noteChanges)
        std::unordered_map<ComponentId, CompShadow> comps;
        // a far member of a crowd (CrowdMember): this client has only its look, and its place from sheets
        bool simplified = false;
        bool crowdHas = false;           // crowdAcked is valid
        proto::CrowdPose crowdAcked;     // the place the client confirmed...
        proto::CrowdPose crowdLast;      // ...and the last one sent
        Tick crowdAckedTick = 0, crowdSent = 0;
        Tick simplifiedSince = 0;        // when it went from full to simplified (0: it came into view that way)
    };
    struct SentEntry {
        EntityId entity;
        ComponentId component;
        uint64_t mask;
        std::vector<uint8_t> values;  // full component bytes at send time; only `mask` fields matter
    };
    struct SentSnapshot {
        Tick tick = 0;
        bool acked = false;
        std::vector<SentEntry> entries;
        std::vector<proto::CrowdEntry> crowd;
    };

    struct ServerPredicted {
        EntityId entity = kInvalidEntity;
        int64_t lastStep = -1;  // the last step run
        bool ackDue = false;    // the owner gets the state after it
    };
    // Movement commands of a player waiting on the server at most, and how many it can have saved up (late ones catch up).
    static constexpr size_t kMaxQueuedCommands = 32;
    static constexpr double kCommandRateSlack = 1.05;  // clocks differ a little: this much faster than real time is fine

    // A player in this instance and what it was sent.
    struct Member {
        ClientId id = kNoClient;
        EntityId viewer = kInvalidEntity;
        std::unordered_map<EntityId, EntityView> known;
        std::vector<SentSnapshot> history;  // a ring by tick: the last second (an acknowledgement takes a round trip)
        AdaptiveBudget budget;
        SpawnPacer spawnPacer;
        std::unordered_map<EntityId, Tick> waiting;  // in view, not spawned yet: since when
        uint32_t crowdInterval = 0;  // ticks between two places of a simplified entity now (0: not set yet)
        uint32_t crowdCalm = 0;      // ticks in a row in which every sheet that was due fit
        uint32_t simplifiedCount = 0;
        // loading screens: what this player was told of the holds that are for them
        struct ToldHold {
            uint64_t hold = 0;
            float progress = -1.0f;
            uint32_t text = 0;       // LoadingHold::textVersion
            bool covered = false;    // their screen covers the picture
        };
        std::vector<ToldHold> loadingHolds;
        bool firstView = false;      // told that everything around them was sent
        bool loading = true;         // they do not see the game (until their client says so, or loadingTimeout)
        bool loadedOnce = false;     // PlayerLoaded was emitted
        double joinedAt = 0.0;       // s, wallClock()
        Tick loadingTick = 0;        // a snapshot of this tick or a later one has to be confirmed (0: none)
        BitWriter reliableRpcs;    // queued during gameplay, flushed after replication
        BitWriter unreliableRpcs;
        // movement commands for the player's character (its viewer entity)
        std::deque<proto::MoveCommand> commands;
        uint32_t lastQueuedCommand = 0;
        uint32_t lastProcessedCommand = 0;
        double commandAllowance = kMaxQueuedCommands;  // steps it may still take now (earned in real time)
        // the input stream (created by the first packet: a game that does not use it pays nothing)
        std::unique_ptr<InputBuffer> inputs;
        std::vector<InputEvent> newInputs;  // completed in this tick's receive
        bool inputAckDue = false;
        InputLag lag;
        std::vector<ServerPredicted> predicted;  // its entities computed by predicted game code
        NetTime lastCommandTime = kNoNetTime;     // the owner's time of the last movement command processed
        DriveMemo driveMemo;                      // what its last step passed on (MoveDrive.h; sent with CharacterAck)
        EntityId driveEntity = kInvalidEntity;    // the character driveMemo belongs to
        uint64_t commandsHeld = 0, drivenSteps = 0;
        // high-fidelity groups: what it was told, and the delays it reported (time order)
        std::vector<ClientGroup> sentGroups;
        struct ReportedOffset {
            NetTime time;
            uint32_t group;
            NetTime delay;
        };
        std::vector<ReportedOffset> viewOffsets;
        uint64_t offsetsLimited = 0, judged = 0, judgedAtLimit = 0;
    };
    struct ChannelRate {
        uint16_t channel;
        float perSecond, burst;
    };
    std::vector<ChannelRate> channelRates_;

    // Loading screens. ended: s since endLoading (< 0: it goes on).
    struct LoadingHold {
        uint64_t id = 0;
        ClientId client = kNoClient;  // kNoClient: everybody
        std::string text;
        uint32_t textVersion = 0;
        float progress = -1.0f;
        double since = 0.0;           // wallClock()
        double endedAt = -1.0;
    };
    std::vector<LoadingHold> loadingHolds_;
    uint64_t nextLoadingHold_ = 1;
    int32_t playerLoadedEvent_ = -1;
    LoadingHold* loadingHold(uint64_t id);
    static double wallClock();  // s: also a paused server's players answer
    void writeLoading(Member& m, BitWriter& reliable, bool ticking);
    void updateLoading();  // once per tick or idle turn: who counts as playing, holds nobody waits for
    void playerLoaded(Member& m);

    void moveCharacters();
    void updateSimulation();
    // Interest management index: kept up to date from the world's structural changes, Relevance
    // radii and positions (replicated entities only).
    void syncInterest();
    void reclassify(EntityId e);
    // Which entities have a replicated value that changed since the last tick: once for all players, so that what rests
    // costs each of them nothing.
    void noteChanges();
    EntityId controlledCharacter(const Member& m);
    void applyAck(Member& m, Tick tick);
    void replicate();
    void writePredictionAcks(Member& m, BitWriter& w);
    void updateGroups();                   // the groups after this tick, and the history of their members
    void writeGroups(Member& m, BitWriter& reliable);  // the groups this player sees, when they changed
    void readViewOffsets(Member& m);       // the delays it reported (input stream)
    std::unordered_map<uint32_t, ExtensionHandler> extensionHandlers_;
    std::unique_ptr<NetGroups> groups_;
    StateHistory history_;
    std::unordered_map<EntityId, Tick> historyUntil_;  // recording until this tick (members, and a while after)
    ComponentId fidelityId_ = kInvalidComponent;
    ComponentId historyShapeId_ = kInvalidComponent;
    PredictedComponents predicted_;
    std::vector<uint8_t> predictionScratch_;
    double simulationTime_ = 0.0;
    double commandClock_ = 0.0;  // seconds up to which players earned movement commands (0: not started)
    bool restored_ = false;
    const nlohmann::json* restoredWorld_ = nullptr;
    bool started_ = true;  // (false only between the steps of start())
    double startBudget_ = 0.0;
    void writeSpawn(BitWriter& w, Member& m, EntityId e, bool simplified);
    // Entities in view the player does not have yet (ServerSettings::spawns): as many as go in this tick.
    struct Arrival {
        EntityId entity;
        float distSq;
        bool simplified;
    };
    void spawnArrivals(Member& m, const std::vector<Arrival>& arrivals, const std::unordered_map<EntityId, float>& relevant, BitWriter& w);
    bool simplifiedFor(const Member& m, EntityId e, float distSq, bool now) const;  // CrowdMember, far enough
    // The simplified entities whose place is due, in sheets: the ones waiting longest first, then the closest.
    struct CrowdDue {
        EntityId entity;
        EntityView* view;
        proto::CrowdPose pose;
        float distSq;
    };
    struct CrowdSheet {
        std::vector<proto::CrowdEntry> members;
        std::vector<EntityView*> views;
        BitWriter bits;
        Tick waited = 0;
        float distSq = 0.0f;
    };
    void crowdDue(const Member& m, EntityId e, EntityView& view, float distSq, std::vector<CrowdDue>& due) const;
    std::vector<CrowdSheet> makeCrowdSheets(std::vector<CrowdDue>& due) const;
    uint32_t budgetOf(Member& m, size_t reliableBytes);
    void writeComponentFull(BitWriter& w, const ComponentDesc& desc, const uint8_t* data, bool isOwner);
    void queueRpc(Member& m, RpcId id, std::span<const uint8_t> payload, bool reliable);
    Member* member(ClientId id);
    void newMember(ClientId client);
    uint32_t sendInterval(EntityId e, float distSq) const;  // ServerSettings::crowd
    uint64_t replicatedMask(const ComponentDesc& desc, bool isOwner) const;

    IInstanceHost& host_;
    MapInstanceId id_;
    std::string map_;
    std::string logName_;  // name()
    const char* profileName_ = "Map instance";
    const ComponentRegistry& components_;
    ServerSettings settings_;
    World world_;
    std::unique_ptr<PhysicsWorld> physics_;
    MoveDriveProvider driveProvider_;
    std::unordered_map<EntityId, DriveMemo> npcDrive_;  // NPCs a drive moved (their memo)
    SystemSchedule systems_;  // by phase, then in the order added (me/runtime/HostSystem.h)
    std::unique_ptr<IServerListener> listener_;
    InterestGrid grid_;
    SimulationCells simulation_;
    int32_t cellWokeEvent_ = -1;
    int32_t playerEnteredEvent_ = -1, playerLeftEvent_ = -1;
    // What interest management knows about a replicated entity.
    enum class Placement : uint8_t { Grid, Wide, Global };  // Wide: Relevance radius above the view distance
    struct Tracked {
        Placement placement = Placement::Grid;
        ClientId owner = kNoClient;
        float radius = 0.0f;  // Relevance (0 = view distance)
    };
    std::unordered_map<EntityId, Tracked> tracked_;
    std::unordered_set<EntityId> globals_;  // replicated without a Transform, AlwaysRelevant, global components
    std::unordered_set<EntityId> wide_;
    // Colliders that belong to another entity's body (Collider.body): a client that sees the body gets them too, whatever
    // their own place says. Those without a Transform would be global otherwise.
    struct BodyPart {
        EntityId entity, body;
    };
    std::vector<BodyPart> bodyParts_;
    std::unordered_set<EntityId> placelessParts_;
    std::unordered_map<ClientId, std::unordered_set<EntityId>> owned_;
    std::vector<Vec3> viewerPositions_;
    ComponentId transformId_ = kInvalidComponent;
    ComponentId serverOnlyId_ = kInvalidComponent;
    ComponentId staticId_ = kInvalidComponent;
    ComponentId relevanceId_ = kInvalidComponent;
    ComponentId alwaysRelevantId_ = kInvalidComponent;
    std::vector<float> priorities_;  // by component id: ComponentDesc::netPriority or ServerSettings::crowd.priorities
    std::vector<std::vector<uint32_t>> entityFields_;  // by component id: offsets of its replicated kFieldEntity fields
    std::vector<uint8_t> look_;      // by component id: kept by a simplified entity (crowdLook, crowd.lookComponents)
    ComponentId crowdMemberId_ = kInvalidComponent;
    std::vector<ComponentId> globalComponents_;  // ComponentDesc::alwaysRelevant (lights of the whole world, ...)
    ComponentId characterId_ = kInvalidComponent;

    Tick tick_ = 0;
    // setDrivenFields: (entity << 16 | component) -> field bits not sent
    std::unordered_map<uint64_t, uint64_t> driven_;
    std::unordered_map<ClientId, Member> members_;
    Stats stats_;
    // noteChanges: by component id, the values its entities had when they last changed (in the order of the world's storage),
    // and the tick in which something of an entity changed last.
    struct Seen {
        std::vector<EntityId> entities;
        std::vector<uint8_t> data;
    };
    std::vector<Seen> seen_;
    detail::SparsePages<Tick, Tick{0}> changedAt_;
};

}  // namespace me
