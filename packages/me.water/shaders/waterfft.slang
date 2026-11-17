// FFT waves of package me.water on the GPU (src/Water.cpp): the same spectrum the CPU simulation
// uses (me::WaterSimulation: amplitudes h0 from a seed, phases e^{i w t} computed in double
// precision on the CPU every frame), evolved and transformed into displacement maps (one layer
// per band: x, height, z) and their derivatives (dh/dx, dh/dz, dDx/dx, dDz/dz per meter).
// The transform is two separable direct sums (64 terms each): exact, and fast at 64 x 64.
#include "me_tier.slang"
static const uint N = 64;
static const float WATER_TWO_PI = 6.283185307179586;

struct FftParams
{
    float4 bands;  // x = band count, yzw = patch size of bands 0, 1, 2 (m)
};
[[vk::binding(0, 1)]] ConstantBuffer<FftParams> fft;
[[vk::binding(1, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2DArray)<float4> outMaps;
[[vk::binding(2, 1)]] StructuredBuffer<float4> amplitudes;  // per band, row-major (kz, kx): h0(k).re, .im, h0(-k).re, .im
[[vk::binding(3, 1)]] RWStructuredBuffer<float2> rows;      // per band and field: (z, kx) after the first sum
[[vk::binding(8, 1)]] StructuredBuffer<float2> phases;      // per band, (kz, kx): e^{i w t}

float2 cmul(float2 a, float2 b) { return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }
float2 expi(uint numerator)  // e^{i 2 pi numerator / N}, exact for integer numerators
{
    float a = WATER_TWO_PI * float(numerator % N) / float(N);
    return float2(cos(a), sin(a));
}

// First sum: for every kx (n) and row z, over kz (m). The spectrum is evolved on the fly.
[shader("compute")]
[numthreads(8, 8, 1)]
void csWaterRows(uint3 id : SV_DispatchThreadID)
{
    uint n = id.x, z = id.y, band = id.z;
    if (n >= N || z >= N)
        return;
    float L = band == 0 ? fft.bands.y : band == 1 ? fft.bands.z : fft.bands.w;
    float dk = WATER_TWO_PI / L;
    float kx = dk * (float(n) - N / 2.0);
    float2 h = 0, dx = 0, dz = 0;
    for (uint m = 0; m < N; ++m)
    {
        uint i = band * N * N + m * N + n;
        float4 a = amplitudes[i];
        float2 e = phases[i];
        float kz = dk * (float(m) - N / 2.0);
        float k = sqrt(kx * kx + kz * kz);
        // h(k, t) = h0(k) e^{iwt} + conj(h0(-k)) e^{-iwt}
        float2 value = cmul(a.xy, e) + cmul(float2(a.z, -a.w), float2(e.x, -e.y));
        float2 w = expi((m + N * N - N / 2) * z % N);  // e^{i kz z}, kz index m - N/2
        float2 hv = cmul(value, w);
        h += hv;
        if (k > 1e-6)
        {
            // -i k / |k| h
            dx += cmul(float2(0, -kx / k), hv);
            dz += cmul(float2(0, -kz / k), hv);
        }
    }
    uint base = (band * 3) * N * N + z * N + n;
    rows[base] = h;
    rows[base + N * N] = dx;
    rows[base + 2 * N * N] = dz;
}

// Second sum: for every texel (x, z), over kx (n). Real parts with the grid's sign.
[shader("compute")]
[numthreads(8, 8, 1)]
void csWaterColumns(uint3 id : SV_DispatchThreadID)
{
    uint x = id.x, z = id.y, band = id.z;
    if (x >= N || z >= N)
        return;
    float h = 0, dx = 0, dz = 0;
    for (uint n = 0; n < N; ++n)
    {
        float2 w = expi((n + N * N - N / 2) * x % N);  // e^{i kx x}
        uint base = (band * 3) * N * N + z * N + n;
        h += cmul(rows[base], w).x;
        dx += cmul(rows[base + N * N], w).x;
        dz += cmul(rows[base + 2 * N * N], w).x;
    }
    outMaps.Store(uint3(x, z, band), float4(dx, h, dz, 0));
}

// Derivatives per meter (central differences, the maps repeat).
[[vk::binding(4, 1)]] Sampler2DArray displacement;

[shader("compute")]
[numthreads(8, 8, 1)]
void csWaterNormals(uint3 id : SV_DispatchThreadID)
{
    uint x = id.x, z = id.y, band = id.z;
    if (x >= N || z >= N)
        return;
    float L = band == 0 ? fft.bands.y : band == 1 ? fft.bands.z : fft.bands.w;
    float texel = L / float(N);
    float4 xp = ME_LOAD(displacement, int4((x + 1) % N, z, band, 0)), xm = ME_LOAD(displacement, int4((x + N - 1) % N, z, band, 0));
    float4 zp = ME_LOAD(displacement, int4(x, (z + 1) % N, band, 0)), zm = ME_LOAD(displacement, int4(x, (z + N - 1) % N, band, 0));
    float inv = 0.5 / texel;
    outMaps.Store(uint3(x, z, band), float4((xp.y - xm.y) * inv, (zp.y - zm.y) * inv, (xp.x - xm.x) * inv, (zp.z - zm.z) * inv));
}
