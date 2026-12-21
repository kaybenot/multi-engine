// Predicted game code in fixed steps (me/netcode/PredictedState.h): the server's and the client's side.
#include <algorithm>
#include <cmath>

#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me {

using proto::Msg;

namespace {
constexpr int kMaxStepsPerTick = 16;  // a player whose inputs arrive in a burst catches up over a few ticks
}

// ================================================================ server

void MapInstance::predictionSteps(std::vector<PredictionStep>& out) {
    out.clear();
    if (!predicted_.any()) return;
    const NetTime now = netNow();
    const NetTime maxAge = msToNetTime(settings_.maxInputAgeMs);
    for (auto& [id, m] : members_) {
        // the player's predicted entities: owned, with a predicted component (kept up to date here: few per player)
        auto& list = m.predicted;
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [&](const ServerPredicted& p) {
                                      return !world_.alive(p.entity) || world_.owner(p.entity) != id || !predicted_.isPredicted(world_, p.entity);
                                  }),
                   list.end());
        auto it = owned_.find(id);
        if (it != owned_.end())
            for (EntityId e : it->second)
                if (predicted_.isPredicted(world_, e) &&
                    std::none_of(list.begin(), list.end(), [&](const ServerPredicted& p) { return p.entity == e; }))
                    list.push_back({e, predictionStepAt(now) - 1, false});
        const NetTime watermark = m.inputs ? m.inputs->watermark() : kNoNetTime;
        for (ServerPredicted& p : list) {
            for (int n = 0; n < kMaxStepsPerTick; ++n) {
                const int64_t k = p.lastStep + 1;
                const NetTime start = predictionStepStart(k), end = predictionStepStart(k + 1);
                if (start > now) break;  // never ahead of the server's own time
                // every input of the step is here, or waiting longer would exceed the input age limit
                const bool complete = watermark != kNoNetTime && watermark >= end;
                if (!complete && end > now - maxAge) break;
                out.push_back({p.entity, id, k, start, end, false, false});
                p.lastStep = k;  // claimed: predictionStepDone marks the confirmation
            }
        }
    }
}

void MapInstance::predictionStepDone(const PredictionStep& step) {
    Member* m = member(step.owner);
    if (!m) return;
    for (ServerPredicted& p : m->predicted)
        if (p.entity == step.entity) p.ackDue = true;
}

void MapInstance::writePredictionAcks(Member& m, BitWriter& w) {
    for (ServerPredicted& p : m.predicted) {
        if (!p.ackDue || !world_.alive(p.entity)) continue;
        p.ackDue = false;
        predicted_.capture(world_, p.entity, predictionScratch_);
        proto::writeMsg(w, Msg::PredictionAck);
        w.writeVarUInt(p.entity);
        w.writeVarInt(p.lastStep);
        predicted_.write(w, predictionScratch_);
    }
}

bool MapInstance::predictedFor(ClientId client, EntityId e, ComponentId c) const {
    if (!predicted_.any()) return false;
    if (world_.owner(e) != client) return false;
    return predicted_.takesPart(world_, e, c);
}

// ================================================================ client

