// Water surfaces of package me.water (src/Water.cpp): an ocean (a grid around the camera,
// denser near it) or a lake / river (a grid over its box), displaced by the FFT maps
// (waterfft.slang), shaded with reflections of the sky (and clouds), the sun's highlight,
// refraction of what is behind / under it with absorption and scattering, foam on breaking
// crests and along the shore, caustics on what is under it; seen from below with total internal
// reflection. Then, with the camera under water, the water between the camera and everything.
// Set 0 is the scene's frame set, set 1 the water's.
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: water has no light record)
#include "me_fog.slang"

struct WaterParams
{
    float4 transform;  // xyz = position (y = rest height), w = yaw (radians)
    float4 extent;     // x, z = half size (lake / river), y = depth below the surface, w = type (0 ocean)
    float4 waves;      // x = amplitude, y = choppiness, z = flow offset (m along local z), w = fade at the edges (m)
    float4 bands;      // xyz = patch size of bands 0, 1, 2 (m), w = band count
    float4 color;      // rgb = scattering color (linear), w = absorption distance (m)
    float4 looks;      // x = smoothness, y = refraction, z = foam, w = shore foam (m)
    float4 misc;       // x = caustics, y = ocean grid radius (m), z = 1 the camera is under this water, w = 1 screen-space reflections
    float4 camera;     // xz = the ocean grid's center
    float4 size;       // xy = render size, zw = 1 / render size
};

[[vk::binding(0, 1)]] ConstantBuffer<WaterParams> water;
[[vk::binding(4, 1)]] Sampler2DArray displacementMaps;  // repeat
[[vk::binding(5, 1)]] Sampler2DArray derivativeMaps;    // repeat
[[vk::binding(6, 1)]] Sampler2D sceneColor;             // clamp: the camera color before the water
[[vk::binding(7, 1)]] Sampler2D sceneDepth;             // clamp: the camera depth before the water

static const float WATER_PI = 3.14159265358979;

float3 waterRight() { return float3(cos(water.transform.w), 0, -sin(water.transform.w)); }
float3 waterBack() { return float3(sin(water.transform.w), 0, cos(water.transform.w)); }
bool waterIsOcean() { return water.extent.w < 0.5; }

float waterBandFade(uint band, float distance)
{
    float patch = band == 0 ? water.bands.x : band == 1 ? water.bands.y : water.bands.z;
    return saturate(2.0 - distance / (patch * 6.0));
}

float waterEdgeFade(float2 local)
{
    if (waterIsOcean())
        return 1.0;
    float inside = min(water.extent.x - abs(local.x), water.extent.z - abs(local.y));
    return saturate(inside / water.waves.w);
}

struct WaterVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float2 waveUv;     // where the maps are sampled (m)
    float amplitude;
    float distance;
    float crest;       // height above the rest level (m)
};

[shader("vertex")]
WaterVaryings vsWater([[vk::location(0)]] float2 grid)
{
    float3 world;
    float2 waveUv;
    float2 local = 0;
    if (waterIsOcean())
    {
        float2 offset = sign(grid) * pow(abs(grid), 2.5) * water.misc.y;
        world = float3(water.camera.x + offset.x, water.transform.y, water.camera.z + offset.y);
        waveUv = meAbsoluteWorld(world).xz;  // the waves stay put when the render origin moves
    }
    else
    {
        local = grid * float2(water.extent.x, water.extent.z) * 2.0;
        world = water.transform.xyz + waterRight() * local.x + waterBack() * local.y;
        waveUv = local + float2(0, water.waves.z);
    }
    float distance = length(world - meFrame.cameraPos.xyz);
    float amplitude = water.waves.x * waterEdgeFade(local);
    float3 d = 0;
    uint bands = uint(water.bands.w);
    for (uint b = 0; b < bands; ++b)
    {
        float patch = b == 0 ? water.bands.x : b == 1 ? water.bands.y : water.bands.z;
        d += displacementMaps.SampleLevel(float3(waveUv / patch, b), 0).xyz * waterBandFade(b, distance);
    }
    d.xz *= water.waves.y;
    d *= amplitude;
    float3 offset = waterIsOcean() ? float3(d.x, d.y, d.z) : waterRight() * d.x + float3(0, d.y, 0) + waterBack() * d.z;
    WaterVaryings o;
    o.positionWS = world + offset;
    o.waveUv = waveUv;
    o.amplitude = amplitude;
    o.distance = distance;
    o.crest = d.y;
    o.position = meWorldToClip(o.positionWS);
    return o;
}

// Slopes and the Jacobian (folding) at a point of the surface: x = dh/dx, y = dh/dz, z = J (local axes).
float3 waterSlopes(float2 waveUv, float amplitude, float distance)
{
    float4 s = 0;
    uint bands = uint(water.bands.w);
    for (uint b = 0; b < bands; ++b)
    {
        float patch = b == 0 ? water.bands.x : b == 1 ? water.bands.y : water.bands.z;
        s += derivativeMaps.Sample(float3(waveUv / patch, b)) * saturate(waterBandFade(b, distance) + 0.5);
    }
    float chop = water.waves.y * amplitude;
    float jacobian = (1.0 + chop * s.z) * (1.0 + chop * s.w);
    return float3(s.x * amplitude, s.y * amplitude, jacobian);
}

