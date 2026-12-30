#include "me/actions/Actions.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Json.h"
#include "me/core/Log.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

#if __has_include("me/animation/AnimationComponents.h")
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimMath.h"
#define ME_ACTIONS_ANIMATION 1
#endif

namespace me::actions {

using nlohmann::json;

// ---------------------------------------------------------------- settings, components

void ActionsSettings::read(const json& j) {
    tags.clear();
    if (auto t = j.find("tags"); t != j.end() && t->is_array())
        for (const json& n : *t)
            if (n.is_string() && !n.get<std::string>().empty() && tags.size() < static_cast<size_t>(kMaxTags)) tags.push_back(n.get<std::string>());
    jsonRead(j, "maxBackdateMs", maxBackdateMs);
    maxBackdateMs = std::clamp(maxBackdateMs, 0.0f, 2000.0f);
}

json ActionsSettings::write() const { return {{"tags", tags}, {"maxBackdateMs", maxBackdateMs}}; }

void registerActionComponents(ComponentRegistry& r) {
    r.add<ActionState>(kActionStateName, {
                                             ME_FIELD_ASSET(ActionState, action, Reliable, 0),
                                             ME_FIELD(ActionState, start, Int, Reliable),
                                             ME_FIELD(ActionState, end, Int, Reliable),
                                             ME_FIELD(ActionState, origin, Vec3, Reliable),
                                             ME_FIELD(ActionState, yaw, Float, Reliable),
                                             ME_FIELD(ActionState, seed, UInt, Reliable),
                                             ME_FIELD(ActionState, param, UInt, Reliable),
                                             ME_FIELD(ActionState, aim, UInt, Reliable),
                                             ME_FIELD(ActionState, sequence, UInt, Reliable),
                                             ME_FIELD(ActionState, interrupted, UInt, Reliable),
                                             ME_FIELD(ActionState, flags, UInt, Reliable),
                                         });
    r.setCategory(kActionStateName, "Gameplay/Actions");
}

namespace {

int32_t registerEvent(World& world) {
    return world.events().registerType<ActionEvent>(kActionEventName, {
                                                                          FieldDesc{"Entity", offsetof(ActionEvent, entity), 4, FieldKind::UInt},
                                                                          FieldDesc{"Action", offsetof(ActionEvent, action), 8, FieldKind::Asset},
                                                                          FieldDesc{"NameHash", offsetof(ActionEvent, nameHash), 4, FieldKind::UInt},
                                                                          FieldDesc{"Name", offsetof(ActionEvent, name), 64, FieldKind::String},
                                                                          FieldDesc{"Time", offsetof(ActionEvent, time), 8, FieldKind::Int},
                                                                          FieldDesc{"Seed", offsetof(ActionEvent, seed), 4, FieldKind::UInt},
                                                                          FieldDesc{"Param", offsetof(ActionEvent, param), 4, FieldKind::UInt},
                                                                          FieldDesc{"Server", offsetof(ActionEvent, server), 1, FieldKind::UInt},
                                                                          FieldDesc{"Predicted", offsetof(ActionEvent, predicted), 1, FieldKind::UInt},
                                                                      });
}

void emitEvent(World& world, int32_t type, EntityId e, const ActionState& s, const ActionEventDef& def, bool predicted) {
    if (type < 0) return;
    ActionEvent ev;
    ev.entity = e;
    ev.action = s.action;
    ev.nameHash = def.nameHash;
    std::strncpy(ev.name, def.name.c_str(), sizeof(ev.name) - 1);
    ev.time = s.start + def.time;
    ev.seed = s.seed;
    ev.param = s.param;
    ev.server = def.server ? 1 : 0;
    ev.predicted = predicted ? 1 : 0;
    world.events().emit(type, &ev);
}

float yawOfRotation(const Quat& q) { return std::atan2(2.0f * (q.w * q.y + q.x * q.z), 1.0f - 2.0f * (q.y * q.y + q.x * q.x)); }


#ifdef ME_ACTIONS_ANIMATION
// Plays the action's clip with the action's start (both sides compute the clip's time from it).
void playClip(World& world, ComponentId playerId, EntityId e, const ActionState& s, const ActionDef& def, uint32_t tickRate) {
    if (playerId == kInvalidComponent || !def.clip) return;
    auto* p = static_cast<me::AnimationPlayer*>(world.get(playerId, e));
    if (!p) return;
    std::memset(p->clip, 0, sizeof(p->clip));
    std::strncpy(p->clip, def.clipName.c_str(), sizeof(p->clip) - 1);
    p->clips = def.clip;
    p->speed = def.clipSpeed;
    p->flags = (p->flags & ~(me::kAnimationPaused | me::kAnimationMaskBits)) | me::kAnimationOnce | me::kAnimationExplicitStart |
               (me::animationMaskIndex(def.clipMask.c_str()) << me::kAnimationMaskShift);
    ++p->sequence;
    // the clip's time at tick T is startTime + (T - startTick) / rate * speed: from the action's start
    const Tick startTick = timeToTick(s.start, tickRate) + 1;
    p->startTick = startTick;
    p->startTime = static_cast<float>(netTimeToSeconds(tickToTime(startTick, tickRate) - s.start) * def.clipSpeed);
    p->endTick = timeToTick(s.end, tickRate) + 1;  // over an Animator the clip shows until the action ends
}

// The action ends earlier (interrupted): its clip over an Animator stops then too.
void endClip(World& world, ComponentId playerId, EntityId e, const ActionState& s, uint32_t tickRate) {
    if (playerId == kInvalidComponent) return;
    auto* p = static_cast<me::AnimationPlayer*>(world.get(playerId, e));
    if (!p || !(p->flags & me::kAnimationExplicitStart)) return;
    p->endTick = timeToTick(s.end, tickRate) + 1;
}
#endif

}  // namespace

// ---------------------------------------------------------------- timeline

void ActionTimeline::record(EntityId e, const ActionState& s) {
    Ring& ring = entities_[e];
    // the same run again (an interruption, a correction of the start): replace it
    if (ring.count > 0) {
        ActionRecord& last = ring.runs[(ring.count - 1) % kPerEntity];
        if (last.sequence == s.sequence && last.action == s.action) {
            if (!last.def) last.def = ActionLibrary::instance().get(s.action);
            last.start = s.start;
            last.end = s.end;
            last.interrupted = s.interrupted;
            last.seed = s.seed;
            last.param = s.param;
            last.aim = s.aim;
            return;
        }
    }
    ActionRecord& r = ring.runs[ring.count % kPerEntity];
    r = {s.action, s.start, s.end, s.seed, s.param, s.aim, s.sequence, s.interrupted, s.origin, s.yaw, ActionLibrary::instance().get(s.action)};
    ++ring.count;
}

void ActionTimeline::erase(EntityId e, NetTime start, uint64_t action) {
    auto it = entities_.find(e);
    if (it == entities_.end()) return;
    for (ActionRecord& r : it->second.runs)
        if (r.action == action && r.start == start) r.action = 0;
}

const ActionRecord* ActionTimeline::at(EntityId e, NetTime time) const {
    auto it = entities_.find(e);
    if (it == entities_.end()) return nullptr;
    const Ring& ring = it->second;
    const uint32_t n = std::min<uint32_t>(ring.count, kPerEntity);
    for (uint32_t i = 0; i < n; ++i) {  // newest first: a newer run cuts an older one short
        const ActionRecord& r = ring.runs[(ring.count - 1 - i) % kPerEntity];
        if (r.action == 0 || time < r.start) continue;
        return time < r.end ? &r : nullptr;
    }
    return nullptr;
}

const ActionRecord* ActionTimeline::startedBy(EntityId e, NetTime time) const {
    auto it = entities_.find(e);
    if (it == entities_.end()) return nullptr;
    const Ring& ring = it->second;
    const uint32_t n = std::min<uint32_t>(ring.count, kPerEntity);
    for (uint32_t i = 0; i < n; ++i) {
        const ActionRecord& r = ring.runs[(ring.count - 1 - i) % kPerEntity];
        if (r.action != 0 && r.start <= time) return &r;
    }
    return nullptr;
}

bool isInWindow(const ActionTimeline& timeline, EntityId e, int tagIndex, NetTime time) {
    const ActionRecord* r = timeline.at(e, time);
    return r && r->def && r->def->inWindow(tagIndex, time - r->start);
}

// ---------------------------------------------------------------- library

ActionLibrary& ActionLibrary::instance() {
    static ActionLibrary library;
    return library;
}

namespace {

size_t actionBytes(const ActionDef& def) {
    size_t bytes = sizeof(ActionDef) + def.clipName.capacity() + def.tracks.capacity() * sizeof(ActionTrack) +
                   def.events.capacity() * sizeof(ActionEventDef) + def.rootMotion.capacity() * sizeof(RootMotionKey) +
                   def.volumes.capacity() * sizeof(ActionVolume);
    return bytes;
}

AssetLoaderSet& actionLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.importedExtension = ".action";  // what the editor compiles the .action source to
            options.kind = AssetType::Action;
            options.optional = true;                 // not compiled yet: no action
            options.label = "actions";
            manager.registerLoader<ActionDef>(
                [](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<ActionDef> {
                    auto def = std::make_shared<ActionDef>();
                    if (!readActionFile(file, *def, error)) return nullptr;
                    ActionLibrary::instance().resolveTags(*def);
                    return def;
                },
                actionBytes, options);
        },
        [](AssetManager& manager) { manager.unregisterLoader<ActionDef>(); });
    return set;
}

}  // namespace

