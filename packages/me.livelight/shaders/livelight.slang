// Live light (render/LiveLight.cpp, docs/design/live-light.md): what reaches a surface from its surroundings, found with
// rays through the scene every frame, on graphics cards with ray tracing units.
//
//   csLiveSweep     forgets the places nobody asked for in a while (a part of the cache per frame)
//   csLiveArguments how many places csLiveUpdate has to do (indirect dispatch)
//   csLiveUpdate    the light at the places rays asked for in the last frame: the sun, one lamp and one more bounce, a ray each
//   csLiveTrace     takes the place of ssgi.slang's csSsgiTrace: rays from the pixels; accumulation and filter are SSGI's
//   csLiveReflect   screen-space reflections, and rays where they found nothing
//   csLiveSun       the sun's shadow of every pixel, a ray each
//
// What a ray sees is lit by the first of these that knows it (idTech 8's order: screen, world, probes):
//   1. the screen: last frame's color where the hit is on it
//   2. the cache: a hash table of places in the world, smaller near the camera. A place holds the light that reaches a
//      surface there (irradiance / pi, nits), averaged over frames, and is lit through the cache itself: every bounce
//   3. a place asked for the first time: a neighbor size's light, else rays right here with the base light (probes, sky)
//
// Set 0 is the frame set, set 1 this package's, set 2 the textures of all materials (MaterialSystem::textureTable).
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"

struct LiveParams
{
    float4 uvToView;   // meScreenViewRay of the projection the depth was drawn with
    float4 low;        // xy = the low resolution, zw = 1 / it
    float4 full;       // xy = render resolution, zw = 1 / it
    float4 trace;      // x = rays per pixel, y = length of rays (m), z = how far a hit shades the pixel (m), w = full / low pixels
    float4 history;    // x = this frame's exposure over the color history's (0: none), y = its last mip, z = brightest ray, w = bounce
    float4 cache;      // x = size of the smallest places (m), y = distance up to which they are used (m), z = frames a place averages, w = lamps looked at
    float4 shift;      // xyz = render space -> the cache's space; w = pixel size at 1 m
    float4 reflect_;   // x = min smoothness, y = 1 screen-space reflections are there, zw = 1 / size of the reflections
    float4 sun;        // x = the sun's half angle (radians), y = share of the rays that go where light came from in the last frame, z = groups of pixels in a row
    uint4 table;       // x = places - 1 (a power of two), y = places a frame may update, z = frame, w = frames a place is kept
    uint4 counts;      // x = lamps, y = which request list this frame writes (0, 1), z = first place csLiveSweep looks at, w = room in a list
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
    uint spare;
};
static const uint ME_LIVE_VERTEX_COLOR = 1;
static const uint ME_LIVE_TWO_SIDED = 2;
static const uint ME_LIVE_CLIP = 4;
static const uint ME_LIVE_MOVES = 8;

struct LivePlace
{
    float3 anchor;     // a point of the surface it was made for, in the cache's space
    uint normal;       // octahedral
    float3 light;      // lamps and bounces: irradiance / pi, nits
    float count;       // frames averaged (0: nothing known yet)
    float sun;         // how much of the sun reaches it, 0..1
    uint used;         // frame it was asked for last
    float size;        // m
    uint spare;
};

[[vk::binding(0, 1)]] ConstantBuffer<LiveParams> lp;
[[vk::binding(1, 1)]] RaytracingAccelerationStructure liveScene;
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

[[vk::binding(0, 2)]] Sampler2D liveTextures[];

static const float LIVE_PI = 3.14159265358979;
static const uint LIVE_VERTEX = 11;      // 4-byte words of a MeshVertex
static const uint LIVE_NONE = 0xFFFFFFFFu;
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
    if ((i.flags & ME_LIVE_CLIP) == 0 || i.baseMap == 0)
        return true;
    return liveTextures[NonUniformResourceIndex(i.baseMap - 1)].SampleLevel(liveUv(i, triangle, w), 1.0).a >= i.cutoff;
}

