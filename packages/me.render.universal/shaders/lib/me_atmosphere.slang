// Multi Engine shader library: the atmosphere of the physically based sky (Hillaire 2020, "A
// Scalable and Production Ready Sky and Atmosphere Rendering Technique"), shared by the sky's
// passes (sky.slang, skycube.slang) and fog. Distances in kilometers, the planet's center below
// the world origin (world y = 0 is sea level), scattering coefficients per kilometer.
#pragma once

static const float ATM_PI = 3.14159265358979;

struct MEAtmosphere
{
    float4 radii;        // x = planet radius, y = top of the atmosphere, z = rayleigh scale height, w = mie scale height (km)
    float4 rayleigh;     // rgb = scattering (1/km)
    float4 mie;          // x = scattering, y = absorption (1/km), z = anisotropy g, w = multiple scattering factor
    float4 ozone;        // rgb = absorption (1/km), w = 25 (center of the ozone layer, km)
    float4 ground;       // rgb = ground albedo, w = 15 (half width of the ozone layer, km)
};

// Density of air, aerosols and ozone at an altitude (km).
float3 atmDensities(MEAtmosphere a, float h)
{
    return float3(exp(-h / a.radii.z), exp(-h / a.radii.w), max(0.0, 1.0 - abs(h - a.ozone.w) / a.ground.w));
}

void atmScattering(MEAtmosphere a, float3 p, out float3 rayleighScattering, out float mieScattering, out float3 extinction)
{
    float h = max(length(p) - a.radii.x, 0.0);
    float3 d = atmDensities(a, h);
    rayleighScattering = a.rayleigh.rgb * d.x;
    mieScattering = a.mie.x * d.y;
    float mieExtinction = (a.mie.x + a.mie.y) * d.y;
    extinction = rayleighScattering + mieExtinction + a.ozone.rgb * d.z;
}

// Distance along the ray to a sphere of radius r around the planet's center, or -1.
float atmRaySphere(float3 o, float3 d, float r)
{
    float b = dot(o, d);
    float c = dot(o, o) - r * r;
    if (c > 0.0 && b > 0.0)
        return -1.0;
    float disc = b * b - c;
    if (disc < 0.0)
        return -1.0;
    if (disc > b * b)  // inside the sphere
        return -b + sqrt(disc);
    return -b - sqrt(disc);
}

// How much of the aerial perspective's first slice lies in front of a point (`slice` = the slice's length, km; past it: 1).
// The slices know nothing of what stands in the sun's way, so the air in a room would shine as in the open: a gray veil
// in dark places, where the camera's exposure is high. Within 100 m the air is therefore left out, gradually; outdoors it
// hides nothing there (a third of a percent of the light).
float atmFirstSlice(float distance, float slice)
{
    return saturate(distance / slice) * smoothstep(0.0, 0.1, distance);
}

float atmRayleighPhase(float cosTheta) { return 3.0 / (16.0 * ATM_PI) * (1.0 + cosTheta * cosTheta); }
float atmMiePhase(float cosTheta, float g)  // Cornette-Shanks
{
    float g2 = g * g;
    float num = (1.0 - g2) * (1.0 + cosTheta * cosTheta);
    float den = (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5);
    return 3.0 / (8.0 * ATM_PI) * num / den;
}

// ---- LUT parameterizations
// transmittance: u = cos(sun zenith) * 0.5 + 0.5, v = altitude / atmosphere height
float2 atmTransmittanceUv(MEAtmosphere a, float3 p, float3 sunDir)
{
    float h = length(p);
    float cosZ = dot(p / h, sunDir);
    return float2(saturate(cosZ * 0.5 + 0.5), saturate((h - a.radii.x) / (a.radii.y - a.radii.x)));
}
// multiple scattering: the same mapping, 32 x 32
