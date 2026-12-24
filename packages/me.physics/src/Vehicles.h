#pragma once
// The vehicles of one JoltPhysicsWorld (me/physics/VehicleComponents.h): a Jolt VehicleConstraint for every Vehicle
// whose body is dynamic here, made from the components and made again when they change (its speed, revs and gear stay).
// JoltPhysicsWorld.cpp owns the bodies and calls in here; nothing else sees this header.

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>

#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/physics/PhysicsWorld.h"
#include "me/world/ComponentRegistry.h"

namespace me {

class World;

// Whether an entity is attached to a vehicle, directly or through others (not by a bone: only clients know where those are).
bool ridesVehicle(const World& world, ComponentId attachment, ComponentId vehicle, EntityId e);

class VehicleSet {
public:
    // passThrough: colliders of two entities that never touch (Collider.ignore). isCharacter: a CharacterController.
    using Pairs = std::function<bool(EntityId, EntityId)>;
    using IsCharacter = std::function<bool(EntityId)>;
    VehicleSet(JPH::PhysicsSystem& system, bool server, Pairs passThrough, IsCharacter isCharacter);
    ~VehicleSet();
    VehicleSet(const VehicleSet&) = delete;
    VehicleSet& operator=(const VehicleSet&) = delete;

    // The body of an entity when it is dynamic here (else an invalid id).
    using BodyOf = std::function<JPH::BodyID(EntityId)>;
    // After the bodies followed the components: constraints made, changed and removed.
    void sync(World& world, const BodyOf& bodyOf);
    // The body is about to go (its shape changed, the entity is gone): the constraint goes first.
    void bodyRemoved(JPH::BodyID id);

    void beforeStep();
    void afterStep(World& world);  // writes VehicleWheel's state and, on the server, VehicleState

    bool has(EntityId e) const { return find(e) != nullptr; }
    size_t count() const;
    void setControls(EntityId e, std::span<const VehicleControls> steps);
    bool snapshot(EntityId e, VehicleSnapshot& out) const;
    void restore(EntityId e, const VehicleSnapshot& state);

    // Client: turns, steers and springs the wheels as shown (PhysicsWorld::showVehicles).
    using Raycast = std::function<bool(const WorldPosition& origin, Vec3 direction, float distance, EntityId ignore, WorldPosition& point)>;
    void show(World& world, float dt, const PhysicsWorld::PoseSource& pose, float alpha, const Raycast& raycast);

    // ---- contacts (called by the simulation's threads)
    // Client: bodies the server simulates and this client only lends to its prediction (JoltPhysicsWorld::beginVehicleSteps).
    void setBorrowed(std::unordered_set<EntityId> borrowed, float dt) {
        borrowed_ = std::move(borrowed);
        borrowedDt_ = dt;
    }
    bool anyContacts() const { return !vehicles_.empty(); }
    // False: the pair does not touch now.
    bool validate(const JPH::Body& a, const JPH::Body& b, const JPH::CollideShapeResult& result) const;
    // A character does not stop a vehicle: it is pushed out of the way.
    void adjust(const JPH::Body& a, const JPH::Body& b, JPH::ContactSettings& settings) const;

    struct Tester;  // finds the ground under a wheel
private:
    struct WheelRec {
        EntityId entity = kInvalidEntity;
        VehicleWheel config;
        Vec3 rest;            // its center at rest, in the vehicle's space
        float restLength = 0.0f;  // suspension length there
        // the last two steps, for showing it in between
        float previousSpin = 0, spin = 0, previousLift = 0, lift = 0, previousSteer = 0, steer = 0;
    };
    struct Rec {
        EntityId entity = kInvalidEntity;
        JPH::Ref<JPH::VehicleConstraint> constraint;
        std::unique_ptr<Tester> tester;
        JPH::BodyID body;
        VehicleKind kind = VehicleKind::Wheeled;  // what the constraint was made as
        uint64_t key = 0;
        Vehicle config;
        std::vector<WheelRec> wheels;
        std::vector<VehicleControls> controls;  // of the steps to come; empty: the component's
        size_t step = 0;
        Vec3 air;  // N: resistance and downforce in the forces of the simulation's current update
        VehicleControls used;    // of the last step
        float steer = 0.0f;      // -1..1, follows the controls in steerTime
        float safeBrake = 1.0f;  // a motorcycle: how much of the brakes keeps its rear wheel down
        float traction = 1.0f;   // how much of the gas the traction control lets through
        float clutch = 1.0f;     // manual gears: how far it grips after a change
        bool hasSaved = false;   // what it was doing when its constraint went (see bodyRemoved)
        VehicleSnapshot saved;
        bool seen = false;
    };
    // A wheel as this client shows it, when the vehicle is not simulated here.
    struct Shown {
        WorldPosition position;  // of the vehicle, a frame ago
        Quat rotation;
        float steer = 0.0f;
        float speed = 0.0f;  // smoothed
        float quiet = 0.0f;  // seconds without any change
        bool placed = false;
        std::unordered_map<EntityId, float> lift;
    };
    // An attached wheel is moved by writing its Attachment on clients: what was there before, and what was written.
    struct Mount {
        EntityId parent = kInvalidEntity;
        Vec3 position, shownPosition;
        Quat rotation, shownRotation;
        bool seen = false;
    };
    struct Ids {
        Ids() = default;
        explicit Ids(const ComponentRegistry& r);
        ComponentId transform = kInvalidComponent, attachment = kInvalidComponent, vehicle = kInvalidComponent, wheel = kInvalidComponent,
                    state = kInvalidComponent, body = kInvalidComponent;
    };

    const Rec* find(EntityId e) const {
        auto it = vehicles_.find(e);
        return it != vehicles_.end() && it->second.constraint ? &it->second : nullptr;
    }
    Rec* find(EntityId e) { return const_cast<Rec*>(static_cast<const VehicleSet*>(this)->find(e)); }
    // The wheels of every vehicle in entity order: the same order on every machine.
    void collectWheels(World& world, const Ids& ids);
    Vec3 restOf(const Attachment& a, EntityId wheel);
    void build(Rec& rec, const RigidBody* rb);
    void drop(Rec& rec);
    static float spinning(const JPH::VehicleConstraint& constraint, const Rec& rec, float forward, float steer);
    static void driveTracks(Rec& rec, JPH::VehicleConstraint& constraint, float throttle, float brake, float speed);
    void applyControls(Rec& rec, JPH::VehicleConstraint& c, float dt, bool firstStep);
    void writeWheels(World& world, const Ids& ids, Rec& rec);
    void place(World& world, const Ids& ids, const WheelRec& wheel, EntityId vehicle, float lift, float steer, float spin,
               const PhysicsWorld::PoseSource& pose);

    JPH::PhysicsSystem& system_;
    const bool server_;
    Pairs passThrough_;
    IsCharacter isCharacter_;
    std::map<EntityId, Rec> vehicles_;  // ordered: constraints are made in the same order everywhere
    std::unordered_map<EntityId, std::vector<WheelRec>> wheels_;  // by vehicle, from the last collectWheels
    std::unordered_map<EntityId, Mount> mounts_;
    std::unordered_map<EntityId, Shown> shown_;
    std::unordered_set<EntityId> borrowed_;
    float borrowedDt_ = 1.0f / 60.0f;
};

}  // namespace me