LiveHit liveTrace(float3 origin, float3 direction, float tMin, float tMax)
{
    RayDesc d;
    d.Origin = origin;
    d.TMin = tMin;
    d.Direction = direction;
    d.TMax = tMax;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(liveScene, RAY_FLAG_NONE, LIVE_SEEN, d);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && liveStops(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    LiveHit h = (LiveHit)0;
    h.t = -1.0;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        h.t = q.CommittedRayT();
        h.instance = q.CommittedInstanceID();
        h.triangle = q.CommittedPrimitiveIndex();
        h.uv = q.CommittedTriangleBarycentrics();
        h.toWorld = q.CommittedObjectToWorld3x4();
        h.toObject = q.CommittedWorldToObject3x4();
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
    q.TraceRayInline(liveScene, RAY_FLAG_NONE, mask, d);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && liveStops(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics()))
            q.CommitNonOpaqueTriangleHit();
    return q.CommittedStatus() == COMMITTED_NOTHING ? 1.0 : 0.0;
}
bool liveClear(float3 a, float3 b)
{
    const float3 d = b - a;
    const float l = length(d);
    return l < 1e-3 || liveOpen(a, d / l, l, LIVE_SEEN) > 0.5;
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
};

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

// ------------------------------------------------------------------------------ the cache
float liveSize(uint level) { return lp.cache.x * float(1u << level); }

// The key of a place and the first of the slots it can be in. side: 1 for the second surface of a cell (another room).
uint liveKey(int3 cell, uint level, uint face, uint side, out uint bucket)
{
    const uint h = liveHash(uint(cell.x) ^ liveHash(uint(cell.y) ^ liveHash(uint(cell.z) ^ liveHash(level | (face << 8) | (side << 12)))));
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
    return LIVE_NONE;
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

// Asks for an update of the place (once a frame; when there are more than fit, by chance, so that every one has its turn).
void liveAsk(uint place, bool urgent)
{
    uint before;
    InterlockedExchange(livePlaces[place].used, lp.table.z, before);
    if (before == lp.table.z && !urgent)
        return;
    const uint list = lp.counts.y;
    InterlockedAdd(liveRequests[2 + list], 1);
    const float wanted = float(liveRequests[2 + (list ^ 1)]);
    if (!urgent && wanted > float(lp.table.y))
    {
        LiveRandom r = liveRandom(place, lp.table.z);
        if (r.next() * wanted > float(lp.table.y))
            return;
    }
    uint at;
    InterlockedAdd(liveRequests[list], 1, at);
    if (at < lp.counts.w)
        liveRequests[LIVE_LIST + list * lp.counts.w + at] = place;
}

struct LiveLight
{
    float3 light;  // irradiance / pi, nits, without the sun
    float sun;     // 0..1
};
float3 liveTotal(LiveLight l, float3 p, float3 n)
{
    const float facing = saturate(dot(n, meMainLightDirection()));
    return l.light + (facing > 0.0 && l.sun > 0.0 ? liveSunNits() * (l.sun * facing * meCloudShadow(p)) * meMainLightPattern(p) : 0.0);
}

// The light at a point the cache does not know: rays from here, and for what comes from further away the base light.
LiveLight liveHere(float3 p, float3 n, inout LiveRandom random)
{
    LiveLight l;
    l.sun = liveSunReaches(p, n, random.next2());
    l.light = liveLampLight(p, n, 16, random);
    const MEBasePlace place = meBasePlace(meNoBaseLight(), p, n);
    if (place.probes.weight > 0.0)
        l.light += meProbeIrradiance(place.probes, n);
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
            LiveLight there;
            there.sun = liveSunReaches(q, s.normal, random.next2());
            there.light = liveLampLight(q, s.normal, 4, random);
            light = s.color * liveTotal(there, q, s.normal) * lp.history.w + s.emission * meFrame.exposure.y;
        }
    }
    l.light += light * (1.0 - place.probes.weight);
    return l;
}

