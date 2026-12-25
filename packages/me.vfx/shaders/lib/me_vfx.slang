// Multi Engine shader library: visual effects (package me.vfx, the VFX Graph). What the
// simulation kernels and the outputs of a compiled effect share with the package's renderer
// extension (packages/me.vfx/render/Vfx.cpp): the particle buffers, the push constants, random
// numbers, noise, shapes and transforms the graph's blocks and operators use.
//
// Where this contract lives: in package me.vfx, next to the C++ side it must match (Vfx.cpp: Push,
// the counters, the buffer bindings). Everything here is particle code, and the three parties that use it
// are the package's own: its kernels (shaders/vfx.slang), the effects the VFX Graph compiles (they include
// me_vfx_sim.slang / me_vfx_output.slang, which include this) and the extension's C++. The dependency only
// runs one way: this library includes the renderer's (me_core, me_lighting, me_fog in packages/
// me.render.universal/shaders/lib), the renderer's library includes nothing of it. What the renderer knows
// of particles is generic: "extension lights" (me_lighting.slang: frame set bindings 18 and 19,
// meFrame.extensionLights), filled here by csLightBin, and the pipeline layout of particle vertex sources,
// which the extension gives it. Compiling: both folders are on slangc's include path (me_add_shaders adds a
// package's shaders/lib; the VFX Graph compiler passes both).
//
// Buffers of one particle system (set 3; the compiled effect's own kernels and outputs):
//   binding 0   counters of the effect instance: kVfxCounters uints per system (see below)
//   binding 1   particles: VFX_STRIDE float4 per particle; float4 0 = position + age,
//               float4 1 = velocity + lifetime, the rest holds the attributes the graph uses
//   binding 2/3 the two lists of living particles (one is read while the other is written)
//   binding 4   dead particles (free slots)
//   binding 5   GPU events this system receives (VFX_EVENT_STRIDE float4 each)
//   binding 6   sort keys (distance, particle) of sorted outputs
//   binding 7-10  GPU events this system sends (the receiving systems' binding 5)
//   binding 11  particle lights of the frame (MELight layout), binding 12: global counters
// set 2: binding 0 = the scene color behind (distortion), binding 1 = the scene depth (soft
// particles; last frame's for depth collisions in the simulation).
#pragma once
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: particles have no light record)
#include "me_core.slang"

// ------------------------------------------------------------------------------ counters
static const uint kVfxCounters = 64;          // per system (vfx::kCountersPerSystem)
static const uint kVfxAlive0 = 0;             // living particles in list 0 / 1
static const uint kVfxAlive1 = 1;
static const uint kVfxDeadCount = 2;          // free slots
static const uint kVfxEventCount = 3;         // GPU events received this frame
static const uint kVfxSpawned = 4;            // particles spawned this frame (statistics)
static const uint kVfxUpdateArgs = 8;         // x, y, z of the Update dispatch
static const uint kVfxEventArgs = 12;         // x, y, z of the Initialize dispatch of GPU events
static const uint kVfxDrawArgs = 16;          // per output: 5 uints (indexed draw: index count, instances, first, offset, first instance)
static const uint kVfxSorted = 56;            // particles in the sorted list (per view)
static const uint kVfxTrailSlot = 5;          // trails: the slot written last (the newest point)
static const uint kVfxTrailSample = 6;        // trails: 1 when Update writes a point this frame
static const uint kVfxAnchor = 57;            // x, y, z (float bits): the effect's anchor in the world

// Where positions count from. A float is exact to millimeters only within kilometers of zero, so an effect
// lives around its own anchor: a point of the world near it (vfxAnchor(); Vfx.cpp picks it, a multiple of
// 1024 m, zero for effects near the origin). "World space" in the buffers, the transform and every function
// below that does not say otherwise is the world counted from the anchor. Two others exist:
//   render space   the world counted from the camera's render origin (meFrame.origin): what is drawn,
//                  meFrame.cameraPos, the shader library of the renderer. vfxToRender()
//   absolute       the world's own coordinates: what a graph's nodes read and write (vfxToAbsolute(),
//                  vfxFromAbsolute(), vfxSimToGraph(), vfxGraphToSim()); rounded far from the origin
// When an effect moves too far from its anchor it gets another one, and Update moves its particles over.

