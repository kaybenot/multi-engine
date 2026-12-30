// Screen-space effects (src/ScreenEffects.cpp), on PostProcess's descriptor layout:
//   csGTAO, csAOBlur   ground-truth ambient occlusion (Jimenez 2016) at half resolution from the
//                      prepass depth and normals, then a depth-aware blur; materials read it with the
//                      depth it was found for (frame set binding 16, me_lighting.slang meAmbientOcclusion)
//   csSSR              screen-space reflections: rays marched against the depth; where they hit (last
//                      frame's uv) and how wide a cone gets there. reflections.slang makes light of them where the
//                      roughness is known; elsewhere materials read last frame's image blurred for theirs
//                      (bindings 17, 24: me_lighting.slang meReflectionsResolve)
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_screen.slang"
struct FxParams
{
    float4 invViewProj[4];   // this frame (jittered: what drew the depth)
    float4 viewProj[4];
    float4 prevViewProj[4];  // last frame, without jitter
    float4 view[4];
    float4 camera;           // xyz = position, w = focal length in pixels (full resolution)
    float4 target;           // xy = this pass's output size, zw = 1 / size
    float4 source;           // xy = full resolution, zw = 1 / size
    float4 params0;          // AO: radius (m), intensity, thickness, frame | SSR: max distance, thickness, intensity, the least smoothness that reflects
    float4 params1;          // AO: the most the radius may be (m), and per meter of view depth | SSR: x = frame (0 without temporal anti-aliasing), y = frame of the rays in a rough surface's cone, z = 1 there are motion vectors (tex2), w = the most steps of a ray
    float4 normals;          // xy = the size of tex1: full resolution, or this pass's own (SSR with smoothness.slang csKnownNormals: a texel of it is the pixel at uv), z = 1 they have normal maps in them (a G-buffer's)
};

[[vk::binding(0, 0)]] ConstantBuffer<FxParams> fx;
[[vk::binding(1, 0)]] Sampler2D tex0;
[[vk::binding(2, 0)]] Sampler2D tex1;
[[vk::binding(3, 0)]] Sampler2D tex2;
[[vk::binding(4, 0)]] Sampler2D tex3;
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture2D)<float4> outImage;

static const float FX_PI = 3.14159265358979;

float4x4 fxColumns(float4 c[4])
{
    return float4x4(c[0].x, c[1].x, c[2].x, c[3].x, c[0].y, c[1].y, c[2].y, c[3].y, c[0].z, c[1].z, c[2].z, c[3].z, c[0].w, c[1].w, c[2].w, c[3].w);
}

// The world position of a depth read with fxDepth(uv): at the center of the texel fxDepth reads, not at uv
// itself (AO runs at half resolution: on a floor seen at a grazing angle the depth changes a lot from one
// texel to the next, and the mismatch put points off the floor: the floor occluded itself, a grainy pattern).
float3 fxWorld(float2 uv, float depth)
{
    uv = (floor(clamp(uv, 0.0, 0.9999) * fx.source.xy) + 0.5) * fx.source.zw;
    float4 p = mul(fxColumns(fx.invViewProj), float4(uv * 2.0 - 1.0, depth, 1.0));
    return p.xyz / p.w;
}

// depth (tex0) at a uv of the full-resolution image
float fxDepth(float2 uv) { return ME_LOAD(tex0, int3(int2(clamp(uv, 0.0, 0.9999) * fx.source.xy), 0)).r; }
// the prepass's or the G-buffer's normal, 0 where neither wrote one (alpha 0)
float3 fxNormal(float2 uv)
{
    float4 n = ME_LOAD(tex1, int3(int2(clamp(uv, 0.0, 0.9999) * fx.normals.xy), 0));
    return n.a > 0.5 ? n.xyz * 2.0 - 1.0 : float3(0, 0, 0);
}

