// The physically based sky's look-up tables (src/Sky.cpp) and the sky drawn behind everything.
//   transmittance (256 x 64): how much sunlight survives from a point to space, by altitude and sun angle
//   multiple scattering (32 x 32): light scattered more than once (Hillaire's isotropic approximation)
//   sky view (192 x 108): the sky's luminance per unit of sun illuminance around the camera, every frame
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_sky_params.slang"

[[vk::binding(1, 0)]] Sampler2D tex0;  // transmittance
[[vk::binding(2, 0)]] Sampler2D tex1;  // multiple scattering / sky view
[[vk::binding(3, 0)]] Sampler2D tex2;  // panorama (cubemap sky)
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;

float3 transmittanceTo(float3 p, float3 sunDir) { return tex0.SampleLevel(atmTransmittanceUv(sky.atmosphere, p, sunDir), 0).rgb; }
float3 multiScattering(float3 p, float3 sunDir) { return tex1.SampleLevel(atmTransmittanceUv(sky.atmosphere, p, sunDir), 0).rgb; }

// ------------------------------------------------------------------------------ transmittance
[shader("compute")]
[numthreads(8, 8, 1)]
void csTransmittance(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sky.lut.xy)))
        return;
    MEAtmosphere a = sky.atmosphere;
    float2 uv = (float2(id.xy) + 0.5) * sky.lut.zw;
    float cosZ = uv.x * 2.0 - 1.0;
    float h = lerp(a.radii.x, a.radii.y, uv.y);
    float3 p = float3(0, h, 0);
    float3 d = normalize(float3(0, cosZ, sqrt(max(1.0 - cosZ * cosZ, 0.0))));
    float3 result = 0;
    if (atmRaySphere(p, d, a.radii.x) <= 0.0)  // the ground does not block the sun
    {
        float t = atmRaySphere(p, d, a.radii.y);
        const int kSteps = 40;
        float3 depth = 0;
        float dt = max(t, 0.0) / kSteps;
        for (int i = 0; i < kSteps; ++i)
        {
            float3 q = p + d * ((i + 0.5) * dt);
            float3 rs, ext;
            float ms;
            atmScattering(a, q, rs, ms, ext);
            depth += ext * dt;
        }
        result = exp(-depth);
    }
    outImage.Store(id.xy, float4(result, 1));
}

// ------------------------------------------------------------------------------ multiple scattering
[shader("compute")]
[numthreads(8, 8, 1)]
void csMultiScattering(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sky.lut.xy)))
        return;
    MEAtmosphere a = sky.atmosphere;
    float2 uv = (float2(id.xy) + 0.5) * sky.lut.zw;
    float cosZ = uv.x * 2.0 - 1.0;
    float3 sunDir = normalize(float3(0, cosZ, sqrt(max(1.0 - cosZ * cosZ, 0.0))));
    float3 p = float3(0, lerp(a.radii.x + 0.001, a.radii.y - 0.001, uv.y), 0);
    const int kDirs = 8;  // 8 x 8 directions over the sphere
    const int kSteps = 20;
    float3 lumTotal = 0, fms = 0;
    for (int i = 0; i < kDirs; ++i)
    {
        for (int j = 0; j < kDirs; ++j)
        {
            float theta = 2.0 * ATM_PI * (i + 0.5) / kDirs;
            float phi = acos(clamp(1.0 - 2.0 * (j + 0.5) / kDirs, -1.0, 1.0));
            float3 d = float3(sin(phi) * cos(theta), cos(phi), sin(phi) * sin(theta));
            float tGround = atmRaySphere(p, d, a.radii.x);
            float tMax = tGround > 0.0 ? tGround : atmRaySphere(p, d, a.radii.y);
            float3 lum = 0, lumFactor = 0, T = 1;
            float t = 0;
            for (int s = 0; s < kSteps; ++s)
            {
                float nt = (s + 0.3) / kSteps * tMax;
                float dt = nt - t;
                t = nt;
                float3 q = p + d * t;
                float3 rs, ext;
                float ms;
                atmScattering(a, q, rs, ms, ext);
                float3 sampleT = exp(-dt * ext);
                float3 scattering = rs + ms;
                float3 sf = (scattering - scattering * sampleT) / max(ext, 1e-6);
                lumFactor += T * sf;
                float3 inScattering = scattering * (1.0 / (4.0 * ATM_PI)) * transmittanceTo(q, sunDir);  // isotropic
                lum += T * (inScattering - inScattering * sampleT) / max(ext, 1e-6);
                T *= sampleT;
            }
            if (tGround > 0.0)
            {
                float3 g = normalize(p + d * tGround) * a.radii.x;
                lum += T * a.ground.rgb / ATM_PI * saturate(dot(normalize(g), sunDir)) * transmittanceTo(g, sunDir);
            }
            lumTotal += lum / (kDirs * kDirs);
            fms += lumFactor / (kDirs * kDirs);
        }
    }
    outImage.Store(id.xy, float4(lumTotal / max(1.0 - fms, 1e-3) * sky.atmosphere.mie.w, 1));
}

