// Rays through a scene (docs/design/ray-tracing.md): what a ray hits first, whether anything is in its way, and the surface
// there. Two ways to find out, one interface:
//   ME_RAY_QUERY=1  the GPU's ray tracing units (Vulkan ray queries, rhi::Caps::rayQuery)
//   ME_RAY_QUERY=0  a walk through the scene's own tree, which runs on every GPU (Compat tier and WebGPU included)
// Both find the same triangle: its number is a place in rtTriangles either way.
//
// The buffers are RaySceneData's (include/me/raytracing/RaySceneData.h), set 0 of the shader that includes this.
#pragma once

#ifndef ME_RAY_QUERY
#define ME_RAY_QUERY 0
#endif
#include "me_tier.slang"

// WGSL has no such thing: a ray may slip through an edge there if the GPU's compiler merges the operations.
#if ME_BACKEND_WEBGPU
#define ME_RT_PRECISE
#else
#define ME_RT_PRECISE precise
#endif

struct RtVertex
{
    float px, py, pz;
    uint normal;  // octahedral, two snorm16
    float u, v;
};
struct RtInstance
{
    float4 objectToWorld[3];  // rows
    float4 worldToObject[3];
    uint firstTriangle;
    uint rootNode;
    uint firstMaterial;
    uint flags;  // 1: some triangles let rays through
};
struct RtMaterial
{
    float3 baseColor;
    float cutoff;
    float3 emission;
    uint flags;  // ME_RT_*
    uint baseLayer;
    uint emissionLayer;
    float opacity;
    float glowDensity;  // how often a point of it is picked as a light, per square meter
};
static const uint ME_RT_TWO_SIDED = 1;
static const uint ME_RT_CLIP = 2;
static const uint ME_RT_COVERAGE = 4;
static const uint ME_RT_NONE = 0xFFFFFFFFu;

[[vk::binding(1, 0)]] StructuredBuffer<uint4> rtNodes;  // five per node; not read with ray queries
[[vk::binding(2, 0)]] StructuredBuffer<RtVertex> rtVertices;
[[vk::binding(3, 0)]] StructuredBuffer<uint4> rtTriangles;  // vertices, material slot; after them the glowing ones (rtGlowAt)
[[vk::binding(4, 0)]] StructuredBuffer<RtInstance> rtInstances;
[[vk::binding(5, 0)]] StructuredBuffer<RtMaterial> rtMaterials;
[[vk::binding(9, 0)]] Texture2DArray<float4> rtTextures;
[[vk::binding(10, 0)]] SamplerState rtSampler;
#if ME_RAY_QUERY
[[vk::binding(11, 0)]] RaytracingAccelerationStructure rtScene;
#endif

struct RtRay
{
    float3 origin;
    float tMin;
    float3 direction;  // of any length: t counts in it
    float tMax;
};
struct RtHit
{
    float t;  // < 0: nothing
    uint instance;
    uint triangle;
    float2 uv;  // weights of the triangle's second and third vertex
};
struct RtSurface
{
    float3 position;
    float3 normal;         // for shading, on the ray's side of a two-sided surface
    float3 faceNormal;     // of the triangle, on the ray's side
    float3 baseColor;
    float3 emission;
    float glowDensity;     // RtMaterial's
    bool back;             // the ray met the back of a one-sided surface: no light comes from there
};

float3 rtPosition(uint vertex)
{
    const RtVertex v = rtVertices[vertex];
    return float3(v.px, v.py, v.pz);
}

