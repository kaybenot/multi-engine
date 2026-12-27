// Multi Engine shader library: what the passes of the depth of field share (docs/design/depth-of-field.md): dof.slang
// (half resolution) and dofapply.slang (the picture put together).
#pragma once
#include "me_depth.slang"
#include "me_screen.slang"

struct DofParams  // must match DofParams in src/DepthOfField.cpp
{
    float4 size;        // xy = the half-resolution images, zw = 1 / size
    float4 output;      // xy = the picture, zw = 1 / size
    float4 depthSize;   // xy = the depth buffer, z = the brightness small spots are held to (meDofHold)
    float4 lens;        // 1 = by the ranges, 2 = a thin lens, focus distance (m), blur radius of infinity (half pixels, a thin lens), largest radius (half pixels)
    float4 ranges;      // Gaussian: near start, near end, far start, far end (m)
    float4 depthToEye;  // raw depth -> view depth (meScreenEyeDepth)
    float4 uvToView;    // uv -> view ray (meScreenViewRay)
};

static const float ME_DOF_TILE = 8.0;      // texels of half resolution per tile
static const float ME_DOF_SHARP = 0.25;    // a radius (half pixels) up to which a point counts as in focus
static const float ME_DOF_BLURRED = 1.25;   // from which on only the blurred images are seen

// The distance from the camera, not along its axis: what a game measures to the thing it focuses.
float meDofDistance(DofParams p, float rawDepth, float2 uv)
{
    return meDepthIsFar(rawDepth) ? 1.0e6 : meScreenEyeDepth(rawDepth, p.depthToEye) * length(meScreenViewRay(uv, p.uvToView));
}

// The blur radius of a pixel in pixels of half resolution: negative in front of the focus, positive behind it.
float meDofRadius(DofParams p, float rawDepth, float2 uv)
{
    float distance = meDofDistance(p, rawDepth, uv);
    if (p.lens.x < 1.5)  // two ranges
        return (saturate((distance - p.ranges.z) / (p.ranges.w - p.ranges.z)) - saturate((p.ranges.y - distance) / (p.ranges.y - p.ranges.x))) * p.lens.w;
    return clamp(p.lens.z * (1.0 - p.lens.y / distance), -p.lens.w, p.lens.w);  // a thin lens
}

// The blurred images hold compressed colors: a spot far brighter than white counts at most as `limit` in an average, so a
// glint of one pixel does not become a disc as bright as the sun, while an even surface comes out exactly as it was.
float3 meDofHold(float3 c, float limit) { return c / (1.0 + max(c.r, max(c.g, c.b)) / limit); }
float3 meDofRelease(float3 c, float limit) { return c / max(1.0 - max(c.r, max(c.g, c.b)) / limit, 1.0 / 1024.0); }

// How far a point of this radius has gone over from the sharp picture to the blurred ones.
float meDofShare(float radius) { return smoothstep(ME_DOF_SHARP, ME_DOF_BLURRED, radius); }

// Whether two radii behind the focus are too far apart for a filter between them.
bool meDofUneven(float smaller, float larger) { return larger > 1.5 * smaller + 0.25; }

// Whether two radii behind the focus are of things to keep apart: a leaf (almost) in focus and the wall far behind it. A leaf
// that is itself seen only blurred is not: it blurs over the wall.
bool meDofApart(float smaller, float larger) { return smaller < ME_DOF_BLURRED && meDofUneven(smaller, larger); }
