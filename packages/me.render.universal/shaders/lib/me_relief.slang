// Multi Engine shader library: relief from a height map (parallax occlusion mapping with silhouettes), the Shader Graph node
// "Parallax Occlusion Mapping" (docs/design/parallax-relief.md). Graphs with the node are compiled with ME_RELIEF 1.
//
// The mesh is the outside of the relief: a height of 1 lies on it, 0 is `depth` meters below. A pixel follows the view into
// that layer until it meets the height map; what it finds is drawn with the UV of that place. Where the ray comes out of the
// layer again without meeting anything (over the edge of a curved surface, or past the edge of the UVs) the pixel shows no
// surface: it is cut like an alpha-clipped one, and that is the silhouette. The depth buffer keeps the depth of the mesh.
//
// The surface bends away below the ray by its curvature, which is read from how the normal turns from pixel to pixel.
//
// Quality (MEFrame::relief, QualityLevel::reliefSteps, reliefSilhouettes, reliefShadows) comes from the renderer. Fragment stages
// only, outside of branches that differ between pixels (derivatives).
#pragma once
#include "me_core.slang"
#include "me_shadows.slang"

#if !ME_BACKEND_WEBGPU
// Silhouettes: off in the renderer's flat form of a shader (kSilhouettesConstant in SceneRendererInternal.h), which then has no
// discard for them: the graphics card can reject hidden pixels before they are shaded, and shadow maps need no fragment stage.
[[vk::constant_id(70)]] const bool meUsesSilhouettes = true;
#else
static const bool meUsesSilhouettes = true;
#endif

static const float ME_RELIEF_REACH = 32.0;   // how far a ray goes in the layer at most, in depths: flatter ones see its end
static const float ME_RELIEF_SHADOW_REACH = 12.0;

// What the node found for this pixel, for the entry points (me_graph_main.slang) and decals.
static float3 meReliefOffset = float3(0, 0, 0);  // render space: from the mesh to the place that is seen
static bool meReliefCut = false;                 // past the silhouette: nothing is seen here
static float meReliefSun = 1.0;                  // the main light that reaches it past the relief itself
// What the entry point needs, set before sgSurface().
static bool meReliefOutline = false;             // only whether the pixel is cut (shadow maps, the depth prepass)
static bool meReliefSunWanted = false;

// Along a ray in the layer: how deep it is below the mesh's surface after `way` meters.
float meReliefDepth(float way, float slope, float bend) { return way * (slope - 0.5 * bend * way); }

float meReliefHeight(Sampler2D map, float4 channel, float2 uv, float lod) { return saturate(dot(map.SampleLevel(uv, lod), channel)); }

// The rest of the way to a side of the rectangle (min xy, max zw), going from `at` by `step` per meter.
float meReliefWayToEdge(float2 at, float2 step, float4 edges)
{
    float2 side = select(step > 0.0, edges.zw, edges.xy);
    float2 way = select(abs(step) > 1e-7, (side - at) / select(abs(step) > 1e-7, step, float2(1, 1)), float2(1e6, 1e6));
    return max(min(way.x, way.y), 0.0);
}

