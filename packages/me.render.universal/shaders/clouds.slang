// Volumetric clouds (src/Clouds.cpp): a layer of the atmosphere between two spheres around the
// planet, shaped by tileable Perlin-Worley / Worley noise (cloudnoise.slang) and a weather map
// (coverage, type), ray-marched at a reduced resolution with a different offset every frame and
// accumulated over frames; lit by the sun (light march, Beer + powder, two-lobe phase) and the
// sky's ambient light; hazed by the aerial perspective. A 2D cloud layer can be drawn above them,
// and a map of the clouds' transmittance towards the sun shadows the ground (meCloudShadow).
// Set 0 is the scene's frame set, set 1 the clouds'.
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_fog.slang"

struct CloudParams
{
    float4 shell;      // x = base altitude, y = top altitude (m, world y), z = planet radius (m), w = extinction per unit density (1/m)
    float4 shape;      // x = coverage, y = shape frequency (1/m), z = erosion, w = detail frequency (1/m)
    float4 wind;       // xy = offset (m), z = ambient dimmer, w = sun dimmer
    float4 light;      // x = powder, y = steps, z = light steps, w = this frame's offset (0..1)
    float4 weather;    // x = 1 weather map, y = 1 / its size (1/m), z = density, w = time
    float4 layer;      // x = altitude (m), y = 1 / size (1/m), z = coverage, w = opacity
    float4 layerTint;  // rgb = tint, w = 1 on
    float4 layerWind;  // xy = offset (m), z = 1 volumetric clouds, w = history weight
    float4 size;       // xy = cloud texture size, zw = 1 / size
    float4 prevViewProj[4];
    float4 shadow;     // xy = world xz of the shadow map's center, z = its size (m), w = opacity
    float4 misc;       // x = history exposure ratio, y = 1 the 2D layer has a texture
};