void ActionLibrary::registerLoaders() { actionLoaders().ensure(); }
void ActionLibrary::unregisterLoaders() { actionLoaders().remove(); }

std::shared_ptr<const ActionDef> ActionLibrary::get(uint64_t asset) {
    if (asset == 0) return nullptr;
    actionLoaders().ensure();
    return AssetManager::instance().get<ActionDef>(asset);
}

void ActionLibrary::resolveTags(ActionDef& def) {
    std::lock_guard lock(mutex_);
    def.resolveTags(tags_);
}

void ActionLibrary::add(uint64_t asset, ActionDef def) {
    actionLoaders().ensure();
    {
        std::lock_guard lock(mutex_);
        def.resolveTags(tags_);
        if (std::find(added_.begin(), added_.end(), asset) == added_.end()) added_.push_back(asset);
    }
    AssetManager::instance().put<ActionDef>(asset, std::make_shared<ActionDef>(std::move(def)));
}

void ActionLibrary::setTags(std::vector<std::string> tags) {
    std::vector<uint64_t> added;
    {
        std::lock_guard lock(mutex_);
        if (tags == tags_) return;
        tags_ = std::move(tags);
        added = added_;
    }
    AssetManager& manager = AssetManager::instance();
    // definitions without files are resolved again here; those of files when they are read again
    for (uint64_t asset : added)
        if (const std::shared_ptr<const ActionDef> def = manager.find<ActionDef>(asset).get()) {
            auto copy = std::make_shared<ActionDef>(*def);
            resolveTags(*copy);
            manager.put<ActionDef>(asset, std::move(copy));
        }
    manager.invalidateAll<ActionDef>(false);
}