// The light at a surface that is `distance` from the eye. p is a little off it.
LiveLight liveLookup(float3 p, float3 n, float distance, inout LiveRandom random)
{
    // the sizes change with the distance, blended by chance so that there is no line where they do
    const float steps = log2(max(distance / lp.cache.y, 1.0));
    const uint level = min(uint(steps + random.next()), 15u);
    const float size = liveSize(level);
    const float3 at = p + lp.shift.xyz;
    const int3 cell = int3(floor(at / size));
    const uint face = liveFace(n);
    uint place = LIVE_NONE;
    bool made = false;
    for (uint side = 0; side < 2; ++side)
    {
        uint bucket;
        const uint key = liveKey(cell, level, face, side, bucket);
        place = liveFind(key, bucket);
        if (place == LIVE_NONE)
            place = liveInsert(key, bucket, made);
        if (place == LIVE_NONE || made)
            break;
        const LivePlace known = livePlaces[place];
        if (!(known.count > 0.0))
            return liveHere(p, n, random);  // (made in this very frame: written by somebody else right now)
        // a wall may run through the cell: the place counts for what its anchor sees
        if (dot(liveUnpackNormal(known.normal), n) > 0.3 && liveClear(known.anchor - lp.shift.xyz, p))
        {
            liveAsk(place, false);
            LiveLight l;
            l.light = known.light;
            l.sun = known.sun;
            return l;
        }
        // both are others': the second one is taken over when nobody asked for it lately
        if (side == 1)
        {
            uint before = known.used;
            if (lp.table.z - before < 8)
                return liveHere(p, n, random);
            uint was;
            InterlockedCompareExchange(livePlaces[place].used, before, lp.table.z, was);
            if (was != before)
                return liveHere(p, n, random);
            made = true;
        }
    }
    // a new place: begins with what the same spot has in another size, else with rays from here
    LiveLight l;
    float count = 0.0;
    for (uint k = 0; k < 2 && count == 0.0; ++k)
    {
        const uint other = k == 0 ? level + 1 : level - 1;
        if (other > 15)
            continue;
        uint bucket;
        const uint key = liveKey(int3(floor(at / liveSize(other))), other, face, 0, bucket);
        const uint near = liveFind(key, bucket);
        if (near == LIVE_NONE)
            continue;
        const LivePlace known = livePlaces[near];
        if (known.count < 2.0 || dot(liveUnpackNormal(known.normal), n) < 0.7 || !liveClear(known.anchor - lp.shift.xyz, p))
            continue;
        l.light = known.light;
        l.sun = known.sun;
        count = min(known.count, 4.0);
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
        m.normal = livePackNormal(n);
        m.light = l.light;
        m.count = count;
        m.sun = l.sun;
        m.used = lp.table.z;
        m.size = size;
        m.spare = 0;
        livePlaces[place] = m;
        liveAsk(place, true);
    }
    return l;
}

