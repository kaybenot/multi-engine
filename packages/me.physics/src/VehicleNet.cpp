#include "VehicleNet.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Vehicles.h"
#include "me/core/Hash.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"

namespace me {

namespace {

constexpr uint32_t kExtensionId = fnv1a32(kVehicleExtension);
constexpr size_t kStepsPerMessage = 12;  // each step goes out in several messages: a lost one costs nothing
constexpr size_t kMostSteps = 180;       // kept without an answer (3 s)
constexpr double kBuffer = 2.0;          // steps that should wait at the server when it takes the next ones
constexpr int kMostStepsPerFrame = 8;

struct VehicleIds {
    VehicleIds() = default;
    explicit VehicleIds(const ComponentRegistry& r) : vehicle(r.idOf(kVehicleName)), wheel(r.idOf(kVehicleWheelName)), transform(r.idOf(kTransformName)), attachment(r.idOf(kAttachmentName)) {}
    ComponentId vehicle = kInvalidComponent, wheel = kInvalidComponent, transform = kInvalidComponent, attachment = kInvalidComponent;
};

float unit(float v, float low) { return std::isfinite(v) ? std::clamp(v, low, 1.0f) : 0.0f; }
uint32_t code(float v, float low, int levels) { return static_cast<uint32_t>(std::lround((unit(v, low) - low) * static_cast<float>(levels))); }
float decode(uint64_t c, float low, int levels) { return std::min(1.0f, low + static_cast<float>(c) / static_cast<float>(levels)); }
// Signed controls: 127 / 511 levels on each side of an exact 0.
constexpr int kThrottleLevels = 127, kSteerLevels = 511, kPedalLevels = 15;

bool newer(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) > 0; }  // (the numbers may wrap around)

float turnBetween(const Quat& a, const Quat& b) {
    const Quat d = a * conjugate(b);
    return 2.0f * std::atan2(std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), std::abs(d.w));
}

void writeVec(BitWriter& w, Vec3 v) {
    w.writeFloat(v.x);
    w.writeFloat(v.y);
    w.writeFloat(v.z);
}
void writePlace(BitWriter& w, const WorldPosition& p) {
    writeVec(w, p);
    writeVec(w, p.rest);
}
Vec3 readVec(BitReader& r) {
    Vec3 v;
    v.x = r.readFloat();
    v.y = r.readFloat();
    v.z = r.readFloat();
    return v;
}
WorldPosition readPlace(BitReader& r) {
    WorldPosition p = readVec(r);
    p.rest = readVec(r);
    return p;
}

}  // namespace

// ---------------------------------------------------------------- what travels

VehicleControls roundControls(const VehicleControls& c) {
    BitWriter w;
    writeControls(w, c);
    BitReader r(w.bytes());
    return readControls(r);
}

void writeControls(BitWriter& w, const VehicleControls& c) {
    w.writeBits(code(c.throttle, -1.0f, kThrottleLevels), 8);
    w.writeBits(code(c.steer, -1.0f, kSteerLevels), 10);
    w.writeBits(code(c.brake, 0.0f, kPedalLevels), 4);
    w.writeBits(code(c.handbrake, 0.0f, kPedalLevels), 4);
    const bool manual = c.clutch != 0.0f || c.gear != 0;
    w.writeBool(manual);
    if (!manual) return;
    w.writeBits(code(c.clutch, 0.0f, kPedalLevels), 4);
    w.writeVarInt(c.gear);
}

VehicleControls readControls(BitReader& r) {
    VehicleControls c;
    c.throttle = decode(r.readBits(8), -1.0f, kThrottleLevels);
    c.steer = decode(r.readBits(10), -1.0f, kSteerLevels);
    c.brake = decode(r.readBits(4), 0.0f, kPedalLevels);
    c.handbrake = decode(r.readBits(4), 0.0f, kPedalLevels);
    if (r.readBool()) {
        c.clutch = decode(r.readBits(4), 0.0f, kPedalLevels);
        c.gear = static_cast<int32_t>(std::clamp<int64_t>(r.readVarInt(), -1, INT32_MAX));
    }
    return c;
}