int ActionLibrary::tagIndex(std::string_view name) const {
    for (size_t i = 0; i < tags_.size(); ++i)
        if (tags_[i] == name) return static_cast<int>(i);
    return -1;
}

void ActionLibrary::clear() { AssetManager::instance().invalidateAll<ActionDef>(false); }

uint64_t ActionLibrary::generation() const { return AssetManager::instance().generation<ActionDef>(); }

void ActionLibrary::poll() { AssetManager::instance().pollChanges(); }

// ---------------------------------------------------------------- volumes where the entity was

bool sweepAt(const ActionRecord& run, uint32_t volumeHash, NetTime p0, NetTime p1, const PositionAt& where,
             std::vector<PlacedCapsule>& out, NetTime& knownTo) {
    knownTo = p0 - 1;
    if (!run.def) return false;
    thread_local std::vector<Capsule> capsules;
    thread_local std::vector<NetTime> phases;
    capsules.clear();
    phases.clear();
    if (!run.def->sweep(volumeHash, p0, p1, capsules, run.aim, &phases)) return false;
    if (capsules.empty()) {
        knownTo = p1;
        return true;
    }
    const float c = std::cos(run.yaw), s = std::sin(run.yaw);
    auto turn = [&](Vec3 v) { return Vec3{v.x * c + v.z * s, v.y, -v.x * s + v.z * c}; };
    for (size_t i = 0; i < capsules.size(); ++i) {
        const NetTime phase = phases[i];
        // the capsule's space: the start (the baked root motion is inside the capsule), or moved so that the root
        // motion's point at this phase is where the entity really was
        WorldPosition base = run.origin;
        WorldPosition at;
        const PositionKnown known = where ? where(run.start + phase, at) : PositionKnown::Never;
        if (known == PositionKnown::Later) return true;
        if (known == PositionKnown::Yes) base = at - turn(run.def->rootMotionAt(phase).position);
        out.push_back({base + turn(capsules[i].a), base + turn(capsules[i].b), capsules[i].radius, phase});
        knownTo = phase;
    }
    return true;
}

