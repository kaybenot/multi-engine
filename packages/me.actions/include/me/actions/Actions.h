#pragma once
// Package me.actions at run time: the ActionState component, the library of compiled actions, the systems of map
// instances and clients, and the queries game code (C#: MultiEngine.Actions) and other packages (me.interactions)
// use. See ActionAsset.h for the data and docs/design/realtime-interactions.md for the design.
//
// An action is replicated as a reliable change of ActionState (what started, when, with which seed and parameters;
// when it was interrupted): nothing is sent while it runs. Every machine evaluates it from its start time. The
// owner's client starts it at once (predicted) at the time of the input that started it; the server's game code
// starts it from that input (Actions.Start(e, a, at: input.Time)), so the times agree and the prediction is confirmed.
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/actions/ActionAsset.h"
#include "me/netcode/MoveDrive.h"
#include "me/netcode/NetTime.h"
#include "me/replication/HostSystem.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {
class MapInstance;
class ClientHost;
struct ProjectSettings;
}  // namespace me

namespace me::actions {

// Project Settings > Actions (ProjectSettings/Actions.json): the project's tags (C#: ActionTags.*, by index).
struct ActionsSettings {
    static constexpr const char* kSection = "Actions";
    std::vector<std::string> tags;
    float maxBackdateMs = 250.0f;  // how far back the server lets an action start (to the time of its input)

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// The action an entity runs (replicated, reliable: it changes only when an action starts or is interrupted).
struct ActionState {
    uint64_t action = 0;    // AssetId of the .action; 0: none
    int64_t start = 0;      // network time it started
    int64_t end = 0;        // network time it ends (start + length, or when it was interrupted)
    WorldPosition origin;   // the entity's position at the start (volumes and root motion are relative to it)
    float yaw = 0.0f;       // its rotation around +Y at the start (radians)
    uint32_t seed = 0;
    uint32_t param = 0;     // game data
    uint32_t aim = 0;       // the start's aim (packAim: pitch, yaw) for an action with "aim"; 0: none
    uint16_t sequence = 0;  // every start
    uint8_t interrupted = 0;  // 0: runs to its end; else the game's reason (end = when)
    uint8_t flags = 0;
};
inline constexpr const char* kActionStateName = "MultiEngine.ActionState";

// A gameplay or cosmetic event of an action, as the action's time passes it (C#: MultiEngine.ActionEvent).
// Servers emit the events marked server; clients emit every event, on the time axis they show the entity on.
struct ActionEvent {
    uint32_t entity = 0;
    uint64_t action = 0;
    uint32_t nameHash = 0;
    char name[64] = {};
    int64_t time = 0;       // network time of the event (start + its phase)
    uint32_t seed = 0;
    uint32_t param = 0;
    uint8_t server = 0;
    uint8_t predicted = 0;  // the owner's client, before the server confirmed the start
};
inline constexpr const char* kActionEventName = "MultiEngine.ActionEvent";

void registerActionComponents(ComponentRegistry& registry);

// One run of an action on an entity (the timeline the history keeps: start, end, interruption).
struct ActionRecord {
    uint64_t action = 0;
    NetTime start = 0;
    NetTime end = 0;
    uint32_t seed = 0;
    uint32_t param = 0;
    uint32_t aim = 0;
    uint16_t sequence = 0;
    uint8_t interrupted = 0;
    WorldPosition origin;
    float yaw = 0.0f;
    std::shared_ptr<const ActionDef> def;  // the definition (queries need no lookup)
};

// The last runs of every entity that ran an action (8 per entity): what an entity did at a moment in the past.
class ActionTimeline {
public:
    static constexpr int kPerEntity = 8;
    void record(EntityId e, const ActionState& s);
    // The run active at `time` (start <= time < end), or null.
    const ActionRecord* at(EntityId e, NetTime time) const;
    // The newest run that started at or before `time` (also when it already ended), or null.
    const ActionRecord* startedBy(EntityId e, NetTime time) const;
    void forget(EntityId e) { entities_.erase(e); }
    // A run that did not happen (a predicted start the server rejected).
    void erase(EntityId e, NetTime start, uint64_t action);
    void clear() { entities_.clear(); }
    size_t size() const { return entities_.size(); }

private:
    struct Ring {
        std::array<ActionRecord, kPerEntity> runs{};
        uint32_t count = 0;  // total recorded (the newest is at (count - 1) % kPerEntity)
    };
    std::unordered_map<EntityId, Ring> entities_;
};

// The compiled actions of the project, by asset id (Library/Imported/<id>.action; in tests: added directly).
// Shared by every world of the process; thread-safe. The definitions are assets of the AssetManager
// (me/assets/AssetManager.h): read at first use, read again when the file changes.
class ActionLibrary {
public:
    static ActionLibrary& instance();
    std::shared_ptr<const ActionDef> get(uint64_t asset);
    // Looks for changed files (AssetManager::pollChanges): the systems call it once a tick / frame.
    void poll();
    // Tests, tools: a definition without a file (tags resolved against the current settings).
    void add(uint64_t asset, ActionDef def);
    void setTags(std::vector<std::string> tags);
    const std::vector<std::string>& tags() const { return tags_; }
    int tagIndex(std::string_view name) const;
    // Tag names of a definition to indices of the current list.
    void resolveTags(ActionDef& def);
    // Forgets what was read from files (they are read again at the next use).
    void clear();
    // Grows when a definition changed (a file read again, add(), the tags).
    uint64_t generation() const;
    // The loader of compiled actions: the package registers it when it starts, get() when nobody did.
    static void registerLoaders();
    static void unregisterLoaders();

private:
    std::mutex mutex_;                // tags_, added_
    std::vector<uint64_t> added_;     // add(): definitions without files
    std::vector<std::string> tags_;
};

// --- queries (server or client world; time on the network time axis)
// Is the entity's action (the run active at `time`) in a range of the tag at that time?
bool isInWindow(const ActionTimeline& timeline, EntityId e, int tagIndex, NetTime time);

// What drives a character in one movement step (rootMotion.drive of the run that is its action at the end of the
// window; me/netcode/MoveDrive.h): pure, from the timeline, the window and the memo of the previous step, so the server
// and the owner's prediction compute the same. False: nothing drives it (drive left empty). The systems install it as
// the host's MoveDriveProvider.
bool evaluateDrive(const ActionTimeline& timeline, const MoveDriveQuery& query, DriveMemo& memo, MoveDrive& drive);

// A volume's capsule placed in the world (sweepAt): its ends, its radius and the phase of the run it belongs to.
struct PlacedCapsule {
    WorldPosition a, b;
    float radius = 0.0f;
    NetTime phase = 0;
};

// Where an entity was at a network time, as one side knows it (ActionsServerSystem / ActionsClientSystem::positionAt).
enum class PositionKnown : uint8_t {
    Yes,    // `out` holds it
    Later,  // not yet: the newest moment known is earlier (the owner's commands up to it have not arrived)
    Never,  // nothing is kept for the entity: sweepAt places the volume by the baked root motion
};
using PositionAt = std::function<PositionKnown(NetTime time, WorldPosition& out)>;

// The capsules a volume of the run sweeps from phase p0 to p1 (ActionDef::sweep with the run's aim), each placed where
// the entity really was at its phase: that position + the capsule relative to where root motion had the entity then,
// turned by the start's yaw. The baked volumes know only the root motion; an action whose drive leaves movement to the
// physics (gravity, impulses, the player's control, "none") is elsewhere. Stops before the first phase whose position
// is not known yet: `knownTo` is the last phase placed (p1 when all are; p0 - 1 when none). An entity of which nothing
// is kept: the start + the baked root motion (ActionDef::sweep in world space). Appends to `out`; false: no such volume.
bool sweepAt(const ActionRecord& run, uint32_t volumeHash, NetTime p0, NetTime p1, const PositionAt& where,
             std::vector<PlacedCapsule>& out, NetTime& knownTo);

// ================================================================ server

// A map instance's actions: starts (back-dated to the input time, at most maxBackdateMs), interruptions, the
// timeline of every entity, server events, the clip of an action through AnimationPlayer (package me.animation,
// when the entity has one).
class ActionsServerSystem final : public HostSystem {
public:
    ActionsServerSystem(MapInstance& instance, const ActionsSettings& settings);
    ~ActionsServerSystem() override;
    static ActionsServerSystem* of(MapInstance& instance);

