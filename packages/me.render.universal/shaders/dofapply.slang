// The picture with its depth of field (src/DepthOfField.cpp, docs/design/depth-of-field.md): the sharp one, over it what
// is blurred behind the focus, over that what is blurred in front of it. On PostProcess's descriptor layout.
#include "me_tier.slang"
#include "me_dof.slang"

[[vk::binding(0, 0)]] ConstantBuffer<DofParams> dof;
[[vk::binding(1, 0)]] Sampler2D depths;
[[vk::binding(2, 0)]] Sampler2D front;
[[vk::binding(3, 0)]] Sampler2D picture;
[[vk::binding(4, 0)]] Sampler2D behind;

struct Varyings
{
    float4 position : SV_Position;
    float2 uv;
};

// How much of the pixel a depth belongs to is blurred: x = behind the focus, y = in front of it.
float2 sharesAt(int2 texel, float2 uv)
{
    texel = clamp(texel, int2(0, 0), int2(dof.depthSize.xy) - 1);
    float radius = meDofRadius(dof, ME_LOAD(depths, int3(texel, 0)).r, uv);
    return float2(meDofShare(radius), meDofShare(-radius));
}

[shader("fragment")]
float4 psDepthOfField(Varyings v) : SV_Target
{
    float4 sharp = ME_LOAD(picture, int3(int2(v.position.xy), 0));
    float2 uv = v.position.xy * dof.output.zw;
    float4 near = front.SampleLevel(uv, 0), far = behind.SampleLevel(uv, 0);
    if (max(near.a, far.a) <= 0.0)
        return sharp;
    // The depth buffer has no smooth edges and moves a little from frame to frame (TAA), the picture has them: a pixel
    // beside something sharp keeps half of itself, one beside something blurred in front is blurred with it.
    int2 texel = int2(uv * dof.depthSize.xy);
    float2 center = sharesAt(texel, uv), left = sharesAt(texel - int2(1, 0), uv), right = sharesAt(texel + int2(1, 0), uv);
    float2 above = sharesAt(texel - int2(0, 1), uv), below = sharesAt(texel + int2(0, 1), uv);
    float blurredBehind = saturate((2.0 * center.x + left.x + right.x + above.x + below.x) * 0.5 - 2.0);
    float blurredInFront = max(center.y, max(max(left.y, right.y), max(above.y, below.y)));
    float limit = dof.depthSize.z;
    float3 c = sharp.rgb;
    if (far.a > 0.0)  // (mixed as compressed colors: half of a glint would still be one)
        c = meDofRelease(lerp(meDofHold(max(c, 0.0), limit), far.rgb / far.a, max(blurredBehind, blurredInFront)), limit);
    if (near.a > 0.0)
        c = lerp(c, meDofRelease(near.rgb / near.a, limit), near.a);
    return float4(c, sharp.a);
}