// ---------------------------------------------------------------- server

ActionsServerSystem::ActionsServerSystem(MapInstance& instance, const ActionsSettings& settings) : instance_(instance), settings_(settings) {
    const ComponentRegistry& r = instance.world().registry();
    stateId_ = r.idOf(kActionStateName);
    transformId_ = r.idOf(kTransformName);
    playerId_ = r.idOf("MultiEngine.AnimationPlayer");
    eventType_ = registerEvent(instance.world());
    // root motion of actions moves characters (rootMotion.drive): every step of a player's command, every NPC tick
    instance.setMoveDriveProvider(
        [this](const MoveDriveQuery& q, DriveMemo& memo, MoveDrive& drive) { return evaluateDrive(timeline_, q, memo, drive); });
}

ActionsServerSystem::~ActionsServerSystem() { instance_.setMoveDriveProvider({}); }

ActionsServerSystem* ActionsServerSystem::of(MapInstance& instance) { return instance.findSystem<ActionsServerSystem>(); }

PositionKnown ActionsServerSystem::positionAt(EntityId e, NetTime time, WorldPosition& out) const {
    HistoryState st;
    if (!instance_.history().tryGet(e, time, HistoryAxis::Owner, st)) return PositionKnown::Never;
    if (st.time < time) return PositionKnown::Later;  // past the newest sample: its owner's commands are not here yet
    out = st.position;
    return PositionKnown::Yes;
}

NetTime ActionsServerSystem::start(EntityId e, uint64_t action, NetTime at, uint32_t seed, uint32_t param, uint32_t aim) {
    World& world = instance_.world();
    if (stateId_ == kInvalidComponent || !world.alive(e)) return kNoNetTime;
    auto def = ActionLibrary::instance().get(action);
    if (!def) return kNoNetTime;
    const NetTime now = instance_.netNow();
    const NetTime earliest = now - msToNetTime(settings_.maxBackdateMs);
    const NetTime when = at == kNoNetTime ? now : std::clamp(at, earliest, now);
    auto* s = static_cast<ActionState*>(world.add(stateId_, e));
    s->action = action;
    s->start = when;
    s->end = when + def->length;
    s->seed = seed;
    s->param = param;
    s->aim = aim;
    s->interrupted = 0;
    ++s->sequence;
    if (const auto* t = static_cast<const Transform*>(world.get(transformId_, e))) {
        s->origin = t->position;
        s->yaw = yawOfRotation(t->rotation);
    }
    timeline_.record(e, *s);
    seen_[e] = {s->sequence, s->end, true, when - 1};
    ++starts_;
    driveAnimation(world, e, *s, def.get());
    return when;
}