// The normal of the surface itself around a pixel, in world space: the G-buffer's normals have the normal map in them, and one
// thread of a woven cloth or one groove of a stone would decide for a whole pixel of the occlusion. So the mean of the normals
// around, of the points that lie in the plane the depth shows there (a corner does not mix its two walls).
// plane: the surface's plane as the depth shows it, towards the camera.
float3 fxMeanNormal(float2 uv, float3 pw, float3 plane)
{
    const float2 step = fx.source.zw;
    const float tolerance = 0.002 * length(fx.camera.xyz - pw) + 0.002;
    float3 sum = float3(0, 0, 0);
    static const float2 kTaps[8] = { float2(0, 0), float2(-1, -2), float2(2, -1), float2(1, 2), float2(-2, 1), float2(-3, -4), float2(4, -3), float2(3, 4) };
    for (int i = 0; i < 8; ++i)
    {
        float2 at = uv + kTaps[i] * step;
        float3 n = fxNormal(at);
        if (dot(n, n) < 0.25)
            continue;
        float off = dot(fxWorld(at, fxDepth(at)) - pw, plane) / tolerance;
        sum += normalize(n) * exp(-off * off);
    }
    return dot(sum, sum) > 1e-4 ? normalize(sum) : plane;
}

float3 fxSurfaceNormal(float2 uv, float3 pw)
{
    float2 step = fx.source.zw;
    float3 left = fxWorld(uv - float2(step.x, 0.0), fxDepth(uv - float2(step.x, 0.0))), right = fxWorld(uv + float2(step.x, 0.0), fxDepth(uv + float2(step.x, 0.0)));
    float3 up = fxWorld(uv - float2(0.0, step.y), fxDepth(uv - float2(0.0, step.y))), down = fxWorld(uv + float2(0.0, step.y), fxDepth(uv + float2(0.0, step.y)));
    // (of each pair the neighbor nearer to the point: the plane does not bend over an edge)
    float3 a = pw - left, b = right - pw, c = pw - up, d = down - pw;
    float3 dx = dot(a, a) < dot(b, b) ? a : b, dy = dot(c, c) < dot(d, d) ? c : d;
    float3 plane = cross(dy, dx);
    float size = length(plane);
    float3 toEye = fx.camera.xyz - pw;
    plane = size > 1e-12 ? plane / size : normalize(toEye);
    if (dot(plane, toEye) < 0.0)
        plane = -plane;
    return fxMeanNormal(uv, pw, plane);
}

// The same for a pixel whose own normal is known to be about right: of the planes through the point and its neighbors the one
// nearest to that normal. (A floor seen from the side is stretched: beside a wall the wall's points are the nearer ones, and
// the plane would be the wall's.)
float3 fxSurfaceNormalNear(float2 uv, float3 pw, float3 n)
{
    const float2 step = fx.source.zw;
    const float3 toEye = fx.camera.xyz - pw;
    float3 dx[2], dy[2];
    for (int i = 0; i < 2; ++i)
    {
        const float side = i == 0 ? -1.0 : 1.0;
        const float2 u = uv + float2(side * step.x, 0.0), v = uv + float2(0.0, side * step.y);
        dx[i] = (fxWorld(u, fxDepth(u)) - pw) * side;
        dy[i] = (fxWorld(v, fxDepth(v)) - pw) * side;
    }
    float3 best = n;
    float nearest = -2.0;
    for (int k = 0; k < 4; ++k)
    {
        float3 plane = cross(dy[k >> 1], dx[k & 1]);
        const float size = length(plane);
        if (size <= 1e-12)
            continue;
        plane *= (dot(plane, toEye) < 0.0 ? -1.0 : 1.0) / size;
        if (dot(plane, n) > nearest)
        {
            nearest = dot(plane, n);
            best = plane;
        }
    }
    return fxMeanNormal(uv, pw, best);
}

