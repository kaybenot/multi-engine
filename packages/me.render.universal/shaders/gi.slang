// Global illumination from probes (src/GlobalIllumination.cpp, docs/design/shadows-gi.md §4):
//   csClearLevel       empties one clipmap level of the scene's voxels
//   csVoxelize         the triangles of one mesh's instances into a level (albedo + occupancy):
//                      every triangle marks the voxels its plane passes through
//   csHeightfield      terrains: the voxels under a height map are solid
//   csDistanceX/Y/Z    the exact distance to the nearest occupied voxel (up to 4 voxels), separable
//   csProbeState       every probe: moved out of geometry when it is inside, or switched off
//   csTrace            rays from the probes of this frame's list through the distance field:
//                      light at the hit (sun with shadows, the probes' light: more bounces over
//                      time), the sky on a miss
//   csBlendIrradiance  the rays into each probe's octahedral tiles, blended with the history
//   csBlendVisibility
// The passes use the scene's frame set (set 0: sun, shadow maps, sky, the probes of last frame)
// and a set of their own (set 1).
#include "me_lighting.slang"

static const uint kVox = 64;          // voxels per level side
static const uint kMaxLevels = 4;
static const float kMaxDistance = 4;  // voxels: the distance field saturates here

struct GiParams
{
    float4 level[4];       // xyz = the level's first voxel (integer world voxel coordinates), w = voxel size (m)
    float4 cascade[4];     // xyz = the probe grid's first cell (integer world cells), w = spacing (m)
    float4 rotation[3];    // rows of this frame's random rotation of the ray directions
    float4 counts;         // x = levels, y = rays per probe, z = probes in the list, w = 1: shadow rays in the distance field beyond the cascades
    float4 blend;          // x = hysteresis, y = pre-exposure, z = 1 / pre-exposure, w = max ray distance (m)
    float4 dispatch0;      // per dispatch: x = level, y = triangles, z = instances, w = first index
    float4 dispatch1;      // x = albedo multiplier of the mesh, yzw = terrain: albedo (linear)
    float4 dispatch2;      // terrain: xy = world xz of the height map's corner, z = its size (m), w = its resolution
    float4 dispatch3;      // terrain: x = height offset (m, world y of height 0)
    float4 origin;         // xyz = the render origin (world = render space + origin)
};

[[vk::binding(0, 1)]] ConstantBuffer<GiParams> gi;
[[vk::binding(1, 1)]] [[vk::image_format("rgba8")]] ME_WRITE_TEXTURE(Texture3D)<float4> outVoxels;
[[vk::binding(2, 1)]] [[vk::image_format("r32f")]] ME_WRITE_TEXTURE(Texture3D)<float> outDistance;
[[vk::binding(3, 1)]] Texture3D<float4> voxels;       // albedo, a = occupied
[[vk::binding(4, 1)]] Texture3D<float> distanceIn;    // distance in voxels (or a pass's squared distances)
[[vk::binding(5, 1)]] RWStructuredBuffer<float4> rays;  // per ray: radiance (without pre-exposure), hit distance (m)
[[vk::binding(6, 1)]] StructuredBuffer<uint> traceList;  // per probe of this frame: index | 0x80000000 when fresh
struct GiInstance  // SceneInstance (64 bytes)
{
    float4 positionYaw;
    float4 scalePitch;
    float4 tint;
    float4 rollHighlight;
};
[[vk::binding(7, 1)]] StructuredBuffer<GiInstance> instances;
[[vk::binding(8, 1)]] StructuredBuffer<uint> meshVertices;  // MeshVertex: 9 words
[[vk::binding(9, 1)]] StructuredBuffer<uint> meshIndices;
[[vk::binding(10, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2DArray)<float4> outIrradiance;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2DArray)<float4> outVisibility;
[[vk::binding(12, 1)]] Texture2DArray<float4> irradianceHistory;
[[vk::binding(13, 1)]] Texture2DArray<float4> visibilityHistory;
[[vk::binding(14, 1)]] RWStructuredBuffer<float4> probes;
[[vk::binding(15, 1)]] Texture2D<float> heightfield;

// ------------------------------------------------------------------------------ addressing
// A level's voxel at logical position l (0..63 from its first voxel) lives at the physical texel
// (first + l) mod 64 of its slice: moving the level by whole voxels moves no data.
int3 giWrap(int3 v) { return ((v % int(kVox)) + int(kVox)) % int(kVox); }
int3 giTexel(uint level, int3 worldVoxel) { return giWrap(worldVoxel) + int3(0, 0, int(level * kVox)); }
bool giInside(uint level, float3 worldPos, float margin)
{
    float3 l = worldPos / gi.level[level].w - gi.level[level].xyz;
    return all(l >= margin) && all(l < float(kVox) - margin);
}
float giDistance(uint level, float3 worldPos)
{
    int3 v = int3(floor(worldPos / gi.level[level].w));
    return distanceIn.Load(int4(giTexel(level, v), 0));
}

// ------------------------------------------------------------------------------ voxelization
[shader("compute")]
[numthreads(4, 4, 4)]
void csClearLevel(uint3 id : SV_DispatchThreadID)
{
    uint level = uint(gi.dispatch0.x);
    int3 t = int3(id) + int3(0, 0, int(level * kVox));
    outVoxels.Store(t, float4(0, 0, 0, 0));
}

float3 giVertex(uint index, out float4 color)
{
    uint base = index * 9;
    float3 p = float3(asfloat(meshVertices[base]), asfloat(meshVertices[base + 1]), asfloat(meshVertices[base + 2]));
    uint c = meshVertices[base + 6];
    color = float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, (c >> 24) & 255) / 255.0;
    return p;
}