bool ActionsServerSystem::interrupt(EntityId e, uint8_t reason, NetTime at) {
    World& world = instance_.world();
    auto* s = stateId_ != kInvalidComponent ? static_cast<ActionState*>(world.get(stateId_, e)) : nullptr;
    const NetTime now = instance_.netNow();
    if (!s || s->action == 0) return false;
    // back-dated (an input's time): the run may have ended in the server's now already, but not at that moment
    const NetTime when = at == kNoNetTime ? now : std::clamp(at, s->start, now);
    if (when >= s->end) return false;
    s->end = when;
    s->interrupted = reason ? reason : 1;
    timeline_.record(e, *s);
    seen_[e] = {s->sequence, s->end, true, seen_[e].eventsTo};
    ++interrupts_;
#ifdef ME_ACTIONS_ANIMATION
    endClip(world, playerId_, e, *s, instance_.tickRate());
#endif
    return true;
}

void ActionsServerSystem::driveAnimation(World& world, EntityId e, const ActionState& s, const ActionDef* def) {
#ifdef ME_ACTIONS_ANIMATION
    if (def) playClip(world, playerId_, e, s, *def, instance_.tickRate());
#else
    (void)world, (void)e, (void)s, (void)def;
#endif
}

void ActionsServerSystem::update(World& world, float) {
    if (stateId_ == kInvalidComponent) return;
    const auto started = std::chrono::steady_clock::now();
    const NetTime now = instance_.netNow();
    ActionLibrary& library = ActionLibrary::instance();
    library.poll();
    world.forEachWith(stateId_, [&](EntityId e, void* data) {
        auto& s = *static_cast<ActionState*>(data);
        Seen& seen = seen_[e];
        if (!seen.known || seen.sequence != s.sequence || seen.end != s.end) {
            // game code wrote the component itself: the timeline (and the clip) follow
            const bool started = !seen.known || seen.sequence != s.sequence;
            seen = {s.sequence, s.end, true, !seen.known ? kNoNetTime : started ? s.start - 1 : seen.eventsTo};
            timeline_.record(e, s);
            if (started && s.action) driveAnimation(world, e, s, library.get(s.action).get());
        }
        if (s.action == 0) return;
        // server events whose moment passed in this tick (a back-dated start: the ones already behind, at once)
        const NetTime from = std::max(seen.eventsTo != kNoNetTime ? seen.eventsTo : lastNow_, s.start - 1);
        const NetTime to = std::min(now, s.end);
        if (to <= from) return;
        seen.eventsTo = to;
        auto def = library.get(s.action);
        if (!def) return;
        def->eventsBetween(from - s.start, to - s.start, [&](const ActionEventDef& ev) {
            if (!ev.server) return;
            emitEvent(world, eventType_, e, s, ev, false);
            ++events_;
        });
    });
    if (seen_.size() > world.entitiesWith(stateId_).size() + 64)
        std::erase_if(seen_, [&](const auto& kv) {
            if (world.has(stateId_, kv.first)) return false;
            timeline_.forget(kv.first);
            return true;
        });
    lastNow_ = now;
    ms_ = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
}

void ActionsServerSystem::describe(json& out) const {
    nlohmann::json values = nlohmann::json::array();
    values.push_back({"entities with actions", timeline_.size()});
    values.push_back({"starts", starts_});
    values.push_back({"interruptions", interrupts_});
    values.push_back({"server events", events_});
    values.push_back({"ms per tick", ms_});
    out["actions"] = {{"title", "Actions"}, {"values", std::move(values)}};
}

// ---------------------------------------------------------------- client

ActionsClientSystem::ActionsClientSystem(ClientHost& client) : client_(client) {
    const ComponentRegistry& r = client.world().registry();
    stateId_ = r.idOf(kActionStateName);
    playerId_ = r.idOf("MultiEngine.AnimationPlayer");
#ifdef ME_ACTIONS_ANIMATION
    aimId_ = r.idOf(me::kAnimationAimName);
#endif
    eventType_ = registerEvent(client.world());
    client.enableRealtime();
    // a group whose member is in a window of its action is not slowed down (the window would stretch on screen)
    client.setGroupBusy([this](uint32_t, std::span<const EntityId> members) {
        for (EntityId e : members) {
            const NetTime view = client_.viewTime(e);
            const ActionRecord* r = timeline_.at(e, view);
            if (r && r->def && r->def->anyWindow(view - r->start)) return true;
        }
        return false;
    });
    // the own character's predicted steps: what the server's steps will do with the same timeline
    client.setMoveDriveProvider(
        [this](const MoveDriveQuery& q, DriveMemo& memo, MoveDrive& drive) { return evaluateDrive(timeline_, q, memo, drive); });
}

