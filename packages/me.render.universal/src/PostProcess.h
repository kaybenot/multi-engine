#pragma once
// Post-processing of the camera's HDR image (shaders/post.slang): automatic exposure, bloom,
// color grading + tonemapping (a LUT baked only when its settings change) and one uber pass that
// writes the camera's output. Owned by SceneRenderer; its passes go into the frame's render graph
// between the BeforePostProcessing and AfterPostProcessing injection points.
//
// Exposure is measured on the GPU and read back a couple of frames later: the renderer draws the
// next frames pre-exposed with that value (lights multiplied by it, so 100000 lux fit in half
// floats), and the uber pass corrects by this frame's exposure / the pre-exposure.
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/RenderGraph.h"
#include "me/render/VulkanContext.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class PostProcess {
public:
    PostProcess() = default;
    ~PostProcess();
    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    bool init(VulkanContext& context, const std::string& shaderDirectory, std::string* error);
    void shutdown();

    // The exposure to draw this frame of a target with (lights are multiplied by it): exact for
    // the fixed modes, the last value read back from the GPU for automatic exposure.
    float preExposure(uint32_t target, const EnvironmentSettings& env, uint32_t frameIndex);

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        RGTexture hdr;               // the camera color (linear, pre-exposed)
        RGTexture destination;       // where the result goes
        bool encodeSRGB = true;      // destination stores sRGB-encoded values (the camera output)
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        float preExposure = 1.0f;
        float deltaTime = 0.0f;
        float time = 0.0f;
        VkImageView dirtTexture = VK_NULL_HANDLE;  // lens dirt (an asset texture, SHADER_READ_ONLY)
    };
    // Adds the passes. Returns false (and adds nothing) when post-processing is unavailable.
    bool record(const Inputs& in);
    // Linear image -> sRGB-encoded destination (after features that ran after post-processing).
    void recordEncode(RenderGraph& graph, uint32_t frameIndex, RGTexture source, RGTexture destination);
    // A render target went away: its exposure history and LUT too.
    void dropTarget(uint32_t target);

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        size_t size = 0;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
    };
    struct TargetState {
        Buffer exposure;                                   // GPU: float4 (exposure, EV100, -, valid)
        Buffer readback[VulkanContext::kFramesInFlight];   // host copies of it
        bool readbackWritten[VulkanContext::kFramesInFlight] = {};
        float lastExposure = 0.0f;                         // 0 = not known yet
        bool reset = true;                                 // the GPU buffer must be cleared first
        Image lut;
        uint32_t lutSize = 0;
        uint64_t lutHash = 0;
        bool lutValid = false;                             // baked and SHADER_READ_ONLY
    };
    struct FrameResources {
        uint64_t frame = UINT64_MAX;
        std::vector<VkDescriptorPool> pools;
        size_t pool = 0;
        std::vector<Buffer> uniforms;  // chunks of PostParams
        size_t chunk = 0, used = 0;
    };

    bool createBuffer(Buffer& out, size_t bytes, VkBufferUsageFlags usage, bool hostVisible, bool readback = false);
    void destroyBuffer(Buffer& b);
    bool createImage(Image& out, VkFormat format, VkImageUsageFlags usage, uint32_t width, uint32_t height);
    void destroyImage(Image& image);
    void beginFrame(uint32_t frameIndex);
    VkDescriptorSet allocateSet(uint32_t frameIndex);
    // a copy of `data` in this frame's uniform memory: buffer + offset
    bool uploadParams(uint32_t frameIndex, const void* data, size_t bytes, VkBuffer& buffer, VkDeviceSize& offset);
    VkPipeline graphicsPipeline(const char* entry, VkFormat format);

    struct SetBindings {
        VkBuffer uniform = VK_NULL_HANDLE;
        VkDeviceSize uniformOffset = 0;
        VkImageView textures[4] = {};    // VK_NULL_HANDLE: a 1x1 placeholder
        VkImageView storage = VK_NULL_HANDLE;
        VkBuffer histogram = VK_NULL_HANDLE;
        VkBuffer exposure = VK_NULL_HANDLE;
    };
    void writeSet(VkDescriptorSet set, const SetBindings& b);

    VulkanContext* ctx_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler linear_ = VK_NULL_HANDLE;
    VkShaderModule module_[8] = {};  // histogram, exposure, bloom down, bloom up, lut, vs, uber, encode
    VkPipeline histogram_ = VK_NULL_HANDLE, exposure_ = VK_NULL_HANDLE, bloomDown_ = VK_NULL_HANDLE, bloomUp_ = VK_NULL_HANDLE,
               lut_ = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> graphics_;  // (entry, format) -> pipeline
    Image dummySampled_, dummyStorage_;
    Buffer dummyBuffer_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[VulkanContext::kFramesInFlight];
    size_t uniformAlignment_ = 256;
    bool ready_ = false;
};

}  // namespace me::render