// Trails (Output Particle Strip): VFX_TRAIL points per particle, world space, w = when (effect time).
#ifndef VFX_TRAIL
#define VFX_TRAIL 0
#endif
static const uint VFX_EVENT_STRIDE = 4;       // float4 per GPU event: position + age, velocity + lifetime, color, (size, texIndex, -, -)

// Push constants of every effect pipeline (simulation and drawing; 128 bytes).
struct VfxPush
{
    float4 t0;          // effect transform (local -> world, from the anchor), rows of a 3x4 matrix
    float4 t1;
    float4 t2;
    uint4 counts;       // x = particles to spawn in this batch, y = capacity, z = list (read by Update / drawn), w = system index
    float4 time;        // x = delta time (s, play rate applied), y = effect time (s), z = frames the effect has played, w = spawn index of the batch's first particle
    uint4 seeds;        // x = the instance's seed, y = the batch's seed, z = flags (VFX_BATCH_*), w = output index (draws) / k (sort)
    float4 eventPos;    // Initialize: the event's position (world; w = 1 when the event has one); Update: what moves
                        // every position to the effect's new anchor (0: the anchor stayed)
    float4 eventData;   // the event's velocity (xyz), w = its color as RGBA8 (asfloat)
};
[[vk::push_constant]] ConstantBuffer<VfxPush> vfxPush;

static const uint VFX_BATCH_GPU_EVENTS = 1;   // this Initialize batch spawns from received GPU events
static const uint VFX_BATCH_EVENT = 2;        // spawned by an event sent from game code (eventPos / eventData)

#ifdef VFX_SIMULATION
// The counters and globals are updated with atomics. WGSL needs an atomic element type for that,
// so the simulation reads and writes them through these macros (SPIR-V: plain accesses).
#if ME_BACKEND_WEBGPU
[[vk::binding(0, 3)]] RWStructuredBuffer<Atomic<uint>> vfxCounters;
[[vk::binding(12, 3)]] RWStructuredBuffer<Atomic<uint>> vfxGlobals;  // 0 = lights this frame, 1 = light capacity
#define VFX_COUNTER(i) vfxCounters[i].load()
#define VFX_COUNTER_SET(i, v) vfxCounters[i].store(v)
#define VFX_COUNTER_ADD(i, v) vfxCounters[i].add(v)
#define VFX_GLOBAL(i) vfxGlobals[i].load()
#define VFX_GLOBAL_ADD(i, v) vfxGlobals[i].add(v)
#else
[[vk::binding(0, 3)]] RWStructuredBuffer<uint> vfxCounters;
[[vk::binding(12, 3)]] RWStructuredBuffer<uint> vfxGlobals;  // 0 = lights this frame, 1 = light capacity
#define VFX_COUNTER(i) vfxCounters[i]
#define VFX_COUNTER_SET(i, v) vfxCounters[i] = (v)
uint vfxCounterAdd(uint i, uint v) { uint before; InterlockedAdd(vfxCounters[i], v, before); return before; }
#define VFX_COUNTER_ADD(i, v) vfxCounterAdd(i, v)
#define VFX_GLOBAL(i) vfxGlobals[i]
uint vfxGlobalAdd(uint i, uint v) { uint before; InterlockedAdd(vfxGlobals[i], v, before); return before; }
#define VFX_GLOBAL_ADD(i, v) vfxGlobalAdd(i, v)
#endif
[[vk::binding(1, 3)]] RWStructuredBuffer<float4> vfxParticles;
[[vk::binding(2, 3)]] RWStructuredBuffer<uint> vfxAlive0;
[[vk::binding(3, 3)]] RWStructuredBuffer<uint> vfxAlive1;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> vfxDead;
[[vk::binding(5, 3)]] RWStructuredBuffer<float4> vfxEventsIn;
[[vk::binding(6, 3)]] RWStructuredBuffer<uint2> vfxSort;
[[vk::binding(7, 3)]] RWStructuredBuffer<float4> vfxEventsOut0;
[[vk::binding(8, 3)]] RWStructuredBuffer<float4> vfxEventsOut1;
[[vk::binding(9, 3)]] RWStructuredBuffer<float4> vfxEventsOut2;
[[vk::binding(10, 3)]] RWStructuredBuffer<float4> vfxEventsOut3;
[[vk::binding(11, 3)]] RWStructuredBuffer<float4> vfxLightsOut;   // 6 float4 per light (MELight)
[[vk::binding(14, 3)]] RWStructuredBuffer<float4> vfxTrail;       // VFX_TRAIL points per particle
[[vk::binding(15, 3)]] StructuredBuffer<uint4> vfxMeshInfo;       // Position: Mesh (Vfx::MeshInfo)
#else
[[vk::binding(0, 3)]] StructuredBuffer<uint> vfxCounters;
[[vk::binding(1, 3)]] StructuredBuffer<float4> vfxParticles;
[[vk::binding(2, 3)]] StructuredBuffer<uint> vfxAlive0;
[[vk::binding(3, 3)]] StructuredBuffer<uint> vfxAlive1;
[[vk::binding(6, 3)]] StructuredBuffer<uint2> vfxSort;
[[vk::binding(14, 3)]] StructuredBuffer<float4> vfxTrail;
#endif
[[vk::binding(0, 2)]] Sampler2D vfxSceneColor;
[[vk::binding(1, 2)]] Sampler2D vfxSceneDepth;

