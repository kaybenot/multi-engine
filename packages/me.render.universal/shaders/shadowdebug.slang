// Debug views of the shadows (the editor's Scene view > draw mode; SceneRenderer::setShadowDebugView):
// a full-screen pass after the opaque objects that tints the picture (docs/design/shadows-gi.md §3.5).
//   1 cascades       the cascade each pixel takes its sun shadow from (green, blue, yellow, red;
//                    gray: beyond the shadows)
//   2 texel density  the cascade's texels on the surfaces (a checker, one square per shadow texel)
//   3 updates        cascades drawn this frame bright, kept from earlier frames (staggered) dark;
//                    pixels lit by a local light whose atlas tile was redrawn this frame magenta
//   4 contact        the contact shadow mask (white lit, black shadowed)
//   5-9 screen-space GI: its light (after the filter / accumulated / raw), visibility, history length
#include "me_fullscreen.slang"
#include "me_lighting.slang"

struct MEShadowDebug
{
    float4 p[2];  // p[0].x = view (1..4); p[1] = 1 per cascade drawn this frame, 0 kept
};
[[vk::binding(1, 0)]] ConstantBuffer<MEShadowDebug> meMaterial;

static const float3 kCascadeColors[4] = { float3(0.2, 0.9, 0.2), float3(0.2, 0.45, 1.0), float3(1.0, 0.9, 0.15), float3(1.0, 0.25, 0.2) };

// The cascade a point takes its shadow from and its uv there (as meMainLightShadow picks it), or -1.
int debugCascade(float3 positionWS, float3 n, out float2 uv)
{
    uv = 0;
    uint count = uint(meFrame.shadowMain.x);
    if (count == 0)
        return -1;
    if (-meWorldToView(positionWS).z >= meFrame.shadowFade.x)
        return -1;
    uint c = meCascadeIndex(positionWS);
    float mapSize = meFrame.shadowFade.w;
    for (; c < count; ++c)
    {
        float4 clip = mul(meCascadeMatrix(c), float4(positionWS, 1));
        float3 ndc = clip.xyz / clip.w;
        uv = ndc.xy * 0.5 + 0.5;
        if (all(uv >= 1.0 / mapSize) && all(uv <= 1.0 - 1.0 / mapSize) && ndc.z <= 1.0)
            return int(c);
    }
    return -1;
}

[shader("fragment")]
float4 psShadowDebug(MEFullscreenVaryings v) : SV_Target
{
    float4 scene = meSampleBlitSourceRaw(v.uv);
    float depth = meSampleSceneDepth(v.uv);
    uint view = uint(meMaterial.p[0].x + 0.5);
    if (meDepthIsFar(depth))
        return scene;
    float3 p = meWorldPositionFromDepth(v.uv, depth);
    float3 n = normalize(cross(ddx(p), ddy(p)));
    if (dot(n, meFrame.cameraPos.xyz - p) < 0)
        n = -n;
    // the scene in gray (pre-exposed: keep its brightness) under the debug colors
    float l = dot(scene.rgb, float3(0.2126, 0.7152, 0.0722));
    float3 base = float3(l, l, l);
    float3 tint = float3(0.5, 0.5, 0.5);
    float amount = 0.6;
    if (view >= 5)
    {
        // screen-space GI (docs/design/ssgi.md §5.4): 5-7 its light for the normal without albedo (after the
        // filter / after accumulation only / the raw trace), 8 its visibility, 9 its history length (red: none)
        if (!meSsgiEnabled())
            return float4(0.3, 0.0, 0.3, 1.0);  // off in this view: magenta
        float4 sh;
        float3 cocgVis, surface;
        if (!meSsgiSample(p, n, false, sh, cocgVis, surface))
            meSsgiSample(p, n, true, sh, cocgVis, surface);  // (a surface with a lightmap: what moving objects change)
        if (view == 8)
            return float4(cocgVis.zzz * 0.6, 1.0);
        if (view == 9)
        {
            float4 clip = meWorldToClip(p);
            float2 suv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
            float frames = meSsgiHistoryFrames(meSsgiNormal.Load(int3(int2(suv * meFrame.ssgi.zw), 0)).z);
            float t = saturate(frames / 16.0);
            return float4(lerp(float3(0.6, 0.05, 0.05), float3(0.05, 0.6, 0.1), t), 1.0);
        }
        return float4(meSsgiIrradiance(sh, cocgVis.xy, n, surface) * meFrame.ssgi.y * 0.5, 1.0);  // (pre-exposed, like the scene)
    }
    if (view == 4)
    {
        float s = meFrame.screenShadows.x > 0.5 ? meScreenShadowMap.SampleLevel(meSkySampler, v.uv, 0).r : 1.0;
        return float4(float3(s, s, s) * 0.6, 1.0);  // mid gray lit, black shadowed (after exposure and tonemapping)
    }
    float2 uv;
    int c = debugCascade(p, n, uv);
    if (view == 1)
    {
        if (c >= 0)
            tint = kCascadeColors[c];
    }
    else if (view == 2)
    {
        if (c >= 0)
        {
            float2 texel = floor(uv * meFrame.shadowFade.w);
            float checker = fmod(texel.x + texel.y, 2.0);
            tint = kCascadeColors[c] * lerp(0.35, 1.0, checker);
        }
    }
    else if (view == 3)
    {
        if (c >= 0)
            tint = kCascadeColors[c] * (meMaterial.p[1][c] > 0.5 ? 1.0 : 0.2);
        // local lights whose tile was redrawn this frame (MEShadowView.params.y)
        if (meLightCount() > meGlobalLightCount())
        {
            uint2 cluster = meClusters[meClusterIndex(p)];
            for (uint i = 0; i < cluster.y; ++i)
            {
                MELight light = meLights[meLightIndices[cluster.x + i]];
                uint first = uint(light.up.w);
                if (first == 0 || !meIsLight(light))
                    continue;
                float3 d = p - light.positionRange.xyz;
                if (dot(d, d) > light.positionRange.w * light.positionRange.w)
                    continue;
                uint tile = first - 1 + (uint(light.colorType.w) != ME_LIGHT_SPOT ? meCubeFace(d) : 0u);
                if (meShadowViews[tile].params.y > 0.5)
                {
                    tint = lerp(tint, float3(1.0, 0.1, 0.9), 0.7);
                    break;
                }
            }
        }
    }
    float3 color = lerp(base, tint * max(l, 0.05 * meFrame.exposure.x), amount);
    return float4(color, scene.a);
}
