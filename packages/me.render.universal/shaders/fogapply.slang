// The fog on what the opaque pass drew (and on the sky, up to the fog's max distance): blended
// as color x transmittance + in-scattering (src Fog.cpp; blend: src ONE, dst SRC_ALPHA).
#define ME_AIR_LIGHT 1  // (me_lighting.slang: the fog takes the light of the place it is in)
#include "me_fog.slang"
#include "me_fog_params.slang"

[[vk::binding(2, 1)]] Sampler2D depthTexture;

struct FogVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
FogVaryings vsFog(uint vertexId : SV_VulkanVertexID)
{
    FogVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 psFog(FogVaryings v) : SV_Target
{
    float depth = ME_LOAD(depthTexture, int3(int2(v.position.xy), 0)).r;
    float2 ndc = v.uv * 2.0 - 1.0;
    float4 near = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_NEAR, 1.0));
    float4 far = mul(meInvViewProjMatrix(), float4(ndc, depth, 1.0));
    float3 nearP = near.xyz / near.w, farP = far.xyz / far.w;
    float3 o = meFogRayOrigin(nearP);
    float3 d = normalize(farP - nearP);
    float distance = meDepthIsFar(depth) ? meFrame.fog2.x : length(farP - o);
    float4 f = meFogAlong(o, d, distance, v.uv * meFrame.fog3.xy, 8);
    return float4(min(f.rgb, 60000.0), f.a);
}