uint vfxCounterBase() { return vfxPush.counts.w * kVfxCounters; }
float vfxDeltaTime() { return vfxPush.time.x; }
float vfxTotalTime() { return vfxPush.time.y; }

// ------------------------------------------------------------------------------ world, render space, absolute
float3 vfxAnchor()
{
    uint b = vfxCounterBase() + kVfxAnchor;
#ifdef VFX_SIMULATION
    return float3(asfloat(VFX_COUNTER(b)), asfloat(VFX_COUNTER(b + 1)), asfloat(VFX_COUNTER(b + 2)));
#else
    return float3(asfloat(vfxCounters[b]), asfloat(vfxCounters[b + 1]), asfloat(vfxCounters[b + 2]));
#endif
}
// (both the anchor and the render origin are whole numbers of meters: their difference is exact)
float3 vfxToRender(float3 p) { return p + (vfxAnchor() - meFrame.origin.xyz); }
float3 vfxToAbsolute(float3 p) { return p + vfxAnchor(); }
float3 vfxFromAbsolute(float3 p) { return p - vfxAnchor(); }
float3 vfxCameraPosition() { return meFrame.cameraPos.xyz - (vfxAnchor() - meFrame.origin.xyz); }
// Where noise is read for a point of the world: the noise stays in place when the anchor changes, and
// repeats every 8192 m, so that its coordinates stay exact.
float3 vfxNoisePosition(float3 p)
{
    float3 a = vfxAnchor();
    return p + (a - 8192.0 * round(a / 8192.0));
}

