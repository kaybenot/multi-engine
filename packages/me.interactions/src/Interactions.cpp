#include "me/interactions/Interactions.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/core/Json.h"
#include "me/core/Log.h"
#include "me/net/BitStream.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/world/Builtins.h"

#ifdef ME_INTERACTIONS_ACTIONS  // package me.actions is there (CMakeLists.txt): the source's action at the contact
#include "me/actions/Actions.h"
#endif

namespace me::interactions {

using nlohmann::json;

namespace {
enum Record : uint8_t { kPending = 1, kResolved = 2 };

const char* policyName(JudgePolicy p) {
    switch (p) {
        case JudgePolicy::TargetView: return "TargetView";
        case JudgePolicy::SourceView: return "SourceView";
        default: return "ServerTime";
    }
}
JudgePolicy policyOf(const std::string& s) {
    if (s == "SourceView") return JudgePolicy::SourceView;
    if (s == "ServerTime") return JudgePolicy::ServerTime;
    return JudgePolicy::TargetView;
}

int32_t registerResolvedEvent(World& world, const char* name) {
    return world.events().registerType<InteractionResolved>(
        name, {
                  FieldDesc{"Id", offsetof(InteractionResolved, id), 8, FieldKind::UInt},
                  FieldDesc{"Type", offsetof(InteractionResolved, type), 4, FieldKind::UInt},
                  FieldDesc{"Source", offsetof(InteractionResolved, source), 4, FieldKind::UInt},
                  FieldDesc{"Target", offsetof(InteractionResolved, target), 4, FieldKind::UInt},
                  FieldDesc{"Contact", offsetof(InteractionResolved, contact), 8, FieldKind::Int},
                  FieldDesc{"JudgeTime", offsetof(InteractionResolved, judgeTime), 8, FieldKind::Int},
                  FieldDesc{"Judge", offsetof(InteractionResolved, judge), 4, FieldKind::UInt},
                  FieldDesc{"Outcome", offsetof(InteractionResolved, outcome), 4, FieldKind::UInt},
                  FieldDesc{"Reason", offsetof(InteractionResolved, reason), 4, FieldKind::UInt},
                  FieldDesc{"Policy", offsetof(InteractionResolved, policy), 1, FieldKind::UInt},
                  FieldDesc{"InputsComplete", offsetof(InteractionResolved, inputsComplete), 1, FieldKind::UInt},
                  FieldDesc{"Predicted", offsetof(InteractionResolved, predicted), 1, FieldKind::UInt},
                  FieldDesc{"Corrected", offsetof(InteractionResolved, corrected), 1, FieldKind::UInt},
                  FieldDesc{"DataSize", offsetof(InteractionResolved, dataSize), 1, FieldKind::UInt},
                  FieldDesc{"Data", offsetof(InteractionResolved, data), kPayloadBytes, FieldKind::Raw},
                  FieldDesc{"PayloadSize", offsetof(InteractionResolved, payloadSize), 1, FieldKind::UInt},
                  FieldDesc{"Payload", offsetof(InteractionResolved, payload), kPayloadBytes, FieldKind::Raw},
              });
}

InteractionResolved toEvent(const InteractionContext& c, const InteractionResult& r) {
    InteractionResolved e;
    e.id = c.id;
    e.type = c.type;
    e.source = c.source;
    e.target = c.target;
    e.contact = c.contact;
    e.judgeTime = c.judgeTime;
    e.judge = c.judge;
    e.outcome = r.outcome;
    e.reason = r.reason;
    e.policy = static_cast<uint8_t>(c.policy);
    e.inputsComplete = c.inputsComplete ? 1 : 0;
    e.dataSize = r.data.size;
    std::memcpy(e.data, r.data.bytes.data(), kPayloadBytes);
    e.payloadSize = c.payload.size;
    std::memcpy(e.payload, c.payload.bytes.data(), kPayloadBytes);
    return e;
}

void writePayload(BitWriter& w, const Payload& p) {
    w.writeU8(p.size);
    w.writeBytes(p.bytes.data(), p.size);
}
bool readPayload(BitReader& r, Payload& p) {
    p.size = r.readU8();
    if (!r.ok() || p.size > kPayloadBytes) return false;
    return r.readBytes(p.bytes.data(), p.size);
}

void fillActionInfo(InteractionContext& c, const void* timelinePtr) {
#ifdef ME_INTERACTIONS_ACTIONS
    if (!timelinePtr) return;
    const auto& timeline = *static_cast<const actions::ActionTimeline*>(timelinePtr);
    // the run of the source's action that started by the contact: interrupted before or after it
    if (const actions::ActionRecord* run = timeline.startedBy(c.source, c.contact); run && run->interrupted) {
        c.sourceInterrupted = true;
        c.sourceInterruptedAt = run->end;
        c.sourceInterruptedAfterView = run->end > c.contact;  // the judge saw the contact before the interruption
    }
#else
    (void)c, (void)timelinePtr;
#endif
}
}  // namespace

// ---------------------------------------------------------------- settings, wire

void InteractionsSettings::read(const json& j) {
    types.clear();
    projectileTypes.clear();
    if (auto t = j.find("types"); t != j.end() && t->is_array())
        for (const json& tj : *t) {
            InteractionType type;
            type.name = tj.value("name", std::string());
            type.policy = policyOf(tj.value("policy", std::string("TargetView")));
            type.compensationMs = std::clamp(tj.value("compensationMs", 200.0f), 0.0f, 2000.0f);
            type.priority = tj.value("priority", 0);
            type.inputWindowMs = std::clamp(tj.value("inputWindowMs", 500.0f), 0.0f, 2000.0f);
            types.push_back(std::move(type));
        }
    if (auto p = j.find("projectileTypes"); p != j.end() && p->is_array())
        for (const json& pj : *p) projectileTypes.push_back(pj.is_string() ? pj.get<std::string>() : pj.value("name", std::string()));
    jsonRead(j, "logSize", logSize);
    logSize = std::clamp<uint32_t>(logSize, 16, 65536);
}

json InteractionsSettings::write() const {
    json t = json::array();
    for (const InteractionType& type : types)
        t.push_back({{"name", type.name},
                     {"policy", policyName(type.policy)},
                     {"compensationMs", type.compensationMs},
                     {"priority", type.priority},
                     {"inputWindowMs", type.inputWindowMs}});
    json p = json::array();
    for (const std::string& name : projectileTypes) p.push_back({{"name", name}});
    return {{"types", t}, {"projectileTypes", p}, {"logSize", logSize}};
}

void writeContext(BitWriter& w, const InteractionContext& c) {
    w.writeVarUInt(c.id);
    w.writeVarUInt(c.type);
    w.writeU8(static_cast<uint8_t>(c.policy));
    w.writeVarUInt(c.source);
    w.writeVarUInt(c.target);
    w.writeVarInt(c.contact);
    w.writeVarUInt(c.judge);
    w.writeVarUInt(c.group);
    w.writeVarInt(c.judgeTime);
    w.writeVarInt(c.judgeDelay);
    w.writeBool(c.inputsComplete);
    writePayload(w, c.payload);
}

bool readContext(BitReader& r, InteractionContext& c) {
    c.id = r.readVarUInt();
    c.type = static_cast<uint32_t>(r.readVarUInt());
    c.policy = static_cast<JudgePolicy>(r.readU8());
    c.source = static_cast<EntityId>(r.readVarUInt());
    c.target = static_cast<EntityId>(r.readVarUInt());
    c.contact = r.readVarInt();
    c.judge = static_cast<ClientId>(r.readVarUInt());
    c.group = static_cast<uint32_t>(r.readVarUInt());
    c.judgeTime = r.readVarInt();
    c.judgeDelay = r.readVarInt();
    c.inputsComplete = r.readBool();
    return r.ok() && readPayload(r, c.payload);
}

// ================================================================ server

InteractionsServer::InteractionsServer(MapInstance& instance, const InteractionsSettings& settings) : instance_(instance), settings_(settings) {
    resolvedEvent_ = registerResolvedEvent(instance.world(), kInteractionResolvedName);
    log_.reserve(settings_.logSize);
}

InteractionsServer* InteractionsServer::of(MapInstance& instance) { return instance.findSystem<InteractionsServer>(); }

void InteractionsServer::setResolver(uint32_t type, Resolver resolver) {
    if (resolver) resolvers_[type] = std::move(resolver);
    else resolvers_.erase(type);
}

uint64_t InteractionsServer::request(EntityId source, EntityId target, uint32_t type, NetTime contact, std::span<const uint8_t> payload) {
    const InteractionType* t = settings_.type(type);
    World& world = instance_.world();
    if (!t || !world.alive(source) || !world.alive(target)) return 0;
    Pending p;
    InteractionContext& c = p.ctx;
    c.id = nextId_++;
    c.type = type;
    c.policy = t->policy;
    c.source = source;
    c.target = target;
    c.contact = contact;
    c.payload.size = static_cast<uint8_t>(std::min<size_t>(payload.size(), kPayloadBytes));
    if (c.payload.size) std::memcpy(c.payload.bytes.data(), payload.data(), c.payload.size);
    // the judge: the player whose view counts (an AI party has no view: the server's time)
    const EntityId judgeEntity = c.policy == JudgePolicy::TargetView ? target : c.policy == JudgePolicy::SourceView ? source : kInvalidEntity;
    c.judge = judgeEntity != kInvalidEntity ? world.owner(judgeEntity) : kNoClient;
    if (c.judge == kNoClient) c.policy = JudgePolicy::ServerTime;
    if (c.judge != kNoClient) {
        // the other party: the judge saw it with its group's delay
        const EntityId other = judgeEntity == target ? source : target;
        c.group = instance_.groupOf(other);
        if (c.group == 0) c.group = instance_.groupOf(judgeEntity);
        c.judgeTime = instance_.judgeTime(c.judge, c.group, contact);
        c.judgeDelay = c.judgeTime - contact;
    } else {
        c.judgeTime = contact;
    }
    p.deadline = c.judgeTime + msToNetTime(t->compensationMs);
    // the parties belong together while the interaction waits (their history is kept)
    instance_.hintGroup(source, target, static_cast<float>(netTimeToSeconds(p.deadline - instance_.netNow())) + 0.5f);
    sendPending(c);
    if (c.judge != kNoClient) ++stats_.predictedFor;
    pending_.push_back(p);
    ++stats_.requested;
    return c.id;
}

void InteractionsServer::sendPending(const InteractionContext& c) {
    BitWriter w;
    w.writeU8(kPending);
    writeContext(w, c);
    // the judge (it predicts), and everyone who sees a party (they show the contact and wait for the result)
    for (ClientId client : instance_.clients())
        if (client == c.judge || instance_.knows(client, c.source) || instance_.knows(client, c.target))
            instance_.sendExtension(client, kExtensionId, w.bytes(), true);
}

bool InteractionsServer::ready(const Pending& p, NetTime now) const {
    if (p.ctx.judge == kNoClient) return p.ctx.contact <= now;
    const InputBuffer* inputs = instance_.inputs(p.ctx.judge);
    if (!inputs) return now >= p.deadline || !instance_.hasMember(p.ctx.judge);
    return inputs->watermark() >= p.ctx.judgeTime || now >= p.deadline || !instance_.hasMember(p.ctx.judge);
}

void InteractionsServer::complete(Pending& p) {
    InteractionContext& c = p.ctx;
    const InputBuffer* inputs = c.judge != kNoClient ? instance_.inputs(c.judge) : nullptr;
    c.inputsComplete = c.judge == kNoClient || (inputs && inputs->watermark() >= c.judgeTime);
    c.serverSide = true;
    // the parties as the judge saw them: its own entity at its time (the owner's axis), the other one at the contact
    const StateHistory& h = instance_.history();
    const bool sourceIsJudge = c.policy == JudgePolicy::SourceView;
    const bool targetIsJudge = c.policy == JudgePolicy::TargetView;
    c.hasSourceState = h.tryGet(c.source, sourceIsJudge ? c.judgeTime : c.contact, sourceIsJudge ? HistoryAxis::Owner : HistoryAxis::Server, c.sourceState);
    c.hasTargetState = h.tryGet(c.target, targetIsJudge ? c.judgeTime : c.contact, targetIsJudge ? HistoryAxis::Owner : HistoryAxis::Server, c.targetState);
    auto live = [&](EntityId e, HistoryState& s) {  // not recorded (not in a group): where it is now
        if (const auto* t = instance_.world().get<Transform>(e)) {
            s.position = t->position;
            s.rotation = t->rotation;
            s.time = instance_.netNow();
            return true;
        }
        return false;
    };
    if (!c.hasSourceState) c.hasSourceState = live(c.source, c.sourceState);
    if (!c.hasTargetState) c.hasTargetState = live(c.target, c.targetState);
#ifdef ME_INTERACTIONS_ACTIONS
    if (auto* actions = actions::ActionsServerSystem::of(instance_)) fillActionInfo(c, &actions->timeline());
#endif
}

void InteractionsServer::takeReady(std::vector<InteractionContext>& out) {
    out.clear();
    const NetTime now = instance_.netNow();
    for (Pending& p : pending_) {
        if (p.taken || !ready(p, now)) continue;
        complete(p);
        p.taken = true;
        out.push_back(p.ctx);
    }
}

void InteractionsServer::submit(uint64_t id, const InteractionResult& result) {
    for (size_t i = 0; i < pending_.size(); ++i)
        if (pending_[i].ctx.id == id) {
            done_.push_back({pending_[i].ctx, result});
            pending_.erase(pending_.begin() + static_cast<long>(i));
            return;
        }
}

void InteractionsServer::update(World& world, float) {
    const auto started = std::chrono::steady_clock::now();
    const NetTime now = instance_.netNow();
    // the ready ones the managed runner did not take: C++ resolvers (or nothing happened)
    for (size_t i = 0; i < pending_.size();) {
        Pending& p = pending_[i];
        if (!ready(p, now)) {
            ++i;
            continue;
        }
        if (!p.taken) complete(p);
        const InteractionContext ctx = p.ctx;  // (a resolver may ask for more interactions: pending_ grows, `p` is gone)
        InteractionResult r;
        if (auto it = resolvers_.find(ctx.type); it != resolvers_.end()) r = it->second(ctx);
        done_.push_back({ctx, r});
        pending_.erase(pending_.begin() + static_cast<long>(i));
    }
    if (!done_.empty()) apply(world);
    stats_.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
}

void InteractionsServer::apply(World& world) {
    // a fixed order: the moment in the judge's view, the type's priority, source, target, number
    std::sort(done_.begin(), done_.end(), [&](const Done& a, const Done& b) {
        if (a.ctx.judgeTime != b.ctx.judgeTime) return a.ctx.judgeTime < b.ctx.judgeTime;
        const int32_t pa = settings_.type(a.ctx.type) ? settings_.type(a.ctx.type)->priority : 0;
        const int32_t pb = settings_.type(b.ctx.type) ? settings_.type(b.ctx.type)->priority : 0;
        if (pa != pb) return pa > pb;
        if (a.ctx.source != b.ctx.source) return a.ctx.source < b.ctx.source;
        if (a.ctx.target != b.ctx.target) return a.ctx.target < b.ctx.target;
        return a.ctx.id < b.ctx.id;
    });
    const NetTime now = instance_.netNow();
    for (const Done& d : done_) {
        const InteractionResolved ev = toEvent(d.ctx, d.result);
        if (resolvedEvent_ >= 0) world.events().emit(static_cast<uint32_t>(resolvedEvent_), &ev);
        // to everyone who sees a party (and the judge)
        BitWriter w;
        w.writeU8(kResolved);
        writeContext(w, d.ctx);
        w.writeVarUInt(d.result.outcome);
        w.writeVarUInt(d.result.reason);
        writePayload(w, d.result.data);
        for (ClientId c : instance_.clients())
            if (c == d.ctx.judge || instance_.knows(c, d.ctx.source) || instance_.knows(c, d.ctx.target))
                instance_.sendExtension(c, kExtensionId, w.bytes(), true);
        // the log
        LogEntry entry{d.ctx, d.result, now};
        if (log_.size() < settings_.logSize) log_.push_back(entry);
        else log_[logNext_] = entry;
        logNext_ = (logNext_ + 1) % settings_.logSize;
        ++stats_.resolved;
        if (!d.ctx.inputsComplete) ++stats_.atLimit;
        if (d.ctx.judge != kNoClient) instance_.countJudged(d.ctx.judge, !d.ctx.inputsComplete);
    }
    done_.clear();
}

void InteractionsServer::describe(json& out) const {
    nlohmann::json values = nlohmann::json::array();
    values.push_back({"waiting", pending_.size()});
    values.push_back({"requested", stats_.requested});
    values.push_back({"resolved", stats_.resolved});
    values.push_back({"resolved at the limit", stats_.atLimit});
    values.push_back({"ms per tick", stats_.ms});
    out["interactions"] = {{"title", "Interactions"}, {"values", std::move(values)}};
}

// ================================================================ client

InteractionsClient::InteractionsClient(ClientHost& client, const InteractionsSettings& settings) : client_(client), settings_(settings) {
    resolvedEvent_ = registerResolvedEvent(client.world(), kInteractionResolvedName);
    predictedEvent_ = registerResolvedEvent(client.world(), kInteractionPredictedName);
    contactEvent_ = client.world().events().registerType<InteractionContact>(
        kInteractionContactName, {
                                     FieldDesc{"Id", offsetof(InteractionContact, id), 8, FieldKind::UInt},
                                     FieldDesc{"Type", offsetof(InteractionContact, type), 4, FieldKind::UInt},
                                     FieldDesc{"Source", offsetof(InteractionContact, source), 4, FieldKind::UInt},
                                     FieldDesc{"Target", offsetof(InteractionContact, target), 4, FieldKind::UInt},
                                     FieldDesc{"Contact", offsetof(InteractionContact, contact), 8, FieldKind::Int},
                                     FieldDesc{"Judge", offsetof(InteractionContact, judge), 1, FieldKind::UInt},
                                     FieldDesc{"Policy", offsetof(InteractionContact, policy), 1, FieldKind::UInt},
                                 });
    client.enableRealtime();
    client.setExtensionHandler(kExtensionId, [this](BitReader& r) { onMessage(r); });
}

InteractionsClient::~InteractionsClient() { client_.setExtensionHandler(kExtensionId, {}); }

InteractionsClient* InteractionsClient::of(ClientHost& client) { return client.findSystem<InteractionsClient>(); }

void InteractionsClient::setResolver(uint32_t type, Resolver resolver) {
    if (resolver) resolvers_[type] = std::move(resolver);
    else resolvers_.erase(type);
}

void InteractionsClient::onMessage(BitReader& r) {
    const uint8_t record = r.readU8();
    InteractionContext c;
    if (!r.ok() || !readContext(r, c)) return;
    c.serverSide = false;
    if (record == kPending) {
        watched_.push_back({c, false, 0.0, client_.clientTime()});
        if (c.judge != client_.id()) return;
        ++stats_.judged;
        judged_.push_back({c, false, false, {}, client_.clientTime()});
        return;
    }
    if (record != kResolved) return;
    InteractionResult result;
    result.outcome = static_cast<uint32_t>(r.readVarUInt());
    result.reason = static_cast<uint32_t>(r.readVarUInt());
    if (!r.ok() || !readPayload(r, result.data)) return;
    ++stats_.resolved;
    client_.releaseHold(c.id);  // elastic stops waiting for it end (after their minimum)
    // watching: when it came against the moment its contact showed
    if (auto w = std::find_if(watched_.begin(), watched_.end(), [&](const Watched& x) { return x.ctx.id == c.id; }); w != watched_.end()) {
        if (!w->shown) {
            early_.push_back({c.id, client_.clientTime()});  // counted when the contact shows
        } else {
            const double waited = (client_.clientTime() - w->shownAt) * 1000.0;
            stats_.waitedMs += waited;
            if (waited <= netTimeToSeconds(stopMaximum_) * 1000.0) ++stats_.resultWithinStop;
        }
        watched_.erase(w);
    }
    InteractionResolved ev = toEvent(c, result);
    auto it = std::find_if(judged_.begin(), judged_.end(), [&](const Judged& j) { return j.ctx.id == c.id; });
    if (it != judged_.end()) {
        if (it->predicted) {
            if (it->result.outcome == result.outcome) ++stats_.matched;
            else {
                ++stats_.corrected;
                ev.corrected = 1;
            }
        } else {
            ++stats_.late;
        }
        judged_.erase(it);
    }
    if (resolvedEvent_ >= 0) client_.world().events().emit(static_cast<uint32_t>(resolvedEvent_), &ev);
}

void InteractionsClient::complete(InteractionContext& c) {
    // the parties as this client saw them: its own entity now (its time), the other one at the contact as it showed it
    c.inputsComplete = true;
    auto state = [&](EntityId e, NetTime time, HistoryState& out) {
        Transform t;
        if (!client_.sampleTransformAt(e, time, t)) return false;
        out.position = t.position;
        out.rotation = t.rotation;
        out.time = time;
        return true;
    };
    const bool sourceIsJudge = c.policy == JudgePolicy::SourceView;
    const bool targetIsJudge = c.policy == JudgePolicy::TargetView;
    c.hasSourceState = state(c.source, sourceIsJudge ? c.judgeTime : c.contact, c.sourceState);
    c.hasTargetState = state(c.target, targetIsJudge ? c.judgeTime : c.contact, c.targetState);
#ifdef ME_INTERACTIONS_ACTIONS
    if (auto* actions = actions::ActionsClientSystem::of(client_)) fillActionInfo(c, &actions->timeline());
#endif
}

void InteractionsClient::takeReady(std::vector<InteractionContext>& out) {
    out.clear();
    const NetTime now = client_.netNow();
    for (Judged& j : judged_) {
        if (j.predicted || j.taken || now < j.ctx.judgeTime) continue;  // this client has not seen the contact yet
        complete(j.ctx);
        j.taken = true;
        out.push_back(j.ctx);
    }
}

void InteractionsClient::submit(uint64_t id, const InteractionResult& result) {
    for (Judged& j : judged_)
        if (j.ctx.id == id && !j.predicted) predict(client_.world(), j, result);
}

void InteractionsClient::predict(World& world, Judged& j, const InteractionResult& r) {
    j.predicted = true;
    j.result = r;
    ++stats_.predicted;
    InteractionResolved ev = toEvent(j.ctx, r);
    ev.predicted = 1;
    if (predictedEvent_ >= 0) world.events().emit(static_cast<uint32_t>(predictedEvent_), &ev);
}

bool InteractionsClient::predictedOutcome(uint64_t id, uint32_t& outcome) const {
    for (const Judged& j : judged_)
        if (j.ctx.id == id && j.predicted) {
            outcome = j.result.outcome;
            return true;
        }
    return false;
}

void InteractionsClient::stopUntilResolved(std::span<const EntityId> entities, NetTime minimum, NetTime maximum, uint64_t id) {
    for (EntityId e : entities) client_.holdEntity(e, minimum, maximum, id);
    // its result is already here: the stop lasts its minimum only
    if (std::none_of(watched_.begin(), watched_.end(), [&](const Watched& w) { return w.ctx.id == id; })) client_.releaseHold(id);
}

void InteractionsClient::update(World& world, float) {
    const NetTime now = client_.netNow();
    // contacts that show on this screen now: the judge at its own moment, the others when their view of the source
    // reaches the contact
    for (Watched& w : watched_) {
        if (w.shown) continue;
        const bool judge = w.ctx.judge == client_.id();
        const NetTime seen = judge ? now : client_.viewTime(w.ctx.source);
        if (seen < (judge ? w.ctx.judgeTime : w.ctx.contact)) continue;
        w.shown = true;
        w.shownAt = client_.clientTime();
        ++stats_.contactsShown;
        InteractionContact ev;
        ev.id = w.ctx.id;
        ev.type = w.ctx.type;
        ev.source = w.ctx.source;
        ev.target = w.ctx.target;
        ev.contact = w.ctx.contact;
        ev.judge = judge ? 1 : 0;
        ev.policy = static_cast<uint8_t>(w.ctx.policy);
        if (contactEvent_ >= 0) world.events().emit(static_cast<uint32_t>(contactEvent_), &ev);
    }
    // results that came before their contact showed
    for (const Early& e : early_) {
        ++stats_.contactsShown;
        ++stats_.resultBeforeContact;
        (void)e;
    }
    early_.clear();
    std::erase_if(watched_, [&](const Watched& w) { return client_.clientTime() - w.receivedAt > 5.0; });
    for (Judged& j : judged_) {
        if (j.predicted || now < j.ctx.judgeTime) continue;
        if (!j.taken) complete(j.ctx);
        InteractionResult r;
        if (auto it = resolvers_.find(j.ctx.type); it != resolvers_.end()) r = it->second(j.ctx);
        else if (j.taken) continue;  // the managed runner submits it
        predict(world, j, r);
    }
    // a result that never came (the server dropped it): forget after a few seconds
    std::erase_if(judged_, [&](const Judged& j) { return client_.clientTime() - j.receivedAt > 5.0; });
}

}  // namespace me::interactions
