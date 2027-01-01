#pragma once
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <deque>
#include <vector>

#include "me/core/Input.h"
#include "me/maps/MapScenes.h"
#include "me/net/BitStream.h"
#include "me/net/Transport.h"
#include "me/netcode/GroupViews.h"
#include "me/netcode/InputStream.h"
#include "me/netcode/MoveDrive.h"
#include "me/netcode/NetTime.h"
#include "me/netcode/PredictedState.h"
#include "me/physics/PhysicsWorld.h"
#include "me/runtime/LoadingScreen.h"
#include "me/runtime/WorldHost.h"
#include "me/replication/Auth.h"
#include "me/replication/HostSystem.h"
#include "me/replication/Protocol.h"
#include "me/replication/RpcRegistry.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {

class CellStreamer;
class MapRegistry;

// The client went to another map instance (the event of the client's world; C#: MultiEngine.MapChanged).
struct MapChanged {
    char map[64] = {};      // the map's name
    uint32_t instance = 0;
};
inline constexpr const char* kMapChangedName = "MultiEngine.MapChanged";

// The loading screen came up, or goes (its picture starts to fade out): events of the client's world (C#:
// MultiEngine.LoadingScreenShown, LoadingScreenHidden).
struct LoadingScreenChanged {
    char map[64] = {};  // the map being loaded, "" without a change of map
};
inline constexpr const char* kLoadingScreenShownName = "MultiEngine.LoadingScreenShown";
inline constexpr const char* kLoadingScreenHiddenName = "MultiEngine.LoadingScreenHidden";

struct ClientSettings {
    float interpolationDelay = 0.1f;  // seconds behind the newest server state (~2 ticks at 20 Hz)
    float pendingTimeout = 5.0f;      // drop early data for entities whose spawn never arrived
    bool predictCharacter = true;     // predict the own CharacterController (off = wait for the server)
    float correctionThreshold = 0.02f;  // m: server/prediction difference that triggers a correction
    float correctionSmoothing = 12.0f;  // 1/s: how fast a corrected position is blended in visually
    float snapDistance = 3.0f;          // m: bigger corrections (teleports) are not blended
    // Network time and the input stream (docs/design/realtime-interactions.md) from the start; packages and game
    // code that need them turn them on anyway (ClientHost::enableRealtime). Off: nothing extra is sent.
    bool realtime = false;
    float inputSendRate = 120.0f;       // input stream packets per second at most (one per frame below that)
};

class IClientListener {
public:
    virtual ~IClientListener() = default;
    virtual void onConnected(ClientId /*self*/) {}
    virtual void onDisconnected(std::string_view /*reason*/) {}
    virtual void onEntitySpawned(EntityId) {}
    virtual void onEntityDespawned(EntityId) {}  // called before the entity is removed
    virtual void onComponentChanged(EntityId, ComponentId, uint64_t /*fieldMask*/) {}
    virtual void onComponentRemoved(EntityId, ComponentId) {}
    virtual void onRpc(RpcId, std::span<const uint8_t> /*payload*/) {}
    // The server moved this client to another map instance: everything replicated from the old one
    // is gone (onEntityDespawned was called for it), the map's own entities are loaded.
    virtual void onMapChanged(const std::string& /*map*/, uint32_t /*instance*/) {}
    virtual void onTick(float /*dt*/) {}
};

// Client side of replication: applies server state to a local World mirror, acknowledges
// snapshots, keeps a short Transform history for smooth interpolation, and sends RPCs.
//
// Prediction: the client's own character (the entity it owns that has a CharacterController)
// is not interpolated. Movement intent (setMoveIntent) is turned into commands at a fixed rate
// (kCommandRate), simulated immediately with the same physics code the server uses, and sent.
// The server answers with the character's state after the last command it processed; if that
// differs from what was predicted for that command, the client goes back to the server state
// and replays the commands the server has not seen yet. The visible jump is blended out.
//
// Authentication (me/replication/Auth.h): a client made with a transport factory starts offline.
// Every frame it asks its credential source (setCredentialSource) for a credential; meanwhile the
// game's code runs without a server (a login screen). Once there is one (or the source says there
// is no authentication), it connects and sends Hello with it:
//
//   Offline --credential--> Connecting --transport up--> Authenticating --Welcome--> Connected
//                                                                       --Reject---> Closed
class ClientHost : public WorldHost {
public:
    // Connects at once (the transport is already connecting); the credential is asked for when the
    // connection is up.
    ClientHost(std::unique_ptr<ITransport> transport, const ComponentRegistry& components, const RpcRegistry& rpcs,
               ClientSettings settings = {});
    // Starts offline and connects (transport = factory()) once its credential source has a credential.
    // A factory that returns null has failed: the client closes with that error.
    using TransportFactory = std::function<std::unique_ptr<ITransport>(std::string* error)>;
    ClientHost(TransportFactory connect, const ComponentRegistry& components, const RpcRegistry& rpcs, ClientSettings settings = {});
    ~ClientHost();

