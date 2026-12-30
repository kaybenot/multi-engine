// How smooth the surfaces are that no G-buffer holds (src/ScreenEffects.cpp: recordSmoothness, knownNormals; docs/design/reflections.md, section 8).
//
// Reflections are looked up before the opaque objects are drawn, and the depth prepass does not know their materials. The objects write their
// smoothness into the alpha of the color instead (me_core.slang: meOpaqueAlpha): csSmoothness keeps it, and in the next frame csKnownNormals puts
// it beside the prepass's normals, as the G-buffer has it (alpha = 1 + smoothness). A surface that was not on the screen a frame ago
// counts as too rough for reflections in its first frame; one that does not say how smooth it is keeps the alpha 1 (screenfx.slang csSSR).
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"

struct SmoothnessParams  // (FxParams of screenfx.slang)
{
    float4 invViewProj[4];
    float4 viewProj[4];
    float4 prevViewProj[4];  // last frame, without jitter
    float4 view[4];
    float4 camera;
    float4 target;   // xy = the size of the kept smoothness (half the resolution), zw = 1 / size
    float4 source;   // xy = full resolution, zw = 1 / size
    float4 params0;  // x = 1 there are motion vectors
    float4 params1;  // csKnownNormals: xy = the size of what it writes, zw = 1 / size
};
[[vk::binding(0, 0)]] ConstantBuffer<SmoothnessParams> sp;
[[vk::binding(1, 0)]] Texture2D<float4> tex0;  // the depth buffer; csSmoothness: the camera's color
[[vk::binding(2, 0)]] Texture2D<float4> tex1;  // normals; csSmoothness: mip 0 of the depth pyramid
[[vk::binding(3, 0)]] Texture2D<float4> last;
[[vk::binding(4, 0)]] Texture2D<float4> motion;
[[vk::binding(11, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;

float4x4 spColumns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}

// x = the smoothness, at least 0.004, or 0 where the surface does not say it; y = its view depth
[shader("compute")]
[numthreads(8, 8, 1)]
void csSmoothness(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.target.xy)))
        return;
    const int2 pixel = min(int2(id.xy) * 2 + 1, int2(sp.source.xy) - 1);
    const float a = tex0.Load(int3(pixel, 0)).a;
    outImage.Store(id.xy, float4(a > 1.9 ? clamp(a - 2.0, 0.004, 1.0) : 0.0, tex1.Load(int3(pixel, 0)).r, 0, 0));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csKnownNormals(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sp.params1.xy)))
        return;
    // (reflections are looked up for one pixel of 2 x 2 or 4 x 4, and only that one's normal is asked for)
    const int2 pixel = int2(clamp((float2(id.xy) + 0.5) * sp.params1.zw, 0.0, 0.9999) * sp.source.xy);
    float4 normal = tex1.Load(int3(pixel, 0));
    const float depth = tex0.Load(int3(pixel, 0)).r;
    if (meDepthIsFar(depth) || normal.a <= 0.5 || normal.a > 1.0)  // the sky, or a surface of the G-buffer
    {
        outImage.Store(id.xy, normal);
        return;
    }
    const float2 uv = (float2(pixel) + 0.5) * sp.source.zw;
    float4 p = mul(spColumns(sp.invViewProj), float4(uv * 2.0 - 1.0, depth, 1.0));
    p /= p.w;
    float before;
    float2 there = meScreenPrevUv(p.xyz, spColumns(sp.prevViewProj), before);
    float beforeMoved = before;
    if (sp.params0.x > 0.5)
    {
        const float2 moved = uv - motion.Load(int3(pixel, 0)).xy;
        if (length((moved - there) * sp.source.xy) > 1.0)  // (what moved by itself was at another depth, or at the same one if the camera rides along)
            beforeMoved = mul(spColumns(sp.viewProj), float4(p.xyz, 1.0)).w;
        there = moved;
    }
    int2 from;
    float4 weights;
    meScreenBilinear(there, sp.target.xy, from, weights);
    const float tolerance = 0.03 + 0.03 * before;
    float best = 0.0, smoothness = 0.0;
    // the nearest of the texels around that show the same surface, else of the next ones
    for (int ring = 0; ring < 2 && best <= 0.0; ++ring)
        for (int i = 0; i < 4; ++i)
        {
            const int2 t = clamp(from + (ring == 0 ? ME_SCREEN_TAP[i] : ME_SCREEN_TAP[i] * 5 - 2), int2(0, 0), int2(sp.target.xy) - 1);
            const float2 kept = last.Load(int3(t, 0)).xy;
            const float w = weights[i] + 0.001;
            if (w > best && min(abs(kept.y - before), abs(kept.y - beforeMoved)) < tolerance * (ring == 0 ? 1.0 : 2.0))
            {
                best = w;
                smoothness = kept.x;
            }
        }
    normal.a = 1.0 + (best > 0.0 ? smoothness : 0.004);
    outImage.Store(id.xy, normal);
}