// ------------------------------------------------------------------------------ the effect's transform
float3 vfxLocalToWorld(float3 p) { return float3(dot(vfxPush.t0.xyz, p) + vfxPush.t0.w, dot(vfxPush.t1.xyz, p) + vfxPush.t1.w, dot(vfxPush.t2.xyz, p) + vfxPush.t2.w); }
float3 vfxLocalToWorldDir(float3 d) { return float3(dot(vfxPush.t0.xyz, d), dot(vfxPush.t1.xyz, d), dot(vfxPush.t2.xyz, d)); }
float3x3 vfxLinear() { return float3x3(vfxPush.t0.xyz, vfxPush.t1.xyz, vfxPush.t2.xyz); }
float3x3 vfxInverse3(float3x3 m)
{
    float3 a = m[0], b = m[1], c = m[2];
    float3 r0 = cross(b, c), r1 = cross(c, a), r2 = cross(a, b);
    float det = dot(a, r0);
    float inv = abs(det) > 1e-12 ? 1.0 / det : 0.0;
    return transpose(float3x3(r0, r1, r2)) * inv;
}
float3 vfxWorldToLocal(float3 p) { return mul(vfxInverse3(vfxLinear()), p - float3(vfxPush.t0.w, vfxPush.t1.w, vfxPush.t2.w)); }
float3 vfxWorldToLocalDir(float3 d) { return mul(vfxInverse3(vfxLinear()), d); }
float3 vfxEffectPosition() { return float3(vfxPush.t0.w, vfxPush.t1.w, vfxPush.t2.w); }
float3 vfxEffectScale() { return float3(length(float3(vfxPush.t0.x, vfxPush.t1.x, vfxPush.t2.x)), length(float3(vfxPush.t0.y, vfxPush.t1.y, vfxPush.t2.y)), length(float3(vfxPush.t0.z, vfxPush.t1.z, vfxPush.t2.z))); }

// The simulation's space (VFX_WORLD_SPACE: particles in world space, else in the effect's) and
// the effect's local space, for what blocks compute (shapes are local, gravity is world).
#ifndef VFX_WORLD_SPACE
#define VFX_WORLD_SPACE 0
#endif
float3 vfxSimToWorld(float3 p)
{
#if VFX_WORLD_SPACE
    return p;
#else
    return vfxLocalToWorld(p);
#endif
}
float3 vfxWorldToSim(float3 p)
{
#if VFX_WORLD_SPACE
    return p;
#else
    return vfxWorldToLocal(p);
#endif
}
float3 vfxSimDirToWorld(float3 d)
{
#if VFX_WORLD_SPACE
    return d;
#else
    return vfxLocalToWorldDir(d);
#endif
}
float3 vfxWorldDirToSim(float3 d)
{
#if VFX_WORLD_SPACE
    return d;
#else
    return vfxWorldToLocalDir(d);
#endif
}
float3 vfxLocalToSim(float3 p)
{
#if VFX_WORLD_SPACE
    return vfxLocalToWorld(p);
#else
    return p;
#endif
}
float3 vfxLocalDirToSim(float3 d)
{
#if VFX_WORLD_SPACE
    return vfxLocalToWorldDir(d);
#else
    return d;
#endif
}

// A position attribute as a graph sees it (absolute in a world space system), and back.
float3 vfxSimToGraph(float3 p)
{
#if VFX_WORLD_SPACE
    return vfxToAbsolute(p);
#else
    return p;
#endif
}
float3 vfxGraphToSim(float3 p)
{
#if VFX_WORLD_SPACE
    return vfxFromAbsolute(p);
#else
    return p;
#endif
}

// ------------------------------------------------------------------------------ random numbers
uint vfxHash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}
float vfxHashFloat(uint x) { return float(vfxHash(x) >> 8) * (1.0 / 16777216.0); }
// Deterministic per particle (seed) and per use (salt: the node's id).
float vfxRandom(uint seed, uint salt) { return vfxHashFloat(seed ^ vfxHash(salt * 0x9E3779B9U + 0x632BE5ABU)); }
float2 vfxRandom2(uint seed, uint salt) { return float2(vfxRandom(seed, salt), vfxRandom(seed, salt + 7919U)); }
float3 vfxRandom3(uint seed, uint salt) { return float3(vfxRandom(seed, salt), vfxRandom(seed, salt + 7919U), vfxRandom(seed, salt + 15881U)); }
float4 vfxRandom4(uint seed, uint salt) { return float4(vfxRandom3(seed, salt), vfxRandom(seed, salt + 23663U)); }
// A uniformly distributed direction.
float3 vfxRandomDirection(uint seed, uint salt)
{
    float2 r = vfxRandom2(seed, salt);
    float z = r.x * 2.0 - 1.0;
    float a = r.y * 6.28318530718;
    float s = sqrt(max(1.0 - z * z, 0.0));
    return float3(s * cos(a), s * sin(a), z);
}

