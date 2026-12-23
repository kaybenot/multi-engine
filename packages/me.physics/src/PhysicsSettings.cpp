#include "me/physics/PhysicsSettings.h"

#include <algorithm>

#include "me/core/Json.h"

namespace me {
using nlohmann::json;

std::string PhysicsSettings::layerName(uint32_t layer) const {
    if (layer < layers.size() && !layers[layer].empty()) return layers[layer];
    return "Layer " + std::to_string(layer);
}

json PhysicsSettings::write() const {
    json names = json::array();
    for (const std::string& name : layers) names.push_back(name);
    json ignored = json::array();  // only what differs from "everything collides"
    for (uint32_t a = 0; a < kMaxLayers; ++a)
        for (uint32_t b = a; b < kMaxLayers; ++b)
            if (!collides(a, b)) ignored.push_back(json::array({layerName(a), layerName(b)}));
    return {{"gravity", jsonVec3(gravity)},
            {"simulationRate", simulationRate},
            {"maxBodies", maxBodies},
            {"characterPushStrength", characterPushStrength},
            {"layers", std::move(names)},
            {"ignoredLayerPairs", std::move(ignored)}};
}

void PhysicsSettings::read(const json& j) {
    if (j.is_object() && j.contains("gravity")) gravity = jsonVec3(j["gravity"], gravity);
    jsonRead(j, "simulationRate", simulationRate);
    jsonRead(j, "maxBodies", maxBodies);
    jsonRead(j, "characterPushStrength", characterPushStrength);
    simulationRate = std::max(simulationRate, 1.0f);
    maxBodies = std::clamp<uint32_t>(maxBodies, 256, 1u << 23);  // Jolt's body ids have 23 bits
    characterPushStrength = std::max(0.0f, characterPushStrength);

    if (!j.is_object()) return;
    if (const auto it = j.find("layers"); it != j.end() && it->is_array()) {
        layers.clear();
        for (const json& name : *it) {
            if (layers.size() == kMaxLayers) break;
            layers.push_back(name.is_string() ? name.get<std::string>() : std::string());
        }
        while (!layers.empty() && layers.back().empty()) layers.pop_back();
        if (layers.empty()) layers.push_back("Default");
    }
    collisionMasks = defaultMasks();
    if (const auto it = j.find("ignoredLayerPairs"); it != j.end() && it->is_array()) {
        auto index = [&](const json& name) -> int {
            if (!name.is_string()) return -1;
            const std::string s = name.get<std::string>();
            for (uint32_t i = 0; i < kMaxLayers; ++i)
                if (layerName(i) == s) return static_cast<int>(i);
            return -1;
        };
        for (const json& pair : *it) {
            if (!pair.is_array() || pair.size() != 2) continue;
            const int a = index(pair[0]), b = index(pair[1]);
            if (a >= 0 && b >= 0) setCollides(static_cast<uint32_t>(a), static_cast<uint32_t>(b), false);
        }
    }
}

}  // namespace me
