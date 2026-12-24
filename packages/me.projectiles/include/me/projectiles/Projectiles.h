#pragma once
// Package me.projectiles (docs/design/realtime-interactions.md, stage 6): projectiles flying on a known path.
//
// A ballistic projectile is sent once, when it starts (origin, velocity, gravity, drag, seed, time, owner, type):
// every machine computes where it is as a function of time, nothing goes over the network while it flies. Its path is
// a list of segments: a change of course (a deflection, a capture, a new owner) adds a segment starting at a time;
// a client that hears of it late catches up the path smoothly. It hits the static world on every machine (the same
// colliders); entities only on the server, as an interaction request (package me.interactions) — for TargetView, the
// projectile's place on the target's time axis comes straight from the path (what the target saw), the target's
// place from its history. Projectiles live in dense arrays (thousands without allocation once warm).
//
// The shooter sees its shot at once: its client starts a predicted projectile at the time of its input; the server's
// game code starts it from that input (back-dated to that time, at most the type's compensation limit) and the
// server's start replaces the prediction without a visible change.
//
// Projectiles simulated by the server (homing, channelled, areas) are entities with NetFidelity: replicated and
// recorded into the history like other members of high-fidelity groups; their hits are interaction requests too.
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "me/core/Math.h"
#include "me/netcode/NetTime.h"
#include "me/netcode/StateHistory.h"
#include "me/replication/HostSystem.h"
#include "me/world/World.h"

namespace me {
class MapInstance;
class ClientHost;
class BitReader;
class BitWriter;
class PhysicsWorld;
}  // namespace me

namespace me::projectiles {

inline constexpr uint32_t kExtensionId = 0x75C1A741u;  // fnv1a32("me.projectiles")
inline constexpr int kMaxSegments = 8;
inline constexpr NetTime kMaxLag = 400 * kNetMillisecond;  // the most a changed course is shown behind its axis

// One piece of a path: from `start` on, p(t) = origin + ballistic(velocity, gravity, drag, t - start).
struct Segment {
    NetTime start = 0;
    WorldPosition origin;
    Vec3 velocity;
    EntityId owner = kInvalidEntity;
};

struct BallisticSpec {
    WorldPosition origin;
    Vec3 velocity;
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    float drag = 0.0f;          // 1/s: velocity loses this fraction per second (linear drag; 0: none)
    float radius = 0.05f;       // for hits
    float maxLifetime = 5.0f;   // s
    EntityId owner = kInvalidEntity;
    uint32_t type = 0;          // ProjectileTypes.* (Project Settings > Interactions > Projectile types)
    uint32_t interaction = 0;   // the interaction type its hits request (InteractionTypes.*)
    uint32_t seed = 0;
    NetTime start = kNoNetTime; // kNoNetTime: now (server: clamped to the compensation limit of `interaction`)
};

// Where a path is at time t (closed form; the same on every machine).
WorldPosition positionAt(const Segment& s, const Vec3& gravity, float drag, NetTime t);
Vec3 velocityAt(const Segment& s, const Vec3& gravity, float drag, NetTime t);

struct Projectile {
    uint32_t id = 0;            // the server's number (client predictions: local numbers from 0x80000000)
    uint32_t type = 0;
    uint32_t interaction = 0;
    uint32_t seed = 0;
    Vec3 gravity;
    float drag = 0.0f;
    float radius = 0.05f;
    NetTime end = 0;            // when it stops existing (its lifetime, or a hit)
    uint8_t segmentCount = 0;
    Segment segments[kMaxSegments];
    bool ended = false;         // hit something / was removed (kept until its end event went out)
    // server: it reached the world or the end of its time (the reason, 0: not yet), but players whose own time is behind
    // are still to be checked against the last part of the way
    uint8_t stopReason = 0;
    NetTime stopTime = 0;
    WorldPosition stopPlace;
    uint64_t request = 0;       // server: the interaction its last hit asked for (0: none), kept until `holdUntil` for its result
    NetTime holdUntil = 0;
    const Segment& segmentAt(NetTime t) const;
    WorldPosition position(NetTime t) const { return stopReason && t >= stopTime ? stopPlace : positionAt(segmentAt(t), gravity, drag, t); }
};

// A projectile stopped (C#: MultiEngine.ProjectileEnded): what it hit (entity, or 0 for the world, or the time ran out).
struct ProjectileEnded {
    uint32_t projectile = 0;
    uint32_t type = 0;
    uint32_t owner = 0;
    uint32_t hit = 0;           // the entity (0: the world or nothing)
    int64_t time = 0;
    WorldPosition position;
    uint8_t reason = 0;         // 1 the world, 2 an entity (an interaction was requested), 3 the time ran out, 4 removed
};
inline constexpr const char* kProjectileEndedName = "MultiEngine.ProjectileEnded";

// The pool of a world's projectiles (dense, ids to indices).
class ProjectilePool {
public:
    Projectile* find(uint32_t id);
    const Projectile* find(uint32_t id) const;
    Projectile& add(const Projectile& p);
    void remove(uint32_t id);
    std::vector<Projectile>& all() { return items_; }
    const std::vector<Projectile>& all() const { return items_; }
    size_t size() const { return items_.size(); }

private:
    std::vector<Projectile> items_;
    std::unordered_map<uint32_t, uint32_t> index_;
};

// ================================================================ server

class ProjectilesServer final : public HostSystem {
public:
    explicit ProjectilesServer(MapInstance& instance);
    static ProjectilesServer* of(MapInstance& instance);

