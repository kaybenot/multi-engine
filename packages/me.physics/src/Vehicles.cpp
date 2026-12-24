#include "Vehicles.h"

#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/StateRecorder.h>
#include <Jolt/Physics/Vehicle/MotorcycleController.h>
#include <Jolt/Physics/Vehicle/TrackedVehicleController.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "me/core/Hash.h"
#include "me/world/World.h"

namespace me {

namespace {

const Vec3 kForward{0.0f, 0.0f, -1.0f};
const Vec3 kUp{0.0f, 1.0f, 0.0f};
const Vec3 kRight{1.0f, 0.0f, 0.0f};
constexpr float kPi = 3.14159265f;

JPH::Vec3 toJ(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
Vec3 fromJ(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
#ifdef JPH_DOUBLE_PRECISION
WorldPosition fromJ(JPH::RVec3Arg v) { return WorldPosition::at(v.GetX(), v.GetY(), v.GetZ()); }
#endif
JPH::RVec3 toJR(const WorldPosition& v) { return JPH::RVec3(JPH::Real(v.exactX()), JPH::Real(v.exactY()), JPH::Real(v.exactZ())); }
JPH::Quat toJ(const Quat& q) {
    const Quat n = me::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
Quat fromJ(JPH::QuatArg q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }
Quat turn(Vec3 axis, float angle) {
    const float s = std::sin(angle * 0.5f);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(angle * 0.5f)};
}

// Numbers a game may have got wrong (NaN from a division, a negative radius) never reach Jolt.
float sane(float v, float low, float high, float fallback) { return std::isfinite(v) ? std::clamp(v, low, high) : fallback; }
float atLeast(float v, float low, float fallback) { return sane(v, low, 1.0e9f, fallback); }

VehicleControls clean(const VehicleControls& c) {
    return {sane(c.throttle, -1, 1, 0), sane(c.steer, -1, 1, 0), sane(c.brake, 0, 1, 0), sane(c.handbrake, 0, 1, 0), sane(c.clutch, 0, 1, 0), c.gear};
}

// Whole steps of the network's encoding (VehicleComponents.h): a value that hardly changed is not sent again.
float steps(float v, float perUnit) { return std::round(v * perUnit) / perUnit; }

template <class T>
void addHash(uint64_t& h, const T& value) {
    h = hashCombine(h, fnv1a64(std::string_view(reinterpret_cast<const char*>(&value), sizeof(T))));
}

// Jolt's state streams on a byte array.
class Bytes final : public JPH::StateRecorder {
public:
    explicit Bytes(std::vector<uint8_t>& data) : data_(data) {}
    void WriteBytes(const void* in, size_t n) override {
        const auto* p = static_cast<const uint8_t*>(in);
        data_.insert(data_.end(), p, p + n);
    }
    void ReadBytes(void* out, size_t n) override {
        if (at_ + n > data_.size()) {
            failed_ = true;
            std::memset(out, 0, n);
            return;
        }
        std::memcpy(out, data_.data() + at_, n);
        at_ += n;
    }
    bool IsEOF() const override { return at_ >= data_.size(); }
    bool IsFailed() const override { return failed_; }

private:
    std::vector<uint8_t>& data_;
    size_t at_ = 0;
    bool failed_ = false;
};

// What VehicleTransmission::SaveState writes, in its order.
struct GearBox {
    int32_t gear = 0;
    float state[4] = {};
};

std::vector<float> forwardGears(const Vehicle& v) {
    std::vector<float> out;
    const std::string text(v.gearRatios, strnlen(v.gearRatios, sizeof(v.gearRatios)));
    const char* p = text.c_str();
    while (*p) {
        char* end = nullptr;
        const float ratio = std::strtof(p, &end);
        if (end == p) {
            ++p;  // a separator
            continue;
        }
        if (std::isfinite(ratio) && ratio > 0.0f) out.push_back(ratio);
        p = end;
    }
    if (!out.empty()) return out;
    const uint32_t n = std::clamp(v.gears, 1u, 1000u);
    const float first = atLeast(v.firstGear, 1.0e-3f, 2.66f), top = atLeast(v.topGear, 1.0e-3f, 0.74f);
    for (uint32_t i = 0; i < n; ++i) out.push_back(n == 1 ? first : first * std::pow(top / first, static_cast<float>(i) / static_cast<float>(n - 1)));
    return out;
}

float forwardSpeed(const JPH::Body& body) { return body.GetLinearVelocity().Dot(body.GetRotation() * toJ(kForward)); }

// How much of the vehicle's mass each wheel carries when it stands still: loads a + b x + c z whose sum and balance
// around the center of mass are right. A little regularized, for wheels in one line (a motorcycle).
std::vector<float> wheelLoads(const std::vector<Vec3>& at, Vec3 center, float mass) {
    const size_t n = at.size();
    double m[3][4] = {};
    for (const Vec3& p : at) {
        const double row[3] = {1.0, p.x - center.x, p.z - center.z};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) m[i][j] += row[i] * row[j];
    }
    m[0][3] = mass;
    m[1][1] += 1.0e-6;
    m[2][2] += 1.0e-6;
    for (int i = 0; i < 3; ++i) {
        for (int k = i + 1; k < 3; ++k) {
            const double f = m[k][i] / m[i][i];
            for (int j = i; j < 4; ++j) m[k][j] -= f * m[i][j];
        }
    }
    double s[3];
    for (int i = 2; i >= 0; --i) {
        s[i] = m[i][3];
        for (int j = i + 1; j < 3; ++j) s[i] -= m[i][j] * s[j];
        s[i] /= m[i][i];
    }
    std::vector<float> out(n);
    const float least = 0.2f * mass / static_cast<float>(n);  // a wheel that would carry nothing still needs a spring
    for (size_t i = 0; i < n; ++i) out[i] = std::max(least, static_cast<float>(s[0] + s[1] * (at[i].x - center.x) + s[2] * (at[i].z - center.z)));
    return out;
}

// The left and the right wheel of each axle: opposite sides, about as far forward. -1: none.
struct Axle {
    int left = -1, right = -1;
};
std::vector<Axle> findAxles(const std::vector<Vec3>& at, const std::vector<VehicleWheel>& wheels) {
    std::vector<Axle> out;
    std::vector<char> taken(at.size(), 0);
    for (size_t i = 0; i < at.size(); ++i) {
        if (taken[i]) continue;
        taken[i] = 1;
        int other = -1;
        float best = 0.5f * std::max(wheels[i].radius, 0.05f);
        for (size_t j = i + 1; j < at.size(); ++j) {
            if (taken[j] || (at[i].x < 0.0f) == (at[j].x < 0.0f)) continue;
            const float apart = std::abs(at[i].z - at[j].z);
            if (apart < best) best = apart, other = static_cast<int>(j);
        }
        if (other >= 0) taken[static_cast<size_t>(other)] = 1;
        const int own = static_cast<int>(i);
        out.push_back(at[i].x < 0.0f ? Axle{own, other} : Axle{other, own});
    }
    return out;
}

VehicleKind kindOf(const Vehicle& v) { return v.type <= static_cast<uint32_t>(VehicleKind::Tracked) ? static_cast<VehicleKind>(v.type) : VehicleKind::Wheeled; }

// How far (radians) a motorcycle can turn its wheel at a speed without leaning more than maxLean, as Jolt limits it.
float leanSteer(float wheelBase, float maxLean, float gravity, float speed) {
    const float v2 = speed * speed;
    return v2 > 1.0e-6f ? std::asin(std::min(1.0f, wheelBase * std::tan(maxLean) * gravity / v2)) : kPi;
}
float leanLimit(const Vehicle& v) { return sane(v.maxLean, 0.0f, 1.5f, 0.785f); }

// The rider asks for a bend, the motorcycle leans as far as that bend needs, and its wheel turns only as far as the lean
// it has carries: going from one bend into the other it comes up first. Jolt's own lean follows the forces on the tires,
// which hold a lean that is there: it would come out of a bend, or stop, still leaning for seconds. It remembers which way
// it leans: a client that goes back in time has to put that back too.
class Bike final : public JPH::MotorcycleController {
public:
    using MotorcycleController::MotorcycleController;
    float rate = 2.4f;  // rad/s: thrown from side to side any faster it would lift itself off the ground
    JPH::Vec3 lean() const { return mTargetLean; }
    void setLean(JPH::Vec3 up) { mTargetLean = up; }

protected:
    void PreCollide(float dt, JPH::PhysicsSystem& system) override {
        const JPH::Vec3 before = mTargetLean;
        MotorcycleController::PreCollide(dt, system);  // (turns the wheel as far as maxLean allows)
        if (!mEnableLeanController) return;
        const JPH::Body& body = *mConstraint.GetVehicleBody();
        const JPH::Vec3 up = mConstraint.GetWorldUp(), ahead = body.GetRotation() * mConstraint.GetLocalForward();
        const JPH::Vec3 flat = (ahead - up * ahead.Dot(up)).NormalizedOr(JPH::Vec3::sZero()), left = up.Cross(flat);
        const JPH::Vec3 own = body.GetRotation() * mConstraint.GetLocalUp();
        const float leans = std::atan2(own.Dot(left), own.Dot(up));  // to the left
        const float speed = body.GetLinearVelocity().Dot(ahead);
        const float gravity = std::max(system.GetGravity().Length() * std::abs(body.GetMotionProperties()->GetGravityFactor()), 0.1f);
        const float carries = GetWheelBase() * gravity / std::max(speed * speed, 1.0e-3f);  // sin(steer) = carries * tan(lean)
        constexpr float kAhead = 0.15f;                                                     // radians the bend may be ahead of the lean
        float most = 0.0f;
        for (JPH::Wheel* wheel : mConstraint.GetWheels()) {
            const float angle = wheel->GetSteerAngle();
            const float needs = std::atan(std::sin(angle) / carries);
            if (std::abs(needs) > std::abs(most)) most = needs;
            const float now = std::clamp(needs, leans - kAhead, leans + kAhead);
            if (angle != 0.0f && now != needs) {
                const float full = static_cast<const JPH::WheelSettingsWV*>(wheel->GetSettings())->mMaxSteerAngle;
                wheel->SetSteerAngle(std::clamp(std::asin(std::clamp(carries * std::tan(std::clamp(now, -1.5f, 1.5f)), -1.0f, 1.0f)), -full, full));
            }
        }
        const float last = std::atan2(before.Dot(left), before.Dot(up));  // (0 when it has just been made)
        const float next = last + std::clamp(most - last, -rate * dt, rate * dt);
        mTargetLean = up * std::cos(next) + left * std::sin(next);
        mTargetLean = (mTargetLean - ahead * mTargetLean.Dot(ahead)).NormalizedOr(up);
    }
};
class BikeSettings final : public JPH::MotorcycleControllerSettings {
public:
    JPH::VehicleController* ConstructController(JPH::VehicleConstraint& constraint) const override { return new Bike(*this, constraint); }
};

// The parts that wheels and tracks have in common.
JPH::VehicleEngine& engineOf(JPH::VehicleConstraint& c, VehicleKind kind) {
    return kind == VehicleKind::Tracked ? static_cast<JPH::TrackedVehicleController*>(c.GetController())->GetEngine()
                                        : static_cast<JPH::WheeledVehicleController*>(c.GetController())->GetEngine();
}
JPH::VehicleTransmission& gearsOf(JPH::VehicleConstraint& c, VehicleKind kind) {
    return kind == VehicleKind::Tracked ? static_cast<JPH::TrackedVehicleController*>(c.GetController())->GetTransmission()
                                        : static_cast<JPH::WheeledVehicleController*>(c.GetController())->GetTransmission();
}
JPH::VehicleTracks& tracksOf(JPH::VehicleConstraint& c) { return static_cast<JPH::TrackedVehicleController*>(c.GetController())->GetTracks(); }

float slipLimit(float ratio) { return std::isfinite(ratio) && ratio > 1.0f ? ratio : ratio > 0.0f ? 1.001f : FLT_MAX; }

}  // namespace

// ---------------------------------------------------------------- the ground under a wheel

// The wheel's cylinder moved along its suspension. It touches flat ground along its whole width: Jolt gives one end of
// that line or the other, which would push the vehicle to that side. The middle of the wheel carries it.
class WheelCast final : public JPH::VehicleCollisionTesterCastCylinder {
public:
    using VehicleCollisionTesterCastCylinder::VehicleCollisionTesterCastCylinder;
    bool Collide(JPH::PhysicsSystem& system, const JPH::VehicleConstraint& vehicle, JPH::uint wheel, JPH::RVec3Arg origin, JPH::Vec3Arg direction,
                 const JPH::BodyID& body, JPH::Body*& ground, JPH::SubShapeID& subShape, JPH::RVec3& position, JPH::Vec3& normal, float& length) const override {
        if (!VehicleCollisionTesterCastCylinder::Collide(system, vehicle, wheel, origin, direction, body, ground, subShape, position, normal, length)) return false;
        const JPH::Vec3 axle = vehicle.GetWheelWorldTransform(wheel, JPH::Vec3::sAxisY(), JPH::Vec3::sAxisX()).GetAxisY();
        const JPH::Vec3 along = axle - normal * axle.Dot(normal);  // on the ground
        const float share = along.Dot(axle);
        if (share > 0.25f) position -= along * (JPH::Vec3(position - origin).Dot(axle) / share);
        return true;
    }
};

struct VehicleSet::Tester {
    class Filter final : public JPH::BodyFilter {
    public:
        const VehicleSet* set = nullptr;
        EntityId vehicle = kInvalidEntity;
        bool ShouldCollideLocked(const JPH::Body& body) const override {
            const auto other = static_cast<EntityId>(body.GetUserData());
            return other != vehicle && !set->isCharacter_(other) && !set->passThrough_(vehicle, other);  // (nobody drives up on people)
        }
    };
    Filter filter;
    JPH::Ref<JPH::VehicleCollisionTester> tester;
};

// ---------------------------------------------------------------- constraints

VehicleSet::Ids::Ids(const ComponentRegistry& r)
    : transform(r.idOf(kTransformName)), attachment(r.idOf(kAttachmentName)), vehicle(r.idOf(kVehicleName)), wheel(r.idOf(kVehicleWheelName)),
      state(r.idOf(kVehicleStateName)), body(r.idOf(kRigidBodyName)) {}

VehicleSet::VehicleSet(JPH::PhysicsSystem& system, bool server, Pairs passThrough, IsCharacter isCharacter)
    : system_(system), server_(server), passThrough_(std::move(passThrough)), isCharacter_(std::move(isCharacter)) {}

VehicleSet::~VehicleSet() {
    for (auto& [e, rec] : vehicles_) drop(rec);
}

size_t VehicleSet::count() const {
    size_t n = 0;
    for (const auto& [e, rec] : vehicles_) n += rec.constraint != nullptr;
    return n;
}

void VehicleSet::drop(Rec& rec) {
    if (!rec.constraint) return;
    system_.RemoveStepListener(rec.constraint);
    system_.RemoveConstraint(rec.constraint);
    rec.constraint = nullptr;
    rec.tester.reset();
}

void VehicleSet::bodyRemoved(JPH::BodyID id) {
    for (auto& [e, rec] : vehicles_) {
        if (!rec.constraint || rec.body != id) continue;
        rec.hasSaved = snapshot(e, rec.saved);
        rec.saved.solver.clear();
        drop(rec);
    }
}

Vec3 VehicleSet::restOf(const Attachment& a, EntityId wheel) {
    if (server_) return a.localPosition;
    // A client moves the wheel by writing its Attachment: anything but what it wrote last is a new place at rest.
    auto [it, first] = mounts_.try_emplace(wheel);
    Mount& m = it->second;
    m.parent = a.parent;
    if (first || std::memcmp(&a.localPosition, &m.shownPosition, sizeof(Vec3)) != 0) m.position = m.shownPosition = a.localPosition;
    if (first || std::memcmp(&a.localRotation, &m.shownRotation, sizeof(Quat)) != 0) m.rotation = m.shownRotation = a.localRotation;
    m.seen = true;
    return m.position;
}

void VehicleSet::collectWheels(World& world, const Ids& ids) {
    for (auto& [e, list] : wheels_) list.clear();
    for (auto& [e, m] : mounts_) m.seen = false;
    world.forEachWith(ids.wheel, [&](EntityId e, const void* data) {
        WheelRec w;
        w.entity = e;
        std::memcpy(&w.config, data, sizeof(VehicleWheel));
        w.rest = w.config.position;
        EntityId vehicle = w.config.vehicle;
        if (const auto* a = static_cast<const Attachment*>(world.get(ids.attachment, e)); a && (vehicle == kInvalidEntity || vehicle == a->parent) && !a->bone[0]) {
            vehicle = a->parent;
            w.rest = restOf(*a, e);
        }
        if (vehicle != kInvalidEntity) wheels_[vehicle].push_back(std::move(w));
    });
    for (auto it = wheels_.begin(); it != wheels_.end();) {
        if (it->second.empty()) {
            it = wheels_.erase(it);
            continue;
        }
        std::sort(it->second.begin(), it->second.end(), [](const WheelRec& a, const WheelRec& b) { return a.entity < b.entity; });
        ++it;
    }
    std::erase_if(mounts_, [](const auto& m) { return !m.second.seen; });
}

void VehicleSet::sync(World& world, const BodyOf& bodyOf) {
    const Ids& ids = resolvedComponents<Ids>(world.registry());
    if (ids.vehicle == kInvalidComponent || ids.wheel == kInvalidComponent) return;
    if (vehicles_.empty() && world.entitiesWith(ids.vehicle).empty()) return;
    if (server_ && ids.state != kInvalidComponent) {
        std::vector<EntityId> missing;
        for (EntityId e : world.entitiesWith(ids.vehicle))
            if (!world.has(ids.state, e)) missing.push_back(e);
        for (EntityId e : missing) *static_cast<VehicleState*>(world.add(ids.state, e)) = VehicleState{};
    }
    collectWheels(world, ids);
    for (auto& [e, rec] : vehicles_) rec.seen = false;
    std::vector<EntityId> entities = world.entitiesWith(ids.vehicle);
    std::sort(entities.begin(), entities.end());
    for (EntityId e : entities) {
        const auto wheels = wheels_.find(e);
        const JPH::BodyID body = bodyOf(e);
        const auto* v = static_cast<const Vehicle*>(world.get(ids.vehicle, e));
        const auto* rb = ids.body != kInvalidComponent ? static_cast<const RigidBody*>(world.get(ids.body, e)) : nullptr;
        if (body.IsInvalid() || wheels == wheels_.end()) continue;
        Rec& rec = vehicles_[e];
        rec.seen = true;
        rec.entity = e;

        // Everything the constraint is made from. The controls and the state are not part of it.
        uint64_t key = body.GetIndexAndSequenceNumber();
        Vehicle config = *v;
        config.throttle = config.steer = config.brake = config.handbrake = config.clutch = 0.0f;
        config.gear = 0;
        config.engineOn = 0;
        addHash(key, config);
        if (rb) addHash(key, rb->gravityScale);
        {
            JPH::BodyLockRead lock(system_.GetBodyLockInterfaceNoLock(), body);
            if (!lock.Succeeded()) continue;
            const JPH::Vec3 center = lock.GetBody().GetShape()->GetCenterOfMass();
            const float values[] = {center.GetX(), center.GetY(), center.GetZ(), lock.GetBody().GetMotionProperties()->GetInverseMass()};
            addHash(key, values);
        }
        for (const WheelRec& w : wheels->second) {
            VehicleWheel c = w.config;
            c.slip = c.skid = c.spin = c.steerAngle = c.lift = 0.0f;
            c.grounded = 0;
            c.contact = {};
            addHash(key, w.entity);
            addHash(key, w.rest);
            addHash(key, c);
        }
        rec.config = *v;
        if (rec.constraint && rec.key == key && rec.body == body) continue;
        if (rec.constraint) {  // edited while it drives: the same speed, revs and gear afterwards
            rec.hasSaved = snapshot(e, rec.saved);
            rec.saved.solver.clear();
            drop(rec);
        }
        const std::vector<WheelRec> old = std::move(rec.wheels);
        rec.body = body;
        rec.key = key;
        rec.wheels = wheels->second;
        for (WheelRec& w : rec.wheels) {  // it goes on turning from where it was
            w.previousSpin = w.spin = w.config.spin;
            for (const WheelRec& o : old)
                if (o.entity == w.entity) w.previousSpin = o.previousSpin, w.spin = o.spin, w.previousLift = o.previousLift, w.lift = o.lift;
        }
        build(rec, rb);
        if (rec.hasSaved) {  // (the body has its own speed: it was carried over or changed on purpose)
            VehicleSnapshot now;
            snapshot(e, now);
            now.steer = rec.saved.steer;
            now.lean = rec.saved.lean;
            now.rpm = rec.saved.rpm;
            now.gear = rec.saved.gear;
            std::copy(std::begin(rec.saved.shifting), std::end(rec.saved.shifting), std::begin(now.shifting));
            if (rec.saved.wheelSpeed.size() == now.wheelSpeed.size()) now.wheelSpeed = rec.saved.wheelSpeed;
            now.solver.clear();
            restore(e, now);
            rec.hasSaved = false;
        }
    }
    for (auto it = vehicles_.begin(); it != vehicles_.end();) {
        if (it->second.seen) {
            ++it;
            continue;
        }
        drop(it->second);
        it = vehicles_.erase(it);
    }
}

void VehicleSet::build(Rec& rec, const RigidBody* rb) {
    const Vehicle& v = rec.config;
    rec.kind = kindOf(v);
    const bool tracked = rec.kind == VehicleKind::Tracked;
    JPH::BodyLockWrite lock(system_.GetBodyLockInterfaceNoLock(), rec.body);
    if (!lock.Succeeded()) return;
    JPH::Body& body = lock.GetBody();
    const float inverseMass = body.GetMotionProperties()->GetInverseMass();
    const float mass = inverseMass > 0.0f ? 1.0f / inverseMass : 1000.0f;

    std::vector<Vec3> at;
    std::vector<VehicleWheel> wheels;
    for (const WheelRec& w : rec.wheels) at.push_back(w.rest), wheels.push_back(w.config);
    const std::vector<float> loads = wheelLoads(at, fromJ(body.GetShape()->GetCenterOfMass()), mass);
    const float gravity = system_.GetGravity().Length() * std::abs(rb ? rb->gravityScale : 1.0f);

    JPH::VehicleConstraintSettings s;
    s.mUp = toJ(kUp);
    s.mForward = toJ(kForward);
    s.mMaxPitchRollAngle = std::isfinite(v.maxTilt) && v.maxTilt > 0.0f ? std::min(v.maxTilt, kPi) : JPH::JPH_PI;
    float driven = 0.0f;
    for (size_t i = 0; i < wheels.size(); ++i) {
        const VehicleWheel& w = wheels[i];
        JPH::Ref<JPH::WheelSettings> made = tracked ? static_cast<JPH::WheelSettings*>(new JPH::WheelSettingsTV()) : new JPH::WheelSettingsWV();
        JPH::WheelSettings* ws = made.GetPtr();
        const float radius = atLeast(w.radius, 0.01f, 0.35f);
        const float up = atLeast(w.travelUp, 0.0f, 0.15f);
        // Springs strong enough for what the wheel carries, and pressed together by just that when it stands still: at
        // the place where the wheel was modeled.
        const float omega = 2.0f * kPi * atLeast(w.springFrequency, 0.05f, 1.6f);
        const float sag = std::max(gravity / (omega * omega), 0.005f);
        const float down = std::min(atLeast(w.travelDown, 0.0f, 0.15f), sag);
        rec.wheels[i].restLength = up;
        ws->mPosition = toJ(at[i] + kUp * up);
        ws->mSuspensionDirection = -toJ(kUp);
        ws->mSteeringAxis = ws->mWheelUp = toJ(kUp);
        ws->mWheelForward = toJ(kForward);
        ws->mSuspensionMinLength = 0.0f;
        ws->mSuspensionMaxLength = up + down;
        ws->mSuspensionPreloadLength = sag - down;
        ws->mSuspensionSpring = JPH::SpringSettings(JPH::ESpringMode::StiffnessAndDamping, loads[i] * omega * omega,
                                                    2.0f * atLeast(w.springDamping, 0.0f, 0.5f) * loads[i] * omega);
        ws->mRadius = radius;
        ws->mWidth = atLeast(w.width, 0.01f, 0.22f);
        s.mWheels.push_back(made);
        if (tracked) {
            auto* on = static_cast<JPH::WheelSettingsTV*>(ws);
            on->mLongitudinalFriction = 1.2f * atLeast(w.grip, 0.0f, 1.0f);
            on->mLateralFriction = 0.7f * atLeast(w.sideGrip, 0.0f, 1.0f);
            continue;
        }
        auto* tire = static_cast<JPH::WheelSettingsWV*>(ws);
        tire->mInertia = w.inertia > 0.0f && std::isfinite(w.inertia) ? w.inertia : 10.0f * radius * radius;  // a road wheel: 20 kg at 0.3 m
        tire->mMaxSteerAngle = sane(w.maxSteer, -kPi, kPi, 0.0f);
        tire->mMaxBrakeTorque = atLeast(w.brakeTorque, 0.0f, 1500.0f);
        tire->mMaxHandBrakeTorque = atLeast(w.handbrakeTorque, 0.0f, 0.0f);
        // How much a tire holds by how far it slips (a share) and by the angle it slides at (degrees). Jolt's curves start
        // at 0: a wheel that rolls has no grip in the next step, spins, has grip again in the one after, and so on.
        const auto curve = [](JPH::LinearCurve& c, float scale, std::initializer_list<std::pair<float, float>> points) {
            c.Clear();
            for (const auto& [slip, hold] : points) c.AddPoint(slip, hold * scale);
        };
        curve(tire->mLongitudinalFriction, atLeast(w.grip, 0.0f, 1.0f), {{0.0f, 1.2f}, {0.06f, 1.2f}, {0.2f, 1.0f}});
        curve(tire->mLateralFriction, atLeast(w.sideGrip, 0.0f, 1.0f), {{0.0f, 0.6f}, {3.0f, 1.2f}, {20.0f, 1.0f}});
        driven += atLeast(w.drive, 0.0f, 0.0f);
    }

    JPH::VehicleEngineSettings engine;
    JPH::VehicleTransmissionSettings gears;
    engine.mMaxTorque = atLeast(v.maxTorque, 0.0f, 300.0f);
    engine.mMinRPM = atLeast(v.minRpm, 1.0f, 1000.0f);
    engine.mMaxRPM = std::max(engine.mMinRPM + 1.0f, atLeast(v.maxRpm, 1.0f, 6000.0f));
    engine.mInertia = atLeast(v.engineInertia, 1.0e-3f, 0.5f);
    engine.mAngularDamping = atLeast(v.engineDamping, 0.0f, 0.2f);
    const float peak = sane(v.peakRpm / engine.mMaxRPM, 0.01f, 0.99f, 0.66f);
    engine.mNormalizedTorque.Clear();
    engine.mNormalizedTorque.Reserve(3);
    engine.mNormalizedTorque.AddPoint(0.0f, atLeast(v.torqueAtMin, 0.0f, 0.8f));
    engine.mNormalizedTorque.AddPoint(peak, 1.0f);
    engine.mNormalizedTorque.AddPoint(1.0f, atLeast(v.torqueAtMax, 0.0f, 0.8f));
    gears.mMode = v.manualGears || (driven <= 0.0f && !tracked) ? JPH::ETransmissionMode::Manual : JPH::ETransmissionMode::Auto;
    gears.mGearRatios.clear();
    for (float ratio : forwardGears(v)) gears.mGearRatios.push_back(ratio);
    gears.mReverseGearRatios = {-atLeast(v.reverseGear, 1.0e-3f, 2.9f)};
    gears.mSwitchTime = atLeast(v.shiftTime, 0.0f, 0.5f);
    gears.mClutchReleaseTime = atLeast(v.clutchTime, 1.0e-3f, 0.3f);
    gears.mSwitchLatency = atLeast(v.shiftDelay, 0.0f, 0.5f);
    gears.mShiftUpRPM = std::min(atLeast(v.shiftUpRpm, 2.0f, 4000.0f), engine.mMaxRPM * 0.999f);
    gears.mShiftDownRPM = std::min(atLeast(v.shiftDownRpm, 1.0f, 2000.0f), gears.mShiftUpRPM * 0.999f);
    gears.mClutchStrength = atLeast(v.clutchStrength, 1.0e-3f, 10.0f);

    JPH::Ref<JPH::WheeledVehicleControllerSettings> c;
    if (tracked) {
        JPH::Ref<JPH::TrackedVehicleControllerSettings> t = new JPH::TrackedVehicleControllerSettings();
        t->mEngine = engine;
        t->mTransmission = gears;
        for (int side = 0; side < 2; ++side) {
            JPH::VehicleTrackSettings& track = t->mTracks[side];
            track.mInertia = atLeast(v.trackInertia, 1.0e-2f, 10.0f);
            track.mAngularDamping = atLeast(v.trackDamping, 0.0f, 0.5f);
            track.mDifferentialRatio = atLeast(v.finalDrive, 1.0e-3f, 3.42f);
            track.mMaxBrakeTorque = 0.0f;
            track.mDrivenWheel = 0;
            bool found = false;  // the wheel the engine turns: the first one that is driven, else the first
            for (size_t i = 0; i < wheels.size(); ++i) {
                if ((at[i].x < 0.0f) != (side == 0)) continue;
                const auto index = static_cast<JPH::uint>(i);
                if (track.mWheels.empty() || (!found && wheels[i].drive > 0.0f)) track.mDrivenWheel = index;
                found = found || wheels[i].drive > 0.0f;
                track.mWheels.push_back(index);
                track.mMaxBrakeTorque += atLeast(wheels[i].brakeTorque, 0.0f, 1500.0f);
            }
        }
        s.mController = t;
    } else if (rec.kind == VehicleKind::Motorcycle) {
        JPH::Ref<BikeSettings> bike = new BikeSettings();
        bike->mMaxLeanAngle = leanLimit(v);
        // Braking puts the weight on the front wheel: at `most` the rear one hangs in the air and the motorcycle swings round.
        const Vec3 center = fromJ(body.GetShape()->GetCenterOfMass());
        float front = 0.0f, ground = FLT_MAX, force = 0.0f;
        for (size_t i = 0; i < wheels.size(); ++i) {
            const float radius = atLeast(wheels[i].radius, 0.01f, 0.35f);
            front = std::max(front, center.z - at[i].z);
            ground = std::min(ground, at[i].y - radius);
            force += atLeast(wheels[i].brakeTorque, 0.0f, 1500.0f) / radius;
        }
        const float most = mass * gravity * front / std::max(center.y - ground, 0.05f);
        rec.safeBrake = force > 0.0f ? std::min(1.0f, 0.7f * most / force) : 1.0f;
        c = bike.GetPtr();
    } else {
        c = new JPH::WheeledVehicleControllerSettings();
    }
    if (c) {
        c->mEngine = engine;
        c->mTransmission = gears;
        c->mDifferentialLimitedSlipRatio = slipLimit(v.axleSlipRatio);
    }

    const float finalDrive = atLeast(v.finalDrive, 1.0e-3f, 3.42f);
    float left = 1.0f;  // of the engine's torque: the shares add up to exactly 1
    for (const Axle& axle : findAxles(at, wheels)) {
        const auto drive = [&](int i) { return i >= 0 ? atLeast(wheels[static_cast<size_t>(i)].drive, 0.0f, 0.0f) : 0.0f; };
        if (axle.left >= 0 && axle.right >= 0 && rec.kind != VehicleKind::Motorcycle) {
            const float stiffness = 0.5f * (atLeast(wheels[static_cast<size_t>(axle.left)].antiRoll, 0.0f, 0.0f) +
                                            atLeast(wheels[static_cast<size_t>(axle.right)].antiRoll, 0.0f, 0.0f));
            if (stiffness > 0.0f) {
                JPH::VehicleAntiRollBar bar;
                bar.mLeftWheel = axle.left;
                bar.mRightWheel = axle.right;
                bar.mStiffness = stiffness;
                s.mAntiRollBars.push_back(bar);
            }
        }
        const float l = drive(axle.left), r = drive(axle.right);
        if (l + r <= 0.0f || !c) continue;
        JPH::VehicleDifferentialSettings d;
        d.mLeftWheel = l > 0.0f ? axle.left : -1;
        d.mRightWheel = r > 0.0f ? axle.right : -1;
        d.mLeftRightSplit = r / (l + r);
        d.mDifferentialRatio = finalDrive;
        d.mLimitedSlipRatio = slipLimit(v.wheelSlipRatio);
        d.mEngineTorqueRatio = (l + r) / driven;
        left -= d.mEngineTorqueRatio;
        c->mDifferentials.push_back(d);
    }
    if (!c) {
        // (tracks have no differentials)
    } else if (c->mDifferentials.empty()) {  // nothing is driven (a trailer): in neutral, on a wheel Jolt can ask about
        JPH::VehicleDifferentialSettings d;
        d.mLeftWheel = 0;
        c->mDifferentials.push_back(d);
    } else {
        c->mDifferentials.back().mEngineTorqueRatio += left;
    }
    if (c) s.mController = c;

    rec.constraint = new JPH::VehicleConstraint(body, s);
    rec.tester = std::make_unique<Tester>();
    rec.tester->filter.set = this;
    rec.tester->filter.vehicle = rec.entity;
    rec.tester->tester = new WheelCast(body.GetObjectLayer());
    rec.tester->tester->SetBodyFilter(&rec.tester->filter);
    rec.constraint->SetVehicleCollisionTester(rec.tester->tester);
    // A tire holds as well as it can on any ordinary ground (a collider without a RigidBody has kRoad); smoother is slippery.
    rec.constraint->SetCombineFriction([](JPH::uint, float& along, float& across, const JPH::Body& ground, const JPH::SubShapeID&) {
        constexpr float kRoad = 0.2f;
        const float hold = std::clamp(ground.GetFriction() / kRoad, 0.0f, 1.0f);
        along *= hold;
        across *= hold;
    });
    rec.constraint->SetPreStepCallback([this, r = &rec](JPH::VehicleConstraint& vehicle, const JPH::PhysicsStepListenerContext& context) {
        applyControls(*r, vehicle, context.mDeltaTime, context.mIsFirstStep);
    });
    system_.AddConstraint(rec.constraint);
    system_.AddStepListener(rec.constraint);
}

// ---------------------------------------------------------------- simulation

void VehicleSet::setControls(EntityId e, std::span<const VehicleControls> list) {
    if (Rec* rec = find(e)) rec->controls.assign(list.begin(), list.end());
}

void VehicleSet::beforeStep() {
    for (auto& [e, rec] : vehicles_) {
        if (!rec.constraint) continue;
        rec.step = 0;
        const auto wants = [&](const VehicleControls& raw) {
            const VehicleControls c = clean(raw);
            return ((c.throttle != 0.0f || (c.steer != 0.0f && rec.kind == VehicleKind::Tracked)) && rec.config.engineOn) || c.steer != rec.steer;
        };
        const bool wanted = rec.controls.empty() ? wants(controlsOf(rec.config)) : std::any_of(rec.controls.begin(), rec.controls.end(), wants);
        if (wanted) system_.GetBodyInterfaceNoLock().ActivateBody(rec.body);  // a parked car sleeps until somebody touches the pedals
    }
}

// How far the driven wheels spin in the direction of `forward`: 0 = the tires hold, 1 = give in completely. A tire pulls
// best while it slips a few percent.
float VehicleSet::spinning(const JPH::VehicleConstraint& constraint, const Rec& rec, float forward, float steer) {
    constexpr float kSlip = 0.08f, kSlowest = 0.4f;  // (m/s: at walking pace shares mean nothing)
    const JPH::Body& body = *constraint.GetVehicleBody();
    float most = 0.0f;
    if (rec.kind == VehicleKind::Motorcycle) {  // too much gas lifts the front wheel, and then throws the rider off
        bool pushes = false, hangs = false;
        for (size_t i = 0; i < rec.wheels.size(); ++i)
            (rec.wheels[i].config.drive > 0.0f ? pushes : hangs) |= constraint.GetWheel(static_cast<JPH::uint>(i))->HasContact() == (rec.wheels[i].config.drive > 0.0f);
        if (pushes && hangs) return 1.0f;
    }
    for (size_t i = 0; i < rec.wheels.size(); ++i) {
        const JPH::Wheel& wheel = *constraint.GetWheel(static_cast<JPH::uint>(i));
        if (!wheel.HasContact() || !(rec.wheels[i].config.drive > 0.0f)) continue;
        const float rolls = wheel.GetAngularVelocity() * wheel.GetSettings()->mRadius;
        // (from the vehicle's own state alone: the prediction starts again from it)
        const JPH::RVec3 hub = body.GetWorldTransform() * wheel.GetSettings()->mPosition;
        const JPH::Vec3 ahead = body.GetRotation() * toJ(rotate(turn(kUp, -steer * rec.wheels[i].config.maxSteer), kForward));
        const float moves = (body.GetPointVelocity(hub) - wheel.GetContactPointVelocity()).Dot(ahead);
        const float allowed = std::max(kSlowest, kSlip * std::abs(moves));
        most = std::max(most, std::clamp(((rolls - moves) * forward - allowed) / allowed, 0.0f, 1.0f));
    }
    return most;
}

// One simulation step of one vehicle, on one of the simulation's threads: only its own data.
void VehicleSet::applyControls(Rec& rec, JPH::VehicleConstraint& constraint, float dt, bool firstStep) {
    if (firstStep) rec.air = {};  // (forces are cleared after every update, not after every step of it)
    const Vehicle& v = rec.config;
    const VehicleControls in = clean(rec.controls.empty() ? controlsOf(v) : rec.controls[std::min(rec.step, rec.controls.size() - 1)]);
    ++rec.step;
    rec.used = in;
    JPH::Body& body = *constraint.GetVehicleBody();
    if (!body.IsActive()) return;
    const float speed = forwardSpeed(body);

    const float rate = v.steerTime > 0.0f && std::isfinite(v.steerTime) ? dt / v.steerTime : 2.0f;
    rec.steer += std::clamp(in.steer - rec.steer, -rate, rate);
    float lock = 1.0f;
    if (v.steerHalfSpeed > 0.0f && std::isfinite(v.steerHalfSpeed)) lock = 1.0f / (1.0f + std::abs(speed) / v.steerHalfSpeed);

    float throttle = in.throttle, brake = in.brake;
    if (!v.manualGears && v.autoReverse && throttle * speed < 0.0f && std::abs(speed) > 1.0f) {  // brakes first, then turns around
        brake = std::max(brake, std::abs(throttle));
        throttle = 0.0f;
    }
    if (!v.engineOn) throttle = 0.0f;
    // Traction control eases off while a driven wheel spins and comes back when it holds.
    const float spins = throttle != 0.0f && rec.kind != VehicleKind::Tracked ? spinning(constraint, rec, throttle < 0.0f ? -1.0f : 1.0f, rec.steer * lock) : 0.0f;
    if (spins > 0.0f) rec.traction = std::max(0.05f, rec.traction * (1.0f - std::min(1.0f, 6.0f * dt) * spins));
    else rec.traction = std::min(1.0f, rec.traction + dt);
    const float aid = sane(v.tractionControl, 0.0f, 1.0f, 0.0f);
    throttle *= 1.0f - aid * (1.0f - rec.traction);
    if (rec.kind == VehicleKind::Motorcycle) brake *= 1.0f - aid * (1.0f - rec.safeBrake);

    JPH::VehicleTransmission& gears = gearsOf(constraint, rec.kind);
    if (gears.mMode == JPH::ETransmissionMode::Manual) {
        const int32_t top = static_cast<int32_t>(gears.mGearRatios.size());
        const int32_t gear = v.manualGears ? std::clamp(in.gear, -1, top) : 0;
        if (gear != gears.GetCurrentGear()) rec.clutch = 0.0f;  // it grips again within clutchTime
        else rec.clutch = std::min(1.0f, rec.clutch + dt / gears.mClutchReleaseTime);
        gears.Set(gear, gear == 0 ? 0.0f : rec.clutch * (1.0f - in.clutch));
        throttle = std::max(throttle, 0.0f);
    }
    if (rec.kind == VehicleKind::Tracked) {
        driveTracks(rec, constraint, throttle, std::max(brake, in.handbrake), speed);
    } else {
        static_cast<JPH::WheeledVehicleController&>(*constraint.GetController()).SetDriverInput(throttle, rec.steer * lock, brake, in.handbrake);
        if (rec.kind == VehicleKind::Motorcycle) {
            auto& bike = static_cast<Bike&>(*constraint.GetController());
            // A spring for the inertia it has about its length. (Stronger than one step can follow it would shake.)
            const float inverse = body.GetMotionProperties()->GetLocalSpaceInverseInertia()(2, 2);
            const float inertia = inverse > 0.0f ? 1.0f / inverse : 0.0f, omega = 2.0f * kPi * atLeast(v.leanFrequency, 0.0f, 3.0f);
            const float firm = std::min(2.0f * atLeast(v.leanDamping, 0.0f, 1.0f) * omega, 0.8f / dt);
            bike.EnableLeanController(v.balance != 0);
            bike.SetLeanSpringConstant(inertia * std::min(omega * omega, 0.5f / (dt * dt)));
            bike.SetLeanSpringDamping(inertia * firm);
            bike.rate = 0.8f * atLeast(v.leanFrequency, 0.0f, 3.0f);
        }
    }

    // Air: resistance against the direction of travel, downforce towards the vehicle's own underside.
    const JPH::Vec3 velocity = body.GetLinearVelocity();
    const float v2 = velocity.LengthSq();
    const float inverseMass = body.GetMotionProperties()->GetInverseMass();
    JPH::Vec3 change = JPH::Vec3::sZero();
    if (v.drag > 0.0f && std::isfinite(v.drag)) change -= velocity * std::min(1.0f, v.drag * std::sqrt(v2) * inverseMass * dt);
    if (v.downforce != 0.0f && std::isfinite(v.downforce)) change -= body.GetRotation() * toJ(kUp) * (v.downforce * v2 * inverseMass * dt);
    // As a force and not by changing the velocity: the wheels of a vehicle that drives over this one read that on another
    // thread. Forces add up over the steps of an update: what the last step put in comes out again.
    const JPH::Vec3 force = inverseMass > 0.0f && dt > 0.0f ? change / (inverseMass * dt) : JPH::Vec3::sZero();
    const JPH::Vec3 more = force - toJ(rec.air);
    if (more != JPH::Vec3::sZero()) body.AddForce(more);
    rec.air = {force.GetX(), force.GetY(), force.GetZ()};
}

// Tracks steer by running at different speeds; without gas a vehicle that stands turns on the spot, one track against
// the other.
void VehicleSet::driveTracks(Rec& rec, JPH::VehicleConstraint& constraint, float throttle, float brake, float speed) {
    const Vehicle& v = rec.config;
    auto& controller = static_cast<JPH::TrackedVehicleController&>(*constraint.GetController());
    float left = 1.0f, right = 1.0f;
    const float turn = std::abs(rec.steer), pivot = atLeast(v.pivotSpeed, 0.0f, 2.0f);
    float& inner = rec.steer > 0.0f ? right : left;
    if (std::abs(throttle) < 0.01f && brake == 0.0f && turn > 0.0f && pivot > 0.0f && v.engineOn && std::abs(speed) < 1.5f) {
        const JPH::VehicleTrack& track = controller.GetTracks()[0];
        const float runs = std::abs(track.mAngularVelocity) * constraint.GetWheel(track.mDrivenWheel)->GetSettings()->mRadius;
        throttle = std::clamp((pivot * turn - runs) / (0.25f * pivot), 0.0f, 1.0f);
        inner = -1.0f;
    } else {
        inner = std::max(0.05f, 1.0f - turn * (1.0f - sane(v.trackTurn, 0.0f, 1.0f, 0.6f)));
    }
    controller.SetDriverInput(throttle, left, right, brake);
}

void VehicleSet::afterStep(World& world) {
    const Ids& ids = resolvedComponents<Ids>(world.registry());
    for (auto& [e, rec] : vehicles_) {
        if (!rec.constraint) continue;
        rec.controls.clear();
        writeWheels(world, ids, rec);
        auto* state = ids.state != kInvalidComponent ? static_cast<VehicleState*>(world.get(ids.state, e)) : nullptr;
        if (!state) continue;
        const JPH::VehicleEngine& engine = engineOf(*rec.constraint, rec.kind);
        const float brake = rec.kind == VehicleKind::Tracked ? static_cast<const JPH::TrackedVehicleController*>(rec.constraint->GetController())->GetBrakeInput()
                                                             : static_cast<const JPH::WheeledVehicleController*>(rec.constraint->GetController())->GetBrakeInput();
        const bool active = rec.constraint->GetVehicleBody()->IsActive();
        state->steer = steps(rec.steer, 127.0f);
        state->throttle = steps(rec.used.throttle, 7.0f);
        state->brake = steps(std::max(rec.used.brake, brake), 15.0f);
        state->handbrake = steps(rec.used.handbrake, 15.0f);
        state->rpm = rec.config.engineOn ? steps(engine.GetCurrentRPM() / engine.mMaxRPM, 255.0f) : 0.0f;
        state->gear = gearsOf(*rec.constraint, rec.kind).GetCurrentGear();
        state->speed = active ? forwardSpeed(*rec.constraint->GetVehicleBody()) : 0.0f;
    }
}

void VehicleSet::writeWheels(World& world, const Ids& ids, Rec& rec) {
    const JPH::Body& body = *rec.constraint->GetVehicleBody();
    for (size_t i = 0; i < rec.wheels.size(); ++i) {
        WheelRec& w = rec.wheels[i];
        const JPH::Wheel& wheel = *rec.constraint->GetWheel(static_cast<JPH::uint>(i));
        // Jolt keeps the angle within one turn: the shown one must not spin back at the end of it
        const float before = w.spin;
        w.previousSpin = before;
        w.spin = before + std::remainder(wheel.GetRotationAngle() - before, 2.0f * kPi);
        w.previousLift = w.lift;
        w.lift = w.restLength - wheel.GetSuspensionLength();
        w.previousSteer = w.steer;
        w.steer = -wheel.GetSteerAngle();
        if (std::abs(w.spin) > 1000.0f) {  // (a float keeps its precision)
            const float turns = std::round(w.spin / (2.0f * kPi)) * 2.0f * kPi;
            w.spin -= turns;
            w.previousSpin -= turns;
        }
        auto* c = static_cast<VehicleWheel*>(world.get(ids.wheel, w.entity));
        if (!c) continue;
        c->spin = w.spin;
        c->lift = w.lift;
        c->steerAngle = w.steer;
        c->grounded = wheel.HasContact() ? 1u : 0u;
        float slip = 0.0f, skid = 0.0f;
        if (wheel.HasContact() && body.IsActive()) {
            c->contact = fromJ(wheel.GetContactPosition());
            const JPH::Vec3 over = body.GetPointVelocity(wheel.GetContactPosition()) - wheel.GetContactPointVelocity();
            const float along = over.Dot(wheel.GetContactLongitudinal()), across = over.Dot(wheel.GetContactLateral());
            const float rolls = wheel.GetAngularVelocity() * wheel.GetSettings()->mRadius;
            const float most = std::max(std::abs(rolls), std::abs(along));
            // below walking pace the ratio jumps around: the tire hardly slides
            if (most > 1.0f) slip = std::clamp((std::abs(rolls) - std::abs(along) + (rolls * along < 0.0f ? 2.0f * std::abs(along) : 0.0f)) / most, -1.0f, 1.0f);
            if (std::abs(across) > 0.5f) skid = std::clamp(std::atan2(std::abs(across), std::abs(along)) / 0.5f, 0.0f, 1.0f);
        }
        if (server_) {
            c->slip = std::abs(slip) < 0.1f ? 0.0f : steps(slip, 7.0f);  // a tire that pushes always slips a little
            c->skid = skid < 0.15f ? 0.0f : steps(skid, 15.0f);
        }
    }
}

// ---------------------------------------------------------------- state

bool VehicleSet::snapshot(EntityId e, VehicleSnapshot& out) const {
    const Rec* rec = find(e);
    if (!rec) return false;
    const JPH::Body& body = *rec->constraint->GetVehicleBody();
    out.position = fromJ(body.GetPosition());
    out.rotation = fromJ(body.GetRotation());
    out.velocity = fromJ(body.GetLinearVelocity());
    out.angularVelocity = fromJ(body.GetAngularVelocity());
    out.steer = rec->steer;
    out.traction = rec->traction;
    const JPH::VehicleTransmission& gears = gearsOf(*rec->constraint, rec->kind);
    out.rpm = engineOf(*rec->constraint, rec->kind).GetCurrentRPM();
    out.lean = rec->kind == VehicleKind::Motorcycle ? fromJ(static_cast<const Bike*>(rec->constraint->GetController())->lean()) : Vec3{};
    std::vector<uint8_t> bytes;
    Bytes stream(bytes);
    gears.SaveState(stream);
    GearBox box;
    static_assert(sizeof(GearBox) == 20);
    if (bytes.size() == sizeof(box)) std::memcpy(&box, bytes.data(), sizeof(box));
    out.gear = box.gear;
    std::copy(std::begin(box.state), std::end(box.state), std::begin(out.shifting));
    if (gears.mMode == JPH::ETransmissionMode::Manual) out.shifting[0] = rec->clutch;
    out.wheelSpeed.clear();
    if (rec->kind == VehicleKind::Tracked)
        for (const JPH::VehicleTrack& t : tracksOf(*rec->constraint)) out.wheelSpeed.push_back(t.mAngularVelocity);
    else
        for (const JPH::Wheel* w : rec->constraint->GetWheels()) out.wheelSpeed.push_back(w->GetAngularVelocity());
    out.solver.clear();
    Bytes solver(out.solver);
    rec->constraint->SaveState(solver);
    return true;
}

void VehicleSet::restore(EntityId e, const VehicleSnapshot& s) {
    Rec* rec = find(e);
    if (!rec) return;
    JPH::BodyInterface& bodies = system_.GetBodyInterfaceNoLock();
    bodies.SetPositionAndRotation(rec->body, toJR(s.position), toJ(s.rotation), JPH::EActivation::DontActivate);
    bodies.SetLinearAndAngularVelocity(rec->body, toJ(s.velocity), toJ(s.angularVelocity));  // (wakes it when it moves)
    if (!s.solver.empty()) {
        std::vector<uint8_t> copy = s.solver;
        Bytes solver(copy);
        rec->constraint->RestoreState(solver);
    }
    engineOf(*rec->constraint, rec->kind).SetCurrentRPM(s.rpm);
    JPH::VehicleTransmission& gears = gearsOf(*rec->constraint, rec->kind);
    if (rec->kind == VehicleKind::Motorcycle) static_cast<Bike*>(rec->constraint->GetController())->setLean(toJ(s.lean));
    GearBox box;
    box.gear = std::clamp(s.gear, -static_cast<int32_t>(gears.mReverseGearRatios.size()), static_cast<int32_t>(gears.mGearRatios.size()));
    std::copy(std::begin(s.shifting), std::end(s.shifting), std::begin(box.state));
    std::vector<uint8_t> bytes(sizeof(box));
    std::memcpy(bytes.data(), &box, sizeof(box));
    Bytes stream(bytes);
    gears.RestoreState(stream);
    rec->clutch = s.shifting[0];
    rec->steer = s.steer;
    rec->traction = s.traction;
    if (rec->kind == VehicleKind::Tracked) {
        JPH::VehicleTracks& tracks = tracksOf(*rec->constraint);
        for (size_t i = 0; i < s.wheelSpeed.size() && i < 2; ++i) {
            tracks[i].mAngularVelocity = s.wheelSpeed[i];
            const float over = s.wheelSpeed[i] * rec->constraint->GetWheel(tracks[i].mDrivenWheel)->GetSettings()->mRadius;
            for (JPH::uint w : tracks[i].mWheels) rec->constraint->GetWheel(w)->SetAngularVelocity(over / rec->constraint->GetWheel(w)->GetSettings()->mRadius);
        }
        return;
    }
    for (size_t i = 0; i < s.wheelSpeed.size() && i < rec->constraint->GetWheels().size(); ++i)
        rec->constraint->GetWheel(static_cast<JPH::uint>(i))->SetAngularVelocity(s.wheelSpeed[i]);
}

// ---------------------------------------------------------------- contacts

bool VehicleSet::validate(const JPH::Body& a, const JPH::Body& b, const JPH::CollideShapeResult& result) const {
    if (borrowed_.empty()) return true;
    const auto ea = static_cast<EntityId>(a.GetUserData()), eb = static_cast<EntityId>(b.GetUserData());
    const bool lentA = borrowed_.count(ea) != 0, lentB = borrowed_.count(eb) != 0;
    if (lentA == lentB || !vehicles_.count(lentA ? eb : ea)) return true;
    // Something the server simulates, shown here as it was a moment ago. The predicted vehicle hits it once, with its
    // real mass; after that it is where the server has not moved it away from yet: drive on through it, not into it.
    const float speed = (a.GetLinearVelocity() - b.GetLinearVelocity()).Length();
    return result.mPenetrationDepth <= std::max(0.1f, 1.5f * speed * borrowedDt_);
}

void VehicleSet::adjust(const JPH::Body& a, const JPH::Body& b, JPH::ContactSettings& settings) const {
    const auto ea = static_cast<EntityId>(a.GetUserData()), eb = static_cast<EntityId>(b.GetUserData());
    if (vehicles_.count(ea) && isCharacter_(eb)) settings.mInvMassScale1 = settings.mInvInertiaScale1 = 0.0f;
    if (vehicles_.count(eb) && isCharacter_(ea)) settings.mInvMassScale2 = settings.mInvInertiaScale2 = 0.0f;
}

// ---------------------------------------------------------------- showing (clients)

bool ridesVehicle(const World& world, ComponentId attachment, ComponentId vehicle, EntityId e) {
    for (int depth = 0; depth < kMaxAttachmentDepth; ++depth) {
        const auto* a = static_cast<const Attachment*>(world.get(attachment, e));
        if (!a || a->bone[0] || a->parent == e || !world.alive(a->parent)) return false;
        if (world.has(vehicle, a->parent)) return true;
        e = a->parent;
    }
    return false;
}

void VehicleSet::place(World& world, const Ids& ids, const WheelRec& wheel, EntityId vehicle, float lift, float steer, float spin,
                       const PhysicsWorld::PoseSource& pose) {
    auto* a = static_cast<Attachment*>(world.get(ids.attachment, wheel.entity));
    auto it = mounts_.find(wheel.entity);
    if (!a || it == mounts_.end() || a->parent != vehicle) return;  // (a bone: me.animation reads the wheel's state)
    Mount& m = it->second;
    a->localPosition = m.position + kUp * lift;
    a->localRotation = me::normalize(turn(kUp, -steer) * (turn(kRight, -spin) * m.rotation));
    m.shownPosition = a->localPosition;
    m.shownRotation = a->localRotation;
    // (its Transform does not come from the server, VehicleServer::keepRiders)
    Transform at;
    if (auto* t = static_cast<Transform*>(world.get(ids.transform, wheel.entity)); t && pose(wheel.entity, at)) {
        t->position = at.position;
        t->rotation = at.rotation;
    }
}

void VehicleSet::show(World& world, float dt, const PhysicsWorld::PoseSource& pose, float alpha, const Raycast& raycast) {
    const Ids& ids = resolvedComponents<Ids>(world.registry());
    if (ids.vehicle == kInvalidComponent || ids.wheel == kInvalidComponent) return;
    if (world.entitiesWith(ids.vehicle).empty()) {
        shown_.clear();
        return;
    }
    collectWheels(world, ids);
    std::erase_if(shown_, [&](const auto& s) { return !world.has(ids.vehicle, s.first); });
    for (EntityId e : world.entitiesWith(ids.vehicle)) {
        const auto wheels = wheels_.find(e);
        if (wheels == wheels_.end()) continue;
        if (const Rec* rec = find(e)) {  // simulated here
            for (const WheelRec& w : rec->wheels) {
                const float lift = w.previousLift + (w.lift - w.previousLift) * alpha, steer = w.previousSteer + (w.steer - w.previousSteer) * alpha,
                            spin = w.previousSpin + (w.spin - w.previousSpin) * alpha;
                if (auto* c = static_cast<VehicleWheel*>(world.get(ids.wheel, w.entity))) c->lift = lift, c->steerAngle = steer, c->spin = spin;
                place(world, ids, w, e, lift, steer, spin, pose);
            }
            shown_.erase(e);
            continue;
        }
        Transform at;
        if (!pose(e, at)) continue;
        const Quat rotation = me::normalize(at.rotation);
        Shown& before = shown_[e];
        const bool moving = before.placed && dt > 0.0f;
        const float wheelTurn = ids.state != kInvalidComponent && world.has(ids.state, e) ? static_cast<const VehicleState*>(world.get(ids.state, e))->steer : 0.0f;
        if (before.placed && std::memcmp(&before.position, &at.position, sizeof(Vec3)) == 0 && std::memcmp(&before.rotation, &rotation, sizeof(Quat)) == 0 &&
            before.steer == wheelTurn && std::none_of(wheels->second.begin(), wheels->second.end(), [](const WheelRec& w) { return w.config.slip != 0.0f; })) {
            if ((before.quiet += dt) > 1.0f) {  // parked: its wheels are where they stay
                if (before.speed != 0.0f && ids.state != kInvalidComponent)
                    if (auto* still = static_cast<VehicleState*>(world.get(ids.state, e))) still->speed = 0.0f;
                before.speed = 0.0f;
                continue;
            }
        } else {
            before.quiet = 0.0f;
        }
        before.steer = wheelTurn;
        const Vec3 velocity = moving ? (at.position - before.position) * (1.0f / dt) : Vec3{};
        Vec3 spinning;  // rad/s
        if (moving) {
            Quat d = rotation * conjugate(before.rotation);
            if (d.w < 0.0f) d = {-d.x, -d.y, -d.z, -d.w};
            spinning = Vec3{d.x, d.y, d.z} * (2.0f / dt);
        }
        before.position = at.position;
        before.rotation = rotation;
        before.placed = true;
        const bool jumped = lengthSq(velocity) > 300.0f * 300.0f;  // placed somewhere else
        const auto* v = static_cast<const Vehicle*>(world.get(ids.vehicle, e));
        auto* state = ids.state != kInvalidComponent ? static_cast<VehicleState*>(world.get(ids.state, e)) : nullptr;
        // The steps between two frames are uneven: a speedometer (and the steering, which depends on it) would jump with them.
        const float now = dot(velocity, rotate(rotation, kForward));
        before.speed = jumped ? 0.0f : before.speed + (now - before.speed) * std::min(1.0f, dt * 8.0f);
        const float speed = before.speed;
        if (state) state->speed = speed;
        const float lock = v->steerHalfSpeed > 0.0f ? 1.0f / (1.0f + std::abs(speed) / v->steerHalfSpeed) : 1.0f;
        const VehicleKind kind = kindOf(*v);
        float most = kPi;  // how far its wheels turn
        if (kind == VehicleKind::Tracked) most = 0.0f;
        if (kind == VehicleKind::Motorcycle) {
            float front = FLT_MAX, back = -FLT_MAX;
            for (const WheelRec& w : wheels->second) front = std::min(front, w.rest.z), back = std::max(back, w.rest.z);
            most = leanSteer(back - front, leanLimit(*v), 9.81f, speed);
        }
        for (const WheelRec& w : wheels->second) {
            auto* c = static_cast<VehicleWheel*>(world.get(ids.wheel, w.entity));
            if (!c) continue;
            const float steer = state ? std::clamp(state->steer * c->maxSteer * lock, -most, most) : 0.0f;
            // the ground under it: what this client has there
            const float radius = std::max(c->radius, 0.01f), up = std::max(c->travelUp, 0.0f);
            const float omega = 2.0f * kPi * std::max(c->springFrequency, 0.05f);
            const float down = std::min(std::max(c->travelDown, 0.0f), std::max(0.005f, 9.81f / (omega * omega)));
            const WorldPosition top = at.position + rotate(rotation, w.rest + kUp * up);
            const Vec3 below = rotate(rotation, kUp * -1.0f);
            WorldPosition point;
            float lift = -down;
            c->grounded = raycast(top, below, up + down + radius, e, point) ? 1u : 0u;
            if (c->grounded) {
                lift = std::clamp(up - (dot(point - top, below) - radius), -down, up);
                c->contact = point;
            }
            auto [shown, first] = before.lift.try_emplace(w.entity, lift);
            if (!first) shown->second += (lift - shown->second) * std::min(1.0f, dt * 20.0f);  // a ray is sharper than a tire
            // It rolls as fast as the ground passes under it, unless its tire slides.
            const Vec3 arm = rotate(rotation, w.rest);
            const Vec3 passing = velocity + cross(spinning, arm);
            const float rolls = jumped ? 0.0f : dot(passing, rotate(rotation, rotate(turn(kUp, -steer), kForward))) / radius;
            float turns = rolls;
            if (c->slip < 0.0f) {
                turns = rolls * std::max(0.0f, 1.0f + c->slip);
            } else if (c->slip > 0.0f && kind == VehicleKind::Tracked) {
                turns = rolls * (1.0f + c->slip);
            } else if (c->slip > 0.0f && state && state->gear != 0) {  // spun by the engine
                const std::vector<float> ratios = forwardGears(*v);
                const float ratio = state->gear < 0 ? -v->reverseGear : ratios[static_cast<size_t>(std::min<int32_t>(state->gear, static_cast<int32_t>(ratios.size())) - 1)];
                const float engine = state->rpm * v->maxRpm * 2.0f * kPi / 60.0f;
                const float whole = ratio * v->finalDrive;
                if (std::abs(whole) > 1.0e-3f) turns = rolls + (engine / whole - rolls) * std::min(1.0f, c->slip);
            }
            c->spin = std::remainder(c->spin + turns * dt, 2.0f * kPi);
            c->steerAngle = steer;
            c->lift = shown->second;
            place(world, ids, w, e, c->lift, steer, c->spin, pose);
        }
    }
    // What else is attached: its Transform does not come from the server either.
    if (ids.attachment == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(ids.attachment)) {
        if (mounts_.count(e) || !ridesVehicle(world, ids.attachment, ids.vehicle, e)) continue;
        Transform at;
        if (auto* t = static_cast<Transform*>(world.get(ids.transform, e)); t && pose(e, at)) {
            t->position = at.position;
            t->rotation = at.rotation;
        }
    }
}

}  // namespace me
