// Multi Engine shader library: material types (docs/design/material-types.md). A shader graph's "Type" adds one thing to
// the standard metallic surface: skin, leaves, clear coat, cloth, glass. The generated shader defines ME_SURFACE_TYPE
// before its includes; without it (the standard type, terrain, grass, particles, ...) nothing of this file is compiled,
// so the others pay nothing for it. Included by me_lighting.slang, which calls in here at three places: meBrdf (what the
// type changes about the surface), every light (meTypeLight), and the light of the surroundings (meTypeAmbient). Glass
// also shows what is behind it: meGlass, from psMain.
#pragma once
#include "me_core.slang"

// Must match SurfaceType in me/assets/Material.h. (macros: #if needs them)
#define ME_SURFACE_STANDARD 0
#define ME_SURFACE_SKIN 1
#define ME_SURFACE_LEAVES 2
#define ME_SURFACE_COAT 3
#define ME_SURFACE_CLOTH 4
#define ME_SURFACE_GLASS 5

#ifndef ME_SURFACE_TYPE
#define ME_SURFACE_TYPE ME_SURFACE_STANDARD
#endif

#if ME_SURFACE_TYPE

// What a type adds to MESurface (each uses its own fields).
struct MESurfaceType
{
    float3 geometricNormal;  // world, without the normal map
    // clear coat: a thin layer of lacquer over the surface, smooth where the surface under it is not
    float coat;
    float coatSmoothness;
    // cloth: the fibers that stand off it and catch light at its edges
    float3 sheenColor;
    float sheenRoughness;
    // skin: light that enters it and comes out beside
    float subsurface;       // 0..1: how far
    float3 subsurfaceColor; // of each channel (red goes farthest)
    float thickness;        // 1 = no light comes through, 0 = as thin as an ear
    float radius;           // of the surface's curvature (m)
    float spread;           // 1 = the surface bends, 0 = it is flat: no light past the edge
    // leaves: how much of the light on one side leaves on the other, and its color (x base color)
    float translucency;
    float3 translucencyColor;
    // glass
    float transmission;     // 0..1: how much of what is not reflected goes through
    float ior;
    float depth;            // how much of it the light crosses (m; 0: a thin pane, which does not bend it)
    float3 absorptionColor; // white light is this after absorptionDistance
    float absorptionDistance;
};

// A surface to which its type adds nothing.
MESurfaceType mePlainSurfaceType(float3 normalWS)
{
    MESurfaceType t;
    t.geometricNormal = normalWS;
    t.coat = 0.0;
    t.coatSmoothness = 1.0;
    t.sheenColor = 0;
    t.sheenRoughness = 0.5;
    t.subsurface = 0.0;
    t.subsurfaceColor = 0;
    t.thickness = 1.0;
    t.radius = 0.0;
    t.spread = 1.0;
    t.translucency = 0.0;
    t.translucencyColor = 0;
    t.transmission = 0.0;
    t.ior = 1.5;
    t.depth = 0.0;
    t.absorptionColor = 1;
    t.absorptionDistance = 0.0;
    return t;
}

// The same for the lighting (part of MEBrdf).
struct MEBrdfType
{
    MESurfaceType s;
    float3 through;         // skin, leaves: how much light from behind comes out in front
    float3 width;           // skin: how far past the edge of the light each channel reaches (cosine)
    float coatNdotV;
    float coatPerceptual;
    float coatA;
    float sheenA;
    float under;            // cloth: what the fibers leave for the cloth under them
};

float meMax3(float3 c) { return max(c.r, max(c.g, c.b)); }

// ------------------------------------------------------------------------------ cloth
// "Charlie" distribution (Estevez and Kulla, "Production Friendly Microfacet Sheen BRDF"): fibers standing up, so the
// light comes back at the edges, where the eye looks along the cloth.
float meD_Charlie(float NdotH, float a)
{
    float inv = 1.0 / a;
    float sin2 = max(1.0 - NdotH * NdotH, 0.0078125);
    return (2.0 + inv) * pow(sin2, inv * 0.5) / (2.0 * ME_PI);
}
float meV_Neubelt(float NdotV, float NdotL) { return 1.0 / (4.0 * max(NdotL + NdotV - NdotL * NdotV, 1e-4)); }
// How much of the light from all around the fibers send to the eye: a fit of the integral of the two above (roughness
// 0.2 to 1: within 0.07, on average 0.013), at most 1.
float meSheenAlbedo(float NdotV, float roughness)
{
    float r = clamp(roughness, 0.2, 1.0);
    float3 q = float3(1.0, r, 1.0 / r);
    float e = dot(q, float3(0.9937, -1.3744, -0.2019)) + dot(q, float3(4.8132, -3.1155, -2.9406)) * NdotV +
              dot(q, float3(-5.3325, 3.5382, 1.6966)) * sqrt(NdotV);
    return min(exp(e), 1.0);
}