void ClientHost::predictionSteps(std::vector<PredictionStep>& out) {
    out.clear();
    if (!predictedComponents_.any() || !connected_) return;
    const NetTime now = netNow_;
    if (!clock_.synced()) return;  // steps live on the server's time axis
    // the owned entities with predicted components
    for (auto& p : predictedEntities_) p.seen = false;
    for (ComponentId c : predictedComponents_.predicted())
        for (EntityId e : world_.entitiesWith(c)) {
            if (!owns(e)) continue;
            auto it = std::find_if(predictedEntities_.begin(), predictedEntities_.end(), [&](const ClientPredicted& p) { return p.entity == e; });
            if (it == predictedEntities_.end()) {
                ClientPredicted p;
                p.entity = e;
                p.lastFinal = predictionStepAt(now) - 1;
                predictedComponents_.capture(world_, e, p.finalState);
                predictedEntities_.push_back(std::move(p));
                history_.erase(e);  // shown from the live component from now on
                it = predictedEntities_.end() - 1;
            }
            it->seen = true;
        }
    predictedEntities_.erase(std::remove_if(predictedEntities_.begin(), predictedEntities_.end(), [](const ClientPredicted& p) { return !p.seen; }),
                             predictedEntities_.end());

    for (ClientPredicted& p : predictedEntities_) {
        bool restored = false;
        int64_t replayFrom = -1;
        // 1. the server's confirmation
        if (p.ackPending) {
            p.ackPending = false;
            const int64_t a = p.ackStep;
            ClientPredicted::Record& rec = p.ring[static_cast<size_t>(a % ClientPredicted::kRing)];
            if (a > p.lastFinal) {
                // the server is ahead of this client (it gave up waiting for inputs): take its state
                notePredictionJump(p, p.finalState, p.ackState);
                predictedComponents_.restore(world_, p.entity, p.ackState);
                p.finalState = p.ackState;
                p.lastFinal = a;
                p.confirmed = a;
                restored = true;
                ++predictionStats_.stepCorrections;
            } else if (rec.index == a) {
                if (predictedComponents_.equal(rec.state, p.ackState)) {
                    p.confirmed = a;
                    ++predictionStats_.stepsConfirmed;
                } else {
                    // wrong from step a on: the server's state, then every step after it again
                    const ClientPredicted::Record& last = p.ring[static_cast<size_t>(p.lastFinal % ClientPredicted::kRing)];
                    if (a == p.lastFinal) {
                        notePredictionJump(p, rec.state, p.ackState);
                    } else if (last.index == p.lastFinal) {  // compared once the replay reached the same step
                        p.correctionPending = predictedComponents_.position(last.state, p.correctionPre);
                        p.correctionStep = p.lastFinal;
                    }
                    rec.state = p.ackState;
                    p.finalState = p.ackState;
                    predictedComponents_.restore(world_, p.entity, p.ackState);
                    restored = true;
                    replayFrom = a + 1;
                    p.confirmed = a;
                    ++predictionStats_.stepCorrections;
                }
            }  // else: older than what is kept; a newer confirmation follows
        }
        // 2. the provisional step of the last frame goes (it is run again with this frame's inputs)
        if (!restored && p.provisional) predictedComponents_.restore(world_, p.entity, p.finalState);
        p.provisional = false;
        if (replayFrom >= 0) {
            const int64_t last = p.lastFinal;
            for (int64_t k = replayFrom; k <= last; ++k)
                out.push_back({p.entity, id_, k, predictionStepStart(k), predictionStepStart(k + 1), true, false});
        }
        // 3. steps whose time has passed: final (their inputs are complete); after a long hitch some are skipped
        const int64_t due = predictionStepAt(now) - 1 - p.lastFinal;
        if (due > kMaxStepsPerTick) p.lastFinal += due - kMaxStepsPerTick;
        for (int64_t k = p.lastFinal + 1; predictionStepStart(k + 1) <= now; ++k)
            out.push_back({p.entity, id_, k, predictionStepStart(k), predictionStepStart(k + 1), false, false});
        // 4. the step now in progress, with the inputs so far: shown at once, run again next frame
        const int64_t current = predictionStepAt(now);
        out.push_back({p.entity, id_, current, predictionStepStart(current), predictionStepStart(current + 1), false, true});
    }
}

void ClientHost::notePredictionJump(ClientPredicted& p, std::span<const uint8_t> before, std::span<const uint8_t> after) {
    Vec3 a, b;
    if (!predictedComponents_.position(before, a) || !predictedComponents_.position(after, b)) return;
    addPredictionOffset(p, a - b);
}

void ClientHost::addPredictionOffset(ClientPredicted& p, Vec3 jump) {
    // the visible jump of a correction is blended out: an offset towards the old place that fades
    if (dot(jump, jump) < settings_.snapDistance * settings_.snapDistance) p.offset = p.offset + jump;
    else p.offset = {};  // a teleport: no blend
    predictionStats_.lastError = std::sqrt(dot(jump, jump));
}