// Where the view meets the relief: the UV to read the other textures at.
// map, texel: the height map and its texel size (1 / width, 1 / height, width, height). channel: which of its channels the
// height is. depth: how deep it goes (m). silhouettes: cut the surface where the view leaves the relief. cutEdges: also at the
// sides of `edges`, a rectangle in the mesh's own UVs. shadows: how dark the relief's own shadow from the main light is (0..1).
// height: of the place found (0..1). uvDx, uvDy: the slopes to read textures with there (the UV jumps from pixel to pixel).
float2 meReliefMapping(MEGraphInput IN, Sampler2D map, float4 texel, float4 channel, float2 uv, float depth, bool silhouettes, bool cutEdges, float4 edges,
                       float shadows, out float height, out float2 uvDx, out float2 uvDy)
{
    const float3 n = IN.normalWS, v = IN.viewDirWS;
    const float3 dp1 = ddx(IN.positionWS), dp2 = ddy(IN.positionWS);
    const float3 dn1 = ddx(n), dn2 = ddy(n);
    const float2 dm1 = ddx(IN.uv0.xy), dm2 = ddy(IN.uv0.xy);
    uvDx = ddx(uv);
    uvDy = ddy(uv);
    height = 1.0;

    // A step w along the surface is a = dot(w, across) pixels to the right and b = dot(w, down) down
    const float3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    const float det = dot(dp1, dp2perp);
    const float inverse = abs(det) > 1e-20 ? 1.0 / det : 0.0;
    const float3 across = dp2perp * inverse, down = dp1perp * inverse;

    // Relief smaller than a pixel cannot be seen: it fades out before (and costs nothing beyond)
    const float pixel = max(min(length(dp1), length(dp2)), 1e-7);  // (m)
    const float maxSteps = meFrame.relief.x;
    const float deep = max(depth, 0.0) * saturate(depth / pixel * 0.5 - 0.5);
    if (maxSteps < 1.0 || deep <= 0.0 || inverse == 0.0)
        return uv;

    const bool outlines = meUsesSilhouettes && silhouettes && meFrame.relief.y > 0.5;
    const float slope = max(dot(n, v), 1e-3);
    const float3 along = n * dot(n, v) - v;  // the part of the ray that goes along the surface, per meter of the ray
    const float2 pixels = float2(dot(along, across), dot(along, down));
    const float2 step = uvDx * pixels.x + uvDy * pixels.y;  // UV per meter of the ray
    // (a flat ray through a flat mesh meets the layer's end; a bent surface curves away below it)
    const float bend = outlines ? dot(along, dn1 * pixels.x + dn2 * pixels.y) : 0.0;

    // How far it goes: to the end of the layer, or out of it again
    const float reach = ME_RELIEF_REACH * deep;
    const float room = slope * slope - 2.0 * bend * deep;
    float way = room >= 0.0 ? 2.0 * deep / (slope + sqrt(max(room, 0.0))) : 2.0 * slope / bend;
    bool leaves = room < 0.0;
    if (way > reach)
    {
        way = reach;
        leaves = false;
    }
    if (outlines && cutEdges)
    {
        const float edge = meReliefWayToEdge(IN.uv0.xy, dm1 * pixels.x + dm2 * pixels.y, edges);
        if (edge < way)
        {
            way = edge;
            leaves = true;
        }
    }
    if (meReliefOutline && !leaves)
        return uv;  // whatever it meets, it meets something

    // As many steps as the way has texels, at the sharpness the pixel sees; where that is too many, a softer picture of the heights
    const float2 size = texel.zw;
    const float2 texelsX = uvDx * size, texelsY = uvDy * size;
    float lod = max(0.5 * log2(max(min(dot(texelsX, texelsX), dot(texelsY, texelsY)), 1e-12)), 0.0);
    const float texels = length(step * size) * way;
    const float wanted = texels * exp2(-lod);
    const float limit = max(meReliefOutline && meIsShadowPass() ? maxSteps * 0.5 : maxSteps, 2.0);
    const float count = clamp(ceil(wanted), min(4.0, limit), limit);
    lod += 0.5 * log2(max(wanted / count, 1.0));

    const float inverseDeep = 1.0 / deep, stride = way / count;
    float before = 0.0, now = 0.0;                                       // meters of the ray
    float gapBefore = 1.0 - meReliefHeight(map, channel, uv, lod);       // from the ray down to the heights, of the depth
    float gap = gapBefore;
    bool met = gapBefore <= 0.0;
    for (int i = 1; i <= int(count) && !met; ++i)
    {
        before = now;
        gapBefore = gap;
        now = stride * float(i);
        gap = 1.0 - meReliefHeight(map, channel, uv + step * now, lod) - meReliefDepth(now, slope, bend) * inverseDeep;
        met = gap <= 0.0;
    }
    if (!met && leaves)
    {
        meReliefCut = true;
        return uv + step * now;
    }
    if (meReliefOutline)
        return uv + step * now;
    if (met && now > 0.0)
    {
        // between the last place above and the first below: where the line between them crosses, twice
        for (int k = 0; k < 2; ++k)
        {
            const float middle = lerp(before, now, saturate(gapBefore / max(gapBefore - gap, 1e-6)));
            const float at = 1.0 - meReliefHeight(map, channel, uv + step * middle, lod) - meReliefDepth(middle, slope, bend) * inverseDeep;
            if (at > 0.0)
            {
                before = middle;
                gapBefore = at;
            }
            else
            {
                now = middle;
                gap = at;
            }
        }
        now = lerp(before, now, saturate(gapBefore / max(gapBefore - gap, 1e-6)));
    }
    const float2 found = uv + step * now;
    const float below = saturate(meReliefDepth(now, slope, bend) * inverseDeep);
    height = 1.0 - below;
    meReliefOffset = v * -now;

    // The relief's own shadow: from the place found towards the main light, out of the layer. The surface bends away below this ray
    // too, so the light still reaches the tops of the bumps a little past the line where the mesh turns away from it.
    if (meReliefSunWanted && meFrame.relief.z > 0.5 && shadows > 0.0 && below > 0.0)
    {
        const float3 l = meMainLightDirection();
        const float3 there = normalize(n + (dn1 * pixels.x + dn2 * pixels.y) * now);  // the mesh's normal at the place found
        const float rise = dot(there, l);
        const float3 lightAlong = l - n * dot(n, l);
        const float2 lightPixels = float2(dot(lightAlong, across), dot(lightAlong, down));
        const float lightBend = dot(lightAlong, dn1 * lightPixels.x + dn2 * lightPixels.y);
        const float low = below * deep;                             // (m)
        const float bent = rise * rise + 2.0 * lightBend * low;     // below 0: a hollow surface the light does not come out of
        const float leaving = rise + sqrt(max(bent, 0.0));
        if (rise <= 0.0 && (lightBend <= 1e-6 || rise * rise > 2.0 * lightBend * (deep - low)))
        {
            meReliefSun = 1.0 - saturate(shadows);  // it would have to come from below the deepest place
        }
        else
        {
            const float2 lightStep = uvDx * lightPixels.x + uvDy * lightPixels.y;
            const float shadowReach = ME_RELIEF_SHADOW_REACH * deep;
            const float lightWay = bent >= 0.0 && leaving > 1e-6 ? min(2.0 * low / leaving, shadowReach) : shadowReach;
            const float lightTexels = length(lightStep * size) * lightWay * exp2(-lod);
            const float lightLimit = max(maxSteps * 0.5, 2.0);
            const float lightCount = clamp(ceil(lightTexels), 2.0, lightLimit);
            const float lightLod = lod + 0.5 * log2(max(lightTexels / lightCount, 1.0));
            // the penumbra widens with the way to what is in between, and is never narrower than what the map can show
            const float narrow = max(pixel, lightWay / lightCount * max(rise + 0.5 * lightBend * lightWay, 0.0)) * inverseDeep;
            float covered = 0.0;
            for (int i = 1; i < int(lightCount) + 1; ++i)
            {
                const float at = lightWay * (float(i) - 0.5) / lightCount;
                const float ray = below - meReliefDepth(at, rise, -lightBend) * inverseDeep;
                const float over = ray - (1.0 - meReliefHeight(map, channel, found + lightStep * at, lightLod));  // how far the heights stand above it
                covered = max(covered, over / (narrow + 0.08 * at * inverseDeep));
            }
            meReliefSun = 1.0 - saturate(covered) * saturate(shadows);
        }
    }
    return found;
}