ActionsClientSystem::~ActionsClientSystem() {
    client_.setGroupBusy({});
    client_.setMoveDriveProvider({});
}

ActionsClientSystem* ActionsClientSystem::of(ClientHost& client) { return client.findSystem<ActionsClientSystem>(); }

NetTime ActionsClientSystem::viewTime(EntityId e) const { return client_.viewTime(e); }

PositionKnown ActionsClientSystem::positionAt(EntityId e, NetTime time, WorldPosition& out) const {
    auto it = shown_.find(e);
    if (it == shown_.end() || it->second.count == 0) return PositionKnown::Never;
    const Shown& s = it->second;
    const uint32_t n = std::min<uint32_t>(s.count, Shown::kFrames);
    auto slot = [&](uint32_t k) { return (s.count - n + k) % Shown::kFrames; };  // the k-th oldest
    if (time > s.time[slot(n - 1)]) return PositionKnown::Later;
    uint32_t lo = 0, hi = n;  // lo: the first frame after `time`
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (s.time[slot(mid)] <= time) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) {
        out = s.position[slot(0)];
        return PositionKnown::Yes;
    }
    const uint32_t a = slot(lo - 1);
    if (lo == n || s.time[a] == time) {
        out = s.position[a];
        return PositionKnown::Yes;
    }
    const uint32_t b = slot(lo);
    const float f = static_cast<float>(static_cast<double>(time - s.time[a]) / static_cast<double>(s.time[b] - s.time[a]));
    out = s.position[a] + (s.position[b] - s.position[a]) * f;
    return PositionKnown::Yes;
}

// Where each entity with a run of the last second is shown, at the time it is shown at: others this frame (their
// interpolation time is already set), the own character too (the client predicts it before the systems, for netNow()),
// its other own entities the previous frame (systems and game code that move them may still run after this one, so their
// pose now is the one shown at the previous netNow()).
void ActionsClientSystem::recordShown(World& world) {
    const NetTime previousNow = shownNow_;
    shownNow_ = client_.netNow();
    for (const auto& [e, seen] : seen_) {
        if (seen.action == 0) continue;
        const bool character = e == client_.predictedEntity();
        const bool own = !character && client_.owns(e);
        if (own && previousNow == 0) continue;
        const NetTime view = character ? shownNow_ : own ? previousNow : viewTime(e);
        if (view - seen.end > kNetSecond) continue;
        Transform t;
        if (!client_.sampleTransform(e, t)) continue;
        Shown& s = shown_[e];
        if (s.count > 0 && view <= s.time[(s.count - 1) % Shown::kFrames]) continue;  // its view time stood still
        const uint32_t slot = s.count % Shown::kFrames;
        s.time[slot] = view;
        s.position[slot] = t.position;
        ++s.count;
    }
    std::erase_if(shown_, [&](const auto& kv) {
        auto it = seen_.find(kv.first);
        if (it == seen_.end() || !world.alive(kv.first)) return true;
        const Shown& s = kv.second;
        return s.count == 0 || viewTime(kv.first) - s.time[(s.count - 1) % Shown::kFrames] > 2 * kNetSecond;
    });
}

