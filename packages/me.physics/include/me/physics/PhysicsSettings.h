#pragma once
// Project Settings > Physics (ProjectSettings/Physics.json).
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me {

struct PhysicsSettings {
    static constexpr const char* kSection = "Physics";
    static constexpr uint32_t kMaxLayers = 32;  // Collider.layer / CharacterController.layer: 0..31

    Vec3 gravity{0.0f, -9.81f, 0.0f};
    float simulationRate = 60.0f;          // internal collision steps per second
    uint32_t maxBodies = 65536;            // server limit (clients use a quarter)
    float characterPushStrength = 200.0f;  // N: how hard characters push dynamic bodies

    uint32_t maxBodyPairs = 0;             // pairs of bodies near each other at once, server; 0 = as many as maxBodies
    uint32_t maxContacts = 0;              // pairs of bodies that touch at once, server; 0 = half of maxBodies
    uint32_t solverIterations = 10;        // passes over the speeds of touching and joined bodies (RigidBody::iterations: of one)
    uint32_t positionIterations = 2;       // passes that push apart bodies that sank into each other
    float sleepTime = 0.5f;                // s without moving before a body falls asleep; 0 = bodies never sleep
    float sleepSpeed = 0.03f;              // m/s: slower than this is not moving
    float bounceSpeed = 1.0f;              // m/s: slower impacts do not bounce (things come to rest)
    float defaultFriction = 0.2f;          // of colliders with neither a RigidBody nor a PhysicsSurface
    float defaultRestitution = 0.0f;
    // MB of terrain collision, per map: terrains that need more are loaded around what moves and what is asked
    // about, and the ones not needed lately are dropped. 0 = no limit: every terrain is loaded with the map.
    uint32_t terrainCollisionMemory = 256;
    // MB of collision shapes made from models (Mesh and Convex Hull colliders), of the whole process: beyond it, those
    // no body uses any more are dropped, the ones not used for the longest time first, and made again when a body needs
    // them. Shapes in use are never dropped. 0 = no limit: every shape stays.
    uint32_t shapeMemory = 256;

    // Collision layers: names by number (empty = unused; layer 0 is "Default" unless renamed) and
    // which layers collide with which (row `a`, bit `b`; always symmetric). Everything collides
    // with everything by default. Saved as names: "layers" and the pairs that do NOT collide.
    std::vector<std::string> layers{"Default"};
    std::array<uint32_t, kMaxLayers> collisionMasks = defaultMasks();

    static std::array<uint32_t, kMaxLayers> defaultMasks() {
        std::array<uint32_t, kMaxLayers> masks{};
        masks.fill(~0u);
        return masks;
    }
    bool collides(uint32_t a, uint32_t b) const {
        return a < kMaxLayers && b < kMaxLayers && (collisionMasks[a] >> b & 1u) != 0;
    }
    void setCollides(uint32_t a, uint32_t b, bool on) {
        if (a >= kMaxLayers || b >= kMaxLayers) return;
        if (on) {
            collisionMasks[a] |= 1u << b;
            collisionMasks[b] |= 1u << a;
        } else {
            collisionMasks[a] &= ~(1u << b);
            collisionMasks[b] &= ~(1u << a);
        }
    }
    // The layer's name, or "Layer N" for an unnamed one.
    std::string layerName(uint32_t layer) const;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

}  // namespace me