// ------------------------------------------------------------------------------ noise (3D)
float3 vfxHash33(float3 p)
{
    uint3 q = uint3(int3(floor(p)) + 32768);
    uint h = vfxHash(q.x ^ vfxHash(q.y ^ vfxHash(q.z)));
    return float3(vfxHashFloat(h), vfxHashFloat(h ^ 0x68E31DA4U), vfxHashFloat(h ^ 0xB5297A4DU)) * 2.0 - 1.0;
}
float vfxValueHash(float3 p)
{
    uint3 q = uint3(int3(floor(p)) + 32768);
    return vfxHashFloat(q.x ^ vfxHash(q.y ^ vfxHash(q.z))) * 2.0 - 1.0;
}
// Value noise in -1..1.
float vfxValueNoise(float3 p)
{
    float3 i = floor(p), f = frac(p);
    float3 u = f * f * (3.0 - 2.0 * f);
    float n000 = vfxValueHash(i), n100 = vfxValueHash(i + float3(1, 0, 0));
    float n010 = vfxValueHash(i + float3(0, 1, 0)), n110 = vfxValueHash(i + float3(1, 1, 0));
    float n001 = vfxValueHash(i + float3(0, 0, 1)), n101 = vfxValueHash(i + float3(1, 0, 1));
    float n011 = vfxValueHash(i + float3(0, 1, 1)), n111 = vfxValueHash(i + float3(1, 1, 1));
    return lerp(lerp(lerp(n000, n100, u.x), lerp(n010, n110, u.x), u.y), lerp(lerp(n001, n101, u.x), lerp(n011, n111, u.x), u.y), u.z);
}
// Gradient (Perlin) noise in about -1..1.
float vfxPerlinNoise(float3 p)
{
    float3 i = floor(p), f = frac(p);
    float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float g000 = dot(vfxHash33(i), f), g100 = dot(vfxHash33(i + float3(1, 0, 0)), f - float3(1, 0, 0));
    float g010 = dot(vfxHash33(i + float3(0, 1, 0)), f - float3(0, 1, 0)), g110 = dot(vfxHash33(i + float3(1, 1, 0)), f - float3(1, 1, 0));
    float g001 = dot(vfxHash33(i + float3(0, 0, 1)), f - float3(0, 0, 1)), g101 = dot(vfxHash33(i + float3(1, 0, 1)), f - float3(1, 0, 1));
    float g011 = dot(vfxHash33(i + float3(0, 1, 1)), f - float3(0, 1, 1)), g111 = dot(vfxHash33(i + float3(1, 1, 1)), f - float3(1, 1, 1));
    return lerp(lerp(lerp(g000, g100, u.x), lerp(g010, g110, u.x), u.y), lerp(lerp(g001, g101, u.x), lerp(g011, g111, u.x), u.y), u.z) * 1.6;
}
// Cellular (Voronoi) noise: distance to the nearest feature point (0..~1).
float vfxCellularNoise(float3 p)
{
    float3 i = floor(p), f = frac(p);
    float best = 8.0;
    for (int z = -1; z <= 1; ++z)
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
            {
                float3 c = float3(x, y, z);
                float3 o = vfxHash33(i + c) * 0.5 + 0.5;
                float3 d = c + o - f;
                best = min(best, dot(d, d));
            }
    return sqrt(best);
}
// Fractal sum. type: 0 value, 1 Perlin, 2 cellular.
float vfxNoise(float3 p, int type)
{
    return type == 0 ? vfxValueNoise(p) : type == 1 ? vfxPerlinNoise(p) : vfxCellularNoise(p) * 2.0 - 1.0;
}
float vfxFractalNoise(float3 p, int type, int octaves, float roughness, float lacunarity)
{
    float sum = 0, amplitude = 1, total = 0;
    for (int o = 0; o < octaves; ++o)
    {
        sum += vfxNoise(p, type) * amplitude;
        total += amplitude;
        amplitude *= roughness;
        p *= lacunarity;
    }
    return sum / max(total, 1e-5);
}
float3 vfxFractalNoise3(float3 p, int type, int octaves, float roughness, float lacunarity)
{
    return float3(vfxFractalNoise(p, type, octaves, roughness, lacunarity),
                  vfxFractalNoise(p + float3(31.416, -47.853, 12.793), type, octaves, roughness, lacunarity),
                  vfxFractalNoise(p + float3(-23.917, 19.237, 57.411), type, octaves, roughness, lacunarity));
}
// Divergence-free noise (curl of three noise fields): swirling flow without sinks (turbulence).
float3 vfxCurlNoise(float3 p, int octaves, float roughness, float lacunarity)
{
    const float e = 0.05;
    float3 dx = float3(e, 0, 0), dy = float3(0, e, 0), dz = float3(0, 0, e);
    float3 px0 = vfxFractalNoise3(p - dx, 1, octaves, roughness, lacunarity), px1 = vfxFractalNoise3(p + dx, 1, octaves, roughness, lacunarity);
    float3 py0 = vfxFractalNoise3(p - dy, 1, octaves, roughness, lacunarity), py1 = vfxFractalNoise3(p + dy, 1, octaves, roughness, lacunarity);
    float3 pz0 = vfxFractalNoise3(p - dz, 1, octaves, roughness, lacunarity), pz1 = vfxFractalNoise3(p + dz, 1, octaves, roughness, lacunarity);
    float x = (py1.z - py0.z) - (pz1.y - pz0.y);
    float y = (pz1.x - pz0.x) - (px1.z - px0.z);
    float z = (px1.y - px0.y) - (py1.x - py0.x);
    return float3(x, y, z) / (2.0 * e);
}

