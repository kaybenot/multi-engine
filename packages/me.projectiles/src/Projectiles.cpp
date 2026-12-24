#include "me/projectiles/Projectiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

#include <nlohmann/json.hpp>

#include "me/interactions/Interactions.h"
#include "me/net/BitStream.h"
#include "me/netcode/NetGroups.h"
#include "me/physics/PhysicsWorld.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

namespace me::projectiles {

namespace {
enum Record : uint8_t { kSpawn = 1, kSegment = 2, kEnd = 3 };

void writeVec(BitWriter& w, const Vec3& v) {
    w.writeFloat(v.x);
    w.writeFloat(v.y);
    w.writeFloat(v.z);
}
Vec3 readVec(BitReader& r) {
    const float x = r.readFloat(), y = r.readFloat(), z = r.readFloat();
    return {x, y, z};
}
void writePlace(BitWriter& w, const WorldPosition& p) {
    writeVec(w, p);
    writeVec(w, p.rest);
}
WorldPosition readPlace(BitReader& r) {
    WorldPosition p = readVec(r);
    p.rest = readVec(r);
    return p;
}
void writeSegment(BitWriter& w, const Segment& s) {
    w.writeVarInt(s.start);
    writePlace(w, s.origin);
    writeVec(w, s.velocity);
    w.writeVarUInt(s.owner);
}
Segment readSegment(BitReader& r) {
    Segment s;
    s.start = r.readVarInt();
    s.origin = readPlace(r);
    s.velocity = readVec(r);
    s.owner = static_cast<EntityId>(r.readVarUInt());
    return s;
}

int32_t registerEnded(World& world) {
    return world.events().registerType<ProjectileEnded>(kProjectileEndedName, {
                                                                                  FieldDesc{"Projectile", offsetof(ProjectileEnded, projectile), 4, FieldKind::UInt},
                                                                                  FieldDesc{"Type", offsetof(ProjectileEnded, type), 4, FieldKind::UInt},
                                                                                  FieldDesc{"Owner", offsetof(ProjectileEnded, owner), 4, FieldKind::UInt},
                                                                                  FieldDesc{"Hit", offsetof(ProjectileEnded, hit), 4, FieldKind::UInt},
                                                                                  FieldDesc{"Time", offsetof(ProjectileEnded, time), 8, FieldKind::Int},
                                                                                  FieldDesc{"Position", offsetof(ProjectileEnded, position), 24, FieldKind::Vec3},
                                                                                  FieldDesc{"Reason", offsetof(ProjectileEnded, reason), 1, FieldKind::UInt},
                                                                              });
}

void emitEnded(World& world, int32_t type, const Projectile& p, NetTime t, const WorldPosition& at, EntityId hit, uint8_t reason) {
    if (type < 0) return;
    ProjectileEnded e;
    e.projectile = p.id;
    e.type = p.type;
    e.owner = p.segments[p.segmentCount - 1].owner;
    e.hit = hit;
    e.time = t;
    e.position = at;
    e.reason = reason;
    world.events().emit(static_cast<uint32_t>(type), &e);
}

// The static world between two points: a ray from a to b; characters and grouped entities are not static (the server
// has their bodies, clients do not): the cast goes on past them.
// character, fidelity: the ids of CharacterController and NetFidelity (looked up once by the caller)
bool castWorld(const PhysicsWorld* physics, const World& world, ComponentId character, ComponentId fidelity, const WorldPosition& a, const WorldPosition& b, EntityId ignore, WorldPosition& at,
               float& fraction) {
    if (!physics) return false;
    Vec3 d = b - a;
    const float length = std::sqrt(dot(d, d));
    if (length < 1e-6f) return false;
    d = d * (1.0f / length);
    float travelled = 0.0f;
    WorldPosition from = a;
    for (int i = 0; i < 4; ++i) {
        RaycastHit hit;
        if (!physics->raycast(from, d, length - travelled, hit, ignore)) return false;
        const bool moving = (character != kInvalidComponent && world.has(character, hit.entity)) || (fidelity != kInvalidComponent && world.has(fidelity, hit.entity));
        if (!moving) {
            at = hit.point;
            fraction = (travelled + hit.distance) / length;
            return true;
        }
        travelled += hit.distance + 0.01f;
        from = a + d * travelled;
        if (travelled >= length) return false;
    }
    return false;
}
}  // namespace

// ---------------------------------------------------------------- paths

WorldPosition positionAt(const Segment& s, const Vec3& g, float drag, NetTime t) {
    const double tau = static_cast<double>(t - s.start) * 1e-6;
    if (drag <= 1e-6f) {
        return WorldPosition::at(s.origin.exactX() + s.velocity.x * tau + 0.5 * g.x * tau * tau,
                                 s.origin.exactY() + s.velocity.y * tau + 0.5 * g.y * tau * tau,
                                 s.origin.exactZ() + s.velocity.z * tau + 0.5 * g.z * tau * tau);
    }
    // linear drag: v(t) = (v0 - g/k) e^-kt + g/k; p(t) = p0 + (v0 - g/k)(1 - e^-kt)/k + (g/k) t
    const double k = drag, e = std::exp(-k * tau), f = (1.0 - e) / k;
    auto axis = [&](double p, double v, double gg) { return p + (v - gg / k) * f + gg / k * tau; };
    return WorldPosition::at(axis(s.origin.exactX(), s.velocity.x, g.x), axis(s.origin.exactY(), s.velocity.y, g.y), axis(s.origin.exactZ(), s.velocity.z, g.z));
}

Vec3 velocityAt(const Segment& s, const Vec3& g, float drag, NetTime t) {
    const double tau = static_cast<double>(t - s.start) * 1e-6;
    if (drag <= 1e-6f) return {static_cast<float>(s.velocity.x + g.x * tau), static_cast<float>(s.velocity.y + g.y * tau), static_cast<float>(s.velocity.z + g.z * tau)};
    const double k = drag, e = std::exp(-k * tau);
    auto axis = [&](double v, double gg) { return static_cast<float>((v - gg / k) * e + gg / k); };
    return {axis(s.velocity.x, g.x), axis(s.velocity.y, g.y), axis(s.velocity.z, g.z)};
}

const Segment& Projectile::segmentAt(NetTime t) const {
    for (int i = segmentCount - 1; i > 0; --i)
        if (t >= segments[i].start) return segments[i];
    return segments[0];
}

// ---------------------------------------------------------------- pool

Projectile* ProjectilePool::find(uint32_t id) {
    auto it = index_.find(id);
    return it == index_.end() ? nullptr : &items_[it->second];
}
const Projectile* ProjectilePool::find(uint32_t id) const {
    auto it = index_.find(id);
    return it == index_.end() ? nullptr : &items_[it->second];
}
Projectile& ProjectilePool::add(const Projectile& p) {
    index_[p.id] = static_cast<uint32_t>(items_.size());
    items_.push_back(p);
    return items_.back();
}
void ProjectilePool::remove(uint32_t id) {
    auto it = index_.find(id);
    if (it == index_.end()) return;
    const uint32_t at = it->second;
    index_.erase(it);
    if (at + 1 != items_.size()) {
        items_[at] = items_.back();
        index_[items_[at].id] = at;
    }
    items_.pop_back();
}

// ================================================================ server

ProjectilesServer::ProjectilesServer(MapInstance& instance) : instance_(instance) { endedEvent_ = registerEnded(instance.world()); }

ProjectilesServer* ProjectilesServer::of(MapInstance& instance) { return instance.findSystem<ProjectilesServer>(); }

uint32_t ProjectilesServer::spawn(const BallisticSpec& spec, uint32_t predictedKey) {
    const NetTime now = instance_.netNow();
    // the shooter's input time, at most the compensation limit back
    const NetTime start = spec.start == kNoNetTime ? now : std::clamp(spec.start, now - msToNetTime(maxBackdateMs_), now);
    Projectile p;
    p.id = nextId_++;
    p.type = spec.type;
    p.interaction = spec.interaction;
    p.seed = spec.seed;
    p.gravity = spec.gravity;
    p.drag = std::max(0.0f, spec.drag);
    p.radius = std::max(0.0f, spec.radius);
    p.end = start + secondsToNetTime(std::max(0.0f, spec.maxLifetime));
    p.segmentCount = 1;
    p.segments[0] = {start, spec.origin, spec.velocity, spec.owner};
    Projectile& added = pool_.add(p);
    ++stats_.spawned;
    broadcast(added, kSpawn, predictedKey, spec.owner);
    return added.id;
}

bool ProjectilesServer::redirect(uint32_t id, Vec3 velocity, EntityId owner, NetTime at, const WorldPosition* origin) {
    Projectile* p = pool_.find(id);
    if (!p || p->ended) return false;
    const NetTime now = instance_.netNow();
    const Segment& last = p->segments[p->segmentCount - 1];
    const NetTime when = std::clamp(at == kNoNetTime ? now : at, last.start, now);
    Segment s;
    s.start = when;
    s.origin = origin ? *origin : p->position(when);
    s.velocity = velocity;
    s.owner = owner == kInvalidEntity ? last.owner : owner;
    if (p->segmentCount == kMaxSegments) {  // the oldest goes (the path before it is long gone)
        std::memmove(&p->segments[0], &p->segments[1], sizeof(Segment) * (kMaxSegments - 1));
        --p->segmentCount;
    }
    p->segments[p->segmentCount++] = s;
    // a new course: hits are checked again from there
    std::erase_if(checked_, [&](const auto& kv) { return static_cast<uint32_t>(kv.first >> 32) == id; });
    p->ended = false;
    p->stopReason = 0;
    p->request = 0;
    p->holdUntil = 0;
    ++stats_.redirected;
    broadcast(*p, kSegment);
    return true;
}

void ProjectilesServer::remove(uint32_t id) {
    if (Projectile* p = pool_.find(id); p && !p->ended) {
        const NetTime now = p->stopReason ? p->stopTime : instance_.netNow();
        end(instance_.world(), *p, now, p->position(now), kInvalidEntity, 4);
    }
}

void ProjectilesServer::broadcast(const Projectile& p, uint8_t record, uint32_t predictedKey, EntityId shooter) {
    BitWriter w;
    w.writeU8(record);
    w.writeVarUInt(p.id);
    if (record == kSpawn) {
        w.writeVarUInt(predictedKey);
        w.writeVarUInt(p.type);
        w.writeVarUInt(p.interaction);
        w.writeVarUInt(p.seed);
        writeVec(w, p.gravity);
        w.writeFloat(p.drag);
        w.writeFloat(p.radius);
        w.writeVarInt(p.end);
        writeSegment(w, p.segments[0]);
    } else if (record == kSegment) {
        writeSegment(w, p.segments[p.segmentCount - 1]);
    }
    (void)shooter;
    // everyone in the instance who could see it: within the view distance of its course, from here to its end (it is sent
    // only now: a player far from the shooter may be where it flies to)
    constexpr int kPieces = 8;
    WorldPosition course[kPieces + 1];
    const NetTime start = p.segments[p.segmentCount - 1].start;
    for (int i = 0; i <= kPieces; ++i) course[i] = p.position(start + std::max<NetTime>(p.end - start, 0) * i / kPieces);
    const float radius = instance_.settings().interestRadius * 1.2f;
    for (ClientId c : instance_.clients()) {
        const EntityId viewer = instance_.viewerOf(c);
        const auto* t = viewer != kInvalidEntity ? instance_.world().get<Transform>(viewer) : nullptr;
        if (t) {
            bool near = false;
            for (int i = 0; i < kPieces && !near; ++i) near = segmentDistance(t->position, t->position, course[i], course[i + 1]) <= radius;
            if (!near) continue;
        }
        instance_.sendExtension(c, kExtensionId, w.bytes(), true);
        stats_.bytes += w.byteCount();
    }
}

void ProjectilesServer::end(World& world, Projectile& p, NetTime t, const WorldPosition& at, EntityId hit, uint8_t reason) {
    p.ended = true;
    p.end = t;
    switch (reason) {
        case 1: ++stats_.hitWorld; break;
        case 2: ++stats_.hitEntities; break;
        case 3: ++stats_.expired; break;
        default: break;
    }
    emitEnded(world, endedEvent_, p, t, at, hit, reason);
    BitWriter w;
    w.writeU8(kEnd);
    w.writeVarUInt(p.id);
    w.writeVarInt(t);
    writePlace(w, at);
    w.writeVarUInt(hit);
    w.writeU8(reason);
    for (ClientId c : instance_.clients()) {
        instance_.sendExtension(c, kExtensionId, w.bytes(), true);
        stats_.bytes += w.byteCount();
    }
}

bool ProjectilesServer::hitsWorld(const Projectile& p, const WorldPosition& a, const WorldPosition& b, WorldPosition& at, float& fraction) const {
    return castWorld(instance_.physics(), instance_.world(), characterId_, fidelityId_, a, b, p.segments[p.segmentCount - 1].owner, at, fraction);
}

void ProjectilesServer::update(World& world, float) {
    const auto started = std::chrono::steady_clock::now();
    if (!idsResolved_) {
        characterId_ = world.registry().idOf("MultiEngine.CharacterController");
        fidelityId_ = world.registry().idOf(kNetFidelityName);
        idsResolved_ = true;
    }
    const NetTime now = instance_.netNow();
    const NetTime step = tickToTime(1, instance_.tickRate());
    const NetTime from = lastNow_ == kNoNetTime ? now - step : lastNow_;
    auto* judge = interactions::InteractionsServer::of(instance_);
    const StateHistory& history = instance_.history();
    // the targets of this tick: what does not depend on the projectile, once
    targets_.clear();
    if (judge && !pool_.all().empty())
        history.forEachEntity([&](EntityId e) {
            const auto* t = world.get<Transform>(e);
            if (!t) return;
            Target target{e, world.owner(e), t->position, HistoryAxis::Server, kNoNetTime, 0, ~0u, 0};
            if (target.player != kNoClient) {
                // its own place is known up to its last command (no movement commands: its inputs' watermark)
                target.own = instance_.commandTime(target.player);
                target.axis = target.own != kNoNetTime ? HistoryAxis::Owner : HistoryAxis::Server;
                if (target.own == kNoNetTime)
                    if (const InputBuffer* in = instance_.inputs(target.player)) target.own = in->watermark();
                if (target.own == kNoNetTime) return;
                target.delay0 = instance_.viewOffset(target.player, 0, target.own);
            }
            targets_.push_back(target);
        });
    // how far back a player's axis may be: its inputs' lag (at most the input age limit, 500 ms by default) and its
    // view delay (at most ~400 ms Observing): a generous bound for the distance test and for a pair's first check
    constexpr NetTime lookback = 1200 * kNetMillisecond;
    for (Projectile& p : pool_.all()) {
        if (p.ended) continue;
        const NetTime t0 = std::max(from, p.segments[p.segmentCount - 1].start);
        NetTime t1 = std::min(now, p.end);
        // the static world: the same colliders on every machine
        if (!p.stopReason) {
            WorldPosition at;
            float fraction = 0.0f;
            if (t1 > t0 && hitsWorld(p, p.position(t0), p.position(t1), at, fraction)) {
                p.stopTime = t0 + static_cast<NetTime>(static_cast<double>(t1 - t0) * std::clamp(fraction, 0.0f, 1.0f));
                p.stopPlace = at;
                p.stopReason = 1;
            } else if (now >= p.end) {
                p.stopPlace = p.position(p.end);
                p.stopTime = p.end;
                p.stopReason = 3;
            }
        }
        if (p.stopReason) t1 = std::min(t1, p.stopTime);  // nothing is hit behind the wall
        // It ends once every player near the last part of its way was checked up to there: their own time is behind the
        // server's, and somebody in front of a wall is hit before the wall is.
        bool waiting = false;
        const EntityId owner = p.segments[p.segmentCount - 1].owner;
        const uint32_t ownerGroup = owner != kInvalidEntity ? instance_.groupOf(owner) : 0;
        const NetTime segmentStart = p.segments[p.segmentCount - 1].start;
        // the part of the path a target may still be checked against: this tick for the server's axis, up to
        // `lookback` before it for a player's; a target farther than that part (plus how far it can move) is skipped
        const WorldPosition pNow = p.position(t1);
        const WorldPosition pBack = p.position(std::max(segmentStart, t1 - lookback));
        const WorldPosition pTick = p.position(t0);
        bool hitSomething = false;
        for (Target& target : targets_) {
            if (hitSomething) break;
            const EntityId e = target.entity;
            if (e == owner) continue;
            const bool player = target.player != kNoClient;
            {
                const WorldPosition a = player ? pBack : pTick;
                const float reach = p.radius + 3.0f + (player ? 8.0f * static_cast<float>(netTimeToSeconds(lookback)) : 0.0f);  // a capsule, moving at most 8 m/s
                if (segmentDistance(target.position, target.position, a, pNow) > reach) continue;
            }
            NetTime upTo = t1;  // projectile time
            NetTime delay = 0;
            if (player) {
                if (ownerGroup == 0) delay = target.delay0;
                else {
                    if (target.cachedGroup != ownerGroup) {
                        target.cachedGroup = ownerGroup;
                        target.cachedDelay = instance_.viewOffset(target.player, ownerGroup, target.own);
                    }
                    delay = target.cachedDelay;
                }
                upTo = std::min(t1, target.own - delay);
            }
            // the first check of a near pair: from the start of the course, at most `lookback` back
            NetTime checkedTo = player ? std::max(segmentStart, t1 - lookback) : t0;
            const uint64_t key = pairKey(p.id, e);
            auto it = checked_.find(key);
            if (it != checked_.end()) checkedTo = it->second;
            if (upTo < t1 && checkedTo < t1) waiting = true;
            if (upTo <= checkedTo) continue;
            // in steps of a tick: the projectile's segment against the target's capsule at the end of the step
            for (NetTime a = checkedTo; a < upTo && !hitSomething; a += step) {
                const NetTime b = std::min(upTo, a + step);
                HistoryCapsule cap;
                if (!history.capsuleAt(e, b + delay, target.axis, cap)) continue;
                const WorldPosition pa = p.position(a), pb = p.position(b);
                if (segmentDistance(pa, pb, cap.a, cap.b) > p.radius + cap.radius) continue;
                // the contact: the projectile's time (the server's axis); the judge's moment follows from it
                hitSomething = true;
                const uint8_t payload[4] = {static_cast<uint8_t>(p.id), static_cast<uint8_t>(p.id >> 8), static_cast<uint8_t>(p.id >> 16),
                                            static_cast<uint8_t>(p.id >> 24)};
                p.request = judge->request(owner, e, p.interaction, b, payload);
                // the game decides in its resolver / handler: end it, deflect it (Redirect), let it pass; it stops
                // checking this target either way
            }
            // (a hit: not checked against this target again, however slowly it passes through)
            const NetTime done = hitSomething ? std::numeric_limits<NetTime>::max() : upTo;
            if (it != checked_.end()) it->second = done;
            else checked_.emplace(key, done);
        }
        // a hit that is still judged: its result may turn the projectile away before the wall (Redirect needs it; a few ticks
        // for the game's handler)
        if (p.request && judge->waiting(p.request)) p.holdUntil = now + 3 * step;
        if (p.stopReason && now >= p.holdUntil && (!waiting || now >= p.stopTime + lookback)) end(world, p, p.stopTime, p.stopPlace, kInvalidEntity, p.stopReason);
    }
    // ended ones go (their end went out)
    bool removed = false;
    for (size_t i = pool_.all().size(); i-- > 0;) {
        const Projectile& p = pool_.all()[i];
        if (!p.ended) continue;
        pool_.remove(p.id);
        removed = true;
    }
    if (removed && !checked_.empty())
        std::erase_if(checked_, [&](const auto& kv) { return pool_.find(static_cast<uint32_t>(kv.first >> 32)) == nullptr; });
    lastNow_ = now;
    stats_.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
}

void ProjectilesServer::describe(nlohmann::json& out) const {
    nlohmann::json values = nlohmann::json::array();
    values.push_back({"flying", pool_.size()});
    values.push_back({"spawned", stats_.spawned});
    values.push_back({"course changes", stats_.redirected});
    values.push_back({"hit the world", stats_.hitWorld});
    values.push_back({"hit entities", stats_.hitEntities});
    values.push_back({"ms per tick", stats_.ms});
    out["projectiles"] = {{"title", "Projectiles"}, {"values", std::move(values)}};
}

// ================================================================ client

ProjectilesClient::ProjectilesClient(ClientHost& client) : client_(client) {
    endedEvent_ = registerEnded(client.world());
    client.enableRealtime();
    client.setExtensionHandler(kExtensionId, [this](BitReader& r) { onMessage(r); });
}

ProjectilesClient::~ProjectilesClient() { client_.setExtensionHandler(kExtensionId, {}); }

ProjectilesClient* ProjectilesClient::of(ClientHost& client) { return client.findSystem<ProjectilesClient>(); }

NetTime ProjectilesClient::viewTime(const Projectile& p) const {
    // with its owner: the owner's own shots now, others as their shooter is shown
    const EntityId owner = p.segments[p.segmentCount - 1].owner;
    return owner != kInvalidEntity ? client_.viewTime(owner) : client_.viewTime(kInvalidEntity);
}

uint32_t ProjectilesClient::predict(const BallisticSpec& spec) {
    Projectile p;
    p.id = nextLocal_++;
    p.type = spec.type;
    p.interaction = spec.interaction;
    p.seed = spec.seed;
    p.gravity = spec.gravity;
    p.drag = std::max(0.0f, spec.drag);
    p.radius = spec.radius;
    const NetTime start = spec.start == kNoNetTime ? client_.netNow() : spec.start;
    p.end = start + secondsToNetTime(spec.maxLifetime);
    p.segmentCount = 1;
    p.segments[0] = {start, spec.origin, spec.velocity, spec.owner};
    pool_.add(p);
    ++stats_.predicted;
    return p.id;
}

void ProjectilesClient::onMessage(BitReader& r) {
    const uint8_t record = r.readU8();
    const uint32_t id = static_cast<uint32_t>(r.readVarUInt());
    if (!r.ok()) return;
    if (record == kSpawn) {
        Projectile p;
        p.id = id;
        const uint32_t predictedKey = static_cast<uint32_t>(r.readVarUInt());
        p.type = static_cast<uint32_t>(r.readVarUInt());
        p.interaction = static_cast<uint32_t>(r.readVarUInt());
        p.seed = static_cast<uint32_t>(r.readVarUInt());
        p.gravity = readVec(r);
        p.drag = r.readFloat();
        p.radius = r.readFloat();
        p.end = r.readVarInt();
        p.segmentCount = 1;
        p.segments[0] = readSegment(r);
        if (!r.ok() || pool_.find(id)) return;
        ++stats_.received;
        // the shooter's own prediction of it: the same path, now under the server's number
        uint32_t replaced = predictedKey;
        if (!replaced)
            for (const Projectile& q : pool_.all())
                if (q.id >= 0x80000000u && q.type == p.type && q.segments[0].owner == p.segments[0].owner && q.segments[0].start == p.segments[0].start)
                    replaced = q.id;
        if (replaced && pool_.find(replaced)) {
            WorldPosition before;
            const bool shown = shownPosition(replaced, before);
            pool_.remove(replaced);
            pool_.add(p);
            if (shown) {  // a different path (the server clamped the start): blend from where it was shown
                const WorldPosition after = p.position(viewTime(p));
                offsets_.push_back({id, before - after});
            }
            ++stats_.confirmed;
            return;
        }
        pool_.add(p);
        return;
    }
    Projectile* p = pool_.find(id);
    if (record == kSegment) {
        const Segment s = readSegment(r);
        if (!r.ok() || !p) return;
        WorldPosition before;
        const bool shown = shownPosition(id, before);
        const NetTime shownAt = shown ? shownTime(*p) : 0;
        if (p->segmentCount == kMaxSegments) {
            std::memmove(&p->segments[0], &p->segments[1], sizeof(Segment) * (kMaxSegments - 1));
            --p->segmentCount;
        }
        p->segments[p->segmentCount++] = s;
        p->ended = false;
        std::erase_if(held_, [&](const Held& h) { return h.id == id; });
        ++stats_.redirects;
        // heard of it after its time: catch the new path up smoothly from where it was shown
        // heard of it after its time, or its new owner is shown on another time axis (a deflection towards this
        // player): it goes on from where it was shown, behind the new axis by a lag it makes up by playing faster, and
        // only what is left in space (little: the course starts at the contact it waited at) fades as an offset
        if (shown) {
            auto it = std::find_if(offsets_.begin(), offsets_.end(), [&](const Offset& o) { return o.id == id; });
            if (it == offsets_.end()) it = offsets_.insert(offsets_.end(), Offset{id, {}, 0});
            it->lag = 0;
            const NetTime axis = viewTime(*p);
            it->lag = std::clamp<NetTime>(axis - std::max(shownAt, s.start), 0, kMaxLag);
            const WorldPosition after = p->position(std::min(axis - it->lag, p->end));
            const Vec3 jump = before - after;
            it->offset = jump;
            stats_.lastCatchUp = std::sqrt(dot(jump, jump));
            stats_.lastLagMs = static_cast<float>(it->lag) * 1e-3f;
        }
        return;
    }
    if (record == kEnd) {
        const NetTime t = r.readVarInt();
        const WorldPosition at = readPlace(r);
        const EntityId hit = static_cast<EntityId>(r.readVarUInt());
        const uint8_t reason = r.readU8();
        if (!r.ok() || !p) return;
        p->end = t;
        p->ended = true;
        ++stats_.ended;
        std::erase_if(held_, [&](const Held& h) { return h.id == p->id; });
        emitEnded(client_.world(), endedEvent_, *p, t, at, hit, reason);
    }
}

NetTime ProjectilesClient::shownTime(const Projectile& p) const {
    NetTime t = viewTime(p);
    for (const Offset& o : offsets_)
        if (o.id == p.id) t -= o.lag;
    t = std::min(t, p.end);
    for (const Held& h : held_)
        if (h.id == p.id && h.at < t && h.at >= p.segments[p.segmentCount - 1].start) t = h.at;  // waits at the contact
    return t;
}

bool ProjectilesClient::shownPosition(uint32_t id, WorldPosition& out) const {
    const Projectile* p = pool_.find(id);
    if (!p) return false;
    out = p->position(shownTime(*p));
    for (const Offset& o : offsets_)
        if (o.id == id) out = out + o.offset;
    return true;
}

void ProjectilesClient::update(World& world, float dt) {
    // projectiles whose hit waits for its result: shown at the contact until then (the result's course starts there)
    const double clock = client_.clientTime();
    if (const auto* judge = interactions::InteractionsClient::of(client_))
        judge->forEachWaiting([&](const interactions::InteractionContext& c) {
            if (c.payload.size < 4) return;
            const uint32_t id = static_cast<uint32_t>(c.payload.bytes[0]) | static_cast<uint32_t>(c.payload.bytes[1]) << 8 |
                                static_cast<uint32_t>(c.payload.bytes[2]) << 16 | static_cast<uint32_t>(c.payload.bytes[3]) << 24;
            if (!pool_.find(id)) return;
            auto h = std::find_if(held_.begin(), held_.end(), [&](const Held& x) { return x.id == id; });
            if (h == held_.end()) held_.push_back({id, c.contact, clock + 0.1});
            else h->until = clock + 0.1;
        });
    std::erase_if(held_, [&](const Held& h) { return h.until < clock || !pool_.find(h.id); });
    // corrections fade out (~12 per second)
    const float keep = std::exp(-12.0f * dt);
    const NetTime gain = static_cast<NetTime>(static_cast<double>(dt) * 0.25 * 1e6);  // 1.25x until caught up
    for (Offset& o : offsets_) {
        o.offset = o.offset * keep;
        o.lag = std::max<NetTime>(0, o.lag - gain);
    }
    std::erase_if(offsets_, [](const Offset& o) { return o.lag == 0 && dot(o.offset, o.offset) < 1e-8f; });
    // the static world on this side too (an end shown without waiting for the server's)
    const PhysicsWorld* physics = client_.physics();
    if (!idsResolved_) {
        characterId_ = world.registry().idOf("MultiEngine.CharacterController");
        fidelityId_ = world.registry().idOf(kNetFidelityName);
        idsResolved_ = true;
    }
    for (Projectile& p : pool_.all()) {
        if (p.ended) continue;
        const NetTime view = viewTime(p);
        if (view >= p.end) {
            p.ended = true;
            continue;
        }
        WorldPosition at;
        float fraction;
        const NetTime prev = std::max(view - secondsToNetTime(dt), p.segments[p.segmentCount - 1].start);
        if (view > prev && castWorld(physics, world, characterId_, fidelityId_, p.position(prev), p.position(view), p.segments[p.segmentCount - 1].owner, at,
                                     fraction))
            p.ended = true;  // shown stopped; the server's end follows
    }
    // gone a second after they ended (late events of their end still find them)
    const NetTime now = client_.netNow();
    for (size_t i = pool_.all().size(); i-- > 0;) {
        const Projectile& p = pool_.all()[i];
        if (p.ended && now > p.end + kNetSecond) pool_.remove(p.id);
    }
}

}  // namespace me::projectiles