    // Starts an action at `at` (kNoNetTime: now), clamped to [now - maxBackdate, now]. Returns the start used, or
    // kNoNetTime (no such action, no entity).
    NetTime start(EntityId e, uint64_t action, NetTime at = kNoNetTime, uint32_t seed = 0, uint32_t param = 0, uint32_t aim = 0);
    // Interrupts the running action at `at` (kNoNetTime: now); false: nothing runs.
    bool interrupt(EntityId e, uint8_t reason, NetTime at = kNoNetTime);
    const ActionTimeline& timeline() const { return timeline_; }
    // Where the entity was at `time` on its owner's axis (the history of me.netcode: what the player did with it then;
    // an entity without an owner: on the server's axis). Only entities the history keeps (members of high-fidelity
    // groups); Later past the newest command of its owner.
    PositionKnown positionAt(EntityId e, NetTime time, WorldPosition& out) const;

    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

private:
    void driveAnimation(World& world, EntityId e, const ActionState& s, const ActionDef* def);
    MapInstance& instance_;
    ActionsSettings settings_;
    ActionTimeline timeline_;
    ComponentId stateId_ = kInvalidComponent;
    ComponentId transformId_ = kInvalidComponent;
    ComponentId playerId_ = kInvalidComponent;  // AnimationPlayer (me.animation), if registered
    int32_t eventType_ = -1;
    NetTime lastNow_ = kNoNetTime;
    struct Seen {
        uint16_t sequence = 0;
        int64_t end = 0;
        bool known = false;
        NetTime eventsTo = kNoNetTime;  // its run's events up to this time were emitted (kNoNetTime: since the last tick)
    };
    std::unordered_map<EntityId, Seen> seen_;
    uint64_t starts_ = 0, interrupts_ = 0, events_ = 0;
    float ms_ = 0.0f;
};

// ================================================================ client

// A client's actions: the timeline of what the server sent, the owner's predicted starts (shown at once, confirmed
// when the server's ActionState has the same action and start, rejected after a round trip without it), events on
// the time axis each entity is shown on, and the clip of the action entered at the right phase.
class ActionsClientSystem final : public HostSystem {
public:
    explicit ActionsClientSystem(ClientHost& client);
    ~ActionsClientSystem() override;
    static ActionsClientSystem* of(ClientHost& client);

