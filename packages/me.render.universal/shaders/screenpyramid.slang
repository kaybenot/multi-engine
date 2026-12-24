// The depth pyramid of the screen-space effects (src/ScreenEffects.cpp: recordDepthPyramid,
// docs/design/ssgi.md §3.1): linear view depth (m) in R32F, mip 0 at full resolution, a texel of mip k is
// the depth of full-resolution pixel (texel x 2^k): an exact point on a surface (a minimum read at the
// texel center would lift points above surfaces seen at a grazing angle: false occlusion). Two dispatches
// on every tier (WebGPU allows 4 storage
// textures per stage): mips 0-3 from the depth buffer, then mips 4-7 from mip 3.
// Screen pass layout (ScreenEffects::screenSet): binding 0 parameters, 1-8 textures, 9-10 samplers,
// 11-14 storage images.
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"

struct PyramidParams
{
    float4 depthToEye;  // raw depth -> view depth (meScreenEyeDepth)
    float4 size;        // xy = size of the source (the depth buffer, or mip 3), z = 1: the source is raw depth
};
[[vk::binding(0, 0)]] ConstantBuffer<PyramidParams> pp;
[[vk::binding(1, 0)]] Texture2D<float4> source;  // the depth buffer (raw), or mip 3 of the pyramid (linear)
[[vk::binding(11, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip0;
[[vk::binding(12, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip1;
[[vk::binding(13, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip2;
[[vk::binding(14, 0)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture2D)<float> outMip3;

groupshared float gsDepth[8][8];

// One group: 16 x 16 texels of the source -> 16 x 16, 8 x 8, 4 x 4, 2 x 2 texels of the four mips it writes.
// fromRaw: the source is the depth buffer (mip 0 = its linear depth); else the source is already a mip
// of the pyramid and the first output is its 2 x 2 minimum.
void reduce(uint2 group, uint2 thread, bool fromRaw)
{
    int2 sourceSize = int2(pp.size.xy);
    int2 base = int2(group) * 16 + int2(thread) * 2;
    float d[4];
    for (int i = 0; i < 4; ++i)
    {
        int2 p = base + ME_SCREEN_TAP[i];
        float v = source.Load(int3(min(p, sourceSize - 1), 0)).r;
        if (fromRaw)
        {
            v = meDepthIsFar(v) ? ME_SCREEN_SKY_DEPTH : min(meScreenEyeDepth(v, pp.depthToEye), ME_SCREEN_SKY_DEPTH);
            if (all(p < sourceSize))
                outMip0.Store(uint2(p), v);
        }
        d[i] = v;
    }
    float m = d[0];  // the top-left pixel of the block (an exact point on a surface, see the header)
    // fromRaw: this 2 x 2 minimum is mip 1; otherwise it is the first output (the next mip of the source)
    int2 size1 = max(sourceSize >> 1, 1);
    int2 p1 = int2(group) * 8 + int2(thread);
    if (all(p1 < size1))
    {
        if (fromRaw)
            outMip1.Store(uint2(p1), m);
        else
            outMip0.Store(uint2(p1), m);
    }
    gsDepth[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    float m2 = 0.0;
    if (all(thread < 4))
    {
        uint2 s = thread * 2;
        m2 = gsDepth[s.y][s.x];
        int2 p2 = int2(group) * 4 + int2(thread);
        if (all(p2 < max(sourceSize >> 2, 1)))
        {
            if (fromRaw)
                outMip2.Store(uint2(p2), m2);
            else
                outMip1.Store(uint2(p2), m2);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 4))
        gsDepth[thread.y][thread.x] = m2;
    GroupMemoryBarrierWithGroupSync();
    float m3 = 0.0;
    if (all(thread < 2))
    {
        uint2 s = thread * 2;
        m3 = gsDepth[s.y][s.x];
        int2 p3 = int2(group) * 2 + int2(thread);
        if (all(p3 < max(sourceSize >> 3, 1)))
        {
            if (fromRaw)
                outMip3.Store(uint2(p3), m3);
            else
                outMip2.Store(uint2(p3), m3);
        }
    }
    if (fromRaw)
        return;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
        gsDepth[thread.y][thread.x] = m3;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread == 0))
    {
        float m4 = gsDepth[0][0];
        if (all(int2(group) < max(sourceSize >> 4, 1)))
            outMip3.Store(group, m4);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDepthPyramid0(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    reduce(group.xy, thread.xy, true);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDepthPyramid1(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    reduce(group.xy, thread.xy, false);
}
