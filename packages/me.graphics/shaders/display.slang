// The finished frame of an HDR window in the display's encoding (me/render/Hdr.h, docs/design/hdr-output.md).
// Source: sRGB-encoded values that go on above 1, where 1 is the UI's white.
struct DisplayParams
{
    float4 output;   // x = nits of 1.0, y = encoding (0 sRGB: simulated, 1 HDR10, 2 scRGB), z = dither (one step of the output), w = the brightest signal (nits)
    float4 pattern;  // the test picture: x, y, width, height in pixels (width 0: none)
    float4 square;   // x = nits of the square in it
};
[[vk::push_constant]] ConstantBuffer<DisplayParams> display;

[[vk::binding(0, 0)]] Sampler2D frame;

struct DisplayVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
DisplayVaryings vsDisplay(uint vertexId : SV_VulkanVertexID)
{
    DisplayVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

float3 srgbToLinear(float3 c)
{
    c = max(c, 0.0);
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, float3(2.4, 2.4, 2.4)));
}

float3 linearToSrgb(float3 c)
{
    c = max(c, 0.0);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, float3(1.0 / 2.4, 1.0 / 2.4, 1.0 / 2.4)) - 0.055);
}

float3 rec709ToRec2020(float3 c)
{
    return float3(dot(c, float3(0.6274040, 0.3292820, 0.0433136)), dot(c, float3(0.0690970, 0.9195400, 0.0113612)),
                  dot(c, float3(0.0163916, 0.0880132, 0.8955950)));
}

// SMPTE ST 2084
float3 pqFromNits(float3 nits)
{
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 y = pow(saturate(nits / 10000.0), float3(m1, m1, m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), float3(m2, m2, m2));
}

float hash12(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}

[shader("fragment")]
float4 psDisplay(DisplayVaryings v) : SV_Target
{
    // (a texel for a pixel: the frame has the window's size)
    float3 nits = srgbToLinear(frame.SampleLevel(v.uv, 0).rgb) * display.output.x;
    if (display.pattern.z > 0.0)
    {
        float2 p = v.position.xy - display.pattern.xy;
        if (all(p >= 0.0) && all(p < display.pattern.zw))
        {
            float2 d = abs(p - display.pattern.zw * 0.5);
            float half = min(display.pattern.z, display.pattern.w) * 0.25;
            float n = max(d.x, d.y) < half ? display.square.x : display.output.w;
            nits = float3(n, n, n);
        }
    }
    float3 c;
    if (display.output.y == 1.0)
        c = pqFromNits(rec709ToRec2020(nits));
    else if (display.output.y == 2.0)
        return float4(nits / 80.0, 1.0);
    else
        c = saturate(linearToSrgb(nits / display.output.x));
    // Triangular dither of one step: no bands in skies. The same in every frame, so frame generation, which compares the
    // picture with and without the UI, sees a difference only where the UI is.
    float r = hash12(v.position.xy) + hash12(v.position.xy * 1.37 + 7.0) - 1.0;
    return float4(c + r * display.output.z, 1.0);
}