float3 waterWorldNormal(float3 slopes)
{
    float3 n = normalize(float3(-slopes.x, 1.0, -slopes.y));
    return waterIsOcean() ? n : normalize(waterRight() * n.x + float3(0, n.y, 0) + waterBack() * n.z);
}

float3 waterExtinction() { return (1.0 - water.color.rgb * 0.8) * (1.5 / max(water.color.w, 0.05)); }

float3 waterWorldFromDepth(float2 uv, float depth)
{
    float4 p = mul(meInvViewProjMatrix(), float4(uv * 2.0 - 1.0, depth, 1.0));
    return p.xyz / p.w;
}

// Light scattered inside the water towards the viewer, per unit of (1 - transmittance).
float3 waterInScattering(float3 positionWS)
{
    float3 sun = meMainLightColor() * WATER_PI * saturate(meMainLightDirection().y);
    return water.color.rgb * (meBaseAverage(positionWS) + sun * 0.08);
}

[shader("fragment")]
float4 psWater(WaterVaryings v, bool frontFace : SV_IsFrontFace) : SV_Target
{
    float3 slopes = waterSlopes(v.waveUv, v.amplitude, v.distance);
    float3 n = waterWorldNormal(slopes);
    float3 view = meFrame.cameraPos.xyz - v.positionWS;
    float viewDistance = length(view);
    float3 V = view / max(viewDistance, 1e-4);
    float2 uv = v.position.xy * water.size.zw;
    float3 l = meMainLightDirection();
    float3 sunLight = meMainLightColor() * meMainLightShadow(v.positionWS, n) * meCloudShadow(v.positionWS) * meMainLightPattern(v.positionWS);
    float3 extinction = waterExtinction();

    if (!frontFace || water.misc.z > 0.5)
    {
        // ---- seen from below: Snell's window, total internal reflection outside it
        float3 nb = dot(n, V) < 0.0 ? -n : n;
        float cosTheta = saturate(dot(nb, V));
        float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
        float3 deep = waterInScattering(v.positionWS);
        if (sinTheta > 0.74)  // beyond the critical angle (water -> air, 48.6 degrees)
            return float4(deep, 1);
        float2 uvR = clamp(uv + nb.xz * water.looks.y * 0.05, 0.0, 1.0);
        float3 above = sceneColor.SampleLevel(uvR, 0).rgb;
        float fresnel = 0.02 + 0.98 * pow(1.0 - cosTheta, 5.0);
        float edge = saturate((0.74 - sinTheta) * 8.0);
        return float4(lerp(deep, above * (1.0 - fresnel) + deep * fresnel, edge), 1);
    }

    // ---- refraction: what is behind / under the water, absorbed and scattered on the way
    float NdotV = saturate(dot(n, V));
    float waterDepth = v.position.z;
    float2 uvR = clamp(uv + n.xz * water.looks.y * 0.06 * saturate(4.0 / max(viewDistance, 1.0)) * 4.0, 0.0, 1.0);
    float behind = sceneDepth.SampleLevel(uvR, 0).r;
    if (meDepthInFront(behind, waterDepth))  // something in front of the water there: no distortion
    {
        uvR = uv;
        behind = sceneDepth.SampleLevel(uvR, 0).r;
    }
    float3 behindWS = waterWorldFromDepth(uvR, behind);
    float thickness = meDepthIsFar(behind) ? 1000.0 : length(behindWS - v.positionWS);
    float3 transmittance = exp(-thickness * extinction);
    float3 refracted = sceneColor.SampleLevel(uvR, 0).rgb;
    // caustics: the waves focus the sunlight on what is under the water
    if (water.misc.x > 0.0 && !meDepthIsFar(behind))
    {
        float below = max(water.transform.y - behindWS.y, 0.0);
        float2 focusUv = (waterIsOcean() ? behindWS.xz : v.waveUv) + l.xz / max(l.y, 0.2) * below;
        float4 d1 = derivativeMaps.SampleLevel(float3(focusUv / water.bands.y, 1), 0);
        float4 d2 = derivativeMaps.SampleLevel(float3(focusUv / water.bands.z, 2), 0);
        float focus = (d1.z + d1.w + d2.z + d2.w) * water.waves.x * 0.5;
        float caustic = 1.0 + water.misc.x * saturate(below * 0.5) * exp(-below * 0.15) * clamp(-focus * 4.0, -0.6, 3.0);
        refracted *= caustic;
    }
    float3 underwater = refracted * transmittance + waterInScattering(v.positionWS) * (1.0 - transmittance);

    // ---- reflection of the sky and the sun
    float roughness = max(1.0 - water.looks.x, 0.02);
    float3 r = reflect(-V, n);
    r.y = abs(r.y);  // a wave never reflects what is under the horizon
    float fresnel = 0.02 + 0.98 * pow(1.0 - NdotV, 5.0);
    float3 reflection = meBaseReflection(meNoBaseLight(), v.positionWS, n, r, roughness);
    if (water.misc.w > 0.5)
    {
        // screen-space reflections of what is above the water (its color and depth before the water)
        float4x4 viewProj = meViewProjMatrix();
        float3 start = v.positionWS;
        float3 end = start + r * min(viewDistance * 2.0 + 20.0, 200.0);
        float4 c0 = mul(viewProj, float4(start, 1.0)), c1 = mul(viewProj, float4(end, 1.0));
        if (c1.w > 0.05)
        {
            float3 s0 = float3(c0.xy / c0.w * 0.5 + 0.5, 1.0 / c0.w), s1 = float3(c1.xy / c1.w * 0.5 + 0.5, 1.0 / c1.w);
            const int kSteps = 24;
            // interleaved gradient noise, turned by the frame's sub-pixel offset: another one in every frame when frames are averaged (an
            // upscaler takes noise that stays where it is on the screen for a pattern of the water)
            float turn = dot(meFrame.jitter.xy * meFrame.screen.xy * 0.5, float2(1.0, 0.618034));
            float jitter = frac(52.9829189 * frac(dot(v.position.xy, float2(0.06711056, 0.00583715))) + turn + 1.0);
            for (int i = 1; i <= kSteps; ++i)
            {
                float t = (float(i) - 1.0 + jitter) / float(kSteps);
                float3 sp = lerp(s0, s1, t);
                if (any(sp.xy < 0.0) || any(sp.xy > 1.0))
                    break;
                float d = sceneDepth.SampleLevel(sp.xy, 0).r;
                if (meDepthIsFar(d))
                    continue;
                float4 sc = mul(viewProj, float4(waterWorldFromDepth(sp.xy, d), 1.0));
                float behindBy = 1.0 / sp.z - sc.w;
                if (behindBy > 0.0 && behindBy < 2.0)
                {
                    float2 edge = min(sp.xy, 1.0 - sp.xy);
                    float confidence = saturate(min(edge.x, edge.y) * 10.0) * (1.0 - t * t);
                    reflection = lerp(reflection, sceneColor.SampleLevel(sp.xy, 0).rgb, confidence);
                    break;
                }
            }
        }
    }
    float a = roughness * roughness;
    float3 h = normalize(l + V);
    float NdotL = saturate(dot(n, l));
    float specular = meD_GGX(saturate(dot(n, h)), a * a) * meV_SmithGGXCorrelated(NdotV, NdotL, a) * ME_PI;
    float3 sunSpecular = sunLight * specular * NdotL * (0.02 + 0.98 * pow(1.0 - saturate(dot(h, V)), 5.0));
    // light through the crests (sub-surface scattering)
    float3 sss = water.color.rgb * sunLight * WATER_PI * pow(saturate(dot(V, -l) * 0.5 + 0.5), 4.0) * saturate(v.crest * 0.4) * 0.6;

    float3 color = lerp(underwater, reflection, fresnel) + sunSpecular + sss;

    // ---- foam: breaking crests and the shore
    float crestFoam = saturate((0.8 - slopes.z) * 2.5) * water.looks.z;
    // along the shore: where what is under the water comes within shoreFoam of the surface (vertically)
    float shallow = behind < 1.0 ? max(v.positionWS.y - behindWS.y, 0.0) : 1e6;
    float shore = water.looks.w > 0.0 ? pow(saturate(1.0 - shallow / water.looks.w), 3.0) : 0.0;
    float pattern = displacementMaps.Sample(float3(v.waveUv / water.bands.z, 2)).y / max(water.bands.z * 0.02, 1e-3);
    pattern = saturate(0.5 + pattern * 0.5);
    float breakup = saturate((pattern - (1.0 - max(crestFoam, shore))) * 3.0);  // patches, not a sheet
    float foam = saturate(max(crestFoam * (0.4 + 0.6 * pattern), breakup * 0.85));
    float3 foamColor = 0.85 * (meBaseIrradiance(meNoBaseLight(), v.positionWS, n) + sunLight * saturate(dot(n, l)));
    color = lerp(color, foamColor, foam);
    return float4(min(color, 60000.0), 1);
}

// ---- the camera under water: the water between the camera and everything it sees
struct UnderwaterVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
UnderwaterVaryings vsUnderwater(uint vertexId : SV_VulkanVertexID)
{
    UnderwaterVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 psUnderwater(UnderwaterVaryings v) : SV_Target
{
    float depth = ME_LOAD(sceneDepth, int3(int2(v.position.xy), 0)).r;
    float distance = meDepthIsFar(depth) ? 1000.0 : length(waterWorldFromDepth(v.uv, depth) - meFrame.cameraPos.xyz);
    float3 t = exp(-distance * waterExtinction());
    // darker with depth below the surface
    float below = max(water.transform.y - meFrame.cameraPos.y, 0.0);
    float3 light = waterInScattering(meFrame.cameraPos.xyz) * exp(-below * waterExtinction() * 0.5);
    return float4(light * (1.0 - t), dot(t, float3(0.333, 0.333, 0.334)));
}