// ------------------------------------------------------------------------------ GTAO
float fxNoise(float2 p)  // interleaved gradient noise
{
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csGTAO(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(fx.target.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * fx.target.zw;
    float depth = fxDepth(uv);
    if (meDepthIsFar(depth))
    {
        outImage.Store(id.xy, float4(1, 1, 1, 1));
        return;
    }
    float4x4 view = fxColumns(fx.view);
    float3 pw = fxWorld(uv, depth);
    float3 P = mul(view, float4(pw, 1.0)).xyz;  // view space (looking along -z)
    // (the prepass's normals have no normal map in them: they are the surface's own, no need to look around)
    float3 nw = fx.normals.z < 0.5 ? fxNormal(uv) : float3(0, 0, 0);
    [branch]
    if (dot(nw, nw) < 0.25)
        nw = fxSurfaceNormal(uv, pw);
    float3 N = normalize(mul(view, float4(nw, 0.0)).xyz);
    float3 V = normalize(-P);
    float radius = min(fx.params0.x, max(fx.params1.x, fx.params1.y * -P.z));
    float radiusPx = radius * fx.camera.w / max(-P.z, 0.1);
    if (radiusPx < 1.0)
    {
        outImage.Store(id.xy, float4(1, 1, 1, 1));
        return;
    }
    radiusPx = min(radiusPx, 256.0);
    const int kSlices = 2, kSteps = 6;
    // A 4 x 4 tile of 16 different directions that the 5 x 5 blur averages: nothing of the tile is left on a flat surface in
    // any single frame. With temporal anti-aliasing (w >= 0) every frame turns it by the golden ratio, so the frames together
    // look in more directions. (It was interleaved gradient noise that hardly changed from one frame to the next: the blur
    // left diagonal stripes, TAA clipped them away, and DLSS and FSR took them for a pattern on the walls and sharpened it.)
    static const float kTile[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    float noise = frac((kTile[(id.y & 3) * 4 + (id.x & 3)] + 0.5) / 16.0 + max(fx.params0.w, 0.0) * 0.618034);
    float visibility = 0.0;
    for (int s = 0; s < kSlices; ++s)
    {
        float phi = (float(s) + noise) / float(kSlices) * FX_PI;
        float2 dir = float2(cos(phi), sin(phi));
        float3 sliceDir = float3(dir.x, -dir.y, 0.0);  // screen y goes down, view y up
        float3 axis = normalize(cross(sliceDir, V));
        float3 projN = N - axis * dot(N, axis);
        float projLen = max(length(projN), 1e-4);
        float3 ortho = sliceDir - dot(sliceDir, V) * V;
        float n = sign(dot(ortho, projN)) * acos(clamp(dot(projN, V) / projLen, -1.0, 1.0));
        float h[2];
        for (int side = 0; side < 2; ++side)
        {
            float2 d = side == 0 ? dir : -dir;
            // the edge of the hemisphere: where the horizon is when nothing stands there. What fades out with the distance goes
            // back to it (it used to go to the direction behind the point, which left little of what is halfway to the radius)
            float open = cos(n + (side == 0 ? 0.5 : -0.5) * FX_PI);
            float cosH = open;
            for (int i = 0; i < kSteps; ++i)
            {
                float t = (float(i) + frac(noise * 3.7 + i * 0.618)) / float(kSteps);
                float2 suv = uv + d * t * t * radiusPx * fx.source.zw;
                float sd = fxDepth(suv);
                if (meDepthIsFar(sd))
                    continue;
                float3 S = mul(view, float4(fxWorld(suv, sd), 1.0)).xyz;
                float3 delta = S - P;
                float len = length(delta);
                // a point that barely rises above this surface's plane is the surface itself (depth precision,
                // a floor at a grazing angle): it does not occlude
                if (dot(delta, N) < 0.03 * len + 0.01)
                    continue;
                float c = dot(delta / max(len, 1e-4), V);
                // farther than the radius: fades out (thin objects occlude less with thickness)
                float falloff = saturate((radius - len) / (radius * max(1.0 - fx.params0.z, 0.05)));
                c = lerp(open, c, falloff);
                cosH = max(cosH, c);
            }
            h[side] = acos(clamp(cosH, -1.0, 1.0));
        }
        float h0 = n + max(-h[1] - n, -FX_PI * 0.5);  // the negative side
        float h1 = n + min(h[0] - n, FX_PI * 0.5);
        float cosN = cos(n), sinN = sin(n);
        float a0 = -cos(2.0 * h0 - n) + cosN + 2.0 * h0 * sinN;
        float a1 = -cos(2.0 * h1 - n) + cosN + 2.0 * h1 * sinN;
        visibility += projLen * 0.25 * (a0 + a1);
    }
    float ao = saturate(visibility / float(kSlices));
    ao = pow(ao, fx.params0.y);
    outImage.Store(id.xy, float4(ao, ao, ao, 1));
}

// Depth-aware 5 x 5 blur of the AO (tex2 = raw AO, tex0 = depth): x = the occlusion, y = the view depth it belongs to.
// The outermost taps count half, so that every one of the 16 directions of the noise tile has the same weight and the tile is
// gone completely where the surface is flat. Neighbors read the same places: a group reads its 12 x 12 once.
#define ME_AO_SIDE 12
groupshared float4 aoNear[ME_AO_SIDE * ME_AO_SIDE];  // xyz = the point, w = its occlusion

[shader("compute")]
[numthreads(8, 8, 1)]
void csAOBlur(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 own : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    for (int i = int(index); i < ME_AO_SIDE * ME_AO_SIDE; i += 64)
    {
        const float2 suv = (float2(int2(group.xy) * 8 + int2(i % ME_AO_SIDE, i / ME_AO_SIDE) - 2) + 0.5) * fx.target.zw;
        aoNear[i] = float4(fxWorld(suv, fxDepth(suv)), tex2.SampleLevel(suv, 0).r);
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= uint2(fx.target.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * fx.target.zw;
    float d0 = fxDepth(uv);
    if (meDepthIsFar(d0))
    {
        outImage.Store(id.xy, float4(1, 65000.0, 0, 1));
        return;
    }
    float3 p0 = fxWorld(uv, d0);
    float viewDepth = -mul(fxColumns(fx.view), float4(p0, 1.0)).z;
    float range = max(length(p0 - fx.camera.xyz) * 0.05, 0.05);
    float sum = 0.0, weights = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            const float4 near = aoNear[(int(own.y) + 2 + y) * ME_AO_SIDE + int(own.x) + 2 + x];
            float w = exp(-length(near.xyz - p0) / range) * (abs(x) == 2 ? 0.5 : 1.0) * (abs(y) == 2 ? 0.5 : 1.0);
            sum += near.w * w;
            weights += w;
        }
    float ao = sum / max(weights, 1e-4);
    outImage.Store(id.xy, float4(ao, viewDepth, 0, 1));
}

// ------------------------------------------------------------------------------ SSR
// tex0 = depth, tex1 = normals, tex2 = motion vectors, tex3 = last frame's image (a = its view depth). Output: xy = the hit's uv in last frame's image, z = the hit's footprint per unit
// cone tangent (full-resolution pixels: a cone of half-angle tan t covers z t pixels there), w = confidence.
// The material picks the mip for its roughness. A G-buffer's normals have the smoothness beside them (alpha = 1 + smoothness,
// me_gbuffer.slang): where no surface around is smooth enough to show a reflection, no ray is marched. The prepass's
// normals (alpha 1) do not say it: every surface gets a ray there.
//
// The reflected ray is projected to the screen and clipped to it (and to the near plane) first, so every step
// lands on screen: 8-48 steps (fewer or more by the quality) spread over the visible part (about one per 4 pixels on short rays). A hit is where
// the ray goes from in front of the depth to behind it: the crossing is refined by bisection and accepted when
// the ray is there within the thickness behind the surface (else it passed behind an object and marches on); at
// the edge of a nearer object only when it reaches the object's depth there (no thickness behind thin objects).
// (The ray used to be split into 40 steps over its whole length in the world, 60 m, most of them off screen,
// and a hit needed the step itself to land within 0.4 m behind a surface: long rays, the usual case for a floor
// seen from the side, stepped over everything. The fade of rays toward the camera had its sign flipped and
// faded the rays going away from it instead, so only views from above showed reflections.)

// Whether a pixel that reads this texel shows reflections: the materials blend the four texels around them, so all pixels up to
// one texel away count (4 x 4 at half resolution, as many places farther apart at a quarter).
bool fxReflects(float2 uv)
{
    const float least = 1.0 + max(fx.params0.w, 0.0);
    if (fx.normals.x < fx.source.x)  // (one normal a texel: those pixels lie in the 3 x 3 around it)
    {
        const int2 at = int2(clamp(uv, 0.0, 0.9999) * fx.normals.xy);
        for (int i = 0; i < 9; ++i)
        {
            const float a = ME_LOAD(tex1, int3(clamp(at + int2(i % 3, i / 3) - 1, int2(0, 0), int2(fx.normals.xy) - 1), 0)).a;
            if (a > least || (a > 0.5 && a <= 1.0))
                return true;
        }
        return false;
    }
    const float2 apart = fx.source.zw * max(fx.source.x * fx.target.z * 0.5, 1.0);
    for (int y = -2; y < 2; ++y)
        for (int x = -2; x < 2; ++x)
        {
            const float a = ME_LOAD(tex1, int3(int2(clamp(uv + (float2(x, y) + 0.5) * apart, 0.0, 0.9999) * fx.source.xy), 0)).a;
            if (a > least || (a > 0.5 && a <= 1.0))
                return true;
        }
    return false;
}

// The view depth (m) of the depth buffer at a uv (the texel's center), and whether it is the sky.
float fxViewDepth(float2 uv, out bool sky)
{
    const float d = fxDepth(uv);
    sky = meDepthIsFar(d);
    // (the last row of the inverse gives one over it: a ray asks for this at every step, so not the whole way to the world and back)
    const float2 at = (floor(clamp(uv, 0.0, 0.9999) * fx.source.xy) + 0.5) * fx.source.zw * 2.0 - 1.0;
    return 1.0 / dot(float4(fx.invViewProj[0].w, fx.invViewProj[1].w, fx.invViewProj[2].w, fx.invViewProj[3].w), float4(at, d, 1.0));
}

// The view depth last frame's image has at a uv (its alpha).
float fxLastDepth(float2 uv) { return ME_LOAD(tex3, int3(int2(clamp(uv, 0.0, 0.9999) * fx.source.xy), 0)).a; }

// The normal of a smooth surface at the size of a texel: the mean of those around it. Rings of rain in a puddle are finer than that, and one ray
// from whichever slope a texel happened to hit found a neon tube from anywhere. How far they are apart makes the surface rougher instead
// (reflections.slang: rpRoughness). Normals much farther apart are an edge, not the grain of one surface.
float3 fxTexelNormal(float2 uv, float3 n, float smoothness)
{
    const float2 texel = fx.target.zw;
    float3 sum = n;
    for (int i = 0; i < 8; ++i)
    {
        const float angle = float(i) * 0.785398, far = (i & 1) == 0 ? 1.0 : 2.0;
        const float4 m = ME_LOAD(tex1, int3(int2(clamp(uv + float2(cos(angle), sin(angle)) * far * texel, 0.0, 0.9999) * fx.normals.xy), 0));
        const float3 other = normalize(m.xyz * 2.0 - 1.0), off = other - n;
        sum += abs(m.a - 1.0 - smoothness) < 0.15 && dot(off, off) < 0.2 ? other : float3(0, 0, 0);
    }
    return normalize(sum);
}

// A direction in the cone a surface of this roughness (GGX alpha) reflects toward the camera: the normals of its microscopic
// facets the camera sees (Heitz 2018), without the last tenth, which few rays find and which would only be noise.
float3 fxConeRay(float3 v, float3 n, float3 mirror, float alpha, float2 random)
{
    const float3 side = normalize(cross(abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), n)), up = cross(n, side);
    const float3 eye = float3(-dot(v, side), -dot(v, up), max(-dot(v, n), 0.01));
    const float3 h = normalize(float3(alpha * eye.xy, eye.z));
    const float flat = dot(h.xy, h.xy);
    const float3 t1 = flat > 1e-8 ? float3(-h.y, h.x, 0.0) / sqrt(flat) : float3(1, 0, 0), t2 = cross(h, t1);
    const float s = 0.5 * (1.0 + h.z), a2 = alpha * alpha;
    const float shadowEye = 0.5 * (sqrt(1.0 + a2 * (1.0 - eye.z * eye.z) / (eye.z * eye.z)) - 1.0);
    for (int i = 0; i < 3; ++i)
    {
        const float radius = sqrt(random.x * 0.9), angle = 2.0 * FX_PI * random.y;
        const float x = radius * cos(angle), y = lerp(sqrt(max(1.0 - x * x, 0.0)), radius * sin(angle), s);
        const float3 facet = t1 * x + t2 * y + h * sqrt(max(1.0 - x * x - y * y, 0.0));
        const float3 m = normalize(float3(alpha * facet.xy, max(facet.z, 1e-4)));
        const float3 l = reflect(-eye, m);
        random = frac(random + float2(0.618034, 0.381966) + random.yx * 7.0);
        if (l.z <= 0.0)
            continue;  // (into the surface)
        // light that leaves at a shallow angle is partly caught by other facets: such a direction is taken that much more rarely
        const float shadow = 0.5 * (sqrt(1.0 + a2 * (1.0 - l.z * l.z) / (l.z * l.z)) - 1.0);
        if (i == 2 || frac(random.x * 13.0 + random.y * 5.0) * (1.0 + shadowEye + shadow) < 1.0 + shadowEye)
            return normalize(side * l.x + up * l.y + n * l.z);
    }
    return mirror;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csSSR(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(fx.target.xy)))
        return;
    float2 uv = (float2(id.xy) + 0.5) * fx.target.zw;
    float depth = fxDepth(uv);
    float3 nw = fxNormal(uv);
    if (meDepthIsFar(depth) || length(nw) < 0.5 || !fxReflects(uv))
    {
        outImage.Store(id.xy, float4(0, 0, -1, 0));  // (z < 0: nobody asks for a reflection here, so reflections.slang has nothing to average)
        return;
    }
    float3 p = fxWorld(uv, depth);
    float3 n = normalize(nw);
    // A rough surface reflects a wide cone, wider than its normal map turns the normal from pixel to pixel: the rougher it is, the
    // more the cone stands on the surface itself, not on a single grain or thread. (The prepass's normals have no normal map.)
    const float smoothness = ME_LOAD(tex1, int3(int2(clamp(uv, 0.0, 0.9999) * fx.normals.xy), 0)).a - 1.0;
    const float rough = 1.0 - saturate((smoothness - 0.55) / 0.25);
    [branch]
    if (fx.normals.z < 0.5)
        ;  // (no grain to look past)
    else if (smoothness > 0.0 && rough > 0.0)
        n = normalize(lerp(n, fxSurfaceNormalNear(uv, p, n), rough));
    else if (smoothness > 0.0)
        n = fxTexelNormal(uv, n, smoothness);
    float3 v = normalize(p - fx.camera.xyz);
    float3 r = reflect(v, n);
    // where the roughness is known every ray goes somewhere else into the cone, and reflections.slang averages them; a smooth surface, whose
    // cone is narrow, gets the mirror's ray
    const float alpha = smoothness > 0.0 ? (1.0 - smoothness) * (1.0 - smoothness) : 0.0;
    const float spread = alpha * meReflectionSpread(alpha);
    if (spread > 0.002)
        r = fxConeRay(v, n, r, spread, meScreenSequence(id.xy, uint(fx.params1.y)));
    // rays back toward the camera show what is behind it (not on screen): faded out
    float facing = saturate((dot(v, r) + 0.5) * 3.0);
    if (facing <= 0.0)
    {
        outImage.Store(id.xy, 0);
        return;
    }
    float4x4 viewProj = fxColumns(fx.viewProj);
    float pointDepth = mul(viewProj, float4(p, 1.0)).w;
    float3 start = p + n * (0.01 + 0.002 * pointDepth);  // off the surface (depth precision grows with distance)
    float3 end = start + r * fx.params0.x;
    float4 c0 = mul(viewProj, float4(start, 1.0)), c1 = mul(viewProj, float4(end, 1.0));
    if (c1.w < 0.05)  // clip the ray at the near plane
    {
        float t = (c0.w - 0.05) / max(c0.w - c1.w, 1e-5);
        end = lerp(start, end, t);
        c1 = mul(viewProj, float4(end, 1.0));
    }
    // screen positions with 1 / w (linear on screen, so the ray's depth is exact at every step)
    float3 s0 = float3(c0.xy / c0.w * 0.5 + 0.5, 1.0 / c0.w), s1 = float3(c1.xy / c1.w * 0.5 + 0.5, 1.0 / c1.w);
    // clip to the screen
    float2 d = s1.xy - s0.xy;
    float tEnd = 1.0;
    if (d.x > 1e-7) tEnd = min(tEnd, (1.0 - s0.x) / d.x);
    else if (d.x < -1e-7) tEnd = min(tEnd, -s0.x / d.x);
    if (d.y > 1e-7) tEnd = min(tEnd, (1.0 - s0.y) / d.y);
    else if (d.y < -1e-7) tEnd = min(tEnd, -s0.y / d.y);
    s1 = lerp(s0, s1, saturate(tEnd));
    float lengthPx = length((s1.xy - s0.xy) * fx.source.xy);
    if (lengthPx < 2.0)
    {
        outImage.Store(id.xy, 0);
        return;
    }
    // (many rays are averaged where the cone is wide: a third fewer steps find the same light there, a hundredth of it apart)
    const float most = lerp(fx.params1.w, max(fx.params1.w * 0.667, min(fx.params1.w, 24.0)), saturate((alpha - 0.03) / 0.07));
    int steps = clamp(int(lengthPx * 0.25), 8, int(most + 0.5));
    float tStart = min(1.5 / lengthPx, 0.5);  // past the pixel itself
    float jitter = fxNoise(float2(id.xy) + fx.params1.x * 5.588238);  // (another one every frame: an upscaler keeps what stays)
    float thickness = fx.params0.y;
    float prevT = tStart, prevDiff = -1.0;
    float hitT = -1.0;
    float hidden = 0.0;  // steps behind something
    for (int i = 0; i < steps; ++i)
    {
        float t = tStart + (1.0 - tStart) * (float(i) + jitter) / float(steps);
        float3 s = lerp(s0, s1, t);
        bool sky;
        float sceneW = fxViewDepth(s.xy, sky);
        float diff = sky ? -1.0 : 1.0 / s.z - sceneW;  // > 0: the ray is behind the surface
        if (diff > 0.0 && prevDiff <= 0.0)
        {
            float a = prevT, b = t;
            for (int k = 0; k < 5; ++k)
            {
                float m = (a + b) * 0.5;
                float3 sm = lerp(s0, s1, m);
                bool skyM;
                float wm = fxViewDepth(sm.xy, skyM);
                if (!skyM && 1.0 / sm.z - wm > 0.0)
                    b = m;
                else
                    a = m;
            }
            float3 sh = lerp(s0, s1, b), sa = lerp(s0, s1, a);
            bool skyH, skyA;
            float wh = fxViewDepth(sh.xy, skyH);
            float wa = fxViewDepth(sa.xy, skyA);
            // the depth buffer jumps between the last point in front and the first behind: the edge of a nearer
            // object, and the ray passes behind it unless it reaches the object's depth within this last interval
            // (the thickness would stretch thin things, a sword, a post, into long streaks below them). On one
            // surface (no jump) the thickness covers the depth the surface changes by from pixel to pixel.
            bool edge = skyA || wa - wh > max(thickness, 0.03 * wh);
            float allowed = edge ? 2.0 * abs(1.0 / sh.z - 1.0 / sa.z) + min(thickness, 0.05) + 0.01 * wh : thickness + 0.02 * wh;
            if (!skyH && 1.0 / sh.z - wh < allowed)
            {
                hitT = b;
                break;
            }
        }
        else if (diff <= 0.0 && prevDiff > 0.0 && i > 0)
        {
            // The ray was behind something and comes out in front of it. Past its edge that is the way around it; where the surface
            // goes on the ray went through it, from the side the camera does not see: it is blocked there, and what the picture shows
            // farther on is not what this point sees (a wall behind curtains mirrored the sunny yard in front of them).
            float a = prevT, b = t;
            for (int k = 0; k < 5; ++k)
            {
                float m = (a + b) * 0.5;
                float3 sm = lerp(s0, s1, m);
                bool skyM;
                float wm = fxViewDepth(sm.xy, skyM);
                if (!skyM && 1.0 / sm.z - wm > 0.0)
                    a = m;
                else
                    b = m;
            }
            bool skyA, skyB;
            float wa = fxViewDepth(lerp(s0, s1, a).xy, skyA), wb = fxViewDepth(lerp(s0, s1, b).xy, skyB);
            if (!skyB && wb - wa < max(thickness, 0.03 * wa))
                break;
        }
        hidden += diff > 0.0 ? 1.0 : 0.0;
        prevDiff = diff;
        prevT = t;
    }
    if (hitT < 0.0)
    {
        outImage.Store(id.xy, 0);
        return;
    }
    float3 hs = lerp(s0, s1, hitT);
    float3 hit = fxWorld(hs.xy, fxDepth(hs.xy));
    // the surface hit must face the ray (its back: the ray went through a thin object)
    float3 hn = fxNormal(hs.xy);
    float backFace = length(hn) > 0.5 ? saturate(-dot(normalize(hn), r) * 4.0 + 0.5) : 1.0;
    // Where the picture of last frame shows it. A thing that moved was somewhere else: with its place taken for one that stands still, the
    // door of a moving car mirrored what lay a third of a meter further along the road, bright streaks that grew with the speed.
    const float4 prev = mul(fxColumns(fx.prevViewProj), float4(hit, 1.0));
    float2 puv = prev.xy / max(prev.w, 1e-5) * 0.5 + 0.5;
    float seen = 1.0;
    bool byItself = false;
    if (fx.params1.z > 0.5)
    {
        const float2 moved = hs.xy - ME_LOAD(tex2, int3(int2(clamp(hs.xy, 0.0, 0.9999) * fx.source.xy), 0)).xy;
        byItself = length((moved - puv) * fx.source.xy) > 1.5;  // (more than the jitter)
        puv = moved;
        if (byItself)
        {
            // Something else may have been in front of it there: the tread of a turning wheel comes from behind the bumper, and the wet road
            // showed the tail lamp in its place. How deep it was is not known, only that it was about as deep as it is, or would be if it stood
            // still. Where the picture shows something else, the same place on the screen may show it: a wheel turns, the car is where it was.
            const float now = 1.0 / hs.z, still = max(prev.w, 0.0), tolerance = 0.03 + 0.01 * now;
            const float there = fxLastDepth(moved), here = fxLastDepth(hs.xy);
            seen = saturate(2.0 - max(min(now, still) - there, there - max(now, still)) / tolerance);
            const float seenHere = saturate(2.0 - abs(here - now) / tolerance);
            if (seenHere > seen)
            {
                seen = seenHere;
                puv = hs.xy;
            }
        }
    }
    // Right beside another thing the picture has a mixture of the two (anti-aliasing, and last frame's jitter): next to a neon tube the road is
    // red. There it is read a little further into what the ray hit. (Not where nothing says how smooth the surface is.)
    if (smoothness > 0.0 && !byItself)
    {
        const float tolerance = 0.1 + 0.05 * prev.w;
        float2 inside = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            const float2 way = float2(i < 2 ? i * 2 - 1 : 0, i < 2 ? 0 : i * 2 - 5);
            inside += abs(fxLastDepth(puv + way * 2.0 * fx.source.zw) - prev.w) < tolerance ? way : float2(0.0, 0.0);
        }
        puv += inside * 1.5 * fx.source.zw;
    }
    if (any(puv < 0.0) || any(puv > 1.0) || backFace * seen <= 0.0)
    {
        outImage.Store(id.xy, 0);
        return;
    }
    float2 edge = min(hs.xy, 1.0 - hs.xy);
    float distance = length(hit - start);
    float travelled = distance / fx.params0.x;
    float confidence = saturate(min(edge.x, edge.y) * 12.0) * saturate(1.0 - travelled * travelled) * facing * backFace * seen * fx.params0.z;
    // A ray that was behind something on its way may have met what the camera does not see: the far side of a column, a curtain. A mirror
    // shows the picture all the same (a hole in it would be worse); a rough surface asks its surroundings, which know better.
    const float wide = saturate(alpha * 8.0 - 0.2);
    confidence *= lerp(1.0, exp2(-hidden), wide);
    if (wide > 0.0 && confidence > 0.0)
    {
        // What the picture shows must lie where the ray went, in front of the surface; and not at the edge of something far brighter behind it
        // (the picture is filtered: a dark arch around a sunny yard would take the yard's light from the pixels beside it).
        const float3 to = (hit - start) / max(distance, 1e-4);
        float sure = saturate(dot(to, r) * 8.0 - 6.0) * saturate(dot(to, n) * 20.0);
        bool skyThere;
        const float depthThere = 1.0 / hs.z, far = max(depthThere, fxViewDepth(hs.xy, skyThere)) + max(0.1, 0.05 * depthThere);
        for (int i = 0; i < 4; ++i)
        {
            bool sky;
            const float2 at = hs.xy + float2(i < 2 ? (i == 0 ? -2.5 : 2.5) : 0.0, i < 2 ? 0.0 : (i == 2 ? -2.5 : 2.5)) * fx.source.zw;
            const float w = fxViewDepth(at, sky);
            sure *= sky || w > far ? 0.25 : 1.0;
        }
        confidence *= lerp(1.0, sure, wide);
    }
    // the reflection is seen as a mirror image at (receiver depth + distance): a cone of half-angle tan t from the
    // surface is (distance t) wide there, (focal distance t / (depth + distance)) pixels on screen
    float footprint = distance * fx.camera.w / max(pointDepth + distance, 1e-3);
    outImage.Store(id.xy, float4(puv, min(footprint, 60000.0), saturate(confidence)));
}