    void setListener(std::unique_ptr<IClientListener> listener);
    // Where the credential for the Hello comes from. Without one the client connects at once and
    // sends no credential (a server without an authenticator takes it).
    void setCredentialSource(std::unique_ptr<ICredentialSource> source) { credentials_ = std::move(source); }
    // Replaces the settings (an offline client about to play locally: other interpolation delay).
    void setSettings(const ClientSettings& settings) { settings_ = settings; }
    const ClientSettings& settings() const { return settings_; }
    ICredentialSource* credentialSource() { return credentials_.get(); }
    void update(float dt);  // call every frame
    // Takes what arrived since update() and shows the newest state, without running game code or moving the
    // clock (a local game whose server ticks right after this client's commands, LocalServerLoop::AfterCommands:
    // the frame draws the state those commands made). Events it causes reach game code in the next update.
    void receive();

    enum class Phase : uint8_t { Offline, Connecting, Authenticating, Connected, Closed };
    Phase phase() const { return phase_; }
    bool connected() const { return connected_; }
    bool closed() const { return closed_; }
    ClientId id() const { return id_; }
    // Who the server says this client is (empty without authentication), after Welcome.
    const PlayerAccount& account() const { return account_; }
    // Why the server refused or kicked this client (Auth.h reject::k*; empty: the connection just ended).
    const std::string& rejectCode() const { return rejectCode_; }
    const std::string& closeReason() const { return closeReason_; }
    World& world() { return world_; }
    // ---- WorldHost (me/runtime/WorldHost.h): what packages that are not about networking use of a client
    World& hostWorld() override { return world_; }
    const World& hostWorld() const override { return world_; }
    bool hostIsServer() const override { return false; }
    double hostTime() const override { return renderTime(); }
    bool hostPaused() const override { return serverStill(); }
    bool hostTransform(EntityId e, Transform& out) const override;
    void hostDrivesTransform(EntityId e, bool drives) override { setTransformDriven(e, drives ? 3 : 0); }
    PhysicsWorld* hostPhysics() const override { return physics_.get(); }
    std::string_view hostMap() const override { return map_; }
    void hostPlayers(std::vector<Vec3>& out) const override;
    void addHostSystem(std::unique_ptr<HostSystem> system) override { systems_.add(std::move(system)); }
    const SystemSchedule& hostSystems() const override { return systems_; }
    bool owns(EntityId e) const { return id_ != kNoClient && world_.owner(e) == id_; }

    // ---- maps
    // Where the client part of a map comes from (its ClientOnly and Static entities): placed in the world when the client
    // goes there, destroyed when it leaves. While the player sees the loading screen the files are read in the background,
    // so its picture moves on. placed: called after that; a streaming map gives the client its cell streamer there
    // (setCellStreamer). Null: this client has no maps of its own.
    using MapPlaced = std::function<void(ClientHost& client, const std::string& map)>;
    void setMapScenes(MapScenes* scenes, MapPlaced placed = {}) {
        mapScenes_ = scenes;
        mapPlaced_ = std::move(placed);
    }
    // Whether everything `map` needs is on this computer, asked before a map is loaded; false starts getting it (a web game
    // downloads the packages of a map when it is first needed). The client stays where it is meanwhile and asks again
    // every frame; the server waits for it as for one that takes long to load. Null: always there.
    using MapGate = std::function<bool(const std::string& map)>;
    void setMapGate(MapGate gate) { mapGate_ = std::move(gate); }
    // The map the server sent this client to and whose files it is waiting for ("" none).
    const std::string& awaitedMap() const { return awaited_.map; }
    // Loads `map` before connecting (so its camera exists when game code starts). When the server
    // puts the client in that map, nothing is loaded again. Nothing happens while its files are not there (MapGate).
    // prepared: its client part, when it was read already.
    void preloadMap(const std::string& map, std::shared_ptr<const PreparedMap> prepared = nullptr);
    const std::string& map() const { return map_; }  // the map the server put this client in ("" before)
    // The maps this client knows (a game build's, the editor's play session): what packages need to find
    // a map's own files (its navigation mesh, ...). Set by the process; null when it knows none.
    void setMaps(const MapRegistry* maps) { maps_ = maps; }
    const MapRegistry* maps() const { return maps_; }
    uint32_t instanceId() const { return instance_; }
    uint32_t epoch() const { return epoch_; }  // map changes so far
    // Streaming maps (me/maps/CellStreamer.h): the cells around the camera, updated every frame before
    // game code. Replaced (its entities removed) when the client goes to another map.
    void setCellStreamer(std::unique_ptr<CellStreamer> streamer);
    CellStreamer* cellStreamer() { return streamer_.get(); }
    // Where the streamer centers: the active camera (the highest Camera priority), else the own character.
    Vec3 streamingCenter() const;

