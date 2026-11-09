// Scene shaders (Slang -> SPIR-V; the same source can later target Metal / D3D12).
// Compiled by CMake with slangc into build/<Config>/shaders/scene.<entry>.spv.

struct PushData
{
    float4 c0;         // view-projection matrix, column 0
    float4 c1;
    float4 c2;
    float4 c3;
    float4 cameraPos;  // xyz = camera position, w = grid extent
};

[[vk::push_constant]]
ConstantBuffer<PushData> pc;

float4 toClip(float3 p)
{
    return pc.c0 * p.x + pc.c1 * p.y + pc.c2 * p.z + pc.c3;
}

// ---------------------------------------------------------------- meshes (instanced)

struct MeshInput
{
    // per vertex
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float4 color;     // RGBA8 unorm
    [[vk::location(3)]] float2 uv;
    // per instance
    [[vk::location(4)]] float4 positionYaw;
    [[vk::location(5)]] float4 scalePitch;
    [[vk::location(6)]] float4 tint;
    [[vk::location(7)]] float4 rollHighlight;
};

struct MeshVaryings
{
    float4 position : SV_Position;
    float3 normal;
    float4 color;
    float highlight;
};

// R = Ry(yaw) * Rx(pitch) * Rz(roll)  (same convention as the editor and gameplay code)
float3 rotate(float3 v, float yaw, float pitch, float roll)
{
    float sr = sin(roll), cr = cos(roll);
    v = float3(v.x * cr - v.y * sr, v.x * sr + v.y * cr, v.z);
    float sp = sin(pitch), cp = cos(pitch);
    v = float3(v.x, v.y * cp - v.z * sp, v.y * sp + v.z * cp);
    float sy = sin(yaw), cy = cos(yaw);
    return float3(v.x * cy + v.z * sy, v.y, -v.x * sy + v.z * cy);
}

[shader("vertex")]
MeshVaryings meshVS(MeshInput input)
{
    float yaw = input.positionYaw.w;
    float pitch = input.scalePitch.w;
    float roll = input.rollHighlight.x;
    float3 scale = input.scalePitch.xyz;
    float3 world = input.positionYaw.xyz + rotate(input.position * scale, yaw, pitch, roll);

    MeshVaryings output;
    output.position = toClip(world);
    output.normal = rotate(input.normal / max(abs(scale), float3(1e-4, 1e-4, 1e-4)), yaw, pitch, roll);
    output.color = input.color * input.tint;
    output.highlight = input.rollHighlight.y;
    return output;
}

[shader("fragment")]
float4 meshPS(MeshVaryings input) : SV_Target
{
    float3 n = normalize(input.normal);
    float3 light = normalize(float3(0.4, 1.0, 0.3));
    float diffuse = saturate(dot(n, light));
    float sky = 0.5 + 0.5 * n.y;  // simple hemisphere ambient
    float3 color = input.color.rgb * (0.25 + 0.2 * sky + 0.65 * diffuse);
    color = lerp(color, float3(1.0, 0.82, 0.25), input.highlight * 0.45);
    return float4(color, 1.0);
}

// ---------------------------------------------------------------- infinite ground grid

struct GridVaryings
{
    float4 position : SV_Position;
    float3 world;
};

static const float2 kGridQuad[6] = {
    float2(-1, -1), float2(1, -1), float2(1, 1),
    float2(-1, -1), float2(1, 1), float2(-1, 1),
};

[shader("vertex")]
GridVaryings gridVS(uint vertexId : SV_VertexID)
{
    float extent = pc.cameraPos.w;
    float2 q = kGridQuad[vertexId];
    float3 world = float3(pc.cameraPos.x + q.x * extent, 0.0, pc.cameraPos.z + q.y * extent);
    GridVaryings output;
    output.position = toClip(world);
    output.world = world;
    return output;
}

float gridLine(float2 coord, float cell)
{
    float2 g = coord / cell;
    float2 width = fwidth(g);
    float2 a = abs(frac(g - 0.5) - 0.5) / max(width, float2(1e-5, 1e-5));
    return 1.0 - min(min(a.x, a.y), 1.0);
}

[shader("fragment")]
float4 gridPS(GridVaryings input) : SV_Target
{
    float2 xz = input.world.xz;
    float minor = gridLine(xz, 1.0) * 0.25;
    float major = gridLine(xz, 10.0) * 0.6;
    float alpha = max(minor, major);
    float3 color = float3(0.55, 0.57, 0.6);

    // Axes: X red, Z blue.
    float2 axisWidth = fwidth(xz) * 1.5;
    if (abs(input.world.z) < axisWidth.y) { color = float3(0.85, 0.25, 0.25); alpha = 0.9; }
    if (abs(input.world.x) < axisWidth.x) { color = float3(0.25, 0.45, 0.9); alpha = 0.9; }

    float distanceToCamera = length(input.world - pc.cameraPos.xyz);
    alpha *= saturate(1.0 - distanceToCamera / pc.cameraPos.w);
    if (alpha < 0.01) discard;
    return float4(color, alpha);
}
