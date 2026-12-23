#pragma once
// Soft bodies of a physics world: cloth, ropes, jelly, balloons (Jolt's soft bodies: particles with constraints between
// them). JoltPhysicsWorld::softBodies() gives them; package me.softbody drives them from its components
// (docs/design/soft-bodies.md).
//
//  - On a server they are bodies of the map's physics world: they push and are pushed, rays and zones find them. They
//    are simulated by PhysicsWorld::step() with everything else.
//  - On a client they are for looks and live in a small world of their own, which mirrors what is near them (every kind
//    of collider, the predicted character too). step() simulates them; the client's physics world, its queries and
//    its prediction know nothing of them.
//
// Characters push soft bodies and are never stopped by them.
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "me/core/Types.h"

namespace me {

// What soft bodies are made of, at rest, in the entity's space before its scale. Shared by every body made from it.
struct SoftBodyShape {
    std::vector<Vec3> particles;
    std::vector<uint32_t> triangles;  // the surface, counterclockwise from outside; empty: a rope
    std::vector<uint32_t> lines;      // pairs of particles, for ropes: one piece after another from one end to the other
    // Skinned shapes (a cape that is part of a character's model); empty otherwise.
    struct Skin {
        uint16_t joints[4] = {};
        float weights[4] = {};
    };
    std::vector<Skin> skin;       // one per particle
    std::vector<float> reach;     // one per particle: meters it may move from where the bones put it; 0 = held there, < 0 = any distance
    uint32_t boneCount = 0;
    uint64_t id = 0;              // another value for other contents (bodies are made again when it changes)
    bool skinned() const { return boneCount > 0 && skin.size() == particles.size() && reach.size() == particles.size(); }
};

struct SoftBodyTuning {
    float mass = 1.0f;          // kg, all particles together
    // How much it gives, from 0 (as stiff as the solver gets it) to 1 (hardly any resistance). The same value feels the
    // same whatever the mass.
    float stretch = 0.0f;       // along its edges
    float shear = 0.3f;         // squares into diamonds
    float bend = 0.7f;          // 1 = folds freely
    float maxStretch = 1.05f;   // no particle is farther from the nearest held one than this times its distance at rest; 0 = no limit
    float pressure = 0.0f;      // Pa inside a closed surface at its rest size (more when squeezed, less when it grows)
    float damping = 0.1f;       // part of the speed lost per second
    float friction = 0.4f;
    float restitution = 0.0f;
    float gravityScale = 1.0f;
    float thickness = 0.02f;    // m: how far particles stay from what they touch
    uint32_t iterations = 5;    // of the solver per step: more = stiffer
    uint32_t layer = 0;         // collision layer, like Collider.layer
    bool closed = false;        // the surface encloses something: rays hit it only from outside
};

struct SoftBodyDesc {
    std::shared_ptr<const SoftBodyShape> shape;
    Vec3 scale{1.0f, 1.0f, 1.0f};
    SoftBodyTuning tuning;
    std::vector<uint8_t> held;             // per particle: 1 = moved by hold(), not by forces (empty: none)
    EntityId wearer = kInvalidEntity;      // who wears it: its own colliders are passed once setWearerCapsules() says where its body is
};

struct SoftBodyCapsule {
    Vec3 a, b;  // world space
    float radius = 0.1f;
};

class SoftBodies {
public:
    virtual ~SoftBodies() = default;

    // Makes the soft body of an entity or changes it to match. A changed one keeps where its particles are and how they
    // move as long as their number is the same. False: it could not be made (no particles, the body limit).
    virtual bool put(EntityId e, const SoftBodyDesc& desc, Vec3 position, Quat rotation) = 0;
    virtual void remove(EntityId e) = 0;
    virtual bool has(EntityId e) const = 0;
    virtual size_t count() const = 0;

    // ---- particles, world space, in the order of the shape
    virtual bool positions(EntityId e, std::vector<Vec3>& out) const = 0;
    virtual bool velocities(EntityId e, std::vector<Vec3>& out) const = 0;
    // kg of each, by how much of the surface is around it; 0 = held
    virtual bool masses(EntityId e, std::vector<float>& out) const = 0;
    // Puts the particles somewhere, at rest.
    virtual void place(EntityId e, std::span<const Vec3> positions) = 0;
    // Adds to the speed of the particles that are not held (wind, a blast).
    virtual void addVelocities(EntityId e, std::span<const Vec3> velocities) = 0;
    // The held particles get to `targets` (one per particle of the shape, only those of held ones are read) by the end of the next `dt` seconds.
    virtual void hold(EntityId e, std::span<const Vec3> targets, float dt) = 0;
    // Skinned shapes: the bones of the next step, boneCount 3x4 matrices (rows; model space x inverse bind) of the entity
    // standing at position / rotation. `snap`: every particle goes there at once.
    virtual void pose(EntityId e, std::span<const float> matrices, Vec3 position, Quat rotation, bool snap) = 0;
    // The wearer's body, for this soft body alone (empty: its ordinary colliders). Clients only.
    virtual void setWearerCapsules(EntityId e, std::span<const SoftBodyCapsule> capsules) = 0;

    // ---- the body as a whole
    // Where the entity would stand if the soft body was rigid: the best fit of its particles to their shape.
    virtual bool placement(EntityId e, Vec3& position, Quat& rotation) = 0;
    // Moves it as a whole towards that placement: `share` 1 = all the way, with its speed kept.
    virtual void moveTowards(EntityId e, Vec3 position, Quat rotation, float share) = 0;
    // Takes `share` (0..1) of the speeds of its particles against each other: how it wobbles, not how it flies and turns.
    virtual void calm(EntityId e, float share) = 0;
    // Pulls its particles towards its shape at rest where it is now: `share` 1 = there in one step of `dt`.
    virtual void restore(EntityId e, float share, float dt) = 0;
    virtual void addImpulse(EntityId e, Vec3 impulse) = 0;  // N·s, spread over its mass
    virtual bool bounds(EntityId e, Vec3& min, Vec3& max) const = 0;
    virtual bool sleeping(EntityId e) const = 0;

    // Clients: one step of every soft body. Nothing on a server (they step with their world).
    virtual void step(float dt) = 0;
    // Clients: how many bodies of the physics world are mirrored now (statistics, tests).
    virtual size_t mirrored() const = 0;
};

}  // namespace me
