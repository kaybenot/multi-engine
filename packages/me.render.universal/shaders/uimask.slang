// The soft-edged and image masks of game UI (src/UiTexturePass.cpp, me/render/UiTexture.h UiLayerDraw): a masked part of a
// UI was drawn into a page over transparent black (so its colors are multiplied with its alpha); this writes it into the
// page the UI samples, with straight alpha again and the alpha times how much of the mask is there.
#include "me_tier.slang"

struct UiMaskParams
{
    float4 region;    // the layer's place in the page, clip space: x0, y0 (top left), x1, y1
    float4 page;      // xy: the layer's top left pixel in the page, zw: 1 / the page's size
    float4 rect;      // the masked element in the layer's pixels: x, y, width, height
    float4 imageUv;   // the mask image's UV at the element's corners: x0, y0, x1, y1
    float4 shape;     // x: UiMaskKind, y: corner radius, z: width of the soft edge (pixels), w: first point of the polygon
    float4 flags;     // x: points of the polygon, y: the image's brightness instead of its alpha, z: inverted, w: sRGB image
};
[[vk::push_constant]] ConstantBuffer<UiMaskParams> mask;

[[vk::binding(0, 0)]] Sampler2D layerPage;
[[vk::binding(1, 0)]] Sampler2D maskImage;
[[vk::binding(2, 0)]] StructuredBuffer<float2> maskPoints;

struct UiMaskVaryings
{
    float4 position : SV_Position;
    float2 pixel;  // of the layer
};

[shader("vertex")]
UiMaskVaryings vsUiMask(uint id : SV_VulkanVertexID)
{
    // two triangles over the layer's place: corners 0 1 2, 2 1 3
    const uint corner = id < 3 ? id : (id == 3 ? 2u : (id == 4 ? 1u : 3u));
    const float2 t = float2(float(corner & 1u), float(corner >> 1u));
    UiMaskVaryings o;
    const float2 clip = lerp(mask.region.xy, mask.region.zw, t);
    o.position = float4(clip, 0.0, 1.0);
    o.pixel = (clip * 0.5 + 0.5) / mask.page.zw - mask.page.xy;
    return o;
}

// Distances into the shape in pixels (negative outside), from p relative to the element's center; h: half its size.
float insideRounded(float2 p, float2 h, float radius)
{
    const float2 q = abs(p) - h + radius;
    return -(min(max(q.x, q.y), 0.0) + length(max(q, float2(0.0, 0.0))) - radius);
}

float insideEllipse(float2 p, float2 h)
{
    // exact for a circle, close to it for an ellipse (the implicit function over its gradient)
    const float k0 = length(p / h);
    const float k1 = length(p / (h * h));
    return k1 < 1e-6 ? min(h.x, h.y) : k0 * (1.0 - k0) / k1;
}

float insidePolygon(float2 p, uint first, uint count)
{
    float nearest = 1e12;
    bool inside = false;
    float2 b = maskPoints[first + count - 1u];
    for (uint i = 0u; i < count; ++i)
    {
        const float2 a = maskPoints[first + i];
        const float2 edge = b - a;
        const float2 d = p - a;
        const float2 off = d - edge * clamp(dot(d, edge) / max(dot(edge, edge), 1e-12), 0.0, 1.0);
        nearest = min(nearest, dot(off, off));
        if ((a.y > p.y) != (b.y > p.y) && p.x < edge.x * (p.y - a.y) / edge.y + a.x) inside = !inside;
        b = a;
    }
    return inside ? sqrt(nearest) : -sqrt(nearest);
}

float encodeSrgb(float c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055; }

[shader("fragment")]
float4 psUiMask(UiMaskVaryings v) : SV_Target
{
    const float2 t = (v.pixel - mask.rect.xy) / max(mask.rect.zw, float2(1e-4, 1e-4));
    const float2 uv = lerp(mask.imageUv.xy, mask.imageUv.zw, t);
    const float4 image = maskImage.Sample(uv);  // (outside every branch: it needs the pixel's neighbors)
    const float4 c = layerPage.SampleLevel((v.pixel + mask.page.xy) * mask.page.zw, 0.0);

    const int kind = int(mask.shape.x);
    float amount;
    if (kind == 3)
    {
        const bool on = uv.x >= 0.0 && uv.y >= 0.0 && uv.x <= 1.0 && uv.y <= 1.0;
        float light = dot(image.rgb, float3(0.2126, 0.7152, 0.0722));
        if (mask.flags.w > 0.5) light = encodeSrgb(light);  // as bright as it looks in the picture
        amount = on ? (mask.flags.y > 0.5 ? light * image.a : image.a) : 0.0;
        if (mask.flags.z > 0.5) amount = 1.0 - amount;
    }
    else
    {
        const float2 h = max(mask.rect.zw * 0.5, float2(1e-3, 1e-3));
        const float2 p = v.pixel - mask.rect.xy - h;
        float d;
        if (kind == 2) d = insidePolygon(v.pixel, uint(mask.shape.w), uint(mask.flags.x));
        else if (kind == 1) d = insideEllipse(p, h);
        else d = insideRounded(p, h, min(mask.shape.y, min(h.x, h.y)));
        amount = smoothstep(0.0, max(mask.shape.z, 1.0), d);
    }
    // outside the element nothing of it shows, whatever the mask is (a polygon's points may lie outside it)
    if (kind != 2 && (any(t < float2(0.0, 0.0)) || any(t > float2(1.0, 1.0)))) amount = 0.0;
    return c.a > 0.0 ? float4(min(c.rgb / c.a, float3(1.0, 1.0, 1.0)), c.a * saturate(amount)) : float4(0.0, 0.0, 0.0, 0.0);
}
