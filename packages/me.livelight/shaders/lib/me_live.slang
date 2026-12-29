// What the passes of live light and of the surface cache share (docs/design/live-light.md, surface-cache-gi.md): the scene
// rays see, the light at what they hit, and the cache of places in the world with their light.
//
// Set 0 is the frame set, set 1 the package's (render/LiveLight.cpp), set 2 the textures of all materials.
//   LIVE_TREE 1     rays walk the scene's own tree: graphics cards without ray tracing units
//   LIVE_PATCHES 1  the surface cache's passes: a place is a patch, which knows more (LivePatch)
#pragma once
#ifndef LIVE_TREE
#define LIVE_TREE 0
#endif
#ifndef LIVE_PATCHES
#define LIVE_PATCHES 0
#endif
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"

// What moves as one and carries the places of its light along: a car with all that is in it (render/LiveCarriers.h).
struct LiveCarrier
{
    float4 toHome[3];    // rows: render space -> its own space, which has no scale
    float4 toRender[3];
    float4 before[3];    // its own space -> where that was in the last frame, in this one's render space
    float4 low;          // what is in it, in its space; w (bits) = its number, 0: there is none
    float4 high;         // w (bits): 1 = moves in this frame, 2 = its space was the world's a moment ago
};
static const uint LIVE_CARRIERS = 8;
struct LiveParams
{
    float4 uvToView;   // meScreenViewRay of the projection the depth was drawn with
    float4 low;        // xy = the low resolution, zw = 1 / it
    float4 full;       // xy = render resolution, zw = 1 / it
    float4 trace;      // x = rays of a pixel that was not in the last picture (others: one), y = length of rays (m), z = how far a hit shades the pixel (m), w = full / low pixels
    float4 history;    // x = this frame's exposure over the color history's (0: none), y = its last mip, z = brightest ray, w = bounce
    float4 cache;      // x = size of the smallest places (m), y = distance up to which they are used (m), z = frames a place averages, w = lamps looked at
    float4 shift;      // xyz = render space -> the cache's space; w = pixel size at 1 m
    float4 reflect_;   // x = min smoothness, y = 1 screen-space reflections are there, zw = 1 / size of the reflections
    float4 sun;        // x = the sun's half angle (radians), y = share of the rays that go where light came from in the last frame, z = groups of pixels in a row, w = the surface cache: one of so many pixels along each axis asks for its patch in a frame
    uint4 table;       // x = places - 1 (a power of two), y = places a frame may update, z = frame, w = frames a place is kept
    uint4 counts;      // x = lamps, y = which request list this frame writes (0, 1), z = first place csLiveSweep looks at, w = room in a list
    // the surface cache (LIVE_PATCHES)
    float4 patches;    // x = rays of a patch per frame, y = of one that was just made
    float4 patches2;   // x = how much things smaller than a patch shade (0..1), y = samples for that, z = share of the guided rays, w = 1: the asked patches are this frame's work
    // the scene's own tree (LIVE_TREE); else xy = address of the rows of objects in groups (LiveInstance::place)
    uint4 tree;        // xy = address of its nodes, zw = of the instances (LiveTreeInstance)
    float4 treeShift;  // xyz: the tree's space - render space
    // the surface cache: lamps that were just switched, xyz in the cache's space, w = how much of their light is news (0: the list ends)
    float4 switched[8];
    float4 wakes[8];   // around what moved or was switched lately, xyz in the cache's space, w = radius (0: the list ends): no patch rests there
    LiveCarrier carriers[LIVE_CARRIERS];
};
struct LiveInstance
{
    uint2 vertices;    // address of its first vertex (MeshVertex: LIVE_VERTEX words)
    uint2 indices;     // address of its first triangle
    float3 baseColor;
    uint baseMap;      // place in the texture table + 1 (0: none)
    float3 emission;
    uint emissionMap;
    float cutoff;
    float smoothness;
    uint flags;        // ME_LIVE_*
    uint place;        // of an object in a group of still ones: its rows + 1 (lp.tree)
};
static const uint ME_LIVE_VERTEX_COLOR = 1;
static const uint ME_LIVE_TWO_SIDED = 2;
static const uint ME_LIVE_CLIP = 4;
static const uint ME_LIVE_MOVES = 8;
static const uint ME_LIVE_GONE = 16;       // it has left its group, whose structure still has its triangles
static const uint ME_LIVE_CARRIER = 8;     // from this bit on: its home (liveToHome)
static const uint LIVE_SOME_GONE = 1u << 23;  // of an instance's index: a group with such objects

struct LivePlace
{
    float3 anchor;     // a point of the surface it was made for, in its home (liveToHome)
    uint normal;       // octahedral, there
    float3 light;      // lamps, the sky and bounces: irradiance / pi, nits. Not the sun: that is asked for where a ray arrives
    float count;       // frames averaged (0: nothing known yet)
    uint kind;         // bits 0-7: patches: LIVE_LOST, ...; from bit 8 on: its home, 0 = the world, else 1 + a carrier
    uint used;         // frame it was asked for last
    float size;        // m
    uint asked;        // patches: the update it is in the list for already (lp.table.z)
                       // live light: what its anchor sees of its cell (liveSees), two bits for each of 4 x 4 parts
};
// What a patch of the surface cache knows besides.
struct LivePatch
{
    uint2 light;       // harmonics L0, L1 of the luminance that comes from its half of the sphere, pre-exposure taken out (nits x LIVE_SMALL), halfs
    uint chroma;       // L0 of Co, Cg
    uint more;         // share of the sky, frames averaged (0: nothing known yet)
    uint2 walls;       // how close something stands in 8 directions along the surface (livePackWall), a byte each
    uint2 spare;
    uint2 shown;       // what pixels see: the same light smoothed with the patches beside it and over a few frames (csPatchFilter)
    uint shownChroma;
    uint shownMore;    // share of the sky, 1 (0: not smoothed yet)
    uint2 rare;        // light above what a frame may add to `light`, harmonics as there: rare bright rays, averaged as long
    uint rareChroma;
    uint wideKnown;    // 1: the next ones are known
    uint2 wide;        // the same spread over the patches far around, from patch to patch (csPatchFilter)
    uint wideChroma;
    uint rareFrames;  // averaged in rare
};
static const float LIVE_SMALL = 1.0 / 16.0;  // (the sun on white is 40000 nits: near the end of a half)