float3 rtUnpackNormal(uint packed)
{
    const float2 e = max(float2(int2(int(packed << 16) >> 16, int(packed) >> 16)) / 32767.0, -1.0);
    float3 n = float3(e, 1.0 - abs(e.x) - abs(e.y));
    const float t = max(-n.z, 0.0);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

float2 rtUv(uint3 v, float2 w)
{
    const RtVertex a = rtVertices[v.x], b = rtVertices[v.y], c = rtVertices[v.z];
    return float2(a.u, a.v) * (1.0 - w.x - w.y) + float2(b.u, b.v) * w.x + float2(c.u, c.v) * w.y;
}

float4 rtTexture(uint layer, float2 uv)
{
    if (layer == ME_RT_NONE)
        return 1.0;
    return rtTextures.SampleLevel(rtSampler, float3(uv, float(layer)), 0);
}

float3 rtApply(float4 rows[3], float3 p, float w)
{
    const float4 q = float4(p, w);
    return float3(dot(rows[0], q), dot(rows[1], q), dot(rows[2], q));
}

// Whether a ray stops at a triangle that may let it through. Coverage: by chance, the same for a ray and a triangle.
bool rtStops(uint instance, uint triangle, float2 w, uint seed)
{
    const uint4 t = rtTriangles[triangle];
    const RtMaterial m = rtMaterials[rtInstances[instance].firstMaterial + t.w];
    if ((m.flags & (ME_RT_CLIP | ME_RT_COVERAGE)) == 0)
        return true;
    const float alpha = rtTexture(m.baseLayer, rtUv(t.xyz, w)).a * m.opacity;
    if ((m.flags & ME_RT_CLIP) != 0)
        return alpha >= m.cutoff;
    uint h = (triangle * 0x9E3779B1u) ^ (instance * 0x85EBCA77u) ^ seed;
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    h = (h ^ (h >> 12)) * 0x297A2D39u;
    h ^= h >> 15;
    return float(h >> 8) * (1.0 / 16777216.0) < alpha;
}

#if ME_RAY_QUERY
// ------------------------------------------------------------------------------ ray tracing hardware

RtHit rtTrace(RtRay ray, bool any, uint seed)
{
    RayDesc desc;
    desc.Origin = ray.origin;
    desc.TMin = ray.tMin;
    desc.Direction = ray.direction;
    desc.TMax = ray.tMax;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(rtScene, any ? RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH : RAY_FLAG_NONE, 0xFF, desc);
    while (q.Proceed())
    {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        const uint instance = q.CandidateInstanceID();
        if (rtStops(instance, rtInstances[instance].firstTriangle + q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics(), seed))
            q.CommitNonOpaqueTriangleHit();
    }
    RtHit hit;
    hit.t = -1.0;
    hit.instance = 0;
    hit.triangle = 0;
    hit.uv = 0.0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hit.t = q.CommittedRayT();
        hit.instance = q.CommittedInstanceID();
        hit.triangle = rtInstances[hit.instance].firstTriangle + q.CommittedPrimitiveIndex();
        hit.uv = q.CommittedTriangleBarycentrics();
    }
    return hit;
}

#else
// ------------------------------------------------------------------------------ the scene's own tree
// Eight children per node, boxes in bytes (include/me/raytracing/WideBvh.h): the tree over the instances, whose leaves
// lead into the trees of the meshes.

static const uint ME_RAY_STACK = 32;  // kMaxDepth + 2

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