// Every voxel whose center lies within half a voxel diagonal of a triangle's plane (and inside its
// edges widened as much) is marked with the triangle's color. A group of 64 threads takes 64
// triangles of one instance and shares the work of all of them: a floor's two triangles cover
// thousands of voxels, a leaf's one or two, and one thread per triangle would leave the big ones to
// a single thread for thousands of steps.
groupshared float3 sA[64], sB[64], sC[64], sN[64], sE0[64], sE1[64], sE2[64], sAlbedo[64];
groupshared int3 sLo[64], sSize[64];
groupshared uint sPrefix[65];

[shader("compute")]
[numthreads(64, 1, 1)]
void csVoxelize(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    uint lane = thread.x;
    uint triangle = group.x * 64 + lane, instance = group.y;
    uint level = uint(gi.dispatch0.x);
    float vs = gi.level[level].w;
    float3 lv = gi.level[level].xyz;
    uint count = 0;
    if (triangle < uint(gi.dispatch0.y) && instance < uint(gi.dispatch0.z))
    {
        uint first = uint(gi.dispatch0.w) + triangle * 3;
        GiInstance g = instances[instance];
        MEInstance inst;
        inst.position = g.positionYaw.xyz;
        inst.yaw = g.positionYaw.w;
        inst.scale = g.scalePitch.xyz;
        inst.pitch = g.scalePitch.w;
        inst.tint = g.tint;
        inst.roll = g.rollHighlight.x;
        inst.highlight = 0;
        float4 c0, c1, c2;
        float3 o = gi.origin.xyz;
        float3 a = (meObjectToWorld(inst, giVertex(meshIndices[first], c0)) + o) / vs - lv;
        float3 b = (meObjectToWorld(inst, giVertex(meshIndices[first + 1], c1)) + o) / vs - lv;
        float3 c = (meObjectToWorld(inst, giVertex(meshIndices[first + 2], c2)) + o) / vs - lv;
        int3 lo = max(int3(floor(min(a, min(b, c)) - 0.5)), int3(0, 0, 0));
        int3 hi = min(int3(ceil(max(a, max(b, c)) + 0.5)), int3(kVox - 1, kVox - 1, kVox - 1));
        float3 n = cross(b - a, c - a);
        float area = length(n);
        if (all(lo <= hi) && area > 1e-8)
        {
            n /= area;
            sA[lane] = a;
            sB[lane] = b;
            sC[lane] = c;
            sN[lane] = n;
            sE0[lane] = normalize(cross(n, b - a));
            sE1[lane] = normalize(cross(n, c - b));
            sE2[lane] = normalize(cross(n, a - c));
            sAlbedo[lane] = meSRGBToLinear((c0.rgb + c1.rgb + c2.rgb) / 3.0) * meSRGBToLinear(inst.tint.rgb) * gi.dispatch1.x;
            sLo[lane] = lo;
            int3 size = hi - lo + 1;
            sSize[lane] = size;
            count = min(uint(size.x * size.y * size.z), 65536u);
        }
    }
    sPrefix[lane + 1] = count;
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        sPrefix[0] = 0;
        for (uint i = 1; i <= 64; ++i)
            sPrefix[i] += sPrefix[i - 1];
    }
    GroupMemoryBarrierWithGroupSync();
    uint total = sPrefix[64];
    const float reach = 0.87;  // half a voxel's diagonal
    int3 lvi = int3(lv);
    for (uint w = lane; w < total; w += 64)
    {
        // the triangle this work item belongs to (binary search in the prefix sums)
        uint k = 0;
        for (uint stepSize = 32; stepSize > 0; stepSize >>= 1)
            if (sPrefix[k + stepSize] <= w)
                k += stepSize;
        uint i = w - sPrefix[k];
        int3 size = sSize[k];
        int3 v = sLo[k] + int3(int(i % uint(size.x)), int((i / uint(size.x)) % uint(size.y)), int(i / uint(size.x * size.y)));
        float3 p = float3(v) + 0.5;
        float3 a = sA[k];
        float3 n = sN[k];
        if (abs(dot(p - a, n)) > reach)
            continue;
        if (dot(p - a, sE0[k]) < -reach || dot(p - sB[k], sE1[k]) < -reach || dot(p - sC[k], sE2[k]) < -reach)
            continue;
        outVoxels.Store(giTexel(level, lvi + v), float4(sAlbedo[k], 1.0));
    }
}