// ------------------------------------------------------------------------------ rotations, shapes
// Euler angles in degrees (x = pitch, y = yaw, z = roll), the engine's order (meRotate).
float3 vfxRotateEuler(float3 v, float3 degrees)
{
    float3 r = radians(degrees);
    return meRotate(v, r.y, r.x, r.z);
}
float3 vfxRotateAxis(float3 v, float3 axis, float degrees)
{
    float a = radians(degrees);
    float3 k = normalize(axis);
    return v * cos(a) + cross(k, v) * sin(a) + k * dot(k, v) * (1.0 - cos(a));
}
// An orthonormal frame around an axis (t, b perpendicular to n).
void vfxBasis(float3 n, out float3 t, out float3 b)
{
    t = abs(n.y) < 0.999 ? normalize(cross(float3(0, 1, 0), n)) : normalize(cross(n, float3(1, 0, 0)));
    b = cross(n, t);
}
float vfxSdSphere(float3 p, float r) { return length(p) - r; }
float vfxSdBox(float3 p, float3 halfSize)
{
    float3 q = abs(p) - halfSize;
    return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0);
}
float vfxSdTorus(float3 p, float major, float minor)
{
    float2 q = float2(length(p.xz) - major, p.y);
    return length(q) - minor;
}
float3 vfxSdBoxNormal(float3 p, float3 halfSize)
{
    const float e = 0.001;
    return normalize(float3(vfxSdBox(p + float3(e, 0, 0), halfSize) - vfxSdBox(p - float3(e, 0, 0), halfSize),
                            vfxSdBox(p + float3(0, e, 0), halfSize) - vfxSdBox(p - float3(0, e, 0), halfSize),
                            vfxSdBox(p + float3(0, 0, e), halfSize) - vfxSdBox(p - float3(0, 0, e), halfSize)) + 1e-9);
}

