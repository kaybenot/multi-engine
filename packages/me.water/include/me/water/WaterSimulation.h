#pragma once
// Deterministic FFT waves (Tessendorf): a wind-driven Phillips spectrum in three bands (patches of
// decreasing size, each 64 x 64), its initial amplitudes generated from a seed, evolved with the
// deep-water dispersion and transformed into heights and horizontal (choppy) displacements. The
// renderer evolves the same amplitudes on the GPU; the CPU evaluates them for queries (server
// buoyancy, C# Water.SampleHeight): both see the same waves.
#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/water/WaterComponents.h"

namespace me {

struct WaterSpectrum {
    uint32_t type = 0;
    float windSpeed = 8.0f;
    float windDirection = 30.0f;  // degrees
    uint32_t seed = 1;
    bool operator==(const WaterSpectrum&) const = default;
    static WaterSpectrum of(const WaterSurface& s) { return {s.type, s.windSpeed, s.windDirection, s.seed}; }
};

class ME_EXPORT WaterSimulation {
public:
    static constexpr uint32_t kSize = 64;   // per band
    static constexpr uint32_t kBands = 3;
    static constexpr float kGravity = 9.81f;

    explicit WaterSimulation(const WaterSpectrum& spectrum);
    const WaterSpectrum& spectrum() const { return spectrum_; }
    // Meters covered by a band's patch (the waves repeat after this).
    float patchSize(uint32_t band) const { return patch_[band]; }
    // Initial amplitudes h0(k) of a band, row-major (kz, kx), wave number index n -> k = 2π (n - N/2) / L.
    const std::vector<std::complex<float>>& amplitudes(uint32_t band) const { return h0_[band]; }
    // Angular frequency ω(k) = sqrt(g |k|) of every texel of a band (same layout): the phase at a
    // time is ω t.
    const std::vector<double>& frequencies(uint32_t band) const { return omega_[band]; }
    // No wave of this spectrum is ever higher than this above (or lower below) the rest level
    // (meters, amplitude 1): the sum of the amplitudes. Loose, but free: what is above it needs
    // no height query.
    float heightBound() const { return heightBound_; }

    // Displacement (x, y, z) of the surface point that started at (x, z), at a time (seconds):
    // the sum of the bands, choppiness and amplitude applied.
    Vec3 displacement(float x, float z, double time, float choppiness, float amplitude);
    // Height of the water above its rest level at world (x, z) (the inverse of the horizontal
    // displacement is found iteratively).
    float height(float x, float z, double time, float choppiness, float amplitude);
    // The same with the surface normal.
    float height(float x, float z, double time, float choppiness, float amplitude, Vec3& normal);
    // Statistics for tests: significant wave height (4 x standard deviation of the height).
    float significantHeight(double time, float amplitude);

    // One shared simulation per spectrum (created on first use, kept).
    static std::shared_ptr<WaterSimulation> get(const WaterSpectrum& spectrum);

private:
    // The waves of a band at one time. A few times are kept: the server's buoyancy, the clients'
    // render times and the C# queries ask for different ones in the same frame.
    static constexpr uint32_t kTimes = 4;
    struct Field {
        double time = -1.0;
        uint64_t used = 0;
        std::vector<Vec3> texels;  // (dx, h, dz) per texel, N x N
    };
    // What evolves a texel, worked out once: h(k, t) = h0(k) e^{iωt} + conj(h0(-k)) e^{-iωt}.
    struct Mode {
        float aRe, aIm;  // h0(k)
        float bRe, bIm;  // conj(h0(-k))
        float kx, kz;    // k / |k| (0 at k = 0)
    };
    const std::vector<Vec3>& evaluate(uint32_t band, double time);
    Vec3 sampleBand(const std::vector<Vec3>& field, uint32_t band, float x, float z) const;

    WaterSpectrum spectrum_;
    float patch_[kBands] = {};
    float heightBound_ = 0.0f;
    std::vector<std::complex<float>> h0_[kBands];
    std::vector<double> omega_[kBands];
    std::vector<Mode> modes_[kBands];
    Field fields_[kBands][kTimes];
    uint64_t useCount_ = 0;
    std::vector<float> scratch_;  // the two packed transforms (h + i dx, dz), complex interleaved
    std::mutex mutex_;
};

// Where a point is relative to the water of a world (server or client: the same answer).
struct WaterSample {
    bool found = false;      // a water surface covers this point (in xz)
    float height = 0.0f;     // world y of the water surface there
    Vec3 normal{0, 1, 0};
    Vec3 current;            // m/s
    float depth = 0.0f;      // how far the point is below the surface (negative: above)
    uint32_t entity = 0;
};
// The water at a world position: lakes and rivers that contain it first, then the ocean.
ME_EXPORT WaterSample sampleWater(const World& world, const WorldPosition& position, double time);
// Lake / river: how much of the waves' amplitude is left at local (x, z) (fades near the edges).
ME_EXPORT float waterEdgeFade(const WaterSurface& s, float localX, float localZ);

}  // namespace me
