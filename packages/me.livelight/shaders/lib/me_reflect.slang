// Reflections of what is not on the screen, for live light and the surface cache: their light comes from the same places.
#pragma once
// ------------------------------------------------------------------------------ reflections
// What screen-space reflections found stays (screenfx.slang: xy = uv in last frame's image, z = footprint, w = confidence). Where they
// are not sure, the light a ray brings: rgb = its color, w = -1 (me_lighting.slang: meReflectionsResolve).
void liveReflect(uint3 id)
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
            light = liveRadiance(s, distance + h.t, 0.0, true, random) * meFrame.exposure.x;
    }
    if (screen.w > 0.0)
        light = lerp(light, colorHistory.SampleLevel(linearSampler, screen.xy, 0).rgb * lp.history.x, screen.w);
    outA[id.xy] = float4(min(light, 60000.0), -1.0);
}
