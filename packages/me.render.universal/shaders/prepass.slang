// Depth + normals prepass (src/SceneRenderer.cpp): opaque objects with their material's own vertex
// stage (vertex animation, skinning) and this fragment stage, which writes the world-space normal
// for screen-space ambient occlusion and reflections (src/ScreenEffects.cpp). The varyings are
// the first ones of me_graph_main.slang's MEVaryings (same order, same locations).
struct PrepassVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float3 positionOS;
    float3 normalWS;
};

[shader("fragment")]
float4 psPrepass(PrepassVaryings v, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float3 n = normalize(v.normalWS);
    if (!frontFace)
        n = -n;
    return float4(n * 0.5 + 0.5, 1.0);  // (as in the G-buffer's target 1, me_gbuffer.slang: the effects read either)
}
