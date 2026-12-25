// Multi Engine shader library: helper functions behind shader graph nodes (noise, blend modes,
// color adjustments, UV effects, ...). Plain functions: usable from custom function nodes too.
#pragma once
#include "me_core.slang"

// Overloads for float, float2, float3, float4 from one definition.
#define ME_FOR_FLOATS(M) M(float) M(float2) M(float3) M(float4)

// ------------------------------------------------------------------------------ matrices
float3x3 meMat2To3(float2x2 m) { return float3x3(m[0].x, m[0].y, 0, m[1].x, m[1].y, 0, 0, 0, 1); }
float4x4 meMat3To4(float3x3 m) { return float4x4(float4(m[0], 0), float4(m[1], 0), float4(m[2], 0), float4(0, 0, 0, 1)); }

// ------------------------------------------------------------------------------ math
// Vector functions on scalars (the float forms of node functions): WGSL has them only for vectors
#if ME_BACKEND_WEBGPU
float dot(float a, float b) { return a * b; }
float normalize(float v) { return v / abs(v); }
float reflect(float i, float n) { return i - 2.0 * n * i * n; }
float refract(float i, float n, float eta)
{
    float c = n * i;
    float k = 1.0 - eta * eta * (1.0 - c * c);
    return k < 0.0 ? 0.0 : eta * i - (eta * c + sqrt(k)) * n;
}
float faceforward(float n, float i, float ng) { return i * ng < 0.0 ? n : -n; }
#endif
// normalize() of a node input, which may be a constant zero vector (an unconnected input): WGSL refuses
// to compile normalize of a constant zero, SPIR-V gives NaN at run time as before
#if ME_BACKEND_WEBGPU
float3 meNormalizeInput(float3 v) { return v * rsqrt(max(dot(v, v), 1e-30)); }
#else
float3 meNormalizeInput(float3 v) { return normalize(v); }
#endif
#define ME_MATH(T) \
    T meInverseLerp(T a, T b, T t) { return (t - a) / (b - a); } \
    T meRemap(T v, float2 inMinMax, float2 outMinMax) { return outMinMax.x + (v - inMinMax.x) * (outMinMax.y - outMinMax.x) / (inMinMax.y - inMinMax.x); } \
    T mePosterize(T v, T steps) { return floor(v / (1.0 / steps)) * (1.0 / steps); } \
    T meProjection(T a, T b) { return b * dot(a, b) / dot(b, b); } \
    T meRejection(T a, T b) { return a - b * dot(a, b) / dot(b, b); } \
    T meSawtoothWave(T v) { return 2.0 * (v - floor(0.5 + v)); } \
    T meSquareWave(T v) { return 1.0 - 2.0 * round(frac(v)); } \
    T meTriangleWave(T v) { return 2.0 * abs(2.0 * (v - floor(0.5 + v))) - 1.0; } \
    T meModulo(T a, T b) { return fmod(a, b); }
ME_FOR_FLOATS(ME_MATH)

float meRandom(float2 seed) { return frac(sin(dot(seed, float2(12.9898, 78.233))) * 43758.5453); }
float meRandomRange(float2 seed, float minValue, float maxValue) { return lerp(minValue, maxValue, meRandom(seed)); }

#define ME_NOISE_SINE(T) \
    T meNoiseSineWave(T v, float2 minMax) \
    { \
        T sinIn = sin(v); \
        T sinInOffset = sin(v + 1.0); \
        T randomNoise = frac(sin((sinIn - sinInOffset) * (12.9898 + 78.233)) * 43758.5453); \
        T noise = lerp(minMax.x, minMax.y, randomNoise); \
        return sinIn + noise; \
    }
ME_FOR_FLOATS(ME_NOISE_SINE)

float3 meRotateAboutAxis(float3 v, float3 axis, float angleRadians)
{
    axis = normalize(axis);
    float s = sin(angleRadians), c = cos(angleRadians), oc = 1.0 - c;
    float3x3 m = float3x3(oc * axis.x * axis.x + c, oc * axis.x * axis.y - axis.z * s, oc * axis.z * axis.x + axis.y * s,
                          oc * axis.x * axis.y + axis.z * s, oc * axis.y * axis.y + c, oc * axis.y * axis.z - axis.x * s,
                          oc * axis.z * axis.x - axis.y * s, oc * axis.y * axis.z + axis.x * s, oc * axis.z * axis.z + c);
    return mul(m, v);
}

