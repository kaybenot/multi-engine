// The engine's error material: what a Model draws with when its material is missing (cleared, the
// asset is gone, is not a material, or its shader did not compile) and what a mesh that could not
// be loaded is drawn with. A magenta and black checker in world space (cells of 0.5 m, so it reads
// the same near and far), unlit (an unlit color of 1 shows as itself whatever the exposure), with
// the entry points and bindings of a compiled shader graph, so it has every variant a material has:
// depth prepass, shadows (it casts them like any opaque surface), MSAA, motion vectors.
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
    // nudged along the normal: a face lying exactly on a cell border does not shimmer between the colors
    float3 p = floor((IN.positionWS + IN.normalWS * 0.01) / 0.5);
    float check = frac((p.x + p.y + p.z) * 0.5) * 2.0;  // 0 or 1
    SGSurface s;
    s.baseColor = lerp(float3(0.02, 0.0, 0.02), float3(1.0, 0.0, 1.0), check);
    s.normal = float3(0, 0, 1);
    s.metallic = 0.0;
    s.smoothness = 0.0;
    s.emission = float3(0, 0, 0);
    s.occlusion = 1.0;
    s.alpha = 1.0;
    s.alphaClip = 0.5;
    return s;
}

#define ME_UNLIT 1
#define ME_TWO_SIDED 1
#include "me_graph_main.slang"
