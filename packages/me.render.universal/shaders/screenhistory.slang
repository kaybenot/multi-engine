// The color history of the screen-space effects (src/ScreenEffects.cpp: recordColorHistory,
// docs/design/ssgi.md §3.2): this frame's opaque scene + sky (before the air, fog, water and
// transparent surfaces) for the next frame's reflections and global illumination. RGBA16F: rgb = the
// pre-exposed color, a = the linear view depth of the pixel (what tells the next frame a hole in the
// history from a surface). Mips: rgb averaged (prefiltered radiance for far samples), a = the top-left
// depth. The picture behind glass (recordSceneBehind, docs/design/material-types.md) is made the same way, from the camera
// image as it is then and the depth buffer. Two dispatches like the depth pyramid: mips 0-3 from the image, then mips 4-7 from mip 3.
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"

struct HistoryParams
{
    float4 size;        // xy = size of the source (the camera image, or mip 3), z = 1: `pyramid` is the raw depth buffer
    float4 depthToEye;  // raw depth -> view depth (meScreenEyeDepth)
};
[[vk::binding(0, 0)]] ConstantBuffer<HistoryParams> hp;
[[vk::binding(1, 0)]] Texture2D<float4> source;   // the camera's HDR image, or mip 3 of the history
[[vk::binding(2, 0)]] Texture2D<float4> pyramid;  // mip 0 of the depth pyramid, or the depth buffer (first dispatch)
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outMip0;
[[vk::binding(12, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outMip1;
[[vk::binding(13, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outMip2;
[[vk::binding(14, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outMip3;

groupshared float4 gsTexel[8][8];

float4 combine(float4 a, float4 b, float4 c, float4 d)
{
    return float4((a.rgb + b.rgb + c.rgb + d.rgb) * 0.25, a.a);  // depth: the top-left pixel, like the depth pyramid
}

void reduce(uint2 group, uint2 thread, bool fromImage)
{
    int2 sourceSize = int2(hp.size.xy);
    int2 base = int2(group) * 16 + int2(thread) * 2;
    float4 t[4];
    for (int i = 0; i < 4; ++i)
    {
        int2 p = min(base + ME_SCREEN_TAP[i], sourceSize - 1);
        float4 v = source.Load(int3(p, 0));
        if (fromImage)
        {
            // NaN / inf from a broken material must not spread through the mips and the next frame's lighting
            v.rgb = clamp(v.rgb, 0.0, 60000.0);
            v.rgb = any(isnan(v.rgb)) ? float3(0, 0, 0) : v.rgb;
            float depth = pyramid.Load(int3(p, 0)).r;
            if (hp.size.z > 0.5)
                depth = meDepthIsFar(depth) ? ME_SCREEN_SKY_DEPTH : meScreenEyeDepth(depth, hp.depthToEye);
            v.a = min(depth, ME_SCREEN_SKY_DEPTH);
            if (all(base + ME_SCREEN_TAP[i] < sourceSize))
                outMip0.Store(uint2(base + ME_SCREEN_TAP[i]), v);
        }
        t[i] = v;
    }
    float4 m = combine(t[0], t[1], t[2], t[3]);
    int2 p1 = int2(group) * 8 + int2(thread);
    if (all(p1 < max(sourceSize >> 1, 1)))
    {
        if (fromImage)
            outMip1.Store(uint2(p1), m);
        else
            outMip0.Store(uint2(p1), m);
    }
    gsTexel[thread.y][thread.x] = m;
    GroupMemoryBarrierWithGroupSync();
    float4 m2 = 0;
    if (all(thread < 4))
    {
        uint2 s = thread * 2;
        m2 = combine(gsTexel[s.y][s.x], gsTexel[s.y][s.x + 1], gsTexel[s.y + 1][s.x], gsTexel[s.y + 1][s.x + 1]);
        int2 p2 = int2(group) * 4 + int2(thread);
        if (all(p2 < max(sourceSize >> 2, 1)))
        {
            if (fromImage)
                outMip2.Store(uint2(p2), m2);
            else
                outMip1.Store(uint2(p2), m2);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 4))
        gsTexel[thread.y][thread.x] = m2;
    GroupMemoryBarrierWithGroupSync();
    float4 m3 = 0;
    if (all(thread < 2))
    {
        uint2 s = thread * 2;
        m3 = combine(gsTexel[s.y][s.x], gsTexel[s.y][s.x + 1], gsTexel[s.y + 1][s.x], gsTexel[s.y + 1][s.x + 1]);
        int2 p3 = int2(group) * 2 + int2(thread);
        if (all(p3 < max(sourceSize >> 3, 1)))
        {
            if (fromImage)
                outMip3.Store(uint2(p3), m3);
            else
                outMip2.Store(uint2(p3), m3);
        }
    }
    if (fromImage)
        return;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread < 2))
        gsTexel[thread.y][thread.x] = m3;
    GroupMemoryBarrierWithGroupSync();
    if (all(thread == 0))
    {
        float4 m4 = combine(gsTexel[0][0], gsTexel[0][1], gsTexel[1][0], gsTexel[1][1]);
        if (all(int2(group) < max(sourceSize >> 4, 1)))
            outMip3.Store(group, m4);
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csColorHistory0(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    reduce(group.xy, thread.xy, true);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csColorHistory1(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    reduce(group.xy, thread.xy, false);
}