void ClientHost::predictionStepDone(const PredictionStep& step) {
    for (ClientPredicted& p : predictedEntities_) {
        if (p.entity != step.entity) continue;
        if (step.provisional) {
            p.provisional = true;
            for (PredictedEvent& ev : predictedEvents_)
                if (ev.key.entity == step.entity && ev.key.step == step.index) ev.seen = false;
            return;
        }
        // a final run (or a run after a correction): what it no longer emits was wrong
        for (size_t i = 0; i < predictedEvents_.size();) {
            PredictedEvent& ev = predictedEvents_[i];
            if (ev.key.entity != step.entity || ev.key.step != step.index) {
                ++i;
                continue;
            }
            if (ev.seen) {
                ev.seen = false;
                ++i;
                continue;
            }
            rejectedEvents_.push_back(ev.key);
            ++predictionStats_.eventsRejected;
            predictedEvents_[i] = predictedEvents_.back();
            predictedEvents_.pop_back();
        }
        predictedComponents_.capture(world_, p.entity, p.finalState);
        ClientPredicted::Record& rec = p.ring[static_cast<size_t>(step.index % ClientPredicted::kRing)];
        rec.index = step.index;
        rec.state = p.finalState;
        if (step.index > p.lastFinal) p.lastFinal = step.index;
        if (step.replay) {
            ++predictionStats_.stepsReplayed;
            Vec3 post;
            if (p.correctionPending && step.index == p.correctionStep && predictedComponents_.position(p.finalState, post)) {
                addPredictionOffset(p, p.correctionPre - post);
                p.correctionPending = false;
            }
        } else {
            ++predictionStats_.stepsRun;
        }
        return;
    }
}

void ClientHost::readPredictionAck(BitReader& r) {
    const EntityId e = static_cast<EntityId>(r.readVarUInt());
    const int64_t step = r.readVarInt();
    if (!r.ok()) return;
    if (!predictedComponents_.read(r, predictionScratch_)) {
        r.fail();
        return;
    }
    for (ClientPredicted& p : predictedEntities_) {
        if (p.entity != e) continue;
        if (p.ackPending && step <= p.ackStep) return;  // unreliable: an older one after a newer one
        if (step <= p.confirmed) return;
        p.ackPending = true;
        p.ackStep = step;
        p.ackState = predictionScratch_;
        return;
    }
}

bool ClientHost::predictionEvent(const PredictionKey& key) {
    for (PredictedEvent& ev : predictedEvents_)
        if (ev.key == key) {
            ev.seen = true;
            return false;
        }
    predictedEvents_.push_back({key, true});
    return true;
}

void ClientHost::takePredictionEffects(std::vector<PredictionKey>& rejected, std::vector<PredictionKey>& confirmed) {
    // events of steps the server confirmed are final
    for (size_t i = 0; i < predictedEvents_.size();) {
        const PredictionKey& k = predictedEvents_[i].key;
        const int64_t c = predictionConfirmed(k.entity);
        const bool gone = std::none_of(predictedEntities_.begin(), predictedEntities_.end(), [&](const ClientPredicted& p) { return p.entity == k.entity; });
        if (k.step <= c || gone) {
            confirmedEvents_.push_back(k);
            ++predictionStats_.eventsConfirmed;
            predictedEvents_[i] = predictedEvents_.back();
            predictedEvents_.pop_back();
        } else {
            ++i;
        }
    }
    rejected.swap(rejectedEvents_);
    confirmed.swap(confirmedEvents_);
    rejectedEvents_.clear();
    confirmedEvents_.clear();
}

NetTime ClientHost::viewTime(EntityId e) const {
    if (e != kInvalidEntity && owns(e)) return netNow_;  // what the player does with its own entities shows at once
    NetTime delay;
    if (clock_.synced() && views_.delayOf(e, classicDelay(), delay)) return netNow_ - delay;  // its group's delay
    return static_cast<NetTime>(renderTick_ * 1e6 / static_cast<double>(tickRate_ ? tickRate_ : 1));
}

