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

MotionVaryings motionOf(MotionInput input, float3 previousPosition)
{
    MEInstance cur = instanceOf(input.positionYaw, input.scalePitch, input.rollHighlight);
    MEInstance prev = instanceOf(input.prevPositionYaw, input.prevScalePitch, input.prevRollHighlight);
    float3 ws = meObjectToWorld(cur, input.position);
    float3 prevWs = meObjectToWorld(prev, previousPosition);
    MotionVaryings o;
    o.position = meWorldToClip(ws);  // jittered, like the opaque pass (depth test: equal)
    o.current = mul(meViewProjNoJitterMatrix(), float4(ws, 1));
    o.previous = mul(mePrevViewProjMatrix(), float4(prevWs, 1));
    return o;
}

[shader("vertex")]
MotionVaryings vsMotion(MotionInput input) { return motionOf(input, input.position); }

// Items with blend shapes: their vertices moved in the mesh too, last frame's are another stream (binding 4).
[shader("vertex")]
MotionVaryings vsShapeMotion(MotionInput input, [[vk::location(14)]] float3 previousPosition) { return motionOf(input, previousPosition); }

// the target is RGBA16F with xy used (WGSL wants as many components as the format has)
#if ME_BACKEND_WEBGPU
#define ME_MOTION_OUT float4
#define ME_MOTION(v) float4(v, 0, 0)
#else
#define ME_MOTION_OUT float2
#define ME_MOTION(v) (v)
#endif
[shader("fragment")]
ME_MOTION_OUT psMotion(MotionVaryings v) : SV_Target
{
    float2 a = v.current.xy / v.current.w;
    float2 b = v.previous.xy / v.previous.w;
    return ME_MOTION((a - b) * 0.5);
}
