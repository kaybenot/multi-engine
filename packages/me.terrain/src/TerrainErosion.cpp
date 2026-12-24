#include "me/terrain/TerrainErosion.h"

#include <algorithm>
#include <cmath>

#include "me/core/PortableMath.h"

namespace me {
namespace {

constexpr float kPi = 3.14159265358979f;

// Where a drop is between four samples: worked out once for all that is read and written there.
struct Place {
    size_t i, w;
    float tx, tz;
    Place(const ErosionGrid& g, float x, float z) {
        const int ix = std::clamp(static_cast<int>(x), 0, g.width - 2), iz = std::clamp(static_cast<int>(z), 0, g.height - 2);
        tx = x - static_cast<float>(ix);
        tz = z - static_cast<float>(iz);
        w = static_cast<size_t>(g.width);
        i = static_cast<size_t>(iz) * w + static_cast<size_t>(ix);
    }
    // Spreads `amount` over the four samples (bilinear weights).
    void add(float* h, float amount) const {
        h[i] += amount * (1 - tx) * (1 - tz);
        h[i + 1] += amount * tx * (1 - tz);
        h[i + w] += amount * (1 - tx) * tz;
        h[i + w + 1] += amount * tx * tz;
    }
};

// bilinear height (samples) and its gradient (meters per sample)
void heightGradient(const float* h, const Place& p, float& height, float& gx, float& gz) {
    const float tx = p.tx, tz = p.tz;
    const float a = h[p.i], b = h[p.i + 1], c = h[p.i + p.w], d = h[p.i + p.w + 1];
    gx = (b - a) * (1.0f - tz) + (d - c) * tz;
    gz = (c - a) * (1.0f - tx) + (d - b) * tx;
    height = a * (1 - tx) * (1 - tz) + b * tx * (1 - tz) + c * (1 - tx) * tz + d * tx * tz;
}

}  // namespace

void erodeHydraulic(const ErosionGrid& g, const TerrainRect& bounds, const std::vector<ErosionDrop>& drops, const HydraulicSettings& s,
                    HydraulicMaps* maps, const TerrainRect* core) {
    const TerrainRect b = bounds.clamped(g.width, g.height);
    if (b.width() < 2 || b.height() < 2 || g.width < 2 || g.height < 2) return;
    const float cell = g.cell;
    const float lo = static_cast<float>(b.x0), hiX = static_cast<float>(b.x1 - 1);
    const float loZ = static_cast<float>(b.z0), hiZ = static_cast<float>(b.z1 - 1);
    for (const ErosionDrop& drop : drops) {
        float x = drop.x, z = drop.z;
        if (x < lo || x > hiX || z < loZ || z > hiZ || drop.weight <= 0.0f) continue;
        float dx = 0, dz = 0, speed = 1.0f, water = 1.0f, sediment = 0.0f;
        for (int life = 0; life < s.lifetime; ++life) {
            if (core) {  // steps are one sample long
                const float away = std::max({static_cast<float>(core->x0) - x, x - static_cast<float>(core->x1), static_cast<float>(core->z0) - z, z - static_cast<float>(core->z1)});
                if (away > static_cast<float>(s.lifetime - life)) break;
            }
            const Place at(g, x, z);
            float height, gx, gz;
            heightGradient(g.heights, at, height, gx, gz);
            dx = dx * s.inertia - gx * (1.0f - s.inertia);
            dz = dz * s.inertia - gz * (1.0f - s.inertia);
            const float len = std::sqrt(dx * dx + dz * dz);
            if (len < 1e-6f) break;
            dx /= len;
            dz /= len;
            const float nx = x + dx, nz = z + dz;
            if (nx < lo || nx > hiX || nz < loZ || nz > hiZ) break;
            float newHeight, ngx, ngz;
            heightGradient(g.heights, Place(g, nx, nz), newHeight, ngx, ngz);
            const float dh = newHeight - height;  // meters
            const float capacity = std::max(-dh / cell * speed * water * s.capacity, s.minCapacity) * cell * 0.25f;
            if (sediment > capacity || dh > 0.0f) {
                const float deposit = dh > 0.0f ? std::min(dh, sediment) : (sediment - capacity) * s.depositRate;
                sediment -= deposit;
                at.add(g.heights, deposit);
                if (maps && maps->deposition) at.add(maps->deposition, deposit);
            } else {
                const float erode = std::min((capacity - sediment) * s.erodeRate, -dh) * drop.weight;
                at.add(g.heights, -erode);
                sediment += erode;
            }
            if (maps && maps->flow) at.add(maps->flow, 1.0f);
            if (maps && maps->wetness) at.add(maps->wetness, water);
            speed = std::sqrt(std::max(0.0f, speed * speed - dh / cell * s.gravity));
            water *= 1.0f - s.evaporate;
            x = nx;
            z = nz;
        }
    }
}

void erodeThermal(const ErosionGrid& g, const TerrainRect& rect, float talusDegrees, int iterations, const std::function<float(int, int)>& amount,
                  float* debris) {
    // samples with all four neighbors inside the grid
    const TerrainRect r{std::max(rect.x0, 1), std::max(rect.z0, 1), std::min(rect.x1, g.width - 1), std::min(rect.z1, g.height - 1)};
    if (r.empty()) return;
    const float limit = portable::tan(std::clamp(talusDegrees, 5.0f, 85.0f) * kPi / 180.0f) * g.cell;
    const size_t w = static_cast<size_t>(g.width);
    // the rectangle and one sample around it: what the next pass reads
    const TerrainRect read = r.expanded(1);
    const int rw = read.width(), rh = read.height();
    std::vector<float> before(static_cast<size_t>(rw) * static_cast<size_t>(rh));
    std::vector<float> rate(before.size(), 0.25f);
    if (amount)
        for (int z = read.z0; z < read.z1; ++z)
            for (int x = read.x0; x < read.x1; ++x) rate[static_cast<size_t>(z - read.z0) * static_cast<size_t>(rw) + static_cast<size_t>(x - read.x0)] = amount(x, z);
    const int dxs[4] = {1, -1, 0, 0}, dzs[4] = {0, 0, 1, -1};
    for (int it = 0; it < iterations; ++it) {
        for (int z = read.z0; z < read.z1; ++z)
            std::copy(g.heights + static_cast<size_t>(z) * w + static_cast<size_t>(read.x0), g.heights + static_cast<size_t>(z) * w + static_cast<size_t>(read.x1),
                      before.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(z - read.z0) * static_cast<size_t>(rw)));
        auto at = [&](int x, int z) { return static_cast<size_t>(z - read.z0) * static_cast<size_t>(rw) + static_cast<size_t>(x - read.x0); };
        // what leaves a sample towards a neighbor (both read from the previous pass)
        auto give = [&](int x, int z, int nx, int nz) {
            const float diff = before[at(x, z)] - before[at(nx, nz)];
            return diff > limit ? (diff - limit) * rate[at(x, z)] : 0.0f;
        };
        auto inside = [&](int x, int z) { return x >= r.x0 && x < r.x1 && z >= r.z0 && z < r.z1; };
        for (int z = r.z0; z < r.z1; ++z)
            for (int x = r.x0; x < r.x1; ++x) {
                float change = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    const int nx = x + dxs[k], nz = z + dzs[k];
                    if (!inside(nx, nz)) continue;  // nothing crosses the rectangle's edge (no material is lost)
                    change += give(nx, nz, x, z) - give(x, z, nx, nz);
                }
                g.heights[static_cast<size_t>(z) * w + static_cast<size_t>(x)] = before[at(x, z)] + change;
                if (debris && change > 0.0f) debris[static_cast<size_t>(z) * w + static_cast<size_t>(x)] += change;
            }
    }
}

}  // namespace me