// ------------------------------------------------------------------------------ skin
// How bright a surface is lit under the cosine x (-1..1) when light spreads under it by the width s: the cosine with its
// corner at 0 rounded off, so the light fades past the edge instead of stopping, and scaled to give back as much light
// as came. Each channel has its own width: the edge turns red.
float3 meSkinDiffuse(float3 x, float3 s)
{
    const float k = 1.7376;
    s = max(s, 0.01);
    float3 e = k * x / s;
    // ln(1 + exp(e)) without an overflow
    float3 soft = s / k * (max(e, 0.0) + log(1.0 + exp(-abs(e))));
    return soft / (1.0 + 1.09 * s * s);
}

// ------------------------------------------------------------------------------ the surface
void meTypeBrdf(MESurface s, inout MEBrdf b)
{
    MEBrdfType t;
    t.s = s.type;
    t.through = 0;
    t.width = 0;
    t.coatNdotV = 1.0;
    t.coatPerceptual = 1.0;
    t.coatA = 1.0;
    t.sheenA = 1.0;
    t.under = 1.0;
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN
    b.f0 = lerp(b.f0, float3(0.028, 0.028, 0.028), 1.0 - saturate(s.metallic));  // (skin: index of refraction 1.4)
    float3 color = saturate(s.type.subsurfaceColor);
    float amount = saturate(s.type.subsurface);
    t.width = 0.4 * amount * saturate(s.type.spread) * color;
    float thin = 1.0 - saturate(s.type.thickness);
    t.through = amount * color * pow(max(float3(thin, thin, thin), 1e-4), 1.0 + 3.0 * (1.0 - color));
#elif ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    t.through = b.diffuseColor * max(s.type.translucencyColor, 0.0) * saturate(s.type.translucency);
    // not more light out than in
    float both = 1.0 / max(1.0, meMax3(b.diffuseColor + t.through));
    b.diffuseColor *= both;
    t.through *= both;
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    t.s.coat = saturate(s.type.coat);
    t.coatNdotV = max(abs(dot(s.type.geometricNormal, b.v)), 1e-4);
    t.coatPerceptual = clamp(1.0 - s.type.coatSmoothness, 0.045, 1.0);
    t.coatA = t.coatPerceptual * t.coatPerceptual;
    // under the lacquer (1.5) instead of air the surface reflects less
    float3 root = sqrt(saturate(b.f0));
    float3 inside = (1.0 - 5.0 * root) / (5.0 - root);
    b.f0 = lerp(b.f0, inside * inside, t.s.coat);
#elif ME_SURFACE_TYPE == ME_SURFACE_CLOTH
    t.s.sheenColor = saturate(s.type.sheenColor);
    t.s.sheenRoughness = clamp(s.type.sheenRoughness, 0.2, 1.0);
    t.sheenA = t.s.sheenRoughness * t.s.sheenRoughness;
    t.under = 1.0 - meMax3(t.s.sheenColor) * meSheenAlbedo(b.NdotV, t.s.sheenRoughness);
#elif ME_SURFACE_TYPE == ME_SURFACE_GLASS
    float f = (s.type.ior - 1.0) / (s.type.ior + 1.0);
    b.f0 = lerp(float3(f * f, f * f, f * f), s.baseColor, saturate(s.metallic));
    b.diffuseColor *= 1.0 - saturate(s.type.transmission);
#endif
    b.type = t;
}