// Terrains: a column of voxels is solid below the height map (one thread per column).
[shader("compute")]
[numthreads(8, 8, 1)]
void csHeightfield(uint3 id : SV_DispatchThreadID)
{
    uint level = uint(gi.dispatch0.x);
    float vs = gi.level[level].w;
    float3 lv = gi.level[level].xyz;
    float2 world = (lv.xz + float2(id.xy) + 0.5) * vs;
    float2 uv = (world - gi.dispatch2.xy) / gi.dispatch2.z;
    if (any(uv < 0.0) || any(uv > 1.0))
        return;
    uint res = uint(gi.dispatch2.w);
    int2 texel = int2(min(uint2(uv * float(res - 1) + 0.5), uint2(res - 1, res - 1)));
    float h = heightfield.Load(int3(texel, 0)) + gi.dispatch3.x;
    int top = int(floor(h / vs - lv.y));
    top = min(top, int(kVox) - 1);
    for (int y = 0; y <= top; ++y)
        outVoxels.Store(giTexel(level, int3(lv) + int3(int(id.x), y, int(id.y))), float4(gi.dispatch1.yzw, 1.0));
}

// Exact Euclidean distance (in voxels, up to kMaxDistance) to the nearest occupied voxel, in three
// separable passes (x, then y, then z: squared distances), within the level (no wrapping across it).
float giSquared(uint level, int3 logical, uint axis)
{
    int3 lv = int3(gi.level[level].xyz);
    if (axis == 0)
        return voxels.Load(int4(giTexel(level, lv + logical), 0)).a > 0.5 ? 0.0 : 1e6;
    return distanceIn.Load(int4(giWrap(lv + logical), 0));  // the previous pass (one level, 64^3)
}

void giDistancePass(uint3 id, uint axis)
{
    uint level = uint(gi.dispatch0.x);
    int3 l = int3(id);
    int3 step = axis == 0 ? int3(1, 0, 0) : axis == 1 ? int3(0, 1, 0) : int3(0, 0, 1);
    float best = 1e6;
    const int R = int(kMaxDistance);
    for (int k = -R; k <= R; ++k)
    {
        int3 q = l + step * k;
        if (any(q < 0) || any(q >= int(kVox)))
            continue;
        best = min(best, giSquared(level, q, axis) + float(k * k));
    }
    int3 lv = int3(gi.level[level].xyz);
    if (axis == 2)
        outDistance.Store(giTexel(level, lv + l), min(sqrt(best), kMaxDistance));
    else
        outDistance.Store(giWrap(lv + l), best);
}

