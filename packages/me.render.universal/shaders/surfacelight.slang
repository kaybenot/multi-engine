// The pass "Surface Lights" (src/SceneRenderer.cpp): which light record every pixel's object brings along, for the passes
// that see only the screen: the deferred lighting, screen-space GI, the editor's "Light Sources" view. Drawn over
// the finished depth with each material's own vertex stage and this fragment stage, only when an object has a record.
// The varyings are the first ones of me_graph_main.slang's MEVaryings (same order, same locations).
#include "me_core.slang"
#include "me_lighting.slang"

struct SurfaceLightVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float3 positionOS;
    float3 normalWS;
    nointerpolation uint3 instLight;
    float2 lightUv;
};

[shader("fragment")]
uint4 psSurfaceLight(SurfaceLightVaryings v) : SV_Target
{
    return meEncodeBaseLight(meObjectBaseLight(v.instLight.x, v.lightUv, normalize(v.normalWS)));
}

// ------------------------------------------------------------------------------ the editor's view
// Where every surface takes its base light from, as a color over the gray picture
// (SceneRenderer::ShadowDebugView::LightSources). Set 1: the screen pass layout (ScreenEffects::screenSet).
[[vk::binding(1, 1)]] Texture2D<float4> sceneColor;
[[vk::binding(2, 1)]] Texture2D<float4> sceneDepth;
[[vk::binding(3, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> surfaceLights;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> viewOut;

// The colors of the sources (ME_BASE_*); the editor's legend has the same ones.
static const float3 kSourceColors[4] = { float3(0.25, 0.55, 1.0), float3(0.2, 0.85, 0.35), float3(0.95, 0.85, 0.2), float3(0.75, 0.45, 1.0) };
static const float3 kWaitsColor = float3(1.0, 0.55, 0.1);  // marked for baking, not baked yet

[shader("compute")]
[numthreads(8, 8, 1)]
void csLightSources(uint3 id : SV_DispatchThreadID)
{
    uint2 size = uint2(meFrame.screen.xy);
    if (any(id.xy >= size))
        return;
    int3 p = int3(int2(id.xy), 0);
    float4 scene = sceneColor.Load(p);
    float depth = sceneDepth.Load(p).r;
    if (meDepthIsFar(depth))
    {
        viewOut.Store(id.xy, scene);
        return;
    }
    MEBaseLight b = meNoBaseLight();
    if (meSurfaceLightsDrawn())
        b = meDecodeBaseLight(surfaceLights.Load(p));
    float3 positionWS = meWorldPositionFromDepth((float2(id.xy) + 0.5) * meFrame.screen.zw, depth);
    float3 color = kSourceColors[min(meBaseSource(b, positionWS), 3u)];
    // waits for a bake: stripes of its color over what lights it until then
    if ((b.object & ME_BASE_WAITS) != 0u && ((id.x + id.y) / 6u) % 2u == 0u)
        color = kWaitsColor;
    float l = dot(scene.rgb, float3(0.2126, 0.7152, 0.0722));
    l = l / (1.0 + l);  // (sunlit surfaces keep their color)
    viewOut.Store(id.xy, float4(lerp(float3(l, l, l), color * (0.25 + l), 0.65), scene.a));
}
