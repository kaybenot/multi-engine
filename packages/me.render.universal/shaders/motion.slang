// Motion vectors of moving objects (SceneRenderer, "Object Motion" pass): drawn over the camera
// motion (taa.slang: csCameraMotion) where the depth matches, for entities whose transform changed
// since the last frame. Output: RG16F, current - previous position in uv units.
#include "me_core.slang"

struct MotionInput
{
    [[vk::location(0)]] float3 position;
    [[vk::location(4)]] float4 positionYaw;    // this frame's instance
    [[vk::location(5)]] float4 scalePitch;
    [[vk::location(7)]] float4 rollHighlight;
    [[vk::location(10)]] float4 prevPositionYaw;  // last frame's (binding 3)
    [[vk::location(11)]] float4 prevScalePitch;
    [[vk::location(13)]] float4 prevRollHighlight;
};

struct MotionVaryings
{
    float4 position : SV_Position;
    float4 current;
    float4 previous;
};

MEInstance instanceOf(float4 positionYaw, float4 scalePitch, float4 rollHighlight)
{
    MEInstance o;
    o.position = positionYaw.xyz;
    o.yaw = positionYaw.w;
    o.scale = scalePitch.xyz;
    o.pitch = scalePitch.w;
    o.tint = float4(1, 1, 1, 1);
    o.roll = rollHighlight.x;
    o.highlight = 0;
    return o;
}

[shader("vertex")]
MotionVaryings vsMotion(MotionInput input)
{
    MEInstance cur = instanceOf(input.positionYaw, input.scalePitch, input.rollHighlight);
    MEInstance prev = instanceOf(input.prevPositionYaw, input.prevScalePitch, input.prevRollHighlight);
    float3 ws = meObjectToWorld(cur, input.position);
    float3 prevWs = meObjectToWorld(prev, input.position);
    MotionVaryings o;
    o.position = meWorldToClip(ws);  // jittered, like the opaque pass (depth test: equal)
    o.current = mul(meViewProjNoJitterMatrix(), float4(ws, 1));
    o.previous = mul(mePrevViewProjMatrix(), float4(prevWs, 1));
    return o;
}

[shader("fragment")]
float2 psMotion(MotionVaryings v) : SV_Target
{
    float2 a = v.current.xy / v.current.w;
    float2 b = v.previous.xy / v.previous.w;
    return (a - b) * 0.5;
}
