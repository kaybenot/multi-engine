// The memory of light of screen-space global illumination (src/ScreenSpaceGI.cpp: recordMemory; lib/me_lightmemory.slang says what
// it is and how it is read; docs/design/ssgi.md, section 26).
//
//   csSsgiMemorySee     every voxel in the picture looks at itself: is there a surface in it, or is it empty? Which light does the
//                       surface give off? A fourth of the voxels a frame. What is not in the picture stays as it was
//   csSsgiMemoryForget  clears the probes at places the grid has just reached
//   csSsgiMemoryGather  an eighth of the probes a frame: 64 rays each, always the same ones, through the voxels. (Rays that change
//                       from time to time would make the light restless; what they miss is the same every time)
//
// Set 0 is the frame set, set 1 the screen pass layout: 0 parameters, 1 = depth pyramid, 2 = last frame's color history, 3 = what the
// trace asks about surfaces (SsgiSurface), 4 = the voxels (gather), 9 a linear sampler, 11 = the grid written.
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_screen.slang"
#include "me_ssgisurface.slang"
#include "me_lightmemory.slang"

struct SsgiMemoryParams
{
    float4 uvToView;  // meScreenViewRay of the (jittered) projection the depth was drawn with
    float4 full;      // xy = render resolution, zw = 1 / it
    float4 history;   // x = nits of 1 in the color history (0: none), y = its mips, z = pixels per meter at 1 m, w = the sky's multiplier
    float4 eye;       // xyz = where the depth around the camera was taken (render space), w = its first shadow tile + 1 (0: none)
    float4 eyePlanes; // x, y = near and far plane of its six sides
    MELightMemory memory;
};
[[vk::binding(0, 1)]] ConstantBuffer<SsgiMemoryParams> mp;
[[vk::binding(1, 1)]] Texture2D<float4> pyramid;
[[vk::binding(2, 1)]] Texture2D<float4> history;
[[vk::binding(3, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> surfaces;
[[vk::binding(4, 1)]] Texture3D<float4> voxels;
[[vk::binding(9, 1)]] SamplerState linearSampler;
[[vk::binding(11, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> grid;

static const float SUNLIT_ALBEDO = 0.65;  // of what only the sun has seen so far
static const float UNSEEN_ALBEDO = 0.65;  // of what nobody has seen the light of
static const float GUESSED = 0.03;  // how well the light of such a cell counts as known (less than after one look of the camera)
static const float EMPTIES = 1.0 / 48.0;  // how much less filled a cell is taken to be each time it is seen through
static const float BRIGHTEST = 60000.0;  // (nits: what a half float holds)

uint hashOf(int3 cell)
{
    uint3 v = uint3(cell) * uint3(73856093u, 19349663u, 83492791u);
    uint h = v.x ^ v.y ^ v.z;
    h ^= h >> 16;
    h *= 0x45d9f3bu;
    return h ^ (h >> 16);
}

// ------------------------------------------------------------------------------ what the sun shows
// The shadow map is a picture too, taken from the sun: it knows the walls and floors in the sun wherever they are, behind the camera
// and around the corner as well. meters: how much farther from the sun than p (render space) the first thing on the sun's ray to
// p is (below 0: before p). lit: the light the surface there gives back. False: the map does not reach p.
bool sunSees(float3 p, float width, out float meters, out float3 surface, out float3 normal)
{
    meters = 0.0;
    surface = p;
    normal = meMainLightDirection();
    const uint count = uint(meFrame.shadowMain.x);
    const float texels = meFrame.shadowFade.w;
    for (uint c = 0; c < count; ++c)
    {
        const float4x4 to = meCascadeMatrix(c);
        const float3 ndc = mul(to, float4(p, 1.0)).xyz;
        const float2 at = (ndc.xy * 0.5 + 0.5) * texels;
        // (the surface around the place, about as wide as a cell)
        const int wide = clamp(int(0.3 * width / max(meFrame.cascadeTexel[c], 1e-5)), 1, 8);
        if (any(at < float(wide + 1)) || any(at > texels - float(wide + 2)) || ndc.z > 1.0 || (ndc.z < 0.0 && c + 1 < count))
            continue;
        const float perMeter = length(to[2].xyz), sideways = 2.0 / (texels * max(length(to[0].xyz), 1e-6));
        const int2 texel = int2(at);
        const float d = meShadowCascades.Load(int4(texel, int(c), 0));
        meters = (d - ndc.z) / perMeter;
        surface = p - meMainLightDirection() * meters;
        if (d >= 1.0)
            meters = 1e6;
        const float left = meShadowCascades.Load(int4(texel - int2(wide, 0), int(c), 0)), right = meShadowCascades.Load(int4(texel + int2(wide, 0), int(c), 0));
        const float up = meShadowCascades.Load(int4(texel - int2(0, wide), int(c), 0)), down = meShadowCascades.Load(int4(texel + int2(0, wide), int(c), 0));
        // the flatter side of each (an edge is not a slope)
        const float across = abs(right - d) < abs(d - left) ? right - d : d - left, along = abs(down - d) < abs(d - up) ? down - d : d - up;
        const float step = 1.0 / (perMeter * sideways * float(wide));
        const float3 x = normalize(to[0].xyz), y = normalize(to[1].xyz);
        normal = normalize(meMainLightDirection() + (x * across + y * along) * step);
        return true;
    }
    return false;
}

// ------------------------------------------------------------------------------ what stands around the camera
// The walls behind the camera, as depth alone (SceneRenderer::planShadows): the way to p (render space) is free for `meters` more than the
// distance of p (below 0: something stands before it). False: nothing is known there.
float eyeDepth(int2 texel, int2 first, int2 last)
{
    const float d = meShadowAtlas.Load(int3(clamp(texel, first, last), 0));
    const float n = mp.eyePlanes.x, f = mp.eyePlanes.y;
    return d >= 1.0 ? 1e6 : n * f / (f - d * (f - n));
}
bool eyeSees(float3 p, float width, out float meters, out float3 surface, out float3 normal)
{
    const float3 way = p - mp.eye.xyz;
    const float distance = length(way);
    meters = 0.0;
    surface = p;
    normal = way / -max(distance, 1e-4);
    const float3 a = abs(way);
    const float deep = max(a.x, max(a.y, a.z));
    if (mp.eye.w < 0.5 || deep < mp.eyePlanes.x || deep > 0.95 * mp.eyePlanes.y)
        return false;
    const uint face = deep == a.x ? (way.x > 0.0 ? 0u : 1u) : deep == a.y ? (way.y > 0.0 ? 2u : 3u) : (way.z > 0.0 ? 4u : 5u);
    const MEShadowView side = meShadowViews[uint(mp.eye.w - 0.5) + face];
    const float4x4 to = meColumns(side.viewProj[0], side.viewProj[1], side.viewProj[2], side.viewProj[3]);
    const float4 clip = mul(to, float4(p, 1.0));
    const float2 uv = clip.xy / clip.w * 0.5 + 0.5;
    const float atlas = meFrame.shadowAtlas.y, texels = side.rect.z * atlas;
    const int2 first = int2(side.rect.xy * atlas + 0.5), last = first + int(texels + 0.5) - 1;
    const int2 texel = first + int2(uv * texels);
    const float d = eyeDepth(texel, first, last);
    meters = d >= 1e6 ? 1e6 : distance * (d / clip.w - 1.0);
    if (d >= 1e6)
        return true;
    // the surface: its place and its slope (the flatter side of each: an edge is not a slope)
    const float3 forward = to[3].xyz, x = to[0].xyz / dot(to[0].xyz, to[0].xyz), y = to[1].xyz / dot(to[1].xyz, to[1].xyz);
    const int wide = clamp(int(0.3 * width * texels * 0.5 / clip.w), 1, 8);
    const float2 ndc = (float2(texel - first) + 0.5) / texels * 2.0 - 1.0;
    const float apart = 2.0 * float(wide) / texels;
    const float3 middle = (forward + x * ndc.x + y * ndc.y) * d;
    surface = mp.eye.xyz + middle;
    const float dl = eyeDepth(texel - int2(wide, 0), first, last), dr = eyeDepth(texel + int2(wide, 0), first, last);
    const float du = eyeDepth(texel - int2(0, wide), first, last), dd = eyeDepth(texel + int2(0, wide), first, last);
    const bool right = abs(dr - d) < abs(dl - d), down = abs(dd - d) < abs(du - d);
    const float sx = right ? 1.0 : -1.0, sy = down ? 1.0 : -1.0;
    const float3 across = ((forward + x * (ndc.x + sx * apart) + y * ndc.y) * (right ? dr : dl) - middle) * sx;
    const float3 along = ((forward + x * ndc.x + y * (ndc.y + sy * apart)) * (down ? dd : du) - middle) * sy;
    const float3 n = cross(across, along);
    if (dot(n, n) > 1e-12)
        normal = normalize(n);
    if (dot(normal, middle) > 0.0)
        normal = -normal;
    return true;
}

// ------------------------------------------------------------------------------ what the picture shows
[shader("compute")]
[numthreads(4, 4, 4)]
void csSsgiMemorySee(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID)
{
    const int level = int(id.z) / ME_MEMORY_VOXELS;
    const int3 corner = mp.memory.corner[level].xyz;
    // the cell this texel holds now, and whether it held another one last frame
    const int3 texel = int3(int2(id.xy), int(id.z) & (ME_MEMORY_VOXELS - 1));
    const int3 cell = corner + ((texel - corner) & (ME_MEMORY_VOXELS - 1));
    const int3 before = mp.memory.before[level].xyz;
    const int3 lightTexel = int3(id), normalTexel = int3(id) + int3(0, 0, ME_MEMORY_VOXELS * ME_MEMORY_LEVELS);
    const bool fresh = mp.memory.size.z > 0.5 || any(cell < before) || any(cell >= before + ME_MEMORY_VOXELS);
    if (fresh)
    {
        grid[lightTexel] = 0;
        grid[normalTexel] = 0;
    }
    const uint frame = uint(mp.memory.size.y);
    if (((group.x + 2u * group.y + 3u * group.z + (group.x ^ group.y)) & 3u) != (frame & 3u) && !fresh)
        return;
    float4 light = 0, about = 0;
    if (!fresh)
    {
        light = grid[lightTexel];
        about = grid[normalTexel];
        about.z *= pow(1.0 - mp.memory.size.w, 4.0);
    }
    const float size = mp.memory.size.x * float(1 << level);
    const float4x4 view = meViewMatrix(), invView = meInvViewMatrix();
    const float3 middle = mul(view, float4((float3(cell) + 0.5) * size - mp.memory.shift.xyz, 1.0)).xyz;
    bool changed = mp.memory.size.w > 0.0;
    if (middle.z < size)
    {
        const uint random = hashOf(cell);
        for (uint i = 0; i < 2u; ++i)
        {
            // a place in the cell, another one every time (Roberts' R3), and what the picture shows there
            const float3 at = frac(float3(0.8191725134, 0.6710436067, 0.5497004779) * float(((frame >> 2) * 2u + i + (random & 1023u)) & 4095u));
            const float3 p = mul(view, float4((float3(cell) + at) * size - mp.memory.shift.xyz, 1.0)).xyz;
            if (p.z > -0.05)
                continue;
            const float2 uv = meScreenViewToUv(p, mp.uvToView);
            if (any(uv <= 0.0) || any(uv >= 1.0))
                continue;
            const int2 pixel = int2(uv * mp.full.xy) & ~1;  // (what `surfaces` knows about)
            const float depth = pyramid.Load(int3(pixel, 0)).r;
            const float count = min(about.w, 31.0);
            if (meScreenIsSky(depth) || -p.z < depth - 1.75 * size)
            {
                // (slowly: along a surface seen at a flat angle most of the picture's rays pass a cell it fills)
                light.w = about.w <= 0.0 ? 0.0 : light.w * (1.0 - EMPTIES);
                about.w = count + 1.0;
                changed = true;
                continue;
            }
            const float2 pixelUv = (float2(pixel) + 0.5) * mp.full.zw;
            const float3 seen = mul(invView, float4(meScreenViewPosition(pixelUv, depth, mp.uvToView), 1.0)).xyz + mp.memory.shift.xyz;
            const SsgiSurface surface = ssgiUnpackSurface(surfaces.Load(int3(pixel >> 1, 0)));
            if (surface.moving || any(int3(floor(seen / size)) != cell))
                continue;
            changed = true;
            light.w = 1.0;
            about.w = count + 1.0;
            if (mp.history.x <= 0.0 || surface.valid < 0.5)
                continue;
            const float mip = clamp(log2(size * mp.history.z / depth) - 1.0, 0.0, mp.history.y - 1.0);
            const float3 color = min(max(history.SampleLevel(linearSampler, pixelUv + surface.moved, mip).rgb, 0.0) * mp.history.x, BRIGHTEST);
            if (!all(isfinite(color)))
                continue;
            const float3 normal = dot(surface.normal, surface.normal) > 0.5 ? normalize(mul(invView, float4(surface.normal, 0.0)).xyz)
                                                                             : normalize(mul(invView, float4(-p, 0.0)).xyz);
            const float3 had = meOctDecode(about.xy);
            // (seen from its other side: what was known is not of this side)
            const float known = about.z <= GUESSED || dot(had, normal) < -0.2 ? 0.0 : about.z;
            const float rate = 1.0 / (known * 15.0 + 1.0);
            light.rgb = lerp(light.rgb, color, rate);
            about.xy = meOctEncode(known <= 0.0 ? normal : normalize(lerp(had, normal, rate) + normal * 1e-3));
            about.z = min(known + 1.0 / 15.0, 1.0);
        }
    }
    const float3 sun = meMainLightColor() * meFrame.exposure.y;
    if (any(sun > 0.0) && meFrame.shadowMain.x > 0.5)
    {
        const uint random = hashOf(cell);
        for (uint i = 0; i < 2u; ++i)
        {
            const float3 at = frac(float3(0.8191725134, 0.6710436067, 0.5497004779) * float(((frame >> 2) * 2u + i + (random & 1023u)) & 4095u) + 0.37);
            float meters;
            float3 surface, normal;
            if (!sunSees((float3(cell) + at) * size - mp.memory.shift.xyz, size, meters, surface, normal))
                continue;
            const float count = min(about.w, 31.0);
            if (meters > 1.75 * size)
            {
                light.w = about.w <= 0.0 ? 0.0 : light.w * (1.0 - EMPTIES);
                about.w = count + 1.0;
                changed = true;
            }
            else if (all(int3(floor((surface + mp.memory.shift.xyz) / size)) == cell))
            {
                light.w = 1.0;
                about.w = count + 1.0;
                changed = true;
                if (about.z <= GUESSED)  // (what the camera saw there is the better answer)
                {
                    light.rgb = lerp(light.rgb, sun * (SUNLIT_ALBEDO * saturate(dot(normal, meMainLightDirection()))), about.z <= 0.0 ? 1.0 : 0.2);
                    about.xy = meOctEncode(normal);
                    about.z = GUESSED;
                }
            }
        }
    }
    {   // what stands there and is not in the picture: a wall that keeps light out, its own light is not known
        const uint random = hashOf(cell);
        for (uint i = 0; i < 2u; ++i)
        {
            const float3 at = frac(float3(0.8191725134, 0.6710436067, 0.5497004779) * float(((frame >> 2) * 2u + i + (random & 1023u)) & 4095u) + 0.71);
            float meters;
            float3 surface, normal;
            if (!eyeSees((float3(cell) + at) * size - mp.memory.shift.xyz, size, meters, surface, normal))
                continue;
            const float count = min(about.w, 31.0);
            if (meters > 1.75 * size)
            {
                light.w = about.w <= 0.0 ? 0.0 : light.w * (1.0 - EMPTIES);
                about.w = count + 1.0;
                changed = true;
            }
            else if (all(int3(floor((surface + mp.memory.shift.xyz) / size)) == cell))
            {
                light.w = 1.0;
                about.w = count + 1.0;
                changed = true;
                if (about.z <= 0.0)
                    about.xy = meOctEncode(normal);
            }
        }
    }
    if (changed)
    {
        grid[lightTexel] = light;
        grid[normalTexel] = about;
    }
}

// ------------------------------------------------------------------------------ what arrives at the probes
struct Ray
{
    float3 light;  // YCoCg, nits, as far as known
    float known;
    float sky;     // how much of the known part is the sky
    float inside;  // how far it began behind a surface
};
groupshared Ray gRays[64];

Ray follow(float3 from, float3 direction, int first)
{
    Ray o;
    o.light = 0;
    o.known = o.sky = o.inside = 0.0;
    float through = 1.0, sure = 1.0, t = 0.0;
    const float3 inverse = 1.0 / select(abs(direction) < 1e-5, 1e-5, direction);
    const int3 way = int3(select(inverse > 0.0, 1, -1));
    [loop] for (int level = first; level < ME_MEMORY_LEVELS && through * sure > 0.01; ++level)
    {
        const float size = mp.memory.size.x * float(1 << level);
        const int3 corner = mp.memory.corner[level].xyz;
        int3 cell = int3(floor((from + direction * (t + 1e-3)) / size));
        float3 next = ((float3(cell) + select(way > 0, 1.0, 0.0)) * size - from) * inverse;
        const float3 step = abs(inverse) * size;
        [loop] for (int i = 0; i < 3 * ME_MEMORY_VOXELS; ++i)
        {
            if (any(cell < corner) || any(cell >= corner + ME_MEMORY_VOXELS))
                break;
            const float4 light = voxels.Load(int4(meMemoryVoxelTexel(cell, level, 0), 0));
            const float4 about = voxels.Load(int4(meMemoryVoxelTexel(cell, level, 1), 0));
            if (about.w <= 0.0)
            {
                sure *= pow(0.8, size);  // (never seen: most likely air, but it may be a wall)
                if (sure < 0.01)
                    break;
            }
            else if (light.w > 0.02)
            {
                const float filled = through * light.w;
                const float facing = saturate(-4.0 * dot(meOctDecode(about.xy), direction));  // its back: not what was seen
                const float w = filled * sure * facing * saturate(about.z * 32.0);
                o.light += w * meRgbToYCoCg(light.rgb);
                o.known += w;
                if (about.z <= 0.0 && facing > 0.0)
                {
                    // Nobody has seen its light: what it gives back of the light that arrives in front of it. (The probes grow into it, bounce
                    // by bounce.)
                    const float3 normal = meOctDecode(about.xy);
                    const int3 probe = int3(floor((float3(cell) + 0.5 + normal * 2.0) / float(ME_MEMORY_RATIO)));
                    const int3 at = meMemoryProbeTexel(probe, level, 0), part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
                    const float4 around = grid[at + part];
                    const float4 lobe = float4(0.282095, (2.0 / 3.0) * 0.488603 * normal);
                    const float known = saturate(dot(grid[at + 2 * part], lobe)) * saturate(around.w * 2.0);
                    const float4 first = grid[at];
                    const float arrives = max(dot(first, lobe), 0.0);
                    const float back = filled * sure * facing * saturate(around.w * 2.0) * UNSEEN_ALBEDO;
                    o.light += back * float3(arrives, around.xy * (arrives / max(first.x, 1e-6)));
                    o.known += filled * sure * facing * known;
                }
                if (t < 2.0 * size)
                    o.inside += filled * (t <= 0.0 ? 1.0 : 1.0 - facing);  // (in a cell with a surface: it may be on either side of it)
                through -= filled;
                if (through < 0.02)
                    break;
            }
            t = min(next.x, min(next.y, next.z));
            const bool3 along = next == t;
            cell += select(along, way, int3(0, 0, 0));
            next += select(along, step, float3(0, 0, 0));
        }
    }
    // out of the grid: the sky. (What is left of a ray that was given up is little, but the sky is so much brighter than a room.)
    const float open = saturate(through * sure * sure * 1.05 - 0.05);
    const float3 sky = (meSkyLighting() ? meSkyRadiance(direction) * meFrame.sky.w : meAmbient(direction)) * (meFrame.exposure.y * mp.history.w);
    o.light += open * meRgbToYCoCg(sky);
    o.known += open;
    o.sky = open;
    return o;
}

// Probes the grid has just reached: nothing is known there yet.
[shader("compute")]
[numthreads(4, 4, 4)]
void csSsgiMemoryForget(uint3 id : SV_DispatchThreadID)
{
    const int side = ME_MEMORY_PROBES, level = int(id.z) / side;
    const int3 corner = mp.memory.corner[level].xyz >> 2, before = mp.memory.before[level].xyz >> 2;
    const int3 cell = corner + ((int3(int2(id.xy), int(id.z) & (side - 1)) - corner) & (side - 1));
    if (mp.memory.size.z > 0.5 || any(cell < before) || any(cell >= before + side))
        for (int part = 0; part < 3; ++part)
            grid[meMemoryProbeTexel(cell, level, part)] = 0;
    else if (mp.memory.shift.w > 1.5 && mp.memory.size.w > 0.0)
    {
        // rays: as much as the sun or the sky changed, as few turns are left of what was averaged (me_livememory.slang)
        const int3 at = meMemoryProbeTexel(cell, level, 2);
        const float turns = grid[at].x;
        grid[at] = float4(lerp(turns, min(turns, 1.0 / 0.282095), mp.memory.size.w), 0.0, 0.0, 0.0);
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csSsgiMemoryGather(uint3 group : SV_GroupID, uint thread : SV_GroupThreadID)
{
    const uint index = group.x * 8u + (uint(mp.memory.size.y) & 7u);
    const int side = ME_MEMORY_PROBES;
    const int3 place = int3(int(index) % side, (int(index) / side) % side, (int(index) / (side * side)) % side);
    const int level = int(index) / (side * side * side);
    const int3 corner = mp.memory.corner[level].xyz >> 2;
    const int3 cell = corner + ((place - corner) & (side - 1));
    const float size = mp.memory.size.x * float(ME_MEMORY_RATIO << level);
    // evenly over the sphere, turned for every probe
    const uint random = hashOf(cell + level * 977);
    const float z = 1.0 - (float(thread) + 0.5) / 32.0;
    const float around = 2.399963 * float(thread) + float(random & 0xFFFFu) * (6.2831853 / 65536.0), r = sqrt(max(1.0 - z * z, 0.0));
    float3 direction = float3(cos(around) * r, z, sin(around) * r);
    gRays[thread] = follow((float3(cell) + 0.5) * size, direction, level);
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0u)
        return;
    float4 light = 0, known = 0;
    float2 chroma = 0;
    float sky = 0.0, inside = 0.0;
    for (uint i = 0; i < 64u; ++i)
    {
        const float zi = 1.0 - (float(i) + 0.5) / 32.0;
        const float a = 2.399963 * float(i) + float(random & 0xFFFFu) * (6.2831853 / 65536.0), ri = sqrt(max(1.0 - zi * zi, 0.0));
        const float4 basis = float4(0.282095, 0.488603 * float3(cos(a) * ri, zi, sin(a) * ri)) * (4.0 * 3.14159265 / 64.0);
        light += gRays[i].light.x * basis;
        chroma += gRays[i].light.yz * basis.x;
        known += gRays[i].known * basis;
        sky += gRays[i].sky / 64.0;
        inside += gRays[i].inside / 64.0;
    }
    const int3 at = meMemoryProbeTexel(cell, level, 0);
    const int3 part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
    const float good = clamp(1.0 - 3.0 * inside, 0.001, 1.0);
    float4 about = float4(chroma, sky, good);
    const float4 had = grid[at + part];
    if (had.w > 0.0)
    {
        light = lerp(grid[at], light, 0.3);
        known = lerp(grid[at + 2 * part], known, 0.3);
        about = lerp(had, about, 0.3);
    }
    grid[at] = clamp(light, -BRIGHTEST, BRIGHTEST);
    grid[at + part] = clamp(about, -BRIGHTEST, BRIGHTEST);
    grid[at + 2 * part] = known;
}
