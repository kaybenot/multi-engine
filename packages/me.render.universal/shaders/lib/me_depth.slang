// Multi Engine shader library: the camera's depth buffer.
//
// The camera's depth is reversed: 1 at the near plane, 0 at the far plane and where nothing was drawn. 32-bit
// floats are finest around 0, which makes up for how fast perspective depth flattens with the distance: surfaces
// kilometers away still sort correctly. (Shadow maps are ordinary: 0 at the light, 1 far from it.)
#pragma once

static const float ME_DEPTH_NEAR = 1.0;
static const float ME_DEPTH_FAR = 0.0;
// Nothing was drawn there (the sky).
bool meDepthIsFar(float rawDepth) { return rawDepth <= ME_DEPTH_FAR; }
// Whether raw depth a is nearer to the camera than b; the nearer and the farther of two.
bool meDepthInFront(float a, float b) { return a > b; }
float meDepthNearer(float a, float b) { return max(a, b); }
float meDepthFarther(float a, float b) { return min(a, b); }
