// The engine's default material with alpha clip (render_bench, render_tests): vertex colors x tint,
// lit, and a leaf-shaped mask from the uv (an ellipse with a notch) that clips the rest — what
// foliage cards do. Written like a compiled shader graph with alpha clip (vsMain, psMain, psShadow).
#include "me_core.slang"

struct SGVertexOut
{
    float3 position;
    float3 normal;
    float3 tangent;
};

SGVertexOut sgVertex(MEGraphInput IN)
{
    SGVertexOut o;
    o.position = IN.positionOS;
    o.normal = IN.normalOS;
    o.tangent = IN.tangentOS;
    return o;
}

struct SGSurface
{
    float3 baseColor;
    float3 normal;
    float metallic;
    float smoothness;
    float3 emission;
    float occlusion;
    float alpha;
    float alphaClip;
};

SGSurface sgSurface(MEGraphInput IN)
{
    SGSurface s;
    s.baseColor = IN.color.rgb;
    s.normal = float3(0, 0, 1);
    s.metallic = 0.0;
    s.smoothness = 0.2;
    s.emission = float3(0, 0, 0);
    s.occlusion = 1.0;
    float2 p = IN.uv0.xy * 2.0 - 1.0;
    float leaf = 1.0 - dot(p * float2(1.0, 1.6), p * float2(1.0, 1.6));  // an ellipse
    leaf -= step(abs(p.x), 0.04) * step(0.5, p.y);                         // a notch at the stem
    s.alpha = leaf > 0.0 ? 1.0 : 0.0;
    s.alphaClip = 0.5;
    return s;
}

#define ME_ALPHA_CLIP 1
#define ME_TWO_SIDED 1
#include "me_graph_main.slang"