    // Starts a ballistic projectile; returns its id (0: refused). predictedKey: the shooter's local number of the
    // prediction it replaces (0: none).
    uint32_t spawn(const BallisticSpec& spec, uint32_t predictedKey = 0);
    // A new course from `at` (kNoNetTime: now): a deflection, a capture (a new owner). False: no such projectile.
    bool redirect(uint32_t id, Vec3 velocity, EntityId owner = kInvalidEntity, NetTime at = kNoNetTime, const WorldPosition* origin = nullptr);
    void remove(uint32_t id);
    const ProjectilePool& pool() const { return pool_; }
    // How far back a start may be (the interaction type's compensation limit; ms); set by the package.
    void setMaxBackdate(float ms) { maxBackdateMs_ = ms; }

    struct Stats {
        uint64_t spawned = 0, redirected = 0, hitWorld = 0, hitEntities = 0, expired = 0, bytes = 0;
        float ms = 0.0f;
    };
    const Stats& stats() const { return stats_; }

    void update(World& world, float dt) override;
    void describe(nlohmann::json& out) const override;

private:
    void broadcast(const Projectile& p, uint8_t record, uint32_t predictedKey = 0, EntityId shooter = kInvalidEntity);
    void end(World& world, Projectile& p, NetTime t, const WorldPosition& at, EntityId hit, uint8_t reason);
    bool hitsWorld(const Projectile& p, const WorldPosition& a, const WorldPosition& b, WorldPosition& at, float& fraction) const;

    MapInstance& instance_;
    ProjectilePool pool_;
    uint32_t nextId_ = 1;
    float maxBackdateMs_ = 200.0f;
    int32_t endedEvent_ = -1;
    NetTime lastNow_ = kNoNetTime;
    // the last time each projectile was checked against each target on the target's axis
    static uint64_t pairKey(uint32_t projectile, EntityId target) { return (uint64_t{projectile} << 32) | target; }
    std::unordered_map<uint64_t, NetTime> checked_;  // (projectile, target) -> checked up to this projectile time (near pairs only)
    std::vector<EntityId> nearby_;
    // the targets of this tick (entities with a history), with what does not depend on the projectile: computed once
    struct Target {
        EntityId entity;
        ClientId player;   // kNoClient: moved by the server
        WorldPosition position;  // now
        HistoryAxis axis;
        NetTime own;       // a player's own time known up to (its last command, or its inputs' watermark)
        NetTime delay0;    // its view delay of entities outside groups (most shooters)
        uint32_t cachedGroup;
        NetTime cachedDelay;
    };
    std::vector<Target> targets_;
    ComponentId characterId_ = kInvalidComponent, fidelityId_ = kInvalidComponent;
    bool idsResolved_ = false;
    Stats stats_;
};

// ================================================================ client

class ProjectilesClient final : public HostSystem {
public:
    explicit ProjectilesClient(ClientHost& client);
    ~ProjectilesClient() override;
    static ProjectilesClient* of(ClientHost& client);

    // The shooter's prediction: shown at once; replaced by the server's start (same path: no visible change).
    uint32_t predict(const BallisticSpec& spec);
    const ProjectilePool& pool() const { return pool_; }
    // Where a projectile is shown now (its path on this client's view time, plus a correction fading out).
    bool shownPosition(uint32_t id, WorldPosition& out) const;
    // The view time of projectiles: the owner's own shots now, others behind like the entities around them.
    NetTime viewTime(const Projectile& p) const;

    struct Stats {
        uint64_t received = 0, predicted = 0, confirmed = 0, redirects = 0, ended = 0;
        float lastCatchUp = 0.0f;  // m: the visual jump of the newest late course change (blended out)
        float lastLagMs = 0.0f;    // ms: how far behind its new axis it went on (made up at 1.25x)
    };
    const Stats& stats() const { return stats_; }

    void update(World& world, float dt) override;

private:
    void onMessage(BitReader& r);
    ComponentId characterId_ = kInvalidComponent, fidelityId_ = kInvalidComponent;
    bool idsResolved_ = false;
    ClientHost& client_;
    ProjectilePool pool_;
    uint32_t nextLocal_ = 0x80000000u;
    struct Offset {
        uint32_t id;
        Vec3 offset;
        NetTime lag = 0;  // shown this much behind its axis (a new owner shown on another axis): played 1.25x until caught up
    };
    NetTime shownTime(const Projectile& p) const;
    std::vector<Offset> offsets_;  // late course changes: shown from the old place, fading to the new path
    struct Held {
        uint32_t id;
        NetTime at;      // the contact: shown there until the interaction's result (its new course or its end)
        double until;    // client time: kept a little after the result (the game's change of course may come a tick later)
    };
    std::vector<Held> held_;
    int32_t endedEvent_ = -1;
    Stats stats_;
};

}  // namespace me::projectiles