float meFresnel(float3 normal, float3 viewDir, float power)
{
    return pow(1.0 - saturate(dot(normalize(normal), normalize(viewDir))), power);
}

#define ME_SPHERE_MASK(T) \
    T meSphereMask(T coords, T center, float radius, float hardness) \
    { \
        return (T)(1.0 - saturate((distance(coords, center) - radius) / (1.0 - hardness))); \
    }
ME_FOR_FLOATS(ME_SPHERE_MASK)

// Space conversions of the Transform node (0 Object, 1 World, 2 View, 3 Tangent, 4 Absolute World,
// 5 Clip, 6 Screen). kind: 0 position, 1 direction, 2 normal. World is what positionWS is (relative
// to the render origin near the camera), Absolute World adds the origin back (me_core.slang).
float3 meToWorld(MEGraphInput IN, float3 v, int space, int kind)
{
    if (space == 0)
        return kind == 0 ? meObjectToWorld(IN.instance, v) : kind == 1 ? meObjectToWorldDir(IN.instance, v) : meObjectToWorldNormal(IN.instance, v);
    if (space == 2)
        return kind == 0 ? meViewToWorld(v) : meViewToWorldDir(v);
    if (space == 3)
    {
        float3 w = IN.tangentWS * v.x + IN.bitangentWS * v.y + IN.normalWS * v.z;
        return kind == 0 ? IN.positionWS + w : w;
    }
    if (space == 4 && kind == 0)
        return v - meFrame.origin.xyz;
    return v;
}
float3 meFromWorld(MEGraphInput IN, float3 w, int space, int kind)
{
    if (space == 0)
        return kind == 0 ? meWorldToObject(IN.instance, w) : kind == 1 ? meWorldToObjectDir(IN.instance, w) : meWorldToObjectNormal(IN.instance, w);
    if (space == 2)
        return kind == 0 ? meWorldToView(w) : meWorldToViewDir(w);
    if (space == 3)
    {
        float3 d = kind == 0 ? w - IN.positionWS : w;
        return float3(dot(d, IN.tangentWS), dot(d, IN.bitangentWS), dot(d, IN.normalWS));
    }
    if (space == 4 && kind == 0)
        return meAbsoluteWorld(w);
    if (space == 5)
    {
        float4 c = meWorldToClip(w);
        return c.xyz / c.w;
    }
    if (space == 6)
    {
        float4 c = meWorldToClip(w);
        float2 ndc = c.xy / c.w;
        return float3(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5, c.z / c.w);
    }
    return w;
}
float3 meTransform(MEGraphInput IN, float3 v, int from, int to, int kind)
{
    float3 r = meFromWorld(IN, meToWorld(IN, v, from, kind), to, kind);
    return kind == 0 ? r : (to >= 5 ? r : normalize(r));
}

