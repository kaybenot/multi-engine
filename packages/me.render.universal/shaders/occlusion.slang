// The occlusion pyramid (src/ScreenEffects.cpp: recordOcclusionPyramid, docs/design/gpu-driven.md): the farthest raw
// depth of every block of pixels, for the culling of hidden instances (culling.slang). A texel of mip k covers exactly
// the pixels [x, x + 1) * 2^(k+1): the texture's sizes are powers of two at least half the screen's, and only the part
// over the screen is written and read. (Not the pyramid of screenpyramid.slang, whose texels are exact points.)
// Four mips per dispatch: mips 0-3 from the depth buffer, then four at a time from the last one written.
//
// The cascades of the main light have one pyramid together, a square part of it per cascade (csShadowPyramid): a quarter of
// the shadow map's size, and as reversed depth, so that the same test reads it. The tiles of local lights have one with the
// layout of their atlas.
// Screen pass layout (ScreenEffects::screenSet): binding 0 parameters, 1-8 textures, 11-14 storage images.
#include "me_tier.slang"
#include "me_depth.slang"

static const uint ME_PYRAMID_PARTS = 64;  // (ScreenEffects::kPyramidParts)
struct OcclusionParams
{
    float4 size;  // xy: the source in pixels (the depth buffer), or the part of the source mip over the screen; z: samples, w: texels a side of the view's part of the first mip written
    float4 places[ME_PYRAMID_PARTS]; // per layer of groups (parts of one size): xy: where that part starts in the source, zw: where the first mip written starts (both 0 but for shadow maps)
};
[[vk::binding(0, 0)]] ConstantBuffer<OcclusionParams> op;
[[vk::binding(1, 0)]] Texture2D<float4> source;
[[vk::binding(2, 0)]] Texture2DMS<float4> sourceMS;
#if !ME_TIER_COMPAT
[[vk::binding(10, 0)]] SamplerState pointSampler;
#endif
[[vk::binding(11, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip0;
[[vk::binding(12, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip1;
[[vk::binding(13, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip2;
[[vk::binding(14, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip3;

groupshared float gsFarthest[8][8];

float farthest4(uint2 s)
{
    return meDepthFarther(meDepthFarther(gsFarthest[s.y][s.x], gsFarthest[s.y][s.x + 1]), meDepthFarther(gsFarthest[s.y + 1][s.x], gsFarthest[s.y + 1][s.x + 1]));
}

// One group: 16 x 16 texels of the source -> 8 x 8, 4 x 4, 2 x 2 and 1 texel of the four mips. `v`: the thread's 2 x 2.
void reduceFarthest(uint3 at, uint2 thread, float v)
{
    const uint2 group = at.xy;
    const uint2 place = uint2(op.places[at.z].zw);
    const uint side = uint(op.size.w);  // (nothing into the part of the next cascade)
    if (all(group * 8 + thread < side))
        outMip0.Store(place + group * 8 + thread, v);
    gsFarthest[thread.y][thread.x] = v;
    GroupMemoryBarrierWithGroupSync();
    float m = 0.0;
    if (all(thread < 4))
    {
        m = farthest4(thread * 2);
        if (all(group * 4 + thread < side / 2))
            outMip1.Store(place / 2 + group * 4 + thread, m);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 4))
        gsFarthest[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
    {
        m = farthest4(thread * 2);
        if (all(group * 2 + thread < side / 4))
            outMip2.Store(place / 4 + group * 2 + thread, m);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
        gsFarthest[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread == 0) && all(group < side / 8))
        outMip3.Store(place / 8 + group, farthest4(uint2(0, 0)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csOcclusionPyramid(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const int2 last = int2(op.size.xy) - 1;
    const int2 base = int2(group.xy * 16 + thread.xy * 2), from = int2(op.places[group.z].xy);
    float v = ME_DEPTH_NEAR;
    for (int i = 0; i < 4; ++i)
        v = meDepthFarther(v, source.Load(int3(from + min(base + int2(i & 1, i >> 1), last), 0)).r);
    reduceFarthest(group, thread.xy, v);
}

// The first dispatch of a cascade or an atlas tile: 4 x 4 texels of the shadow map (0 at the light, 1 far from it) per texel. (Read four at a
// time: the pyramid took longer than drawing the shadows it saves on.)
[shader("compute")]
[numthreads(8, 8, 1)]
#if !ME_TIER_COMPAT
[require(spirv, spvImageGatherExtended)]  // (what slangc wants to be told about GatherRed; the SPIR-V needs nothing beyond Shader)
#endif
void csShadowPyramid(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const int2 last = int2(op.size.xy) - 1;
    const int2 base = int2(group.xy * 32 + thread.xy * 4), from = int2(op.places[group.z].xy);
    float farthest = 0.0;
#if !ME_TIER_COMPAT
    [branch]
    if (all(base + 3 <= last))
    {
        float2 size;
        source.GetDimensions(size.x, size.y);
        for (int k = 0; k < 4; ++k)
        {
            const float4 d = source.GatherRed(pointSampler, float2(from + base + int2(k & 1, k >> 1) * 2 + 1) / size);
            farthest = max(farthest, max(max(d.x, d.y), max(d.z, d.w)));
        }
    }
    else  // (the edge of a part whose size is no multiple of 4)
#endif
    for (int i = 0; i < 16; ++i)
        farthest = max(farthest, source.Load(int3(from + min(base + int2(i & 3, i >> 2), last), 0)).r);
    reduceFarthest(group, thread.xy, 1.0 - farthest);
}

// The first dispatch with MSAA: the farthest sample of every pixel.
[shader("compute")]
[numthreads(8, 8, 1)]
void csOcclusionPyramidMS(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const int2 last = int2(op.size.xy) - 1;
    const int2 base = int2(group.xy * 16 + thread.xy * 2);
    const int samples = int(op.size.z);
    float v = ME_DEPTH_NEAR;
    for (int i = 0; i < 4; ++i)
        for (int s = 0; s < samples; ++s)
            v = meDepthFarther(v, sourceMS.Load(min(base + int2(i & 1, i >> 1), last), s).r);
    reduceFarthest(group, thread.xy, v);
}
