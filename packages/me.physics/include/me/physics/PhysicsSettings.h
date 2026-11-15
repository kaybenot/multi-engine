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