[[vk::binding(0, 1)]] ConstantBuffer<CloudParams> cloud;
[[vk::binding(1, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;
[[vk::binding(2, 1)]] Sampler3D shapeNoise;   // repeat
[[vk::binding(3, 1)]] Sampler3D detailNoise;  // repeat
[[vk::binding(4, 1)]] Sampler2D weatherMap;   // repeat: the weather map (march) / the 2D layer's texture (apply)
[[vk::binding(5, 1)]] Sampler2D history;      // clamp: last frame's clouds (march) / this frame's (apply)
[[vk::binding(6, 1)]] Sampler2D depthTexture; // clamp: the camera depth (apply)

static const float CLOUD_PI = 3.14159265358979;

float cremap(float v, float a, float b, float c, float d) { return c + (v - a) / max(b - a, 1e-5) * (d - c); }

// Distances along a ray (origin relative to the planet's center) to a sphere: near, far (or -1).
float2 cloudSphere(float3 o, float3 d, float r)
{
    float b = dot(o, d);
    float c = dot(o, o) - r * r;
    float disc = b * b - c;
    if (disc < 0.0)
        return float2(-1, -1);
    float s = sqrt(disc);
    return float2(-b - s, -b + s);
}

// Where a view ray is inside the cloud layer: start, end (end <= start: nowhere).
float2 cloudInterval(float3 cameraWS, float3 d)
{
    float R = cloud.shell.z;
    float3 o = float3(cameraWS.x, cameraWS.y + R, cameraWS.z);
    float h = length(o);
    float rb = R + cloud.shell.x, rt = R + cloud.shell.y;
    float2 ground = cloudSphere(o, d, R);
    float2 inner = cloudSphere(o, d, rb);
    float2 outer = cloudSphere(o, d, rt);
    float start, end;
    if (h < rb)
    {
        if (ground.x > 0.0)
            return float2(0, -1);  // the planet is in the way
        start = inner.y;
        end = outer.y;
    }
    else if (h < rt)
    {
        start = 0.0;
        end = inner.x > 0.0 ? inner.x : outer.y;
    }
    else
    {
        if (outer.x < 0.0)
            return float2(0, -1);
        start = outer.x;
        end = inner.x > 0.0 ? inner.x : outer.y;
    }
    return float2(max(start, 0.0), min(end, start + 60000.0));
}

float cloudAltitudeFraction(float3 p)
{
    float R = cloud.shell.z;
    float h = length(float3(p.x, p.y + R, p.z)) - R;
    return saturate((h - cloud.shell.x) / max(cloud.shell.y - cloud.shell.x, 1.0));
}

// Coverage and type (0 stratus .. 1 cumulus) at a point.
float2 cloudWeather(float3 p)
{
    float2 xz = p.xz + cloud.wind.xy;
    if (cloud.weather.x > 0.5)
        return weatherMap.SampleLevel(xz * cloud.weather.y, 0).rg;
    // procedural: Worley noise at two scales (cells of a few kilometers: single clouds and their groups; mean ~0.48,
    // deviation ~0.1), thresholded so that about `coverage` of the sky is covered. A soft threshold: coverage fades
    // over a wide band, so the density's own noise shapes the cloud's sides (a sharp one cut vertical walls).
    float n = shapeNoise.SampleLevel(float3(xz * 0.00005, 0.37), 0).g * 0.6 + shapeNoise.SampleLevel(float3(xz * 0.00014, 0.71), 0).b * 0.4;
    float threshold = 0.48 - 0.4 * (cloud.shape.x - 0.5);
    float coverage = saturate((n - threshold + 0.06) / 0.22) * saturate(cloud.shape.x * 4.0);
    float type = shapeNoise.SampleLevel(float3(xz * 0.00002, 0.11), 0).b;
    return float2(coverage, type);
}

// Density by altitude for a cloud type: thin, flat stratus near the base .. tall cumulus. A quick, smooth rise at
// the base (a flat bottom) and a round falloff towards the top: with the coverage remap below, a cloud gets narrower
// with height, so its top is a dome instead of the cut-off column a flat profile makes.
float cloudHeightGradient(float h, float type)
{
    float top = lerp(0.25, 1.0, type * type);  // most clouds are low and wide; a few reach the top of the layer
    float x = saturate(h / top);
    float base = smoothstep(0.0, 0.1, x);
    float dome = sqrt(saturate(1.0 - x * x));  // a quarter circle: full in the middle, round at the top
    return base * dome;
}

float cloudDensity(float3 p, bool detail)
{
    float h = cloudAltitudeFraction(p);
    float2 w = cloudWeather(p);
    // The coverage shrinks with height (the profile): near the top only the strongest billows stay, so a cloud gets
    // narrower upwards and ends in domes; at its edges (weather coverage fading out) the noise cuts its sides. Scaling
    // the density by the profile and the weather instead (as before) kept the 2D footprint at every height: columns.
    float coverage = w.x * cloudHeightGradient(h, w.y);
    if (coverage <= 0.04)  // nothing of the noise would pass the threshold below: no 3D lookups in clear sky
        return 0.0;
    float3 q = p + float3(cloud.wind.x, 0, cloud.wind.y) + float3(1, 0, 0) * h * 200.0;  // tops lean with the wind
    float4 n = shapeNoise.SampleLevel(q * cloud.shape.y, 0);
    float fbm = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
    float shape = saturate(cremap(n.r, fbm - 1.0, 1.0, 0.0, 1.0));  // billowy Perlin-Worley, eroded by Worley
    // That noise lies mostly between 0.72 and 1 (Perlin-Worley is bright, its erosion mild): spread over 0..1 first,
    // or a fully covered spot is solid and the cloud is its 2D footprint pulled up (the old vertical "columns")
    shape = saturate((shape - 0.72) / 0.28);
    float base = saturate(cremap(shape, 1.0 - coverage * 0.95, 1.0, 0.0, 1.0)) * saturate(coverage * 2.0);
    if (base <= 0.0)
        return 0.0;
    if (detail && cloud.shape.z > 0.0)
    {
        float3 dn = detailNoise.SampleLevel(q * cloud.shape.w, 0).rgb;
        float dfbm = dn.r * 0.625 + dn.g * 0.25 + dn.b * 0.125;
        float erode = lerp(dfbm, 1.0 - dfbm, saturate(h * 5.0));  // wispy at the base, billowy above
        base = saturate(cremap(base, erode * 0.35 * cloud.shape.z, 1.0, 0.0, 1.0));
    }
    return base * cloud.weather.z;
}

float cloudHG(float c, float g) { return (1.0 - g * g) / (4.0 * CLOUD_PI * pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5)); }
float cloudPhase(float c) { return lerp(cloudHG(c, -0.25), cloudHG(c, 0.75), 0.7); }

// Optical depth from p towards the sun through the clouds (a few growing steps). `jitter` (0..1, different per
// pixel and frame) shifts where the steps sample: with only a few of them, fixed positions draw bright and dark
// streaks along the sun's direction; shifted, the frames' accumulation averages them out.
float cloudLightDepth(float3 p, float3 l, float jitter = 0.5)
{
    int steps = int(cloud.light.z);
    float depth = 0.0;
    float t = 0.0;
    float stepLength = (cloud.shell.y - cloud.shell.x) / float(steps) * 0.5;
    for (int i = 0; i < steps; ++i)
    {
        float dt = stepLength * (1.0 + float(i) * 0.6);
        t += dt;
        depth += cloudDensity(p + l * (t - dt * jitter), i < 3) * dt;
    }
    return depth * cloud.shell.w;
}

// The clouds along a ray: rgb = light scattered towards the camera (pre-exposed, hazed by the
// air), a = transmittance.
float4 cloudMarch(float3 o, float3 d, float offset)
{
    float2 range = cloudInterval(o, d);
    if (range.y <= range.x)
        return float4(0, 0, 0, 1);
    int steps = int(cloud.light.y);
    float len = range.y - range.x;
    float dt = len / float(steps);
    float3 l = meMainLightDirection();
    float3 sun = meMainLightColor() * CLOUD_PI * cloud.wind.w;  // illuminance, pre-exposed
    float phase = cloudPhase(dot(d, l));
    float3 ambient = meAmbientAverage() * cloud.wind.z;
    float3 scattered = 0;
    float transmittance = 1.0;
    float weightedDistance = 0.0, weight = 0.0;
    float t = range.x + dt * offset;
    for (int i = 0; i < steps && transmittance > 0.01; ++i, t += dt)
    {
        float3 p = o + d * t;
        float density = cloudDensity(p, true);
        if (density <= 0.0)
            continue;
        float extinction = density * cloud.shell.w;
        // the thin edges of the billows (most of the samples of puffy clouds) are lit almost fully anyway: no light march
        float lightDepth = density > 0.12 ? cloudLightDepth(p, l, frac(offset + float(i) * 0.618)) : 0.0;
        // Beer with a softer second term for multiple scattering, darker edges facing the sun (powder)
        float beer = max(exp(-lightDepth), exp(-lightDepth * 0.25) * 0.7);
        float powder = lerp(1.0, 1.0 - exp(-extinction * 2.0 * 400.0), cloud.light.x);
        float h = cloudAltitudeFraction(p);
        float3 light = sun * beer * powder * phase + ambient * lerp(0.4, 1.0, h);
        float sampleT = exp(-extinction * dt);
        scattered += transmittance * light * (1.0 - sampleT);  // albedo 1: scattering = extinction
        weightedDistance += t * transmittance * (1.0 - sampleT);
        weight += transmittance * (1.0 - sampleT);
        transmittance *= sampleT;
    }
    if (weight <= 0.0)
        return float4(0, 0, 0, 1);
    // the air between the camera and the clouds
    float3 p = o + d * (weightedDistance / weight);
    float opacity = 1.0 - transmittance;
    float3 hazed = meApplyAtmosphere(scattered / max(opacity, 1e-4), p) * opacity;
    return float4(hazed, transmittance);
}

float cloudNoise2D(float2 uv)  // interleaved gradient noise
{
    return frac(52.9829189 * frac(dot(uv, float2(0.06711056, 0.00583715))));
}

float3 cloudViewDir(float2 uv, out float3 origin)
{
    float2 ndc = uv * 2.0 - 1.0;
    float4 far = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_FAR, 1.0));
    float4 near = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_NEAR, 1.0));
    float3 farP = far.xyz / far.w, nearP = near.xyz / near.w;
    origin = meFrame.cameraPos.w > 0.5 ? nearP : meFrame.cameraPos.xyz;
    return normalize(farP - nearP);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csClouds(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(cloud.size.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * cloud.size.zw;
    float3 o;
    float3 d = cloudViewDir(uv, o);
    float offset = frac(cloudNoise2D(float2(id.xy)) + cloud.light.w);
    float4 c = cloudMarch(o, d, offset);
    // last frame's clouds in this direction (they are far away: direction-only reprojection)
    if (cloud.layerWind.w > 0.0)
    {
        float4x4 prev = meColumns(cloud.prevViewProj[0], cloud.prevViewProj[1], cloud.prevViewProj[2], cloud.prevViewProj[3]);
        float4 clip = mul(prev, float4(o + d * 1.0e5, 1.0));
        if (clip.w > 1e-5)
        {
            float2 puv = clip.xy / clip.w * 0.5 + 0.5;
            if (all(puv >= 0.0) && all(puv <= 1.0))
            {
                float4 h = history.SampleLevel(puv, 0);
                h.rgb *= cloud.misc.x;
                c = lerp(c, h, cloud.layerWind.w);
            }
        }
    }
    outImage.Store(id.xy, c);
}

// ---- the clouds' effect on the sky's ambient light and reflections: 64 directions over the
// upper hemisphere; the sky's harmonics are scaled by the average transmittance and the clouds'
// average light is added (harmonics[0].w = transmittance, harmonics[1..3].w = cloud light, cube units)
[[vk::binding(7, 1)]] RWStructuredBuffer<float4> skyHarmonics;
groupshared float4 sCloudAmbient[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void csCloudAmbient(uint index : SV_GroupIndex)
{
    // Fibonacci directions, cosine-ish distribution over the upper hemisphere
    float y = 1.0 - (float(index) + 0.5) / 64.0;
    float r = sqrt(max(1.0 - y * y, 0.0));
    float phi = float(index) * 2.39996323;
    float3 d = float3(r * cos(phi), max(y, 0.05), r * sin(phi));
    d = normalize(d);
    float3 o = meFrame.cameraPos.xyz;
    float2 range = cloudInterval(o, d);
    float3 light = 0;
    float transmittance = 1.0;
    if (range.y > range.x)
    {
        const int kSteps = 12;
        float dt = (range.y - range.x) / kSteps;
        float3 l = meMainLightDirection();
        float3 sun = meMainLightColor() * CLOUD_PI * cloud.wind.w;
        float phase = cloudPhase(dot(d, l));
#if ME_BACKEND_WEBGPU
        // meAmbientAverage() reads the frame set's meSkyHarmonics, the buffer this pass writes: WGSL allows one
        // usage of a buffer per dispatch, so the same value comes through skyHarmonics here
        float3 ambient = (meSkyLighting() ? skyHarmonics[0].rgb * (0.282095 * meFrame.sky.w)
                                          : (meFrame.ambientSky.rgb + 2.0 * meFrame.ambientEquator.rgb + meFrame.ambientGround.rgb) * 0.25) *
                         cloud.wind.z;
#else
        float3 ambient = meAmbientAverage() * cloud.wind.z;
#endif
        for (int i = 0; i < kSteps && transmittance > 0.01; ++i)
        {
            float3 p = o + d * (range.x + dt * (i + 0.5));
            float density = cloudDensity(p, false);
            if (density <= 0.0)
                continue;
            float extinction = density * cloud.shell.w;
            float lightDepth = cloudLightDepth(p, l);
            float beer = max(exp(-lightDepth), exp(-lightDepth * 0.25) * 0.7);
            float3 lit = sun * beer * phase + ambient * lerp(0.4, 1.0, cloudAltitudeFraction(p));
            float sampleT = exp(-extinction * dt);
            light += transmittance * lit * (1.0 - sampleT);
            transmittance *= sampleT;
        }
    }
    sCloudAmbient[index] = float4(light, transmittance);
    GroupMemoryBarrierWithGroupSync();
    for (uint s = 32; s > 0; s >>= 1)
    {
        if (index < s)
            sCloudAmbient[index] += sCloudAmbient[index + s];
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0)
    {
        float4 avg = sCloudAmbient[0] / 64.0;
        float3 cube = avg.rgb * cloud.misc.z;  // pre-exposed -> the cube's units
        float t = avg.a;
        // only the upper half of the sphere has clouds: half of it changes
        float keep = 0.5 + 0.5 * t;
        for (int k = 0; k < 9; ++k)
        {
            float4 h = skyHarmonics[k];
            h.rgb *= keep;
            skyHarmonics[k] = h;
        }
        float4 h0 = skyHarmonics[0];
        h0.rgb += cube * 0.5 / 0.282095;
        h0.w = t;
        skyHarmonics[0] = h0;
        skyHarmonics[1].w = cube.r;
        skyHarmonics[2].w = cube.g;
        skyHarmonics[3].w = cube.b;
    }
}

// ---- the cloud shadow map: transmittance towards the sun through the layer, per world xz
[shader("compute")]
[numthreads(8, 8, 1)]
void csCloudShadows(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(cloud.size.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * cloud.size.zw;
    float2 xz = cloud.shadow.xy + (uv - 0.5) * cloud.shadow.z;
    float3 l = meMainLightDirection();
    float result = 1.0;
    if (l.y > 0.01)
    {
        float3 p = float3(xz.x, cloud.shell.x, xz.y);
        float len = (cloud.shell.y - cloud.shell.x) / l.y;
        const int kSteps = 16;
        float dt = len / kSteps;
        float depth = 0.0;
        for (int i = 0; i < kSteps; ++i)
            depth += cloudDensity(p + l * (dt * (i + 0.5)), false) * dt;
        result = lerp(1.0, exp(-depth * cloud.shell.w), cloud.shadow.w);
    }
    outImage.Store(id.xy, float4(result, result, result, 1));
}

// ---- applied to the sky: the 2D layer, then the volumetric clouds in front of it
struct CloudVaryings
{
    float4 position : SV_Position;
    float2 uv;
};

[shader("vertex")]
CloudVaryings vsClouds(uint vertexId : SV_VulkanVertexID)
{
    CloudVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

// The 2D layer in a direction: rgb = light (pre-exposed), a = opacity.
float4 cloudLayer(float3 o, float3 d)
{
    float R = cloud.shell.z;
    float3 oc = float3(o.x, o.y + R, o.z);
    float2 hit = cloudSphere(oc, d, R + cloud.layer.x);
    float t = hit.y;
    if (t <= 0.0 || length(oc) > R + cloud.layer.x)
        return 0;
    float3 p = o + d * t;
    float2 uv = (p.xz + cloud.layerWind.xy) * cloud.layer.y;
    float n;
    if (cloud.misc.y > 0.5)  // a texture of its own (r = density; bound as the weather map here)
        n = weatherMap.SampleLevel(uv, 0).r;
    else
        n = shapeNoise.SampleLevel(float3(uv, 0.53), 0).r * 0.6 + shapeNoise.SampleLevel(float3(uv * 3.1, 0.29), 0).g * 0.4;
    float a = saturate(cremap(n, 1.0 - cloud.layer.z, 1.0, 0.0, 1.0)) * cloud.layer.w;
    if (a <= 0.0)
        return 0;
    float3 l = meMainLightDirection();
    float3 light = meMainLightColor() * CLOUD_PI * cloudPhase(dot(d, l)) * 0.6 + meAmbientAverage();
    light *= cloud.layerTint.rgb;
    return float4(meApplyAtmosphere(light, p), a);
}

[shader("fragment")]
float4 psClouds(CloudVaryings v) : SV_Target
{
    float depth = ME_LOAD(depthTexture, int3(int2(v.position.xy), 0)).r;
    if (!meDepthIsFar(depth))
        return float4(0, 0, 0, 1);  // something is in front of the sky
    float3 o;
    float3 d = cloudViewDir(v.uv, o);
    float4 result = float4(0, 0, 0, 1);
    if (cloud.layerTint.w > 0.5)
    {
        float4 layer = cloudLayer(o, d);
        result = float4(layer.rgb * layer.a, 1.0 - layer.a);
    }
    if (cloud.layerWind.z > 0.5)
    {
        float4 c = history.SampleLevel(v.uv, 0);  // this frame's volumetric clouds (upsampled)
        result = float4(result.rgb * c.a + c.rgb, result.a * c.a);
    }
    return float4(min(result.rgb, 60000.0), result.a);
}