// ------------------------------------------------------------------------------ in-scattering along a ray
// Luminance per unit of sun illuminance scattered towards the camera along a ray of length tMax
// (km); T = what survives of the light behind. tex1 = multiple scattering.
float3 atmIntegrate(float3 p, float3 d, float tMax, float3 sunDir, int steps, out float3 T)
{
    MEAtmosphere a = sky.atmosphere;
    float cosTheta = dot(d, sunDir);
    float pr = atmRayleighPhase(cosTheta), pm = atmMiePhase(cosTheta, a.mie.z);
    float3 lum = 0;
    T = 1;
    float t = 0;
    for (int s = 0; s < steps; ++s)
    {
        float nt = (s + 0.3) / steps * tMax;
        float dt = nt - t;
        t = nt;
        float3 q = p + d * t;
        float3 rs, ext;
        float ms;
        atmScattering(a, q, rs, ms, ext);
        float3 sampleT = exp(-dt * ext);
        float3 sunT = transmittanceTo(q, sunDir);
        float3 inScattering = (rs * pr + ms * pm) * sunT + (rs + ms) * multiScattering(q, sunDir);
        lum += T * (inScattering - inScattering * sampleT) / max(ext, 1e-6);
        T *= sampleT;
    }
    return lum;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSkyView(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(sky.lut.xy)))
        return;
    MEAtmosphere a = sky.atmosphere;
    float2 uv = (float2(id.xy) + 0.5) * sky.lut.zw;
    float3 p = sky.camera.xyz;
    float h = length(p);
    float3 up = p / h;
    float3 d = skyViewDir(uv, up, sky.sunDir.xyz, h, a.radii.x);
    float tGround = atmRaySphere(p, d, a.radii.x);
    float tTop = atmRaySphere(p, d, a.radii.y);
    float tMax = tGround > 0.0 ? tGround : tTop;
    float3 T;
    float3 lum = 0;
    if (tMax > 0.0)
    {
        lum = atmIntegrate(p, d, tMax, sky.sunDir.xyz, 30, T);
        if (tGround > 0.0)
        {
            // below the horizon: the planet's surface (ground albedo, lit by the sun through the air)
            float3 g = p + d * tGround;
            float3 n = normalize(g);
            lum += T * a.ground.rgb / ATM_PI * saturate(dot(n, sky.sunDir.xyz)) * transmittanceTo(n * (a.radii.x + 0.001), sky.sunDir.xyz);
        }
    }
    outImage.Store(id.xy, float4(lum, 1));
}

// ------------------------------------------------------------------------------ the sky pass
struct SkyVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
SkyVaryings vsSky(uint vertexId : SV_VulkanVertexID)
{
    SkyVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, ME_DEPTH_FAR, 1.0);  // at the far plane: only where nothing was drawn
    return o;
}

