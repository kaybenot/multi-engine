#pragma once
// Screen-space effects (shaders/screenfx.slang): ambient occlusion (GTAO) and reflections from
// the depth + normals prepass, read by materials through the frame set (bindings 16, 17); depth
// of field and motion blur on the HDR image before post-processing. Built on PostProcess's
// descriptor layout and per-frame resources.
#include <cstdint>
#include <string>
#include <unordered_map>

#include "PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class ScreenEffects {
public:
    static constexpr VkFormat kNormalFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    // Placeholders (no occlusion, no reflections) are made even without post-processing.
    bool init(VulkanContext& context, PostProcess* post, std::string* error);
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
    // views go into the frame set). depth / normals at render resolution.
    void recordOcclusion(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                         RGTexture normals);
    void recordReflections(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam, RGTexture depth,
                           RGTexture normals, float preExposure);
    // Keeps this frame's HDR image for next frame's reflections (when they are on).
    void recordHistory(RenderGraph& g, uint32_t target, RGTexture color, float preExposure);
    // Frame set bindings 16 / 17 and their graph handles (reads of the passes that shade).
    VkImageView occlusionView(uint32_t target) const;
    VkImageView reflectionsView(uint32_t target) const;
    RGTexture occlusionTexture() const { return frameAO_; }
    RGTexture reflectionsTexture() const { return frameSSR_; }

    // On the HDR image (any resolution; depth at render resolution). Return the new image, or `color`.
    RGTexture recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                 RGTexture color, RGTexture depth);
    RGTexture recordMotionBlur(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                               RGTexture color, RGTexture motion);

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;
        bool valid = false;  // written by an earlier frame (SHADER_READ_ONLY)
    };
    struct TargetState {
        Image ao, ssr, history;
        bool aoActive = false, ssrActive = false;
        float historyExposure = 0.0f;
        uint32_t frame = 0;
    };
    bool ensure(Image& image, uint32_t width, uint32_t height, VkImageUsageFlags usage);
    void destroy(Image& image);
    RGTexture import(RenderGraph& g, const char* name, Image& image, bool keep);
    bool createPlaceholder(Image& image, float value);

    VulkanContext* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    Image white_, black_;
    std::unordered_map<uint32_t, TargetState> targets_;
    RGTexture frameAO_, frameSSR_, frameHistory_;
    bool ready_ = false;
};

}  // namespace me::render
