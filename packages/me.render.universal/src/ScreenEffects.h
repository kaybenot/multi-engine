#pragma once
// Screen-space effects (shaders/screenfx.slang): ambient occlusion (GTAO) and reflections from
// the depth + normals prepass, read by materials through the frame set (bindings 16, 17); depth
// of field and motion blur on the HDR image before post-processing. Built on PostProcess's
// descriptor layout and per-frame resources.
#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>

#include "PostProcess.h"
#include "Shadows.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class ScreenEffects {
public:
    static constexpr rhi::Format kNormalFormat = rhi::Format::RGBA16Float;

    // Placeholders (no occlusion, no reflections) are made even without post-processing.
    bool init(rhi::Device& context, PostProcess* post, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    struct Camera {
        Mat4 invViewProj, viewProj, prevViewProj, view;  // viewProj / invViewProj: jittered (what drew the depth)
        Vec3 position;
        float focalPixels = 1.0f;  // projection[1][1] x height / 2
        float nearPlane = 0.1f, farPlane = 1000.0f;
    };
    // Which effects this frame uses (the volumes, the quality level, the prepass is possible).
    bool wantsAO(const EnvironmentSettings& env, const QualityLevel& q) const;
    bool wantsSSR(const EnvironmentSettings& env, const QualityLevel& q) const;

    // After the prepass: the AO and SSR images of this target for materials (persistent: their
    // views go into the frame set). depth / normals at render resolution. temporal: TAA averages frames, so
    // the AO noise turns every frame; without it the noise is a fixed 4 x 4 tile that the blur averages out
    // (one noise across frames and the screen would show as diagonal stripes).
    void recordOcclusion(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                         RGTexture normals, bool temporal = true);
    void recordReflections(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                           RGTexture normals, float preExposure);
    // Keeps this frame's HDR image for next frame's reflections (when they are on).
    void recordHistory(RenderGraph& g, uint32_t target, RGTexture color, float preExposure);
    // Frame set bindings 16 / 17 and their graph handles (reads of the passes that shade).
    rhi::TextureView occlusionView(uint32_t target) const;
    rhi::TextureView reflectionsView(uint32_t target) const;
    RGTexture occlusionTexture() const { return frameAO_; }
    RGTexture reflectionsTexture() const { return frameSSR_; }

    // On the HDR image (any resolution; depth at render resolution). Return the new image, or `color`.
    RGTexture recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                 RGTexture color, RGTexture depth);
    RGTexture recordMotionBlur(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                               RGTexture color, RGTexture motion);

    // ---- main light shadows (shaders/shadowfx.slang, docs/design/shadows-gi.md §3)
    // The depth range the camera sees, for cascades fitted to it: reduced on the GPU after the
    // opaque objects (depth at render resolution, any time its content is final), copied for the CPU.
    // invProj: the projection the depth was drawn with (its eye depths are worked out on the CPU).
    // nearPlane .. shadowDistance: the range of the pixel histogram (eye depth, m).
    void recordDepthRange(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& invProj, float nearPlane,
                          float shadowDistance);
    // What the frame that last used this frame slot measured (call before recording into the slot,
    // after its fence: the copy is done). Invalid when nothing was measured or after resetDepthRange.
    DepthFit depthRange(uint32_t target, uint32_t frameIndex);
    void resetDepthRange(uint32_t target);
    // Contact shadows from the prepass depth; materials read them through the frame set (binding 20).
    // towardsSun: world space, unit. temporal: TAA averages frames, so the start offsets turn every frame.
    void recordContactShadows(RenderGraph& g, uint32_t target, uint32_t frameIndex, const ContactShadowSettings& s, uint32_t steps,
                              const Camera& cam, const Mat4& invProj, Vec3 towardsSun, RGTexture depth, bool temporal);
    rhi::TextureView contactShadowView(uint32_t target) const;  // white when off
    RGTexture contactShadowTexture() const { return frameContact_; }

    // ---- MSAA (shaders/msaa.slang): multisampled targets -> one sample per pixel
    bool msaaReady();
    // The prepass's depth + normals (sample 0) for GTAO / SSR.
    void recordMsaaPrepassResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture msNormals, RGTexture depth, RGTexture normals);
    // `depth` = the farthest sample (the sky shows where any sample sees it); `background` cleared.
    void recordMsaaFarDepth(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture background, RGTexture depth,
                            const std::array<float, 4>& clear);
    // Tonemapped average of the samples (those that saw nothing: `background`) -> color; the nearest depth -> depth.
    void recordMsaaResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msColor, RGTexture msDepth, RGTexture background, RGTexture color,
                           RGTexture depth);

private:
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
        uint32_t width = 0, height = 0;
        rhi::Format format = rhi::Format::Undefined;
        bool valid = false;  // written by an earlier frame (SHADER_READ_ONLY)
    };
    // The depth range of one frame slot: copied for the CPU, read when the slot comes around again.
    struct RangeSlot {
        rhi::Buffer readback = {};
        const void* mapped = nullptr;
        Mat4 invProj = Mat4::identity();
        float binNear = 0.0f, binFar = 0.0f;
        bool written = false;
    };
    struct TargetState {
        Image ao, ssr, history, contact;
        bool aoActive = false, ssrActive = false, contactActive = false;
        float historyExposure = 0.0f;
        uint32_t frame = 0;
        uint32_t contactFrame = 0;  // contact shadows: the noise turns every frame (its own sequence: AO keeps its own)
        RangeSlot range[rhi::Device::kFramesInFlight];
    };
    bool ensure(Image& image, uint32_t width, uint32_t height, rhi::TextureUsage usage, rhi::Format format = rhi::Format::RGBA16Float);
    void destroyTarget(TargetState& t);
    void destroy(Image& image);
    RGTexture import(RenderGraph& g, const char* name, Image& image, bool keep);
    bool createPlaceholder(Image& image, float value);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    Image white_, black_;
    std::unordered_map<uint32_t, TargetState> targets_;
    RGTexture frameAO_, frameSSR_, frameHistory_, frameContact_;
    bool ready_ = false;
    int msaaReady_ = -1;  // -1: not checked yet
};

}  // namespace me::render