void writeVehicleState(BitWriter& w, const VehicleSnapshot& s) {
    writePlace(w, s.position);
    for (float q : {s.rotation.x, s.rotation.y, s.rotation.z, s.rotation.w}) w.writeQuantized(q, -1.0f, 1.0f, 18);
    writeVec(w, s.velocity);
    writeVec(w, s.angularVelocity);
    w.writeQuantized(s.steer, -1.0f, 1.0f, 16);
    w.writeQuantized(s.traction, 0.0f, 1.0f, 12);
    w.writeFloat(s.rpm);
    w.writeVarInt(s.gear);
    const bool shifting = s.shifting[0] != 1.0f || s.shifting[1] != 0.0f || s.shifting[2] != 0.0f || s.shifting[3] != 0.0f;
    w.writeBool(shifting);
    if (shifting)
        for (float f : s.shifting) w.writeFloat(f);
    w.writeVarUInt(s.wheelSpeed.size());
    for (float f : s.wheelSpeed) w.writeFloat(f);
    const bool leans = lengthSq(s.lean) > 0.0f;
    w.writeBool(leans);
    if (leans) writeVec(w, s.lean);
}

bool readVehicleState(BitReader& r, VehicleSnapshot& s) {
    s.position = readPlace(r);
    s.rotation.x = r.readQuantized(-1.0f, 1.0f, 18);
    s.rotation.y = r.readQuantized(-1.0f, 1.0f, 18);
    s.rotation.z = r.readQuantized(-1.0f, 1.0f, 18);
    s.rotation.w = r.readQuantized(-1.0f, 1.0f, 18);
    s.rotation = me::normalize(s.rotation);
    s.velocity = readVec(r);
    s.angularVelocity = readVec(r);
    s.steer = r.readQuantized(-1.0f, 1.0f, 16);
    s.traction = r.readQuantized(0.0f, 1.0f, 12);
    s.rpm = r.readFloat();
    s.gear = static_cast<int32_t>(r.readVarInt());
    if (r.readBool()) {
        for (float& f : s.shifting) f = r.readFloat();
    } else {
        s.shifting[0] = 1.0f;
        s.shifting[1] = s.shifting[2] = s.shifting[3] = 0.0f;
    }
    const uint64_t wheels = r.readVarUInt();
    if (!r.ok() || wheels > r.bitsRemaining() / 32) return false;
    s.wheelSpeed.resize(static_cast<size_t>(wheels));
    for (float& f : s.wheelSpeed) f = r.readFloat();
    s.lean = r.readBool() ? readVec(r) : Vec3{};
    return r.ok();
}

// ---------------------------------------------------------------- server

VehicleServer::VehicleServer(MapInstance& instance) : instance_(instance) {
    instance_.setExtensionHandler(kExtensionId, [this](ClientId from, BitReader& r) { receive(from, r); });
}
VehicleServer::~VehicleServer() { instance_.setExtensionHandler(kExtensionId, {}); }

void VehicleServer::receive(ClientId from, BitReader& r) {
    World& world = instance_.world();
    const VehicleIds& ids = resolvedComponents<VehicleIds>(world.registry());
    const uint32_t newest = r.readU32();
    const uint64_t count = r.readVarUInt();
    if (!r.ok()) return;
    Driver& driver = drivers_[from];
    bool any = false;
    for (uint64_t i = 0; i < count && r.ok(); ++i) {
        const auto e = static_cast<EntityId>(r.readVarUInt());
        const uint32_t steps = static_cast<uint32_t>(r.readBits(6));
        // only what this player owns; the rest is read past
        const bool own = r.ok() && ids.vehicle != kInvalidComponent && world.alive(e) && world.owner(e) == from && world.has(ids.vehicle, e);
        Driven* driven = own ? &driver.vehicles[e] : nullptr;
        any |= own;
        VehicleControls c;
        for (uint32_t s = 0; s < steps && r.ok(); ++s) {
            if (s == 0 || !r.readBool()) c = readControls(r);
            const uint32_t number = newest - (steps - 1 - s);
            if (!driven || !r.ok() || (driver.started && static_cast<double>(static_cast<int32_t>(number - static_cast<uint32_t>(std::llround(driver.cursor)))) <= 0.0)) continue;
            driven->steps[number] = c;
        }
        if (driven)
            while (driven->steps.size() > kMostSteps) driven->steps.erase(driven->steps.begin());
    }
    if (!any) return;
    driver.silent = 0.0f;
    if (!driver.started || newer(newest, driver.newest)) driver.newest = newest;
}