// What a surface sends back to a ray, nits.
float3 liveRadiance(LiveSurface s, float distance, bool exactSun, inout LiveRandom random)
{
    if (s.back)
        return 0.0;
    const float3 p = s.position + s.face * (0.002 + 0.0005 * distance);
    LiveLight l = liveLookup(p, s.normal, distance, random);
    if (exactSun)
        l.sun = liveSunReaches(p, s.normal, random.next2());
    return s.color * liveTotal(l, p, s.normal) * lp.history.w + s.emission * meFrame.exposure.y;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csLiveSweep(uint3 id : SV_DispatchThreadID)
{
    const uint place = (lp.counts.z + id.x) & lp.table.x;
    if (liveKeys[place] != 0 && lp.table.z - livePlaces[place].used > lp.table.w)
    {
        livePlaces[place].count = 0.0;
        liveKeys[place] = 0;
    }
}

// The list the last frame wrote becomes the work of this one, and this frame's list starts empty.
[shader("compute")]
[numthreads(1, 1, 1)]
void csLiveArguments(uint3 id : SV_DispatchThreadID)
{
    const uint list = lp.counts.y;
    const uint wanted = min(liveRequests[list ^ 1], lp.counts.w);
    liveArguments[0] = (wanted + 31) / 32;
    liveArguments[1] = 1;
    liveArguments[2] = 1;
    liveArguments[3] = wanted;
    liveRequests[list] = 0;
    liveRequests[2 + list] = 0;
}

[shader("compute")]
[numthreads(32, 1, 1)]
void csLiveUpdate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= liveArguments[3])
        return;
    const uint place = liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + id.x];
    LivePlace m = livePlaces[place];
    if (liveKeys[place] == 0 || !(m.count > 0.0))
        return;
    LiveRandom random = liveRandom(place, lp.table.z * 2 + 1);
    const float3 n = liveUnpackNormal(m.normal);
    const float3 anchor = m.anchor - lp.shift.xyz;
    const float3x3 basis = liveBasis(n);
    const float away = length(anchor - meFrame.cameraPos.xyz);
    // a young place gets more rays: what it says first is what others begin with
    const uint rays = m.count < 8.0 ? 8u : 4u;
    float sun = 0.0;
    float3 light = 0.0;
    for (uint r = 0; r < rays; ++r)
    {
        // somewhere in the cell on the same surface, where the anchor sees it: shadows inside of a cell come out soft
        const float2 offset = (random.next2() - 0.5) * m.size;
        float3 p = anchor + basis[0] * offset.x + basis[1] * offset.y;
        if (!liveClear(anchor, p))
            p = anchor;
        sun += liveSunReaches(p, n, random.next2());
        light += liveLampLight(p, n, uint(lp.cache.w), random);
        const float3 direction = liveCosineDirection(n, random.next2());
        const LiveHit h = liveTrace(p, direction, 0.0, lp.trace.y);
        if (h.t < 0.0)
            light += liveSky(direction) * meFrame.exposure.y;
        else  // (as far from the eye as the place itself, and further with the way: what lights it from afar may be coarse)
            light += liveRadiance(liveSurface(h, p, direction, h.t * 0.5 + m.size), away + h.t, false, random);
    }
    sun /= float(rays);
    light /= float(rays);
    // a rare bright ray must not show as a flash
    const float bright = meLuminance(light), most = 16.0 * meLuminance(m.light) + meFrame.exposure.y;
    if (m.count >= 4.0 && bright > most)
        light *= most / bright;

    // the frames averaged at most: a change of the light shows within that time. Until then newer ones count more than older ones,
    // which did not know the bounces yet
    const float count = min(m.count + (m.count < 4.0 ? 1.0 : 0.25), lp.cache.z);
    livePlaces[place].light = lerp(m.light, light, 1.0 / count);
    livePlaces[place].sun = lerp(m.sun, sun, 1.0 / count);
    livePlaces[place].count = count;
}

// ------------------------------------------------------------------------------ rays from pixels
// The world normal of a full-resolution pixel (as ssgi.slang's ssgiNormal).
float3 livePixelNormal(int2 p, float3 positionView)
{
    const float4 n = normalsMap.Load(int3(p, 0));
    if (n.a > 0.5)
        return normalize(n.xyz * 2.0 - 1.0);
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
    color = colorHistory.SampleLevel(linearSampler, before, mip).rgb * lp.history.x;
    return true;
}

// Where the light comes from, for the 64 pixels of a group together: LIVE_BINS directions around them, each as large as the
// others. A window the sun shines through is a few percent of all directions and most of the light: without this one ray in
// twenty would find it.
static const uint LIVE_BINS = 64;
groupshared float liveBefore[LIVE_BINS];
groupshared uint liveFound[LIVE_BINS];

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