    // False from a map change (and while its files are awaited) until everything around the player in the new instance has
    // arrived (the server says so: LoadingOp::FirstView), or kFirstViewLimit has passed.
    bool mapReady() const { return awaited_.map.empty() && (mapReady_ || time_ - mapChangedAt_ > kFirstViewLimit); }
    static constexpr double kFirstViewLimit = 10.0;  // s
    // This person's loading screen (me/runtime/LoadingScreen.h). The session gives one that outlives this client; without
    // one the client has its own.
    void setLoadingScreen(LoadingScreen* screen);
    LoadingScreen& loadingScreen() { return *screen_; }
    const LoadingScreen& loadingScreen() const { return *screen_; }

    // The player sees only the loading screen of a change of map, everything around them is here, and no code waits for
    // anything: the server of a local game may stand still (LoadingScreenSettings::pauseLocalGame).
    friend bool waitsBehindLoadingScreen(const ClientHost& client);

    void sendRpc(RpcId id, std::span<const uint8_t> payload, bool reliable = true);
    // Asks the server to pause or resume (C#: Session.RequestPause); the server decides (a local game:
    // yes; a dedicated server: the game's code). serverPaused() says what it did.
    void requestPause(bool pause);
    // The server is paused (C#: ClientNet.ServerPaused): its world stands still, so does the interpolation
    // here and the prediction of the own character. Game code and drawing go on (menus).
    bool serverPaused() const { return serverPaused_; }
    // Its world stands still: paused, or held behind the loading screen of the player of a local game.
    bool serverStill() const { return serverPaused_ || serverHeld_; }
    float serverTimeScale() const { return serverTimeScale_; }  // Simulation.TimeScale of the server
    void disconnect();

    // Interpolated transform for rendering (renderTick() is in the past by interpolationDelay).
    // An attached entity (Attachment) is placed from its parent's interpolated transform (or the
    // parent's bone, when package me.animation poses it), so the two move as one.
    bool sampleTransform(EntityId e, Transform& out) const;
    // Parts of an entity's Transform this client computes itself at renderTick() (package me.animation: a clip
    // drives them and the server does not send them): bits 1 position, 2 rotation, 4 scale (0 = none).
    // sampleTransform() takes those parts from the component, the rest is interpolated as usual.
    void setTransformDriven(EntityId e, uint8_t parts);
    uint8_t transformDriven(EntityId e) const;
    // An entity a package simulates here ahead of the server (package me.physics: the vehicle this player drives) is
    // shown at `pose` from now on, whatever the server says, with everything attached to it; showFromServer ends that.
    void showEntityAt(EntityId e, const Transform& pose);
    void showFromServer(EntityId e) { shownPoses_.erase(e); }
    Tick latestServerTick() const { return latestTick_; }
    double renderTick() const { return renderTick_; }
    uint32_t tickRate() const { return tickRate_; }
    // The server's clock (seconds) at renderTick(): what simulations shared with the server (water
    // waves, ...) show, in step with the interpolated entities.
    double renderTime() const { return renderTick_ / static_cast<double>(tickRate_ ? tickRate_ : 1); }

    struct Stats {
        uint64_t snapshotsApplied = 0;
        uint64_t snapshotsDiscarded = 0;  // arrived after a newer one
        uint64_t snapshotsUnconfirmed = 0;  // applied, but a difference named a value this client did not have: not acknowledged
        uint64_t bytesReceived = 0;
    };
    const Stats& stats() const { return stats_; }

