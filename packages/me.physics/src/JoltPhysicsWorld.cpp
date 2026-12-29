#include "me/physics/JoltPhysics.h"
#include "ColliderShapes.h"
#include "SoftBodySimulation.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

// clang-format off
#include <Jolt/Jolt.h>
// clang-format on
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/GearConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/PulleyConstraint.h>
#include <Jolt/Physics/Constraints/RackAndPinionConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/world/Spline.h"
#include "me/world/World.h"

#include "BodySettings.h"
#include "ContactRules.h"
#include "GroundSeams.h"
#include "PathJoint.h"
#include "ShapeQueries.h"
#include "PlacedBodies.h"
#include "TerrainBodies.h"
#include "Vehicles.h"

namespace me {

namespace {

// ---------------------------------------------------------------- layers
// A Jolt object layer is the collision layer of the collider (Project Settings > Physics > Layers,
// 0..31) times two, plus 1 for things that move: static bodies sit in their own broad phase tree
// and never collide with each other. Who collides with whom comes from the project's layer matrix.
namespace Layers {
constexpr JPH::ObjectLayer kStatic = 0;  // layer 0 ("Default"), static
constexpr JPH::ObjectLayer encode(uint32_t layer, bool moving) {
    return static_cast<JPH::ObjectLayer>(((layer % PhysicsSettings::kMaxLayers) << 1) | (moving ? 1u : 0u));
}
constexpr uint32_t layerOf(JPH::ObjectLayer o) { return static_cast<uint32_t>(o) >> 1; }
constexpr bool isMoving(JPH::ObjectLayer o) { return (o & 1u) != 0; }
}  // namespace Layers
namespace BroadPhaseLayers {
constexpr JPH::BroadPhaseLayer kStatic(0);
constexpr JPH::BroadPhaseLayer kMoving(1);
constexpr unsigned kCount = 2;
}  // namespace BroadPhaseLayers

class BroadPhaseLayerMap final : public JPH::BroadPhaseLayerInterface {
public:
    unsigned GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::kCount; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return Layers::isMoving(layer) ? BroadPhaseLayers::kMoving : BroadPhaseLayers::kStatic;
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer == BroadPhaseLayers::kStatic ? "Static" : "Moving";
    }
#endif
};

class ObjectVsBroadPhase final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer bp) const override {
        return Layers::isMoving(layer) ? true : bp == BroadPhaseLayers::kMoving;
    }
};

// The project's layer matrix (one per physics world: settings can differ between play sessions).
class ObjectPairs final : public JPH::ObjectLayerPairFilter {
public:
    explicit ObjectPairs(const std::array<uint32_t, PhysicsSettings::kMaxLayers>& masks) : masks_(masks) {}
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        if (!Layers::isMoving(a) && !Layers::isMoving(b)) return false;  // static vs static never
        return (masks_[Layers::layerOf(a)] >> Layers::layerOf(b) & 1u) != 0;
    }
    bool collides(uint32_t a, uint32_t b) const { return (masks_[a % PhysicsSettings::kMaxLayers] >> (b % PhysicsSettings::kMaxLayers) & 1u) != 0; }

private:
    std::array<uint32_t, PhysicsSettings::kMaxLayers> masks_;
};

// Queries: only bodies on the layers of a mask (bit n = layer n).
class LayerMaskFilter final : public JPH::ObjectLayerFilter {
public:
    explicit LayerMaskFilter(uint32_t mask) : mask_(mask) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return (mask_ >> Layers::layerOf(layer) & 1u) != 0; }

private:
    uint32_t mask_;
};

// Which entity an entity never collides with (Collider.ignore; only the ones that name one), and whether it is there only
// for the others that name the same one (Collider.internal). Read by the simulation's threads; changed only between steps.
struct Ignored {
    EntityId entity = kInvalidEntity;
    bool internal = false;
};
using IgnoredEntities = std::unordered_map<EntityId, Ignored>;
const Ignored* ignoredBy(const IgnoredEntities& ignored, EntityId e) {
    const auto it = ignored.find(e);
    return it != ignored.end() ? &it->second : nullptr;
}
bool ignoresEntity(const IgnoredEntities& ignored, EntityId e, EntityId other) {
    const Ignored* i = ignoredBy(ignored, e);
    return i && i->entity == other;
}
bool isInternal(const IgnoredEntities& ignored, EntityId e) {
    const Ignored* i = ignoredBy(ignored, e);
    return i && i->internal;
}
// Colliders that pass through each other: one ignores the other, or one is internal to something the other is no part of.
bool passThrough(const IgnoredEntities& ignored, EntityId a, EntityId b) {
    const Ignored* ia = ignoredBy(ignored, a);
    const Ignored* ib = ignoredBy(ignored, b);
    if ((ia && ia->entity == b) || (ib && ib->entity == a)) return true;
    return ((ia && ia->internal) || (ib && ib->internal)) && !(ia && ib && ia->entity == ib->entity);
}

// Ignores bodies that belong to one entity, and those of entities that ignore it (raycast "ignore", a character
// walking: its ragdoll, what it holds).
class IgnoreEntityFilter final : public JPH::BodyFilter {
public:
    // `both`: also what the entity itself ignores (it moves, not only looks)
    IgnoreEntityFilter(EntityId e, const IgnoredEntities& ignored, bool both = false) : entity_(e), ignored_(ignored), both_(both) {}
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        const auto other = static_cast<EntityId>(body.GetUserData());
        if (other == entity_ || (both_ && body.IsSoftBody())) return false;  // (characters push soft bodies and walk through them)
        if (ignored_.empty()) return true;
        return !isInternal(ignored_, other) && !ignoresEntity(ignored_, other, entity_) && !(both_ && ignoresEntity(ignored_, entity_, other));
    }

private:
    EntityId entity_;
    const IgnoredEntities& ignored_;
    bool both_;
};

// Zones see only what moves (dynamic and kinematic bodies, characters): static level geometry
// overlapping a zone is not "in" it. And only the layers the zone's layer collides with.
class MovingOnlyBroadPhase final : public JPH::BroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::BroadPhaseLayer layer) const override { return layer == BroadPhaseLayers::kMoving; }
};
class ZoneObjects final : public JPH::ObjectLayerFilter {
public:
    ZoneObjects(const ObjectPairs& pairs, uint32_t zoneLayer) : pairs_(pairs), zone_(zoneLayer) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return Layers::isMoving(layer) && pairs_.collides(zone_, Layers::layerOf(layer)); }

private:
    const ObjectPairs& pairs_;
    uint32_t zone_;
};

// Bodies a shape overlaps (a body can be reported once per sub-shape: callers sort and dedupe).
class BodyCollector final : public JPH::CollideShapeCollector {
public:
    void AddHit(const JPH::CollideShapeResult& result) override { bodies.push_back(result.mBodyID2); }
    std::vector<JPH::BodyID> bodies;
};

// Bodies joined by a Joint without collideConnected pass through each other (a door and its frame,
// the links of a chain), and so do entities one of which ignores the other (Collider.ignore). Read by the simulation's threads; changed only between steps.
class JointContactFilter final : public JPH::ContactListener {
public:
    JPH::ValidateResult OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg, const JPH::CollideShapeResult& result) override {
        if (!pairs.empty() && pairs.count(key(a.GetID(), b.GetID()))) return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
        if (!ignored.empty()) {
            const auto ea = static_cast<EntityId>(a.GetUserData()), eb = static_cast<EntityId>(b.GetUserData());
            if (passThrough(ignored, ea, eb)) return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
        }
        if (vehicles && !vehicles->validate(a, b, result)) return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
        return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }
    void OnContactAdded(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold&, JPH::ContactSettings& settings) override {
        if (vehicles && vehicles->anyContacts()) vehicles->adjust(a, b, settings);
    }
    void OnContactPersisted(const JPH::Body& a, const JPH::Body& b, const JPH::ContactManifold&, JPH::ContactSettings& settings) override {
        if (vehicles && vehicles->anyContacts()) vehicles->adjust(a, b, settings);
    }
    static uint64_t key(JPH::BodyID x, JPH::BodyID y) {
        uint64_t a = x.GetIndexAndSequenceNumber(), b = y.GetIndexAndSequenceNumber();
        if (a > b) std::swap(a, b);
        return a << 32 | b;
    }
    std::unordered_set<uint64_t> pairs;
    IgnoredEntities ignored;
    const VehicleSet* vehicles = nullptr;
};

// ---------------------------------------------------------------- process-wide Jolt setup

struct JoltGlobals {
    std::unique_ptr<JPH::JobSystemThreadPool> jobs;
    BroadPhaseLayerMap broadPhaseLayers;
    ObjectVsBroadPhase objectVsBroadPhase;
};

JoltGlobals& jolt() {
    static JoltGlobals* globals = [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        auto* g = new JoltGlobals();  // lives until the process ends (worlds may outlive statics)
        int threads = static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 2u, 9u)) - 1;
        // shared by every physics world of the process; map instances tick side by side (ServerHost),
        // so several worlds update at once: one barrier each, more jobs in flight
        g->jobs = std::make_unique<JPH::JobSystemThreadPool>(4 * JPH::cMaxPhysicsJobs, 256, threads);
        return g;
    }();
    return *globals;
}

// ---------------------------------------------------------------- conversions

JPH::Vec3 toJ(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
JPH::RVec3 toJR(const WorldPosition& v) { return JPH::RVec3(JPH::Real(v.exactX()), JPH::Real(v.exactY()), JPH::Real(v.exactZ())); }
Vec3 fromJ(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
#ifdef JPH_DOUBLE_PRECISION
WorldPosition fromJ(JPH::RVec3Arg v) { return WorldPosition::at(v.GetX(), v.GetY(), v.GetZ()); }
#endif

// Transform.rotation <-> Jolt (both x, y, z, w). A zero quaternion (default-initialized) is no rotation.
JPH::Quat toJ(const Quat& q) {
    const Quat n = me::normalize(q);
    return JPH::Quat(n.x, n.y, n.z, n.w);
}
Quat fromJ(JPH::QuatArg q) {
    const JPH::Quat n = q.Normalized();
    return {n.GetX(), n.GetY(), n.GetZ(), n.GetW()};
}
bool sameRotation(const Quat& a, const Quat& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }

Vec3 finiteOr0(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) ? v : Vec3{}; }

bool nearlyEqual(const WorldPosition& a, const WorldPosition& b, float eps = 1e-5f) {
    const Vec3 d = a - b;
    return std::abs(d.x) <= eps && std::abs(d.y) <= eps && std::abs(d.z) <= eps;
}


// The components a physics world reads when it follows the game's world (me/world/ComponentRegistry.h:
// resolved once per registry). Model and Terrain belong to packages physics does not link: by name.
struct PhysicsComponents {
    PhysicsComponents() = default;
    explicit PhysicsComponents(const ComponentRegistry& r)
        : transform(r, kTransformName), collider(r, kColliderName), rigidBody(r, kRigidBodyName), character(r, kCharacterControllerName),
          joint(r, kJointName), surface(r, kPhysicsSurfaceName), parts(r), model(r.idOf("MultiEngine.Model")), terrain(r.idOf("MultiEngine.Terrain")), fixed(r.idOf("MultiEngine.Static")) {
        if (model != kInvalidComponent)
            for (const FieldDesc& f : r.get(model).fields)
                if (f.name == "mesh" && f.kind == FieldKind::Asset && f.size == sizeof(uint64_t)) modelMesh = f.offset;
    }
    ComponentHandle<Transform> transform;
    ComponentHandle<Collider> collider;
    ComponentHandle<RigidBody> rigidBody;
    ComponentHandle<CharacterController> character;
    ComponentHandle<Joint> joint{};
    ComponentHandle<PhysicsSurface> surface{};
    ColliderComponents parts;
    ComponentId model = kInvalidComponent, terrain = kInvalidComponent, fixed = kInvalidComponent;
    uint32_t modelMesh = UINT32_MAX;  // where Model keeps its mesh
};

uint64_t hashBytes(const void* data, size_t size) {
    return fnv1a64(std::string_view(static_cast<const char*>(data), size));
}

}  // namespace

void ensureJolt() { jolt(); }

// ============================================================================ Impl

struct JoltPhysicsWorld::Impl {
    struct BodyRec {
        JPH::BodyID id;
        uint64_t key = 0;
        // its shape: what it is made from and where its parts sit (Collider.body); changed in place, the body stays
        uint64_t shapeKey = 0, placeKey = 0;
        JPH::Ref<JPH::MutableCompoundShape> movable;  // once its parts moved
        JPH::EMotionType motion = JPH::EMotionType::Static;
        bool lockRotation = false;
        WorldPosition position;  // what physics last wrote / was told, to notice changes made by game code
        Quat rotation;
        Vec3 velocity, angularVelocity;
        uint64_t mass = 0, tuning = 0;  // the settings it was last given (BodySettings.h)
        bool awake = true;              // it was simulated in the last step
        bool character = false;  // a client's proxy of a CharacterController
        bool simulated = false;  // client: dynamic on the server
        Vec3 shownVelocity, shownSpin;  // client, simulated: how it moves as shown
        bool seen = false;
        // While its mesh is made in the background: it has the triangles in these boxes only (in its space), of the shape with
        // this key. Empty: its whole shape.
        std::vector<JPH::AABox> cut;
        uint64_t cutOf = 0;
    };
    // Something game code did to a body, for the beginning of the next step.
    struct Push {
        enum class What : uint8_t { Push, Sleep, Wake } what = What::Push;
        EntityId entity = kInvalidEntity;
        BodyPush kind = BodyPush::Force;
        bool atPoint = false;
        Vec3 value;
        WorldPosition point;
    };
    struct CharRec {
        JPH::Ref<JPH::CharacterVirtual> character;
        float radius = 0, height = 0;
        uint32_t layer = 0;
        float yaw = 0;
        WorldPosition position;  // last written into the Transform
        Vec3 velocity;  // last written into CharacterController.velocity
        bool seen = false;
    };

    // A zone (Collider.trigger): no body, only its shape where the entity is, and what is inside.
    struct TriggerRec {
        JPH::RefConst<JPH::Shape> shape;
        uint64_t key = 0;
        WorldPosition position;
        Quat rotation;
        uint32_t layer = 0;
        std::vector<EntityId> inside;  // sorted
        bool seen = false;
    };

    // A Joint: its constraint (while both bodies exist) and its frames, kept so that a body made again (its
    // collider edited) is joined where it was first joined, with the same zero angle / position.
    struct JointRec {
        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        JPH::BodyID a, b;    // b invalid: the world
        uint64_t key = 0;    // what the frames were made from (type, connected, anchor, axis, ...)
        uint64_t tuning = 0; // the limits, motor, spring and friction last given to the constraint
        bool framed = false;
        Vec3 pointA, axisA, normalA;  // in the entity's space (scaled)
        WorldPosition pointB;
        Vec3 axisB, normalB;   // in the connected entity's space (world space for the world)
        float length = 0.0f;          // Distance, Pulley: when first joined
        JointKind type = JointKind::Hinge;
        // Gear: the hinges of the connected body and of its own; RackAndPinion: the pinion's hinge and the rack's slider
        JPH::Ref<JPH::TwoBodyConstraint> gear1, gear2;
        bool ownRack = false;   // RackAndPinion: its own body is the rack (else the pinion)
        float gearSign = 1.0f;  // Gear: -1 when one of its axes was turned around (jointAxisIn), so that the ratio means the same
        // Path: the curve it was made with, where on it the body is (meters) and how the body is turned there, as seen from
        // the curve (PathTurn::Keep: from the connected body)
        PathJoint path;
        uint64_t pathLimits = 0;
        float along = 0.0f;
        Quat pathRotation;
        // A position motor with a speed (Joint.motorSpeed): where it is on the way to its target
        bool easing = false;
        float eased = 0.0f, easedVelocity = 0.0f;
        float motorLoad = 0.0f;  // the motor's force or torque in the last step
        bool collide = false;
        bool seen = false;
    };

    JoltGlobals& globals;  // first: Jolt (allocator, factory) must be set up before any member below
    Role role;
    PhysicsSettings settings;
    uint32_t shapesCounted = 0;  // steps, for the statistics
    ObjectPairs pairs;  // the layer matrix (Jolt keeps a reference: declared before the system)
    JointContactFilter jointContacts;  // (also referenced by the system)
    JPH::TempAllocatorImplWithMallocFallback temp;  // (a pile-up that needs more than its block gets it from the heap)
    JPH::PhysicsSystem system;
    physics::GroundSeams seams{system};
    physics::ContactRules contacts{system, jointContacts, seams};
    std::mutex pushesMutex;
    std::vector<Push> pushes;
    std::unordered_map<EntityId, BodyRec> bodies;
    physics::GroundBodies ground{system, Layers::kStatic, uint64_t{settings.terrainCollisionMemory} << 20};
    std::unordered_map<EntityId, CharRec> characters;
    std::unordered_map<EntityId, std::vector<ColliderPart>> parts;  // the shapes other entities add to a body (collectParts)
    std::unordered_set<EntityId> partEntities;                      // colliders without a body of their own
    std::vector<ColliderPart> shapes;                               // of the body being synced (kept: no allocation per body)
    // Bodies and zones whose shapes are made in the background (Collider.background). `waiting`: what they waited for in the last
    // sync; `waitingNow`: in this one.
    std::unordered_map<EntityId, ShapesLoading> waiting, waitingNow;
    struct Unmade {  // a body that is not there yet, or only a part of its mesh
        EntityId entity = kInvalidEntity;
        const Collider* own = nullptr;
        Transform shown;
        std::vector<ColliderPart> shapes;
        ShapeUse use = ShapeUse::Fixed;
        int syncs = 0;
    };
    std::vector<Unmade> unmade, partial;
    // Parts of meshes made in this sync, for bodies that are not there yet.
    struct Cut {
        JoltShape shape;
        std::vector<JPH::AABox> boxes;
        uint64_t of = 0;
    };
    std::unordered_map<EntityId, Cut> cuts;
    std::map<EntityId, TriggerRec> triggers;  // ordered: events come out in entity order
    std::map<EntityId, JointRec> joints;      // ordered: JointBroken comes out in entity order
    bool jointPairsDirty = false;
    int32_t jointBrokenType = -1;
    std::unique_ptr<SoftBodies> soft;         // made by the first softBodies() (after `system`: gone before it)
    size_t addedSinceOptimize = 0;
    // the world whose EventBus gets the zone events, and their types there
    World* eventWorld = nullptr;
    int32_t enteredType = -1, exitedType = -1, startedType = -1, endedType = -1;
    std::vector<CollisionStarted> started;
    std::vector<CollisionEnded> ended;
    // vehicles (Vehicles.h); a client simulates only those it predicts
    std::unique_ptr<VehicleSet> vehicles;
    std::unordered_set<EntityId> predictedVehicles;
    std::unordered_set<EntityId> borrowed;  // between beginVehicleSteps and endVehicleSteps
    std::unique_ptr<JPH::JobSystemSingleThreaded> ownThread;
    World* steppedWorld = nullptr;

