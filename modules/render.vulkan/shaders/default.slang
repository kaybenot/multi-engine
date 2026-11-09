// The engine's default material: entities without a material (vertex colors x tint, lit).
// Written like a compiled shader graph (same entry points, same bindings), so the default
// material and shader graphs look the same under the same light.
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
    s.smoothness = 0.25;
    s.emission = float3(0, 0, 0);
    s.occlusion = 1.0;
    s.alpha = IN.color.a;
    s.alphaClip = 0.5;
    return s;
}

#define ME_TWO_SIDED 1
#include "me_graph_main.slang"