// ------------------------------------------------------------------------------ colors, curves
float4 vfxUnpackColor(float packed)
{
    uint c = asuint(packed);
    return float4(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u, c >> 24) / 255.0;
}
// Piecewise curves baked by the graph: keys (time, value) sorted by time.
float vfxCurveSegment(float t, float t0, float v0, float t1, float v1, int smooth)
{
    float u = saturate((t - t0) / max(t1 - t0, 1e-6));
    if (smooth != 0)
        u = u * u * (3.0 - 2.0 * u);
    return lerp(v0, v1, u);
}
// A piece with a slope at each end (m0, m1: value per unit of time).
float vfxCurveCubic(float t, float t0, float v0, float m0, float t1, float v1, float m1)
{
    float dt = max(t1 - t0, 1e-6);
    float u = saturate((t - t0) / dt);
    float w = 1.0 - u;
    return w * w * (1.0 + 2.0 * u) * v0 + u * u * (3.0 - 2.0 * u) * v1 + u * w * dt * (w * m0 - u * m1);
}
// A time outside t0..t1 taken into it: again and again, or back and forth.
float vfxCurveLoop(float t, float t0, float t1) { return t0 + frac((t - t0) / (t1 - t0)) * (t1 - t0); }
float vfxCurvePingPong(float t, float t0, float t1) { return t0 + (1.0 - abs(frac((t - t0) / (t1 - t0) * 0.5) * 2.0 - 1.0)) * (t1 - t0); }

// ------------------------------------------------------------------------------ scene depth
// Linear view depth of a raw depth value (current projection).
float vfxLinearDepth(float raw) { return meLinearEyeDepth(raw); }
#ifdef VFX_SIMULATION
// Last frame's depth around a world position (depth collisions): its screen uv and how far in
// front of (> 0) or behind (< 0) the surface the point is, in meters. False off screen.
bool vfxSceneDepthAt(float3 positionWS, out float2 uv, out float distance)
{
    float4 clip = mul(mePrevViewProjMatrix(), float4(vfxToRender(positionWS), 1));
    uv = 0;
    distance = 1e9;
    if (clip.w <= 1e-4)
        return false;
    float3 ndc = clip.xyz / clip.w;
    uv = ndc.xy * 0.5 + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0))
        return false;
    float sceneRaw = vfxSceneDepth.SampleLevel(uv, 0).r;
    if (meDepthIsFar(sceneRaw))
        return false;
    distance = vfxLinearDepth(sceneRaw) - vfxLinearDepth(ndc.z);
    return true;
}
// The surface's normal there (from neighbouring depths).
float3 vfxSceneNormalAt(float2 uv)
{
    float2 texel = meFrame.screen.zw;
    float d = vfxSceneDepth.SampleLevel(uv, 0).r;
    float dx = vfxSceneDepth.SampleLevel(uv + float2(texel.x, 0), 0).r;
    float dy = vfxSceneDepth.SampleLevel(uv + float2(0, texel.y), 0).r;
    float3 p = meWorldPositionFromDepth(uv, d);
    float3 px = meWorldPositionFromDepth(uv + float2(texel.x, 0), dx);
    float3 py = meWorldPositionFromDepth(uv + float2(0, texel.y), dy);
    float3 n = normalize(cross(py - p, px - p) + 1e-9);
    return dot(n, meFrame.cameraPos.xyz - p) < 0 ? -n : n;
}

// ------------------------------------------------------------------------------ outputs of the simulation
// A particle light (Output Particle Light): physical units (lumens), drawn by every lit
// material through the clusters (me_lighting.slang). No shadows.
void vfxEmitLight(float3 positionWS, float3 color, float lumens, float range)
{
    uint index = VFX_GLOBAL_ADD(0, 1u);
    if (index >= VFX_GLOBAL(1))
        return;
    const float toShader = 1.0 / (4.0 * ME_PI * ME_PI);  // lumens -> candela / pi (like point lights, before pre-exposure)
    uint b = index * 6;
    vfxLightsOut[b + 0] = float4(vfxToRender(positionWS), max(range, 0.01));
    vfxLightsOut[b + 1] = float4(max(color, 0.0) * max(lumens, 0.0) * toShader, 0);  // type 0: point
    vfxLightsOut[b + 2] = float4(0, 0, -1, -1);
    vfxLightsOut[b + 3] = 0;
    vfxLightsOut[b + 4] = float4(1, 0, 0, 0);
    vfxLightsOut[b + 5] = float4(0, 1, 0, 0);  // w = 0: no shadow
}
#endif