// ------------------------------------------------------------------------------ color
float3 meRGBToHSV(float3 c)
{
    float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g));
    float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-10;
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}
float3 meHSVToRGB(float3 c)
{
    float4 K = float4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
    float3 p = abs(frac(c.xxx + K.xyz) * 6.0 - K.www);
    return c.z * lerp(K.xxx, saturate(p - K.xxx), c.y);
}
// Colorspace Conversion: 0 RGB (sRGB), 1 Linear, 2 HSV
float3 meColorspace(float3 c, int from, int to)
{
    if (from == to)
        return c;
    float3 linearColor = from == 0 ? meSRGBToLinear(c) : from == 2 ? meSRGBToLinear(meHSVToRGB(c)) : c;
    if (to == 1)
        return linearColor;
    float3 srgb = meLinearToSRGB(linearColor);
    return to == 2 ? meRGBToHSV(srgb) : srgb;
}
float3 meHue(float3 c, float offset, int degrees)
{
    float3 hsv = meRGBToHSV(c);
    hsv.x = frac(hsv.x + (degrees != 0 ? offset / 360.0 : offset));
    return meHSVToRGB(hsv);
}
float3 meSaturation(float3 c, float saturation)
{
    float luma = dot(c, float3(0.2126729, 0.7151522, 0.0721750));
    return luma.xxx + saturation.xxx * (c - luma.xxx);
}
float3 meContrast(float3 c, float contrast)
{
    float midpoint = pow(0.5, 2.2);
    return (c - midpoint) * contrast + midpoint;
}
float3 meReplaceColor(float3 c, float3 from, float3 to, float range, float fuzziness)
{
    float d = distance(from, c);
    return lerp(to, c, saturate((d - range) / max(fuzziness, 1e-5)));
}
float meColorMask(float3 c, float3 maskColor, float range, float fuzziness)
{
    float d = distance(maskColor, c);
    return saturate(1.0 - (d - range) / max(fuzziness, 1e-5));
}
float3 meChannelMixer(float3 c, float3 red, float3 green, float3 blue)
{
    return float3(dot(c, red), dot(c, green), dot(c, blue));
}
// White balance through the LMS (cone response) space, CAT02-style.
float3 meWhiteBalance(float3 c, float temperature, float tint)
{
    float t1 = temperature * 10.0 / 6.0;
    float t2 = tint * 10.0 / 6.0;
    float x = 0.31271 - t1 * (t1 < 0 ? 0.1 : 0.05);
    float illuminantY = 2.87 * x - 3.0 * x * x - 0.27509507;
    float y = illuminantY + t2 * 0.05;
    float3 w1 = float3(0.949237, 1.03542, 1.08728);  // D65 white in LMS
    float Y = 1.0;
    float X = Y * x / y;
    float Z = Y * (1.0 - x - y) / y;
    float L = 0.7328 * X + 0.4296 * Y - 0.1624 * Z;
    float M = -0.7036 * X + 1.6975 * Y + 0.0061 * Z;
    float S = 0.0030 * X + 0.0136 * Y + 0.9834 * Z;
    float3 balance = w1 / float3(L, M, S);
    float3x3 toLMS = float3x3(3.90405e-1, 5.49941e-1, 8.92632e-3,
                              7.08416e-2, 9.63172e-1, 1.35775e-3,
                              2.31082e-2, 1.28021e-1, 9.36245e-1);
    float3x3 fromLMS = float3x3(2.85847e+0, -1.62879e+0, -2.48910e-2,
                                -2.10182e-1, 1.15820e+0, 3.24281e-4,
                                -4.18120e-2, -1.18169e-1, 1.06867e+0);
    float3 lms = mul(toLMS, c) * balance;
    return mul(fromLMS, lms);
}
float4 meDither(float4 v, float2 pixel)
{
    static const float bayer[16] = { 1.0 / 17.0, 9.0 / 17.0, 3.0 / 17.0, 11.0 / 17.0,
                                     13.0 / 17.0, 5.0 / 17.0, 15.0 / 17.0, 7.0 / 17.0,
                                     4.0 / 17.0, 12.0 / 17.0, 2.0 / 17.0, 10.0 / 17.0,
                                     16.0 / 17.0, 8.0 / 17.0, 14.0 / 17.0, 6.0 / 17.0 };
    uint index = (uint(pixel.x) % 4) * 4 + uint(pixel.y) % 4;
    return v - bayer[index];
}

