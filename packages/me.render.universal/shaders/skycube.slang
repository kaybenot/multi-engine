// The sky as a small cubemap (src/Sky.cpp): rendered a few faces per frame, prefiltered for
// rough reflections (GGX, one roughness per mip) and projected onto spherical harmonics for the
// ambient light. Values are nits x sky.sky0.z (a fixed scale: independent of the exposure).
// Also the aerial perspective volume: in-scattering and transmittance from the camera to 32
// distances (slices) per screen cell, applied to everything drawn (sky.slang has the LUTs).
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_sky_params.slang"

[[vk::binding(1, 0)]] Sampler2D tex0;    // transmittance
[[vk::binding(2, 0)]] Sampler2D tex1;    // sky view / multiple scattering
[[vk::binding(3, 0)]] Sampler2D tex2;    // panorama (cubemap sky)
[[vk::binding(4, 0)]] SamplerCube cube;  // the sky cubemap (prefilter, harmonics)
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2DArray)<float4> outArray;
[[vk::binding(6, 0)]] RWStructuredBuffer<float4> harmonics;  // 9 x rgb

struct SkyPush
{
    float4 a;  // prefilter: x = roughness, y = mip size, z = source mip count; harmonics: x = samples per face side
};
[[vk::push_constant]] ConstantBuffer<SkyPush> push;

float3 transmittanceTo(float3 p, float3 sunDir) { return tex0.SampleLevel(atmTransmittanceUv(sky.atmosphere, p, sunDir), 0).rgb; }
float3 multiScattering(float3 p, float3 sunDir) { return tex1.SampleLevel(atmTransmittanceUv(sky.atmosphere, p, sunDir), 0).rgb; }

// Direction of a cube texel (face order +X, -X, +Y, -Y, +Z, -Z; Vulkan conventions).
float3 cubeDir(uint face, float2 uv)
{
    float2 c = uv * 2.0 - 1.0;
    float3 d;
    if (face == 0) d = float3(1, -c.y, -c.x);
    else if (face == 1) d = float3(-1, -c.y, c.x);
    else if (face == 2) d = float3(c.x, 1, c.y);
    else if (face == 3) d = float3(c.x, -1, -c.y);
    else if (face == 4) d = float3(c.x, -c.y, 1);
    else d = float3(-c.x, -c.y, -1);
    return normalize(d);
}

// The panorama around a direction, averaged (its mips) over about `solidAngle`: a small sun counts wherever its texels lie.
float3 panorama(float3 dir, float solidAngle)
{
    if (sky.cubemap.z < 0.5)
        return 0;
    float texel = 4.0 * ATM_PI * ATM_PI / (sky.cubemap.w * sky.cubemap.w);  // solid angle of a texel at its horizon
    float mip = max(0.5 * log2(solidAngle / texel), 0.0);
    return tex2.SampleLevel(skyEquirectUv(dir), mip).rgb * sky.cubemap.y * sky.cubeTint.rgb;
}

