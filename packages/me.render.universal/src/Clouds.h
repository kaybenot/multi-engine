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
    // The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md).
    void prewarm(rhi::Format color) { applyPipeline(color); }
    static constexpr uint32_t kShapeSize = 64, kDetailSize = 32;
    static constexpr uint32_t kShadowSize = 256;
    static constexpr float kShadowExtent = 8000.0f;  // meters covered by the cloud shadow map

    // The placeholder shadow map is made even without post-processing.
    bool init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error);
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
        bool reset = false;  // a jump of the camera or the render origin: the last frame's clouds are of another place
        rhi::TextureView weatherMap = {};    // volumetric clouds' weather map texture
        rhi::TextureView layerTexture = {};  // the 2D layer's texture
        const rhi::ResourceSet* frameSet = nullptr;  // read when the passes execute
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

    rhi::TextureView shadowView(uint32_t target) const;  // frame set binding 15 (placeholder: no shadow)
    RGTexture shadowTexture() const { return frameShadow_; }
    // This frame's volumetric clouds, smaller than the picture (alpha: what they let through); invalid: none.
    RGTexture cloudsTexture() const { return frameClouds_; }

private:
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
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
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };

    bool createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, rhi::TextureUsage usage);
    void destroyImage(Image& image);
    void destroyTarget(TargetState& t);
    bool generateNoise();
    void beginFrame(uint32_t frameIndex);
    rhi::ResourceSet allocateSet(uint32_t frameIndex);
    rhi::ResourceSet allocateSetFrom(rhi::ResourceSetPool pool);
    void writeSet(rhi::ResourceSet set, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::TextureView weather, rhi::TextureView history,
                  rhi::TextureView depth, rhi::Buffer harmonics = {});
    rhi::Pipeline applyPipeline(rhi::Format color);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler repeat_ = {}, clamp_ = {};
    rhi::Pipeline march_ = {}, shadows_ = {}, ambient_ = {};
    std::unordered_map<uint32_t, rhi::Pipeline> apply_;
    Image shape_, detail_;
    Image dummyShadow_, dummy2D_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[rhi::Device::kFramesInFlight];
    float frameData_[8] = {};
    RGTexture frameShadow_, frameClouds_;
    // this frame's apply pass
    rhi::Buffer applyUniform_ = {};
    uint64_t applyOffset_ = 0;
    rhi::TextureView applyLayerTexture_ = {};
    std::function<void(RGBuilder&)> reads_;
    const rhi::ResourceSet* frameSet_ = nullptr;
    const size_t* frameOffset_ = nullptr;
    bool applyActive_ = false;
    bool ready_ = false;
};

}  // namespace me::render
