#pragma once
// Project Settings > Physics (ProjectSettings/Physics.json).
#include <cstdint>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Types.h"

namespace me {

struct PhysicsSettings {
    static constexpr const char* kSection = "Physics";
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    float simulationRate = 60.0f;          // internal collision steps per second
    uint32_t maxBodies = 65536;            // server limit (clients use a quarter)
    float characterPushStrength = 200.0f;  // N: how hard characters push dynamic bodies

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

}  // namespace me