[[vk::binding(0, 1)]] ConstantBuffer<LiveParams> lp;
#if !LIVE_TREE
[[vk::binding(1, 1)]] RaytracingAccelerationStructure liveScene;
#endif
[[vk::binding(2, 1)]] StructuredBuffer<LiveInstance> liveInstances;
[[vk::binding(3, 1)]] StructuredBuffer<MELight> liveLamps;  // all of them, in nits (meLights has only those in view)
[[vk::binding(4, 1)]] RWStructuredBuffer<uint> liveKeys;    // 0: free
[[vk::binding(5, 1)]] RWStructuredBuffer<LivePlace> livePlaces;
[[vk::binding(6, 1)]] RWStructuredBuffer<uint> liveRequests;  // [0], [1]: lengths of the lists, [2], [3]: wanted; then the lists
[[vk::binding(7, 1)]] RWStructuredBuffer<uint> liveArguments;
[[vk::binding(8, 1)]] Texture2D<float4> depthPyramid;   // linear view depth
[[vk::binding(9, 1)]] Texture2D<float4> normalsMap;     // prepass normals (world), a = 1 where there is one
[[vk::binding(10, 1)]] Texture2D<float4> motionMap;     // uv units, this frame - last
[[vk::binding(11, 1)]] Texture2D<float4> colorHistory;  // last frame: rgb pre-exposed, a = view depth
[[vk::binding(12, 1)]] Texture2D<float4> screenReflections;
[[vk::binding(13, 1)]] SamplerState linearSampler;
[[vk::binding(14, 1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> outA;
[[vk::binding(15, 1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> outB;
[[vk::binding(16, 1)]] [[vk::image_format("rgba8")]] RWTexture2D<float4> outShadow;

[[vk::binding(17, 1)]] StructuredBuffer<float> liveGuideBefore;  // for every 8 x 8 pixels: how much light comes from which directions
[[vk::binding(18, 1)]] RWStructuredBuffer<float> liveGuide;

[[vk::binding(19, 1)]] RWStructuredBuffer<LivePatch> livePatches;
[[vk::binding(20, 1)]] RWStructuredBuffer<uint> livePatchGuide;  // LIVE_BINS halfs per patch: how much light comes from which directions

[[vk::binding(0, 2)]] Sampler2D liveTextures[];

static const float LIVE_PI = 3.14159265358979;
static const uint LIVE_VERTEX = 11;      // 4-byte words of a MeshVertex
static const uint LIVE_NONE = 0xFFFFFFFFu;
static const uint LIVE_YOUNG = 8;         // a place asked for within as many frames is not given to another
static const uint LIVE_BUCKET = 8;       // places a key can be in
static const uint LIVE_LIST = 4;         // where the request lists begin
static const uint LIVE_SEEN = 1;         // instance masks: what rays of light see, what casts shadows
static const uint LIVE_CASTS = 2;

// ------------------------------------------------------------------------------ random numbers (PCG, Jarzynski & Olano 2020)
uint liveHash(uint v)
{
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (v >> 22u) ^ v;
}
struct LiveRandom
{
    uint state;
    [mutating] float next()
    {
        state = liveHash(state);
        return float(state >> 8) * (1.0 / 16777216.0);
    }
    [mutating] float2 next2() { float x = next(); return float2(x, next()); }
};
LiveRandom liveRandom(uint a, uint b)
{
    LiveRandom r;
    r.state = liveHash(a ^ liveHash(b));
    return r;
}
// Numbers that fill the square evenly over the frames of a pixel and over the pixels next to each other, which the filter puts
// together: Roberts' R2 sequence along a Hilbert curve (as in XeGTAO, Jimenez et al. 2016 / Intel).
float2 liveSequence(uint2 pixel, uint frame, uint ray)
{
    uint x = pixel.x & 63u, y = pixel.y & 63u, along = 0;
    for (uint side = 32u; side > 0u; side >>= 1u)
    {
        const uint right = (x & side) != 0 ? 1u : 0u, up = (y & side) != 0 ? 1u : 0u;
        along += side * side * ((3u * right) ^ up);
        if (up == 0)
        {
            if (right == 1)
            {
                x = 63u - x;
                y = 63u - y;
            }
            const uint t = x;
            x = y;
            y = t;
        }
    }
    LiveRandom r = liveRandom((pixel.x >> 6) | ((pixel.y >> 6) << 16), 7u);  // (another start for every 64 x 64 pixels)
    const uint n = (along + 288u * ((frame * uint(lp.trace.x) + ray) & 1023u)) & 0xFFFFFu;
    // in whole numbers: a float has too few digits left for the fraction of a large one
    return frac(r.next2() + float2(uint2(3242174889u, 2447445414u) * n) * (1.0 / 4294967296.0));
}
float3x3 liveBasis(float3 n)  // rows: two tangents and n (Duff et al. 2017)
{
    const float s = n.z >= 0.0 ? 1.0 : -1.0;
    const float a = -1.0 / (s + n.z), b = n.x * n.y * a;
    return float3x3(float3(1.0 + s * n.x * n.x * a, s * b, -s * n.x), float3(b, s + n.y * n.y * a, -n.y), n);
}
float3 liveCosineDirection(float3 n, float2 u)
{
    const float r = sqrt(u.x), phi = 2.0 * LIVE_PI * u.y;
    return normalize(mul(float3(r * cos(phi), r * sin(phi), sqrt(max(1.0 - u.x, 0.0))), liveBasis(n)));
}
float3 liveInCone(float3 axis, float halfAngle, float2 u)
{
    const float r = tan(halfAngle) * sqrt(u.x), phi = 2.0 * LIVE_PI * u.y;
    return normalize(mul(float3(r * cos(phi), r * sin(phi), 1.0), liveBasis(axis)));
}

// ------------------------------------------------------------------------------ rays
struct LiveHit
{
    float t;           // < 0: nothing
    uint instance;
    uint triangle;
    float2 uv;
    bool front;
    float3x4 toWorld;
    float3x4 toObject;
};

float2 liveUv(LiveInstance i, uint triangle, float2 w)
{
    let index = (uint*)(uint64_t(i.indices.x) | (uint64_t(i.indices.y) << 32));
    let v = (float*)(uint64_t(i.vertices.x) | (uint64_t(i.vertices.y) << 32));
    const uint a = index[triangle * 3] * LIVE_VERTEX, b = index[triangle * 3 + 1] * LIVE_VERTEX, c = index[triangle * 3 + 2] * LIVE_VERTEX;
    return float2(v[a + 7], v[a + 8]) * (1.0 - w.x - w.y) + float2(v[b + 7], v[b + 8]) * w.x + float2(v[c + 7], v[c + 8]) * w.y;
}
bool liveStops(uint instance, uint triangle, float2 w)
{
    const LiveInstance i = liveInstances[instance];
    if ((i.flags & ME_LIVE_GONE) != 0)
        return false;
    if ((i.flags & ME_LIVE_CLIP) == 0 || i.baseMap == 0)
        return true;
    return liveTextures[NonUniformResourceIndex(i.baseMap - 1)].SampleLevel(liveUv(i, triangle, w), 1.0).a >= i.cutoff;
}

#if LIVE_TREE
#include "me_widetree.slang"
// Graphics cards without ray tracing units: a tree over the instances and one per mesh, built by render/LiveTree.cpp.
struct LiveTreeInstance
{
    float4 toObject[3];  // rows, from the tree's space
    float4 toWorld[3];
    uint2 nodes;         // address of its mesh's tree
    uint2 triangles;     // three uint4 per triangle in the order of the leaves: a corner each, and the triangle's number
    uint mask;           // LIVE_SEEN, LIVE_CASTS
    uint clip;           // 1: ask liveStops
    uint2 spare;
};
static const uint LIVE_STACK = 32;  // kMaxDepth + 2 (WideBvh.h)

float3 liveRow(float4 rows[3], float3 p, float w) { return float3(dot(rows[0], float4(p, w)), dot(rows[1], float4(p, w)), dot(rows[2], float4(p, w))); }

// The walk of me.raytracing's me_rays.slang (rtTrace), over nodes and triangles behind addresses.
bool liveWalk(float3 from, float3 direction, float tMin, float tMax, uint mask, bool any, out float t, out uint instance, out uint triangle, out float2 uv)
{
    t = -1.0;
    instance = 0;
    triangle = 0;
    uv = 0.0;
    const float3 origin = from + lp.treeShift.xyz;
    let top = (uint4*)(uint64_t(lp.tree.x) | (uint64_t(lp.tree.y) << 32));
    let instances = (LiveTreeInstance*)(uint64_t(lp.tree.z) | (uint64_t(lp.tree.w) << 32));
    uint4* tree = top;
    uint4* triangles = top;
    const RtSpace world = rtSpace(origin, direction);
    RtSpace space = world;
    uint2 stack[LIVE_STACK];
    uint height = 0, enteredAt = 0, inside = LIVE_NONE;
    bool clip = false;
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
                stack[height++] = nodes;
            const uint4 n0 = tree[child], n1 = tree[child + 1];
            const uint hits = rtHitChildren(n0, n1, tree[child + 2], tree[child + 3], tree[child + 4], space, tMin, tMax);
            nodes = uint2(n1.x, (hits & 0xFF000000u) | (n0.w >> 24));
            leaves = uint2(n1.y, hits & 0xFFFFFFu);
        }
        while (leaves.y != 0)
        {
            const uint bit = firstbithigh(leaves.y);
            leaves.y &= ~(1u << bit);
            const uint item = leaves.x + bit;
            if (inside == LIVE_NONE)
            {
                if ((instances[item].mask & mask) == 0)
                    continue;
                // an instance: go on in its mesh, the rest later
                if ((nodes.y & 0xFF000000u) != 0)
                    stack[height++] = nodes;
                if (leaves.y != 0)
                    stack[height++] = leaves;
                enteredAt = height;
                inside = item;
                float4 rows[3] = { instances[item].toObject[0], instances[item].toObject[1], instances[item].toObject[2] };
                space = rtSpace(liveRow(rows, origin, 1.0), liveRow(rows, direction, 0.0));
                tree = (uint4*)(uint64_t(instances[item].nodes.x) | (uint64_t(instances[item].nodes.y) << 32));
                triangles = (uint4*)(uint64_t(instances[item].triangles.x) | (uint64_t(instances[item].triangles.y) << 32));
                clip = instances[item].clip != 0;
                nodes = uint2(0, 0x80000000u);
                leaves = uint2(0, 0);
            }
            else
            {
                const uint4 a = triangles[item * 3], b = triangles[item * 3 + 1], c = triangles[item * 3 + 2];
                float at;
                float2 w;
                if (rtHitCorners(asfloat(a.xyz) - space.origin, asfloat(b.xyz) - space.origin, asfloat(c.xyz) - space.origin, space, tMin, tMax, at, w) &&
                    (!clip || liveStops(inside, a.w, w)))
                {
                    tMax = at;
                    t = at;
                    instance = inside;
                    triangle = a.w;
                    uv = w;
                    if (any)
                        return true;
                }
            }
        }
        if ((nodes.y & 0xFF000000u) != 0)
            continue;
        if (inside != LIVE_NONE && height == enteredAt)
        {
            inside = LIVE_NONE;
            space = world;
            tree = top;
        }
        if (height == 0)
            break;
        const uint2 group = stack[--height];
        if ((group.y & 0xFF000000u) != 0)
            nodes = group;
        else
        {
            leaves = group;
            nodes = uint2(0, 0);
        }
    }
    return t >= 0.0;
}

LiveHit liveTrace(float3 origin, float3 direction, float tMin, float tMax)
{
    LiveHit h = (LiveHit)0;
    if (!liveWalk(origin, direction, tMin, tMax, LIVE_SEEN, false, h.t, h.instance, h.triangle, h.uv))
        return h;
    let instances = (LiveTreeInstance*)(uint64_t(lp.tree.z) | (uint64_t(lp.tree.w) << 32));
    h.toWorld = float3x4(instances[h.instance].toWorld[0], instances[h.instance].toWorld[1], instances[h.instance].toWorld[2]);
    h.toObject = float3x4(instances[h.instance].toObject[0], instances[h.instance].toObject[1], instances[h.instance].toObject[2]);
    return h;
}
float liveOpen(float3 origin, float3 direction, float tMax, uint mask = LIVE_CASTS)
{
    float t;
    uint instance, triangle;
    float2 uv;
    return liveWalk(origin, direction, 0.0, tMax, mask, true, t, instance, triangle, uv) ? 0.0 : 1.0;
}
#else
// Which object a hit belongs to. Those of a group share an instance, one geometry each.
uint liveObject(uint instance, uint geometry) { return (instance & (LIVE_SOME_GONE - 1)) + geometry; }
bool liveGone(uint instance, uint geometry)
{
    return (instance & LIVE_SOME_GONE) != 0 && (liveInstances[liveObject(instance, geometry)].flags & ME_LIVE_GONE) != 0;
}
LiveHit liveTrace(float3 origin, float3 direction, float tMin, float tMax)
{
    RayDesc d;
    d.Origin = origin;
    d.TMin = tMin;
    d.Direction = direction;
    d.TMax = tMax;
    RayQuery<RAY_FLAG_NONE> q;
    // The second time only when the first met an object that is not there any more: then every triangle is asked about.
    for (uint again = 0; again < 2; ++again)
    {
        q.TraceRayInline(liveScene, again == 0 ? RAY_FLAG_NONE : RAY_FLAG_FORCE_NON_OPAQUE, LIVE_SEEN, d);
        while (q.Proceed())
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                liveStops(liveObject(q.CandidateInstanceID(), q.CandidateGeometryIndex()), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
                q.CommitNonOpaqueTriangleHit();
        if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT || !liveGone(q.CommittedInstanceID(), q.CommittedGeometryIndex()))
            break;
    }
    LiveHit h = (LiveHit)0;
    h.t = -1.0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        h.t = q.CommittedRayT();
        h.instance = liveObject(q.CommittedInstanceID(), q.CommittedGeometryIndex());
        h.triangle = q.CommittedPrimitiveIndex();
        h.uv = q.CommittedTriangleBarycentrics();
        const uint place = liveInstances[h.instance].place;
        if (place == 0)
        {
            h.toWorld = q.CommittedObjectToWorld3x4();
            h.toObject = q.CommittedWorldToObject3x4();
        }
        else
        {
            let rows = (float4*)(uint64_t(lp.tree.x) | (uint64_t(lp.tree.y) << 32));
            const uint at = (place - 1) * 3;
            h.toWorld = float3x4(rows[at], rows[at + 1], rows[at + 2]);
            // (only the directions: normals need no more)
            const float3 a = h.toWorld[0].xyz, b = h.toWorld[1].xyz, c = h.toWorld[2].xyz;
            const float3 x = cross(b, c), y = cross(c, a), z = cross(a, b);
            const float size = dot(a, x);
            const float inverse = abs(size) > 1e-30 ? 1.0 / size : 0.0;
            h.toObject = float3x4(float4(x.x, y.x, z.x, 0.0) * inverse, float4(x.y, y.y, z.y, 0.0) * inverse, float4(x.z, y.z, z.z, 0.0) * inverse);
        }
    }
    return h;
}
// 1: the way is free.
float liveOpen(float3 origin, float3 direction, float tMax, uint mask = LIVE_CASTS)
{
    RayDesc d;
    d.Origin = origin;
    d.TMin = 0.0;
    d.Direction = direction;
    d.TMax = tMax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    for (uint again = 0; again < 2; ++again)
    {
        q.TraceRayInline(liveScene, again == 0 ? RAY_FLAG_NONE : RAY_FLAG_FORCE_NON_OPAQUE, mask, d);
        while (q.Proceed())
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                liveStops(liveObject(q.CandidateInstanceID(), q.CandidateGeometryIndex()), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
                q.CommitNonOpaqueTriangleHit();
        if (q.CommittedStatus() == COMMITTED_NOTHING)
            return 1.0;
        if (!liveGone(q.CommittedInstanceID(), q.CommittedGeometryIndex()))
            return 0.0;
    }
    return 0.0;
}
#endif
bool liveClear(float3 a, float3 b)
{
    const float3 d = b - a;
    const float l = length(d);
    return l < 1e-3 || liveOpen(a, d / l, l, LIVE_SEEN) > 0.5;
}

// ------------------------------------------------------------------------------ homes
// Every place lies still in its home: the world, as the cache counts it, or the space of a carrier. The light itself is the
// world's: a car that turns has the sun on its other side.
uint liveHome(LivePlace m) { return m.kind >> 8; }
float3 liveRows(float4 rows[3], float3 p, float w) { return float3(dot(rows[0], float4(p, w)), dot(rows[1], float4(p, w)), dot(rows[2], float4(p, w))); }
float3 liveToHome(float3 p, uint home) { return home == 0 ? p + lp.shift.xyz : liveRows(lp.carriers[home - 1].toHome, p, 1.0); }
float3 liveFromHome(float3 p, uint home) { return home == 0 ? p - lp.shift.xyz : liveRows(lp.carriers[home - 1].toRender, p, 1.0); }
float3 liveTurnToHome(float3 n, uint home) { return home == 0 ? n : liveRows(lp.carriers[home - 1].toHome, n, 0.0); }
float3 liveTurnFromHome(float3 n, uint home) { return home == 0 ? n : liveRows(lp.carriers[home - 1].toRender, n, 0.0); }
bool liveYoungHome(uint home) { return home != 0 && (asuint(lp.carriers[home - 1].high.w) & 2u) != 0; }

// The home of what a pixel shows: a carrier it is inside of, when it moved as that did and not as the world. (While a carrier stands still both are the same, and what is inside of it is its own.)
uint livePixelHome(int2 pixel, float3 p)
{
    const float2 was = (float2(pixel) + 0.5) * lp.full.zw - motionMap.Load(int3(pixel, 0)).xy;
    for (uint i = 0; i < LIVE_CARRIERS; ++i)
    {
        const LiveCarrier c = lp.carriers[i];
        if (asuint(c.low.w) == 0)
            continue;
        const float3 at = liveRows(c.toHome, p, 1.0);
        if (any(at < c.low.xyz - 0.05) || any(at > c.high.xyz + 0.05))
            continue;
        if ((asuint(c.high.w) & 1u) == 0)
            return i + 1;
        const float4 its = mul(mePrevViewProjMatrix(), float4(liveRows(c.before, at, 1.0), 1.0)), worlds = mul(mePrevViewProjMatrix(), float4(p, 1.0));
        if (its.w <= 1e-3 || worlds.w <= 1e-3)
            return i + 1;
        if (distance(its.xy / its.w * 0.5 + 0.5, was) <= distance(worlds.xy / worlds.w * 0.5 + 0.5, was))
            return i + 1;
    }
    return 0;
}

struct LiveSurface
{
    float3 position;
    float3 normal;       // for shading, on the ray's side
    float3 face;         // the triangle's, on the ray's side
    float3 color;
    float3 emission;     // pre-exposed units, as materials add it
    float smoothness;
    bool back;           // the ray met the back of a one-sided surface: no light comes from there
    bool moves;
    uint home;
};

// The triangle's normal at a hit, on the ray's side.
float3 liveHitFace(LiveHit h, float3 direction)
{
    const LiveInstance i = liveInstances[h.instance];
    let index = (uint*)(uint64_t(i.indices.x) | (uint64_t(i.indices.y) << 32));
    let v = (float*)(uint64_t(i.vertices.x) | (uint64_t(i.vertices.y) << 32));
    const uint a = index[h.triangle * 3] * LIVE_VERTEX, b = index[h.triangle * 3 + 1] * LIVE_VERTEX, c = index[h.triangle * 3 + 2] * LIVE_VERTEX;
    const float3 pa = float3(v[a], v[a + 1], v[a + 2]), pb = float3(v[b], v[b + 1], v[b + 2]), pc = float3(v[c], v[c + 1], v[c + 2]);
    const float3 area = cross(mul((float3x3)h.toWorld, pb - pa), mul((float3x3)h.toWorld, pc - pa));
    const float3 face = dot(area, area) > 1e-20 ? normalize(area) : -direction;
    return dot(face, direction) > 0.0 ? -face : face;
}

// cone: how wide the ray is at its hit, m (which mip of the textures).
LiveSurface liveSurface(LiveHit h, float3 origin, float3 direction, float cone)
{
    const LiveInstance i = liveInstances[h.instance];
    let index = (uint*)(uint64_t(i.indices.x) | (uint64_t(i.indices.y) << 32));
    let v = (float*)(uint64_t(i.vertices.x) | (uint64_t(i.vertices.y) << 32));
    let bits = (uint*)v;
    const uint a = index[h.triangle * 3] * LIVE_VERTEX, b = index[h.triangle * 3 + 1] * LIVE_VERTEX, c = index[h.triangle * 3 + 2] * LIVE_VERTEX;
    const float3 w = float3(1.0 - h.uv.x - h.uv.y, h.uv);
    const float3 pa = float3(v[a], v[a + 1], v[a + 2]), pb = float3(v[b], v[b + 1], v[b + 2]), pc = float3(v[c], v[c + 1], v[c + 2]);
    const float3 n = float3(v[a + 3], v[a + 4], v[a + 5]) * w.x + float3(v[b + 3], v[b + 4], v[b + 5]) * w.y + float3(v[c + 3], v[c + 4], v[c + 5]) * w.z;
    const float3 e1 = mul((float3x3)h.toWorld, pb - pa), e2 = mul((float3x3)h.toWorld, pc - pa);
    const float3 area = cross(e1, e2);
    LiveSurface s;
    s.position = origin + direction * h.t;
    s.normal = mul(n, (float3x3)h.toObject);
    s.normal = dot(s.normal, s.normal) > 1e-20 ? normalize(s.normal) : float3(0, 1, 0);
    s.face = dot(area, area) > 1e-20 ? normalize(area) : s.normal;
    if (dot(s.face, s.normal) < 0.0)  // (the normals say which side is the front, however the triangle is wound or mirrored)
        s.face = -s.face;
    s.back = false;
    if (dot(s.face, direction) > 0.0)
    {
        s.back = (i.flags & ME_LIVE_TWO_SIDED) == 0;
        s.face = -s.face;
        s.normal = -s.normal;
    }
    s.color = i.baseColor;
    if ((i.flags & ME_LIVE_VERTEX_COLOR) != 0)
    {
        const uint ca = bits[a + 6], cb = bits[b + 6], cc = bits[c + 6];
        const float3 vertex = float3(ca & 255u, (ca >> 8) & 255u, (ca >> 16) & 255u) * w.x + float3(cb & 255u, (cb >> 8) & 255u, (cb >> 16) & 255u) * w.y +
                              float3(cc & 255u, (cc >> 8) & 255u, (cc >> 16) & 255u) * w.z;
        s.color *= meSRGBToLinear(vertex / 255.0);
    }
    s.emission = i.emission;
    if ((i.baseMap | i.emissionMap) != 0)
    {
        const float2 ta = float2(v[a + 7], v[a + 8]), tb = float2(v[b + 7], v[b + 8]), tc = float2(v[c + 7], v[c + 8]);
        const float2 uv = ta * w.x + tb * w.y + tc * w.z;
        const float2 t1 = tb - ta, t2 = tc - ta;
        // texture area per world area (Akenine-Moller et al., "Texture Level of Detail Strategies for Real-Time Ray Tracing")
        const float density = sqrt(abs(t1.x * t2.y - t1.y * t2.x) / max(length(area), 1e-12)) * cone;
        if (i.baseMap != 0)
        {
            uint width, height, levels;
            liveTextures[NonUniformResourceIndex(i.baseMap - 1)].GetDimensions(0, width, height, levels);
            s.color *= liveTextures[NonUniformResourceIndex(i.baseMap - 1)].SampleLevel(uv, log2(max(density * float(max(width, height)), 1.0))).rgb;
        }
        if (i.emissionMap != 0)
        {
            uint width, height, levels;
            liveTextures[NonUniformResourceIndex(i.emissionMap - 1)].GetDimensions(0, width, height, levels);
            s.emission *= liveTextures[NonUniformResourceIndex(i.emissionMap - 1)].SampleLevel(uv, log2(max(density * float(max(width, height)), 1.0))).rgb;
        }
    }
    s.color = clamp(s.color, 0.0, 0.95);  // (no surface gives back all it gets: bounces settle)
    s.smoothness = i.smoothness;
    s.moves = (i.flags & ME_LIVE_MOVES) != 0;
    s.home = i.flags >> ME_LIVE_CARRIER;
    return s;
}

// ------------------------------------------------------------------------------ lights
float3 liveSunNits() { return meMainLightColor() * meFrame.exposure.y; }
float liveSunReaches(float3 p, float3 n, float2 u)
{
    const float3 l = meMainLightDirection();
    if (dot(n, l) <= 0.0 || !any(meMainLightColor() > 0.0))
        return 0.0;
    return liveOpen(p, liveInCone(l, lp.sun.x, u), lp.trace.y * 4.0);
}

// The lamps' light on a surface, nits (irradiance / pi): a few of them are looked at, one is picked by what it would give
// and gets the ray.
float3 liveLampLight(float3 p, float3 n, uint candidates, inout LiveRandom random)
{
    const uint lamps = lp.counts.x;
    if (lamps == 0)
        return 0.0;
    MEBrdf b;
    b.n = n;
    b.v = n;
    b.NdotV = 1.0;
    b.diffuseColor = 1.0;
    b.f0 = 0.0;
    b.perceptual = 1.0;
    b.a = 1.0;
    const uint looks = min(lamps, max(candidates, 1u));
    const float stride = float(lamps) / float(looks), start = random.next();
    float all = 0.0, pick = random.next();
    uint taken = LIVE_NONE;
    float3 light = 0.0;
    float weight = 1.0;
    for (uint k = 0; k < looks; ++k)
    {
        const uint index = min(uint((float(k) + start) * stride), lamps - 1);
        const MELight l = liveLamps[index];
        const MELightSample s = meSampleLight(b, l, p);
        const float3 given = s.radiance * saturate(dot(n, s.l));
        const float w = meLuminance(given);
        if (w <= 0.0)
            continue;
        all += w;
        const float chance = w / all;
        if (pick < chance)
        {
            taken = index;
            light = given;
            weight = w;
            pick /= chance;
        }
        else
            pick = (pick - chance) / (1.0 - chance);
    }
    if (taken == LIVE_NONE)
        return 0.0;
    const MELight l = liveLamps[taken];
    const uint type = uint(l.colorType.w);
    float3 direction;
    float reach = lp.trace.y * 4.0;
    if (type == ME_LIGHT_DIRECTIONAL)
        direction = liveInCone(-l.directionCos.xyz, lp.sun.x, random.next2());
    else
    {
        float3 to = l.positionRange.xyz;
        if (type == ME_LIGHT_RECT || type == ME_LIGHT_DISC)
        {
            float2 u = random.next2() * 2.0 - 1.0;
            if (type == ME_LIGHT_DISC)
            {
                const float phi = u.x * LIVE_PI;
                u = sqrt(abs(u.y)) * float2(cos(phi), sin(phi));
            }
            to += l.right.xyz * (u.x * l.params.x) + l.up.xyz * (u.y * l.params.y);
        }
        const float3 d = to - p;
        const float distance = max(length(d), 1e-4);
        direction = d / distance;
        reach = distance - min(0.1, distance * 0.1);  // (what holds the lamp does not hide it)
    }
    return light * (all / weight * stride * liveOpen(p, direction, reach));
}

float3 liveSky(float3 direction)  // smooth, pre-exposed: what meBaseRadiance takes without probes
{
    return meSkyLighting() ? meSkyRadiance(direction) * meFrame.sky.w : meAmbient(direction);
}

// How bright the day is, nits: the sun on a wall that faces it and the sky's mean.
float liveDay()
{
    float3 sky = 0.0;
    for (uint i = 0; i < 6; ++i)
        sky += liveSky(select(uint3(i / 2) == uint3(0, 1, 2), 1.0, 0.0) * ((i & 1) == 0 ? 1.0 : -1.0)) / 6.0;
    return meLuminance(liveSunNits() + sky * meFrame.exposure.y);
}

// ------------------------------------------------------------------------------ the cache
float liveSize(uint level) { return lp.cache.x * float(1u << level); }

// How many surfaces of a cell that face the same way have places of their own: rooms next to each other, floors.
#if LIVE_PATCHES
static const uint LIVE_SIDES = 4;
#else
static const uint LIVE_SIDES = 2;
#endif

// The key of a place and the first of the slots it can be in. side: which surface of the cell.
uint liveKey(int3 cell, uint level, uint face, uint side, uint home, out uint bucket)
{
    const uint of = home == 0 ? 0u : asuint(lp.carriers[home - 1].low.w) << 16;  // (its number: another carrier may have had its place in the list)
    const uint h = liveHash(uint(cell.x) ^ liveHash(uint(cell.y) ^ liveHash(uint(cell.z) ^ liveHash(level | (face << 8) | (side << 12) | of))));
    bucket = h & lp.table.x & ~(LIVE_BUCKET - 1);
    return liveHash(h ^ 0x9E3779B9u ^ uint(cell.x * 73856093) ^ uint(cell.z * 19349663)) | 1u;
}
uint liveFind(uint key, uint bucket)
{
    for (uint i = 0; i < LIVE_BUCKET; ++i)
        if (liveKeys[bucket + i] == key)
            return bucket + i;
    return LIVE_NONE;
}
uint liveInsert(uint key, uint bucket, out bool made)
{
    made = false;
    for (uint i = 0; i < LIVE_BUCKET; ++i)
    {
        if (liveKeys[bucket + i] != 0)
            continue;
        uint before;
        InterlockedCompareExchange(liveKeys[bucket + i], 0, key, before);
        made = before == 0;
        if (made || before == key)
            return bucket + i;
    }
    // Full: the place nobody has asked for the longest makes room. Without this, what comes into view has no light of its own until
    // csLiveSweep comes around.
    uint oldest = LIVE_NONE, age = LIVE_YOUNG;
    for (uint i = 0; i < LIVE_BUCKET; ++i)
    {
        const uint unused = lp.table.z - livePlaces[bucket + i].used;
        if (unused > age && livePlaces[bucket + i].used != 0)
        {
            age = unused;
            oldest = bucket + i;
        }
    }
    if (oldest == LIVE_NONE)
        return LIVE_NONE;
    const uint had = liveKeys[oldest];
    uint before;
    InterlockedCompareExchange(liveKeys[oldest], had, key, before);
    if (before == key)
        return oldest;
    if (had == 0 || before != had)
        return LIVE_NONE;  // (another thread took it for somebody else)
    // (not known until its maker has written it: others wait, as with a free one)
    livePlaces[oldest].count = 0.0;
    livePlaces[oldest].used = 0;
    made = true;
    return oldest;
}
uint liveFace(float3 n)
{
    const float3 a = abs(n);
    return a.x > a.y && a.x > a.z ? (n.x > 0.0 ? 0u : 1u) : a.y > a.z ? (n.y > 0.0 ? 2u : 3u) : (n.z > 0.0 ? 4u : 5u);
}
uint livePackNormal(float3 n)
{
    const uint2 e = uint2(meOctEncode(n) * 65535.0 + 0.5);
    return e.x | (e.y << 16);
}
float3 liveUnpackNormal(uint p) { return meOctDecode(float2(p & 0xFFFFu, p >> 16) / 65535.0); }

float2 liveHalfs(uint v) { return spirv_asm { result: $$float2 = OpExtInst glsl450 UnpackHalf2x16 $v }; }
// What rare bright rays bring to a place, as the light of LivePlace: spread over the patches around, calm (LivePatch.wide).
float3 liveWide(uint place, LivePlace m)
{
#if LIVE_PATCHES
    const LivePatch p = livePatches[place];
    if (p.wideKnown == 0)
        return 0.0;
    const float4 y = float4(liveHalfs(p.wide.x), liveHalfs(p.wide.y)) / LIVE_SMALL;
    const float l0 = max(y.x * 0.282095, 0.0), l = max(l0 + 0.325735 * dot(y.yzw, liveTurnFromHome(liveUnpackNormal(m.normal), liveHome(m))), 0.0);
    return max(meYCoCgToRgb(float3(l, liveHalfs(p.wideChroma) * (0.282095 / LIVE_SMALL * l / max(l0, 1e-6)))), 0.0);
#else
    return 0.0;
#endif
}

// Something moved or was switched around here lately.
bool liveAwake(LivePlace m)
{
    // (what moves is lit by other surroundings all the time)
    const uint home = liveHome(m);
    if (home != 0 && (asuint(lp.carriers[home - 1].high.w) & 1u) != 0)
        return true;
    const float3 anchor = home == 0 ? m.anchor : liveFromHome(m.anchor, home) + lp.shift.xyz;
    for (uint w = 0; w < 8 && lp.wakes[w].w > 0.0; ++w)
        if (distance(anchor, lp.wakes[w].xyz) < lp.wakes[w].w)
            return true;
    return false;
}

// Asks for an update of the place (once a frame; when there are more than fit, by chance, so that every one has its turn).
void liveAsk(uint place, bool urgent, bool now = false)
{
    uint before;
#if LIVE_PATCHES
    // (hundreds of pixels ask for the same one: most only have to look)
    if (livePlaces[place].asked == lp.table.z + (now ? 0u : 1u) && livePlaces[place].used == lp.table.z)
        return;
#endif
    InterlockedExchange(livePlaces[place].used, lp.table.z, before);
#if LIVE_PATCHES
    // now: for this frame's update, to which the last frame's rays asked some already
    const uint update = lp.table.z + (now ? 0u : 1u);
    InterlockedExchange(livePlaces[place].asked, update, before);
    if (before == update)
        return;
    const uint list = now ? lp.counts.y ^ 1 : lp.counts.y;
    // A patch that has come to rest needs no new light in every frame, and one that only rays see even less. When many notice that the
    // light changes (csPatchArguments), all of them are asked again.
    if (!urgent)
    {
        const float knows = livePlaces[place].count, middle = 0.5 * lp.cache.z, full = 0.95 * lp.cache.z;
        const float often = knows < middle ? 1.0 : knows < full ? 0.5 : now ? 0.25 : 0.17;
        LiveRandom turn = liveRandom(place ^ 0x5A5A5A5Au, lp.table.z);
        if (turn.next() > max(often, asfloat(liveArguments[7])))
        {
            if (!liveAwake(livePlaces[place]))
                return;
        }
    }
#else
    if (before == lp.table.z && !urgent)
        return;
    const uint list = lp.counts.y;
#endif
    InterlockedAdd(liveRequests[2 + list], 1);
    const float wanted = float(liveRequests[2 + (list ^ 1)]);
    if (!urgent && wanted > float(lp.table.y))
    {
        // more than there is time for: what has settled can wait, and so can what only rays see, of which many together light a patch
        float need = 1.0;
#if LIVE_PATCHES
        const float known = livePlaces[place].count;
        need = now ? (known < 8.0 ? 8.0 : known < 16.0 ? 3.0 : 1.5) : (known < 4.0 ? 2.0 : 0.7);
#endif
        LiveRandom r = liveRandom(place, lp.table.z);
        if (r.next() * wanted > float(lp.table.y) * need)
            return;
    }
    uint at;
    InterlockedAdd(liveRequests[list], 1, at);
    if (at < lp.counts.w)
        liveRequests[LIVE_LIST + list * lp.counts.w + at] = place;
}

#if LIVE_PATCHES
// What stands close to a patch's anchor along its surface, in 8 directions: a wall between two rooms that share a cell. Along a
// straight wall the inverse of the distance is a cosine of the angle, which two directions determine: eight are enough for it.
static const float LIVE_NEAR_WALL = 0.005;  // of the patch's size: closer than this is this close
static const float LIVE_FAR_WALL = 3.0;     // and nothing is known beyond
static const float LIVE_WALL_STEPS = 254.0 / log2(LIVE_FAR_WALL / LIVE_NEAR_WALL);  // (a step is 2.5 %)
uint livePackWall(float t) { return t < 0.0 || t >= LIVE_FAR_WALL ? 0u : 1u + uint(log2(LIVE_FAR_WALL / max(t, LIVE_NEAR_WALL)) * LIVE_WALL_STEPS + 0.5); }
float liveWallNear(uint2 walls, uint i)  // 1 / the distance; 0: free
{
    const uint b = ((i < 4 ? walls.x : walls.y) >> (8 * (i & 3u))) & 255u;
    return b == 0 ? 0.0 : exp2(float(b - 1) / LIVE_WALL_STEPS) / LIVE_FAR_WALL;
}
float3 liveWallDirection(float3x3 basis, uint i)  // (a little up: the surface may be bent)
{
    const float a = float(i) * (LIVE_PI / 4.0);
    return normalize(basis[0] * cos(a) + basis[1] * sin(a) + basis[2] * 0.08);
}
// How far the way along the surface is free towards `along` (in the plane of the basis), in the patch's sizes.
// surely: as far as it is by any reading of the directions. Beside a corner, or where a wall ends, they allow more than one.
float liveFree(uint2 walls, float2 along, out float surely)
{
    const float a = frac(atan2(along.y, along.x) / (2.0 * LIVE_PI)) * 8.0;
    const uint i = min(uint(a), 7u);
    const float turn = (a - float(i)) * (LIVE_PI / 4.0);
    const float4 near = float4(liveWallNear(walls, (i + 7) & 7u), liveWallNear(walls, i), liveWallNear(walls, (i + 1) & 7u), liveWallNear(walls, (i + 2) & 7u));
    const float s = sin(turn), t = sin(LIVE_PI / 4.0 - turn), c = sin(LIVE_PI / 4.0 + turn), d = sin(LIVE_PI / 2.0 - turn);
    // one wall through both directions; or a corner between them, where the walls of either side meet
    const float straight = near.y * t + near.z * s;
    const float corner = max(near.y * c - near.x * s, near.z * d - near.w * t);
    const float inverse = min(straight, corner) / sin(LIVE_PI / 4.0), most = max(straight, corner) / sin(LIVE_PI / 4.0);
    surely = most > 0.0 ? 1.0 / most : 1e6;
    return inverse > 0.0 ? 1.0 / inverse : 1e6;
}
// exactly: with a ray where the directions leave a doubt. For light that is carried on (pixels ask far more often, and show it only
// where they are).
bool liveSees(LivePlace known, uint place, float3 p, float3 n, bool exactly = false)
{
    const uint home = liveHome(known);
    const float3 up = liveUnpackNormal(known.normal);
    if (dot(up, liveTurnToHome(n, home)) <= 0.3)
        return false;
    const float3 d = liveToHome(p, home) - known.anchor;
    if (abs(dot(d, up)) > min(0.35 * known.size, 2.0))
        return false;  // (another floor, the top of a table)
    const float3x3 basis = liveBasis(up);
    const float2 along = float2(dot(basis[0], d), dot(basis[1], d));
    const float way = length(along) / known.size;
    if (way < 0.005)
        return true;
    // (no wall anywhere around it, the most common case: the angles below would say the same)
    if (all(livePatches[place].walls == 0) && livePatches[place].more != 0 && livePatches[place].spare.y != LIVE_NONE)
        return way < 0.95 * LIVE_FAR_WALL;
    // One that was just made has not looked for its walls yet, and that must not count as none: a patch on the ground outside gave the
    // sun to the floor of a closed room, and what lives on many bounces kept it for minutes.
    bool doubt = livePatches[place].more == 0 || livePatches[place].spare.y == LIVE_NONE;
    if (doubt && way >= LIVE_FAR_WALL)
        return false;
    if (!doubt)
    {
        float surely;
        if (way >= 0.95 * min(liveFree(livePatches[place].walls, along, surely), LIVE_FAR_WALL))
            return false;
        doubt = exactly && way >= 0.95 * surely;
    }
    return !doubt || liveClear(liveFromHome(known.anchor + up * (0.02 * known.size), home), p + n * (0.02 * known.size));
}
#else
static const float LIVE_ABOVE = 0.1;  // of the size
// A free way between the two: a short ray above the surface, so that its own bumps, a molding or a leaf lying on it do not count as
// walls. (Close to the surface, two of five rays through a detailed building found nothing they could use.)
float3 liveAbove(float3 p, float3 n, float size) { return p + n * min(LIVE_ABOVE * size, 0.2); }
bool liveSees(LivePlace known, uint place, float3 p, float3 n, bool exactly = false)
{
    const uint home = liveHome(known);
    const float3 up = liveUnpackNormal(known.normal), facing = liveTurnToHome(n, home);
    if (dot(up, facing) <= 0.3)
        return false;
    // Most cells have no wall in them, and most parts of the others are on one side of it: what rays found for a part of the cell is
    // remembered (1: seen, 2: hidden). A part where they found both is asked every time, the others now and then: doors move.
    const uint axis = liveFace(facing) / 2;
    const float3 inside = frac(liveToHome(p, home) / known.size) * 4.0;
    const uint2 part = min(uint2(axis == 0 ? inside.yz : axis == 1 ? inside.zx : inside.xy), 3u);
    const uint shift = 2 * (part.x + 4 * part.y), found = (known.asked >> shift) & 3u;
    if ((found == 1 || found == 2) && (liveHash(asuint(p.x) ^ liveHash(asuint(p.z) ^ lp.table.z)) & 7u) != 0)
        return found == 1;
    const bool clear = liveClear(liveFromHome(liveAbove(known.anchor, up, known.size), home), liveAbove(p, n, known.size));
    const uint now = clear ? 1u : 2u;
    if ((found & now) == 0)
        InterlockedOr(livePlaces[place].asked, now << shift);
    return clear;
}
#endif

// A point of the place's cell, in the plane of its anchor: along the two axes its face does not look to. n and the point: in its home.
float3 liveInCell(LivePlace m, float3 n, float2 u)
{
    const uint axis = liveFace(n) / 2;
    const uint2 across = axis == 0 ? uint2(1, 2) : axis == 1 ? uint2(2, 0) : uint2(0, 1);
    const float2 spot = (floor(float2(m.anchor[across.x], m.anchor[across.y]) / m.size) + u) * m.size;
    float3 p = m.anchor;
    p[across.x] = spot.x;
    p[across.y] = spot.y;
    p[axis] -= dot(p - m.anchor, n) / n[axis];
    return p;
}

// The sun's light right here, nits (irradiance / pi), with a ray to it. A place does not keep how much of the sun it gets: it is
// larger than a sunlit spot, and its average would bring the sun to all that is in the shade beside the spot.
float3 liveSunLight(float3 p, float3 n, float2 u)
{
    return liveSunReaches(p, n, u) > 0.0 ? liveSunNits() * (saturate(dot(n, meMainLightDirection())) * meCloudShadow(p)) * meMainLightPattern(p) : 0.0;
}

// The light at a point the cache does not know, without the sun: rays from here, and for what comes from further away the base light.
float3 liveHere(float3 p, float3 n, inout LiveRandom random)
{
    float3 l = liveLampLight(p, n, 16, random);
    const MEBasePlace place = meBasePlace(meNoBaseLight(), p, n, 0.0);
    if (place.probes.weight > 0.0)
        l += meProbeIrradiance(place.probes, n);
    if (place.probes.weight > 0.99)
        return l;
    // no probes: a ray for what comes from further away, one more bounce of it
    const float3 direction = liveCosineDirection(n, random.next2());
    const LiveHit h = liveTrace(p, direction, 0.0, lp.trace.y);
    float3 light = 0.0;
    if (h.t < 0.0)
        light = liveSky(direction) * meFrame.exposure.y;
    else
    {
        const LiveSurface s = liveSurface(h, p, direction, h.t * 0.5);
        if (!s.back)
        {
            const float3 q = s.position + s.face * (0.002 + 0.0005 * h.t);
            const float3 sun = liveSunLight(q, s.normal, random.next2());
            light = s.color * (sun + liveLampLight(q, s.normal, 4, random)) * lp.history.w + s.emission * meFrame.exposure.y;
        }
    }
    l += light * (1.0 - place.probes.weight);
    return l;
}

// How large the place at a hit may be, for a ray that came so far: it brings home a part of all the light over there, about as
// wide as the ray's share of the directions. The smallest places are for what the eye sees. With them wherever a ray arrives, a
// building needs a hundred thousand places, each asks for more of them, and none gets its rays in time.
#if LIVE_PATCHES
static const uint LIVE_FINER = 0;
static const float LIVE_COARSE = 4.0;  // of the smallest size (the sun is asked for at every hit: a sunlit spot is smaller than this). Twice that
                                        // let light through thin walls: a cell of 2 m reaches far into the next room
#else
static const uint LIVE_FINER = 2;  // where walls run through a cell, places of half and of a quarter its size
static const float LIVE_COARSE = 4.0;
#endif
float liveCoarse(float way) { return max(way * 0.25, LIVE_COARSE * lp.cache.x); }

// What a place of the world has for a point of a home that was the world's a moment ago: a car that drives off keeps the light it stood
// in. at, facing: in that home. LIVE_NONE: nothing.
uint liveBeforeHome(float3 at, float3 facing, uint level)
{
    uint bucket;
    const uint key = liveKey(int3(floor(at / liveSize(level))), level, liveFace(facing), 0, 0, bucket);
    const uint place = liveFind(key, bucket);
    if (place == LIVE_NONE)
        return LIVE_NONE;
    const LivePlace known = livePlaces[place];
    const float3 up = liveUnpackNormal(known.normal);
    return known.count >= 2.0 && dot(up, facing) > 0.7 && abs(dot(at - known.anchor, up)) < 0.1 * known.size ? place : LIVE_NONE;
}

// The light at a surface that is `distance` from the eye. p is a little off it. least: the smallest place it may be (m).
float3 liveLookup(float3 p, float3 n, uint home, float distance, float least, inout LiveRandom random)
{
    // the sizes change with the distance, blended by chance so that there is no line where they do
    const float steps = log2(max(max(distance / lp.cache.y, least / lp.cache.x), 1.0));
    uint level = min(uint(steps + random.next()), 15u);
    const float3 at = liveToHome(p, home), facing = liveTurnToHome(n, home);
    const uint face = liveFace(facing);
    const uint finest = level - min(level, LIVE_FINER);
    uint place = LIVE_NONE;
    bool made = false;
    while (true)
    {
        const int3 cell = int3(floor(at / liveSize(level)));
        bool walled = false;  // its places are known, and there is a wall between each of them and here
        for (uint side = 0; side < LIVE_SIDES; ++side)
        {
            uint bucket;
            const uint key = liveKey(cell, level, face, side, home, bucket);
            place = liveFind(key, bucket);
            if (place == LIVE_NONE)
                place = liveInsert(key, bucket, made);
            if (place == LIVE_NONE || made)
                break;
            const LivePlace known = livePlaces[place];
            if (!(known.count > 0.0))
                break;  // (made in this very frame: written by somebody else right now)
            // a wall may run through the cell: the place counts for what its anchor sees
            if (liveSees(known, place, p, n, true))
            {
                liveAsk(place, false);
                return known.light + liveWide(place, known);
            }
            // all are others': the last one is taken over when nobody asked for it lately
            if (side == LIVE_SIDES - 1)
            {
                uint before = known.used;
                uint was = ~before;
                if (lp.table.z - before >= 8)
                    InterlockedCompareExchange(livePlaces[place].used, before, lp.table.z, was);
                made = was == before;
                walled = !made;
            }
        }
        if (!walled || level == finest)
            break;
        --level;
    }
    const float size = liveSize(level);
    // a new place, or none for this spot: what the same spot has in another size, else rays from here
    float3 l = 0.0;
    float count = 0.0;
    for (uint k = 0; k < 2 && count == 0.0; ++k)
    {
        const uint other = k == 0 ? level + 1 : level - 1;
        if (other > 15)
            continue;
        uint bucket;
        const uint key = liveKey(int3(floor(at / liveSize(other))), other, face, 0, home, bucket);
        const uint near = liveFind(key, bucket);
        if (near == LIVE_NONE)
            continue;
        const LivePlace known = livePlaces[near];
        if (known.count < 2.0 || dot(liveUnpackNormal(known.normal), facing) < 0.7 || !liveSees(known, near, p, n))
            continue;
#if LIVE_PATCHES
        // (what a new one begins with stays for long, so this one looks: directions between the eight a patch knows can miss a thin wall)
        if (!liveClear(liveFromHome(known.anchor + liveUnpackNormal(known.normal) * (0.02 * known.size), home), p + n * (0.02 * known.size)))
            continue;
#endif
        l = known.light + liveWide(near, known);
        count = min(known.count, 4.0);
    }
    if (count == 0.0 && liveYoungHome(home))
    {
        const uint before = liveBeforeHome(at, facing, level);
        if (before != LIVE_NONE)
        {
            l = livePlaces[before].light + liveWide(before, livePlaces[before]);
            count = min(livePlaces[before].count, 4.0);
        }
    }
    if (count == 0.0)
    {
        l = liveHere(p, n, random);
        count = 1.0;
    }
    if (made)
    {
        LivePlace m;
        m.anchor = at;
        m.normal = livePackNormal(facing);
        m.light = l;
        m.count = count;
        m.kind = home << 8;
        m.used = lp.table.z;
        m.size = size;
        m.asked = 0;
        livePlaces[place] = m;
#if LIVE_PATCHES
        livePatches[place] = (LivePatch)0;
#endif
        liveAsk(place, true);
    }
    return l;
}

// What a surface sends back to a ray, nits.
float3 liveRadiance(LiveSurface s, float distance, float least, inout LiveRandom random)
{
    if (s.back)
        return 0.0;
    const float3 p = s.position + s.face * (0.002 + 0.0005 * distance);
    const float3 light = liveLookup(p, s.normal, s.home, distance, least, random) + liveSunLight(p, s.normal, random.next2());
    return s.color * light * lp.history.w + s.emission * meFrame.exposure.y;
}

// ------------------------------------------------------------------------------ rays from pixels
// The world normal of a full-resolution pixel (as ssgi.slang's ssgiNormal).
float3 liveDepthNormal(int2 p, float3 positionView)
{
    const int2 size = int2(lp.full.xy);
    float3 pos[4];
    const int2 offsets[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    for (int i = 0; i < 4; ++i)
    {
        const int2 q = clamp(p + offsets[i], int2(0, 0), size - 1);
        pos[i] = meScreenViewPosition((float2(q) + 0.5) * lp.full.zw, depthPyramid.Load(int3(q, 0)).r, lp.uvToView);
    }
    return normalize(mul(meInvViewMatrix(), float4(meScreenNormalFromPositions(positionView, pos[0], pos[1], pos[2], pos[3]), 0.0)).xyz);
}
#if LIVE_PATCHES
// The surface around a pixel, without the bumps of its normal map: a patch covers thousands of them. Taken from a single pixel,
// one woven cloth would be split over patches of every direction, each of them another light.
float3 livePixelNormal(int2 p, float3 positionView)
{
    const float3 plane = meScreenDrawnPlane(depthPyramid, normalsMap, p, positionView, lp.uvToView, lp.full, meInvViewMatrix());
    const float spacing = max(lp.trace.w, 2.0) * 0.5;
    float3 sum = 0.0;
    for (int i = 0; i < 16; ++i)
    {
        const int2 q = p + int2(round((float2(i & 3, i >> 2) - 1.5) * spacing));
        if (any(q < 0) || any(q >= int2(lp.full.xy)))
            continue;
        const float4 n = normalsMap.Load(int3(q, 0));
        if (n.a <= 0.5)
            continue;
        const float3 there = meScreenViewPosition((float2(q) + 0.5) * lp.full.zw, depthPyramid.Load(int3(q, 0)).r, lp.uvToView);
        const float off = abs(dot(plane, mul(meInvViewMatrix(), float4(there - positionView, 0.0)).xyz));
        // (not from around a corner, as in meScreenSurfaceNormal: the patch of a place beside an edge lay halfway between the two sides)
        const float3 its = normalize(n.xyz * 2.0 - 1.0);
        sum += its * (exp(-off / max(abs(positionView.z), 1e-3) * 200.0) * smoothstep(0.1, 0.6, dot(plane, its)));
    }
    return dot(sum, sum) > 1e-4 ? normalize(sum) : plane;
}
#else
float3 livePixelNormal(int2 p, float3 positionView)
{
    const float4 n = normalsMap.Load(int3(p, 0));
    return n.a > 0.5 ? normalize(n.xyz * 2.0 - 1.0) : liveDepthNormal(p, positionView);
}
#endif

struct LivePixel
{
    float depth;
    float3 position;  // render space
    float3 normal;    // on the eye's side
    float3 origin;    // where its rays begin: off the surface by what the depth buffer and simpler copies of models may be wrong
    float3 view;      // from the eye
};
bool livePixel(int2 fp, out LivePixel o)
{
    o = (LivePixel)0;
    o.depth = depthPyramid.Load(int3(fp, 0)).r;
    if (meScreenIsSky(o.depth))
        return false;
    const float3 P = meScreenViewPosition((float2(fp) + 0.5) * lp.full.zw, o.depth, lp.uvToView);
    o.position = mul(meInvViewMatrix(), float4(P, 1.0)).xyz;
    o.view = normalize(o.position - meFrame.cameraPos.xyz);
    o.normal = livePixelNormal(fp, P);
    const float facing = dot(o.normal, o.view);
    if (facing > 0.0)
        o.normal = normalize(o.normal - o.view * (facing * 1.01));
    o.origin = o.position + o.normal * (0.003 + 2.0 * lp.shift.w * o.depth) - o.view * (0.001 * o.depth);
    return true;
}

// Whether the pixel shows something the last frame did not: nothing is known of its light yet.
bool liveAppeared(int2 fp, float depth)
{
    const float2 before = meScreenReproject((float2(fp) + 0.5) * lp.full.zw, motionMap.Load(int3(fp, 0)).xy);
    if (lp.history.x <= 0.0 || any(before <= 0.0) || any(before >= 1.0))
        return true;
    return abs(colorHistory.Load(int3(int2(before * lp.full.xy), 0)).a - depth) > 0.1 * depth;
}

// Directions in LIVE_BINS equal parts of the sphere: where the light came from is remembered in them.
static const uint LIVE_BINS = 64;
uint liveBin(float3 d)
{
    const uint z = min(uint((d.y * 0.5 + 0.5) * 8.0), 7u);
    const uint phi = min(uint((atan2(d.z, d.x) / (2.0 * LIVE_PI) + 0.5) * 8.0), 7u);
    return z * 8 + phi;
}
float3 liveInBin(uint bin, float2 u)
{
    const float y = (float(bin / 8) + u.x) / 4.0 - 1.0, phi = ((float(bin % 8) + u.y) / 8.0 - 0.5) * 2.0 * LIVE_PI, side = sqrt(max(1.0 - y * y, 0.0));
    return float3(side * cos(phi), y, side * sin(phi));
}

// ------------------------------------------------------------------------------ rays from pixels
// The sun's highlight goes toward the eye, not to the surface that asks: without it, a floor in the sun would light the room by
// more than it gets. color: what the screen shows, pre-exposed.
float3 liveWithoutHighlight(float3 color, LiveSurface s)
{
    const float3 l = meMainLightDirection();
    const float facing = dot(s.normal, l);
    if (facing <= 0.0 || !any(meMainLightColor() > 0.0))
        return color;
    const float3 v = normalize(meFrame.cameraPos.xyz - s.position), h = normalize(l + v);
    const float perceptual = clamp(1.0 - s.smoothness, 0.045, 1.0), a = perceptual * perceptual;
    const float shine = meD_GGX(saturate(dot(s.normal, h)), a * a) * meV_SmithGGXCorrelated(max(abs(dot(s.normal, v)), 1e-4), facing, a) * ME_PI;
    const float highlight = meLuminance(meMainLightColor()) * (facing * shine * meF_Schlick(0.04, saturate(dot(v, h))).x);
    const float all = meLuminance(meMainLightColor() * s.color) * facing + highlight;
    // is the sun there? The color says so without a ray
    const float seen = meLuminance(color), sunlit = smoothstep(0.25, 0.75, seen / max(all, 1e-6));
    return color * (1.0 - sunlit * min(highlight / max(max(all, seen), 1e-6), 1.0));
}

// Last frame's color of a hit that is on the screen, pre-exposed for this frame. False: it is not, or something is in front.
bool liveOnScreen(LiveSurface s, float cone, out float3 color)
{
    color = 0.0;
    if (lp.history.x <= 0.0)
        return false;
    const float4 clip = meWorldToClip(s.position);
    if (clip.w <= 0.05)
        return false;
    const float2 uv = clip.xy / clip.w * 0.5 + 0.5;
    if (any(uv <= 0.0) || any(uv >= 1.0))
        return false;
    const int2 pixel = int2(uv * lp.full.xy);
    if (abs(depthPyramid.Load(int3(pixel, 0)).r - clip.w) > 0.01 * clip.w + 0.01)
        return false;
    const float4 n = normalsMap.Load(int3(pixel, 0));
    if (n.a > 0.5 && dot(normalize(n.xyz * 2.0 - 1.0), s.normal) < 0.7)
        return false;
    const float2 before = meScreenReproject(uv, motionMap.Load(int3(pixel, 0)).xy);
    const float2 edge = min(before, 1.0 - before) * lp.full.xy;
    if (min(edge.x, edge.y) < 2.0)
        return false;
    const float past = colorHistory.Load(int3(int2(before * lp.full.xy), 0)).a;
    if (abs(past - clip.w) > 0.1 * clip.w && !s.moves)
        return false;
    const float mip = clamp(log2(max(cone / (lp.shift.w * clip.w), 1.0)), 0.0, min(lp.history.y, 3.0));
    color = liveWithoutHighlight(colorHistory.SampleLevel(linearSampler, before, mip).rgb * lp.history.x, s);
    return true;
}