    Impl(Role r, const PhysicsSettings& s)
        : globals(jolt()), role(r), settings(s), pairs(s.collisionMasks), temp(r == Role::Server ? 16u * 1024 * 1024 : 2u * 1024 * 1024) {
        JoltGlobals& g = globals;
        // Clients only hold proxies of what is around them.
        const unsigned maxBodies = role == Role::Server ? settings.maxBodies : std::max(1024u, settings.maxBodies / 4);
        const bool server = role == Role::Server;
        const unsigned maxPairs = std::min(server && settings.maxBodyPairs ? settings.maxBodyPairs : maxBodies, JPH::PhysicsSystem::cMaxBodyPairsLimit);
        const unsigned maxContacts = std::min(server && settings.maxContacts ? settings.maxContacts : maxBodies / 2, JPH::PhysicsSystem::cMaxContactConstraintsLimit);
        system.Init(maxBodies, 0, maxPairs, maxContacts, g.broadPhaseLayers, g.objectVsBroadPhase, pairs);
        system.SetGravity(toJ(settings.gravity));
        system.SetContactListener(&contacts);
        JPH::PhysicsSettings solver = system.GetPhysicsSettings();
        solver.mNumVelocitySteps = settings.solverIterations;
        solver.mNumPositionSteps = settings.positionIterations;
        // (a client simulates only predicted vehicles, back and forth in time: how long they have been still means nothing)
        solver.mAllowSleeping = settings.sleepTime > 0.0f && role == Role::Server;
        solver.mTimeBeforeSleep = settings.sleepTime;
        solver.mPointVelocitySleepThreshold = settings.sleepSpeed;
        solver.mMinVelocityForRestitution = settings.bounceSpeed;
        system.SetPhysicsSettings(solver);
        vehicles = std::make_unique<VehicleSet>(
            system, role == Role::Server, [this](EntityId a, EntityId b) { return !jointContacts.ignored.empty() && passThrough(jointContacts.ignored, a, b); },
            [this](EntityId e) {
                if (characters.count(e)) return true;
                const auto it = bodies.find(e);
                return it != bodies.end() && it->second.character;
            });
        jointContacts.vehicles = vehicles.get();
    }

    ~Impl() {
        soft.reset();
        jointContacts.vehicles = nullptr;
        vehicles.reset();
        for (auto& [e, j] : joints)
            if (j.constraint) system.RemoveConstraint(j.constraint);
        joints.clear();
        characters.clear();  // removes inner bodies through CharacterVirtual's destructor
        JPH::BodyInterface& bi = system.GetBodyInterface();
        for (auto& [e, rec] : bodies) {
            bi.RemoveBody(rec.id);
            bi.DestroyBody(rec.id);
        }
    }

    JPH::BodyInterface& bi() { return system.GetBodyInterface(); }

    void removeBody(BodyRec& rec) {
        dropJointsOf(rec.id);  // a constraint must never outlive its bodies
        wakeAround(rec.id);    // what lies on it falls
        vehicles->bodyRemoved(rec.id);
        bi().RemoveBody(rec.id);
        bi().DestroyBody(rec.id);
    }

    // ---- the shapes of a body

    // A collider as one shape of a body. One that collides as a model without naming it takes the entity's Model (package
    // me.rendering: found by name, physics does not link the renderer).
    ColliderPart partOf(const World& world, const PhysicsComponents& ids, EntityId e, const Collider& c, Vec3 scale, const ColliderPlace& place) const {
        ColliderPart part{e, c, scale, place};
        if (usesModel(c) && c.mesh == 0 && ids.modelMesh != UINT32_MAX)
            if (const auto* model = static_cast<const uint8_t*>(world.get(ids.model, e))) std::memcpy(&part.collider.mesh, model + ids.modelMesh, sizeof(uint64_t));
        return part;
    }

    // The colliders that add a shape to another entity's body (Collider.body, me/physics/ColliderParts.h), by body and in
    // entity order: the same on the server and on clients, whatever order they came in.
    void collectParts(const World& world, const PhysicsComponents& ids) {
        parts.clear();
        partEntities.clear();
        const ColliderComponents& c = ids.parts;
        world.forEachWith(ids.collider.id, [&](EntityId e, const void* data) {
            const auto* collider = static_cast<const Collider*>(data);
            if (collider->body == kInvalidEntity || collider->body == e || world.has(ids.character, e)) return;
            const EntityId body = colliderBody(world, c, e);
            // A part without its body collides with nothing until it comes. A client may not know a body the server has (it is
            // in another cell of a streaming map, or fixed geometry with an id of its own there): the part stands where it is.
            if (body == kInvalidEntity || !world.alive(body)) {
                if (role == Role::Server && (ids.fixed == kInvalidComponent || !world.has(ids.fixed, e))) partEntities.insert(e);
                return;
            }
            const Collider* own = world.get(c.collider, body);
            if (collider->trigger && !(own && own->trigger)) return;  // a zone of its own
            partEntities.insert(e);
            if (world.has(ids.character, body)) return;  // a character is its own capsule
            const Transform* t = world.get(c.transform, e);
            parts[body].push_back(partOf(world, ids, e, *collider, t ? t->scale : Vec3{1.0f, 1.0f, 1.0f}, colliderPlace(world, c, e)));
        });
        for (auto& [body, list] : parts)
            std::sort(list.begin(), list.end(), [](const ColliderPart& a, const ColliderPart& b) { return a.entity < b.entity; });
    }

    // ---- bodies

    static bool identity(const ColliderPlace& p) { return lengthSq(p.position) == 0.0f && p.rotation.w == 1.0f; }
    static void shapeKeys(const std::vector<ColliderPart>& shapes, ShapeUse use, uint64_t& shape, uint64_t& place) {
        shape = static_cast<uint64_t>(use);
        place = 0;
        for (const ColliderPart& p : shapes) {
            shape = hashCombine(hashCombine(shape, colliderKey(p.collider, p.scale)), p.entity);
            if (shapes.size() > 1 || !identity(p.place)) place = hashCombine(place, placeKey(p.place));
        }
    }

    // ---- shapes made in the background

    // Whether the shapes of `e` can be made without waiting for a file.
    bool loaded(EntityId e, const std::vector<ColliderPart>& of, ShapeUse use) {
        ShapesLoading loading;
        const bool ready = shapesReady(of, use, loading);
        if (loading.bounds.empty()) return true;
        if (const auto last = waiting.find(e); last != waiting.end()) {
            loading.syncs = last->second.syncs + 1;
            loading.nothingIn = last->second.nothingIn;
            loading.nothingOf = last->second.nothingOf;
        }
        waitingNow[e] = std::move(loading);  // (held until the body is made)
        return ready;
    }

    // What needs something to stand on or to run into at once: characters, and bodies that are simulated and awake. Each
    // with what it passes in the next moments.
    std::vector<JPH::AABox> movers() {
        constexpr float kSeconds = 0.25f, kMargin = 2.0f;
        std::vector<JPH::AABox> boxes;
        const auto add = [&](JPH::AABox box, JPH::Vec3 velocity) {
            if (!std::isfinite(velocity.LengthSq()) || !std::isfinite(box.GetCenter().LengthSq())) return;
            box.Encapsulate(JPH::AABox(box.mMin + velocity * kSeconds, box.mMax + velocity * kSeconds));
            box.ExpandBy(JPH::Vec3::sReplicate(kMargin));
            boxes.push_back(box);
        };
        for (const auto& [e, rec] : characters)
            if (rec.seen) add(rec.character->GetShape()->GetWorldSpaceBounds(rec.character->GetCenterOfMassTransform(), JPH::Vec3::sReplicate(1.0f)), rec.character->GetLinearVelocity());
        JPH::BodyIDVector ids;
        for (const JPH::EBodyType type : {JPH::EBodyType::RigidBody, JPH::EBodyType::SoftBody}) {
            system.GetActiveBodies(type, ids);
            for (const JPH::BodyID id : ids) {
                JPH::BodyLockRead lock(system.GetBodyLockInterface(), id);
                if (lock.Succeeded() && !lock.GetBody().IsKinematic()) add(lock.GetBody().GetWorldSpaceBounds(), lock.GetBody().GetLinearVelocity());
            }
        }
        return boxes;
    }

    // Those of `unmade` that something moves at: their shapes are made now, on all cores. The others come when they are ready.
    // Of a large mesh only the part around what moves is made now (`cuts`): a piece of ground reaches much further than
    // anything on it can see, and the whole of it takes milliseconds. What leaves that part gets the next one.
    std::vector<const Unmade*> neededNow() {
        std::vector<const Unmade*> needed;
        if (unmade.empty() && partial.empty()) return needed;
        ME_PROFILE_SCOPE("Physics: shapes in the background");
        const std::vector<JPH::AABox> boxes = movers();
        if (boxes.empty()) return needed;
        // Where the box of a mesh is not known yet, it is read now only for an entity near something that moves, and once more
        // further around when it is still not known in the next sync (a mesh that reaches far from its entity).
        constexpr float kNear = 64.0f, kFar = 512.0f;
        constexpr float kAhead = 8.0f;  // how much more than it needs now a part has around what moves
        std::vector<MissingShape> missing;
        struct Cutting {
            const Unmade* body = nullptr;
            Cut cut;
            CutResult result = CutResult::Whole;
        };
        std::vector<Cutting> cutting;
        const auto look = [&](const Unmade& u, BodyRec* there) {
            const JPH::Vec3 at = toJ(u.shown.position);
            const float reach = u.syncs == 0 ? kNear : kFar;
            const bool near = std::any_of(boxes.begin(), boxes.end(), [&](const JPH::AABox& b) { return b.GetSqDistanceTo(at) < reach * reach; });
            Vec3 low, high;
            if (!shapesBounds(u.shapes, u.use, near, low, high)) return;
            const JPH::Mat44 place = JPH::Mat44::sRotationTranslation(toJ(u.shown.rotation), at);
            const JPH::AABox box = JPH::AABox(toJ(low), toJ(high)).Transformed(place);
            std::vector<JPH::AABox> movers;  // at the shape, in its space
            for (const JPH::AABox& b : boxes)
                if (b.Overlaps(box)) movers.push_back(b.Transformed(place.InversedRotationTranslation()));
            if (movers.empty()) return;
            uint64_t shape = 0, parts = 0;
            shapeKeys(u.shapes, u.use, shape, parts);
            const auto covered = [&](const std::vector<JPH::AABox>& by, uint64_t of) {
                return of == shape && std::all_of(movers.begin(), movers.end(), [&](const JPH::AABox& m) {
                           return std::any_of(by.begin(), by.end(), [&](const JPH::AABox& b) { return b.Contains(m); });
                       });
            };
            if (there && covered(there->cut, there->cutOf)) return;
            if (const auto w = waitingNow.find(u.entity); !there && w != waitingNow.end() && covered(w->second.nothingIn, w->second.nothingOf)) return;
            if (u.shapes.size() == 1 && u.use != ShapeUse::Dynamic && static_cast<ColliderShape>(u.shapes[0].collider.shape) == ColliderShape::Mesh &&
                u.shapes[0].entity == u.entity) {
                for (JPH::AABox& m : movers) m.ExpandBy(JPH::Vec3::sReplicate(kAhead));
                cutting.push_back({&u, {nullptr, std::move(movers), shape}});
                return;
            }
            needed.push_back(&u);
            missingShapes(u.shapes, u.use, missing);
        };
        const auto inParallel = [](size_t count, const auto& make) {
            if (count == 1) make(size_t{0});
            else if (count > 1)
                me::JobSystem::instance().parallelFor(count, 1, [&](size_t begin, size_t end, unsigned) {
                    for (size_t i = begin; i < end; ++i) make(i);
                });
        };
        for (const Unmade& u : unmade) look(u, nullptr);
        for (const Unmade& u : partial) look(u, &bodies.at(u.entity));
        inParallel(cutting.size(), [&](size_t i) { cutting[i].result = cutMeshShape(cutting[i].body->shapes[0], cutting[i].cut.boxes, cutting[i].cut.shape); });
        std::vector<const Unmade*> whole;  // (bodies with a part of their shape that need all of it)
        for (Cutting& c : cutting) {
            const EntityId e = c.body->entity;
            const auto there = bodies.find(e);
            if (c.result == CutResult::Whole) {
                (there != bodies.end() ? whole : needed).push_back(c.body);
                missingShapes(c.body->shapes, c.body->use, missing);
            } else if (there != bodies.end()) {
                BodyRec& rec = there->second;
                // (what the old part had and nothing is at any more is not needed; without triangles there it keeps its shape)
                if (c.result == CutResult::Made) {
                    if (rec.cutOf != c.cut.of) wakeAround(rec.id);  // (another mesh)
                    bi().SetShape(rec.id, c.cut.shape, false, JPH::EActivation::DontActivate);
                    rec.cut = std::move(c.cut.boxes);
                    rec.cutOf = c.cut.of;
                } else if (rec.cutOf == c.cut.of) {
                    rec.cut.insert(rec.cut.end(), c.cut.boxes.begin(), c.cut.boxes.end());
                }
            } else if (c.result == CutResult::Made) {
                needed.push_back(c.body);
                cuts.emplace(e, std::move(c.cut));
            } else {
                ShapesLoading& w = waitingNow[e];
                if (w.nothingOf != c.cut.of) w.nothingIn.clear();
                w.nothingOf = c.cut.of;
                w.nothingIn.insert(w.nothingIn.end(), c.cut.boxes.begin(), c.cut.boxes.end());
            }
        }
        inParallel(missing.size(), [&](size_t i) { missing[i].load(); });
        for (const Unmade* u : whole) syncShape(u->entity, bodies.at(u->entity), u->shapes, u->use, nullptr, u->shown.scale);
        return needed;
    }

    // Wakes up the bodies that touch this one (server: clients simulate nothing).
    void wakeAround(JPH::BodyID id) {
        if (role != Role::Server || system.GetNumBodies() == system.GetNumActiveBodies(JPH::EBodyType::RigidBody)) return;
        JPH::AABox box;
        {
            JPH::BodyLockRead lock(system.GetBodyLockInterface(), id);
            if (!lock.Succeeded()) return;
            box = lock.GetBody().GetWorldSpaceBounds();
        }
        box.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        bi().ActivateBodiesInAABox(box, MovingOnlyBroadPhase(), {});
    }

    // The shape of a living body follows its colliders: the body, its speed and its joints stay. Parts that only move (a
    // turret on a tank) are moved in place, without shifting the body's center of mass.
    void syncShape(EntityId e, BodyRec& rec, const std::vector<ColliderPart>& shapes, ShapeUse use, const RigidBody* rb, Vec3 scale) {
        uint64_t shapeKey = 0, placeKey = 0;
        shapeKeys(shapes, use, shapeKey, placeKey);
        if (rec.shapeKey == shapeKey && rec.placeKey == placeKey) return;
        if (rec.shapeKey != shapeKey && !loaded(e, shapes, use)) {  // (the old shape until the new one is there)
            if (!rec.cut.empty()) {
                Transform at;
                at.position = rec.position;
                at.rotation = rec.rotation;
                partial.push_back({e, nullptr, at, shapes, use});
            }
            return;
        }
        if (!rec.cut.empty()) {
            rec.cut.clear();
            if (rec.cutOf == shapeKey) {  // the rest of the same mesh: what is on it stays on it
                rec.shapeKey = shapeKey;
                rec.placeKey = placeKey;
                bi().SetShape(rec.id, compoundShape(shapes, use), false, JPH::EActivation::DontActivate);
                return;
            }
        }
        const bool dynamic = rec.motion == JPH::EMotionType::Dynamic;
        const JPH::EActivation wake = dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate;
        const bool onlyMoved = rec.shapeKey == shapeKey && shapes.size() > 1;
        rec.shapeKey = shapeKey;
        rec.placeKey = placeKey;
        if (!dynamic) wakeAround(rec.id);  // (what lay on the old shape)
        if (onlyMoved && rec.movable) {
            const JPH::Vec3 center = bi().GetShape(rec.id)->GetCenterOfMass();  // (it stays where it was)
            movePartsTo(*rec.movable, shapes);
            bi().NotifyShapeChanged(rec.id, center, false, wake);
            if (!dynamic) wakeAround(rec.id);
            return;
        }
        rec.movable = onlyMoved ? movableCompoundShape(shapes, use) : nullptr;
        JoltShape shape = rec.movable ? JoltShape(rec.movable.GetPtr()) : compoundShape(shapes, use);
        if (dynamic && rb) shape = physics::withCenterOfMass(shape, *rb, scale);
        dropJointsOf(rec.id);  // their frames count from the center of mass, which moves: made again from where they were first joined
        vehicles->bodyRemoved(rec.id);  // (a vehicle too, with the speed of its wheels and its gear)
        bi().SetShape(rec.id, shape, false, wake);
        bi().SetUserData(rec.id, physics::bodyUserData(static_cast<EntityId>(bi().GetUserData(rec.id)), shapes[0].entity));
        if (dynamic && rb) {
            JPH::BodyLockWrite lock(system.GetBodyLockInterface(), rec.id);
            if (lock.Succeeded()) physics::applyMass(lock.GetBody(), *rb);
        } else {
            wakeAround(rec.id);
        }
    }