    // ---- network time and the input stream (docs/design/realtime-interactions.md)
    // Starts synchronizing the clock with the server and sending the input stream (idempotent). Packages that need
    // them call it when the client is created; game code when it first asks for the network time or records input.
    void enableRealtime();
    bool realtime() const { return realtime_; }
    // The estimate of the server's network time (the instance this client is in), updated once a frame after the
    // network was received. Before the clock is synchronized: the time of the newest tick heard about.
    NetTime netNow() const { return netNow_; }
    bool clockSynced() const { return clock_.synced(); }
    const ClockSync& clock() const { return clock_; }
    // The client's own clock in microseconds (what ClockSync converts).
    int64_t localMicros() const { return static_cast<int64_t>(time_ * 1e6); }
    // Records an input event at netNow() (enables the stream). False: more unconfirmed events than the buffer holds
    // (the oldest was dropped).
    bool recordInput(uint16_t channel, const void* data, uint8_t size);
    const ClientInputStream& inputStream() const { return inputStream_; }

    // The network time this client shows an entity at: entities this client owns now (netNow: what the player does with
    // them is predicted and shows at once), everything else behind, on the interpolation time (renderTime). Packages
    // that show things in step with an entity (actions, the clips they start) use it.
    NetTime viewTime(EntityId e) const;
    // The entity's transform as this client showed it at network time `time` (its own predicted entity: now).
    bool sampleTransformAt(EntityId e, NetTime time, Transform& out) const;
    // High-fidelity groups as this client shows them (me/netcode/GroupViews.h): one delay per group, its tier.
    const GroupViews& groupViews() const { return views_; }
    // Whether a window of an action is open in a group (package me.actions sets it): the group is not slowed down then.
    using GroupBusy = std::function<bool(uint32_t group, std::span<const EntityId> members)>;
    void setGroupBusy(GroupBusy busy) { groupBusy_ = std::move(busy); }
    // What drives the own character besides its commands (me/netcode/MoveDrive.h; package me.actions: root motion of
    // actions): asked for every predicted step and again for every step a correction replays.
    void setMoveDriveProvider(MoveDriveProvider provider) { driveProvider_ = std::move(provider); }
    // An elastic stop of an entity on this client's screen (hit-stop): it stands still for at least `minimum`, at most
    // `maximum`, until releaseHold(token) after the minimum, then catches up. Not the own entities (they show now).
    void holdEntity(EntityId e, NetTime minimum, NetTime maximum, uint64_t token);
    void releaseHold(uint64_t token) { views_.release(token); }
    // How old the newest state is when it arrives (us, smoothed) and how much that varies.
    double stateAge() const { return stateAge_; }
    double stateAgeDeviation() const { return stateAgeDev_; }

    // ---- packages' own messages (Msg::Extension; MapInstance::sendExtension)
    using ExtensionHandler = std::function<void(BitReader& data)>;
    void setExtensionHandler(uint32_t extension, ExtensionHandler handler) {
        if (handler) extensionHandlers_[extension] = std::move(handler);
        else extensionHandlers_.erase(extension);
    }
    void sendExtension(uint32_t extension, std::span<const uint8_t> data, bool reliable = true);

    // ---- predicted game code (me/netcode/PredictedState.h)
    // The steps to run this frame, in order: after a correction the steps since the server's state again (replay),
    // then the steps whose time has passed (final), then the step in progress with the inputs so far (provisional:
    // run again next frame). The runner (C# [PredictedStep], C++ tests) runs each and calls predictionStepDone.
    void predictionSteps(std::vector<PredictionStep>& out);
    void predictionStepDone(const PredictionStep& step);
    const PredictedComponents& predictedComponents() const { return predictedComponents_; }
    // The newest step of a predicted entity the server confirmed (-1: none).
    int64_t predictionConfirmed(EntityId e) const;
    // The blend of a correction still shown on a predicted entity (added to its Transform when drawn).
    bool predictionOffset(EntityId e, Vec3& out) const;
    // Predicted game code emits an event while running a step: true the first time (send it), false when an earlier
    // run of the step already did. Events of a step that its final run (or a run after a correction) no longer
    // emits are rejected; events of steps the server confirmed are confirmed (takePredictionEffects).
    bool predictionEvent(const PredictionKey& key);
    void takePredictionEffects(std::vector<PredictionKey>& rejected, std::vector<PredictionKey>& confirmed);