void ClientHost::sendExtension(uint32_t extension, std::span<const uint8_t> data, bool reliable) {
    if (!connected_ || data.size() > proto::kMaxExtensionBytes) return;
    BitWriter& w = reliable ? outReliable_ : outUnreliable_;
    proto::writeMsg(w, Msg::ExtensionToServer);
    w.writeU32(extension);
    w.writeBlob(data);
}

void ClientHost::holdEntity(EntityId e, NetTime minimum, NetTime maximum, uint64_t token) {
    if (e == kInvalidEntity || owns(e)) return;
    views_.hold(e, minimum, maximum, token, classicDelay());
}

NetTime ClientHost::classicDelay() const {
    return netNow_ - static_cast<NetTime>(renderTick_ * 1e6 / static_cast<double>(tickRate_ ? tickRate_ : 1));
}

double ClientHost::viewTick(EntityId e) const {
    NetTime delay;
    if (!clock_.synced() || !views_.delayOf(e, classicDelay(), delay)) {
        if (rates_.empty()) return renderTick_;
        const auto rate = rates_.find(e);  // sent less often (far away): further back
        return rate != rates_.end() ? renderTick_ - rate->second.lag : renderTick_;
    }
    return static_cast<double>(netNow_ - delay) * static_cast<double>(tickRate_) / 1e6;
}

void ClientHost::readGroups(BitReader& r) {
    const uint32_t count = static_cast<uint32_t>(r.readVarUInt());
    if (!r.ok() || count > 4096) return r.fail();
    std::vector<ClientGroup> groups(count);
    for (ClientGroup& g : groups) {
        g.id = static_cast<uint32_t>(r.readVarUInt());
        g.tier = static_cast<ViewTier>(r.readU8());
        const uint32_t n = static_cast<uint32_t>(r.readVarUInt());
        if (!r.ok() || n > 65536) return r.fail();
        g.members.resize(n);
        for (EntityId& e : g.members) e = static_cast<EntityId>(r.readVarUInt());
    }
    if (!r.ok()) return;
    enableRealtime();  // the server judges with the delays this client reports
    views_.apply(groups, classicDelay());
}

void ClientHost::updateViews(float dt) {
    if (!clock_.synced()) return;
    // how old the newest state is when it comes: measured on snapshots; without them (nothing moved) and never below
    // it, half the clock's round trip and half a tick (a state waits for the end of its tick on average)
    const NetTime tick = tickToTime(1, tickRate_);
    const double floor = clock_.minRttMs() * 500.0 + static_cast<double>(tick) * 0.5;
    const double age = stateAgeKnown_ ? std::max(stateAge_, floor) : floor;
    const double dev = std::max(stateAgeDev_, clock_.jitterMs() * 500.0);
    views_.update(dt, classicDelay(), age, dev, tick, groupBusy_);
    views_.takeReports([&](uint32_t group, NetTime delay) {
        uint32_t data[2] = {group, static_cast<uint32_t>(std::max<NetTime>(0, delay))};
        recordInput(kInputChannelViewOffset, data, sizeof(data));
    });
}

int64_t ClientHost::predictionConfirmed(EntityId e) const {
    for (const ClientPredicted& p : predictedEntities_)
        if (p.entity == e) return p.confirmed;
    return -1;
}

bool ClientHost::predictionOffset(EntityId e, Vec3& out) const {
    for (const ClientPredicted& p : predictedEntities_)
        if (p.entity == e) {
            out = p.offset;
            return true;
        }
    return false;
}

void ClientHost::decayPredictionOffsets(float dt) {
    const float keep = std::exp(-settings_.correctionSmoothing * dt);
    for (ClientPredicted& p : predictedEntities_) {
        p.offset = p.offset * keep;
        if (dot(p.offset, p.offset) < 1e-8f) p.offset = {};
    }
}

}  // namespace me