bool rtHitTriangle(uint triangle, RtSpace s, float tMin, float tMax, out float t, out float2 uv)
{
    t = 0.0;
    uv = 0.0;
    const uint4 v = rtTriangles[triangle];
    const float3 a = rtPosition(v.x) - s.origin, b = rtPosition(v.y) - s.origin, c = rtPosition(v.z) - s.origin;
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

RtHit rtTrace(RtRay ray, bool any, uint seed)
{
    RtHit hit;
    hit.t = -1.0;
    hit.instance = 0;
    hit.triangle = 0;
    hit.uv = 0.0;
    float tMax = ray.tMax;
    const RtSpace world = rtSpace(ray.origin, ray.direction);
    RtSpace space = world;
    uint2 stack[ME_RAY_STACK];
    uint top = 0, enteredAt = 0;
    uint inside = ME_RT_NONE;  // the instance whose mesh is walked
    // a group: where its members start, and a bit per member still to visit. Nodes: bits 31-24, and below them which slots
    // of the parent are nodes at all; items of leaves: bits 23-0
    uint2 nodes = uint2(0, 0x80000000u), leaves = uint2(0, 0);
    while (true)
    {
        if ((nodes.y & 0xFF000000u) != 0)
        {
            const uint bit = firstbithigh(nodes.y);
            nodes.y &= ~(1u << bit);
            const uint slot = (bit - 24) ^ space.order;
            const uint child = (nodes.x + countbits(nodes.y & ((1u << slot) - 1u) & 255u)) * 5;
            if ((nodes.y & 0xFF000000u) != 0)
                stack[top++] = nodes;
            const uint4 n0 = rtNodes[child], n1 = rtNodes[child + 1];
            const uint hits = rtHitChildren(n0, n1, rtNodes[child + 2], rtNodes[child + 3], rtNodes[child + 4], space, ray.tMin, tMax);
            nodes = uint2(n1.x, (hits & 0xFF000000u) | (n0.w >> 24));
            leaves = uint2(n1.y, hits & 0xFFFFFFu);
        }
        while (leaves.y != 0)
        {
            const uint bit = firstbithigh(leaves.y);
            leaves.y &= ~(1u << bit);
            const uint item = leaves.x + bit;
            if (inside == ME_RT_NONE)
            {
                // an instance: go on in its mesh, the rest later
                if ((nodes.y & 0xFF000000u) != 0)
                    stack[top++] = nodes;
                if (leaves.y != 0)
                    stack[top++] = leaves;
                enteredAt = top;
                inside = item;
                const RtInstance i = rtInstances[item];
                space = rtSpace(rtApply(i.worldToObject, ray.origin, 1.0), rtApply(i.worldToObject, ray.direction, 0.0));
                nodes = uint2(i.rootNode, 0x80000000u);
                leaves = uint2(0, 0);
            }
            else
            {
                float t;
                float2 uv;
                if (rtHitTriangle(item, space, ray.tMin, tMax, t, uv) && ((rtInstances[inside].flags & 1u) == 0 || rtStops(inside, item, uv, seed)))
                {
                    tMax = t;
                    hit.t = t;
                    hit.instance = inside;
                    hit.triangle = item;
                    hit.uv = uv;
                    if (any)
                        return hit;
                }
            }
        }
        if ((nodes.y & 0xFF000000u) != 0)
            continue;
        if (inside != ME_RT_NONE && top == enteredAt)
        {
            inside = ME_RT_NONE;
            space = world;
        }
        if (top == 0)
            break;
        const uint2 group = stack[--top];
        if ((group.y & 0xFF000000u) != 0)
            nodes = group;
        else
        {
            leaves = group;
            nodes = uint2(0, 0);
        }
    }
    return hit;
}
#endif

// The nearest surface along a ray. `seed`: any number of the path's, for surfaces that let a share of the light through.
RtHit rtNearest(RtRay ray, uint seed) { return rtTrace(ray, false, seed); }
// Whether something stops the ray before tMax.
bool rtBlocked(RtRay ray, uint seed) { return rtTrace(ray, true, seed).t >= 0.0; }

RtSurface rtSurface(RtHit hit, float3 direction)
{
    const RtInstance i = rtInstances[hit.instance];
    const uint4 t = rtTriangles[hit.triangle];
    const RtMaterial m = rtMaterials[i.firstMaterial + t.w];
    const float3 a = rtPosition(t.x), b = rtPosition(t.y), c = rtPosition(t.z);
    const float3 w = float3(1.0 - hit.uv.x - hit.uv.y, hit.uv);
    // which side was met is decided where the mesh is not mirrored
    const float3 face = cross(b - a, c - a);
    const bool front = dot(face, rtApply(i.worldToObject, direction, 0.0)) < 0.0;
    const float3 normal = rtUnpackNormal(rtVertices[t.x].normal) * w.x + rtUnpackNormal(rtVertices[t.y].normal) * w.y + rtUnpackNormal(rtVertices[t.z].normal) * w.z;
    const float2 uv = rtUv(t.xyz, hit.uv);

    RtSurface s;
    s.position = rtApply(i.objectToWorld, a * w.x + b * w.y + c * w.z, 1.0);
    // normals go with the inverse's transpose
    const float side = front ? 1.0 : -1.0;
    s.faceNormal = normalize(i.worldToObject[0].xyz * face.x + i.worldToObject[1].xyz * face.y + i.worldToObject[2].xyz * face.z) * side;
    s.normal = normalize(i.worldToObject[0].xyz * normal.x + i.worldToObject[1].xyz * normal.y + i.worldToObject[2].xyz * normal.z) * side;
    s.back = !front && (m.flags & ME_RT_TWO_SIDED) == 0;
    s.glowDensity = m.glowDensity;
    s.baseColor = m.baseColor * rtTexture(m.baseLayer, uv).rgb;
    s.emission = m.emission * (m.emissionLayer == ME_RT_NONE ? float3(1.0, 1.0, 1.0) : rtTexture(m.emissionLayer, uv).rgb);
    return s;
}

// Where a new ray starts, clear of the surface it leaves (Waechter, Binder: "A Fast and Robust Method for Avoiding
// Self-Intersection", Ray Tracing Gems, 2019): a few steps of the floating point numbers around the position.
float3 rtLeave(float3 p, float3 n)
{
    const int3 steps = int3(n * 256.0);
    const float3 moved = float3(asfloat(asint(p.x) + (p.x < 0.0 ? -steps.x : steps.x)), asfloat(asint(p.y) + (p.y < 0.0 ? -steps.y : steps.y)),
                                asfloat(asint(p.z) + (p.z < 0.0 ? -steps.z : steps.z)));
    return float3(abs(p.x) < 1.0 / 32.0 ? p.x + n.x / 65536.0 : moved.x, abs(p.y) < 1.0 / 32.0 ? p.y + n.y / 65536.0 : moved.y,
                  abs(p.z) < 1.0 / 32.0 ? p.z + n.z / 65536.0 : moved.z);
}
