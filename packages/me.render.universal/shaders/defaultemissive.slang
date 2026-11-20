// The engine's default material, glowing (render_tests): vertex colors x tint as emission, no other
// light — a lamp shade or a screen, what lights its surroundings through screen-space GI only.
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
    s.baseColor = float3(0, 0, 0);
    s.normal = float3(0, 0, 1);
    s.metallic = 0.0;
    s.smoothness = 0.0;
    s.emission = IN.color.rgb * IN.color.a * 8.0;  // the tint's alpha: brightness (0..1)
    s.occlusion = 1.0;
    s.alpha = 1.0;
    s.alphaClip = 0.5;
    return s;
}

#include "me_graph_main.slang"