// ------------------------------------------------------------------------------ meshes
// Position: Mesh. vfxMeshInfo (this frame, written by the renderer): 0..2 the mesh's model ->
// world rows (float bits), 3.x triangles, 4 = device addresses of the vertices (MeshVertex,
// 40 bytes: position, normal, ...) and of the indices (uint32). The Compat tier has no device
// addresses: the buffers are bound (set 3, bindings 16 / 17) and 4.x / 4.z say where the mesh
// starts in them (in floats / in indices).
#if defined(VFX_SIMULATION) && defined(VFX_MESH_SAMPLING) && VFX_MESH_SAMPLING
#if ME_TIER_COMPAT
[[vk::binding(16, 3)]] StructuredBuffer<float> vfxMeshVertices;
[[vk::binding(17, 3)]] StructuredBuffer<uint> vfxMeshIndices;
#endif
float3 vfxSampleMesh(uint seed, uint salt, out float3 normalWS)
{
    normalWS = float3(0, 1, 0);
    uint triangles = vfxMeshInfo[3].x;
    if (triangles == 0)
        return vfxEffectPosition();
    uint4 a = vfxMeshInfo[4];
    uint t = min(uint(vfxRandom(seed, salt) * float(triangles)), triangles - 1);
#if ME_TIER_COMPAT
#define vertices(i) vfxMeshVertices[i]
    uint i0 = vfxMeshIndices[a.z + t * 3] * 10 + a.x, i1 = vfxMeshIndices[a.z + t * 3 + 1] * 10 + a.x, i2 = vfxMeshIndices[a.z + t * 3 + 2] * 10 + a.x;
#else
    float* vertexData = (float*)((uint64_t(a.y) << 32) | uint64_t(a.x));
    uint* indices = (uint*)((uint64_t(a.w) << 32) | uint64_t(a.z));
#define vertices(i) vertexData[i]
    uint i0 = indices[t * 3] * 10, i1 = indices[t * 3 + 1] * 10, i2 = indices[t * 3 + 2] * 10;
#endif
    // a uniform point in the triangle
    float r1 = sqrt(vfxRandom(seed, salt + 1u)), r2 = vfxRandom(seed, salt + 2u);
    float3 w = float3(1.0 - r1, r1 * (1.0 - r2), r1 * r2);
    float3 p = float3(vertices(i0), vertices(i0 + 1), vertices(i0 + 2)) * w.x + float3(vertices(i1), vertices(i1 + 1), vertices(i1 + 2)) * w.y +
               float3(vertices(i2), vertices(i2 + 1), vertices(i2 + 2)) * w.z;
    float3 n = float3(vertices(i0 + 3), vertices(i0 + 4), vertices(i0 + 5)) * w.x + float3(vertices(i1 + 3), vertices(i1 + 4), vertices(i1 + 5)) * w.y +
               float3(vertices(i2 + 3), vertices(i2 + 4), vertices(i2 + 5)) * w.z;
#undef vertices
    float4 r0 = asfloat(vfxMeshInfo[0]), rr1 = asfloat(vfxMeshInfo[1]), rr2 = asfloat(vfxMeshInfo[2]);
    float3 world = float3(dot(r0.xyz, p) + r0.w, dot(rr1.xyz, p) + rr1.w, dot(rr2.xyz, p) + rr2.w);
    float3 nw = float3(dot(r0.xyz, n), dot(rr1.xyz, n), dot(rr2.xyz, n));
    normalWS = dot(nw, nw) > 1e-12 ? normalize(nw) : float3(0, 1, 0);
    return world;
}
#endif