NetTime ActionsClientSystem::predictStart(EntityId e, uint64_t action, NetTime at, uint32_t seed, uint32_t param, uint32_t aim) {
    World& world = client_.world();
    auto def = ActionLibrary::instance().get(action);
    if (!def || !world.alive(e)) return kNoNetTime;
    const NetTime when = at == kNoNetTime ? client_.netNow() : at;
    Prediction p;
    p.entity = e;
    // based on what the server sent last (or the previous prediction)
    for (const Prediction& q : predictions_)
        if (q.entity == e) p.state = q.state;
    if (p.state.action == 0)
        if (const auto* s = stateId_ != kInvalidComponent ? static_cast<const ActionState*>(world.get(stateId_, e)) : nullptr) p.state = *s;
    p.state.action = action;
    p.state.start = when;
    p.state.end = when + def->length;
    p.state.seed = seed;
    p.state.param = param;
    p.state.aim = aim;
    p.state.interrupted = 0;
    ++p.state.sequence;
    if (const auto* t = world.get<Transform>(e)) {
        p.state.origin = t->position;
        p.state.yaw = yawOfRotation(t->rotation);
    }
    p.madeAt = client_.clientTime();
    std::erase_if(predictions_, [&](const Prediction& q) { return q.entity == e; });
    predictions_.push_back(p);
    ++stats_.predicted;
    applyState(world, e, p.state, true);
    return when;
}

void ActionsClientSystem::predictInterrupt(EntityId e, uint8_t reason, NetTime at) {
    bool pending = false;
    for (Prediction& p : predictions_)
        if (p.entity == e) {
            pending = true;
            if (at >= p.state.end) continue;
            p.state.end = std::max(at, p.state.start);
            p.state.interrupted = reason ? reason : 1;
            timeline_.record(e, p.state);
#ifdef ME_ACTIONS_ANIMATION
            endClip(client_.world(), playerId_, e, p.state, client_.tickRate());
#endif
        }
    if (pending) return;
    // the server confirmed the start already: cut its run short here; the server's state keeps the old end until its
    // own interruption arrives (Seen is left as it is, so that state does not re-apply the old end meanwhile)
    World& world = client_.world();
    const auto* s = stateId_ != kInvalidComponent ? static_cast<const ActionState*>(world.get(stateId_, e)) : nullptr;
    if (!s || s->action == 0 || at >= s->end) return;
    ActionState cut = *s;
    cut.end = std::max(at, cut.start);
    cut.interrupted = reason ? reason : 1;
    timeline_.record(e, cut);
#ifdef ME_ACTIONS_ANIMATION
    endClip(world, playerId_, e, cut, client_.tickRate());
#endif
}

void ActionsClientSystem::applyState(World& world, EntityId e, const ActionState& s, bool predicted, bool replayClip) {
    timeline_.record(e, s);
    Seen& seen = seen_[e];
    const bool sameRun = seen.action == s.action && seen.start == s.start;
    // events: from the moment this client learned of the run, at most a short while back (a late start enters at the
    // right phase; what is long past is not played any more)
    if (!sameRun) seen.evaluatedTo = std::max(s.start - 1, viewTime(e) - 150 * kNetMillisecond);
    seen.sequence = s.sequence;
    seen.action = s.action;
    seen.start = s.start;
    seen.end = s.end;
    seen.predicted = predicted;
#ifdef ME_ACTIONS_ANIMATION
    // a rejected prediction played its own clip over the server's (the AnimationPlayer it replicated does not change
    // again): the server's run plays its clip here again (E25)
    if (!sameRun && (predicted || replayClip))
        if (auto def = ActionLibrary::instance().get(s.action)) playClip(world, playerId_, e, s, *def, client_.tickRate());
    if (sameRun && predicted) endClip(world, playerId_, e, s, client_.tickRate());
#else
    (void)world;
    (void)replayClip;
#endif
}

