#include "me/vegetation/Scatter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <unordered_map>

#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/vegetation/VegetationMap.h"
#include "me/vegetation/VegetationSet.h"

namespace me {
namespace {

// The random numbers of one place (splitmix64).
class Random {
public:
    Random(uint32_t plant, uint32_t seed, int32_t x, int32_t z) {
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

float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 1 from lo to hi, less over `falloff` on both sides of a bound (as the terrain material's rules).
float band(float x, float lo, float hi, float falloff) {
    const float f = std::max(falloff, 1e-4f);
    return smooth(lo - f, lo + f, x) * (1.0f - smooth(hi - f, hi + f, x));
}

uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t out = 0;
    for (int i = 0; i < 32; i += 8) {
        const float x = static_cast<float>((a >> i) & 255), y = static_cast<float>((b >> i) & 255);
        out |= static_cast<uint32_t>(std::lround(x + (y - x) * t)) << i;
    }
    return out;
}

class Scatterer {
public:
    explicit Scatterer(const ScatterInput& in) : in_(in), size_(in.terrain->size()), layers_(in.set->plants.size()) {
        // the layers a plant wants, by their place in the terrain's material
        for (size_t p = 0; p < layers_.size(); ++p) {
            layers_[p].fill(0.0f);
            for (const Plant::LayerAmount& wanted : in.set->plants[p].layers)
                for (size_t l = 0; in.material && l < in.material->layers.size() && l < TerrainData::kMaxLayers; ++l)
                    if (in.material->layers[l].name == wanted.layer) layers_[p][l] = std::max(layers_[p][l], wanted.amount);
        }
    }

    // The square a place in the terrain is in (0 = where the world's origin is).
    int32_t square(float local, float origin, float spacing) const {
        return static_cast<int32_t>(std::floor((static_cast<double>(origin) + static_cast<double>(local)) / static_cast<double>(spacing)));
    }

    // The plant of one place, as its rules and the painting say (what stands next to it is not looked at).
    bool place(uint32_t plant, int32_t x, int32_t z, const ScatterRect* only, PlantInstance& out) const {
        const Plant& p = in_.set->plants[plant];
        Random random(p.id, in_.seed, x, z);
        const float chance = random.unit(), jx = random.unit(), jz = random.unit();
        const double spacing = p.spacing;
        const double wx = (x + 0.5 + (static_cast<double>(jx) - 0.5) * static_cast<double>(p.jitter)) * spacing;
        const double wz = (z + 0.5 + (static_cast<double>(jz) - 0.5) * static_cast<double>(p.jitter)) * spacing;
        const float lx = static_cast<float>(wx - static_cast<double>(in_.origin.x)), lz = static_cast<float>(wz - static_cast<double>(in_.origin.z));
        if (only && !(lx >= only->x0 && lx < only->x1 && lz >= only->z0 && lz < only->z1)) return false;
        if (!(lx >= 0.0f && lx < size_ && lz >= 0.0f && lz < size_)) return false;

        // from what is cheap to know to what is not
        const float painted = in_.map ? in_.map->value(p.id, lx / size_, lz / size_) : 0.0f;
        const float most = std::max(painted, 0.0f);  // taken whatever the rules say
        const float rules = 1.0f - std::abs(painted);
        float grows = p.amount * in_.amount;
        auto taken = [&] { return chance < most + rules * grows; };
        if (!taken()) return false;
        const TerrainData& t = *in_.terrain;
        const float height = t.height(lx, lz);
        grows *= band(height, p.heightMin, p.heightMax, p.heightFalloff);
        if (!taken()) return false;
        if (p.patchAmount > 0.0f) {
            const float n = terrainNoise(static_cast<float>(wx) / p.patchScale, static_cast<float>(wz) / p.patchScale, p.id ^ in_.seed);
            grows *= 1.0f - p.patchAmount * (1.0f - smooth(p.patchThreshold - 0.08f, p.patchThreshold + 0.08f, n));
            if (!taken()) return false;
        }
        const Vec3 normal = t.normal(lx, lz);
        const float slope = std::acos(std::clamp(normal.y, -1.0f, 1.0f)) * (180.0f / 3.14159265f);
        grows *= p.slopeMin <= 0.0f ? 1.0f - smooth(p.slopeMax - std::max(p.slopeFalloff, 1e-4f), p.slopeMax + std::max(p.slopeFalloff, 1e-4f), slope)
                                    : band(slope, p.slopeMin, p.slopeMax, p.slopeFalloff);
        if (!taken()) return false;
        if (!p.layers.empty() && in_.material) {
            float onPaint[TerrainData::kMaxLayers] = {}, weights[TerrainData::kMaxLayers] = {};
            t.paintWeights(lx, lz, onPaint);
            in_.material->layerWeights(height, normal, t.curvature(lx, lz), static_cast<float>(wx), static_cast<float>(wz), onPaint, weights);
            float wanted = 0.0f;
            for (uint32_t l = 0; l < TerrainData::kMaxLayers; ++l) wanted += weights[l] * layers_[plant][l];
            grows *= std::min(wanted, 1.0f);
            if (!taken()) return false;
        }
        if (t.hole(lx, lz)) return false;

        out.x = x;
        out.z = z;
        out.order = random.unit();
        out.scale = p.scaleMin + (p.scaleMax - p.scaleMin) * random.unit();
        out.position = {lx, height - p.sink * out.scale, lz};
        constexpr float kTurn = 6.28318531f;
        const float yaw = random.unit() * kTurn, lean = random.unit() * p.tilt * (3.14159265f / 180.0f), leanTo = random.unit() * kTurn;
        out.color = p.colorA == p.colorB ? p.colorA : mix(p.colorA, p.colorB, random.unit());
        out.rotation = quatFromYawPitchRoll(yaw);
        if (lean != 0.0f) out.rotation = axisAngle({std::cos(leanTo), 0.0f, std::sin(leanTo)}, lean) * out.rotation;
        if (p.align > 0.0f) {
            const Vec3 axis{normal.z, 0.0f, -normal.x};  // up x normal
            const float sine = std::sqrt(axis.x * axis.x + axis.z * axis.z);
            if (sine > 1e-5f) out.rotation = axisAngle(axis * (1.0f / sine), std::atan2(sine, normal.y) * p.align) * out.rotation;
        }
        return true;
    }

    // Something above it in the list stands here.
    bool crowded(uint32_t plant, const Vec3& at) {
        for (uint32_t other = 0; other < plant; ++other) {
            const Plant& p = in_.set->plants[other];
            if (!p.enabled || !(p.radius > 0.0f)) continue;
            const float reach = p.radius * p.scaleMax;
            const int32_t x0 = square(at.x - reach, in_.origin.x, p.spacing), x1 = square(at.x + reach, in_.origin.x, p.spacing);
            const int32_t z0 = square(at.z - reach, in_.origin.z, p.spacing), z1 = square(at.z + reach, in_.origin.z, p.spacing);
            for (int32_t z = z0; z <= z1; ++z)
                for (int32_t x = x0; x <= x1; ++x) {
                    const Taken& t = known(other, x, z);
                    if (!(t.radius > 0.0f)) continue;
                    const float dx = t.x - at.x, dz = t.z - at.z;
                    if (dx * dx + dz * dz < t.radius * t.radius) return true;
                }
        }
        return false;
    }

private:
    struct Taken {
        float x = 0, z = 0, radius = 0;  // radius 0: nothing there
    };
    struct Place {
        uint32_t plant;
        int32_t x, z;
        bool operator==(const Place&) const = default;
    };
    struct PlaceHash {
        size_t operator()(const Place& p) const {
            uint64_t h = (uint64_t{static_cast<uint32_t>(p.x)} << 32 | static_cast<uint32_t>(p.z)) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
            return static_cast<size_t>((h + p.plant) * 0xBF58476D1CE4E5B9ull >> 16);
        }
    };
    const Taken& known(uint32_t plant, int32_t x, int32_t z) {
        const auto [it, added] = taken_.try_emplace(Place{plant, x, z});
        if (PlantInstance i; added && place(plant, x, z, nullptr, i)) it->second = {i.position.x, i.position.z, in_.set->plants[plant].radius * i.scale};
        return it->second;
    }

    const ScatterInput& in_;
    float size_;
    std::vector<std::array<float, TerrainData::kMaxLayers>> layers_;
    std::unordered_map<Place, Taken, PlaceHash> taken_;
};

}  // namespace

void scatterPlants(const ScatterInput& in, uint32_t plant, const ScatterRect& rect, std::vector<PlantInstance>& out) {
    if (!in.terrain || !in.terrain->valid() || !in.set || plant >= in.set->plants.size() || !in.set->plants[plant].enabled) return;
    const float spacing = in.set->plants[plant].spacing;
    Scatterer s(in);
    const size_t first = out.size();
    const int32_t x0 = s.square(rect.x0, in.origin.x, spacing), x1 = s.square(rect.x1, in.origin.x, spacing);
    const int32_t z0 = s.square(rect.z0, in.origin.z, spacing), z1 = s.square(rect.z1, in.origin.z, spacing);
    for (int32_t z = z0; z <= z1; ++z)
        for (int32_t x = x0; x <= x1; ++x)
            if (PlantInstance i; s.place(plant, x, z, &rect, i) && !s.crowded(plant, i.position)) out.push_back(i);
    std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [](const PlantInstance& a, const PlantInstance& b) {
        return a.order != b.order ? a.order < b.order : a.z != b.z ? a.z < b.z : a.x < b.x;
    });
}

}  // namespace me
