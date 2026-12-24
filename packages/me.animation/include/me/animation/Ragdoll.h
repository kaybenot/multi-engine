#pragma once
// A ragdoll made from a model's skeleton (docs/design/ragdolls.md): one capsule body per bone that matters, joints with the
// limits of the model's rig (or of the humanoid template), motors that hold the animated pose. The server makes the
// bodies when a Ragdoll component is switched on and simulates them with package me.physics; they are ordinary
// entities (Transform, Collider, RigidBody, Joint, RagdollPart), so clients get them like everything else and put the
// bones of the model where they are (AnimationSystem). Planning and posing are pure functions (tests, tools).
#include <functional>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/Skeleton.h"
#include "me/animation/StepBalance.h"
#include "me/netcode/NetTime.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {
class MapInstance;
struct Joint;
}

namespace me::anim {

struct RagdollOptions {
    float minSize = 0.05f;   // bones smaller than this part of the model get no body (not a humanoid's named bones)
    float swing = 0.7853982f;  // joints of bones without a limit: half angle of the cone, radians
    float twist = 0.5235988f;  // ... and twist each way
    bool allBones = false;   // humanoids too: every bone that is large enough instead of the named ones
};
RagdollOptions ragdollOptions(const Ragdoll& settings);

// A body of a ragdoll. Its entity stands at the bone's origin, turned so that its +Y runs along the capsule:
// entity rotation = bone rotation * ragdollAlign(axis).
struct RagdollBody {
    int bone = -1;
    int parent = -1;     // index into the ragdoll's bodies (always smaller); -1: the root
    uint32_t axis = 1;   // the bone's axis the capsule runs along (0 x, 1 y, 2 z)
    Vec3 center;         // the capsule's middle from the bone's origin, in the bone's axes (meters of the model at scale 1)
    float half = 0.0f;   // half the length of its segment (0: a ball)
    float radius = 0.0f;
    JointLimit limit;    // how it turns against its parent, from the rest pose (Hinge or Ball)
    Quat rest;           // the bone's rotation in the rest pose as seen from the parent body's bone
    float volume() const;
};

// The turn that takes +Y to the bone's x (0), y (1) or z (2) axis.
Quat ragdollAlign(uint32_t axis);

// The bodies of a skeleton, parents first. A humanoid (Skeleton::humanoid) gets the usual ones: hips, spine, chest, head,
// upper and lower arms and legs, hands, feet; other skeletons every bone whose vertices span at least minSize of the
// model. Limits come from the skeleton (its rig), else a humanoid's from the rig template, else swing and twist.
// `size`: the model's largest side in the rest pose. Empty: a skeleton without bones.
std::vector<RagdollBody> ragdollBodies(const Skeleton& skeleton, const RagdollOptions& options, float* size = nullptr);

// A body where the server would make it for an entity that stands at a Transform, with its bones at a pose.
struct PlacedRagdollBody {
    WorldPosition joint;  // the bone's origin: what it turns about
    Quat rotation;        // of the bone
    Quat rest;            // of the bone in the rest pose of its joint, as the parent body stands now: its limit counts from here
    WorldPosition a, b;   // the capsule's segment (the same point twice: a ball)
    float radius = 0.0f;
    float mass = 0.0f;    // kg
};
// The bodies in the world (`model`: as localToModel makes it, `mass`: of all of them together; not above 0: a person's 75 kg).
std::vector<PlacedRagdollBody> placeRagdoll(const std::vector<RagdollBody>& bodies, const std::vector<Mat34>& model, const Transform& at, float mass);

// Pairs of bodies, not joined to each other, whose capsules touch in a pose (model-space bones, localToModel).
std::vector<std::pair<int, int>> ragdollTouching(const std::vector<RagdollBody>& bodies, const std::vector<Mat34>& model);

// A bone placed by a ragdoll's body, in the model's space.
struct RagdollBonePose {
    int bone = -1;
    Vec3 position;
    Quat rotation;
    bool turnOnly = false;  // a limb on an animated body: only the rotation counts, its joints hold it where the skeleton says
};
// Puts the bones of `poses` where they say (their scale stays); the bones between and below keep their place relative to
// their parents. `poses` in any order; `model` as localToModel makes it.
void applyRagdollPose(const Skeleton& skeleton, const std::vector<RagdollBonePose>& poses, std::vector<Mat34>& model);
// A part's Transform as a bone in the model's space of an entity that stands at `placement`.
RagdollBonePose ragdollBonePose(int bone, uint32_t axis, const Transform& part, const Transform& placement);

// The two-bone legs a character steps with (Ragdoll: kRagdollStep), in the rest pose at scale 1.
struct RagdollLegs {
    int upper[2] = {-1, -1}, lower[2] = {-1, -1}, foot[2] = {-1, -1};  // bones, left and right
    Vec3 stance[2];       // the ankles from the hips bone, in the model's axes
    float length = 0.0f;  // of a leg, hip joint to ankle
    float ankle = 0.0f;   // the ankles' height over the ground
    bool valid() const { return foot[0] >= 0 && foot[1] >= 0; }
};
RagdollLegs ragdollLegs(const Skeleton& skeleton);
// Bends the legs of a pose so that the ankles are at `ankles` and the feet turned as `turns` (model space).
void poseLegs(const Skeleton& skeleton, const RagdollLegs& legs, const Vec3 ankles[2], const Quat turns[2], std::vector<Mat34>& model);

// The ragdolls of a server world: makes and removes their bodies, drives their motors. Owned by AnimationServerSystem,
// which runs it after the clips (before physics).
class RagdollSimulation {
public:
    // The pose an entity's animation has at a time (0: now), without its ragdoll.
    using PoseSource = std::function<bool(EntityId entity, NetTime time, std::vector<Mat34>& model, Transform& placement)>;
    RagdollSimulation(World& world, MapInstance* instance, PoseSource animated);

