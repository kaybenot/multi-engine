// Tileable 3D noise for the volumetric clouds (src/Clouds.cpp), generated once:
//   shape (64^3): r = Perlin-Worley, g, b, a = Worley fBm at increasing frequencies
//   detail (32^3): r, g, b = Worley fBm at increasing frequencies
#include "me_tier.slang"
[[vk::binding(1, 1)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture3D)<float4> outNoise;

struct NoisePush
{
    float4 a;  // x = size
};
[[vk::push_constant]] ConstantBuffer<NoisePush> push;

float3 hash33(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}

// Worley (cellular) noise, tileable with `period` cells: 1 at feature points, 0 far from them.
float worley(float3 p, float period)
{
    float3 cell = floor(p);
    float3 f = frac(p);
    float d = 1e9;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                float3 o = float3(x, y, z);
                float3 c = cell + o;
                float3 wrapped = c - period * floor(c / period);
                float3 feature = o + hash33(wrapped) - f;
                d = min(d, dot(feature, feature));
            }
    return 1.0 - saturate(sqrt(d));
}

float worleyFbm(float3 p, float period)
{
    return worley(p, period) * 0.625 + worley(p * 2.0, period * 2.0) * 0.25 + worley(p * 4.0, period * 4.0) * 0.125;
}

// Gradient (Perlin) noise, tileable.
float3 gradient(float3 c, float period)
{
    float3 wrapped = c - period * floor(c / period);
    return normalize(hash33(wrapped) * 2.0 - 1.0 + 1e-4);
}

float perlin(float3 p, float period)
{
    float3 i = floor(p);
    float3 f = frac(p);
    float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float n000 = dot(gradient(i + float3(0, 0, 0), period), f - float3(0, 0, 0));
    float n100 = dot(gradient(i + float3(1, 0, 0), period), f - float3(1, 0, 0));
    float n010 = dot(gradient(i + float3(0, 1, 0), period), f - float3(0, 1, 0));
    float n110 = dot(gradient(i + float3(1, 1, 0), period), f - float3(1, 1, 0));
    float n001 = dot(gradient(i + float3(0, 0, 1), period), f - float3(0, 0, 1));
    float n101 = dot(gradient(i + float3(1, 0, 1), period), f - float3(1, 0, 1));
    float n011 = dot(gradient(i + float3(0, 1, 1), period), f - float3(0, 1, 1));
    float n111 = dot(gradient(i + float3(1, 1, 1), period), f - float3(1, 1, 1));
    return lerp(lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y), lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y), u.z);
}

float perlinFbm(float3 p, float period)
{
    float sum = 0, amp = 0.5;
    for (int o = 0; o < 4; ++o)
    {
        sum += perlin(p, period) * amp;
        p *= 2.0;
        period *= 2.0;
        amp *= 0.5;
    }
    return sum * 0.5 + 0.5;
}

float remap(float v, float a, float b, float c, float d) { return c + (v - a) / max(b - a, 1e-5) * (d - c); }

[shader("compute")]
[numthreads(4, 4, 4)]
void csShapeNoise(uint3 id : SV_DispatchThreadID)
{
    float size = push.a.x;
    if (any(id >= uint3(size)))
        return;
    float3 uvw = (float3(id) + 0.5) / size;
    float w = worleyFbm(uvw * 4.0, 4.0);
    float p = perlinFbm(uvw * 4.0, 4.0);
    float perlinWorley = saturate(remap(p, 0.0, 1.0, w, 1.0));  // billowy Perlin-Worley
    outNoise.Store(id, float4(perlinWorley, worleyFbm(uvw * 4.0, 4.0), worleyFbm(uvw * 8.0, 8.0), worleyFbm(uvw * 16.0, 16.0)));
}

[shader("compute")]
[numthreads(4, 4, 4)]
void csDetailNoise(uint3 id : SV_DispatchThreadID)
{
    float size = push.a.x;
    if (any(id >= uint3(size)))
        return;
    float3 uvw = (float3(id) + 0.5) / size;
    outNoise.Store(id, float4(worleyFbm(uvw * 2.0, 2.0), worleyFbm(uvw * 4.0, 4.0), worleyFbm(uvw * 8.0, 8.0), 1.0));
}