[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveTrace(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    const uint groups = uint(lp.sun.z);
    const int2 middle = min(int2(group.xy * 8 + 4) * int(lp.trace.w), int2(lp.full.xy) - 1);
    float share = lp.sun.y;
    uint from = 0;
    if (share > 0.0)
    {
        const float2 before = meScreenReproject((float2(middle) + 0.5) * lp.full.zw, motionMap.Load(int3(middle, 0)).xy);
        const uint2 tile = uint2(clamp(int2(before * lp.low.xy) / 8, int2(0, 0), (int2(lp.low.xy) + 7) / 8 - 1));
        from = (tile.y * groups + tile.x) * LIVE_BINS;
    }
    liveBefore[index] = share > 0.0 ? liveGuideBefore[from + index] : 0.0;
    liveFound[index] = 0;
    GroupMemoryBarrierWithGroupSync();
    float total = 0.0;
    for (uint k = 0; k < LIVE_BINS; ++k)
        total += liveBefore[k];
    if (!(total > 0.0))
        share = 0.0;
    const float least = total * (0.1 / float(LIVE_BINS));  // (every direction keeps a chance: something may have appeared there)

    const int2 fp = min(int2(id.xy) * int(lp.trace.w), int2(lp.full.xy) - 1);
    LivePixel px;
    if (all(id.xy < uint2(lp.low.xy)))
    {
        if (livePixel(fp, px))
        {
            LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z);
            const float3x3 basis = liveBasis(px.normal);
            const uint rays = uint(lp.trace.x);
            float4 sh = 0.0;
            float2 cocg = 0.0;
            float open = 0.0;  // the share of the sky: what it shows of itself in reflections
            bool moving = false;
            for (uint r = 0; r < rays; ++r)
            {
                // Directions by how much they matter for the light on the surface in harmonics L0 + L1, (1 + 2 cos) / 4 pi (half of
                // them even over the hemisphere, half by the cosine), or by where the light came from. Counted by the chance of
                // both together, so neither can be wrong about the light, only slower to find it.
                float2 u = liveSequence(id.xy, lp.table.z, r);
                float3 direction;
                if (u.x < share)
                {
                    float at = u.x / share * total * 1.1;
                    uint bin = 0;
                    for (; bin < LIVE_BINS - 1 && at >= liveBefore[bin] + least; ++bin)
                        at -= liveBefore[bin] + least;
                    direction = liveInBin(bin, float2(saturate(at / (liveBefore[bin] + least)), u.y));
                }
                else
                {
                    u.x = (u.x - share) / (1.0 - share);
                    const float z = max(u.x < 0.5 ? u.x * 2.0 : sqrt(u.x * 2.0 - 1.0), 1e-3);
                    const float phi = 2.0 * LIVE_PI * u.y, side = sqrt(max(1.0 - z * z, 0.0));
                    direction = normalize(mul(float3(side * cos(phi), side * sin(phi), z), basis));
                }
                const float cosine = dot(direction, px.normal);
                if (cosine <= 0.0)
                    continue;  // (behind the surface: another pixel's light)
                const float matters = (1.0 + 2.0 * cosine) / (4.0 * LIVE_PI);
                float chance = matters * (1.0 - share);
                if (share > 0.0)
                    chance += share * (liveBefore[liveBin(direction)] + least) / (total * 1.1) * (float(LIVE_BINS) / (4.0 * LIVE_PI));
                const LiveHit h = liveTrace(px.origin, direction, 0.0, lp.trace.y);
                float3 light;
                if (h.t < 0.0)
                {
                    light = liveSky(direction);
                    open += matters / chance;
                }
                else
                {
                    const float cone = h.t * 0.25;
                    const LiveSurface s = liveSurface(h, px.origin, direction, cone);
                    if (s.back)
                        light = 0.0;
                    else if (!liveOnScreen(s, cone, light))
                        light = liveRadiance(s, px.depth + h.t, false, random) * meFrame.exposure.x;
                    moving = moving || (s.moves && h.t < lp.trace.z);
                }
                const float bright = meLuminance(light);
                if (bright > lp.history.z)
                    light *= lp.history.z / bright;
                InterlockedAdd(liveFound[liveBin(direction)], uint(min(bright, lp.history.z) * (matters / chance) * 4096.0));
                const float3 ycc = meRgbToYCoCg(light) / (chance * float(rays));
                sh += ycc.x * float4(0.282095, 0.488603 * direction);
                cocg += ycc.yz * 0.282095;
            }
            outA[id.xy] = sh;
            outB[id.xy] = float4(cocg, open / float(rays), moving ? -px.depth : px.depth);  // (as csSsgiTrace: negative = saw a moving object)
        }
        else
        {
            outA[id.xy] = 0;
            outB[id.xy] = float4(0, 0, 1, ME_SCREEN_SKY_DEPTH);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const float found = float(liveFound[index]) / 4096.0;
    liveGuide[(group.y * groups + group.x) * LIVE_BINS + index] = share > 0.0 ? lerp(liveBefore[index], found, 0.1) : found;
}

// ------------------------------------------------------------------------------ reflections
// What screen-space reflections found stays (screenfx.slang: xy = uv in last frame's image, z = footprint, w = confidence). Where they
// are not sure, the light a ray brings: rgb = its color, w = -1 (me_lighting.slang: meReflectionsResolve).
[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveReflect(uint3 id : SV_DispatchThreadID)
{
    uint width, height;
    outA.GetDimensions(width, height);
    if (id.x >= width || id.y >= height)
        return;
    const float4 screen = lp.reflect_.y > 0.5 ? screenReflections.Load(int3(id.xy, 0)) : 0.0;
    const int2 fp = min(int2((float2(id.xy) + 0.5) * lp.reflect_.zw * lp.full.xy), int2(lp.full.xy) - 1);
    LivePixel px;
    if (screen.w > 0.95 || !livePixel(fp, px))
    {
        outA[id.xy] = screen;
        return;
    }
    // the prepass does not know the materials: a short ray to the pixel's own surface asks how smooth it is
    const float distance = length(px.position - meFrame.cameraPos.xyz), slack = 0.02 + 0.01 * distance;
    const LiveHit own = liveTrace(meFrame.cameraPos.xyz, px.view, max(distance - slack, 0.0), distance + slack);
    if (own.t < 0.0 || liveInstances[own.instance].smoothness < lp.reflect_.x)
    {
        outA[id.xy] = screen;
        return;
    }
    LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z ^ 0x55555555u);
    const float3 direction = reflect(px.view, px.normal);
    const LiveHit h = liveTrace(px.origin, direction, 0.0, lp.trace.y * 2.0);
    float3 light;
    if (h.t < 0.0)
        light = meReflection(direction, 0.0);
    else
    {
        const float cone = lp.shift.w * (distance + h.t);
        const LiveSurface s = liveSurface(h, px.origin, direction, cone);
        if (!liveOnScreen(s, cone, light))
            light = liveRadiance(s, distance + h.t, true, random) * meFrame.exposure.x;
    }
    if (screen.w > 0.0)
        light = lerp(light, colorHistory.SampleLevel(linearSampler, screen.xy, 0).rgb * lp.history.x, screen.w);
    outA[id.xy] = float4(min(light, 60000.0), -1.0);
}

// ------------------------------------------------------------------------------ the sun's shadows
[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveSun(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(lp.full.xy)))
        return;
    LivePixel px;
    float lit = 1.0;
    if (livePixel(int2(id.xy), px) && dot(px.normal, meMainLightDirection()) > 0.0)
        lit = liveOpen(px.origin, liveInCone(meMainLightDirection(), lp.sun.x, liveSequence(id.xy, lp.table.z, 0)), lp.trace.y * 4.0);
    outShadow[id.xy] = float4(lit, lit, lit, 1.0);
}
