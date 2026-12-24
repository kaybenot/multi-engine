#include "me/water/WaterSimulation.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "me/world/Builtins.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/World.h"

namespace me {
namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr float kPhillips = 1.4e-3f;  // calibrated: Hs ~ 0.21 U^2 / g (Pierson-Moskowitz) for the ocean

// PCG32: the same numbers on every platform.
struct Pcg {
    uint64_t state;
    explicit Pcg(uint64_t seed) : state(seed * 6364136223846793005ull + 1442695040888963407ull) { next(); }
    uint32_t next() {
        const uint64_t old = state;
        state = old * 6364136223846793005ull + 1442695040888963407ull;
        const uint32_t xorshifted = static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u);
        const uint32_t rot = static_cast<uint32_t>(old >> 59u);
        return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
    }
    double uniform() { return (next() + 0.5) / 4294967296.0; }
    // two independent standard normal numbers (Box-Muller)
    std::pair<double, double> gaussian() {
        const double u1 = uniform(), u2 = uniform();
        const double r = std::sqrt(-2.0 * std::log(u1));
        return {r * std::cos(kTwoPi * u2), r * std::sin(kTwoPi * u2)};
    }
};

// The tables of the N-point transform: e^{+i 2π j / N} (j < N / 2) and the bit-reversed order.
struct FftTables {
    float twiddle[WaterSimulation::kSize];  // cos, sin interleaved
    uint32_t reversed[WaterSimulation::kSize];
    FftTables() {
        const uint32_t n = WaterSimulation::kSize;
        for (uint32_t j = 0; j < n / 2; ++j) {
            twiddle[2 * j] = static_cast<float>(std::cos(kTwoPi * j / n));
            twiddle[2 * j + 1] = static_cast<float>(std::sin(kTwoPi * j / n));
        }
        for (uint32_t i = 0, j = 0; i < n; ++i) {
            reversed[i] = j;
            uint32_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
        }
    }
};
const FftTables& fftTables() {
    static const FftTables tables;
    return tables;
}

// In-place radix-2 inverse FFT (unnormalized: sum F e^{+i...}) of N complex numbers stored as
// interleaved floats, `stride` complex numbers apart. Plain floats and tables: this runs for every
// band every frame the waves are queried, Debug builds included.
void ifft(float* a, uint32_t stride) {
    const uint32_t n = WaterSimulation::kSize;
    const FftTables& t = fftTables();
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t j = t.reversed[i];
        if (i < j) {
            float* p = a + size_t{i} * stride * 2;
            float* q = a + size_t{j} * stride * 2;
            std::swap(p[0], q[0]);
            std::swap(p[1], q[1]);
        }
    }
    for (uint32_t len = 2; len <= n; len <<= 1) {
        const uint32_t half = len / 2, step = n / len;
        for (uint32_t i = 0; i < n; i += len)
            for (uint32_t j = 0; j < half; ++j) {
                const float wr = t.twiddle[2 * j * step], wi = t.twiddle[2 * j * step + 1];
                float* u = a + size_t{i + j} * stride * 2;
                float* v = a + size_t{i + j + half} * stride * 2;
                const float vr = v[0] * wr - v[1] * wi, vi = v[0] * wi + v[1] * wr;
                v[0] = u[0] - vr;
                v[1] = u[1] - vi;
                u[0] += vr;
                u[1] += vi;
            }
    }
}

}  // namespace

