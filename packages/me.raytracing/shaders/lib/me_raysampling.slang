// Well spread numbers for sampling light (docs/design/ray-tracing.md): the first two dimensions of the Sobol sequence with
// Owen scrambling (Burley: "Practical Hash-based Owen Scrambling", JCGT 2020), a differently shuffled pair for every
// decision along a path. The error of 2^n samples falls much faster than with random numbers.
#pragma once

uint rtHash(uint x)
{
    x = (x ^ (x >> 16)) * 0x7FEB352Du;
    x = (x ^ (x >> 15)) * 0x846CA68Bu;
    return x ^ (x >> 16);
}
uint rtHashCombine(uint seed, uint v) { return seed ^ (v + 0x9E3779B9u + (seed << 6) + (seed >> 2)); }

// Owen scrambling of a number whose bits are in reverse order (Laine, Karras 2011; constants of Vegdahl 2021).
uint rtScrambleReversed(uint x, uint seed)
{
    x ^= x * 0x3D20ADEAu;
    x += seed;
    x *= (seed >> 16) | 1u;
    x ^= x * 0x05526C56u;
    x ^= x * 0x53A22864u;
    return x;
}
uint rtScramble(uint x, uint seed) { return reversebits(rtScrambleReversed(reversebits(x), seed)); }

float rtUnit(uint x) { return float(x >> 8) * (1.0 / 16777216.0); }  // 0 <= u < 1

// The numbers of one path: sample `index` of a point whose own number is `seed`.
struct RtSampler
{
    uint index;
    uint seed;
    uint pair;  // how many were taken

    [mutating] float2 next2()
    {
        const uint s = rtHash(rtHashCombine(seed, pair++));
        // both dimensions of the shuffled index: its bits reversed, and those times Pascal's triangle modulo 2
        const uint x = rtScrambleReversed(reversebits(index), s);
        uint y = x;
        y ^= (y & 0x0000FFFFu) << 16;
        y ^= (y & 0x00FF00FFu) << 8;
        y ^= (y & 0x0F0F0F0Fu) << 4;
        y ^= (y & 0x33333333u) << 2;
        y ^= (y & 0x55555555u) << 1;
        return float2(rtUnit(rtScramble(x, rtHash(s + 1u))), rtUnit(rtScramble(y, rtHash(s + 2u))));
    }
};

static const float RT_PI = 3.14159265;

// Two directions that make a right-handed frame with n (Duff et al., JCGT 2017).
void rtFrame(float3 n, out float3 t, out float3 b)
{
    const float s = n.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (s + n.z);
    const float c = n.x * n.y * a;
    t = float3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

float2 rtDisc(float2 u)
{
    const float r = sqrt(u.x), phi = 2.0 * RT_PI * u.y;
    return float2(cos(phi), sin(phi)) * r;
}

// Around n, as often as the cosine: what a matt surface reflects and receives.
float3 rtCosineDirection(float3 n, float2 u)
{
    float3 t, b;
    rtFrame(n, t, b);
    const float2 d = rtDisc(u);
    return normalize(t * d.x + b * d.y + n * sqrt(max(1.0 - u.x, 0.0)));
}

float3 rtSphereDirection(float2 u)
{
    const float z = 1.0 - 2.0 * u.x, r = sqrt(max(1.0 - z * z, 0.0)), phi = 2.0 * RT_PI * u.y;
    return float3(cos(phi) * r, sin(phi) * r, z);
}
