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

#include "me/core/Math.h"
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
        bool resetExposure = false;  // the picture jumped: automatic exposure takes this frame's target as is
    };
    // Adds the passes. Returns false (and adds nothing) when post-processing is unavailable.
    // FXAA / SMAA (quality->antiAliasing) run at the end when the destination is encoded.
    bool record(const Inputs& in);
    // Linear image -> sRGB-encoded destination (after features that ran after post-processing),
    // with FXAA / SMAA when asked for.
    void recordEncode(RenderGraph& graph, uint32_t frameIndex, RGTexture source, RGTexture destination, AntiAliasing aa = AntiAliasing::None);

    // ---- temporal anti-aliasing
    struct TemporalInputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        RGTexture color, depth, motion;  // render resolution
        uint32_t outputWidth = 0, outputHeight = 0;
        Mat4 invViewProj;        // this frame, jittered
        Mat4 viewProj;           // this frame, without jitter
        Mat4 prevViewProj;       // last frame, without jitter
        float jitterX = 0, jitterY = 0;  // this frame's jitter in uv units
        float preExposure = 1.0f;
        float sharpness = 0.5f;
        bool reset = false;      // camera cut: no history
    };
    // Motion vectors of the camera (from the depth) into a new RG16F texture of the depth's size;
    // objects that moved are drawn over it afterwards (SceneRenderer).
    RGTexture recordCameraMotion(const TemporalInputs& in);
    // The resolve: this frame + the reprojected history -> a new HDR image of the output size
    // (which is also next frame's history). Returns an invalid handle when unavailable.
    RGTexture recordTemporal(const TemporalInputs& in);
    // A render target went away: its exposure history and LUT too.
    void dropTarget(uint32_t target);

    // ---- for the other passes built on the same descriptor layout (Sky.cpp, Fog.cpp, ...)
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
private:
    friend class Sky;
    friend class Fog;
    friend class Clouds;
    friend class Water;
    friend class TerrainRenderer;
    friend class ScreenEffects;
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
        // TAA: two history images, written in turn
        Image history[2];
        uint32_t historyWidth = 0, historyHeight = 0;
        uint32_t historyIndex = 0;                         // the one written last frame
        bool historyValid = false;
        float historyExposure = 0.0f;                      // pre-exposure of what it holds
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
    // depthFormat: a depth target written from SV_Depth (test ALWAYS); writeColor false: the color
    // target is only cleared / kept (a depth-only shader)
    VkPipeline graphicsPipeline(const std::string& entry, VkFormat format, VkFormat depthFormat = VK_FORMAT_UNDEFINED, bool writeColor = true);
    VkPipeline computePipeline(const std::string& entry);
    VkShaderModule module(const std::string& entry);  // "post.psUber", "taa.csTaa"
    // FXAA / SMAA from an sRGB-encoded image into the destination.
    void recordPostAA(RenderGraph& g, uint32_t frameIndex, AntiAliasing aa, RGTexture source, RGTexture destination);

    struct SetBindings {
        VkBuffer uniform = VK_NULL_HANDLE;
        VkDeviceSize uniformOffset = 0;
        VkDeviceSize uniformSize = 0;    // 0 = sizeof(PostParams)
        VkImageView textures[4] = {};    // VK_NULL_HANDLE: a 1x1 placeholder
        VkImageLayout layouts[4] = {};   // 0 = SHADER_READ_ONLY_OPTIMAL (GENERAL for images also written in the pass)
        VkImageView storage = VK_NULL_HANDLE;
        VkBuffer histogram = VK_NULL_HANDLE;
        VkBuffer exposure = VK_NULL_HANDLE;
    };
    void writeSet(VkDescriptorSet set, const SetBindings& b);

    VulkanContext* ctx_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler linear_ = VK_NULL_HANDLE;
    std::string shaderDirectory_;
    std::unordered_map<std::string, VkShaderModule> modules_;
    std::unordered_map<std::string, VkPipeline> compute_;
    VkPipeline histogram_ = VK_NULL_HANDLE, exposure_ = VK_NULL_HANDLE, bloomDown_ = VK_NULL_HANDLE, bloomUp_ = VK_NULL_HANDLE,
               lut_ = VK_NULL_HANDLE;
    std::unordered_map<std::string, VkPipeline> graphics_;  // entry + format -> pipeline
    Image dummySampled_, dummyStorage_;
    Buffer dummyBuffer_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[VulkanContext::kFramesInFlight];
    size_t uniformAlignment_ = 256;
    bool ready_ = false;
};

}  // namespace me::render