WaterSimulation::WaterSimulation(const WaterSpectrum& spectrum) : spectrum_(spectrum) {
    const bool ocean = spectrum.type == static_cast<uint32_t>(WaterType::Ocean);
    // lakes and rivers: short fetch, smaller waves
    const float wind = std::max(spectrum.windSpeed * (ocean ? 1.0f : 0.5f), 0.1f);
    const float peak = static_cast<float>(kTwoPi) * wind * wind / kGravity;  // wavelength at the spectrum's peak (~)
    patch_[0] = ocean ? std::clamp(peak * 3.0f, 128.0f, 1024.0f) : std::clamp(peak * 3.0f, 24.0f, 128.0f);
    patch_[1] = patch_[0] / 5.33f;
    patch_[2] = patch_[0] / 28.4f;
    const float L = wind * wind / kGravity;  // the largest wave from this wind
    const float small = L / 1000.0f;         // waves much shorter than this are damped
    const float angle = spectrum.windDirection * static_cast<float>(kTwoPi) / 360.0f;
    const float wx = std::cos(angle), wz = std::sin(angle);
    const uint32_t N = kSize;
    for (uint32_t b = 0; b < kBands; ++b) {
        const float dk = static_cast<float>(kTwoPi) / patch_[b];
        // each band keeps its own range of wave numbers (no wave twice)
        const float lo = b == 0 ? 0.0f : 4.0f * static_cast<float>(kTwoPi) / patch_[b];
        const float hi = b + 1 < kBands ? 4.0f * static_cast<float>(kTwoPi) / patch_[b + 1] : 1e9f;
        std::vector<std::complex<float>>& h0 = h0_[b];
        h0.assign(size_t{N} * N, {0.0f, 0.0f});
        Pcg rng((uint64_t{spectrum.seed} << 8) ^ (b * 0x9E3779B9ull) ^ 0x5851F42D4C957F2Dull);
        for (uint32_t m = 0; m < N; ++m)
            for (uint32_t n = 0; n < N; ++n) {
                const auto [g1, g2] = rng.gaussian();  // drawn for every texel: the same sequence whatever is kept
                if (n == 0 || m == 0) continue;        // the Nyquist row / column (no -k partner)
                const float kx = dk * (static_cast<float>(n) - N / 2.0f), kz = dk * (static_cast<float>(m) - N / 2.0f);
                const float k = std::sqrt(kx * kx + kz * kz);
                if (k < 1e-6f || k < lo || k >= hi) continue;
                const float cosine = (kx * wx + kz * wz) / k;
                float directional = cosine * cosine;
                if (cosine < 0.0f) directional *= 0.1f;  // little against the wind
                const float kL = k * L;
                const float phillips = kPhillips * std::exp(-1.0f / (kL * kL)) / (k * k * k * k) * directional * std::exp(-k * k * small * small);
                const float a = std::sqrt(phillips * dk * dk * 0.5f);
                h0[size_t{m} * N + n] = {static_cast<float>(g1) * a, static_cast<float>(g2) * a};
            }
    }
    // what evolves each texel, once (evaluate() runs every frame the waves are queried)
    double bound = 0.0;
    for (uint32_t b = 0; b < kBands; ++b) {
        const double dk = kTwoPi / patch_[b];
        const std::vector<std::complex<float>>& h0 = h0_[b];
        omega_[b].assign(size_t{N} * N, 0.0);
        modes_[b].assign(size_t{N} * N, Mode{});
        for (uint32_t m = 0; m < N; ++m)
            for (uint32_t n = 0; n < N; ++n) {
                const size_t i = size_t{m} * N + n;
                const double kx = dk * (static_cast<double>(n) - N / 2.0), kz = dk * (static_cast<double>(m) - N / 2.0);
                const double k = std::sqrt(kx * kx + kz * kz);
                omega_[b][i] = std::sqrt(static_cast<double>(kGravity) * k);
                if (k < 1e-9) continue;  // no wave (h stays 0)
                const std::complex<float> a = h0[i], minus = h0[size_t{(N - m) % N} * N + (N - n) % N];  // h0(-k)
                Mode& mode = modes_[b][i];
                mode = {a.real(), a.imag(), minus.real(), -minus.imag(), static_cast<float>(kx / k), static_cast<float>(kz / k)};
                bound += std::abs(a) + std::abs(minus);
            }
    }
    heightBound_ = static_cast<float>(bound);
}