[shader("compute")]
[numthreads(4, 4, 4)]
void csDistanceX(uint3 id : SV_DispatchThreadID) { giDistancePass(id, 0); }
[shader("compute")]
[numthreads(4, 4, 4)]
void csDistanceY(uint3 id : SV_DispatchThreadID) { giDistancePass(id, 1); }
[shader("compute")]
[numthreads(4, 4, 4)]
void csDistanceZ(uint3 id : SV_DispatchThreadID) { giDistancePass(id, 2); }

// ------------------------------------------------------------------------------ probes
uint3 giProbePhysical(uint index, out uint cascade)
{
    uint perCascade = ME_GI_GRID_X * ME_GI_GRID_Y * ME_GI_GRID_Z;
    cascade = index / perCascade;
    uint i = index % perCascade;
    return uint3(i % ME_GI_GRID_X, (i / ME_GI_GRID_X) % ME_GI_GRID_Y, i / (ME_GI_GRID_X * ME_GI_GRID_Y));
}
// The world cell of a physical probe slot (the grid's first cell + its distance from it, wrapped).
int3 giProbeCell(uint cascade, uint3 physical)
{
    int3 dims = int3(ME_GI_GRID_X, ME_GI_GRID_Y, ME_GI_GRID_Z);
    int3 first = int3(gi.cascade[cascade].xyz);
    int3 local = ((int3(physical) - first) % dims + dims) % dims;
    return first + local;
}