void ActionsClientSystem::update(World& world, float) {
    if (stateId_ == kInvalidComponent) return;
    ActionLibrary::instance().poll();
    // the server's state: confirms or replaces the owner's predictions
    const double rtt = client_.clockSynced() ? client_.clock().rttMs() * 1e-3 : 0.3;
    world.forEachWith(stateId_, [&](EntityId e, const void* data) {
        const auto& s = *static_cast<const ActionState*>(data);
        auto pred = std::find_if(predictions_.begin(), predictions_.end(), [&](const Prediction& p) { return p.entity == e; });
        bool rejected = false;
        if (pred != predictions_.end()) {
            if (s.action == pred->state.action && s.start == pred->state.start) {
                ++stats_.confirmed;
                predictions_.erase(pred);
            } else if (s.action == pred->state.action && s.sequence >= pred->state.sequence && std::llabs(s.start - pred->state.start) < kNetSecond) {
                ++stats_.corrected;  // the server moved the start (clamped): its phase from now on
                predictions_.erase(pred);
            } else if ((s.action != pred->state.action && s.sequence >= pred->state.sequence) ||
                       client_.clientTime() - pred->madeAt > rtt * 1.5 + 0.15) {
                // the server did not start it (it started something else since, e.g. a reaction or a death, or nothing
                // came in time): what it has stands
                ++stats_.rejected;
                timeline_.erase(e, pred->state.start, pred->state.action);
                predictions_.erase(pred);
                seen_[e] = Seen{};
                rejected = true;
            } else {
                return;  // still waiting: the prediction stands
            }
        }
        const Seen& seen = seen_[e];
        if (seen.action != s.action || seen.start != s.start || seen.end != s.end || seen.sequence != s.sequence)
            applyState(world, e, s, false, rejected);
    });
    // events on the time axis each entity is shown on
    ActionLibrary& library = ActionLibrary::instance();
    for (auto& [e, seen] : seen_) {
        if (seen.action == 0) continue;
        const NetTime view = viewTime(e);
        const NetTime to = std::min(view, seen.end);
        if (to <= seen.evaluatedTo) continue;
        auto def = library.get(seen.action);
        if (def) {
            ActionState s;
            s.action = seen.action;
            s.start = seen.start;
            const ActionState* live = stateId_ != kInvalidComponent ? static_cast<const ActionState*>(world.get(stateId_, e)) : nullptr;
            for (const Prediction& p : predictions_)
                if (p.entity == e) live = &p.state;
            if (live) s = *live;
            def->eventsBetween(seen.evaluatedTo - seen.start, to - seen.start, [&](const ActionEventDef& ev) {
                emitEvent(world, eventType_, e, s, ev, seen.predicted);
                ++stats_.events;
            });
        }
        seen.evaluatedTo = to;
    }
    std::erase_if(seen_, [&](const auto& kv) {
        if (world.alive(kv.first)) return false;
        timeline_.forget(kv.first);
        return true;
    });
    recordShown(world);
    aimPoses(world);
}

// The aim of the run each entity is shown in (its view time): its pose turns the way its volumes turn on the server.
void ActionsClientSystem::aimPoses(World& world) {
#ifdef ME_ACTIONS_ANIMATION
    if (aimId_ == kInvalidComponent) return;
    world.forEachWith(aimId_, [](EntityId, void* data) {
        auto& a = *static_cast<me::AnimationAim*>(data);
        a.pitch = a.yaw = 0.0f;
    });
    for (const auto& [e, seen] : seen_) {
        if (seen.action == 0) continue;
        const NetTime view = viewTime(e);
        const ActionRecord* run = timeline_.at(e, view);
        if (!run || !run->def || !run->def->aim.enabled || run->aim == 0) continue;
        const ActionAim& aim = run->def->aim;
        float pitch = 0.0f, yaw = 0.0f;
        aim.anglesAt(run->aim, view - run->start, pitch, yaw);
        if (pitch == 0.0f && yaw == 0.0f) continue;
        auto* a = static_cast<me::AnimationAim*>(world.has(aimId_, e) ? world.get(aimId_, e) : world.add(aimId_, e));
        if (!a) continue;
        for (int i = 0; i < me::AnimationAim::kBones; ++i) {
            const bool used = i < aim.bones();
            (&a->bone0)[i] = used ? me::anim::nameHash(aim.chain[static_cast<size_t>(i)]) : 0u;
            (&a->weight0)[i] = used ? aim.weights[i] : 0.0f;
        }
        a->pitch = pitch;
        a->yaw = yaw;
    }
#else
    (void)world;
#endif
}

}  // namespace me::actions