void VehicleServer::keepRiders(World& world) {
    const VehicleIds& ids = resolvedComponents<VehicleIds>(world.registry());
    if (ids.vehicle == kInvalidComponent || ids.attachment == kInvalidComponent || (kept_.empty() && world.entitiesWith(ids.vehicle).empty())) return;
    uint64_t moves = 0;  // position and rotation
    const std::vector<FieldDesc>& fields = world.registry().get(ids.transform).fields;
    for (size_t i = 0; i < fields.size(); ++i)
        if (fields[i].name == "position" || fields[i].name == "rotation") moves |= uint64_t{1} << i;
    for (EntityId e : world.entitiesWith(ids.attachment)) {
        const bool keep = ridesVehicle(world, ids.attachment, ids.vehicle, e);
        if (keep && kept_.insert(e).second) instance_.setDrivenFields(e, ids.transform, moves);
        else if (!keep && kept_.erase(e)) instance_.setDrivenFields(e, ids.transform, 0);
    }
    std::erase_if(kept_, [&](EntityId e) {
        if (world.alive(e) && world.has(ids.attachment, e)) return false;
        instance_.setDrivenFields(e, ids.transform, 0);
        return true;
    });
}

void VehicleServer::update(World& world, float dt) {
    keepRiders(world);
    PhysicsWorld* physics = instance_.physics();
    const VehicleIds& ids = resolvedComponents<VehicleIds>(world.registry());
    if (drivers_.empty() || !physics || dt <= 0.0f || ids.vehicle == kInvalidComponent) return;
    const int steps = physics->simulationSteps(dt);
    const double perStep = static_cast<double>(dt) * kCommandRate / steps;
    std::vector<VehicleControls> used(static_cast<size_t>(steps));
    for (auto it = drivers_.begin(); it != drivers_.end();) {
        Driver& driver = it->second;
        driver.silent += dt;
        // Vehicles this player no longer drives: nobody is on the pedals (a handbrake that is on stays on).
        std::erase_if(driver.vehicles, [&](const auto& v) {
            if (world.alive(v.first) && world.owner(v.first) == it->first && world.has(ids.vehicle, v.first)) return false;
            if (world.alive(v.first) && v.second.any)
                if (auto* c = static_cast<Vehicle*>(world.get(ids.vehicle, v.first))) c->throttle = c->steer = c->brake = c->clutch = 0.0f;
            return true;
        });
        if (driver.vehicles.empty()) {
            it = drivers_.erase(it);
            continue;
        }
        // The steps wait here a moment (kBuffer), so that they are there when they are needed. When they keep coming
        // too late, or far too many wait, the simulation takes them from another place.
        const double ahead = perStep * steps + kBuffer;
        const double newest = static_cast<double>(driver.newest);
        const double waiting = newest - driver.cursor - perStep * steps;
        driver.late = driver.started && waiting < 0.0 && driver.silent < 0.5f ? driver.late + dt : 0.0f;
        if (!driver.started || driver.late > 0.5f || waiting > 30.0 || (waiting < -30.0 && driver.silent < 0.5f)) {
            driver.cursor = std::max(0.0, newest - ahead);
            driver.started = true;
            driver.late = 0.0f;
        }
        const double from = driver.cursor;
        driver.cursor += perStep * steps;
        if (std::abs(driver.cursor - std::round(driver.cursor)) < 1.0e-3) driver.cursor = std::round(driver.cursor);
        for (auto& [e, driven] : driver.vehicles) {
            for (int s = 0; s < steps; ++s) {
                // step n covers the time from n - 1 to n
                const auto number = static_cast<uint32_t>(std::ceil(from + perStep * (s + 1) - 1.0e-3));
                while (!driven.steps.empty() && driven.steps.begin()->first <= number) {
                    driven.last = driven.steps.begin()->second;  // a missing one: the one before goes on
                    driven.any = true;
                    driven.steps.erase(driven.steps.begin());
                }
                used[static_cast<size_t>(s)] = driven.last;
            }
            if (!driven.any) continue;
            if (driver.silent > 1.0f) {  // the connection hangs: off the pedals
                driven.last.throttle = 0.0f;
                for (VehicleControls& c : used) c.throttle = 0.0f;
            }
            physics->setVehicleControls(e, used);
            auto* c = static_cast<Vehicle*>(world.get(ids.vehicle, e));
            c->throttle = used.back().throttle;
            c->steer = used.back().steer;
            c->brake = used.back().brake;
            c->handbrake = used.back().handbrake;
            c->clutch = used.back().clutch;
            c->gear = used.back().gear;
        }
        ++it;
    }
}

