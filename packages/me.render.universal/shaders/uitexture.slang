// UI drawn into render textures (src/UiTexturePass.cpp, me/render/UiTexture.h): ImGui's triangles - position in the
// texture's pixels, UV, RGBA8 color - times a texture, alpha blended like the UI over the screen. Colors stay the bytes
// the UI wrote (sRGB-encoded values in an RGBA8 picture), as on the screen; the copy into the render texture (RGBA8 sRGB)
// makes materials read them as linear colors.
#include "me_tier.slang"

struct UiParams
{
    float4 transform;  // xy: pixels -> clip space scale, zw: offset
};
[[vk::push_constant]] ConstantBuffer<UiParams> ui;

[[vk::binding(0, 0)]] Sampler2D uiTexture;

struct UiVaryings
{
    float4 position : SV_Position;
    float2 uv;
    float4 color;
};

[shader("vertex")]
UiVaryings vsUi([[vk::location(0)]] float2 position, [[vk::location(1)]] float2 uv, [[vk::location(2)]] float4 color)
{
    UiVaryings o;
    o.position = float4(position * ui.transform.xy + ui.transform.zw, 0.0, 1.0);
    o.uv = uv;
    o.color = color;
    return o;
}

[shader("fragment")]
float4 psUi(UiVaryings v) : SV_Target
{
    return v.color * uiTexture.Sample(v.uv);
}