    // `shapes`: every shape of the body (a character's proxy has its capsule instead). False: they are still being made in the
    // background, and there is no body yet.
    bool syncBody(EntityId e, const std::vector<ColliderPart>& shapes, uint32_t layer, const Transform& t, RigidBody* rb, bool characterProxy,
                  const CharacterController* cc, float dt, const PhysicsSurface* surface = nullptr) {
        JPH::EMotionType motion = JPH::EMotionType::Static;
        if (characterProxy) motion = JPH::EMotionType::Kinematic;
        else if (rb) motion = static_cast<BodyMotion>(rb->motion) == BodyMotion::Dynamic   ? JPH::EMotionType::Dynamic
                              : static_cast<BodyMotion>(rb->motion) == BodyMotion::Kinematic ? JPH::EMotionType::Kinematic
                                                                                             : JPH::EMotionType::Static;
        // Nothing left to simulate: it stands where it is, like something game code moves.
        if (motion == JPH::EMotionType::Dynamic && physics::allowedAxes(*rb) == JPH::EAllowedDOFs::None) motion = JPH::EMotionType::Kinematic;
        // Clients simulate nothing but the vehicles they predict: whatever else moves on the server is a kinematic proxy here.
        const bool simulated = role == Role::Client && motion == JPH::EMotionType::Dynamic;
        if (simulated && !predictedVehicles.count(e)) motion = JPH::EMotionType::Kinematic;

        // Clients collide with what the server simulates: the hull of a dynamic body's mesh.
        const ShapeUse use = characterProxy ? ShapeUse::Kinematic : useOf(rb);
        uint64_t key = characterProxy ? hashCombine(hashCombine(hashBytes(cc, 2 * sizeof(float)), cc->layer), 0xC4A2u)
                                      : hashCombine(layer, static_cast<uint64_t>(motion));
        const bool dynamic = motion == JPH::EMotionType::Dynamic;
        if (dynamic && lengthSq(rb->centerOfMass) > 0.0f) {
            const Vec3 com{rb->centerOfMass.x * t.scale.x, rb->centerOfMass.y * t.scale.y, rb->centerOfMass.z * t.scale.z};
            key = hashCombine(key, hashBytes(&com, sizeof(Vec3)));
        }
        const physics::SurfaceValues values = physics::surfaceOf(rb, surface, settings);
        const uint64_t mass = dynamic ? physics::massKey(*rb) : 0, tuning = physics::tuningKey(rb, values);
        if (rb && role == Role::Server) contacts.setReporting(e, rb->reportContacts != 0);
        auto it = bodies.find(e);
        const Cut* cut = nullptr;  // the part of its mesh that something needs now
        if (!characterProxy && (it == bodies.end() || it->second.key != key) && !loaded(e, shapes, use)) {
            if (it != bodies.end()) {
                it->second.seen = true;  // (as it was until the new one is there)
                return true;
            }
            const auto made = cuts.find(e);
            if (made == cuts.end()) return false;
            cut = &made->second;
        }
        if (it != bodies.end() && it->second.key != key) {  // motion, layer, ... edited: rebuild
            if (rb && it->second.motion == JPH::EMotionType::Dynamic && !dynamic) rb->angularVelocity = {};  // (not to spin on when it is let go)
            removeBody(it->second);
            bodies.erase(it);
            it = bodies.end();
        }

        const JPH::Quat rotation = toJ(t.rotation);
        if (it == bodies.end()) {
            JoltShape shape = characterProxy ? characterShape(cc->radius, cc->height) : cut ? cut->shape : compoundShape(shapes, use);
            if (dynamic) shape = physics::withCenterOfMass(shape, *rb, t.scale);
            JPH::BodyCreationSettings s(shape, toJR(t.position), rotation, motion,
                                        Layers::encode(characterProxy ? cc->layer : layer, motion != JPH::EMotionType::Static));
            s.mUserData = physics::bodyUserData(e, characterProxy ? e : shapes[0].entity);
            // the mass comes from applyMass below; of what is not simulated it does not matter (a mesh has none)
            s.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
            s.mMassPropertiesOverride.mMass = 1.0f;
            s.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity();
            JPH::Body* body = bi().CreateBody(s);
            if (!body) {
                logError("physics: body limit reached, entity {} has no collision", e);
                return true;
            }
            if (dynamic) physics::applyMass(*body, *rb);
            physics::tuneBody(bi(), system.GetBodyLockInterface(), body->GetID(), rb, values);
            if (dynamic) {  // (kinematic: moved by its Transform)
                body->SetLinearVelocityClamped(toJ(finiteOr0(rb->velocity)));
                body->SetAngularVelocityClamped(toJ(finiteOr0(rb->angularVelocity)));
            }
            bi().AddBody(body->GetID(), motion == JPH::EMotionType::Static ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
            ++addedSinceOptimize;
            BodyRec rec;
            rec.id = body->GetID();
            rec.key = key;
            if (cut) {
                rec.cut = cut->boxes;
                rec.cutOf = cut->of;
            } else if (!characterProxy) {
                shapeKeys(shapes, use, rec.shapeKey, rec.placeKey);
            }
            rec.motion = motion;
            rec.lockRotation = rb && rb->lockRotation;
            rec.position = t.position;
            rec.rotation = t.rotation;
            rec.velocity = rb ? rb->velocity : Vec3{};
            rec.angularVelocity = rb ? rb->angularVelocity : Vec3{};
            rec.mass = mass;
            rec.tuning = tuning;
            rec.character = characterProxy;
            rec.simulated = simulated;
            rec.seen = true;
            bodies.emplace(e, rec);
            return true;
        }

        BodyRec& rec = it->second;
        rec.seen = true;
        if (!characterProxy) syncShape(e, rec, shapes, use, rb, t.scale);
        if (rec.mass != mass || rec.tuning != tuning) {  // edited: it goes on with the new values
            if (rec.mass != mass) {
                JPH::BodyLockWrite lock(system.GetBodyLockInterface(), rec.id);
                if (lock.Succeeded()) physics::applyMass(lock.GetBody(), *rb);
            }
            if (rec.tuning != tuning) physics::tuneBody(bi(), system.GetBodyLockInterface(), rec.id, rb, values);
            rec.mass = mass;
            rec.tuning = tuning;
            rec.lockRotation = rb && rb->lockRotation;
            if (dynamic) bi().ActivateBody(rec.id);
            else wakeAround(rec.id);  // (what lies on it may slide now)
        }
        if (simulated && motion == JPH::EMotionType::Dynamic) return true;  // a predicted vehicle: its prediction moves it
        const bool moved = !nearlyEqual(t.position, rec.position) || !sameRotation(t.rotation, rec.rotation);
        if (simulated) shownMotion(rec, t, dt);
        if (moved) {
            if (motion == JPH::EMotionType::Kinematic && role == Role::Server) {
                bi().MoveKinematic(rec.id, toJR(t.position), rotation, std::max(dt, 1e-4f));  // pushes what is in the way
            } else {
                // static (rare), client proxies (just placed), dynamic teleported by game code
                wakeAround(rec.id);  // (what lies on it falls)
                bi().SetPositionAndRotation(rec.id, toJR(t.position), rotation,
                                            motion == JPH::EMotionType::Dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
            }
            rec.position = t.position;
            rec.rotation = t.rotation;
        } else if (motion == JPH::EMotionType::Kinematic && role == Role::Server) {
            // moved in the last tick and not in this one: without this it would drift on with the speed that took it there,
            // away from its Transform
            JPH::Vec3 linear, angular;
            bi().GetLinearAndAngularVelocity(rec.id, linear, angular);
            if (linear != JPH::Vec3::sZero() || angular != JPH::Vec3::sZero()) {
                bi().SetLinearAndAngularVelocity(rec.id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
                bi().SetPositionAndRotation(rec.id, toJR(t.position), rotation, JPH::EActivation::DontActivate);
            }
        }
        if (rb && motion == JPH::EMotionType::Dynamic && !nearlyEqual(rb->velocity, rec.velocity)) {
            bi().SetLinearVelocity(rec.id, toJ(finiteOr0(rb->velocity)));  // game code pushed it
            rec.velocity = rb->velocity;
        }
        if (rb && motion == JPH::EMotionType::Dynamic && !nearlyEqual(rb->angularVelocity, rec.angularVelocity)) {
            bi().SetAngularVelocity(rec.id, toJ(finiteOr0(rb->angularVelocity)));
            rec.angularVelocity = rb->angularVelocity;
        }
        return true;
    }
    // What the body of an entity with this RigidBody (null: none) does with its shapes.
    static ShapeUse useOf(const RigidBody* rb) {
        if (!rb) return ShapeUse::Fixed;
        const auto motion = static_cast<BodyMotion>(rb->motion);
        return motion == BodyMotion::Dynamic ? ShapeUse::Dynamic : motion == BodyMotion::Kinematic ? ShapeUse::Kinematic : ShapeUse::Fixed;
    }

    // ---- what game code does to bodies between steps

    void queue(Push push) {
        std::lock_guard lock(pushesMutex);
        pushes.push_back(push);
    }

    // `parts`: the step is simulated in so many runs. An impulse goes into the first; a force acts in all of them (the last one
    // clears the queue). `seconds`: how long this one is.
    void applyPushes(int part, int parts, float seconds) {
        std::lock_guard lock(pushesMutex);
        for (const Push& p : pushes) {
            const bool lasting = p.what == Push::What::Push && (p.kind == BodyPush::Force || p.kind == BodyPush::Torque);
            if (part > 0 && !lasting) continue;
            const auto it = bodies.find(p.entity);
            if (it == bodies.end() && soft && p.what == Push::What::Push && (p.kind == BodyPush::Impulse || p.kind == BodyPush::Force))
                soft->addImpulse(p.entity, p.kind == BodyPush::Force ? p.value * seconds : p.value);  // (the whole of it, wherever it is pushed)
            if (it == bodies.end() || it->second.motion != JPH::EMotionType::Dynamic) continue;
            const JPH::BodyID id = it->second.id;
            if (p.what != Push::What::Push) {
                if (p.what == Push::What::Wake) bi().ActivateBody(id);
                else bi().DeactivateBody(id);
                continue;
            }
            const JPH::Vec3 value = toJ(p.value);
            switch (p.kind) {
                case BodyPush::Force:
                    if (p.atPoint) bi().AddForce(id, value, toJR(p.point));
                    else bi().AddForce(id, value);
                    break;
                case BodyPush::Torque: bi().AddTorque(id, value); break;
                case BodyPush::Impulse:
                    if (p.atPoint) bi().AddImpulse(id, value, toJR(p.point));
                    else bi().AddImpulse(id, value);
                    break;
                case BodyPush::AngularImpulse: bi().AddAngularImpulse(id, value); break;
            }
            bi().ActivateBody(id);
        }
        if (part + 1 == parts) pushes.clear();
    }

    // Surfaces of the entities with a PhysicsSurface (beside a Collider or a terrain), where this world has them.
    void syncSurfaces(World& world, const PhysicsComponents& ids, const PoseSource* pose) {
        if (!ids.surface) return;
        contacts.beginSurfaces();
        for (EntityId e : world.entitiesWith(ids.surface.id)) {
            const bool part = partEntities.count(e) != 0;  // a shape of another entity's body with a surface of its own
            const EntityId body = part ? colliderBody(world, ids.parts, e) : e;
            const auto* t = world.alive(body) ? static_cast<const Transform*>(world.get(ids.transform.id, body)) : nullptr;
            if (!t) continue;
            Transform shown = *t;
            if (role == Role::Client && pose && *pose) (*pose)(body, shown);
            if (part) {
                const ColliderPlace place = colliderPlace(world, ids.parts, e);
                const Quat turn = me::normalize(shown.rotation);
                shown.position = shown.position + rotate(turn, place.position);
                shown.rotation = turn * place.rotation;
            }
            contacts.setSurface(e, *static_cast<const PhysicsSurface*>(world.get(ids.surface.id, e)), shown.position, shown.rotation, part ? body : kInvalidEntity);
        }
        for (EntityId e : contacts.endSurfaces())
            if (const auto it = bodies.find(e); it != bodies.end()) {
                bi().InvalidateContactCache(it->second.id);
                wakeAround(it->second.id);
            } else if (ground.terrains.has(e)) {
                if (const JPH::BodyID terrain = ground.terrains.bodyOf(e); !terrain.IsInvalid()) {
                    bi().InvalidateContactCache(terrain);
                    wakeAround(terrain);
                }
            }
    }

    // Client: how fast something the server simulates moves as shown (what a predicted vehicle that hits it needs to know).
    static void shownMotion(BodyRec& rec, const Transform& t, float dt) {
        rec.shownVelocity = rec.shownSpin = {};
        if (dt <= 0.0f) return;
        const Vec3 velocity = (t.position - rec.position) * (1.0f / dt);
        if (lengthSq(velocity) > 300.0f * 300.0f) return;  // placed somewhere else
        Quat d = me::normalize(t.rotation) * conjugate(me::normalize(rec.rotation));
        if (d.w < 0.0f) d = {-d.x, -d.y, -d.z, -d.w};
        rec.shownVelocity = velocity;
        rec.shownSpin = Vec3{d.x, d.y, d.z} * (2.0f / dt);
    }

    // Client: what the predicted vehicles may run into in the next moments moves when it is hit, instead of standing like
    // a wall. Lent to the prediction only: afterwards it is again where the server has it.
    void lendBodies() {
        constexpr float kAround = 12.0f, kSeconds = 0.5f;
        borrowed.clear();
        for (EntityId v : predictedVehicles) {
            const auto it = bodies.find(v);
            if (it == bodies.end() || it->second.motion != JPH::EMotionType::Dynamic) continue;
            const WorldPosition at = fromJ(bi().GetPosition(it->second.id));
            const float reach = kAround + kSeconds * bi().GetLinearVelocity(it->second.id).Length();
            for (auto& [e, rec] : bodies)
                if (rec.simulated && rec.motion == JPH::EMotionType::Kinematic && lengthSq(rec.position - at) < reach * reach) borrowed.insert(e);
        }
        std::erase_if(borrowed, [&](EntityId e) {
            const BodyRec& rec = bodies.at(e);
            if (bi().GetShape(rec.id)->MustBeStatic()) return true;
            bi().SetMotionType(rec.id, JPH::EMotionType::Dynamic, JPH::EActivation::DontActivate);
            if (const auto* rb = static_cast<const RigidBody*>(steppedWorld->get(resolvedComponents<PhysicsComponents>(steppedWorld->registry()).rigidBody.id, e))) {
                JPH::BodyLockWrite lock(system.GetBodyLockInterface(), rec.id);  // (a proxy has no mass of its own)
                if (lock.Succeeded()) physics::applyMass(lock.GetBody(), *rb);
            }
            if (rec.shownVelocity.x != 0.0f || rec.shownVelocity.y != 0.0f || rec.shownVelocity.z != 0.0f)
                bi().SetLinearAndAngularVelocity(rec.id, toJ(rec.shownVelocity), toJ(rec.shownSpin));
            return false;
        });
    }
    void returnBodies() {
        for (EntityId e : borrowed) {
            const auto it = bodies.find(e);
            if (it == bodies.end()) continue;
            const BodyRec& rec = it->second;
            bi().SetLinearAndAngularVelocity(rec.id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            bi().SetPositionAndRotation(rec.id, toJR(rec.position), toJ(rec.rotation), JPH::EActivation::DontActivate);
            bi().SetMotionType(rec.id, JPH::EMotionType::Kinematic, JPH::EActivation::DontActivate);
            bi().DeactivateBody(rec.id);
        }
        borrowed.clear();
        vehicles->setBorrowed({}, kCommandDt);
    }

    int stepsIn(float dt) const {
        return std::max(static_cast<int>(std::min(std::ceil(static_cast<double>(dt) * settings.simulationRate - 1e-3), 1.0e6)), 1);
    }

    // ---- characters

    // The terrain where a character is and where it is going.
    void needTerrain(const JPH::CharacterVirtual& ch, JPH::Vec3 velocity, float dt, float margin) {
        if (!ground.partial()) return;
        JPH::AABox box = ch.GetShape()->GetWorldSpaceBounds(ch.GetCenterOfMassTransform(), JPH::Vec3::sReplicate(1.0f));
        box.ExpandBy(JPH::Vec3::sReplicate(margin + 0.2f));
        ground.need(box, velocity, dt);
    }

    CharRec* createCharacter(EntityId e, const CharacterController& cc, const Transform& t) {
        auto shape = characterShape(cc.radius, cc.height);
        JPH::Ref<JPH::CharacterVirtualSettings> s = new JPH::CharacterVirtualSettings();
        s->mShape = shape;
        s->mMaxSlopeAngle = cc.maxSlope;
        s->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -std::max(0.05f, cc.radius));  // lower cap supports
        s->mMaxStrength = settings.characterPushStrength;  // N: how hard it pushes dynamic bodies
        s->mCharacterPadding = 0.02f;
        s->mPenetrationRecoverySpeed = 1.0f;
        s->mPredictiveContactDistance = 0.1f;
        if (role == Role::Server) {  // a kinematic body inside, so rigid bodies and other characters collide with it
            s->mInnerBodyShape = shape;
            s->mInnerBodyLayer = Layers::encode(cc.layer, true);
        }
        CharRec rec;
        rec.character = new JPH::CharacterVirtual(s, toJR(t.position), JPH::Quat::sIdentity(), e, &system);
        rec.radius = cc.radius;
        rec.height = cc.height;
        rec.layer = cc.layer;
        rec.yaw = yawOf(t.rotation);
        rec.position = t.position;
        rec.velocity = cc.velocity;
        rec.character->SetLinearVelocity(toJ(cc.velocity));
        rec.character->SetListener(&contacts);  // belts carry it, one-way platforms let it through
        rec.seen = true;
        return &characters.insert_or_assign(e, std::move(rec)).first->second;
    }

    void syncCharacter(EntityId e, const CharacterController& cc, const Transform& t) {
        auto it = characters.find(e);
        if (it != characters.end() && (it->second.radius != cc.radius || it->second.height != cc.height || it->second.layer != cc.layer)) {
            JPH::Ref<JPH::CharacterVirtual> old = it->second.character;
            CharRec* rec = createCharacter(e, cc, t);
            rec->character->SetLinearVelocity(old->GetLinearVelocity());
            return;
        }
        if (it == characters.end()) {
            createCharacter(e, cc, t);
            return;
        }
        CharRec& rec = it->second;
        rec.seen = true;
        if (role != Role::Server) return;  // the predicted character's state is owned by prediction
        if (!nearlyEqual(t.position, rec.position)) {  // teleported by game code
            rec.character->SetPosition(toJR(t.position));
            rec.position = t.position;
        }
        if (!nearlyEqual(cc.velocity, rec.velocity)) {  // knockback, launch pad, ...
            rec.character->SetLinearVelocity(toJ(cc.velocity));
            rec.velocity = cc.velocity;
        }
        rec.yaw = yawOf(t.rotation);
    }

    // ---- joints (constraints between bodies)

    void dropConstraint(JointRec& j) {
        if (!j.constraint) return;
        system.RemoveConstraint(j.constraint);
        if (j.type == JointKind::Hinge || j.type == JointKind::Slider)  // gears and racks moving with this joint go with it (they read it every step)
            for (auto& [e, gear] : joints)
                if (gear.constraint && (gear.gear1 == j.constraint || gear.gear2 == j.constraint)) dropConstraint(gear);
        j.constraint = nullptr;
        j.gear1 = j.gear2 = nullptr;
        jointPairsDirty = true;
    }
    static JointKind kindOf(uint32_t type) { return static_cast<JointKind>(std::min<uint32_t>(type, static_cast<uint32_t>(JointKind::Path))); }
    // Joints that couple two other joints: made after them, and gone with them.
    static bool couples(JointKind kind) { return kind == JointKind::Gear || kind == JointKind::RackAndPinion; }

    // What a Gear or a RackAndPinion turns or slides with: the first joint of a kind that moves a body, else the first that
    // holds it (`except`: one taken already).
    const JointRec* jointOf(JointKind kind, JPH::BodyID id, const JointRec* except = nullptr) const {
        const JointRec* holds = nullptr;
        for (const auto& [e, h] : joints) {
            if (&h == except || h.type != kind || !h.constraint) continue;
            if (h.a == id) return &h;
            if (h.b == id && !holds) holds = &h;
        }
        return holds;
    }
    // That joint's axis in the body's own space, pointing so that the body turns or slides along it as Joint.position
    // grows: a joint measures its own body, so the one that it holds goes the other way.
    static Vec3 jointAxisIn(const JointRec& h, JPH::BodyID id) { return h.a == id ? h.axisA : h.axisB * -1.0f; }
    void dropJointsOf(JPH::BodyID id) {
        for (auto& [e, j] : joints)
            if (j.constraint && (j.a == id || j.b == id)) dropConstraint(j);
    }

    static uint64_t jointKey(const Joint& joint) {
        uint64_t h = hashCombine(hashCombine(joint.type, joint.connected), joint.body);
        for (const Vec3* v : {&joint.anchor, &joint.axis, &joint.connectedAnchor, &joint.normal, &joint.pulleyPoint, &joint.connectedPulleyPoint})
            h = hashCombine(h, hashBytes(v, sizeof(Vec3)));
        h = hashCombine(h, hashBytes(&joint.ratio, sizeof(float)));
        if (joint.hasReference) h = hashCombine(h, hashBytes(&joint.reference, sizeof(Quat)));
        h = hashCombine(hashCombine(h, joint.spline), joint.pathTurn);
        return hashCombine(h, joint.collideConnected);
    }
    static uint64_t tuningKey(const Joint& joint) {
        const float values[] = {joint.limitMin, joint.limitMax, joint.spring, joint.damping, joint.motorTarget, joint.motorStrength, joint.friction,
                                joint.coneAngle, joint.coneAngle2, joint.motorTorque, joint.motorFrequency, joint.motorDamping, joint.motorSpeed};
        uint64_t h = hashCombine(hashCombine(hashBytes(values, sizeof(values)), joint.limits), joint.motor);
        for (const Vec3* v : {&joint.linearMin, &joint.linearMax, &joint.angularMin, &joint.angularMax, &joint.motorAngularVelocity, &joint.motorPosition,
                              &joint.motorVelocity})
            h = hashCombine(h, hashBytes(v, sizeof(Vec3)));
        h = hashCombine(h, hashBytes(&joint.motorRotation, sizeof(Quat)));
        h = hashCombine(hashCombine(hashCombine(h, joint.disabled != 0), joint.priority), joint.positionIterations);
        return hashCombine(hashCombine(hashCombine(h, joint.freeAxes), joint.motorAxes), joint.iterations);
    }

    // Any vector at right angles to a unit vector.
    static Vec3 perpendicular(Vec3 v) {
        const Vec3 other = std::abs(v.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        return me::normalize(me::cross(v, other));
    }
    static Vec3 scaled(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }

    // The joint's frames in both bodies' spaces, from where the bodies stand now (once per joint). With a reference
    // rotation (Joint.reference) the connected body's frame is turned to where this body would stand at angle 0.
    void frameJoint(JointRec& j, const Joint& joint, const Transform& ta, const Transform* tb) {
        const Vec3 axis = lengthSq(joint.axis) > 1e-12f ? me::normalize(joint.axis) : Vec3{0, 1, 0};
        const Quat ra = me::normalize(ta.rotation);
        j.pointA = scaled(joint.anchor, ta.scale);
        j.axisA = axis;
        // `normal` made square to the axis; any perpendicular when not given (or along the axis)
        const Vec3 across = joint.normal - axis * dot(joint.normal, axis);
        j.normalA = lengthSq(across) > 1e-8f ? me::normalize(across) : perpendicular(axis);
        const bool toPoint = j.type == JointKind::Distance || j.type == JointKind::Pulley;  // connectedAnchor given
        const WorldPosition point = ta.position + rotate(ra, j.pointA);
        const Quat zero = !joint.hasReference ? ra : tb ? me::normalize(me::normalize(tb->rotation) * me::normalize(joint.reference)) : me::normalize(joint.reference);
        const Vec3 axisW = rotate(zero, j.axisA), normalW = rotate(zero, j.normalA);
        WorldPosition pointB;
        if (tb) {
            const Quat inv = conjugate(me::normalize(tb->rotation));
            j.pointB = toPoint ? scaled(joint.connectedAnchor, tb->scale) : rotate(inv, point - tb->position);
            j.axisB = rotate(inv, axisW);
            j.normalB = rotate(inv, normalW);
            pointB = tb->position + rotate(me::normalize(tb->rotation), j.pointB);
        } else {
            j.pointB = toPoint ? WorldPosition(joint.connectedAnchor) : point;
            j.axisB = axisW;
            j.normalB = normalW;
            pointB = toPoint ? WorldPosition(joint.connectedAnchor) : point;
        }
        j.length = std::sqrt(distanceSq(point, pointB));
        if (j.type == JointKind::Pulley)
            j.length = std::sqrt(distanceSq(point, joint.pulleyPoint)) + pulleyRatio(joint) * std::sqrt(distanceSq(pointB, joint.connectedPulleyPoint));
        j.framed = true;
    }

    // ---- on a path (PathJoint.h)

    // The curve as it is now. True: another one than the constraint has, or in another place (it is made again there).
    bool refreshPath(World& world, const Joint& joint, JointRec& j, const Transform* tb, const Transform& ts) {
        std::shared_ptr<const SplineCurve> curve = world.splines().curve(world, joint.spline);
        Vec3 position;  // of the spline as the connected body sees it: its own spline never moves
        Quat rotation;
        if (!tb) {
            position = ts.position;
            rotation = me::normalize(ts.rotation);
        } else if (joint.connected != joint.spline) {
            const Quat inv = conjugate(me::normalize(tb->rotation));
            position = rotate(inv, ts.position - tb->position);
            rotation = me::normalize(inv * me::normalize(ts.rotation));
        }
        const float limits[] = {joint.limitMin, joint.limitMax};
        const uint64_t limited = joint.limits ? hashCombine(1, hashBytes(limits, sizeof(limits))) : 0;
        // (a millimeter: two moving bodies that keep their places differ by rounding)
        const bool moved = distanceSq(position, j.path.position) > 1e-6f || std::abs(dot(rotation, j.path.rotation)) < 1.0f - 1e-7f;
        if (curve == j.path.curve && limited == j.pathLimits && !moved) return false;
        if (curve != j.path.curve || moved) {
            j.path.position = position;
            j.path.rotation = rotation;
        }
        j.pathLimits = limited;
        j.path.curve = std::move(curve);
        if (j.path.curve) j.path.setLimits(joint.limits != 0, joint.limitMin, joint.limitMax);
        return true;
    }
    // Where the body's anchor is, in the space of the curve.
    static Vec3 onPath(const JointRec& j, const Transform& ta, const Transform* tb) {
        WorldPosition p = ta.position + rotate(me::normalize(ta.rotation), j.pointA);
        if (tb) p = rotate(conjugate(me::normalize(tb->rotation)), p - tb->position);
        return rotate(conjugate(j.path.rotation), p - j.path.position);
    }
    void framePath(JointRec& j, const Joint& joint, const Transform& ta, const Transform* tb) {
        j.pointA = scaled(joint.anchor, ta.scale);
        j.along = j.path.lo + j.path.fraction(j.path.curve->closest(onPath(j, ta, tb)));
        const Quat curve = me::normalize(j.path.rotation * j.path.curve->at(j.along).rotation());  // seen from the connected body
        const Quat own = tb ? me::normalize(conjugate(me::normalize(tb->rotation)) * me::normalize(ta.rotation)) : me::normalize(ta.rotation);
        j.pathRotation = me::normalize(conjugate(curve) * own);
        if (lengthSq(joint.normal) > 1e-12f) {  // `axis` along the curve and `normal` up, however it stands now
            SplinePlace body;
            body.tangent = lengthSq(joint.axis) > 1e-12f ? me::normalize(joint.axis) : Vec3{0, 0, -1};
            const Vec3 across = joint.normal - body.tangent * dot(joint.normal, body.tangent);
            body.up = lengthSq(across) > 1e-8f ? me::normalize(across) : perpendicular(body.tangent);
            j.pathRotation = conjugate(body.rotation());
        }
        if (static_cast<PathTurn>(joint.pathTurn) == PathTurn::Keep) j.pathRotation = me::normalize(curve * j.pathRotation);
        j.framed = true;
    }
    JPH::Ref<JPH::TwoBodyConstraint> makePath(JointRec& j, const Joint& joint, JPH::Body& a, JPH::Body& b, const Transform& ta, const Transform* tb) {
        const auto turn = static_cast<PathTurn>(joint.pathTurn);
        // near where it was: a curve edited or moved under the body, limits that left it outside
        const Vec3 p = onPath(j, ta, tb);
        const float length = j.path.curve->length();
        float along = j.path.curve->closestFrom(p, j.along, j.path.curve->closed() ? -length : 0.0f, j.path.curve->closed() ? 2.0f * length : length);
        if (distanceSq(j.path.curve->at(along).position, p) > 1.0f) along = j.path.curve->closest(p);
        j.along = j.path.lo + j.path.fraction(along);
        const Quat rotation = turn == PathTurn::Keep ? j.pathRotation : me::normalize(j.path.rotation * j.path.curve->at(j.along).rotation() * j.pathRotation);
        return makePathConstraint(j.path, turn, b, a, j.pointA, j.along, rotation);
    }

    // A position motor with a speed: its target moves there at that speed, instead of the body being pulled there at once.
    // While the motor cannot keep up (all of its strength is used), the target waits for it.
    void easeMotor(JointRec& j, const Joint& joint, float dt) {
        const bool eases = joint.motorSpeed > 0.0f && std::isfinite(joint.motorSpeed) && std::isfinite(joint.motorTarget) && !joint.disabled &&
                           static_cast<JointMotor>(joint.motor) == JointMotor::Position &&
                           (j.type == JointKind::Hinge || j.type == JointKind::Slider || j.type == JointKind::Path);
        if (!eases) {
            j.easing = false;
            return;
        }
        float target = joint.motorTarget, now = 0.0f, around = 0.0f;  // around: what a full turn is
        if (j.type == JointKind::Hinge) {
            now = static_cast<const JPH::HingeConstraint&>(*j.constraint).GetCurrentAngle();
            if (joint.limits) target = std::clamp(target, std::min(0.0f, joint.limitMin), std::max(0.0f, joint.limitMax));
            else around = 2.0f * JPH::JPH_PI;
        } else if (j.type == JointKind::Slider) {
            now = static_cast<const JPH::SliderConstraint&>(*j.constraint).GetCurrentPosition();
            if (joint.limits) target = std::clamp(target, std::min(0.0f, joint.limitMin), std::max(0.0f, joint.limitMax));
        } else {
            now = j.along;
            target = j.path.lo + j.path.fraction(target);
            if (j.path.loops) around = j.path.hi - j.path.lo;
        }
        if (!j.easing) {
            j.easing = true;
            j.eased = now;
            j.motorLoad = 0.0f;
        }
        float left = target - j.eased;
        if (around > 0.0f) left = std::remainder(left, around);  // the shorter way round
        const float step = joint.motorSpeed * dt;
        const bool stuck = j.motorLoad > 0.0f && j.motorLoad >= 0.99f * joint.motorStrength && (now - j.eased) * left < 0.0f;
        const bool arrives = std::abs(left) <= step;
        const float velocity = left == 0.0f || dt <= 0.0f ? 0.0f : arrives ? left / dt : std::copysign(joint.motorSpeed, left);
        if (!stuck) j.eased = arrives ? target : j.eased + std::copysign(step, left);
        const bool moving = velocity != 0.0f || j.easedVelocity != 0.0f;
        j.easedVelocity = velocity;
        // (every tick: tuning the constraint sets the target itself)
        if (j.type == JointKind::Hinge) {
            auto& c = static_cast<JPH::HingeConstraint&>(*j.constraint);
            c.SetMotorState(JPH::EMotorState::PositionAndVelocity);
            c.SetTargetAngularVelocity(velocity);
            c.SetTargetAngle(j.eased);
        } else if (j.type == JointKind::Slider) {
            auto& c = static_cast<JPH::SliderConstraint&>(*j.constraint);
            c.SetMotorState(JPH::EMotorState::PositionAndVelocity);
            c.SetTargetVelocity(velocity);
            c.SetTargetPosition(j.eased);
        } else {
            auto& c = static_cast<JPH::PathConstraint&>(*j.constraint);
            c.SetPositionMotorState(JPH::EMotorState::PositionAndVelocity);
            c.SetTargetVelocity(velocity);
            c.SetTargetPathFraction(j.path.fraction(j.eased));
        }
        if (moving) wakeJoined(j);
    }
    void wakeJoined(const JointRec& j) {
        for (const JPH::BodyID id : {j.a, j.b})
            if (!id.IsInvalid() && bi().GetMotionType(id) == JPH::EMotionType::Dynamic) bi().ActivateBody(id);
    }

    // Meters the rack moves per radian of the pinion (never 0: the pinion could not turn).
    static float rackRadius(const Joint& joint) {
        const float r = std::isfinite(joint.ratio) ? joint.ratio : 1.0f;
        return std::abs(r) < 1.0e-4f ? std::copysign(1.0e-4f, r) : r;
    }
    static float pulleyRatio(const Joint& joint) { return std::isfinite(joint.ratio) ? std::clamp(joint.ratio, 0.01f, 100.0f) : 1.0f; }

    // A frame of one body in world space, from where the body stands now.
    struct WorldFrame {
        JPH::RVec3 point;
        JPH::Vec3 axis, normal;
    };
    static WorldFrame worldFrame(const Transform* t, const WorldPosition& point, Vec3 axis, Vec3 normal) {
        if (!t) return {toJR(point), toJ(axis), toJ(normal)};
        const Quat r = me::normalize(t->rotation);
        return {toJR(t->position + rotate(r, point)), toJ(rotate(r, axis)).NormalizedOr(JPH::Vec3::sAxisY()),
                toJ(rotate(r, normal)).NormalizedOr(JPH::Vec3::sAxisX())};
    }

    JPH::Ref<JPH::TwoBodyConstraint> makeConstraint(const JointRec& j, const Joint& joint, JPH::Body& a, JPH::Body& b, const Transform& ta,
                                                    const Transform* tb) {
        // Jolt measures body 2 against body 1: body 1 is the connected body (or the world), body 2 the joint's own, so
        // angles and positions say where this entity is relative to what it hangs on.
        const WorldFrame f1 = worldFrame(tb, j.pointB, j.axisB, j.normalB);
        const WorldFrame f2 = worldFrame(&ta, j.pointA, j.axisA, j.normalA);
        switch (j.type) {
            case JointKind::Fixed: {
                JPH::FixedConstraintSettings s;
                s.mPoint1 = f1.point;
                s.mAxisX1 = f1.normal;
                s.mAxisY1 = f1.axis;
                s.mPoint2 = f2.point;
                s.mAxisX2 = f2.normal;
                s.mAxisY2 = f2.axis;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::Slider: {
                JPH::SliderConstraintSettings s;
                s.mPoint1 = f1.point;
                s.mSliderAxis1 = f1.axis;
                s.mNormalAxis1 = f1.normal;
                s.mPoint2 = f2.point;
                s.mSliderAxis2 = f2.axis;
                s.mNormalAxis2 = f2.normal;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::Point: {
                JPH::PointConstraintSettings s;
                s.mPoint1 = f1.point;
                s.mPoint2 = f2.point;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::Distance: {
                JPH::DistanceConstraintSettings s;
                s.mPoint1 = f1.point;
                s.mPoint2 = f2.point;
                s.mMinDistance = s.mMaxDistance = j.length;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::Cone: {
                JPH::SwingTwistConstraintSettings s;  // the limits come from tuneConstraint
                s.mPosition1 = f1.point;
                s.mTwistAxis1 = f1.axis;
                s.mPlaneAxis1 = f1.normal;
                s.mPosition2 = f2.point;
                s.mTwistAxis2 = f2.axis;
                s.mPlaneAxis2 = f2.normal;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::SixDof: {
                JPH::SixDOFConstraintSettings s;  // the limits come from tuneConstraint
                s.mPosition1 = f1.point;
                s.mAxisX1 = f1.axis;
                s.mAxisY1 = f1.normal;
                s.mPosition2 = f2.point;
                s.mAxisX2 = f2.axis;
                s.mAxisY2 = f2.normal;
                s.mSwingType = JPH::ESwingType::Pyramid;  // limits around Y and Z may differ and need not be symmetric
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::Gear: {
                JPH::GearConstraintSettings s;  // the axes are the two hinges' (see syncJoint)
                s.mHingeAxis1 = f1.axis;
                s.mHingeAxis2 = f2.axis;
                s.mRatio = j.gearSign * (std::isfinite(joint.ratio) ? joint.ratio : 1.0f);
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
            case JointKind::RackAndPinion: {
                JPH::RackAndPinionConstraintSettings s;  // Jolt's body 1 is the pinion; the axes are the two joints' (see syncJoint)
                s.mHingeAxis = j.ownRack ? f1.axis : f2.axis;
                s.mSliderAxis = j.ownRack ? f2.axis : f1.axis;
                s.mRatio = 1.0f / rackRadius(joint);  // (radians per meter)
                return static_cast<JPH::TwoBodyConstraint*>(j.ownRack ? s.Create(b, a) : s.Create(a, b));
            }
            case JointKind::Pulley: {
                // body 1 is this one here: the length is |anchor - pulleyPoint| + ratio * |connectedAnchor - connectedPulleyPoint|
                JPH::PulleyConstraintSettings s;
                s.mBodyPoint1 = f2.point;
                s.mFixedPoint1 = toJR(joint.pulleyPoint);
                s.mBodyPoint2 = f1.point;
                s.mFixedPoint2 = toJR(joint.connectedPulleyPoint);
                s.mRatio = pulleyRatio(joint);
                s.mMinLength = 0.0f;
                s.mMaxLength = j.length;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(a, b));
            }
            case JointKind::Hinge:
            default: {
                JPH::HingeConstraintSettings s;
                s.mPoint1 = f1.point;
                s.mHingeAxis1 = f1.axis;
                s.mNormalAxis1 = f1.normal;
                s.mPoint2 = f2.point;
                s.mHingeAxis2 = f2.axis;
                s.mNormalAxis2 = f2.normal;
                return static_cast<JPH::TwoBodyConstraint*>(s.Create(b, a));
            }
        }
    }

    // Limits, spring, motor and friction: changed in place (game code opening a door every tick costs nothing).
    void tuneConstraint(JointRec& j, const Joint& joint) {
        const auto finite = [](float v, float fallback = 0.0f) { return std::isfinite(v) ? v : fallback; };
        const JPH::SpringSettings spring(JPH::ESpringMode::FrequencyAndDamping, std::max(0.0f, finite(joint.spring)), std::max(0.0f, finite(joint.damping, 0.5f)));
        // never unlimited: a motor without a limit of its own overpowers the joint's limits and pulls the bodies apart
        const float strength = std::clamp(finite(joint.motorStrength), 0.0f, 1.0e9f);
        const auto motorState = static_cast<JointMotor>(joint.motor) == JointMotor::Velocity   ? JPH::EMotorState::Velocity
                                : static_cast<JointMotor>(joint.motor) == JointMotor::Position ? JPH::EMotorState::Position
                                                                                               : JPH::EMotorState::Off;
        const float target = finite(joint.motorTarget);
        j.constraint->SetNumVelocityStepsOverride(std::min(joint.iterations, 255u));  // (Jolt keeps 8 bits)
        // (what turns a body along its path is this pass alone: with the usual 2 it is degrees behind in fast bends)
        const uint32_t positionSteps = joint.positionIterations == 0 && j.type == JointKind::Path ? std::max(8u, settings.positionIterations) : joint.positionIterations;
        j.constraint->SetNumPositionStepsOverride(std::min(positionSteps, 255u));
        j.constraint->SetConstraintPriority(joint.priority);
        j.constraint->SetEnabled(joint.disabled == 0);
        const float friction = std::max(0.0f, finite(joint.friction));
        // a position motor is a spring to its target: at least a very soft one (Jolt: no stiffness, no motor)
        const JPH::SpringSettings drive(JPH::ESpringMode::FrequencyAndDamping, std::max(1.0e-3f, finite(joint.motorFrequency, 2.0f)),
                                        std::max(0.0f, finite(joint.motorDamping, 1.0f)));
        const auto finite3 = [&](Vec3 v) { return JPH::Vec3(finite(v.x), finite(v.y), finite(v.z)); };
        // Cone, SixDof: the target pose may move (its velocity is 0 unless given)
        const auto state3 = motorState == JPH::EMotorState::Position ? JPH::EMotorState::PositionAndVelocity : motorState;
        // The target as a turn of the constraint's own frame. The frames meet at angle 0 (R1 C1 = R1 S C2, with S this
        // body's start rotation seen from body 1), so R2 = R1 S turn means a constraint rotation of C2^-1 turn C2.
        const auto targetRotation = [&](JPH::QuatArg c2) {
            const Quat& q = joint.motorRotation;
            const bool usable = std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
            return (c2.Conjugated() * (usable ? toJ(q) : JPH::Quat::sIdentity()) * c2).Normalized();
        };
        switch (j.type) {
            case JointKind::Hinge: {
                auto& c = static_cast<JPH::HingeConstraint&>(*j.constraint);
                if (joint.limits) {
                    const float lo = std::clamp(finite(joint.limitMin), -JPH::JPH_PI, 0.0f), hi = std::clamp(finite(joint.limitMax), 0.0f, JPH::JPH_PI);
                    c.SetLimits(lo, hi);
                } else {
                    c.SetLimits(-JPH::JPH_PI, JPH::JPH_PI);
                }
                c.SetLimitsSpringSettings(spring);
                c.SetMaxFrictionTorque(friction);
                c.GetMotorSettings().SetTorqueLimit(strength);
                c.GetMotorSettings().mSpringSettings = drive;
                c.SetMotorState(motorState);
                if (motorState == JPH::EMotorState::Velocity) c.SetTargetAngularVelocity(target);
                if (motorState == JPH::EMotorState::Position) c.SetTargetAngle(target);
                break;
            }
            case JointKind::Slider: {
                auto& c = static_cast<JPH::SliderConstraint&>(*j.constraint);
                if (joint.limits) c.SetLimits(std::min(0.0f, finite(joint.limitMin)), std::max(0.0f, finite(joint.limitMax)));
                else c.SetLimits(-FLT_MAX, FLT_MAX);
                c.SetLimitsSpringSettings(spring);
                c.SetMaxFrictionForce(friction);
                c.GetMotorSettings().SetForceLimit(strength);
                c.GetMotorSettings().mSpringSettings = drive;
                c.SetMotorState(motorState);
                if (motorState == JPH::EMotorState::Velocity) c.SetTargetVelocity(target);
                if (motorState == JPH::EMotorState::Position) c.SetTargetPosition(target);
                break;
            }
            case JointKind::Distance: {
                auto& c = static_cast<JPH::DistanceConstraint&>(*j.constraint);
                float lo = j.length, hi = j.length;
                if (joint.limits) {
                    lo = std::max(0.0f, finite(joint.limitMin));
                    hi = std::max(lo, finite(joint.limitMax));
                }
                c.SetDistance(lo, hi);
                c.SetLimitsSpringSettings(spring);
                break;
            }
            case JointKind::Pulley: {  // a rope: slack down to 0, never longer than at the start (or limitMin .. limitMax)
                auto& c = static_cast<JPH::PulleyConstraint&>(*j.constraint);
                float lo = 0.0f, hi = j.length;
                if (joint.limits) {
                    lo = std::max(0.0f, finite(joint.limitMin));
                    hi = std::max(lo, finite(joint.limitMax));
                }
                c.SetLength(lo, hi);
                break;
            }
            case JointKind::Cone: {
                auto& c = static_cast<JPH::SwingTwistConstraint&>(*j.constraint);
                // `normal` is Jolt's plane axis; its plane half angle limits the swing towards it (measured: engine_tests)
                c.SetPlaneHalfConeAngle(std::clamp(finite(joint.coneAngle, 0.5f), 0.0f, JPH::JPH_PI));
                c.SetNormalHalfConeAngle(std::clamp(finite(joint.coneAngle2, 0.5f), 0.0f, JPH::JPH_PI));
                c.SetTwistMinAngle(joint.limits ? std::clamp(finite(joint.limitMin), -JPH::JPH_PI, 0.0f) : -JPH::JPH_PI);
                c.SetTwistMaxAngle(joint.limits ? std::clamp(finite(joint.limitMax), 0.0f, JPH::JPH_PI) : JPH::JPH_PI);
                c.SetMaxFrictionTorque(friction);
                for (JPH::MotorSettings* m : {&c.GetSwingMotorSettings(), &c.GetTwistMotorSettings()}) {
                    m->SetTorqueLimit(strength);
                    m->mSpringSettings = drive;
                }
                c.SetSwingMotorState(state3);
                c.SetTwistMotorState(state3);
                c.SetTargetAngularVelocityCS(finite3(joint.motorAngularVelocity));
                c.SetTargetOrientationCS(targetRotation(c.GetConstraintToBody2Matrix().GetQuaternion()));  // (brought within the limits)
                break;
            }
            case JointKind::SixDof: {
                auto& c = static_cast<JPH::SixDOFConstraint&>(*j.constraint);
                using Axis = JPH::SixDOFConstraintSettings::EAxis;
                const float lmin[] = {joint.linearMin.x, joint.linearMin.y, joint.linearMin.z, joint.angularMin.x, joint.angularMin.y, joint.angularMin.z};
                const float lmax[] = {joint.linearMax.x, joint.linearMax.y, joint.linearMax.z, joint.angularMax.x, joint.angularMax.y, joint.angularMax.z};
                float lo[6], hi[6];
                for (int i = 0; i < 6; ++i) {
                    if (joint.freeAxes & (1u << i)) {
                        lo[i] = -FLT_MAX;
                        hi[i] = FLT_MAX;
                        continue;
                    }
                    const float range = i < 3 ? 1.0e6f : JPH::JPH_PI;
                    lo[i] = std::clamp(finite(lmin[i]), -range, range);
                    hi[i] = std::clamp(finite(lmax[i]), lo[i], range);  // min = max: locked
                }
                c.SetTranslationLimits(JPH::Vec3(lo[0], lo[1], lo[2]), JPH::Vec3(hi[0], hi[1], hi[2]));
                c.SetRotationLimits(JPH::Vec3(lo[3], lo[4], lo[5]), JPH::Vec3(hi[3], hi[4], hi[5]));
                for (int i = 0; i < 3; ++i) c.SetLimitsSpringSettings(static_cast<Axis>(i), spring);
                for (int i = 0; i < 6; ++i) c.SetMaxFriction(static_cast<Axis>(i), friction);
                const float torque = std::clamp(finite(joint.motorTorque), 0.0f, 1.0e9f);
                for (int i = 0; i < 6; ++i) {
                    JPH::MotorSettings& m = c.GetMotorSettings(static_cast<Axis>(i));
                    m.SetForceLimit(strength);
                    m.SetTorqueLimit(torque);
                    m.mSpringSettings = drive;
                    c.SetMotorState(static_cast<Axis>(i), joint.motorAxes & (1u << i) ? state3 : JPH::EMotorState::Off);
                }
                c.SetTargetPositionCS(finite3(joint.motorPosition));
                c.SetTargetVelocityCS(finite3(joint.motorVelocity));
                c.SetTargetAngularVelocityCS(finite3(joint.motorAngularVelocity));
                c.SetTargetOrientationCS(targetRotation(c.GetConstraintToBody2Matrix().GetQuaternion()));
                break;
            }
            case JointKind::Path: {
                auto& c = static_cast<JPH::PathConstraint&>(*j.constraint);
                c.SetMaxFrictionForce(friction);
                c.GetPositionMotorSettings().SetForceLimit(strength);
                c.GetPositionMotorSettings().mSpringSettings = drive;
                c.SetPositionMotorState(motorState);
                if (motorState == JPH::EMotorState::Velocity) c.SetTargetVelocity(target);
                if (motorState == JPH::EMotorState::Position) c.SetTargetPathFraction(j.path.fraction(target));
                break;
            }
            default: break;
        }
    }

    void syncJoint(World& world, ComponentId transformId, EntityId e, const Joint& joint, JointRec& j, float dt) {
        const EntityId own = joint.body != kInvalidEntity ? joint.body : e;  // the body it moves (several joints on one body)
        const JointKind kind = kindOf(joint.type);
        auto ia = bodies.find(own);
        const bool toWorld = joint.connected == kInvalidEntity;
        JPH::BodyID b;  // invalid: the world
        if (!toWorld) {
            const auto ib = bodies.find(joint.connected);
            b = ib != bodies.end() ? ib->second.id : ground.terrains.bodyOf(joint.connected);
        }
        const auto* ta = static_cast<const Transform*>(world.get(transformId, own));
        const auto* tb = toWorld ? nullptr : static_cast<const Transform*>(world.get(transformId, joint.connected));
        if (joint.broken || ia == bodies.end() || !ta || joint.connected == own || (!toWorld && (b.IsInvalid() || !tb)) ||
            (couples(kind) && toWorld)) {
            dropConstraint(j);  // waits for both bodies (or for game code to join it again)
            if (joint.broken) j.framed = false;  // joined again: from where the bodies are then
            return;
        }
        const uint64_t key = jointKey(joint);
        if (j.key != key) {  // edited: new frames from the current poses
            dropConstraint(j);
            j.key = key;
            j.framed = false;
        }
        const JPH::BodyID a = ia->second.id;
        if (j.constraint && (j.a != a || j.b != b)) dropConstraint(j);  // a body was made again
        if (kind == JointKind::Path) {  // it waits for its curve
            const auto* ts = static_cast<const Transform*>(world.get(transformId, joint.spline));
            if (ts && refreshPath(world, joint, j, tb, *ts)) dropConstraint(j);
            if (!ts || !j.path.curve) {
                dropConstraint(j);
                return;
            }
        }
        // a gear turns with a hinge on each body, a rack and pinion with a hinge on one and a slider on the other: it waits
        // for both, and is made again with them
        const JointRec* ownJoint = nullptr;
        const JointRec* otherJoint = nullptr;
        bool ownRack = false;
        if (couples(kind)) {
            ownJoint = jointOf(JointKind::Hinge, a);
            if (kind == JointKind::Gear) {
                otherJoint = ownJoint ? jointOf(JointKind::Hinge, b, ownJoint) : nullptr;
            } else {
                otherJoint = jointOf(JointKind::Slider, b);
                if (!ownJoint || !otherJoint) {  // the other way round: this one is the rack
                    ownRack = true;
                    ownJoint = jointOf(JointKind::Slider, a);
                    otherJoint = jointOf(JointKind::Hinge, b);
                }
            }
            if (!ownJoint || !otherJoint) {
                dropConstraint(j);
                return;
            }
            const bool firstOwn = kind == JointKind::RackAndPinion && !ownRack;
            if (j.constraint && (j.gear1 != (firstOwn ? ownJoint : otherJoint)->constraint || j.gear2 != (firstOwn ? otherJoint : ownJoint)->constraint))
                dropConstraint(j);
        }
        bool tune = j.tuning != tuningKey(joint);
        if (!j.constraint) {
            j.type = kind;
            j.collide = joint.collideConnected != 0;
            if (couples(kind)) {  // the frames are the axes of the two joints, as they are now
                j.pointA = {};
                j.pointB = {};
                j.axisA = jointAxisIn(*ownJoint, a);
                j.axisB = jointAxisIn(*otherJoint, b);
                j.ownRack = ownRack;
                j.gearSign = (ownJoint->a == a) == (otherJoint->a == b) ? 1.0f : -1.0f;
                j.normalA = perpendicular(j.axisA);
                j.normalB = perpendicular(j.axisB);
                j.framed = false;
            } else if (!j.framed) {
                if (kind == JointKind::Path) framePath(j, joint, *ta, tb);
                else frameJoint(j, joint, *ta, tb);
            }
            const JPH::BodyLockInterface& locks = system.GetBodyLockInterfaceNoLock();
            JPH::BodyLockWrite lockA(locks, a);
            if (!lockA.Succeeded()) return;
            JPH::Body* bodyB = &JPH::Body::sFixedToWorld;
            std::optional<JPH::BodyLockWrite> lockB;
            if (!toWorld) {
                lockB.emplace(locks, b);
                if (!lockB->Succeeded()) return;
                bodyB = &lockB->GetBody();
            }
            j.constraint = kind == JointKind::Path ? makePath(j, joint, lockA.GetBody(), *bodyB, *ta, tb)
                                                   : makeConstraint(j, joint, lockA.GetBody(), *bodyB, *ta, tb);
            if (!j.constraint) return;
            if (kind == JointKind::Gear) {  // gear 1 is the connected body's (Jolt's body 1), gear 2 this one's
                j.gear1 = otherJoint->constraint;
                j.gear2 = ownJoint->constraint;
                static_cast<JPH::GearConstraint&>(*j.constraint).SetConstraints(j.gear1, j.gear2);
            } else if (kind == JointKind::RackAndPinion) {
                j.gear1 = (ownRack ? otherJoint : ownJoint)->constraint;
                j.gear2 = (ownRack ? ownJoint : otherJoint)->constraint;
                static_cast<JPH::RackAndPinionConstraint&>(*j.constraint).SetConstraints(j.gear1, j.gear2);
            }
            j.a = a;
            j.b = b;
            system.AddConstraint(j.constraint);
            jointPairsDirty = true;
            tune = true;
        }
        if (tune) {
            tuneConstraint(j, joint);
            j.tuning = tuningKey(joint);
            // a motor or a new limit must wake the bodies up (a door told to open while it sleeps)
            wakeJoined(j);
        }
        easeMotor(j, joint, dt);
    }

    // The pairs of joined bodies that must not collide, after joints came or went.
    void refreshJointPairs() {
        if (!jointPairsDirty) return;
        jointContacts.pairs.clear();
        for (const auto& [e, j] : joints)
            if (j.constraint && !j.collide && !j.b.IsInvalid()) jointContacts.pairs.insert(JointContactFilter::key(j.a, j.b));
        jointPairsDirty = false;
    }

    void syncJoints(World& world, ComponentId transformId, ComponentId jointId, float dt) {
        for (auto& [e, j] : joints) j.seen = false;
        if (jointId != kInvalidComponent && role == Role::Server)  // clients simulate nothing: no joints there
            for (int pass = 0; pass < 2; ++pass)  // gears and racks after the joints they move with
                for (EntityId e : world.entitiesWith(jointId)) {
                    const auto* joint = static_cast<const Joint*>(world.get(jointId, e));
                    if (!joint || couples(kindOf(joint->type)) != (pass == 1)) continue;
                    JointRec& j = joints[e];
                    j.seen = true;
                    syncJoint(world, transformId, e, *joint, j, dt);
                }
        for (auto it = joints.begin(); it != joints.end();) {
            if (!it->second.seen) {
                dropConstraint(it->second);
                it = joints.erase(it);
            } else {
                ++it;
            }
        }
        refreshJointPairs();
    }

    // After a step: what each joint did (Joint.position) and which ones broke. `stepDt`: one collision step,
    // over which the constraint's impulses were applied.
    void updateJoints(World& world, ComponentId jointId, float stepDt) {
        if (joints.empty() || jointId == kInvalidComponent) return;
        for (auto& [e, j] : joints) {
            if (!j.constraint) continue;
            auto* joint = static_cast<Joint*>(world.get(jointId, e));
            if (!joint) continue;
            float force = 0.0f, torque = 0.0f;  // impulses of the last collision step
            switch (j.type) {
                case JointKind::Fixed: {
                    const auto& c = static_cast<const JPH::FixedConstraint&>(*j.constraint);
                    force = c.GetTotalLambdaPosition().Length();
                    torque = c.GetTotalLambdaRotation().Length();
                    break;
                }
                case JointKind::Hinge: {
                    const auto& c = static_cast<const JPH::HingeConstraint&>(*j.constraint);
                    force = c.GetTotalLambdaPosition().Length();
                    const float limits = c.GetTotalLambdaRotationLimits();
                    torque = std::sqrt(c.GetTotalLambdaRotation().LengthSq() + limits * limits);
                    joint->position = c.GetCurrentAngle();
                    j.motorLoad = std::abs(c.GetTotalLambdaMotor()) / stepDt;
                    break;
                }
                case JointKind::Slider: {
                    const auto& c = static_cast<const JPH::SliderConstraint&>(*j.constraint);
                    const float limits = c.GetTotalLambdaPositionLimits();
                    force = std::sqrt(c.GetTotalLambdaPosition().LengthSq() + limits * limits);
                    torque = c.GetTotalLambdaRotation().Length();
                    joint->position = c.GetCurrentPosition();
                    j.motorLoad = std::abs(c.GetTotalLambdaMotor()) / stepDt;
                    break;
                }
                case JointKind::Path: {
                    const auto& c = static_cast<const JPH::PathConstraint&>(*j.constraint);
                    const JPH::Vector<2> across = c.GetTotalLambdaPosition();
                    const float limits = c.GetTotalLambdaPositionLimits();
                    force = std::sqrt(across.LengthSq() + limits * limits);
                    const auto turn = static_cast<PathTurn>(joint->pathTurn);
                    if (turn == PathTurn::Follow || turn == PathTurn::Keep) torque = c.GetTotalLambdaRotation().Length();
                    else if (turn != PathTurn::Free) torque = c.GetTotalLambdaRotationHinge().Length();
                    j.along = j.path.along(c);
                    joint->position = j.path.curve->closed() ? j.along - std::floor(j.along / j.path.curve->length()) * j.path.curve->length() : j.along;
                    j.motorLoad = std::abs(c.GetTotalLambdaMotor()) / stepDt;
                    break;
                }
                case JointKind::Point: {
                    force = static_cast<const JPH::PointConstraint&>(*j.constraint).GetTotalLambdaPosition().Length();
                    break;
                }
                case JointKind::Cone: {
                    const auto& c = static_cast<const JPH::SwingTwistConstraint&>(*j.constraint);
                    force = c.GetTotalLambdaPosition().Length();
                    torque = std::sqrt(c.GetTotalLambdaTwist() * c.GetTotalLambdaTwist() + c.GetTotalLambdaSwingY() * c.GetTotalLambdaSwingY() +
                                       c.GetTotalLambdaSwingZ() * c.GetTotalLambdaSwingZ());
                    break;
                }
                case JointKind::SixDof: {
                    const auto& c = static_cast<const JPH::SixDOFConstraint&>(*j.constraint);
                    force = c.GetTotalLambdaPosition().Length();
                    torque = c.GetTotalLambdaRotation().Length();
                    break;
                }
                case JointKind::Gear: {
                    torque = std::abs(static_cast<const JPH::GearConstraint&>(*j.constraint).GetTotalLambda());
                    break;
                }
                case JointKind::RackAndPinion: {  // the same tooth force on both, at the pinion's radius
                    torque = std::abs(static_cast<const JPH::RackAndPinionConstraint&>(*j.constraint).GetTotalLambda());
                    force = torque / std::abs(rackRadius(*joint));
                    break;
                }
                case JointKind::Pulley: {
                    const auto& c = static_cast<const JPH::PulleyConstraint&>(*j.constraint);
                    force = std::abs(c.GetTotalLambdaPosition());
                    joint->position = c.GetCurrentLength();
                    break;
                }
                case JointKind::Distance: {
                    const auto& c = static_cast<const JPH::DistanceConstraint&>(*j.constraint);
                    force = std::abs(c.GetTotalLambdaPosition());
                    const JPH::RVec3 p1 = c.GetBody1()->GetCenterOfMassTransform() * c.GetConstraintToBody1Matrix().GetTranslation();
                    const JPH::RVec3 p2 = c.GetBody2()->GetCenterOfMassTransform() * c.GetConstraintToBody2Matrix().GetTranslation();
                    joint->position = static_cast<float>((p2 - p1).Length());
                    break;
                }
            }
            force /= stepDt;
            torque /= stepDt;
            if (joint->disabled) force = torque = 0.0f;
            joint->force = force;
            joint->torque = torque;
            const bool overForce = joint->breakForce > 0.0f && force > joint->breakForce;
            const bool overTorque = joint->breakTorque > 0.0f && torque > joint->breakTorque;
            if (!overForce && !overTorque) continue;
            joint->broken = 1;
            dropConstraint(j);
            j.framed = false;
            emit(world, jointBrokenType, JointBroken{e, joint->connected});
        }
        refreshJointPairs();
    }

    SoftBodies& softBodies() {
        if (soft) return *soft;
        SoftBodyHost host;
        host.server = role == Role::Server;
        host.system = &system;
        host.jobs = globals.jobs.get();
        host.broadPhaseLayers = &globals.broadPhaseLayers;
        host.objectVsBroadPhase = &globals.objectVsBroadPhase;
        host.pairs = &pairs;
        host.maxBodies = system.GetMaxBodies();
        host.movingLayer = [](uint32_t layer) { return Layers::encode(layer, true); };
        host.passThrough = [this](EntityId a, EntityId b) { return !jointContacts.ignored.empty() && passThrough(jointContacts.ignored, a, b); };
        host.characters = [this](const SoftBodyHost::Character& add) {
            for (const auto& [e, c] : characters)
                add(e, *c.character->GetShape(), c.character->GetPosition(), c.character->GetRotation(), Layers::encode(c.layer, true));
        };
        host.ground = [this](const JPH::AABox& box) {
            ground.needBox(box);
            return ground.reading();
        };
        soft = createSoftBodies(std::move(host));
        return *soft;
    }

    // ---- zones (triggers)

    void registerEvents(World& world) {
        if (eventWorld == &world) return;
        eventWorld = &world;
        // field names and kinds as C# describes them (MultiEngine.TriggerEntered / TriggerExited)
        enteredType = world.events().registerType<TriggerEntered>(kTriggerEnteredName, {
            FieldDesc{"Trigger", offsetof(TriggerEntered, trigger), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Entity", offsetof(TriggerEntered, entity), sizeof(EntityId), FieldKind::UInt},
        });
        exitedType = world.events().registerType<TriggerExited>(kTriggerExitedName, {
            FieldDesc{"Trigger", offsetof(TriggerExited, trigger), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Entity", offsetof(TriggerExited, entity), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Gone", offsetof(TriggerExited, gone), sizeof(bool), FieldKind::Bool},
        });
        startedType = world.events().registerType<CollisionStarted>(kCollisionStartedName, {
            FieldDesc{"Entity", offsetof(CollisionStarted, entity), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Other", offsetof(CollisionStarted, other), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Point", offsetof(CollisionStarted, point), sizeof(Vec3), FieldKind::Vec3},
            FieldDesc{"Normal", offsetof(CollisionStarted, normal), sizeof(Vec3), FieldKind::Vec3},
            FieldDesc{"Speed", offsetof(CollisionStarted, speed), sizeof(float), FieldKind::Float},
            FieldDesc{"Impulse", offsetof(CollisionStarted, impulse), sizeof(float), FieldKind::Float},
        });
        endedType = world.events().registerType<CollisionEnded>(kCollisionEndedName, {
            FieldDesc{"Entity", offsetof(CollisionEnded, entity), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Other", offsetof(CollisionEnded, other), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Gone", offsetof(CollisionEnded, gone), sizeof(bool), FieldKind::Bool},
        });
        jointBrokenType = world.events().registerType<JointBroken>(kJointBrokenName, {
            FieldDesc{"Entity", offsetof(JointBroken, entity), sizeof(EntityId), FieldKind::UInt},
            FieldDesc{"Connected", offsetof(JointBroken, connected), sizeof(EntityId), FieldKind::UInt},
        });
    }

    template <class T>
    void emit(World& world, int32_t type, const T& event) {
        // the bus may have been re-registered by C# with its own description: same size required
        if (type < 0 || world.events().type(static_cast<uint32_t>(type)).layout.size != sizeof(T)) return;
        world.events().emit(static_cast<uint32_t>(type), &event, "Physics");
    }

    void exitAll(World& world, EntityId trigger, TriggerRec& rec) {
        for (EntityId other : rec.inside) emit(world, exitedType, TriggerExited{trigger, other, !world.alive(other)});
        rec.inside.clear();
    }

    void syncTrigger(EntityId e, const std::vector<ColliderPart>& shapes, uint32_t layer, const Transform& t) {
        uint64_t key = 0, places = 0;
        shapeKeys(shapes, ShapeUse::Fixed, key, places);
        key = hashCombine(key, places);
        const auto old = triggers.find(e);
        const bool make = old == triggers.end() || !old->second.shape || old->second.key != key;
        const bool wait = make && !loaded(e, shapes, ShapeUse::Fixed);
        if (wait && old == triggers.end()) return;
        TriggerRec& rec = triggers[e];
        if (make && !wait) {
            rec.shape = compoundShape(shapes, ShapeUse::Fixed);
            rec.key = key;
        }
        rec.position = t.position;
        rec.rotation = t.rotation;
        rec.layer = layer;
        rec.seen = true;
    }

    // What every zone holds now: dynamic / kinematic bodies and characters (on the server their
    // inner bodies; on a client the proxies it sees and, tested on its own, the predicted character).
    // Emits the differences. Deterministic: zones in entity order, exits before entries, by entity.
    void updateTriggers(World& world, EntityId predicted) {
        if (triggers.empty()) return;
        const MovingOnlyBroadPhase broadPhase;
        const JPH::CharacterVirtual* own = nullptr;
        uint32_t ownLayer = 0;
        if (predicted != kInvalidEntity)
            if (auto it = characters.find(predicted); it != characters.end()) {
                own = it->second.character.GetPtr();
                ownLayer = it->second.layer;
            }
        std::vector<EntityId> now, changes;
        for (auto& [trigger, rec] : triggers) {
            if (!rec.shape) continue;
            const JPH::RMat44 com = JPH::RMat44::sRotationTranslation(toJ(rec.rotation), toJR(rec.position)).PreTranslated(rec.shape->GetCenterOfMass());
            BodyCollector hits;
            const ZoneObjects objects(pairs, rec.layer);
            JPH::CollideShapeSettings collide;
            collide.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
            system.GetNarrowPhaseQuery().CollideShape(rec.shape, JPH::Vec3::sReplicate(1.0f), com, collide, com.GetTranslation(), hits, broadPhase, objects);
            now.clear();
            const JPH::BodyLockInterface& locks = system.GetBodyLockInterfaceNoLock();
            for (const JPH::BodyID& id : hits.bodies) {
                JPH::BodyLockRead lock(locks, id);
                if (!lock.Succeeded()) continue;
                const auto entity = static_cast<EntityId>(lock.GetBody().GetUserData());
                if (entity != trigger && entity != kInvalidEntity && !isInternal(jointContacts.ignored, entity)) now.push_back(entity);
            }
            if (own && pairs.collides(rec.layer, ownLayer)) {  // not a body on clients: shape against shape
                JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
                JPH::CollisionDispatch::sCollideShapeVsShape(rec.shape, own->GetShape(), JPH::Vec3::sReplicate(1.0f), JPH::Vec3::sReplicate(1.0f), com.PostTranslated(-com.GetTranslation()).ToMat44(),
                                                            own->GetCenterOfMassTransform().PostTranslated(-com.GetTranslation()).ToMat44(), JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(),
                                                            collide, hit);
                if (hit.HadHit()) now.push_back(predicted);
            }
            std::sort(now.begin(), now.end());
            now.erase(std::unique(now.begin(), now.end()), now.end());
            if (now == rec.inside) continue;
            changes.clear();
            std::set_difference(rec.inside.begin(), rec.inside.end(), now.begin(), now.end(), std::back_inserter(changes));
            for (EntityId other : changes) emit(world, exitedType, TriggerExited{trigger, other, !world.alive(other)});
            changes.clear();
            std::set_difference(now.begin(), now.end(), rec.inside.begin(), rec.inside.end(), std::back_inserter(changes));
            for (EntityId other : changes) emit(world, enteredType, TriggerEntered{trigger, other});
            rec.inside.swap(now);
        }
    }
};

// ============================================================================ JoltPhysicsWorld

JoltPhysicsWorld::JoltPhysicsWorld(Role role, const PhysicsSettings& settings) : impl_(std::make_unique<Impl>(role, settings)) {
    setShapeMemory(settings.shapeMemory);
}
JoltPhysicsWorld::~JoltPhysicsWorld() = default;

SoftBodies& JoltPhysicsWorld::softBodies() { return impl_->softBodies(); }

PhysicsWorld::Role JoltPhysicsWorld::role() const { return impl_->role; }
size_t JoltPhysicsWorld::bodyCount() const { return impl_->bodies.size() + impl_->ground.loaded(); }
size_t JoltPhysicsWorld::characterCount() const { return impl_->characters.size(); }

size_t JoltPhysicsWorld::jointCount() const {
    size_t n = 0;
    for (const auto& [e, j] : impl_->joints) n += j.constraint != nullptr;
    return n;
}
bool JoltPhysicsWorld::hasCharacter(EntityId e) const { return impl_->characters.count(e) != 0; }

void JoltPhysicsWorld::sync(World& world, float dt, const PoseSource* pose, EntityId predicted) {
    Impl& im = *impl_;
    const ComponentRegistry& reg = world.registry();
    const PhysicsComponents& ids = resolvedComponents<PhysicsComponents>(reg);  // resolved once per registry, not every tick
    const ComponentId transformId = ids.transform.id;
    const ComponentId colliderId = ids.collider.id;
    const ComponentId rigidBodyId = ids.rigidBody.id;
    const ComponentId characterId = ids.character.id;
    if (transformId == kInvalidComponent || colliderId == kInvalidComponent) return;
    im.registerEvents(world);

    for (auto& [e, rec] : im.bodies) rec.seen = false;
    for (auto& [e, rec] : im.characters) rec.seen = false;
    for (auto& [e, rec] : im.triggers) rec.seen = false;

    // Characters: simulated on the server and for the predicted one; kinematic capsules otherwise.
    if (characterId != kInvalidComponent) {
        for (EntityId e : world.entitiesWith(characterId)) {
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!t) continue;
            const auto* cc = static_cast<const CharacterController*>(world.get(characterId, e));
            if (im.role == Role::Server || e == predicted) {
                im.syncCharacter(e, *cc, *t);
            } else {
                Transform shown = *t;
                if (pose && *pose) (*pose)(e, shown);
                im.syncBody(e, {}, 0, shown, nullptr, true, cc, dt);
            }
        }
    }

    im.collectParts(world, ids);
    im.jointContacts.ignored.clear();
    im.unmade.clear();
    im.partial.clear();
    im.cuts.clear();
    im.waitingNow.clear();
    im.seams.clear();
    // `own`: the entity's own Collider (null: a body made of parts only).
    auto sync = [&](EntityId e, const Collider* own) {
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!t) return;
        im.shapes.clear();
        if (own) im.shapes.push_back(im.partOf(world, ids, e, *own, t->scale, {}));
        if (!im.parts.empty())
            if (const auto it = im.parts.find(e); it != im.parts.end()) im.shapes.insert(im.shapes.end(), it->second.begin(), it->second.end());
        std::erase_if(im.shapes, [](const ColliderPart& p) { return isAbsent(p.collider); });
        if (im.shapes.empty()) return;
        const uint32_t layer = im.shapes[0].collider.layer;
        Transform shown = *t;
        if (own && own->trigger) {  // a zone: no body (nothing collides with it), only its shape where the entity is
            if (im.role == Role::Client && pose && *pose) (*pose)(e, shown);  // zones may move (attached to something)
            im.syncTrigger(e, im.shapes, layer, shown);
            return;
        }
        auto* rb = rigidBodyId != kInvalidComponent ? static_cast<RigidBody*>(world.get(rigidBodyId, e)) : nullptr;
        if (im.role == Role::Client && rb && rb->motion != static_cast<uint32_t>(BodyMotion::Static) && pose && *pose) (*pose)(e, shown);
        if (!im.syncBody(e, im.shapes, layer, shown, rb, false, nullptr, dt, ids.surface ? static_cast<const PhysicsSurface*>(world.get(ids.surface.id, e)) : nullptr))
            im.unmade.push_back({e, own, shown, im.shapes, Impl::useOf(rb), im.waitingNow[e].syncs});
    };
    for (EntityId e : world.entitiesWith(colliderId)) {
        const auto* c = static_cast<const Collider*>(world.get(colliderId, e));
        if (c->seamless && !c->trigger && static_cast<ColliderShape>(c->shape) == ColliderShape::Mesh) im.seams.add(e);
        if (c->body != kInvalidEntity && im.partEntities.count(e)) continue;  // a shape of another entity's body
        if (c->ignore != kInvalidEntity) im.jointContacts.ignored[e] = {c->ignore, c->internal != 0};
        if (characterId != kInvalidComponent && world.has(characterId, e)) continue;  // the character is its collision
        sync(e, c);
    }
    for (const auto& [body, list] : im.parts)
        if (!world.has(colliderId, body)) sync(body, nullptr);
    // (every body that moves is where it is now) Shapes that are still being made: something at them cannot wait.
    if (const std::vector<const Impl::Unmade*> needed = im.neededNow(); !needed.empty()) {
        std::vector<std::pair<EntityId, const Collider*>> again;  // (sync() may add to im.unmade)
        for (const Impl::Unmade* u : needed) again.emplace_back(u->entity, u->own);
        for (const auto& [e, own] : again) sync(e, own);
    }
    im.waiting.swap(im.waitingNow);

    // Terrains (package me.terrain: found by name, physics does not link it): a height field each,
    // unless the entity has a Collider of its own.
    const auto dropTerrain = [&](JPH::BodyID id) {
        im.dropJointsOf(id);
        im.wakeAround(id);
    };
    im.ground.terrains.beginSync();
    if (const ComponentId terrainId = ids.terrain; terrainId != kInvalidComponent) {
        uint32_t dataOffset = UINT32_MAX, collisionOffset = UINT32_MAX, frictionOffset = UINT32_MAX;
        for (const FieldDesc& f : reg.get(terrainId).fields) {
            if (f.name == "data" && f.kind == FieldKind::Asset && f.size == 8) dataOffset = f.offset;
            if (f.name == "collision" && f.size == 4) collisionOffset = f.offset;
            if (f.name == "friction" && f.kind == FieldKind::Float && f.size == 4) frictionOffset = f.offset;
        }
        registerPhysicsAssetLoaders();
        if (dataOffset != UINT32_MAX)
            for (EntityId e : world.entitiesWith(terrainId)) {
                if (world.has(colliderId, e)) continue;
                const auto* t = static_cast<const Transform*>(world.get(transformId, e));
                const auto* bytes = static_cast<const uint8_t*>(world.get(terrainId, e));
                if (!t || !bytes) continue;
                uint64_t asset = 0;
                uint32_t collision = 1;
                float friction = 0.6f;
                std::memcpy(&asset, bytes + dataOffset, 8);
                if (collisionOffset != UINT32_MAX) std::memcpy(&collision, bytes + collisionOffset, 4);
                if (frictionOffset != UINT32_MAX) std::memcpy(&friction, bytes + frictionOffset, 4);
                if (!asset || !collision) continue;
                if (const auto* surface = ids.surface ? static_cast<const PhysicsSurface*>(world.get(ids.surface.id, e)) : nullptr) friction = std::max(0.0f, surface->friction);
                im.ground.terrains.sync(e, asset, t->position, friction, dropTerrain);
            }
    }
    im.ground.terrains.endSync(dropTerrain);
    im.ground.placed.sync(world, dropTerrain);

    for (auto it = im.bodies.begin(); it != im.bodies.end();) {
        if (!it->second.seen) {
            im.contacts.setReporting(it->first, false);
            im.removeBody(it->second);
            it = im.bodies.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = im.characters.begin(); it != im.characters.end();) {
        if (!it->second.seen) it = im.characters.erase(it);
        else ++it;
    }
    for (auto it = im.triggers.begin(); it != im.triggers.end();) {
        if (!it->second.seen) {  // the zone is gone: whatever was in it leaves
            im.exitAll(world, it->first, it->second);
            it = im.triggers.erase(it);
        } else {
            ++it;
        }
    }

    im.syncSurfaces(world, ids, pose);

    // Joints last: both of their bodies are where the components say (made, moved or made again above).
    im.syncJoints(world, transformId, ids.joint.id, dt);
    im.vehicles->sync(world, [&im](EntityId e) {
        const auto it = im.bodies.find(e);
        return it != im.bodies.end() && it->second.motion == JPH::EMotionType::Dynamic ? it->second.id : JPH::BodyID();
    });

    if (im.addedSinceOptimize > 256) {  // many new bodies (scene load): rebuild the broadphase tree
        im.system.OptimizeBroadPhase();
        im.addedSinceOptimize = 0;
    }
    // Clients simulate nothing (no step): zones are checked against what this client shows.
    if (im.role == Role::Client) {
        im.updateTriggers(world, predicted);
        im.ground.trim(dt);
    }
}

void JoltPhysicsWorld::step(World& world, float dt) {
    Impl& im = *impl_;
    if (im.role != Role::Server || dt <= 0.0f) return;
    im.vehicles->beforeStep();
    const int collisionSteps = im.stepsIn(dt);
    // Jolt makes the jobs of all the steps of an update at once, and its barrier takes only cMaxPhysicsJobs of them: past that the
    // update waits for itself forever. A step has up to 14 jobs and 10 kinds of them for every thread, so the more threads, the
    // fewer steps at once; the rest go in further updates. Half of the barrier: a reserve for a Jolt with more kinds of jobs.
    const int kStepsAtOnce = std::clamp(JPH::cMaxPhysicsJobs / 2 / (14 + 10 * jolt().jobs->GetMaxConcurrency()), 1, 64);
    const int runs = (collisionSteps + kStepsAtOnce - 1) / kStepsAtOnce;
    // the profiler's Physics module and the performance statistics (every map instance adds its own)
    static const perf::MetricId simulate = perf::metric("Physics: simulate", perf::Unit::Milliseconds, perf::Kind::Time, "Physics");
    static const perf::MetricId bodies = perf::metric("Physics: bodies", perf::Unit::Count, perf::Kind::PerFrame, "Physics");
    static const perf::MetricId active = perf::metric("Physics: active bodies", perf::Unit::Count, perf::Kind::PerFrame, "Physics");
    JPH::EPhysicsUpdateError err = JPH::EPhysicsUpdateError::None;
    im.contacts.beginStep(dt / static_cast<float>(collisionSteps));
    {
        perf::Measure m(simulate);
        for (int run = 0, left = collisionSteps; run < runs; ++run) {
            const int steps = std::min(left, kStepsAtOnce);
            left -= steps;
            const float seconds = dt * static_cast<float>(steps) / static_cast<float>(collisionSteps);
            im.applyPushes(run, runs, seconds);
            im.ground.needForBodies(seconds);
            err |= im.system.Update(seconds, steps, &im.temp, jolt().jobs.get());
        }
    }
    im.ground.trim(dt);
    perf::add(bodies, static_cast<double>(im.bodies.size() + im.ground.loaded()));
    perf::add(active, static_cast<double>(im.system.GetNumActiveBodies(JPH::EBodyType::RigidBody)));
    static const perf::MetricId shapes = perf::metric("Physics: collision shapes", perf::Unit::Bytes, perf::Kind::Value, "Memory");
    if (im.shapesCounted++ % 64 == 0) perf::set(shapes, static_cast<double>(shapeMemoryUsed()));  // (it goes through all of them)
    if (err != JPH::EPhysicsUpdateError::None) logWarn("physics: too many bodies near each other, some collisions were left out (error {}): raise Max body pairs / Max contacts in Project Settings > Physics", static_cast<int>(err));

    const PhysicsComponents& ids = resolvedComponents<PhysicsComponents>(world.registry());
    const ComponentId transformId = ids.transform.id;
    const ComponentId rigidBodyId = ids.rigidBody.id;
    for (auto& [e, rec] : im.bodies) {
        if (rec.motion != JPH::EMotionType::Dynamic) continue;
        const bool wasAwake = rec.awake;
        rec.awake = im.bi().IsActive(rec.id);
        if (!rec.awake && !wasAwake) continue;  // (once more when it fell asleep: where it came to rest, no speed left)
        auto* t = static_cast<Transform*>(world.get(transformId, e));
        if (!t) continue;
        JPH::RVec3 p;
        JPH::Quat q;
        im.bi().GetPositionAndRotation(rec.id, p, q);
        t->position = fromJ(p);
        t->rotation = fromJ(q);
        if (rec.lockRotation) t->rotation = quatFromYawPitchRoll(yawOf(t->rotation));  // only turning around Y
        rec.position = t->position;
        rec.rotation = t->rotation;
        if (auto* rb = rigidBodyId != kInvalidComponent ? static_cast<RigidBody*>(world.get(rigidBodyId, e)) : nullptr) {
            rb->velocity = fromJ(im.bi().GetLinearVelocity(rec.id));
            rec.velocity = rb->velocity;
            rb->angularVelocity = fromJ(im.bi().GetAngularVelocity(rec.id));
            rec.angularVelocity = rb->angularVelocity;
        }
    }
    im.updateJoints(world, ids.joint.id, dt / static_cast<float>(collisionSteps));
    im.vehicles->afterStep(world);
    im.updateTriggers(world, kInvalidEntity);
    im.contacts.takeEvents(im.started, im.ended, [&](EntityId e) { return world.alive(e); });
    for (const CollisionEnded& e : im.ended) im.emit(world, im.endedType, e);
    for (const CollisionStarted& e : im.started) im.emit(world, im.startedType, e);
}

// ---------------------------------------------------------------- vehicles (Vehicles.h)

bool JoltPhysicsWorld::hasVehicle(EntityId e) const { return impl_->vehicles->has(e); }
size_t JoltPhysicsWorld::vehicleCount() const { return impl_->vehicles->count(); }
int JoltPhysicsWorld::simulationSteps(float dt) const { return impl_->stepsIn(dt); }
void JoltPhysicsWorld::setVehicleControls(EntityId e, std::span<const VehicleControls> steps) { impl_->vehicles->setControls(e, steps); }
bool JoltPhysicsWorld::vehicleSnapshot(EntityId e, VehicleSnapshot& out) const { return impl_->vehicles->snapshot(e, out); }
void JoltPhysicsWorld::setVehicleSnapshot(EntityId e, const VehicleSnapshot& state) { impl_->vehicles->restore(e, state); }

void JoltPhysicsWorld::predictVehicles(std::span<const EntityId> vehicles) {
    impl_->predictedVehicles.clear();
    if (impl_->role == Role::Client) impl_->predictedVehicles.insert(vehicles.begin(), vehicles.end());
}

void JoltPhysicsWorld::beginVehicleSteps(World& world) {
    impl_->steppedWorld = &world;
    impl_->lendBodies();
    impl_->vehicles->setBorrowed(impl_->borrowed, kCommandDt);
}

void JoltPhysicsWorld::stepVehicles(float dt) {
    Impl& im = *impl_;
    if (im.role != Role::Client || !im.steppedWorld || dt <= 0.0f) return;
    // on this thread: a few bodies, less work than waking others for them
    if (!im.ownThread) im.ownThread = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
    im.vehicles->beforeStep();
    im.ground.needForBodies(dt);
    im.system.Update(dt, 1, &im.temp, im.ownThread.get());
    im.vehicles->afterStep(*im.steppedWorld);
}

void JoltPhysicsWorld::endVehicleSteps() {
    impl_->returnBodies();
    impl_->steppedWorld = nullptr;
}

void JoltPhysicsWorld::showVehicles(World& world, float dt, const PoseSource& pose, float alpha) {
    impl_->vehicles->show(world, dt, pose, alpha, [this](const WorldPosition& origin, Vec3 direction, float distance, EntityId ignore, WorldPosition& point) {
        RaycastHit hit;
        if (!raycast(origin, direction, distance, hit, ignore)) return false;
        point = hit.point;
        return true;
    });
}

CharacterState JoltPhysicsWorld::moveCharacter(EntityId e, const CharacterController& cc, const MoveIntent& intent, float dt) {
    Impl& im = *impl_;
    auto it = im.characters.find(e);
    if (it == im.characters.end()) return {};
    JPH::CharacterVirtual& ch = *it->second.character;

    // Wanted horizontal velocity (never more than full speed, whatever the client sent).
    float x = std::isfinite(intent.x) ? intent.x : 0.0f;
    float z = std::isfinite(intent.z) ? intent.z : 0.0f;
    float len = std::sqrt(x * x + z * z);
    if (len > 1.0f) {
        x /= len;
        z /= len;
    }
    const JPH::Vec3 wish(x * cc.moveSpeed, 0.0f, z * cc.moveSpeed);
    // Root motion of an action (MoveDrive): its velocity instead of walking / falling, impulses, its gravity.
    const MoveDrive& drive = intent.drive;
    auto finite = [](float v) { return std::isfinite(v) ? v : 0.0f; };
    const bool driveH = (drive.flags & MoveDrive::Horizontal) != 0;
    const bool driveV = (drive.flags & MoveDrive::Vertical) != 0;
    const float gravityScale = driveV ? 0.0f : cc.gravityScale * (std::isfinite(drive.gravityScale) ? std::max(0.0f, drive.gravityScale) : 1.0f);
    const JPH::Vec3 gravity = im.system.GetGravity() * gravityScale;
    const bool jump = intent.jump && !(drive.flags & MoveDrive::NoJump);

    ch.UpdateGroundVelocity();
    const JPH::Vec3 current = ch.GetLinearVelocity();
    const JPH::Vec3 ground = ch.GetGroundVelocity();
    const bool onGround = ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
    const bool towardsGround = (current.GetY() - ground.GetY()) < 0.1f;

    JPH::Vec3 velocity;
    if (onGround && towardsGround) {
        velocity = ground + wish;
        if (jump && cc.jumpSpeed > 0.0f) velocity += JPH::Vec3(0, cc.jumpSpeed, 0);
    } else {
        JPH::Vec3 horizontal(current.GetX(), 0, current.GetZ());
        float k = std::clamp(cc.airControl * 10.0f * dt, 0.0f, 1.0f);
        velocity = horizontal + (wish - horizontal) * k + JPH::Vec3(0, current.GetY(), 0);
    }
    if (driveH) {  // the drive's velocity, not limited by MoveSpeed, plus a part of the player's walking
        const float control = std::clamp(finite(drive.control), 0.0f, 1.0f);
        const JPH::Vec3 base = onGround && towardsGround ? JPH::Vec3(ground.GetX(), 0, ground.GetZ()) : JPH::Vec3::sZero();
        velocity = JPH::Vec3(base.GetX() + finite(drive.velocity.x) + wish.GetX() * control, velocity.GetY(),
                             base.GetZ() + finite(drive.velocity.z) + wish.GetZ() * control);
    }
    if (driveV) velocity.SetY(finite(drive.velocity.y));
    float gravitySteps = 1.0f;
    if (drive.flags & MoveDrive::Impulse) {  // before gravity: a launch of v rises v^2 / 2g
        const JPH::Vec3 impulse(finite(drive.impulse.x), finite(drive.impulse.y), finite(drive.impulse.z));
        velocity = drive.impulseSet ? impulse : velocity + impulse;
        gravitySteps = 0.5f;  // the impulse comes in the middle of the step's gravity (no v*dt/2 lost from the height)
    }
    velocity += gravity * (dt * gravitySteps);
    ch.SetLinearVelocity(velocity);

    JPH::CharacterVirtual::ExtendedUpdateSettings update;
    update.mStickToFloorStepDown = JPH::Vec3(0, -std::max(0.0f, cc.stepHeight), 0);
    update.mWalkStairsStepUp = JPH::Vec3(0, std::max(0.0f, cc.stepHeight), 0);
    im.needTerrain(ch, velocity, dt, std::max(0.0f, cc.stepHeight));
    const JoltGlobals& g = jolt();
    const JPH::ObjectLayer layer = Layers::encode(it->second.layer, true);  // collides with what its layer collides with
    ch.ExtendedUpdate(dt, gravity, update, JPH::DefaultBroadPhaseLayerFilter(g.objectVsBroadPhase, layer),
                      JPH::DefaultObjectLayerFilter(im.pairs, layer), IgnoreEntityFilter(e, im.jointContacts.ignored, true), {}, im.temp);

    // The engine's forward is -Z (Transform forward = (-sin yaw, 0, -cos yaw); imported characters
    // are turned to face it), so the yaw that faces the walking direction (x, z) is atan2(-x, -z).
    // A facing given with the intent (strafing around a target) wins over the walking direction.
    if (intent.hasFacing && std::isfinite(intent.facing)) it->second.yaw = intent.facing;
    else if (len > 0.01f) it->second.yaw = std::atan2(-x, -z);
    return characterState(e);
}

CharacterState JoltPhysicsWorld::characterState(EntityId e) const {
    auto it = impl_->characters.find(e);
    if (it == impl_->characters.end()) return {};
    const JPH::CharacterVirtual& ch = *it->second.character;
    CharacterState s;
    s.position = fromJ(ch.GetPosition());
    s.velocity = fromJ(ch.GetLinearVelocity());
    s.yaw = it->second.yaw;
    s.grounded = ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
    return s;
}

void JoltPhysicsWorld::setCharacterState(EntityId e, const CharacterState& state) {
    auto it = impl_->characters.find(e);
    if (it == impl_->characters.end()) return;
    JPH::CharacterVirtual& ch = *it->second.character;
    ch.SetPosition(toJR(state.position));
    ch.SetLinearVelocity(toJ(state.velocity));
    it->second.yaw = state.yaw;
    impl_->needTerrain(ch, ch.GetLinearVelocity(), 0.0f, 0.0f);
    // Ground contacts belong to the old position: find them again so the next step starts from
    // the same situation as on the server.
    const JoltGlobals& g = jolt();
    const JPH::ObjectLayer layer = Layers::encode(it->second.layer, true);
    ch.RefreshContacts(JPH::DefaultBroadPhaseLayerFilter(g.objectVsBroadPhase, layer),
                       JPH::DefaultObjectLayerFilter(impl_->pairs, layer), IgnoreEntityFilter(e, impl_->jointContacts.ignored, true), {}, impl_->temp);
}

void JoltPhysicsWorld::writeCharacter(World& world, EntityId e, const CharacterState& state, Vec3 move) {
    auto it = impl_->characters.find(e);
    if (it == impl_->characters.end()) return;
    if (auto* t = world.get<Transform>(e)) {
        t->position = state.position;
        t->rotation = quatFromYawPitchRoll(state.yaw);
    }
    if (auto* cc = world.get<CharacterController>(e)) {
        cc->velocity = state.velocity;
        cc->grounded = state.grounded ? 1u : 0u;
        cc->move = move;
    }
    it->second.position = state.position;
    it->second.velocity = state.velocity;
}

bool JoltPhysicsWorld::raycast(const WorldPosition& origin, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore, uint32_t layerMask) const {
    ME_PROFILE_SCOPE("Physics: raycast");
    float len = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(len > 1e-6f) || !std::isfinite(len) || !(maxDistance > 0.0f)) return false;
    maxDistance = physics::farthest(maxDistance);
    JPH::Vec3 dir = toJ(direction) / len;
    JPH::RRayCast ray{toJR(origin), dir * maxDistance};
    JPH::RayCastResult result;
    const IgnoreEntityFilter filter(ignore, impl_->jointContacts.ignored);
    const LayerMaskFilter layers(layerMask);
    const JPH::Vec3 from = toJ(origin);
    impl_->ground.nearest(from, from + dir * maxDistance, JPH::Vec3::sZero(), [&] {
        impl_->system.GetNarrowPhaseQuery().CastRay(ray, result, {}, layers, filter);  // (only what is nearer than `result`)
        return result.mFraction;
    });
    if (result.mBodyID.IsInvalid()) return false;
    JPH::RVec3 point = ray.GetPointOnRay(result.mFraction);
    const auto reading = impl_->ground.reading();
    JPH::BodyLockRead lock(impl_->system.GetBodyLockInterface(), result.mBodyID);
    if (!lock.Succeeded()) return false;
    const JPH::Body& body = lock.GetBody();
    hit.entity = static_cast<EntityId>(body.GetUserData());
    hit.point = fromJ(point);
    hit.normal = fromJ(body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point));
    hit.distance = result.mFraction * maxDistance;
    hit.part = physics::partOf(body, result.mSubShapeID2);
    return true;
}

namespace {

// Entities whose bodies overlap a shape placed at `com` (its center of mass in world space), each
// once, by entity id. Zones have no bodies, so they are never found.
size_t overlapShape(const JPH::PhysicsSystem& system, physics::GroundBodies& ground, const IgnoredEntities& ignored, const JPH::Shape& shape, JPH::RMat44Arg com, EntityId* out, size_t capacity,
                    EntityId ignore, uint32_t layerMask) {
    thread_local BodyCollector hits;  // no allocation per query once it has grown
    thread_local std::vector<EntityId> found;
    hits.Reset();
    hits.bodies.clear();
    found.clear();
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    const LayerMaskFilter layers(layerMask);
    const IgnoreEntityFilter filter(ignore, ignored);
    if (ground.partial()) ground.needBox(shape.GetWorldSpaceBounds(com, JPH::Vec3::sReplicate(1.0f)));
    const auto reading = ground.reading();
    system.GetNarrowPhaseQuery().CollideShape(&shape, JPH::Vec3::sReplicate(1.0f), com, settings, com.GetTranslation(), hits, {}, layers, filter);
    for (const JPH::BodyID& id : hits.bodies) {
        JPH::BodyLockRead lock(system.GetBodyLockInterface(), id);
        if (lock.Succeeded()) found.push_back(static_cast<EntityId>(lock.GetBody().GetUserData()));
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    const size_t n = std::min(capacity, found.size());
    if (out && n) std::copy_n(found.begin(), n, out);
    return out ? n : 0;
}

}  // namespace

size_t JoltPhysicsWorld::overlapSphere(const WorldPosition& center, float radius, EntityId* out, size_t capacity, EntityId ignore, uint32_t layerMask) const {
    ME_PROFILE_SCOPE("Physics: overlap");
    if (!(radius > 0.0f) || !std::isfinite(radius)) return 0;
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();  // on the stack: Jolt must not free it
    return overlapShape(impl_->system, impl_->ground, impl_->jointContacts.ignored, sphere, JPH::RMat44::sTranslation(toJR(center)), out, capacity, ignore, layerMask);
}

size_t JoltPhysicsWorld::overlapBox(const WorldPosition& center, Vec3 halfExtents, Quat rotation, EntityId* out, size_t capacity, EntityId ignore,
                                    uint32_t layerMask) const {
    const JPH::Vec3 half(std::max(std::abs(halfExtents.x), 1e-3f), std::max(std::abs(halfExtents.y), 1e-3f), std::max(std::abs(halfExtents.z), 1e-3f));
    JPH::BoxShape box(half, std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin()));
    box.SetEmbedded();
    return overlapShape(impl_->system, impl_->ground, impl_->jointContacts.ignored, box, JPH::RMat44::sRotationTranslation(toJ(rotation), toJR(center)), out, capacity, ignore, layerMask);
}

bool JoltPhysicsWorld::sphereCast(const WorldPosition& origin, float radius, Vec3 direction, float maxDistance, RaycastHit& hit, EntityId ignore,
                                  uint32_t layerMask) const {
    const float len = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
    if (!(len > 1e-6f) || !std::isfinite(len) || !(maxDistance > 0.0f) || !(radius > 0.0f) || !std::isfinite(radius)) return false;
    maxDistance = physics::farthest(maxDistance);
    JPH::SphereShape sphere(radius);
    sphere.SetEmbedded();
    const JPH::Vec3 dir = toJ(direction) / len;
    const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(&sphere, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(toJR(origin)), dir * maxDistance);
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = true;  // started inside something: where it is deepest
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> closest;
    const LayerMaskFilter layers(layerMask);
    const IgnoreEntityFilter filter(ignore, impl_->jointContacts.ignored);
    const JPH::Vec3 from = toJ(origin);
    impl_->ground.nearest(from, from + dir * maxDistance, JPH::Vec3::sReplicate(radius), [&] {
        impl_->system.GetNarrowPhaseQuery().CastShape(cast, settings, toJR(origin), closest, {}, layers, filter);
        return closest.HadHit() ? closest.mHit.mFraction : 2.0f;
    });
    if (!closest.HadHit()) return false;
    const JPH::ShapeCastResult& r = closest.mHit;
    const auto reading = impl_->ground.reading();
    JPH::BodyLockRead lock(impl_->system.GetBodyLockInterface(), r.mBodyID2);
    if (!lock.Succeeded()) return false;
    hit.entity = static_cast<EntityId>(lock.GetBody().GetUserData());
    hit.point = fromJ(toJR(origin) + r.mContactPointOn2);
    hit.normal = fromJ((-r.mPenetrationAxis).NormalizedOr(JPH::Vec3::sAxisY()));
    hit.distance = r.mFraction * maxDistance;
    hit.part = physics::partOf(lock.GetBody(), r.mSubShapeID2);
    return true;
}

size_t JoltPhysicsWorld::raycastAll(const WorldPosition& origin, Vec3 direction, float maxDistance, RaycastHit* out, size_t capacity, EntityId ignore,
                                    uint32_t layerMask) const {
    if (impl_->ground.partial() && direction.x * direction.x + direction.y * direction.y + direction.z * direction.z > 1e-12f && maxDistance > 0.0f) {
        const JPH::Vec3 from = toJ(origin);
        impl_->ground.needSweep(from, from + toJ(direction).Normalized() * physics::farthest(maxDistance), JPH::Vec3::sZero());
    }
    const auto reading = impl_->ground.reading();
    return physics::rayHits(impl_->system, origin, direction, maxDistance, LayerMaskFilter(layerMask), IgnoreEntityFilter(ignore, impl_->jointContacts.ignored),
                            out, capacity);
}

size_t JoltPhysicsWorld::castCollider(const Collider& collider, const WorldPosition& position, Quat rotation, Vec3 direction, float maxDistance, RaycastHit* out,
                                      size_t capacity, EntityId ignore, uint32_t layerMask) const {
    if (isAbsent(collider)) return 0;
    const JPH::RefConst<JPH::Shape> shape = colliderShape(collider, {1, 1, 1}, ShapeUse::Dynamic);
    const JPH::RMat44 start = JPH::RMat44::sRotationTranslation(toJ(rotation), toJR(position)).PreTranslated(shape->GetCenterOfMass());
    if (impl_->ground.partial() && direction.x * direction.x + direction.y * direction.y + direction.z * direction.z > 1e-12f && maxDistance > 0.0f) {
        const JPH::AABox box = shape->GetWorldSpaceBounds(start, JPH::Vec3::sReplicate(1.0f));
        impl_->ground.needSweep(box.GetCenter(), box.GetCenter() + toJ(direction).Normalized() * physics::farthest(maxDistance), box.GetExtent());
    }
    const auto reading = impl_->ground.reading();
    return physics::castHits(impl_->system, *shape, start, direction, maxDistance, LayerMaskFilter(layerMask),
                             IgnoreEntityFilter(ignore, impl_->jointContacts.ignored), out, capacity);
}

size_t JoltPhysicsWorld::overlapCollider(const Collider& collider, const WorldPosition& position, Quat rotation, EntityId* out, size_t capacity, EntityId ignore,
                                         uint32_t layerMask) const {
    if (isAbsent(collider)) return 0;
    const JPH::RefConst<JPH::Shape> shape = colliderShape(collider, {1, 1, 1}, ShapeUse::Dynamic);
    const JPH::RMat44 com = JPH::RMat44::sRotationTranslation(toJ(rotation), toJR(position)).PreTranslated(shape->GetCenterOfMass());
    return overlapShape(impl_->system, impl_->ground, impl_->jointContacts.ignored, *shape, com, out, capacity, ignore, layerMask);
}

void JoltPhysicsWorld::addImpulse(EntityId e, Vec3 impulse) { push(e, BodyPush::Impulse, impulse); }

void JoltPhysicsWorld::push(EntityId e, BodyPush kind, Vec3 value, const WorldPosition* point) {
    const auto finite = [](Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    if (impl_->role != Role::Server || !finite(value) || (point && !finite(*point))) return;
    Impl::Push p;
    p.entity = e;
    p.kind = kind;
    p.value = value;
    p.atPoint = point != nullptr;
    if (point) p.point = *point;
    impl_->queue(p);
}

void JoltPhysicsWorld::setSleeping(EntityId e, bool sleeping) {
    if (impl_->role != Role::Server) return;
    Impl::Push p;
    p.what = sleeping ? Impl::Push::What::Sleep : Impl::Push::What::Wake;
    p.entity = e;
    impl_->queue(p);
}

void JoltPhysicsWorld::explode(const WorldPosition& center, float radius, float impulse, float lift, EntityId ignore, uint32_t layerMask) {
    if (impl_->role != Role::Server || !(radius > 0.0f) || !std::isfinite(radius) || !std::isfinite(impulse)) return;
    std::vector<EntityId> found(64);
    size_t n = 0;
    while ((n = overlapSphere(center, radius, found.data(), found.size(), ignore, layerMask)) == found.size()) found.resize(found.size() * 2);
    lift = std::isfinite(lift) ? std::clamp(lift, 0.0f, 1.0f) : 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const auto it = impl_->bodies.find(found[i]);
        JPH::AABox box;  // from the blast's center
        JPH::Vec3 out;
        WorldPosition low, high;
        if (it == impl_->bodies.end() && impl_->soft && impl_->soft->bounds(found[i], low, high)) {
            box = JPH::AABox(toJ(low - center), toJ(high - center));
            out = box.GetCenter();
        } else {
            if (it == impl_->bodies.end() || it->second.motion != JPH::EMotionType::Dynamic) continue;
            JPH::BodyLockRead lock(impl_->system.GetBodyLockInterface(), it->second.id);
            if (!lock.Succeeded()) continue;
            const JPH::RMat44 place = lock.GetBody().GetCenterOfMassTransform();
            out = JPH::Vec3(place.GetTranslation() - toJR(center));
            box = lock.GetBody().GetShape()->GetWorldSpaceBounds(JPH::Mat44::sRotationTranslation(lock.GetBody().GetRotation(), out), JPH::Vec3::sOne());
        }
        // where the blast reaches the body first: pushed there it turns too, unless hit head-on
        const JPH::Vec3 away = (out.NormalizedOr(JPH::Vec3::sAxisY()) * (1.0f - lift) + JPH::Vec3::sAxisY() * lift).NormalizedOr(JPH::Vec3::sAxisY());
        const JPH::Vec3 nearest = box.GetClosestPoint(JPH::Vec3::sZero());
        const float distance = nearest.Length();
        if (distance >= radius) continue;
        const WorldPosition at = center + fromJ(nearest);
        push(found[i], BodyPush::Impulse, fromJ(away) * (impulse * (1.0f - distance / radius)), distance > 0.0f ? &at : nullptr);
    }
}

bool JoltPhysicsWorld::bodyState(EntityId e, BodyState& out) const {
    const auto it = impl_->bodies.find(e);
    if (it == impl_->bodies.end() || it->second.motion != JPH::EMotionType::Dynamic) return false;
    const auto reading = impl_->ground.reading();
    JPH::BodyLockRead lock(impl_->system.GetBodyLockInterface(), it->second.id);
    if (!lock.Succeeded()) return false;
    const JPH::Body& body = lock.GetBody();
    const float inverse = body.GetMotionProperties()->GetInverseMass();
    // (no inverse mass: it may not move along any axis, only turn)
    out.mass = inverse > 0.0f ? 1.0f / inverse : 0.0f;
    out.centerOfMass = fromJ(body.GetCenterOfMassPosition());
    out.velocity = fromJ(body.GetLinearVelocity());
    out.angularVelocity = fromJ(body.GetAngularVelocity());
    out.sleeping = !body.IsActive();
    return true;
}

}  // namespace me
