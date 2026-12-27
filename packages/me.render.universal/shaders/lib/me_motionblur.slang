// Multi Engine shader library: what the passes of the motion blur share (docs/design/motion-blur.md): motionblur.slang
// (velocities and tiles) and motionblurapply.slang (the picture).
#pragma once

struct MotionBlurParams  // must match MotionBlurParams in src/MotionBlur.cpp
{
    float4 invViewProj[4];   // this frame, jittered (what drew the depth)
    float4 viewProj[4];      // this frame, without jitter
    float4 prevViewProj[4];  // last frame, without jitter
    float4 pastViewProj[4];  // the frame in which the shutter opened, without jitter
    float4 output;           // xy = the picture, zw = 1 / size
    float4 depthSize;        // xy = the depth buffer, zw = 1 / size
    float4 depthToEye;       // raw depth -> view depth (meScreenEyeDepth)
    float4 shutter;          // x = the shutter time over the last frame's, y = over the time since pastViewProj, z = the longest blur (pixels),
                             // w = over how many texels of the depth buffer the picture's edges are smooth
};

static const int ME_BLUR_TILE = 16;  // pixels of the picture per tile
