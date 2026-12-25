#pragma once
// What scattering on terrains (Scatter.cpp) and on a game's own ground (PlacedPlants.cpp) share: the random numbers of a
// place and how a plant varies.
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "me/vegetation/VegetationStore.h"

namespace me {

// The random numbers of one place (splitmix64).
class PlantRandom {
public:
    PlantRandom(uint32_t plant, uint32_t seed, int32_t x, int32_t z) {
        state_ = uint64_t{plant} << 32 | seed;
        state_ = next() ^ (uint64_t{static_cast<uint32_t>(x)} << 32 | static_cast<uint32_t>(z));
    }
    float unit() { return static_cast<float>(next() >> 40) * (1.0f / 16777216.0f); }  // [0, 1)

private:
    uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ull;
        uint64_t v = state_;
        v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
        v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
        return v ^ (v >> 31);
    }
    uint64_t state_;
};

inline float smoothBetween(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 1 from lo to hi, less over `falloff` on both sides of a bound (as the terrain material's rules).
inline float band(float x, float lo, float hi, float falloff) {
    const float f = std::max(falloff, 1e-4f);
    return smoothBetween(lo - f, lo + f, x) * (1.0f - smoothBetween(hi - f, hi + f, x));
}

// How much of a plant grows on a slope (0..1).
inline float onSlope(const Plant& p, const Vec3& normal) {
    const float slope = std::acos(std::clamp(normal.y, -1.0f, 1.0f)) * (180.0f / 3.14159265f);
    const float falloff = std::max(p.slopeFalloff, 1e-4f);
    return p.slopeMin <= 0.0f ? 1.0f - smoothBetween(p.slopeMax - falloff, p.slopeMax + falloff, slope) : band(slope, p.slopeMin, p.slopeMax, p.slopeFalloff);
}

// Order, size, turn, lean and tint of a plant that stands at (x, height, z).
void varyPlant(const Plant& p, PlantRandom& random, float x, float height, float z, const Vec3& normal, PlantInstance& out);
void sortByOrder(std::vector<PlantInstance>::iterator first, std::vector<PlantInstance>::iterator last);
// Fills in what a cell says about its plants, and its serial.
void finishCell(PlantCell& cell);

}  // namespace me