float3 skyLuminance(float3 dir)
{
    uint type = uint(sky.sky0.x);
    if (type == 1)
        return skyGradient(dir);
    if (type == 2)
        return panorama(dir, 4.0 * ATM_PI / (6.0 * sky.faces.z * sky.faces.z));
    MEAtmosphere a = sky.atmosphere;
    float3 p = sky.camera.xyz;
    float h = length(p);
    float3 l = tex1.SampleLevel(skyViewUv(dir, p / h, sky.sunDir.xyz, h, a.radii.x), 0).rgb * sky.sunDir.w * sky.sunColor.rgb;
    // below the horizon: the lit ground seen through the air (a plausible dark floor for reflections)
    if (atmRaySphere(p, dir, a.radii.x) > 0.0)
    {
        float3 g = sky.atmosphere.ground.rgb / ATM_PI * saturate(sky.sunDir.y) * transmittanceTo(normalize(p) * a.radii.x, sky.sunDir.xyz) *
                   sky.sunDir.w * sky.sunColor.rgb;
        l += g * 0.5;
    }
    return l + sky.night.rgb;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSkyFaces(uint3 id : SV_DispatchThreadID)
{
    uint size = uint(sky.faces.z);
    if (id.x >= size || id.y >= size)
        return;
    uint face = uint(sky.faces.x) + id.z;
    float3 dir = cubeDir(face, (float2(id.xy) + 0.5) / size);
    float3 l = skyLuminance(dir);
    if (sky.faces.w > 0.5 && uint(sky.sky0.x) == 3)
    {
        // the sun as a wider, dimmer disk (a texel is far bigger than the sun): same energy
        float c = dot(dir, sky.sunDir.xyz);
        float texelAngle = 2.0 / size;
        float edge = cos(texelAngle * 1.5);
        if (c > edge && atmRaySphere(sky.camera.xyz, dir, sky.atmosphere.radii.x) <= 0.0)
            l += transmittanceTo(sky.camera.xyz, dir) * sky.sunDir.w * sky.sunColor.rgb / (2.0 * ATM_PI * (1.0 - edge)) * 0.25;
    }
    outArray.Store(uint3(id.xy, face), float4(min(l * sky.sky0.z, 60000.0), 1));
}

// ---- prefiltered mips (GGX, split sum): roughness push.a.x, the mip being written is outArray
float radicalInverse(uint b)
{
    b = (b << 16u) | (b >> 16u);
    b = ((b & 0x55555555u) << 1u) | ((b & 0xAAAAAAAAu) >> 1u);
    b = ((b & 0x33333333u) << 2u) | ((b & 0xCCCCCCCCu) >> 2u);
    b = ((b & 0x0F0F0F0Fu) << 4u) | ((b & 0xF0F0F0F0u) >> 4u);
    b = ((b & 0x00FF00FFu) << 8u) | ((b & 0xFF00FF00u) >> 8u);
    return float(b) * 2.3283064365386963e-10;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSkyPrefilter(uint3 id : SV_DispatchThreadID)
{
    uint size = uint(push.a.y);
    if (id.x >= size || id.y >= size)
        return;
    uint face = uint(sky.faces.x) + id.z;
    float3 n = cubeDir(face, (float2(id.xy) + 0.5) / size);
    float roughness = push.a.x;
    float a = roughness * roughness;
    float3 up = abs(n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 tx = normalize(cross(up, n));
    float3 ty = cross(n, tx);
    const uint kSamples = 64;
    float3 sum = 0;
    float weight = 0;
    float baseSize = sky.faces.z;
    for (uint i = 0; i < kSamples; ++i)
    {
        float2 xi = float2(float(i) / kSamples, radicalInverse(i));
        float phi = 2.0 * ATM_PI * xi.x;
        float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
        float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
        float3 h = tx * (sinTheta * cos(phi)) + ty * (sinTheta * sin(phi)) + n * cosTheta;
        float3 l = 2.0 * dot(n, h) * h - n;
        float ndl = dot(n, l);
        if (ndl <= 0)
            continue;
        // sample a blurrier mip where the lobe is wide (fewer samples, no fireflies)
        float d = (a * a - 1.0) * cosTheta * cosTheta + 1.0;
        float pdf = (a * a) / (ATM_PI * d * d) * 0.25;
        float saTexel = 4.0 * ATM_PI / (6.0 * baseSize * baseSize);
        float saSample = 1.0 / (kSamples * pdf + 1e-4);
        float mip = roughness == 0 ? 0 : clamp(0.5 * log2(saSample / saTexel) + 1.0, 0.0, push.a.z - 1.0);
        // a panorama has all of its mips (the cube's are being written): a lobe's part of it, averaged, instead of one texel
        float3 light = uint(sky.sky0.x) == 2 ? min(panorama(l, saSample * 4.0) * sky.sky0.z, 60000.0) : cube.SampleLevel(l, mip).rgb;
        sum += light * ndl;
        weight += ndl;
    }
    outArray.Store(uint3(id.xy, face), float4(sum / max(weight, 1e-4), 1));
}

// ---- spherical harmonics (L2) of the cubemap, convolved with the cosine lobe and divided by pi
// (what shaders multiply albedo by: meAmbient). One group of 256 threads.
// [9].x = total solid angle. WGSL pads a float3 in an array to 16 bytes, which would pass its 32 KB of
// workgroup memory: there the coefficients are 28 floats per thread.
#if ME_BACKEND_WEBGPU
groupshared float sSHf[256][28];
float3 shGet(uint i, int k) { return k == 9 ? float3(sSHf[i][27], 0, 0) : float3(sSHf[i][k * 3], sSHf[i][k * 3 + 1], sSHf[i][k * 3 + 2]); }
void shSet(uint i, int k, float3 v)
{
    if (k == 9) { sSHf[i][27] = v.x; return; }
    sSHf[i][k * 3] = v.x; sSHf[i][k * 3 + 1] = v.y; sSHf[i][k * 3 + 2] = v.z;
}
#else
groupshared float3 sSH[256][10];
float3 shGet(uint i, int k) { return sSH[i][k]; }
void shSet(uint i, int k, float3 v) { sSH[i][k] = v; }
#endif

[shader("compute")]
[numthreads(256, 1, 1)]
void csSkyHarmonics(uint index : SV_GroupIndex)
{
    uint size = uint(push.a.x);  // samples per face side: half of the cube's, each the average of the 4 texels around it
    float3 c[9];
    for (int k = 0; k < 9; ++k)
        c[k] = 0;
    float total = 0;
    for (uint t = index; t < 6 * size * size; t += 256)
    {
        uint face = t / (size * size);
        uint xy = t % (size * size);
        float2 uv = (float2(xy % size, xy / size) + 0.5) / size;
        float3 d = cubeDir(face, uv);
        float2 q = uv * 2.0 - 1.0;
        float w = 4.0 / pow(1.0 + dot(q, q), 1.5) * (4.0 / (size * size));  // solid angle of the texel
        float3 l = cube.SampleLevel(d, 0).rgb * w;
        c[0] += l * 0.282095;
        c[1] += l * 0.488603 * d.y;
        c[2] += l * 0.488603 * d.z;
        c[3] += l * 0.488603 * d.x;
        c[4] += l * 1.092548 * d.x * d.y;
        c[5] += l * 1.092548 * d.y * d.z;
        c[6] += l * 0.315392 * (3.0 * d.z * d.z - 1.0);
        c[7] += l * 1.092548 * d.x * d.z;
        c[8] += l * 0.546274 * (d.x * d.x - d.y * d.y);
        total += w;
    }
    for (int k = 0; k < 9; ++k)
        shSet(index, k, c[k]);
    shSet(index, 9, float3(total, 0, 0));
    GroupMemoryBarrierWithGroupSync();
    for (uint s = 128; s > 0; s >>= 1)
    {
        if (index < s)
            for (int k = 0; k < 10; ++k)
                shSet(index, k, shGet(index, k) + shGet(index + s, k));
        GroupMemoryBarrierWithGroupSync();
    }
    if (index == 0)
    {
        // the texels' solid angles sum to 4 pi; convolved with the cosine lobe (pi, 2pi/3, pi/4) and / pi
        float norm = 4.0 * ATM_PI / max(shGet(0, 9).x, 1e-4);
        harmonics[0] = float4(shGet(0, 0) * norm, 1);  // w: the clouds' transmittance (clouds.slang: csCloudAmbient)
        for (int k = 1; k < 4; ++k)
            harmonics[k] = float4(shGet(0, k) * norm * (2.0 / 3.0), 0);
        for (int k = 4; k < 9; ++k)
            harmonics[k] = float4(shGet(0, k) * norm * 0.25, 0);
    }
}

// ---- aerial perspective: 32 slices of the view frustum up to sky.ap.y km
[shader("compute")]
[numthreads(8, 8, 1)]
void csAerialPerspective(uint3 id : SV_DispatchThreadID)
{
    uint size = uint(sky.lut.x);
    if (id.x >= size || id.y >= size)
        return;
    float2 uv = (float2(id.xy) + 0.5) / size;
    float4 far = mul(skyColumns(sky.invViewProj[0], sky.invViewProj[1], sky.invViewProj[2], sky.invViewProj[3]), float4(uv * 2.0 - 1.0, ME_DEPTH_FAR, 1.0));
    float4 near = mul(skyColumns(sky.invViewProj[0], sky.invViewProj[1], sky.invViewProj[2], sky.invViewProj[3]), float4(uv * 2.0 - 1.0, ME_DEPTH_NEAR, 1.0));
    float3 d = normalize(far.xyz / far.w - near.xyz / near.w);
    MEAtmosphere a = sky.atmosphere;
    float3 p = sky.camera.xyz;
    float cosTheta = dot(d, sky.sunDir.xyz);
    float pr = atmRayleighPhase(cosTheta), pm = atmMiePhase(cosTheta, a.mie.z);
    float3 lum = 0, T = 1;
    float t = 0;
    uint slices = uint(sky.ap.x);
    float sliceLength = sky.ap.y / slices;
    for (uint s = 0; s < slices; ++s)
    {
        // two steps per slice
        for (int k = 0; k < 2; ++k)
        {
            float dt = sliceLength * 0.5;
            float3 q = p + d * (t + dt * 0.5);
            t += dt;
            q *= max(a.radii.x / length(q), 1.0);  // below the ground: the air right above it, so a view has no edge at the horizon
            float3 rs, ext;
            float ms;
            atmScattering(a, q, rs, ms, ext);
            float3 sampleT = exp(-dt * ext);
            float3 inScattering = (rs * pr + ms * pm) * transmittanceTo(q, sky.sunDir.xyz) + (rs + ms) * multiScattering(q, sky.sunDir.xyz);
            lum += T * (inScattering - inScattering * sampleT) / max(ext, 1e-6);
            T *= sampleT;
        }
        outArray.Store(uint3(id.xy, s), float4(lum * sky.sunColor.rgb, dot(T, float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0))));
    }
}
