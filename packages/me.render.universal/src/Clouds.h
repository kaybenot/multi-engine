#pragma once
// Clouds (shaders/clouds.slang, cloudnoise.slang): volumetric clouds with the physically based
// sky - a layer between two spheres around the planet, shaped by tileable 3D noise and a weather
// map, ray-marched at a reduced resolution and accumulated over frames, lit by the sun and the
// sky - their shadow map on the ground (frame set binding 15, meCloudShadow), and a cheap 2D
// cloud layer for any sky. Applied to the sky after the background is drawn.
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class Clouds {
public:
    static constexpr uint32_t kShapeSize = 64, kDetailSize = 32;
    static constexpr uint32_t kShadowSize = 256;
    static constexpr float kShadowExtent = 8000.0f;  // meters covered by the cloud shadow map

    // The placeholder shadow map is made even without post-processing.
    bool init(VulkanContext& context, PostProcess* post, VkDescriptorSetLayout frameSetLayout, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        uint32_t width = 0, height = 0;  // render resolution
        Vec3 cameraPosition;
        Vec3 renderOrigin;  // camera-relative rendering: the noise is sampled at render space + this (world)
        Mat4 viewProj;                   // without jitter
        float preExposure = 1.0f;
        float time = 0.0f;
        VkImageView weatherMap = VK_NULL_HANDLE;    // volumetric clouds' weather map texture
        VkImageView layerTexture = VK_NULL_HANDLE;  // the 2D layer's texture
        const VkDescriptorSet* frameSet = nullptr;  // read when the passes execute
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;      // what the passes read through the frame set (sky)
        RGBuffer skyHarmonics;                      // the sky's ambient light: the clouds dim it (invalid: no sky lighting)
        float cubeScale = 0.001f;                   // Sky::kCubeScale
    };
    // The clouds of this frame (before the opaque pass). False when there are none.
    bool record(const Inputs& in);
    // MEFrame.cloudShadow, cloudShadow2 (8 floats; zeros without cloud shadows).
    const float* frameData() const { return frameData_; }
    // The clouds on the sky (after the sky's background).
    void recordApply(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth);

    VkImageView shadowView(uint32_t target) const;  // frame set binding 15 (placeholder: no shadow)
    RGTexture shadowTexture() const { return frameShadow_; }

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
    };
    struct TargetState {
        Image clouds[2];
        uint32_t width = 0, height = 0;
        uint32_t current = 0;
        bool historyValid = false;
        Image shadow;
        bool shadowValid = false;
        bool shadowActive = false;
        Mat4 prevViewProj;
        float prevPreExposure = 0.0f;
        uint32_t frame = 0;
    };
    struct FrameResources {
        uint64_t frame = UINT64_MAX;
        std::vector<VkDescriptorPool> pools;
        size_t pool = 0;
    };

    bool createImage(Image& out, VkImageType type, VkFormat format, uint32_t x, uint32_t y, uint32_t z, VkImageUsageFlags usage);
    void destroyImage(Image& image);
    void destroyTarget(TargetState& t);
    bool generateNoise();
    void beginFrame(uint32_t frameIndex);
    VkDescriptorSet allocateSet(uint32_t frameIndex);
    VkDescriptorSet allocateSetFrom(VkDescriptorPool pool);
    void writeSet(VkDescriptorSet set, VkBuffer uniform, VkDeviceSize offset, VkImageView storage, VkImageView weather, VkImageView history,
                  VkImageView depth, VkBuffer harmonics = VK_NULL_HANDLE);
    VkPipeline applyPipeline(VkFormat color);

    VulkanContext* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler repeat_ = VK_NULL_HANDLE, clamp_ = VK_NULL_HANDLE;
    VkPipeline march_ = VK_NULL_HANDLE, shadows_ = VK_NULL_HANDLE, ambient_ = VK_NULL_HANDLE;
    std::unordered_map<uint32_t, VkPipeline> apply_;
    Image shape_, detail_;
    Image dummyShadow_, dummy2D_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[VulkanContext::kFramesInFlight];
    float frameData_[8] = {};
    RGTexture frameShadow_, frameClouds_;
    // this frame's apply pass
    VkBuffer applyUniform_ = VK_NULL_HANDLE;
    VkDeviceSize applyOffset_ = 0;
    VkImageView applyLayerTexture_ = VK_NULL_HANDLE;
    std::function<void(RGBuilder&)> reads_;
    const VkDescriptorSet* frameSet_ = nullptr;
    const size_t* frameOffset_ = nullptr;
    bool applyActive_ = false;
    bool ready_ = false;
};

}  // namespace me::render