    void update(float dt);
    // Makes the bodies of an entity that is a ragdoll now, or has a RagdollLimb, instead of at the end of the tick. False: it has none (not
    // switched on, no skinned model, no physics package).
    bool make(EntityId owner);
    // Starts (or changes the strength of) a limb on an entity of its own, unless the character has one for that bone. False:
    // no bodies (as make()).
    bool startLimb(EntityId owner, uint32_t bone, float strength);
    void stopLimb(EntityId owner, uint32_t bone);  // bone 0: every limb of the character
    // The simulated body of a bone, by nameHash; a bone without one: the nearest bone above it that has (kInvalidEntity: none).
    EntityId part(EntityId owner, uint32_t bone);
    // An impulse (N·s) on the body of a bone, as a change of its velocity: works in the tick the ragdoll starts.
    bool push(EntityId owner, uint32_t bone, Vec3 impulse);
    // The bones where the bodies are (`model`: the animated pose). False: no ragdoll.
    bool pose(EntityId owner, NetTime time, const Transform& placement, std::vector<Mat34>& model);

private:
    struct Record {
        std::shared_ptr<const Skeleton> skeleton;
        std::vector<RagdollBody> bodies;
        std::vector<EntityId> parts;  // per body
        std::vector<float> loads;     // per body: how much stiffer its motor is for what hangs on it
        std::vector<uint8_t> simulated;  // per body; the others are the animated body that limbs hang on and lie against
        std::vector<float> strengths;    // per body, of this tick
        std::vector<EntityId> apart;     // joints that only keep two bodies from colliding
        RagdollLegs legs;
        bool stepping = false;
        StepBalance steps;
        Vec3 stepsFrom;        // what `steps` counts its places from
        Vec3 startVelocity;  // of the character when it became a ragdoll
        EntityId hold = kInvalidEntity;  // the joint that holds the root body up (Ragdoll::balance)
        float size = 1.0f;   // of the model, in the world
        float scale = 1.0f;
        WorldPosition lastRoot;       // where the animation had the root body a tick ago
        bool hasLast = false;
        bool landed = false;  // its steps ended in the last tick
        Vec3 rest;            // how far from there the body still stands since
        bool driven = false;  // drive() has run once
        bool failed = false;
    };
    std::shared_ptr<const Skeleton> skeletonOf(EntityId owner) const;
    struct LimbOf {
        uint32_t bone = 0;
        float strength = 0.0f;
    };
    void gatherLimbs();
    bool active(EntityId owner) const;  // the whole character
    bool wanted(EntityId owner) const { return active(owner) || limbs_.count(owner) != 0; }
    Ragdoll settingsOf(EntityId owner) const;
    // Which bodies are simulated now, and how strong they are; the entities changed to match.
    void arrange(EntityId owner, const Ragdoll& settings, Record& record, const Transform& at);
    void simulate(EntityId owner, const Ragdoll& settings, Record& record, size_t body, bool on);
    EntityId helper(EntityId owner, const Joint& joint);
    // Catching itself (kRagdollStep): the hips' target and velocity, the legs of model_. False: the animation leads.
    bool step(EntityId owner, Record& record, Transform& at, const WorldPosition& where, Vec3 reference, float force, float dt, WorldPosition& target, Vec3& velocity);
    Record* build(EntityId owner);
    bool adopt(EntityId owner, Record& record);
    void create(EntityId owner, const Ragdoll& settings, Record& record, const Transform& at, const std::vector<Mat34>& model);
    void drive(EntityId owner, const Ragdoll& settings, Record& record, float dt);
    void follow(EntityId owner, Record& record);
    template <class T>
    T* get(ComponentId c, EntityId e) const {
        return c == kInvalidComponent ? nullptr : static_cast<T*>(world_.get(c, e));
    }

    World& world_;
    MapInstance* instance_;
    PoseSource animated_;
    std::unordered_map<EntityId, Record> records_;
    std::unordered_map<EntityId, std::vector<LimbOf>> limbs_;
    std::vector<Mat34> model_, before_;
    ComponentId ragdoll_, limb_, part_, transform_, model3d_, collider_, rigidBody_, joint_, character_, serverOnly_, name_, attachment_;
    bool warned_ = false;
};

}  // namespace me::anim
