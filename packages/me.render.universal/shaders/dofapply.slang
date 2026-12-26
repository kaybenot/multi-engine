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

// How much of the pixel a depth belongs to is blurred: x = behind the focus, y = in front of it, z = the radius.
float3 sharesAt(int2 texel, float2 uv)
{
    texel = clamp(texel, int2(0, 0), int2(dof.depthSize.xy) - 1);
    float radius = meDofRadius(dof, ME_LOAD(depths, int3(texel, 0)).r, uv);
    return float3(meDofShare(radius), meDofShare(-radius), radius);
}

// The four texels around a point of the layer behind the focus, for a pixel of this radius: only those of the same thing, or
// the edge of a leaf a little out of focus would be the coarse one of the half resolution. rgb = the color (compressed),
// a = how much of the four that was. A pixel that is not behind the focus takes them all.
float4 behindAt(float2 uv, float radius)
{
    float2 at = uv * dof.size.xy - 0.5;
    int2 corner = int2(floor(at));
    float2 f = at - float2(corner);
    float4 same = 0, all = 0;
    for (int i = 0; i < 4; ++i)
    {
        int2 o = int2(i & 1, i >> 1);
        float4 t = ME_LOAD(behind, int3(clamp(corner + o, int2(0, 0), int2(dof.size.xy) - 1), 0));
        if (t.a <= 0.0)
            continue;
        float4 part = float4(t.rgb, 1.0) * ((o.x == 1 ? f.x : 1.0 - f.x) * (o.y == 1 ? f.y : 1.0 - f.y));
        all += part;
        if (radius <= ME_DOF_SHARP || !meDofApart(min(t.a, radius), max(t.a, radius)))
            same += part;
    }
    if (same.a > 0.001)
        return float4(same.rgb / same.a, same.a);
    return all.a > 0.0 ? float4(all.rgb / all.a, 0.0) : float4(0, 0, 0, -1);
}

[shader("fragment")]
float4 psDepthOfField(Varyings v) : SV_Target
{
    float4 sharp = ME_LOAD(picture, int3(int2(v.position.xy), 0));
    float2 uv = v.position.xy * dof.output.zw;
    float4 near = front.SampleLevel(uv, 0);
    if (near.a <= 0.0 && behind.SampleLevel(uv, 0).a <= 0.0)
        return sharp;
    // The depth buffer has no smooth edges and moves a little from frame to frame (TAA), the picture has them: a pixel
    // beside something sharp keeps half of itself, one beside something blurred in front is blurred with it.
    int2 texel = int2(uv * dof.depthSize.xy);
    float3 center = sharesAt(texel, uv), left = sharesAt(texel - int2(1, 0), uv), right = sharesAt(texel + int2(1, 0), uv);
    float3 above = sharesAt(texel - int2(0, 1), uv), below = sharesAt(texel + int2(0, 1), uv);
    float blurredBehind = saturate((2.0 * center.x + left.x + right.x + above.x + below.x) * 0.5 - 2.0);
    float blurredInFront = max(center.y, max(max(left.y, right.y), max(above.y, below.y)));
    float limit = dof.depthSize.z;
    float3 c = sharp.rgb;
    // (where the half resolution has nothing of the thing the pixel shows, a twig, the sharp picture is nearer to it)
    float4 far = behindAt(uv, center.z);
    if (far.a >= 0.0)  // (mixed as compressed colors: half of a glint would still be one)
        c = meDofRelease(lerp(meDofHold(max(c, 0.0), limit), far.rgb, max(blurredBehind * saturate(far.a * 4.0), blurredInFront)), limit);
    if (near.a > 0.0)
        c = lerp(c, meDofRelease(near.rgb / near.a, limit), near.a);
    return float4(c, sharp.a);
}