// ------------------------------------------------------------------------------ lights
// True when light from the direction l shows on the surface (its shadow is worth looking up).
bool meTypeLit(MEBrdf b, float3 l)
{
    float x = dot(b.n, l);
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN
    return x > -3.0 * meMax3(b.type.width) || any(b.type.through > 0.002);
#elif ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    return x > 0.0 || any(b.type.through > 0.0);
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    return max(x, dot(b.type.s.geometricNormal, l)) > 0.0;
#else
    return x > 0.0;
#endif
}

// Where the shadow of a light from l is looked up, and with which normal. A surface turned away from the light lies in
// its own shadow, which the light inside skin and leaves passes: a leaf asks on its lit side, skin where the ray that
// enters it on the way to this point does (a chord of the ball its curvature describes).
void meTypeShadowPlace(MEBrdf b, float3 l, inout float3 p, out float3 n)
{
    n = b.n;
#if ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    if (dot(b.n, l) < 0.0)
        n = -b.n;
#elif ME_SURFACE_TYPE == ME_SURFACE_SKIN
    float x = dot(b.type.s.geometricNormal, l);
    n = normalize(b.n + l * saturate(1.0 - x) * 1.5);
    p += l * (2.0 * b.type.s.radius * max(-x, 0.0) + min(0.3 * b.type.s.radius, 0.075) * saturate((0.15 - x) / 0.15));
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    n = b.type.s.geometricNormal;
#endif
}

// One light on the surface: meDirect with what the type adds. coat*: the highlight on the lacquer.
float3 meTypeDirect(MEBrdf b, MELightSample s, MELightSample coat)
{
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN
    float x = dot(b.n, s.l), flat = dot(b.type.s.geometricNormal, s.l);
    MEBrdf shine = b;
    shine.diffuseColor = 0;
    float3 F = meF_Schlick(b.f0, saturate(dot(b.v, normalize(s.l + b.v))));
    // light that spreads far does not see the small bumps: the wider the channel, the smoother its normal
    float3 wrapped = meSkinDiffuse(lerp(float3(x, x, x), float3(flat, flat, flat), saturate(b.type.width * 1.5)), b.type.width);
    return meDirect(shine, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance) +
           (b.diffuseColor * (1.0 - F) * wrapped + b.type.through * saturate(-flat)) * s.radiance;
#elif ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    // most of the light that comes through goes on roughly straight: leaves glow against the sun
    float ahead = saturate(dot(b.v, -s.l));
    ahead *= ahead;
    float lobe = saturate(-dot(b.n, s.l)) * (0.6 + 1.2 * ahead * ahead);
    return meDirect(b, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance) + b.type.through * lobe * s.radiance;
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    float3 n = b.type.s.geometricNormal;
    float3 h = normalize(coat.specularL + b.v);
    float fresnel = meF_Schlick(float3(0.04, 0.04, 0.04), saturate(dot(b.v, h))).x * b.type.s.coat;
    float NdotL = saturate(dot(n, coat.specularL));
    float shine = meD_GGX(saturate(dot(n, h)), coat.specularA * coat.specularA) * meV_SmithGGXCorrelated(b.type.coatNdotV, NdotL, coat.specularA) *
                  fresnel * ME_PI * coat.specularNorm * NdotL;
    return meDirect(b, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance) * (1.0 - fresnel) + shine * s.radiance;
#elif ME_SURFACE_TYPE == ME_SURFACE_CLOTH
    float NdotL = saturate(dot(b.n, s.l));
    float NdotH = saturate(dot(b.n, normalize(s.l + b.v)));
    float3 sheen = b.type.s.sheenColor * (meD_Charlie(NdotH, b.type.sheenA) * meV_Neubelt(b.NdotV, NdotL) * ME_PI * NdotL);
    return meDirect(b, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance) * b.type.under + sheen * s.radiance;
#else
    return meDirect(b, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance);
#endif
}

// A light of the list (s: its sample for the surface itself), without its shadow.
float3 meTypeLight(MEBrdf b, MELight light, MELightSample s, float3 p)
{
    MELightSample coat = s;
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
    MEBrdf c = b;
    c.n = b.type.s.geometricNormal;
    c.a = b.type.coatA;
    coat = meSampleLight(c, light, p);
#endif
    return meTypeDirect(b, s, coat);
}