void VehicleServer::afterSimulation(World& world, float dt) {
    PhysicsWorld* physics = instance_.physics();
    if (drivers_.empty() || !physics || dt <= 0.0f) return;
    for (auto& [client, driver] : drivers_) {
        if (!driver.started) continue;
        BitWriter w;
        const double step = std::round(driver.cursor);
        w.writeU32(instance_.currentTick());
        w.writeU32(static_cast<uint32_t>(step));
        w.writeVarInt(static_cast<int64_t>(std::lround(std::clamp(static_cast<double>(driver.newest) - driver.cursor, -1000.0, 1000.0) * 4.0)));
        BitWriter states;
        uint64_t count = 0;
        for (auto& [e, driven] : driver.vehicles) {
            VehicleSnapshot s;
            if (!driven.any || !world.alive(e) || !physics->vehicleSnapshot(e, s)) continue;
            // (a simulation rate that does not divide into steps: where it is when the step ends)
            s.position = s.position + s.velocity * static_cast<float>((step - driver.cursor) / kCommandRate);
            BitWriter one;
            one.writeVarUInt(e);
            writeVehicleState(one, s);
            // standing still: said a few times, then only now and then
            const std::span<const uint8_t> bytes = one.bytes();
            const bool same = bytes.size() == driven.sent.size() && std::memcmp(bytes.data(), driven.sent.data(), bytes.size()) == 0;
            driven.repeats = same ? driven.repeats + 1 : 0;
            if (driven.repeats > 5 && driven.repeats % 20 != 0) continue;
            driven.sent.assign(bytes.begin(), bytes.end());
            states.append(one);
            ++count;
        }
        w.writeVarUInt(count);
        w.append(states);
        instance_.sendExtension(client, kExtensionId, w.bytes(), false);
    }
}

// ---------------------------------------------------------------- client

VehicleClient::VehicleClient(ClientHost& client) : client_(client) {
    client_.setExtensionHandler(kExtensionId, [this](BitReader& r) { receive(r); });
}
VehicleClient::~VehicleClient() { client_.setExtensionHandler(kExtensionId, {}); }

void VehicleClient::receive(BitReader& r) {
    Answer a;
    a.tick = r.readU32();
    a.step = r.readU32();
    const float waiting = static_cast<float>(r.readVarInt()) / 4.0f;
    const uint64_t count = r.readVarUInt();
    if (!r.ok() || (answered_ && !newer(a.tick, lastTick_))) return;  // unreliable: an older one may come after a newer one
    for (uint64_t i = 0; i < count; ++i) {
        const auto e = static_cast<EntityId>(r.readVarUInt());
        VehicleSnapshot s;
        if (!readVehicleState(r, s)) return;
        a.states.emplace_back(e, std::move(s));
    }
    a.pending = true;
    answer_ = std::move(a);
    lastTick_ = answer_.tick;
    answered_ = true;
    stats_.waiting = waiting;
    leastWaiting_ = std::min(leastWaiting_ + 0.1f, waiting);  // (the bad ones count for a second or two)
}

void VehicleClient::reset() {
    for (auto& [e, own] : vehicles_) client_.showFromServer(e);
    vehicles_.clear();
    answer_ = {};
    answered_ = false;
    accumulator_ = 0.0;
    leastWaiting_ = static_cast<float>(kBuffer);
}

void VehicleClient::findOwn(World& world) {
    const VehicleIds& ids = resolvedComponents<VehicleIds>(world.registry());
    for (auto& [e, own] : vehicles_) own.seen = false;
    if (ids.vehicle != kInvalidComponent)
        for (EntityId e : world.entitiesWith(ids.vehicle))
            if (client_.owns(e) && world.has(ids.transform, e)) vehicles_[e].seen = true;
    for (auto it = vehicles_.begin(); it != vehicles_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        client_.showFromServer(it->first);
        it = vehicles_.erase(it);
    }
}

