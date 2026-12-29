// How bloom makes a picture smaller: its own first step (post.slang) and the average it gets with temporal anti-aliasing (taa.slang)
// must take the same pixels.
#pragma once

// 13-tap downsample (Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare").
float3 downsample13(Sampler2D src, float2 uv, float2 texel)
{
    float3 a = src.SampleLevel(uv + texel * float2(-2, -2), 0).rgb;
    float3 b = src.SampleLevel(uv + texel * float2(0, -2), 0).rgb;
    float3 c = src.SampleLevel(uv + texel * float2(2, -2), 0).rgb;
    float3 d = src.SampleLevel(uv + texel * float2(-1, -1), 0).rgb;
    float3 e = src.SampleLevel(uv + texel * float2(1, -1), 0).rgb;
    float3 f = src.SampleLevel(uv + texel * float2(-2, 0), 0).rgb;
    float3 g = src.SampleLevel(uv, 0).rgb;
    float3 h = src.SampleLevel(uv + texel * float2(2, 0), 0).rgb;
    float3 i = src.SampleLevel(uv + texel * float2(-1, 1), 0).rgb;
    float3 j = src.SampleLevel(uv + texel * float2(1, 1), 0).rgb;
    float3 k = src.SampleLevel(uv + texel * float2(-2, 2), 0).rgb;
    float3 l = src.SampleLevel(uv + texel * float2(0, 2), 0).rgb;
    float3 m = src.SampleLevel(uv + texel * float2(2, 2), 0).rgb;
    return (d + e + i + j) * 0.125 + (a + b + f + g) * 0.03125 + (b + c + g + h) * 0.03125 + (f + g + k + l) * 0.03125 +
           (g + h + l + m) * 0.03125;
}

float3 downsample4(Sampler2D src, float2 uv, float2 texel)
{
    return (src.SampleLevel(uv + texel * float2(-1, -1), 0).rgb + src.SampleLevel(uv + texel * float2(1, -1), 0).rgb +
            src.SampleLevel(uv + texel * float2(-1, 1), 0).rgb + src.SampleLevel(uv + texel * float2(1, 1), 0).rgb) * 0.25;
}
