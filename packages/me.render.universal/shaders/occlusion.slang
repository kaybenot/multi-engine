// The occlusion pyramid (src/ScreenEffects.cpp: recordOcclusionPyramid, docs/design/gpu-driven.md): the farthest raw
// depth of every block of pixels, for the culling of hidden instances (culling.slang). A texel of mip k covers exactly
// the pixels [x, x + 1) * 2^(k+1): the texture's sizes are powers of two at least half the screen's, and only the part
// over the screen is written and read. (Not the pyramid of screenpyramid.slang, whose texels are exact points.)
// Four mips per dispatch: mips 0-3 from the depth buffer, then four at a time from the last one written.
// Screen pass layout (ScreenEffects::screenSet): binding 0 parameters, 1-8 textures, 11-14 storage images.
#include "me_tier.slang"
#include "me_depth.slang"

struct OcclusionParams
{
    float4 size;  // xy: the source in pixels (the depth buffer), or the part of the source mip over the screen; z: samples
};
[[vk::binding(0, 0)]] ConstantBuffer<OcclusionParams> op;
[[vk::binding(1, 0)]] Texture2D<float4> source;
[[vk::binding(2, 0)]] Texture2DMS<float4> sourceMS;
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
void reduceFarthest(uint2 group, uint2 thread, float v)
{
    outMip0.Store(group * 8 + thread, v);
    gsFarthest[thread.y][thread.x] = v;
    GroupMemoryBarrierWithGroupSync();
    float m = 0.0;
    if (all(thread < 4))
    {
        m = farthest4(thread * 2);
        outMip1.Store(group * 4 + thread, m);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 4))
        gsFarthest[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
    {
        m = farthest4(thread * 2);
        outMip2.Store(group * 2 + thread, m);
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
        gsFarthest[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread == 0))
        outMip3.Store(group, farthest4(uint2(0, 0)));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csOcclusionPyramid(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    const int2 last = int2(op.size.xy) - 1;
    const int2 base = int2(group.xy * 16 + thread.xy * 2);
    float v = ME_DEPTH_NEAR;
    for (int i = 0; i < 4; ++i)
        v = meDepthFarther(v, source.Load(int3(min(base + int2(i & 1, i >> 1), last), 0)).r);
    reduceFarthest(group.xy, thread.xy, v);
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
    reduceFarthest(group.xy, thread.xy, v);
}
