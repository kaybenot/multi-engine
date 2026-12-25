// The maps of decals (src/Decals.cpp, docs/design/decals.md): a material's textures, of any size and format, into layers of
// one array of RGBA8 pictures of one size, with mips. Read by shaders/lib/me_decals.slang, which says what a layer holds.
#include "me_tier.slang"

[[vk::binding(1, 0)]] Sampler2D tex0;  // color, normal, emission; the mip before
[[vk::binding(2, 0)]] Sampler2D tex1;  // occlusion, roughness, metallic
[[vk::binding(5, 0)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;

struct DecalPush
{
    float4 a;  // x = size of the layer, y = what (0 color, 1 surface, 2 emission), z = there is a normal map, w = there is an ORM map
    float4 b;  // tex0: x = mip to read, y = samples along a texel; tex1: z, w
};
[[vk::push_constant]] ConstantBuffer<DecalPush> push;

float3 toSRGB(float3 c)
{
    c = saturate(c);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csDecalMap(uint3 id : SV_DispatchThreadID)
{
    const float size = push.a.x;
    const uint kind = uint(push.a.y);
    if (float(id.x) >= size || float(id.y) >= size)
        return;
    float4 result = 0;
    float3 plain = 0;
    const int n0 = int(push.b.y), n1 = int(push.b.w);
    if (kind != 1u || push.a.z > 0.5)
    {
        for (int y = 0; y < n0; ++y)
            for (int x = 0; x < n0; ++x)
            {
                float4 c = tex0.SampleLevel((float2(id.xy) + (float2(x, y) + 0.5) / float(n0)) / size, push.b.x);
                result += float4(c.rgb * c.a, c.a);
                plain += c.rgb;
            }
        result /= float(n0 * n0);
        plain /= float(n0 * n0);
    }
    if (kind == 0u)
        // premultiplied, so that neither the mips nor the filter mix in the color of what cannot be seen
        result = float4(toSRGB(result.rgb / max(result.a, 1e-4)) * result.a, result.a);
    else if (kind == 2u)
        result = float4(toSRGB(plain), 1.0);
    else
    {
        float3 orm = float3(1.0, 1.0, 1.0);
        if (push.a.w > 0.5)
        {
            orm = 0;
            for (int y = 0; y < n1; ++y)
                for (int x = 0; x < n1; ++x)
                    orm += tex1.SampleLevel((float2(id.xy) + (float2(x, y) + 0.5) / float(n1)) / size, push.b.z).rgb;
            orm /= float(n1 * n1);
        }
        result = float4(push.a.z > 0.5 ? plain.rg : float2(128.0 / 255.0, 128.0 / 255.0), orm.g, orm.b);
    }
    outImage.Store(id.xy, result);
}

// The next smaller mip (a.x = its size); tex0 shows the mip before it alone.
[shader("compute")]
[numthreads(8, 8, 1)]
void csDecalMip(uint3 id : SV_DispatchThreadID)
{
    const float size = push.a.x;
    if (float(id.x) >= size || float(id.y) >= size)
        return;
    outImage.Store(id.xy, tex0.SampleLevel((float2(id.xy) + 0.5) / size, 0));  // (the middle of four texels: their average)
}