const std::vector<Vec3>& WaterSimulation::evaluate(uint32_t b, double time) {
    // kept from a moment ago (the same frame: several queries; other hosts: other times)?
    Field* slot = &fields_[b][0];
    for (Field& f : fields_[b]) {
        if (f.time == time && !f.texels.empty()) {
            f.used = ++useCount_;
            return f.texels;
        }
        if (f.used < slot->used) slot = &f;
    }
    const uint32_t N = kSize;
    // Two transforms instead of three: h and Dx = -i k_x / |k| h are both the spectra of real
    // fields, so one transform of h + i Dx = (1 + k_x / |k|) h gives h (real part) and Dx
    // (imaginary part); Dz = -i k_z / |k| h has its own.
    scratch_.resize(size_t{N} * N * 4);
    float* hx = scratch_.data();
    float* dz = hx + size_t{N} * N * 2;
    const std::vector<Mode>& modes = modes_[b];
    const std::vector<double>& omega = omega_[b];
    for (size_t i = 0; i < size_t{N} * N; ++i) {
        const Mode& md = modes[i];
        const double phase = omega[i] * time;
        const float c = static_cast<float>(std::cos(phase)), s = static_cast<float>(std::sin(phase));
        // h = h0(k) e^{iωt} + conj(h0(-k)) e^{-iωt}
        const float hr = md.aRe * c - md.aIm * s + md.bRe * c + md.bIm * s;
        const float hi = md.aRe * s + md.aIm * c - md.bRe * s + md.bIm * c;
        hx[2 * i] = (1.0f + md.kx) * hr;
        hx[2 * i + 1] = (1.0f + md.kx) * hi;
        dz[2 * i] = md.kz * hi;  // -i kz h
        dz[2 * i + 1] = -md.kz * hr;
    }
    for (float* f : {hx, dz}) {
        for (uint32_t m = 0; m < N; ++m) ifft(f + size_t{m} * N * 2, 1);
        for (uint32_t n = 0; n < N; ++n) ifft(f + size_t{n} * 2, N);
    }
    slot->texels.resize(size_t{N} * N);
    for (uint32_t m = 0; m < N; ++m)
        for (uint32_t n = 0; n < N; ++n) {
            const size_t i = size_t{m} * N + n;
            const float sign = ((m + n) & 1) ? -1.0f : 1.0f;  // the grid's k starts at -N/2
            slot->texels[i] = {hx[2 * i + 1] * sign, hx[2 * i] * sign, dz[2 * i] * sign};
        }
    slot->time = time;
    slot->used = ++useCount_;
    return slot->texels;
}

Vec3 WaterSimulation::sampleBand(const std::vector<Vec3>& f, uint32_t b, float x, float z) const {
    const uint32_t N = kSize;
    const float u = x / patch_[b] * N, v = z / patch_[b] * N;
    const float fu = std::floor(u), fv = std::floor(v);
    const float tu = u - fu, tv = v - fv;
    auto wrap = [N](float c) { return static_cast<uint32_t>(((static_cast<int64_t>(c) % N) + N) % N); };
    const uint32_t x0 = wrap(fu), x1 = (x0 + 1) % N, z0 = wrap(fv), z1 = (z0 + 1) % N;
    const Vec3 a = f[size_t{z0} * N + x0] * (1.0f - tu) + f[size_t{z0} * N + x1] * tu;
    const Vec3 c = f[size_t{z1} * N + x0] * (1.0f - tu) + f[size_t{z1} * N + x1] * tu;
    return a * (1.0f - tv) + c * tv;
}

Vec3 WaterSimulation::displacement(float x, float z, double time, float choppiness, float amplitude) {
    std::lock_guard lock(mutex_);
    Vec3 d;
    for (uint32_t b = 0; b < kBands; ++b) d = d + sampleBand(evaluate(b, time), b, x, z);
    return {d.x * choppiness * amplitude, d.y * amplitude, d.z * choppiness * amplitude};
}

float WaterSimulation::height(float x, float z, double time, float choppiness, float amplitude) {
    // find the point whose horizontal displacement brings it to (x, z)
    float px = x, pz = z;
    Vec3 d;
    for (int i = 0; i < 4; ++i) {
        d = displacement(px, pz, time, choppiness, amplitude);
        px = x - d.x;
        pz = z - d.z;
    }
    return displacement(px, pz, time, choppiness, amplitude).y;
}

float WaterSimulation::height(float x, float z, double time, float choppiness, float amplitude, Vec3& normal) {
    const float e = 0.25f;
    const float h = height(x, z, time, choppiness, amplitude);
    const float hx = height(x + e, z, time, choppiness, amplitude), hz = height(x, z + e, time, choppiness, amplitude);
    normal = normalize(Vec3{-(hx - h) / e, 1.0f, -(hz - h) / e});
    return h;
}