// The sky's luminance (nits) in a direction, without the sun's disk. tex1 = sky view LUT.
float3 skyLuminance(float3 dir)
{
    uint type = uint(sky.sky0.x);
    if (type == 1)
        return skyGradient(dir);
    if (type == 2)
        return sky.cubemap.z > 0.5 ? tex2.SampleLevel(skyEquirectUv(dir), 0).rgb * sky.cubemap.y * sky.cubeTint.rgb : 0;
    MEAtmosphere a = sky.atmosphere;
    float3 p = sky.camera.xyz;
    float h = length(p);
    float3 l = tex1.SampleLevel(skyViewUv(dir, p / h, sky.sunDir.xyz, h, a.radii.x), 0).rgb * sky.sunDir.w * sky.sunColor.rgb;
    return l + sky.night.rgb;
}

float3 sunDisk(float3 dir)
{
    if (uint(sky.sky0.x) != 3)
        return 0;
    float c = dot(dir, sky.sunDir.xyz);
    float edge = sky.sunColor.w;
    if (c < edge)
        return 0;
    MEAtmosphere a = sky.atmosphere;
    float3 p = sky.camera.xyz;
    if (atmRaySphere(p, dir, a.radii.x) > 0.0)
        return 0;  // below the horizon
    float solidAngle = 2.0 * ATM_PI * (1.0 - edge);
    float t = saturate((c - edge) / max(1.0 - edge, 1e-6));
    float limb = pow(t, 0.4);  // limb darkening
    return transmittanceTo(p, dir) * (sky.sunDir.w / solidAngle) * limb * sky.sky0.w * sky.sunColor.rgb;
}

[shader("fragment")]
float4 psSky(SkyVaryings v) : SV_Target
{
    float4 far = mul(skyColumns(sky.invViewProj[0], sky.invViewProj[1], sky.invViewProj[2], sky.invViewProj[3]), float4(v.uv * 2.0 - 1.0, ME_DEPTH_FAR, 1.0));
    float4 near = mul(skyColumns(sky.invViewProj[0], sky.invViewProj[1], sky.invViewProj[2], sky.invViewProj[3]), float4(v.uv * 2.0 - 1.0, ME_DEPTH_NEAR, 1.0));
    float3 dir = normalize(far.xyz / far.w - near.xyz / near.w);
    float3 l = (skyLuminance(dir) + sunDisk(dir)) * sky.sky0.y;  // pre-exposed
    return float4(min(l, 60000.0), 1);
}

// ------------------------------------------------------------------------------ aerial perspective
// Applied to what the opaque pass drew: color = in-scattering + color x transmittance (the blend
// state: src ONE, dst SRC_ALPHA). tex0 = depth, aerial = the volume (csAerialPerspective: slice s
// holds the integral up to (s + 1) x slice length, per lux of sun at the top of the atmosphere).
[[vk::binding(4, 0)]] Sampler2DArray aerial;

float4 aerialSample(float distanceKm, float2 uv)
{
    float slices = sky.ap.x;
    float f = distanceKm / (sky.ap.y / slices) - 1.0;  // 0 = the end of slice 0
    if (f < 0.0)
    {
        float4 first = aerial.SampleLevel(float3(uv, 0), 0);
        float w = atmFirstSlice(distanceKm, sky.ap.y / slices);
        return float4(first.rgb * w, lerp(1.0, first.a, w));
    }
    f = min(f, slices - 1.0);
    float s0 = floor(f);
    float s1 = min(s0 + 1.0, slices - 1.0);
    return lerp(aerial.SampleLevel(float3(uv, s0), 0), aerial.SampleLevel(float3(uv, s1), 0), f - s0);
}

[shader("fragment")]
float4 psAerialPerspective(SkyVaryings v) : SV_Target
{
    float depth = ME_LOAD(tex0, int3(int2(v.position.xy), 0)).r;
    if (meDepthIsFar(depth))
        return float4(0, 0, 0, 1);  // the sky: already has it
    float4 world = mul(skyColumns(sky.invViewProj[0], sky.invViewProj[1], sky.invViewProj[2], sky.invViewProj[3]), float4(v.uv * 2.0 - 1.0, depth, 1.0));
    float distanceKm = length(world.xyz / world.w - sky.cameraWorld.xyz) * 1e-3 * sky.ap.z;
    float4 ap = aerialSample(distanceKm, v.uv);
    return float4(min(ap.rgb * sky.sunDir.w * sky.sky0.y, 60000.0), ap.a);
}