    // ---- prediction
    // Where the player wants to go (ground direction, length 0..1, world space) and whether to
    // jump. Call every frame (game code: from keys / gamepad); jump is kept until the next step.
    // facing (yaw, radians; null: face the walking direction) turns the character independently of where it walks
    // (strafing around a locked-on target); it travels with every command, so the server turns it the same way.
    void setMoveIntent(float x, float z, bool jump, const float* facing = nullptr);
    EntityId predictedEntity() const { return predicted_; }
    // Installed by the physics module; without it there is no prediction (null).
    PhysicsWorld* physics() { return physics_.get(); }
    void setPhysics(std::unique_ptr<PhysicsWorld> physics) { physics_ = std::move(physics); }
    // Native per-frame systems of packages (HostSystem.h): run every frame after the C# systems.
    void addSystem(std::unique_ptr<HostSystem> system) { systems_.add(std::move(system)); }
    template <class T>
    T* findSystem() const {
        return systems_.find<T>();
    }
    struct PredictionStats {
        uint64_t commandsSent = 0;
        uint64_t corrections = 0;   // times the server disagreed and we replayed
        float lastError = 0.0f;     // m, size of the last correction
        uint32_t unacknowledged = 0;  // commands the server has not confirmed yet (~ RTT * 60)
        float roundTripMs = 0.0f;     // command sent -> the server confirmed it (smoothed; 0 = not measured yet)
        uint64_t drivenSteps = 0;     // predicted steps a MoveDrive moved (root motion of actions; replays not counted)
        // predicted game code (steps)
        uint64_t stepsRun = 0;        // final steps run
        uint64_t stepsReplayed = 0;   // steps run again after a correction
        uint64_t stepsConfirmed = 0;  // confirmations equal to the prediction
        uint64_t stepCorrections = 0; // confirmations that differed
        uint64_t eventsRejected = 0;  // predicted events a final run no longer emitted
        uint64_t eventsConfirmed = 0;
    };
    const PredictionStats& predictionStats() const { return predictionStats_; }

    // Player input for this client (read by C# client systems, which also write cursorMode
    // into it). nullptr = no input (all zero). The InputState must outlive the host or be reset
    // to nullptr first. input() gives the state as it is now: the simulated mouse / keyboard are
    // written into it once a frame at the start of update(), before any system's preUpdate (the UI
    // masks what it takes there), so every later call this frame sees what the UI left.
    void setInput(InputState* input) { input_ = input; }
    InputState& input();

    // ---- simulated input (tests, the editor's play_input tool for AI assistants)
    // Holds an input action ("Player/Jump" or just "Jump") at a value - buttons x = 1, axes x,
    // Vector2 (x, y) - for `seconds` of this client's time (<= 0: until released), merged with the
    // devices and counted without focus. Every hold is seen by game code for at least one frame. At
    // most InputState::kSimulatedCount actions at once (the oldest is dropped). The same action
    // again replaces its value and time.
    void simulateAction(const std::string& action, float x, float y, double seconds);
    void releaseSimulated(const std::string& action = {});  // "" = every action
    struct SimulatedHold {
        std::string action;
        float x = 0, y = 0;
        double until = 0;   // client time; 0 = until released
        bool seen = false;  // game code read it at least once
    };
    const std::vector<SimulatedHold>& simulatedActions() const { return simulated_; }
    double clientTime() const { return time_; }  // seconds since the client started (SimulatedHold::until)

