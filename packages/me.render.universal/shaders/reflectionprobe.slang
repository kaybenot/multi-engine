// Reflection probes (src/ReflectionProbes.cpp, docs/design/reflection-probes.md): from the pictures of six cameras to a
// cube prefiltered for rough reflections. Values are nits x 0.001 (kReflectionProbeScale), premultiplied by alpha: how
// much of the texel something stands in front of the sky.
#include "me_tier.slang"
#include "me_depth.slang"

[[vk::binding(1, 0)]] Sampler2D tex0;    // the camera's color (HDR, linear, pre-exposed)
[[vk::binding(2, 0)]] Sampler2D tex1;    // its depth
[[vk::binding(4, 0)]] SamplerCube cube;  // what is filtered
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2DArray)<float4> outArray;

struct ProbePush
{
    float4 a;
    float4 b;
};
[[vk::push_constant]] ConstantBuffer<ProbePush> push;

static const float PI = 3.14159265358979;

// Direction of a cube texel (face order +X, -X, +Y, -Y, +Z, -Z; Vulkan conventions).
float3 cubeDir(uint face, float2 uv)
{
    float2 c = uv * 2.0 - 1.0;
    float3 d;
    if (face == 0) d = float3(1, -c.y, -c.x);
    else if (face == 1) d = float3(-1, -c.y, c.x);
    else if (face == 2) d = float3(c.x, 1, c.y);
    else if (face == 3) d = float3(c.x, -1, -c.y);
    else if (face == 4) d = float3(c.x, -c.y, 1);
    else d = float3(-c.x, -c.y, -1);
    return normalize(d);
}

// A camera's picture into a side of the cube: a.x = side, a.y = pixels along a side, a.z = pixels of the picture per
// pixel of the cube, a.w = from its pre-exposure to the cube's scale. The picture is mirrored: a cube is seen from inside.
[shader("compute")]
[numthreads(8, 8, 1)]
void csProbeFace(uint3 id : SV_DispatchThreadID)
{
    int size = int(push.a.y), scale = int(push.a.z);
    if (int(id.x) >= size || int(id.y) >= size)
        return;
    float4 sum = 0;
    for (int y = 0; y < scale; ++y)
        for (int x = 0; x < scale; ++x)
        {
            int2 p = int2((size - 1 - int(id.x)) * scale + x, int(id.y) * scale + y);
            if (meDepthIsFar(ME_LOAD(tex1, int3(p, 0)).r))
                continue;
            float3 c = max(ME_LOAD(tex0, int3(p, 0)).rgb * push.a.w, 0.0);
            c = select(isfinite(c), c, 0.0);
            sum += float4(min(c, 60000.0), 1.0);
        }
    outArray.Store(uint3(id.xy, uint(push.a.x)), sum / float(scale * scale));
}

// The next smaller mip: a.x = its size. `cube` shows the mip before it alone.
[shader("compute")]
[numthreads(8, 8, 1)]
void csProbeMip(uint3 id : SV_DispatchThreadID)
{
    uint size = uint(push.a.x);
    if (id.x >= size || id.y >= size)
        return;
    // (the middle of four texels: their average)
    outArray.Store(id, cube.SampleLevel(cubeDir(id.z, (float2(id.xy) + 0.5) / size), 0));
}

float radicalInverse(uint b)
{
    b = (b << 16u) | (b >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return float(b) * 2.3283064365386963e-10;
}

// One prefiltered mip (GGX, filtered importance sampling: wide lobes read blurrier mips): a.x = roughness, a.y = its size,
// a.z = size of the cube it is made from, a.w = that cube's mips.
[shader("compute")]
[numthreads(8, 8, 1)]
void csProbePrefilter(uint3 id : SV_DispatchThreadID)
{
    uint size = uint(push.a.y);
    if (id.x >= size || id.y >= size)
        return;
    float3 n = cubeDir(id.z, (float2(id.xy) + 0.5) / size);
    float a = push.a.x * push.a.x;
    float3 up = abs(n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 tx = normalize(cross(up, n));
    float3 ty = cross(n, tx);
    const uint kSamples = 64;
    float4 sum = 0;
    float weight = 0;
    float saTexel = 4.0 * PI / (6.0 * push.a.z * push.a.z);
    for (uint i = 0; i < kSamples; ++i)
    {
        float2 xi = float2((float(i) + 0.5) / kSamples, radicalInverse(i));
        float phi = 2.0 * PI * xi.x;
        float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
        float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
        float3 h = tx * (sinTheta * cos(phi)) + ty * (sinTheta * sin(phi)) + n * cosTheta;
        float3 l = 2.0 * dot(n, h) * h - n;
        float ndl = dot(n, l);
        if (ndl <= 0)
            continue;
        float d = (a * a - 1.0) * cosTheta * cosTheta + 1.0;
        float pdf = (a * a) / (PI * d * d) * 0.25;
        float mip = clamp(0.5 * log2(1.0 / (kSamples * pdf + 1e-4) / saTexel) + 1.0, 0.0, push.a.w - 1.0);
        sum += cube.SampleLevel(l, mip) * ndl;
        weight += ndl;
    }
    outArray.Store(id, sum / max(weight, 1e-4));
}