// ------------------------------------------------------------------------------ blend modes
#define ME_BLEND(T) \
    T meBlendBurn(T b, T s) { return 1.0 - (1.0 - s) / max(b, 1e-5); } \
    T meBlendDarken(T b, T s) { return min(s, b); } \
    T meBlendDifference(T b, T s) { return abs(s - b); } \
    T meBlendDodge(T b, T s) { return b / max(1.0 - s, 1e-5); } \
    T meBlendDivide(T b, T s) { return b / (s + 0.000000000001); } \
    T meBlendExclusion(T b, T s) { return s + b - (2.0 * s * b); } \
    T meBlendHardLight(T b, T s) { T r1 = 1.0 - 2.0 * (1.0 - b) * (1.0 - s); T r2 = 2.0 * b * s; T z = step(s, 0.5); return r2 * z + (1.0 - z) * r1; } \
    T meBlendHardMix(T b, T s) { return step(1.0 - b, s); } \
    T meBlendLighten(T b, T s) { return max(s, b); } \
    T meBlendLinearBurn(T b, T s) { return b + s - 1.0; } \
    T meBlendLinearDodge(T b, T s) { return b + s; } \
    T meBlendLinearLight(T b, T s) { return select(s < 0.5, max(b + (2.0 * s) - 1.0, 0.0), min(b + 2.0 * (s - 0.5), 1.0)); } \
    T meBlendLinearLightAddSub(T b, T s) { return s + 2.0 * b - 1.0; } \
    T meBlendMultiply(T b, T s) { return b * s; } \
    T meBlendNegation(T b, T s) { return 1.0 - abs(1.0 - s - b); } \
    T meBlendOverlay(T b, T s) { T r1 = 1.0 - 2.0 * (1.0 - b) * (1.0 - s); T r2 = 2.0 * b * s; T z = step(b, 0.5); return r2 * z + (1.0 - z) * r1; } \
    T meBlendPinLight(T b, T s) { T check = step(0.5, s); T r1 = check * max(2.0 * (b - 0.5), s); return r1 + (1.0 - check) * min(2.0 * b, s); } \
    T meBlendScreen(T b, T s) { return 1.0 - (1.0 - s) * (1.0 - b); } \
    T meBlendSoftLight(T b, T s) { T r1 = 2.0 * b * s + b * b * (1.0 - 2.0 * s); T r2 = sqrt(max(b, 0.0)) * (2.0 * s - 1.0) + 2.0 * b * (1.0 - s); T z = step(0.5, s); return r2 * z + (1.0 - z) * r1; } \
    T meBlendSubtract(T b, T s) { return b - s; } \
    T meBlendVividLight(T b, T s) { T r1 = 1.0 - (1.0 - s) / max(2.0 * b, 1e-5); T r2 = s / max(2.0 * (1.0 - b), 1e-5); T z = step(b, 0.5); return r1 * z + (1.0 - z) * r2; } \
    T meBlendOverwrite(T b, T s) { return s; }
ME_FOR_FLOATS(ME_BLEND)

// ------------------------------------------------------------------------------ normals
float3 meNormalUnpack(float4 packed)
{
    float2 xy = packed.xy * 2.0 - 1.0;
    return float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
}
float3 meNormalReconstructZ(float2 xy) { return normalize(float3(xy, sqrt(saturate(1.0 - dot(xy, xy))))); }
float3 meNormalStrength(float3 n, float strength) { return float3(n.xy * strength, lerp(1.0, n.z, saturate(strength))); }
float3 meNormalBlend(float3 a, float3 b) { return normalize(float3(a.xy + b.xy, a.z * b.z)); }
float3 meNormalBlendReoriented(float3 a, float3 b)
{
    float3 t = a + float3(0, 0, 1);
    float3 u = b * float3(-1, -1, 1);
    return normalize(t * dot(t, u) - u * t.z);
}
// Normal from a height value using screen-space derivatives (fragment stage). space: 0 tangent, 1 world.
float3 meNormalFromHeight(MEGraphInput IN, float height, float strength, int space)
{
    float3 worldDerivativeX = ddx(IN.positionWS);
    float3 worldDerivativeY = ddy(IN.positionWS);
    float3 crossX = cross(IN.normalWS, worldDerivativeX);
    float3 crossY = cross(worldDerivativeY, IN.normalWS);
    float d = dot(worldDerivativeX, crossY);
    float sgn = d < 0.0 ? -1.0 : 1.0;
    float surface = sgn / max(0.00000000000001192093, abs(d));
    float dHdx = ddx(height);
    float dHdy = ddy(height);
    float3 surfGrad = surface * (dHdx * crossY + dHdy * crossX);
    float3 n = normalize(IN.normalWS - strength * surfGrad);
    if (space == 0)
        return float3(dot(n, IN.tangentWS), dot(n, IN.bitangentWS), dot(n, IN.normalWS));
    return n;
}