    // ---- the simulated mouse and keyboard (the editor's play_pointer and ui_interact, tests)
    // Steps run one per client frame, in order. The pointer is in pixels of the view from its top-left corner (the
    // units of InputState::mouseX). While the pointer / keyboard is simulated, InputState::simulatedDevices says so and
    // those fields hold only the simulated values (counted without focus); a held button or key stays down across
    // frames until its Up step; Release ends the simulation (everything held goes up).
    struct SimulatedStep {
        enum class Kind : uint8_t { Move, Button, Wheel, Key, Text, Wait, Release } kind = Kind::Wait;
        float x = 0, y = 0;  // Move: the position; Wheel: x = horizontal, y = vertical (+ up)
        int code = 0;        // Button: InputMouseButton; Key: SDL scancode
        bool down = false;
        std::string text;    // Text: UTF-8 (at most 63 bytes a frame: longer text is cut into steps)
    };
    void queueSimulated(SimulatedStep step);
    size_t simulatedStepsLeft() const { return simSteps_.size(); }
    bool simulatingDevices() const { return simPointer_ || simKeyboard_ || !simSteps_.empty(); }
    float simulatedPointerX() const { return simX_; }
    float simulatedPointerY() const { return simY_; }

private:
    std::vector<SimulatedHold> simulated_;
    void advanceSimulatedDevices();  // update(): the next step, this frame's edges
    std::deque<SimulatedStep> simSteps_;
    bool simPointer_ = false, simKeyboard_ = false;
    float simX_ = 0, simY_ = 0, simLastX_ = 0, simLastY_ = 0, simWheel_ = 0, simWheelX_ = 0;
    uint32_t simButtons_ = 0, simPressed_ = 0, simReleased_ = 0;
    std::vector<int> simKeys_, simKeysPressed_, simKeysReleased_;
    std::string simText_;
    void beginInputFrame();  // update(): clears the no-device state, writes the simulated actions and devices
    void writeSimulatedActions(InputState& state);
    void writeSimulatedDevices(InputState& state);
    InputState* input_ = nullptr;
    InputState noInput_{};  // what input() gives without input (cleared every frame)
    struct PendingComp {
        Tick tick = 0;
        uint64_t mask = 0;
        std::vector<uint8_t> bytes;
        double receivedAt = 0;
    };
    struct Sample {
        Tick tick;
        Transform transform;
    };
    static uint64_t key(EntityId e, ComponentId c) { return (uint64_t{e} << 16) | c; }

    void handleMessage(Channel ch, std::span<const uint8_t> data);
    bool takeCredential();  // asks the credential source; true: Hello can be sent (provider_, credential_ set)
    void sendHello();
    void close(std::string code, std::string reason);
    void runOffline(float dt);  // the game's code without a server (the login screen)
    bool readSpawn(BitReader& r);
    void changeMap(BitReader& r);
    void tryEnterMap();
    void enterMap();  // the rest of changeMap(), once the files of awaited_ are there
    bool readComponentInto(BitReader& r, EntityId e, Tick baseline, ComponentId* outId, uint64_t* outMask);
    bool applySnapshot(BitReader& r, bool withCrowd);
    bool applyCrowd(BitReader& r, Tick tick, bool apply);  // the far members of crowds in a CrowdSnapshot
    void applyPending(EntityId e, ComponentId c, Tick baseline);
    // interval: the entity's send interval (ServerSettings::crowd); a sample that far back is followed directly
    void recordTransform(EntityId e, Tick tick, uint32_t interval = 1);
    void forgetEntity(EntityId e);
    void flush();
    void receiveMessages();  // the transport's events and messages (update, receive)
    void readCharacterAck(BitReader& r);
    EntityId findOwnCharacter() const;
    void predict(float dt);
    void reconcile();
    void resetPrediction();  // a map change: nothing predicted so far applies
    void showPose(EntityId e, const Transform& pose);
    void showPredicted();  // own character's Transform = predicted pose (after snapshots overwrote it)

    std::unique_ptr<ITransport> transport_;
    const ComponentRegistry& components_;
    const RpcRegistry& rpcs_;
    ClientSettings settings_;
    World world_;
    std::unique_ptr<IClientListener> listener_;
    MapScenes* mapScenes_ = nullptr;
    MapPlaced mapPlaced_;
    std::shared_ptr<const PreparedMap> prepared_;  // the awaited map's entities, read behind the loading screen
    MapGate mapGate_;
    struct Awaited {  // the map change under way: ChangeMap came, its map is not loaded yet
        std::string map;
        uint32_t epoch = 0;
        uint32_t instance = 0;
    } awaited_;
    const MapRegistry* maps_ = nullptr;
    std::unique_ptr<CellStreamer> streamer_;
    Vec3 lastCenter_;
    int32_t mapChangedEvent_ = -1;
    std::string map_, loadedMap_;
    std::vector<EntityId> mapEntities_;  // the loaded map's own entities (local ids)
    uint32_t instance_ = 0;
    uint32_t epoch_ = 0;
    bool mapReady_ = false;
    double mapChangedAt_ = 0.0;
    ComponentId transformId_ = kInvalidComponent;
    ComponentId attachmentId_ = kInvalidComponent;
    bool sampleTransform(EntityId e, Transform& out, int depth) const;
    void applyDrivenTransform(EntityId e, Transform& out) const;