// The main light, with its shadow. mask: meBaseShadowMask, its shadow beyond the shadow distance.
// ownShadow: what of it reaches the surface past its own relief (me_relief.slang).
float3 meTypeMainLight(MEBrdf b, float3 positionWS, float4 mask, float ownShadow)
{
    MELightSample s;
    s.l = meMainLightDirection();
    s.specularL = s.l;
    s.specularA = b.a;
    s.specularNorm = 1.0;
    s.radiance = meMainLightColor();
    if (meMainLightBaked() || !any(s.radiance > 0) || !meTypeLit(b, s.l))
        return 0;
    float3 p = positionWS, n;
    meTypeShadowPlace(b, s.l, p, n);
    float shadow = meMainLightShadow(p, n, lerp(1.0, meMaskChannel(mask, meFrame.sunColor.w), meFrame.shadowMain.y));
#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT)
    // contact shadows are drawn for what the camera sees: a side turned away is its own shadow there
    float facing = 1.0;
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN || ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    facing = saturate(dot(b.type.s.geometricNormal, s.l) * 4.0);
#endif
    shadow = min(shadow, lerp(1.0, meScreenShadow(positionWS), facing));
#endif
    s.radiance *= min(shadow, ownShadow) * meCloudShadow(positionWS) * meMainLightPattern(positionWS);
    MELightSample coat = s;
    coat.specularA = b.type.coatA;
    return meTypeDirect(b, s, coat);
}

// ------------------------------------------------------------------------------ surroundings
// diffuse: the light on the surface (irradiance / pi), environment: what it reflects, coatEnvironment: what the lacquer
// reflects, visibility: how much of the surroundings reach it (0..1). placeNormal: which way its front is, without the threads
// and bumps of a normal map (mePlaceNormal): what shines through comes from behind all of it. behind: the light there, w: how far it is
// known (meLightBehind).
float3 meTypeAmbient(MEBrdf b, MEBaseLight light, float3 positionWS, float3 placeNormal, float3 diffuse, float4 behind, float3 environment, float3 coatEnvironment, float visibility)
{
    float3 color = b.diffuseColor * diffuse + meEnvBRDF(b.f0, b.perceptual, b.NdotV) * environment;
#if ME_SURFACE_TYPE == ME_SURFACE_SKIN || ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    if (any(b.type.through > 0.002))
    {
        // (light probes know the light there. The sky does not know what stands before it: it counts as far as the front is open)
        const MEBasePlace place = meBasePlace(light, positionWS, -placeNormal, -1.0);
        const float probes = saturate(place.probes.weight);
        color += b.type.through * lerp(meBaseIrradiance(place, -b.n) * lerp(visibility, 1.0, probes), behind.rgb, behind.w * (1.0 - probes));
    }
#elif ME_SURFACE_TYPE == ME_SURFACE_COAT
    float reflected = meEnvBRDF(float3(0.04, 0.04, 0.04), b.type.coatPerceptual, b.type.coatNdotV).x * b.type.s.coat;
    color = color * (1.0 - reflected) + coatEnvironment * reflected;
#elif ME_SURFACE_TYPE == ME_SURFACE_CLOTH
    color = color * b.type.under + b.type.s.sheenColor * meSheenAlbedo(b.NdotV, b.type.s.sheenRoughness) * diffuse;
#endif
    return color;
}

// ------------------------------------------------------------------------------ glass
#if ME_SURFACE_TYPE == ME_SURFACE_GLASS
// The picture so far, taken before the glass was drawn (SceneBehind in C++): rgb with mips, a = view depth (its top left
// pixel's in the mips). One pixel when there is none.
[[vk::binding(0, 2)]] Sampler2D meSceneBehind;

struct MEGlass
{
    float3 color;    // what shows through it
    float3 through;  // how much of what is behind that is
};