void VehicleClient::simulate(const std::vector<std::pair<EntityId, Step*>>& steps) {
    PhysicsWorld& physics = *client_.physics();
    const int parts = physics.simulationSteps(kCommandDt);
    for (int i = 0; i < parts; ++i) {
        for (const auto& [e, step] : steps) physics.setVehicleControls(e, std::span<const VehicleControls>(&step->controls, 1));
        physics.stepVehicles(kCommandDt / static_cast<float>(parts));
    }
    for (const auto& [e, step] : steps) {
        step->simulated = physics.vehicleSnapshot(e, step->after);
        if (!step->simulated) continue;
        Own& own = vehicles_[e];
        own.previousPosition = own.position;
        own.previousRotation = own.rotation;
        own.position = step->after.position;
        own.rotation = step->after.rotation;
    }
}

void VehicleClient::reconcile(World& world) {
    if (!answer_.pending) return;
    PhysicsWorld& physics = *client_.physics();
    answer_.pending = false;
    const ClientSettings& settings = client_.settings();
    const uint32_t step = answer_.step;
    confirmed_ = step;
    if (newer(step, next_ - 1)) return;  // the server is ahead of the steps made here: it will wait for them again (VehicleServer::update)

    // The states that differ from what was predicted for that step.
    bool wrong = false;
    float error = 0.0f;
    for (auto& [e, state] : answer_.states) {
        const auto it = vehicles_.find(e);
        if (it == vehicles_.end() || !physics.hasVehicle(e)) continue;
        const Step* mine = nullptr;
        for (const Step& s : it->second.steps)
            if (s.number == step) mine = &s;
        if (!mine || !mine->simulated) {
            wrong = true;
            continue;
        }
        const float distance = std::sqrt(distanceSq(mine->after.position, state.position));
        const bool differs = distance > settings.correctionThreshold || turnBetween(mine->after.rotation, state.rotation) > 0.01f ||
                             distanceSq(mine->after.velocity, state.velocity) > 0.1f * 0.1f ||
                             distanceSq(mine->after.angularVelocity, state.angularVelocity) > 0.1f * 0.1f;
        if (differs) {
            wrong = true;
            error = std::max(error, distance);
        } else {
            ++stats_.confirmed;
        }
    }
    if (wrong) {
        // Back to that step with everything driven here, the server's states where there are any, and forward again.
        struct Before {
            WorldPosition position;
            Quat rotation;
        };
        std::map<EntityId, Before> shown;
        bool corrected = false;
        for (auto& [e, own] : vehicles_) {
            if (!physics.hasVehicle(e)) continue;
            Step* mine = nullptr;
            for (Step& s : own.steps)
                if (s.number == step) mine = &s;
            const auto state = std::find_if(answer_.states.begin(), answer_.states.end(), [id = e](const auto& s) { return s.first == id; });
            if (state == answer_.states.end() && !(mine && mine->simulated)) continue;
            VehicleSnapshot s = state != answer_.states.end() ? state->second : mine->after;
            if (mine && mine->simulated) s.solver = mine->after.solver;
            if (own.simulated) {
                shown[e] = {own.position + own.offset, me::normalize(own.turned * own.rotation)};
                corrected = true;
            } else {  // from now on this client simulates it: it moves on from where it is shown
                Transform t;
                if (client_.sampleTransform(e, t)) shown[e] = {t.position, me::normalize(t.rotation)};
                own.simulated = true;
            }
            physics.setVehicleSnapshot(e, s);
            own.position = own.previousPosition = s.position;
            own.rotation = own.previousRotation = s.rotation;
            if (mine) {
                mine->after = s;
                mine->simulated = true;
            }
        }
        // (no further back than the steps that are kept: an answer may be very old)
        const uint32_t oldest = next_ - static_cast<uint32_t>(kMostSteps);
        for (uint32_t n = newer(oldest, step) ? oldest : step + 1; !newer(n, next_ - 1); ++n) {
            std::vector<std::pair<EntityId, Step*>> again;
            for (auto& [e, own] : vehicles_)
                if (own.simulated)
                    for (Step& s : own.steps)
                        if (s.number == n) again.emplace_back(e, &s);
            simulate(again);
        }
        for (const auto& [e, before] : shown) {
            Own& own = vehicles_[e];
            own.offset = before.position - own.position;
            own.turned = me::normalize(before.rotation * conjugate(own.rotation));
            if (lengthSq(own.offset) > settings.snapDistance * settings.snapDistance) {  // placed somewhere else: there at once
                own.offset = {};
                own.turned = {};
            }
        }
        if (corrected) {
            ++stats_.corrections;
            stats_.lastError = error;
            stats_.largestError = std::max(stats_.largestError, error);
        }
    }
    for (auto& [e, own] : vehicles_)
        while (!own.steps.empty() && newer(step, own.steps.front().number)) own.steps.pop_front();
    (void)world;
}