    TransportFactory connect_;
    std::unique_ptr<ICredentialSource> credentials_;
    Phase phase_ = Phase::Connecting;
    bool transportUp_ = false;     // the transport's Connected event came
    bool credentialReady_ = false;  // provider_ / credential_ hold what the Hello sends
    bool helloSent_ = false;
    std::string provider_;
    std::vector<uint8_t> credential_;
    PlayerAccount account_;
    std::string rejectCode_, closeReason_;
    bool connected_ = false;
    bool closed_ = false;
    ClientId id_ = kNoClient;
    uint32_t tickRate_ = 20;
    bool serverPaused_ = false, serverHeld_ = false;
    // ---- the loading screen
    std::unique_ptr<LoadingScreen> ownScreen_;
    LoadingScreen* screen_ = nullptr;
    void readLoading(BitReader& r);
    void updateLoading();
    struct ServerHold {
        uint64_t hold = 0;       // the screen's
        bool answered = false;   // the server knows that it covers the picture
        bool released = false;
        Tick until = 0;          // released: shown until the state of this tick is
        double releasedAt = 0.0;
    };
    std::map<uint64_t, ServerHold> serverHolds_;  // by the server's number
    int32_t screenShownEvent_ = -1, screenHiddenEvent_ = -1;
    bool screenWasUp_ = false;
    int8_t reportedLoading_ = -1;   // what the server knows: 1 loading, 0 playing, -1 nothing yet in this map
    bool readySent_ = false;        // the server takes nothing of this map in the message that says Ready
    float serverTimeScale_ = 1.0f;
    double time_ = 0.0;

    Tick latestTick_ = 0;      // newest server tick heard about (timing only)
    Tick ackNewest_ = 0;       // newest snapshot applied
    uint32_t ackBits_ = 0;     // which of the 32 ticks before ackNewest_ were applied
    bool ackDirty_ = false;
    double serverTickEstimate_ = 0.0;
    double renderTick_ = 0.0;

    std::unordered_map<uint64_t, Tick> baseline_;  // (entity, component) -> tick of spawn/add
    // (entity, component) -> the numeric values of the last snapshots: what the server's differences are added to
    std::unordered_map<uint64_t, proto::DeltaHistory> deltas_;
    // Entities the server sends less often than every tick (far away): shown that much further back, so there are
    // two samples to interpolate between. lag eases towards interval - 1 ticks.
    struct EntityRate {
        uint32_t interval = 1;
        float lag = 0.0f;
    };
    std::unordered_map<EntityId, EntityRate> rates_;
    void updateRates(float dt);
    std::unordered_map<uint64_t, PendingComp> pending_;
    std::unordered_map<EntityId, std::deque<Sample>> history_;
    std::unordered_map<EntityId, uint8_t> drivenTransform_;  // setTransformDriven
    std::unordered_map<EntityId, Transform> shownPoses_;  // showEntityAt
    std::vector<uint8_t> scratch_;

    BitWriter outReliable_;
    BitWriter outUnreliable_;
    Stats stats_;
    // performance statistics (me/core/Performance.h): the first client of the process reports them
    void reportPerformance();
    double lastSnapshotAt_ = -1;  // time_ when the newest state arrived
    struct PerfRate {
        double start = -1;
        uint64_t in = 0, out = 0;
        float inRate = 0, outRate = 0;
    } perfRate_;

    // ---- prediction
    struct PredictedStep {
        proto::MoveCommand command;
        CharacterState after;  // predicted state after this command
        double sentAt = 0.0;   // client time it was made (round trip)
        DriveMemo memo;        // the drive memo after it (MoveDrive.h)
    };
    struct CharacterAck {
        EntityId entity = kInvalidEntity;
        uint32_t command = 0;
        CharacterState state;
        NetTime time = 0;      // the command's time as the server used it (0: none)
        DriveMemo memo;        // the server's drive memo after it
        bool final = false;    // its game code had seen every input up to that time (MoveDriveQuery::confirmedFinal)
        bool pending = false;
    };
    // One predicted step: the command's window of time, what drives the character in it, the physics step.
    CharacterState predictStep(const CharacterController& params, const proto::MoveCommand& command, NetTime previousTime, DriveMemo& memo,
                               bool* driven = nullptr);
    std::unique_ptr<PhysicsWorld> physics_;
    SystemSchedule systems_;  // by phase, then in the order added (me/runtime/HostSystem.h)
    ComponentId characterId_ = kInvalidComponent;
    EntityId predicted_ = kInvalidEntity;
    std::deque<PredictedStep> steps_;  // not yet confirmed by the server
    uint32_t nextCommand_ = 1;
    uint32_t lastAckedCommand_ = 0;
    double commandAccumulator_ = 0.0;
    CharacterState previous_, current_;  // last two predicted steps (rendering blends between them)
    Vec3 renderOffset_;                  // visual remainder of a correction, fades out
    Transform predictedPose_;
    bool hasPredictedPose_ = false;
    float intentX_ = 0.0f, intentZ_ = 0.0f;
    bool jumpRequested_ = false;
    bool hasFacing_ = false;
    float facing_ = 0.0f;
    CharacterAck ack_;
    PredictionStats predictionStats_;
    MoveDriveProvider driveProvider_;
    NetTime lastStepTime_ = 0;            // the time of the newest predicted command
    DriveMemo driveMemo_;                 // the drive memo after it
    NetTime confirmedTime_ = kNoNetTime;  // the newest CharacterAck: its command's time and memo
    DriveMemo confirmedMemo_;
    bool confirmedFinal_ = false;

