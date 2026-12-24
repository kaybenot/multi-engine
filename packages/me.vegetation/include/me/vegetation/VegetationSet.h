#pragma once
// What grows on terrains (a .vegetation file, JSON): a list of plants - trees, bushes, stones, grass - each with how
// densely it stands, where (terrain layers, height, slope, patches of noise), how it varies and whether things collide
// with it. Terrains share a set like they share a material (component Vegetation, VegetationComponents.h).
//
// Nothing here is a list of plants: where every single one stands follows from the set, the terrain and what was
// painted on it (Scatter.h). A forest of millions costs the few lines of this file.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

enum class PlantKind : uint32_t {
    Model = 0,  // a model file: trees, bushes, ferns, stones
    Grass = 1,  // blades made by the engine, dense, near the camera
};

struct Plant {
    uint32_t id = 0;            // never 0, never changes: painted maps and removed plants name it
    std::string name = "Plant";
    bool enabled = true;
    PlantKind kind = PlantKind::Model;
    uint64_t mesh = 0;          // AssetId of the model
    uint64_t material = 0;      // AssetId of a material (0: the model's own)

    // ---- how many
    float spacing = 6.0f;       // m between neighbors: one place for a plant in every square of this size
    float jitter = 1.0f;        // 0 = in rows, 1 = anywhere in its square
    float amount = 1.0f;        // 0..1: share of the places that are taken
    float radius = 0.0f;        // m kept free of the plants below it in the list (0: they may stand in it)

    // ---- where: the product of these. A place that is not on a wanted layer, too steep, ... stays empty
    struct LayerAmount {
        std::string layer;      // the layer's name in the terrain's material
        float amount = 1.0f;    // 0..1 where it is the only layer
    };
    std::vector<LayerAmount> layers;  // empty: on every layer
    float heightMin = -100000.0f, heightMax = 100000.0f;  // m above the terrain's Transform
    float heightFalloff = 10.0f;
    float slopeMin = 0.0f, slopeMax = 40.0f;  // degrees
    float slopeFalloff = 5.0f;
    float patchAmount = 0.0f;     // 0 = evenly, 1 = only in patches
    float patchScale = 40.0f;     // m: the size of the patches
    float patchThreshold = 0.5f;  // 0..1: higher = fewer, smaller patches

    // ---- how each one looks
    float scaleMin = 0.8f, scaleMax = 1.2f;
    float align = 0.0f;         // 0 = upright, 1 = along the ground's normal
    float tilt = 0.0f;          // degrees it leans at most, in any direction
    float sink = 0.0f;          // m into the ground (times its scale)
    uint32_t colorA = 0xFFFFFFFFu, colorB = 0xFFFFFFFFu;  // tint between these two (sRGB RGBA8, 0xAABBGGRR)

    // ---- drawing
    float drawDistance = 1000.0f;   // m; it gets sparser over the last third (0: as far as the camera sees)
    float shadowDistance = 0.0f;    // m from the camera within which it casts shadows (0: always, negative: never)
    float impostorDistance = 0.0f;  // m from which a picture of it is drawn (0: when it is small on the screen, negative: never)
    float wind = 1.0f;              // how much it moves (0: not at all)

    // ---- grass only
    float bladeHeight = 0.5f, bladeWidth = 0.03f;  // m
    uint32_t blades = 6;            // per place
    float bend = 0.4f;              // 0 = straight, 1 = bent over

    // ---- collision: an upright capsule (package me.physics), on the server and the clients
    bool collision = false;
    float collisionRadius = 0.3f, collisionHeight = 4.0f;  // m at scale 1

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

class ME_EXPORT VegetationSet {
public:
    std::vector<Plant> plants;  // the first in the list have priority (Plant::radius)
    uint64_t version = 1;       // in memory: bumped on every change

    const Plant* find(uint32_t id) const;
    // A new plant with an id of its own and defaults that suit its kind.
    Plant& add(PlantKind kind, const char* name);

    nlohmann::json toJson() const;
    bool fromJson(const nlohmann::json& j, std::string* error = nullptr);
    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
    bool load(const std::filesystem::path& file, std::string* error = nullptr);
};

}  // namespace me
