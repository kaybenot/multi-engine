#include "me/physics/PhysicsSettings.h"

#include <algorithm>

#include "me/core/Json.h"

namespace me {
using nlohmann::json;

json PhysicsSettings::write() const {
    return {{"gravity", jsonVec3(gravity)},
            {"simulationRate", simulationRate},
            {"maxBodies", maxBodies},
            {"characterPushStrength", characterPushStrength}};
}

void PhysicsSettings::read(const json& j) {
    if (j.is_object() && j.contains("gravity")) gravity = jsonVec3(j["gravity"], gravity);
    jsonRead(j, "simulationRate", simulationRate);
    jsonRead(j, "maxBodies", maxBodies);
    jsonRead(j, "characterPushStrength", characterPushStrength);
    simulationRate = std::clamp(simulationRate, 10.0f, 1000.0f);
    maxBodies = std::clamp<uint32_t>(maxBodies, 256, 1u << 22);
    characterPushStrength = std::max(0.0f, characterPushStrength);
}

}  // namespace me