float WaterSimulation::significantHeight(double time, float amplitude) {
    std::lock_guard lock(mutex_);
    double variance = 0.0;
    for (uint32_t b = 0; b < kBands; ++b) {
        const std::vector<Vec3>& field = evaluate(b, time);
        double sum = 0.0, sum2 = 0.0;
        for (const Vec3& v : field) {
            sum += v.y;
            sum2 += double{v.y} * v.y;
        }
        const double n = static_cast<double>(field.size());
        variance += sum2 / n - (sum / n) * (sum / n);
    }
    return 4.0f * static_cast<float>(std::sqrt(std::max(variance, 0.0))) * amplitude;
}

std::shared_ptr<WaterSimulation> WaterSimulation::get(const WaterSpectrum& spectrum) {
    static std::mutex mutex;
    static std::vector<std::shared_ptr<WaterSimulation>> cache;
    std::lock_guard lock(mutex);
    for (const auto& s : cache)
        if (s->spectrum() == spectrum) return s;
    if (cache.size() > 32) cache.erase(cache.begin());
    cache.push_back(std::make_shared<WaterSimulation>(spectrum));
    return cache.back();
}

float waterEdgeFade(const WaterSurface& s, float localX, float localZ) {
    if (s.type == static_cast<uint32_t>(WaterType::Ocean)) return 1.0f;
    const float inside = std::min(std::abs(s.size.x) * 0.5f - std::abs(localX), std::abs(s.size.z) * 0.5f - std::abs(localZ));
    return std::clamp(inside / 3.0f, 0.0f, 1.0f);
}

WaterSample sampleWater(const World& world, const WorldPosition& p, double time) {
    WaterSample out;
    struct Components {  // asked for every floating body every tick: resolved once per registry
        Components() = default;
        explicit Components(const ComponentRegistry& r) : surface(r, kWaterSurfaceName), transform(r, kTransformName) {}
        ComponentHandle<WaterSurface> surface;
        ComponentHandle<Transform> transform;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    const ComponentId waterId = components.surface.id, transformId = components.transform.id;
    if (waterId == kInvalidComponent || transformId == kInvalidComponent) return out;
    const WaterSurface* chosen = nullptr;
    const Transform* chosenT = nullptr;
    EntityId chosenE = kInvalidEntity;
    float lx = 0, lz = 0;
    Vec3 right, back;
    for (EntityId e : world.entitiesWith(waterId)) {
        const auto* s = static_cast<const WaterSurface*>(world.get(waterId, e));
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!s || !t) continue;
        const float yaw = yawOf(t->rotation);
        const Vec3 r{std::cos(yaw), 0.0f, -std::sin(yaw)}, z{std::sin(yaw), 0.0f, std::cos(yaw)};
        const Vec3 d = p - t->position;
        const float x = d.x * r.x + d.z * r.z, zz = d.x * z.x + d.z * z.z;
        if (s->type == static_cast<uint32_t>(WaterType::Ocean)) {
            if (!chosen) chosen = s, chosenT = t, chosenE = e, lx = p.x, lz = p.z, right = r, back = z;
            continue;
        }
        if (std::abs(x) > std::abs(s->size.x) * 0.5f || std::abs(zz) > std::abs(s->size.z) * 0.5f) continue;
        if (chosen && chosen->type != static_cast<uint32_t>(WaterType::Ocean)) continue;  // the first lake / river wins
        chosen = s, chosenT = t, chosenE = e, lx = x, lz = zz, right = r, back = z;
    }
    if (!chosen) return out;
    auto sim = WaterSimulation::get(WaterSpectrum::of(*chosen));
    const bool ocean = chosen->type == static_cast<uint32_t>(WaterType::Ocean);
    const float amplitude = std::max(chosen->amplitude, 0.0f) * waterEdgeFade(*chosen, lx, lz);
    const float flow = static_cast<float>(chosen->currentSpeed * time);
    // a river carries its waves along -Z (local): the pattern moves with the water
    Vec3 n;
    const float h = sim->height(lx, lz + flow, time, std::max(chosen->choppiness, 0.0f), amplitude, n);
    out.found = true;
    out.height = chosenT->position.y + h;
    out.normal = ocean ? n : normalize(right * n.x + Vec3{0, n.y, 0} + back * n.z);
    out.current = ocean ? Vec3{} : back * -chosen->currentSpeed;
    out.depth = out.height - p.y;
    out.entity = chosenE;
    return out;
}

}  // namespace me
