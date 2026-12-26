// A ray against the parts of a compressed eight-wide tree (include/me/raytracing/WideBvh.h of package me.raytracing): eight
// boxes in bytes, and a triangle. Pure functions without bindings: who walks a tree reads the nodes from where it keeps them
// (me.raytracing's me_rays.slang, me.livelight's me_live.slang).
#pragma once

// WGSL has no such thing: a ray may slip through an edge there if the GPU's compiler merges the operations.
#if ME_BACKEND_WEBGPU
#define ME_RT_PRECISE
#else
#define ME_RT_PRECISE precise
#endif

// A ray made ready for the boxes and triangles of one coordinate system (the world's, or an instance's).
struct RtSpace
{
    float3 origin;
    float3 inverse;
    uint3 axes;    // z: the axis the ray runs along most
    float3 shear;  // Woop, Benthin, Wald: "Watertight Ray/Triangle Intersection", JCGT 2013
    uint order;    // a bit per axis: the ray goes to the positive side. Slots are visited from slot ^ order = 7 down
};

RtSpace rtSpace(float3 origin, float3 direction)
{
    RtSpace s;
    s.origin = origin;
    const float3 d = float3(abs(direction.x) > 1e-20 ? direction.x : (direction.x < 0.0 ? -1e-20 : 1e-20),
                            abs(direction.y) > 1e-20 ? direction.y : (direction.y < 0.0 ? -1e-20 : 1e-20),
                            abs(direction.z) > 1e-20 ? direction.z : (direction.z < 0.0 ? -1e-20 : 1e-20));
    s.inverse = 1.0 / d;
    s.order = (d.x > 0.0 ? 1u : 0u) | (d.y > 0.0 ? 2u : 0u) | (d.z > 0.0 ? 4u : 0u);
    const float3 a = abs(direction);
    uint kz = a.y > a.x ? 1u : 0u;
    if (a.z > a[kz])
        kz = 2u;
    uint kx = (kz + 1u) % 3u, ky = (kz + 2u) % 3u;
    if (direction[kz] < 0.0)
    {
        const uint k = kx;
        kx = ky;
        ky = k;
    }
    s.axes = uint3(kx, ky, kz);
    s.shear = float3(direction[kx], direction[ky], 1.0) / direction[kz];
    return s;
}

float4 rtBytes(uint v) { return float4(float(v & 255u), float((v >> 8) & 255u), float((v >> 16) & 255u), float(v >> 24)); }

float rtPower(uint b) { return asfloat(uint((int(b << 24) >> 24) + 127) << 23); }  // 2^b, b a signed byte

// Bits 31-24: child nodes hit, bits 23-0: items of the leaves hit.
uint rtHitChildren(uint4 n0, uint4 n1, uint4 n2, uint4 n3, uint4 n4, RtSpace s, float tMin, float tMax)
{
    const float3 base = (asfloat(n0.xyz) - s.origin) * s.inverse;
    const float3 scale = float3(rtPower(n0.w & 255u), rtPower((n0.w >> 8) & 255u), rtPower((n0.w >> 16) & 255u)) * s.inverse;
    const bool px = (s.order & 1u) != 0, py = (s.order & 2u) != 0, pz = (s.order & 4u) != 0;
    uint hits = 0;
    for (uint half = 0; half < 2; ++half)
    {
        const uint3 low = half == 0 ? uint3(n2.x, n2.z, n3.x) : uint3(n2.y, n2.w, n3.y);
        const uint3 high = half == 0 ? uint3(n3.z, n4.x, n4.z) : uint3(n3.w, n4.y, n4.w);
        const float4 nx = rtBytes(px ? low.x : high.x) * scale.x + base.x, fx = rtBytes(px ? high.x : low.x) * scale.x + base.x;
        const float4 ny = rtBytes(py ? low.y : high.y) * scale.y + base.y, fy = rtBytes(py ? high.y : low.y) * scale.y + base.y;
        const float4 nz = rtBytes(pz ? low.z : high.z) * scale.z + base.z, fz = rtBytes(pz ? high.z : low.z) * scale.z + base.z;
        const float4 near = max(max(nx, ny), max(nz, tMin));
        const float4 far = min(min(fx, fy), min(fz, tMax)) * 1.0000005;
        const uint metas = half == 0 ? n1.z : n1.w;
        for (uint c = 0; c < 4; ++c)
        {
            const uint meta = (metas >> (8 * c)) & 255u;
            if (meta == 0 || near[c] > far[c])
                continue;
            const uint slot = half * 4 + c;
            const bool node = ((n0.w >> (24 + slot)) & 1u) != 0;
            hits |= (meta >> 5) << (node ? 24 + (slot ^ s.order) : (meta & 31u));
        }
    }
    return hits;
}

// A triangle whose corners count from the ray's origin.
bool rtHitCorners(float3 a, float3 b, float3 c, RtSpace s, float tMin, float tMax, out float t, out float2 uv)
{
    t = 0.0;
    uv = 0.0;
    const uint kx = s.axes.x, ky = s.axes.y, kz = s.axes.z;
    // precise: an edge must give the same number, but for the sign, to both triangles that share it
    ME_RT_PRECISE const float ax = a[kx] - s.shear.x * a[kz], ay = a[ky] - s.shear.y * a[kz];
    ME_RT_PRECISE const float bx = b[kx] - s.shear.x * b[kz], by = b[ky] - s.shear.y * b[kz];
    ME_RT_PRECISE const float cx = c[kx] - s.shear.x * c[kz], cy = c[ky] - s.shear.y * c[kz];
    ME_RT_PRECISE const float e0 = cx * by - cy * bx;
    ME_RT_PRECISE const float e1 = ax * cy - ay * cx;
    ME_RT_PRECISE const float e2 = bx * ay - by * ax;
    if ((e0 < 0.0 || e1 < 0.0 || e2 < 0.0) && (e0 > 0.0 || e1 > 0.0 || e2 > 0.0))
        return false;
    const float det = e0 + e1 + e2;
    if (det == 0.0)
        return false;
    t = (e0 * a[kz] + e1 * b[kz] + e2 * c[kz]) * s.shear.z / det;
    uv = float2(e1, e2) / det;
    return t >= tMin && t < tMax;
}
