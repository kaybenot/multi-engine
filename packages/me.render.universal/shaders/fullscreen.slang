// The engine's built-in full-screen effects (Renderer Features > Full Screen Pass > Effect) and
// the copy used for blits. Each fragment entry point is compiled into its own SPIR-V file
// (build/<Config>/shaders/fullscreen.<entry>.spv). The material block has one value: intensity.
#include "me_fullscreen.slang"

struct MEEffect
{
    float4 p[1];  // x = intensity (0..1)
};
[[vk::binding(1, 0)]] ConstantBuffer<MEEffect> meMaterial;

float intensity() { return saturate(meMaterial.p[0].x); }

[shader("fragment")]
float4 psCopy(MEFullscreenVaryings v) : SV_Target { return meSampleBlitSourceRaw(v.uv); }

[shader("fragment")]
float4 psGrayscale(MEFullscreenVaryings v) : SV_Target
{
    float4 c = meSampleBlitSource(v.uv);
    float l = dot(c.rgb, float3(0.2126, 0.7152, 0.0722));
    return meOutput(lerp(c.rgb, float3(l, l, l), intensity()), c.a);
}

[shader("fragment")]
float4 psInvert(MEFullscreenVaryings v) : SV_Target
{
    // inverting sRGB values looks like most tools do (and keeps HDR images from going negative)
    float4 c = meSampleBlitSourceRaw(v.uv);
    float3 s = meLinearToSRGB(saturate(c.rgb));
    return float4(meSRGBToLinear(lerp(s, 1.0 - s, intensity())), c.a);
}

[shader("fragment")]
float4 psSepia(MEFullscreenVaryings v) : SV_Target
{
    float4 c = meSampleBlitSource(v.uv);
    float3 s = float3(dot(c.rgb, float3(0.393, 0.769, 0.189)), dot(c.rgb, float3(0.349, 0.686, 0.168)), dot(c.rgb, float3(0.272, 0.534, 0.131)));
    return meOutput(lerp(c.rgb, s, intensity()), c.a);
}

[shader("fragment")]
float4 psVignette(MEFullscreenVaryings v) : SV_Target
{
    float4 c = meSampleBlitSource(v.uv);
    float2 d = (v.uv - 0.5) * float2(meFrame.screen.x * meFrame.screen.w, 1.0);
    float fade = smoothstep(0.85, 0.25, length(d) * 1.2);
    return meOutput(c.rgb * lerp(1.0, fade, intensity()), c.a);
}