void VehicleClient::update(World& world, float dt) {
    if (client_.epoch() != epoch_) {  // another map instance: other ticks, other vehicles
        epoch_ = client_.epoch();
        reset();
    }
    PhysicsWorld* physics = client_.physics();
    if (!physics) return;
    findOwn(world);
    const VehicleIds& ids = resolvedComponents<VehicleIds>(world.registry());
    const bool predict = client_.settings().predictCharacter;
    predicted_.clear();
    if (predict)
        for (const auto& [e, own] : vehicles_) predicted_.push_back(e);
    physics->predictVehicles(predicted_);
    if (vehicles_.empty()) {
        answer_.pending = false;
        accumulator_ = 0.0;
    } else if (!client_.serverPaused()) {
        if (predict) physics->beginVehicleSteps(world);
        if (predict) reconcile(world);
        else if (answer_.pending) confirmed_ = answer_.step, answer_.pending = false;

        // A few percent faster while the steps come late to the server, slower while too many wait there.
        const double pace = leastWaiting_ < 0.5f ? 1.04 : leastWaiting_ > 3.0f ? 0.98 : 1.0;
        accumulator_ += static_cast<double>(dt) * client_.serverTimeScale() * pace;
        int made = 0;
        while (accumulator_ >= kCommandDt && made < kMostStepsPerFrame) {
            accumulator_ -= kCommandDt;
            const uint32_t number = next_++;
            std::vector<std::pair<EntityId, Step*>> now;
            for (auto& [e, own] : vehicles_) {
                Step s;
                s.number = number;
                s.controls = roundControls(controlsOf(*static_cast<const Vehicle*>(world.get(ids.vehicle, e))));
                own.steps.push_back(std::move(s));
                while (own.steps.size() > kMostSteps) own.steps.pop_front();
                if (own.simulated && physics->hasVehicle(e)) now.emplace_back(e, &own.steps.back());
            }
            if (predict && !now.empty()) simulate(now);
            ++made;
            ++stats_.steps;
        }
        if (made == kMostStepsPerFrame) accumulator_ = 0.0;
        if (predict) physics->endVehicleSteps();
        if (made > 0) send();
    }

    const float alpha = static_cast<float>(std::clamp(accumulator_ / kCommandDt, 0.0, 1.0));
    const float fade = std::exp(-client_.settings().correctionSmoothing * dt);
    for (auto& [e, own] : vehicles_) {
        if (!own.simulated || !physics->hasVehicle(e)) {
            if (own.simulated) own.simulated = false;  // no longer a vehicle that can be simulated (its body changed)
            client_.showFromServer(e);
            continue;
        }
        own.offset = own.offset * fade;
        own.turned = slerp(Quat{}, own.turned, fade);
        const auto* t = static_cast<const Transform*>(world.get(ids.transform, e));
        Transform pose = *t;
        pose.position = lerp(own.previousPosition, own.position, alpha) + own.offset;
        pose.rotation = me::normalize(own.turned * slerp(own.previousRotation, own.rotation, alpha));
        client_.showEntityAt(e, pose);
    }
    physics->showVehicles(world, client_.serverPaused() ? 0.0f : dt, [this](EntityId e, Transform& t) { return client_.sampleTransform(e, t); }, alpha);
}

void VehicleClient::send() {
    BitWriter w;
    w.writeU32(next_ - 1);
    w.writeVarUInt(vehicles_.size());
    for (const auto& [e, own] : vehicles_) {
        size_t count = std::min(own.steps.size(), kStepsPerMessage);
        while (count > 1 && !newer(own.steps[own.steps.size() - count].number, confirmed_)) --count;  // the server has it
        w.writeVarUInt(e);
        w.writeBits(count, 6);
        for (size_t i = own.steps.size() - count; i < own.steps.size(); ++i) {
            if (i > own.steps.size() - count) {
                const bool same = own.steps[i].controls == own.steps[i - 1].controls;
                w.writeBool(same);
                if (same) continue;
            }
            writeControls(w, own.steps[i].controls);
        }
    }
    client_.sendExtension(kExtensionId, w.bytes(), false);
}

}  // namespace me
