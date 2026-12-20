// The engine's ghost material: a see-through copy of a mesh (Animation Studio's onion skin and lead-in poses,
// docs/design/animation-studio.md). Unlit, the entity's tint as the color, its alpha as the opacity, brighter at the
// silhouette (a rim) so overlapping ghosts stay readable. Transparent (sorted, blended, no depth writes); skinned
// meshes are skinned like any other material, so each ghost shows its own pose.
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
    float3 n = normalize(IN.normalWS);
    float facing = saturate(abs(dot(n, IN.viewDirWS)));
    float rim = pow(1.0 - facing, 2.0);
    float4 tint = IN.instance.tint;  // linear tint and opacity
    SGSurface s;
    s.baseColor = tint.rgb * (0.55 + 0.9 * rim);
    s.normal = float3(0, 0, 1);
    s.metallic = 0.0;
    s.smoothness = 0.0;
    s.emission = float3(0, 0, 0);
    s.occlusion = 1.0;
    s.alpha = saturate(tint.a * (0.6 + 0.8 * rim));
    s.alphaClip = 0.0;
    return s;
}

#define ME_UNLIT 1
#define ME_TRANSPARENT 1
#include "me_graph_main.slang"