// ------------------------------------------------------------------------------ noise
float2 meHash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}
float meHash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

float2 meGradientDirection(float2 p)
{
    p = fmod(p, 289.0);
    float x = fmod((34.0 * p.x + 1.0) * p.x, 289.0) + p.y;
    x = fmod((34.0 * x + 1.0) * x, 289.0);
    x = frac(x / 41.0) * 2.0 - 1.0;
    return normalize(float2(x - floor(x + 0.5), abs(x) - 0.5));
}
// Perlin-style gradient noise, 0..1.
float meGradientNoise(float2 uv, float scale)
{
    float2 p = uv * scale;
    float2 ip = floor(p);
    float2 fp = frac(p);
    float d00 = dot(meGradientDirection(ip), fp);
    float d01 = dot(meGradientDirection(ip + float2(0, 1)), fp - float2(0, 1));
    float d10 = dot(meGradientDirection(ip + float2(1, 0)), fp - float2(1, 0));
    float d11 = dot(meGradientDirection(ip + float2(1, 1)), fp - float2(1, 1));
    fp = fp * fp * fp * (fp * (fp * 6.0 - 15.0) + 10.0);
    return lerp(lerp(d00, d01, fp.y), lerp(d10, d11, fp.y), fp.x) + 0.5;
}

float meValueNoiseCell(float2 uv)
{
    float2 i = floor(uv);
    float2 f = frac(uv);
    f = f * f * (3.0 - 2.0 * f);
    float a = meRandom(i);
    float b = meRandom(i + float2(1, 0));
    float c = meRandom(i + float2(0, 1));
    float d = meRandom(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
// Value noise in three octaves, 0..1.
float meSimpleNoise(float2 uv, float scale)
{
    float t = 0.0;
    for (int i = 0; i < 3; i++)
    {
        float freq = pow(2.0, float(i));
        float amp = pow(0.5, float(3 - i));
        t += meValueNoiseCell(uv * scale / freq) * amp;
    }
    return t;
}

// 2D simplex noise, 0..1.
float meSimplexNoise(float2 uv, float scale)
{
    float2 p = uv * scale;
    const float F2 = 0.366025403784439;  // (sqrt(3) - 1) / 2
    const float G2 = 0.211324865405187;  // (3 - sqrt(3)) / 6
    float2 i = floor(p + (p.x + p.y) * F2);
    float2 x0 = p - i + (i.x + i.y) * G2;
    float2 i1 = x0.x > x0.y ? float2(1, 0) : float2(0, 1);
    float2 x1 = x0 - i1 + G2;
    float2 x2 = x0 - 1.0 + 2.0 * G2;
    float n = 0.0;
    float2 corners[3] = { x0, x1, x2 };
    float2 cells[3] = { i, i + i1, i + 1.0 };
    for (int k = 0; k < 3; k++)
    {
        float t = 0.5 - dot(corners[k], corners[k]);
        if (t > 0.0)
        {
            float2 g = normalize(meHash22(cells[k]) * 2.0 - 1.0 + 1e-5);
            t *= t;
            n += t * t * dot(g, corners[k]);
        }
    }
    return saturate(n * 70.0 * 0.5 + 0.5);
}

// Fractal (fBm) gradient noise, 0..1.
float meFractalNoise(float2 uv, float scale, int octaves, float lacunarity, float gain)
{
    float sum = 0.0, amplitude = 0.5, total = 0.0, frequency = 1.0;
    octaves = clamp(octaves, 1, 12);
    for (int i = 0; i < octaves; i++)
    {
        sum += (meGradientNoise(uv * frequency, scale) - 0.5) * amplitude;
        total += amplitude;
        frequency *= lacunarity;
        amplitude *= gain;
    }
    return saturate(sum / max(total, 1e-5) + 0.5);
}

float2 meVoronoiOffset(float2 uv, float offset)
{
    float2x2 m = float2x2(15.27, 47.63, 99.41, 89.98);
    uv = frac(sin(mul(m, uv)) * 46839.32);
    return float2(sin(uv.y * offset) * 0.5 + 0.5, cos(uv.x * offset) * 0.5 + 0.5);
}
// Voronoi: distance to the nearest cell point and the cell's random value.
void meVoronoi(float2 uv, float angleOffset, float cellDensity, out float distanceOut, out float cells)
{
    float2 g = floor(uv * cellDensity);
    float2 f = frac(uv * cellDensity);
    float3 res = float3(8.0, 0.0, 0.0);
    for (int y = -1; y <= 1; y++)
    {
        for (int x = -1; x <= 1; x++)
        {
            float2 lattice = float2(x, y);
            float2 offset = meVoronoiOffset(lattice + g, angleOffset);
            float d = distance(lattice + offset, f);
            if (d < res.x)
                res = float3(d, offset.x, offset.y);
        }
    }
    distanceOut = res.x;
    cells = res.y;
}

// ------------------------------------------------------------------------------ shapes (fragment)
float meEllipse(float2 uv, float width, float height)
{
    float d = length((uv * 2.0 - 1.0) / float2(width, height));
    return saturate((1.0 - d) / max(fwidth(d), 1e-5));
}
float meRectangle(float2 uv, float width, float height)
{
    float2 d = abs(uv * 2.0 - 1.0) - float2(width, height);
    d = 1.0 - d / max(fwidth(d), 1e-5);
    return saturate(min(d.x, d.y));
}
float meRoundedRectangle(float2 uv, float width, float height, float radius)
{
    radius = max(min(min(abs(radius * 2.0), abs(width)), abs(height)), 1e-5);
    float2 p = abs(uv * 2.0 - 1.0) - float2(width, height) + radius;
    float d = length(max(0.0, p)) / radius;
    return saturate((1.0 - d) / max(fwidth(d), 1e-5));
}
float mePolygon(float2 uv, float sides, float width, float height)
{
    float pi = 3.14159265359;
    float aWidth = width * cos(pi / sides);
    float aHeight = height * cos(pi / sides);
    float2 p = (uv * 2.0 - 1.0) / float2(aWidth, aHeight);
    p.y *= -1.0;
    float pCoord = atan2(p.x, p.y);
    float r = 2.0 * pi / sides;
    float distanceValue = cos(floor(0.5 + pCoord / r) * r - pCoord) * length(p);
    return saturate((1.0 - distanceValue) / max(fwidth(distanceValue), 1e-5));
}
float3 meCheckerboard(float2 uv, float3 colorA, float3 colorB, float2 frequency)
{
    uv = (uv.xy + 0.5) * frequency;
    float4 derivatives = float4(ddx(uv), ddy(uv));
    float2 duvLength = sqrt(float2(dot(derivatives.xz, derivatives.xz), dot(derivatives.yw, derivatives.yw)));
    float width = 1.0;
    float2 distance3 = 4.0 * abs(frac(uv + 0.25) - 0.5) - width;
    float2 scale = 0.35 / max(duvLength.xy, 1e-5);
    float freqLimiter = sqrt(clamp(1.1 - max(duvLength.x, duvLength.y), 0.0, 1.0));
    float2 vectorAlpha = clamp(distance3 * scale.xy, -1.0, 1.0);
    float alpha = saturate(0.5 + 0.5 * vectorAlpha.x * vectorAlpha.y * freqLimiter);
    return lerp(colorA, colorB, alpha.xxx);
}

// ------------------------------------------------------------------------------ UV
float2 meTilingAndOffset(float2 uv, float2 tiling, float2 offset) { return uv * tiling + offset; }
float2 meRotateUV(float2 uv, float2 center, float rotationRadians)
{
    uv -= center;
    float s = sin(rotationRadians), c = cos(rotationRadians);
    float2x2 m = float2x2(c, -s, s, c);
    return mul(m, uv) + center;
}
float2 meTwirl(float2 uv, float2 center, float strength, float2 offset)
{
    float2 delta = uv - center;
    float angle = strength * length(delta);
    float x = cos(angle) * delta.x - sin(angle) * delta.y;
    float y = sin(angle) * delta.x + cos(angle) * delta.y;
    return float2(x + center.x + offset.x, y + center.y + offset.y);
}
float2 meSpherize(float2 uv, float2 center, float2 strength, float2 offset)
{
    float2 delta = uv - center;
    float delta2 = dot(delta.xy, delta.xy);
    float delta4 = delta2 * delta2;
    float2 deltaOffset = delta4 * strength;
    return uv + delta * deltaOffset + offset;
}
float2 meRadialShear(float2 uv, float2 center, float2 strength, float2 offset)
{
    float2 delta = uv - center;
    float delta2 = dot(delta.xy, delta.xy);
    float2 deltaOffset = delta2 * strength;
    return uv + float2(delta.y, -delta.x) * deltaOffset + offset;
}
float2 mePolarCoordinates(float2 uv, float2 center, float radialScale, float lengthScale)
{
    float2 delta = uv - center;
    float radius = length(delta) * 2.0 * radialScale;
    float angle = atan2(delta.x, delta.y) * 1.0 / 6.28318530718 * lengthScale;
    return float2(radius, angle);
}
float2 meFlipbook(float2 uv, float width, float height, float tile, int invertX, int invertY)
{
    width = max(width, 1.0);
    height = max(height, 1.0);
    tile = floor(fmod(tile + 0.00001, width * height));
    float2 tileCount = float2(1.0, 1.0) / float2(width, height);
    float2 invert = float2(invertX != 0 ? 1.0 : 0.0, invertY != 0 ? 1.0 : 0.0);
    float tileY = abs(invert.y * height - (floor(tile * tileCount.x) + invert.y * 1.0));
    float tileX = abs(invert.x * width - ((tile - width * floor(tile * tileCount.x)) + invert.x * 1.0));
    return (uv + float2(tileX, tileY)) * tileCount;
}
// Triplanar projection of a texture (world position + normal). The Lod variant is for the
// vertex stage (no derivatives there).
float4 meTriplanar(Sampler2D tex, float3 position, float3 normal, float tile, float blend)
{
    float3 n = pow(abs(normal), blend);
    n /= max(dot(n, 1.0), 1e-5);
    float3 p = position * tile;
    return tex.Sample(p.zy) * n.x + tex.Sample(p.xz) * n.y + tex.Sample(p.xy) * n.z;
}
float4 meTriplanarLod(Sampler2D tex, float3 position, float3 normal, float tile, float blend)
{
    float3 n = pow(abs(normal), blend);
    n /= max(dot(n, 1.0), 1e-5);
    float3 p = position * tile;
    return tex.SampleLevel(p.zy, 0) * n.x + tex.SampleLevel(p.xz, 0) * n.y + tex.SampleLevel(p.xy, 0) * n.z;
}
// Triplanar normal map: tangent-space normals from three projections, returned in world space.
float3 meTriplanarNormal(Sampler2D tex, float3 position, float3 normal, float tile, float blend)
{
    float3 n = pow(abs(normal), blend);
    n /= max(dot(n, 1.0), 1e-5);
    float3 p = position * tile;
    float3 tx = meNormalUnpack(tex.Sample(p.zy));
    float3 ty = meNormalUnpack(tex.Sample(p.xz));
    float3 tz = meNormalUnpack(tex.Sample(p.xy));
    // whiteout blend onto the world axes. Green leans towards the top of the image, and V grows down it
    tx.y = -tx.y;
    ty.y = -ty.y;
    tz.y = -tz.y;
    tx = float3(tx.xy + normal.zy, abs(tx.z) * normal.x);
    ty = float3(ty.xy + normal.xz, abs(ty.z) * normal.y);
    tz = float3(tz.xy + normal.xy, abs(tz.z) * normal.z);
    return normalize(tx.zyx * n.x + ty.xzy * n.y + tz.xyz * n.z);
}
// Simple offset parallax: shifts uv along the tangent-space view direction by a height.
float2 meParallaxOffset(MEGraphInput IN, float2 uv, float height, float amplitude)
{
    float3 v = IN.viewDirWS;
    float3 vt = normalize(float3(dot(v, IN.tangentWS), dot(v, IN.bitangentWS), dot(v, IN.normalWS)));
    return uv + vt.xy / max(vt.z, 0.05) * (height - 0.5) * amplitude;
}

#include "me_layers.slang"