    // The owner predicts a start (game code, at the time of the input that starts it).
    NetTime predictStart(EntityId e, uint64_t action, NetTime at, uint32_t seed = 0, uint32_t param = 0, uint32_t aim = 0);
    void predictInterrupt(EntityId e, uint8_t reason, NetTime at);
    // The time axis the entity is shown on: its own (predicted) entities at the network time, others behind it.
    // (Package code may replace it: me.netcode's groups show their members with one delay per group.)
    NetTime viewTime(EntityId e) const;
    const ActionTimeline& timeline() const { return timeline_; }
    // Where this client showed the entity at network time `time` on its view axis (viewTime: the own entity at the
    // network time, others behind): kept every frame for entities with a run of the last second. Later past the
    // newest frame; Never: nothing kept.
    PositionKnown positionAt(EntityId e, NetTime time, WorldPosition& out) const;

    struct Stats {
        uint64_t predicted = 0, confirmed = 0, corrected = 0, rejected = 0, events = 0;
    };
    const Stats& stats() const { return stats_; }

    void update(World& world, float dt) override;

private:
    struct Prediction {
        EntityId entity = kInvalidEntity;
        ActionState state;
        double madeAt = 0.0;  // client time
    };
    void applyState(World& world, EntityId e, const ActionState& s, bool predicted, bool replayClip = false);
    ClientHost& client_;
    ActionTimeline timeline_;
    ComponentId stateId_ = kInvalidComponent;
    ComponentId playerId_ = kInvalidComponent;
    ComponentId aimId_ = kInvalidComponent;  // AnimationAim (me.animation), if registered
    int32_t eventType_ = -1;
    std::vector<Prediction> predictions_;
    void aimPoses(World& world);
    void recordShown(World& world);
    struct Shown {  // where an entity was shown, frame by frame (positionAt)
        static constexpr int kFrames = 96;
        std::array<NetTime, kFrames> time{};
        std::array<WorldPosition, kFrames> position{};
        uint32_t count = 0;
    };
    std::unordered_map<EntityId, Shown> shown_;
    NetTime shownNow_ = 0;  // netNow() of the previous frame: when its own entities other than the character were shown
    struct Seen {
        uint16_t sequence = 0;
        int64_t start = 0, end = 0;
        uint64_t action = 0;
        NetTime evaluatedTo = kNoNetTime;  // events up to this time were emitted
        bool predicted = false;
    };
    std::unordered_map<EntityId, Seen> seen_;
    Stats stats_;
};

}  // namespace me::actions
