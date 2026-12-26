#pragma once
// What upscalers (me/render/Upscaler.h of me.render.universal) and frame generators (FrameGeneration.h) are told about
// one drawn view: the images and the camera, in the renderer's conventions. Each vendor package turns them into its
// SDK's (docs/design/upscaling.md).
#include <cstdint>

#include "me/core/Math.h"
#include "me/render/Hdr.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// An image the renderer hands over: its size and format are in rhi::Device::textureDesc().
struct FrameImage {
    rhi::Texture texture = {};
    rhi::TextureView view = {};
    explicit operator bool() const { return static_cast<bool>(texture); }
};

struct TemporalFrame {
    /// rhi::Device::frameNumber(): goes up by one with every presented frame.
    uint64_t frame = 0;
    /// Which view this is (SceneRenderer's target): histories are kept per view.
    uint32_t view = 0;
    uint32_t frameIndex = 0;  ///< 0..kFramesInFlight - 1

    // The images are in Layout::ShaderReadOnly when the commands run, output in Layout::General.
    FrameImage color;   ///< linear HDR, multiplied by preExposure, renderWidth x renderHeight
    FrameImage depth;   ///< D32, reversed: 1 at the near plane, 0 at the far plane, renderWidth x renderHeight
    FrameImage motion;  ///< RGBA16F, xy = where the pixel is now minus where it was, in uv (0..1, y down), without the jitter
    FrameImage output;  ///< upscalers: linear HDR like color, outputWidth x outputHeight
    /// Frame generators: the finished picture before the UI is drawn over it (display-ready, outputWidth x outputHeight).
    FrameImage hudless;
    /// The window is HDR (else Off): hudless is then in the swapchain's format and encoding, up to hdrPeak nits.
    HdrOutput hdrOutput = HdrOutput::Off;
    float hdrPeak = 0.0f;

    uint32_t renderWidth = 0, renderHeight = 0;
    uint32_t outputWidth = 0, outputHeight = 0;

    /// How far this frame's projection shifts the picture, in pixels of the render resolution (-0.5..0.5, right and down).
    float jitterX = 0.0f, jitterY = 0.0f;
    float preExposure = 1.0f;
    float sharpness = 0.0f;    ///< 0..1, for upscalers that sharpen
    float deltaTime = 0.0f;    ///< seconds since the view was last drawn
    bool reset = false;        ///< a cut: nothing of the last frames belongs to this picture

    float nearClip = 0.1f, farClip = 1000.0f;
    float verticalFov = 1.0f;  ///< radians
    float aspect = 1.0f;
    Vec3 cameraPosition, cameraRight, cameraUp, cameraForward;
    // column vectors (clip = projection * worldToView * world), Vulkan's clip space with reversed depth, without the jitter
    Mat4 worldToView, projection;
    Mat4 previousViewProjection;
};

}  // namespace me::render