// The picture at a mip between two, filtered over 4 x 4 of its pixels (cubic B-spline, 4 samples): a strongly blurred
// picture would show the big pixels of its small mips.
float3 meSceneBehindBlurred(float2 uv, float mip)
{
    if (mip <= 0.01)
        return meSceneBehind.SampleLevel(uv, 0).rgb;
    float2 size = max(floor(meFrame.screen.xy / exp2(floor(mip))), 1.0);
    float2 t = uv * size - 0.5;
    float2 f = frac(t);
    t = floor(t) + 0.5;
    float2 f2 = f * f, f3 = f2 * f;
    float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0;
    float2 w1 = (4.0 - 6.0 * f2 + 3.0 * f3) / 6.0;
    float2 w3 = f3 / 6.0;
    float2 w2 = 1.0 - w0 - w1 - w3;
    float2 g0 = w0 + w1, g1 = w2 + w3;
    float2 a = (t - 1.0 + w1 / g0) / size, b = (t + 1.0 + w3 / g1) / size;
    float3 wide =
        (meSceneBehind.SampleLevel(float2(a.x, a.y), mip).rgb * g0.x + meSceneBehind.SampleLevel(float2(b.x, a.y), mip).rgb * g1.x) * g0.y +
                    (meSceneBehind.SampleLevel(float2(a.x, b.y), mip).rgb * g0.x + meSceneBehind.SampleLevel(float2(b.x, b.y), mip).rgb * g1.x) * g1.y;
    return lerp(meSceneBehind.SampleLevel(uv, 0).rgb, wide, saturate(mip));
}

float2 meGlassUv(float3 positionWS)
{
    float4 clip = meWorldToClip(positionWS);
    return saturate(clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5);
}

MEGlass meGlass(MESurface s, float3 positionWS, float3 viewDirWS)
{
    MEBrdf b = meBrdf(s, viewDirWS);
    float3 n = dot(b.n, b.v) < 0.0 ? -b.n : b.n;
    MEGlass o;
    o.through = saturate(s.type.transmission) * (1.0 - saturate(s.metallic)) * saturate(s.baseColor) * (1.0 - meEnvBRDF(b.f0, b.perceptual, b.NdotV));
    // Into the glass, bent, and on along that ray (where it leaves is not known: like the far side was facing it).
    float ior = max(s.type.ior, 1.0);
    float depth = max(s.type.depth, 0.0);
    float3 ray = depth > 0.0 ? refract(-b.v, n, 1.0 / ior) : -b.v;
    float3 leaves = positionWS + ray * depth;
    if (s.type.absorptionDistance > 0.0)
        o.through *= pow(clamp(s.type.absorptionColor, 1e-4, 1.0), depth / s.type.absorptionDistance);
    uint width, height, mips;
    meSceneBehind.GetDimensions(0, width, height, mips);
    // a rough surface spreads the rays; one that hardly bends them does not
    float perceptual = b.perceptual <= 0.046 ? 0.0 : b.perceptual * saturate(ior * 2.0 - 2.0);
    if (width <= 1u)
    {
        o.color = meBaseReflection(s.light, positionWS, ray, ray, perceptual) * o.through;
        return o;
    }
    float2 uv = meGlassUv(leaves), straight = meGlassUv(positionWS);
    float here = -meWorldToView(positionWS).z;
    float mip = 0.0;
    float tangent = perceptual * perceptual;
    if (tangent > 0.0)
    {
        // How wide the rays are spread where they meet what is behind the glass, in pixels: what touches frosted glass is
        // sharp, what is far behind it blurred. (Several places, so that the blur does not change at an object's edge.)
        float pixels = meFrame.screen.y * 0.5 * abs(meFrame.proj[1].y);
        float2 step = float2(meFrame.screen.z / meFrame.screen.w, 1.0) * (0.12 * tangent);
        float sum = 0.0;
        for (int i = 0; i < 5; ++i)
        {
            float2 offset = i == 0 ? float2(0, 0) : i == 1 ? float2(1, 0.4) : i == 2 ? float2(-0.4, 1) : i == 3 ? float2(-1, -0.4) : float2(0.4, -1);
            float there = max(meSceneBehind.SampleLevel(saturate(uv + offset * step), 0).a, here);
            float spread = tangent * (there - here + depth);
            sum += log2(1.0 + (meFrame.cameraPos.w > 0.5 ? spread : spread / max(there, 1e-3)) * pixels);
        }
        mip = min(sum / 5.0, float(mips) - 1.0);
    }
    // something in front of the glass there: not behind it, look straight through
    if (meSceneBehind.SampleLevel(uv, 0).a < here * 0.999)
        uv = straight;
    o.color = meSceneBehindBlurred(uv, mip) * o.through;
    return o;
}
#endif

#endif  // ME_SURFACE_TYPE