// The level a world point is traced in: the finest from `start` that holds it (kVox: none).
uint giLevelOf(float3 worldPos, uint start)
{
    uint levels = uint(gi.counts.x);
    for (uint l = start; l < levels; ++l)
        if (giInside(l, worldPos, 1.0))
            return l;
    return kVox;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csProbeState(uint3 id : SV_DispatchThreadID)
{
    uint perCascade = ME_GI_GRID_X * ME_GI_GRID_Y * ME_GI_GRID_Z;
    uint cascades = uint(meFrame.gi0.z);
    if (id.x >= perCascade * cascades)
        return;
    uint cascade;
    uint3 phys = giProbePhysical(id.x, cascade);
    float spacing = gi.cascade[cascade].w;
    float3 grid = float3(giProbeCell(cascade, phys)) * spacing;
    uint level = giLevelOf(grid, min(cascade, uint(gi.counts.x) - 1));
    float4 state = float4(0, 0, 0, 1);
    if (level != kVox)
    {
        float vs = gi.level[level].w;
        if (giDistance(level, grid) < 0.75)
        {
            // inside or touching geometry: the free spot (at least a voxel from anything) nearest to the grid point
            state.w = 0;
            float best = 0.75;
            for (uint i = 0; i < 26; ++i)
            {
                int3 d = int3(i % 3, (i / 3) % 3, i / 9) - 1;
                if (all(d == 0))
                    d = int3(1, 1, 1);  // (index 13 is the center: use the last corner twice)
                for (float r = 0.15; r <= 0.45; r += 0.15)
                {
                    float3 offset = normalize(float3(d)) * (r * spacing);
                    float dist = giDistance(level, grid + offset);
                    if (dist > best)
                    {
                        best = dist;
                        state = float4(offset, 1);
                        break;
                    }
                }
            }
        }
    }
    probes[id.x] = state;
}

// Ray i of n: a spherical Fibonacci point, turned by this frame's rotation.
float3 giRayDirection(uint i, uint n)
{
    float phi = 2.0 * ME_PI * frac(float(i) * 0.6180339887);
    float cosTheta = 1.0 - (2.0 * float(i) + 1.0) / float(n);
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    float3 d = float3(cos(phi) * sinTheta, cosTheta, sin(phi) * sinTheta);
    return float3(dot(gi.rotation[0].xyz, d), dot(gi.rotation[1].xyz, d), dot(gi.rotation[2].xyz, d));
}

// The normal of the surface near a free point (the distance field's gradient).
float3 giNormal(uint level, float3 worldPos, float3 fallback)
{
    float vs = gi.level[level].w;
    float3 g = float3(giDistance(level, worldPos + float3(vs, 0, 0)) - giDistance(level, worldPos - float3(vs, 0, 0)),
                      giDistance(level, worldPos + float3(0, vs, 0)) - giDistance(level, worldPos - float3(0, vs, 0)),
                      giDistance(level, worldPos + float3(0, 0, vs)) - giDistance(level, worldPos - float3(0, 0, vs)));
    float len = length(g);
    return len > 1e-4 ? g / len : fallback;
}

// March through the distance field from `from` along `dir`; true on a hit (t: distance, last free point).
bool giMarch(float3 from, float3 dir, uint startLevel, float maxT, uint maxSteps, out float t, out float3 freePoint, out uint hitLevel)
{
    t = 0;
    freePoint = from;
    hitLevel = startLevel;
    uint level = startLevel;
    for (uint s = 0; s < maxSteps && t < maxT; ++s)
    {
        float3 p = from + dir * t;
        level = giLevelOf(p, level);
        if (level == kVox)
            return false;
        float d = giDistance(level, p);
        if (d < 0.5)
        {
            hitLevel = level;
            return true;
        }
        freePoint = p;
        t += max(d - 0.75, 0.5) * gi.level[level].w;
    }
    return false;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csTrace(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
    uint rayCount = uint(gi.counts.y);
    uint ray = thread.x;
    if (ray >= rayCount || group.x >= uint(gi.counts.z))
        return;
    uint entry = traceList[group.x];
    uint index = entry & 0x7FFFFFFF;
    uint cascade;
    uint3 phys = giProbePhysical(index, cascade);
    float spacing = gi.cascade[cascade].w;
    float4 state = meGiProbes[index];  // (the frame set's copy: binding the buffer writable here too would alias it on WebGPU)
    float3 origin = float3(giProbeCell(cascade, phys)) * spacing + state.xyz;
    float3 dir = giRayDirection(ray, rayCount);
    float t;
    float3 freePoint;
    uint hitLevel;
    float3 radiance;
    float hitDistance = gi.blend.w;
    if (state.w > 0.5 && giMarch(origin, dir, min(cascade, uint(gi.counts.x) - 1), gi.blend.w, 96, t, freePoint, hitLevel))
    {
        hitDistance = t;
        float3 hit = origin + dir * t;
        float3 n = giNormal(hitLevel, freePoint, -dir);
        float4 voxel = voxels.Load(int4(giTexel(hitLevel, int3(floor(hit / gi.level[hitLevel].w))), 0));
        float3 albedo = voxel.a > 0.5 ? voxel.rgb : float3(0.5, 0.5, 0.5);
        float3 renderPos = hit - meFrame.origin.xyz;
        // the sun: cascaded shadow maps where they reach, else a shadow ray through the distance field
        float3 l = meMainLightDirection();
        float nl = saturate(dot(n, l));
        float3 direct = 0;
        if (nl > 0)
        {
            float shadow;
            float viewDepth = -meWorldToView(renderPos).z;
            if (uint(meFrame.shadowMain.x) > 0 && viewDepth < meFrame.shadowFade.x && viewDepth > 0)
                shadow = meMainLightShadow(renderPos + n * 0.5 * gi.level[hitLevel].w, n);
            else if (gi.counts.w > 0.5)
            {
                float st;
                float3 sf;
                uint sl;
                shadow = giMarch(freePoint + n * gi.level[hitLevel].w, l, hitLevel, gi.blend.w, 24, st, sf, sl) ? 0.0 : 1.0;
            }
            else
                shadow = 1.0;
            direct = meMainLightColor() * nl * shadow * meCloudShadow(renderPos);
        }
        // more bounces over time: the probes' light at the hit (last update), un-exposed -> exposed
        float3 bounce = 0;
        for (uint c = 0; c < uint(meFrame.gi0.z); ++c)
        {
            float w;
            float3 irr = meGiSampleCascade(c, hit, n, -dir, w);
            if (w > 0)
            {
                bounce = irr * gi.blend.y;
                break;
            }
        }
        radiance = albedo * (direct + bounce);
    }
    else if (state.w > 0.5)
    {
        // the sky (or the AmbientLight's gradient) seen along the ray
        if (meSkyLighting())
            radiance = meSkyCube.SampleLevel(meSkySampler, dir, meFrame.sky.z * 0.7).rgb * meFrame.sky.w;
        else
            radiance = meAmbient(dir);
    }
    else
        radiance = 0;
    rays[group.x * 64 + ray] = float4(radiance * gi.blend.z, hitDistance);
}

// The source texel of a tile texel: interior texels are themselves, border texels copy the interior
// texel they touch across the octahedron's fold (seamless bilinear filtering).
uint2 giBorderSource(uint2 x, uint tile)
{
    uint last = tile - 1;
    bool left = x.x == 0, right = x.x == last, top = x.y == 0, bottom = x.y == last;
    if ((left || right) && (top || bottom))
        return uint2(left ? last - 1 : 1, top ? last - 1 : 1);
    if (top || bottom)
        return uint2(last - x.x, top ? 1 : last - 1);
    if (left || right)
        return uint2(left ? 1 : last - 1, last - x.y);
    return x;
}

void giBlend(uint3 group, uint3 thread, uint tile, bool visibility)
{
    if (group.x >= uint(gi.counts.z) || any(thread.xy >= tile))
        return;
    uint entry = traceList[group.x];
    uint index = entry & 0x7FFFFFFF;
    bool fresh = (entry & 0x80000000) != 0;
    uint cascade;
    uint3 phys = giProbePhysical(index, cascade);
    uint2 source = giBorderSource(thread.xy, tile);
    float3 dir = meOctDecode((float2(source) - 1.0 + 0.5) / float(tile - 2));
    uint rayCount = uint(gi.counts.y);
    float4 sum = 0;
    float total = 0;
    float maxDistance = gi.cascade[cascade].w * 1.5;  // a probe's visibility only matters up to its neighbors
    // visibility: a narrow lobe around each texel's direction; the fewer the rays, the wider (16 rays
    // leave most texels of a narrow lobe without one, which would read as "sees far": light leaks)
    float power = rayCount >= 64 ? 20.0 : rayCount >= 32 ? 10.0 : 4.0;
    float bestCos = -2.0, bestDistance = maxDistance;
    for (uint r = 0; r < rayCount; ++r)
    {
        float4 ray = rays[group.x * 64 + r];
        float c = dot(dir, giRayDirection(r, rayCount));
        if (visibility)
        {
            float w = pow(saturate(c), power);
            if (c > bestCos)
            {
                bestCos = c;
                bestDistance = min(ray.w, maxDistance);
            }
            float d = min(ray.w, maxDistance);
            sum += float4(d, d * d, 0, 0) * w;
            total += w;
        }
        else
        {
            float w = saturate(c);
            sum += float4(ray.rgb, 0) * w;
            total += w;
        }
    }
    float4 value = total > 1e-5 ? sum / total : (visibility ? float4(bestDistance, bestDistance * bestDistance, 0, 0) : float4(0, 0, 0, 0));
    int3 texel = int3(int2(phys.x + phys.y * ME_GI_GRID_X, phys.z) * int(tile) + int2(thread.xy), int(cascade));
    float4 old = visibility ? visibilityHistory.Load(int4(texel, 0)) : irradianceHistory.Load(int4(texel, 0));
    // a probe that entered the grid averages its first updates evenly (1/2, 2/3, 3/4 of the history), then
    // settles to the hysteresis: its first, noisy update does not linger. (No faster reaction to big changes:
    // with 32-64 rays a single update of a dim probe often differs by half from the last one, so that only
    // amplified the noise; a changed sun is followed within about two seconds anyway.)
    float updates = fresh ? 0.0 : saturate(old.a) * 4.0;
    float alpha = fresh ? 0.0 : min(gi.blend.x, updates / (updates + 1.0));
    value = lerp(value, old, alpha);
    // alpha: how far the probe has settled (0.25 per update since it entered the grid): materials fade
    // a new probe in over four updates instead of trusting its first noisy one
    value.a = fresh ? 0.25 : min(old.a + 0.25, 1.0);
    if (visibility)
        outVisibility.Store(texel, value);
    else
        outIrradiance.Store(texel, value);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csBlendIrradiance(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) { giBlend(group, thread, ME_GI_IRRADIANCE_TILE, false); }

[shader("compute")]
[numthreads(10, 10, 1)]
void csBlendVisibility(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) { giBlend(group, thread, ME_GI_VISIBILITY_TILE, true); }