    // ---- network time and the input stream
    bool realtime_ = false;
    ClockSync clock_;
    NetTime netNow_ = 0;
    double nextTimeRequestAt_ = 0.0;
    float frameDt_ = 0.0f;  // the current frame's dt (the network is read once a frame)
    double lastStreamAt_ = -1.0;
    bool commandsSent_ = false;  // this frame sent movement commands: the input stream goes with them
    ClientInputStream inputStream_;
    void updateClock();      // after the network was received
    void writeRealtime();    // flush(): time requests and the input stream
    void resetRealtime();    // a map change: another instance, another clock

    // ---- predicted game code
    struct ClientPredicted {
        static constexpr int64_t kRing = 128;  // ~2 s of steps
        struct Record {
            int64_t index = -1;
            std::vector<uint8_t> state;
        };
        EntityId entity = kInvalidEntity;
        int64_t lastFinal = -1;  // the last step run with complete inputs
        int64_t confirmed = -1;
        std::vector<uint8_t> finalState;  // the state after lastFinal
        bool provisional = false;         // the step in progress was applied on top of finalState
        std::array<Record, kRing> ring;
        bool ackPending = false;
        int64_t ackStep = -1;
        std::vector<uint8_t> ackState;
        bool correctionPending = false;  // a replay is on its way to correctionStep: blend from correctionPre
        int64_t correctionStep = -1;
        WorldPosition correctionPre;
        Vec3 offset;  // the visible remainder of corrections
        bool seen = false;
    };
    std::unordered_map<uint32_t, ExtensionHandler> extensionHandlers_;
    // ---- high-fidelity groups
    GroupViews views_;
    GroupBusy groupBusy_;
    double stateAge_ = 0.0, stateAgeDev_ = 0.0;
    bool stateAgeKnown_ = false;
    NetTime classicDelay() const;  // the delay of entities outside groups (the interpolation time)
    double viewTick(EntityId e) const;  // the tick this client shows an entity at
    void readGroups(BitReader& r);
    void updateViews(float dt);

    PredictedComponents predictedComponents_;
    std::vector<ClientPredicted> predictedEntities_;
    struct PredictedEvent {
        PredictionKey key;
        bool seen = false;  // emitted by the current run of its step
    };
    std::vector<PredictedEvent> predictedEvents_;
    std::vector<PredictionKey> rejectedEvents_, confirmedEvents_;
    std::vector<uint8_t> predictionScratch_;
    void readPredictionAck(BitReader& r);
    void notePredictionJump(ClientPredicted& p, std::span<const uint8_t> before, std::span<const uint8_t> after);
    void addPredictionOffset(ClientPredicted& p, Vec3 jump);
    void decayPredictionOffsets(float dt);

    // ---- the server's clock, held back when it ran ahead of the ticks that come (last: no other member moves)
    struct ClockPace {
        Tick seen = 0;         // the newest tick counted
        int ticks = 0;         // what came in the running second
        double time = 0.0;
        double lead = 1e9;     // ticks: how far ahead the clock was at the tick that came best
        double beyond = -1e9;  // ticks: the farthest the interpolation looked past the newest tick
        double excess = 0.0;   // ticks still to lose
    };
    ClockPace clockPace_;
    void noteServerTick();
    void holdServerClock(float dt);
};

}  // namespace me
