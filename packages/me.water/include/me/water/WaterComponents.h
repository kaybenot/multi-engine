#pragma once
// Water as components (package me.water): a WaterSurface is an ocean (infinite, at its
// Transform's height), a lake or a river (a box of `size`, placed and turned by the Transform;
// a river flows along its forward axis, -Z). Waves come from WaterSimulation (deterministic: the
// server floats things on the same waves every client draws). Buoyancy pushes a RigidBody up
// where it is under water (server).
#include <cstdint>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

class ComponentRegistry;
class World;
struct Transform;

enum class WaterType : uint32_t { Ocean = 0, River = 1, Lake = 2 };

struct WaterSurface {
    uint32_t type = 0;                // WaterType
    Vec3 size{50.0f, 10.0f, 50.0f};   // lake / river: width (x), depth below the surface (y), length (z), meters
    // waves
    float windSpeed = 8.0f;           // m/s: bigger, longer waves (ocean ~5..20; lakes and rivers have short fetch)
    float windDirection = 30.0f;      // degrees (0 = +X, 90 = +Z)
    float amplitude = 1.0f;           // multiplier of the wave height
    float choppiness = 1.0f;          // 0..2: sharper crests
    float currentSpeed = 0.0f;        // m/s along the Transform's -Z (rivers; carries the waves)
    uint32_t seed = 1;
    // looks
    uint32_t scatteringColor = 0xFF8C5A1Au;  // RGBA8 (sRGB): the color of deep water (default: blue-green)
    float absorptionDistance = 6.0f;  // meters you can see into the water
    float smoothness = 0.96f;
    float refraction = 0.15f;         // how much waves bend what is seen through them
    float foam = 0.5f;                // 0..1: foam on breaking crests
    float shoreFoam = 1.0f;           // meters of foam where the water meets objects
    float caustics = 0.6f;            // 0..1: light patterns on what is under water
};

// Pushes a RigidBody up while it is under water (server). The force acts at the Transform's
// position (+ offset): ρ g V × the submerged fraction of `height`, with drag in the water.
struct Buoyancy {
    float volume = 1.0f;              // m³ of displaced water when fully submerged
    float height = 1.0f;              // m: how tall the body is (for the submerged fraction)
    Vec3 offset;                      // the point the force acts on, from the Transform's position (world axes)
    float drag = 200.0f;              // kg/s: slows the body in the water
};

inline constexpr const char* kWaterSurfaceName = "MultiEngine.WaterSurface";
inline constexpr const char* kBuoyancyName = "MultiEngine.Buoyancy";

ME_EXPORT void registerWaterComponents(ComponentRegistry& registry);

}  // namespace me
