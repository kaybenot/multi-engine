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
#include "me/render/LeanPipelines.h"
#include "me/render/RenderGraph.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class PostProcess {
public:
    PostProcess() = default;
    ~PostProcess();
    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    bool init(rhi::Device& context, const std::string& shaderDirectory, LeanPipelines& lean, std::string* error);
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
        // for an HDR display (me/render/Hdr.h; 0: an SDR picture): the brightest value the tonemapper may give, relative
        // to paper white, and what the encoded picture is multiplied by (its values go on above 1)
        float hdrHeadroom = 0.0f;
        float hdrScale = 1.0f;
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        float preExposure = 1.0f;
        float deltaTime = 0.0f;
        float time = 0.0f;
        rhi::TextureView dirtTexture = {};  // lens dirt (an asset texture, SHADER_READ_ONLY)
        RGTexture glow;              // recordTemporalGlow's (none without temporal anti-aliasing)
        bool resetExposure = false;  // the picture jumped: automatic exposure takes this frame's target as is
    };
    // Adds the passes. Returns false (and adds nothing) when post-processing is unavailable.
    // FXAA / SMAA (quality->antiAliasing) run at the end when the destination is encoded.
    bool record(const Inputs& in);
    // Linear image -> sRGB-encoded destination (after features that ran after post-processing),
    // with FXAA / SMAA when asked for.
    void recordEncode(RenderGraph& graph, uint32_t frameIndex, RGTexture source, RGTexture destination, AntiAliasing aa = AntiAliasing::None,
                      float hdrHeadroom = 0.0f, float hdrScale = 1.0f);

    // ---- temporal anti-aliasing
    static constexpr uint32_t kTemporalPhases = 8;  // sub-pixel offsets until they repeat (csTaa keeps what each showed)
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
        uint32_t phase = 0;              // which of the kTemporalPhases offsets it is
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
    // Right after recordTemporal: the light of thin, very bright things that `resolved` lacks, for bloom (Inputs::glow), at the
    // size bloom starts with. Nothing when this view has no bloom.
    RGTexture recordTemporalGlow(const TemporalInputs& in, RGTexture resolved, const EnvironmentSettings& env, const QualityLevel& quality);
    // A render target went away: its exposure history and LUT too.
    void dropTarget(uint32_t target);

    // ---- for the other passes built on the same descriptor layout (Sky.cpp, Fog.cpp, ...)
    // The pipeline to draw this view with: `full`, or its lean form (LeanPipelines). `entry`: the shader whose features it has,
    // make(without, mode): the same pipeline of module(entry, without).
    template <class Make>
    rhi::Pipeline lean(LeanForms& forms, rhi::Pipeline full, const char* entry, Make&& make) {
        return full && lean_->missing() ? forms.pick(*lean_, full, features(entry), make) : full;
    }
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        size_t size = 0;
    };
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
private:
    friend class Sky;
public:
    // The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md): the uber and
    // anti-aliasing passes into `output`, temporal AA, the sky's tables (shared kernels).
    void prewarm(AntiAliasing aa, rhi::Format output, rhi::Format hdr);
private:
    friend class Fog;
    friend class Clouds;
    friend class Water;
    friend class TerrainRenderer;
    friend class GrassRenderer;
    friend class ImpostorRenderer;
    friend class ScreenEffects;
    friend class ReflectionProbes;
    friend class Decals;
    friend class LensLight;
    struct TargetState {
        Buffer exposure;                                   // GPU: float4 (exposure, EV100, -, valid)
        Buffer readback[rhi::Device::kFramesInFlight];   // host copies of it
        bool readbackWritten[rhi::Device::kFramesInFlight] = {};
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
        Buffer cycle;                                      // what every pixel showed in the last kTemporalPhases frames (taa.slang)
        float cycleExposure[kTemporalPhases] = {};         // their pre-exposures
        // what bloom gets of thin bright things (taa.slang, csTaaGlow): two images, written in turn
        Image glow[2];
        uint32_t glowWidth = 0, glowHeight = 0;
        uint32_t glowIndex = 0;                            // the one written last
        uint32_t glowAge = 0;                              // resolves since then (0 = never written)
        float glowExposure = 0.0f;
        RGTexture glowOf;                                  // the resolved picture it was made for (this frame's graph)
    };
    struct FrameResources {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        std::vector<Buffer> uniforms;  // chunks of PostParams
        size_t chunk = 0, used = 0;
    };

    bool createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible, bool readback = false);
    void destroyBuffer(Buffer& b);
    bool createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, uint32_t width, uint32_t height);
    void destroyImage(Image& image);
    void beginFrame(uint32_t frameIndex);
    rhi::ResourceSet allocateSet(uint32_t frameIndex);
    // a copy of `data` in this frame's uniform memory: buffer + offset
    bool uploadParams(uint32_t frameIndex, const void* data, size_t bytes, rhi::Buffer& buffer, uint64_t& offset);
    // depthFormat: a depth target written from SV_Depth (test ALWAYS); writeColor false: the color
    // target is only cleared / kept (a depth-only shader)
    rhi::Pipeline graphicsPipeline(const std::string& entry, rhi::Format format, rhi::Format depthFormat = rhi::Format::Undefined, bool writeColor = true);
    rhi::Pipeline computePipeline(const std::string& entry);
    rhi::ShaderModule module(const std::string& entry, uint32_t without = 0);  // "post.psUber", "taa.csTaa"; without: ShaderFeature
    uint32_t features(const std::string& entry);  // shaderFeatures() of a shader
    // FXAA / SMAA from an sRGB-encoded image into the destination.
    void recordPostAA(RenderGraph& g, uint32_t frameIndex, AntiAliasing aa, RGTexture source, RGTexture destination);

    struct SetBindings {
        rhi::Buffer uniform = {};
        uint64_t uniformOffset = 0;
        uint64_t uniformSize = 0;    // 0 = sizeof(PostParams)
        rhi::TextureView textures[4] = {};    // {}: a 1x1 placeholder
        rhi::Layout layouts[4] = {};   // 0 = SHADER_READ_ONLY_OPTIMAL (GENERAL for images also written in the pass)
        rhi::TextureView storage = {};
        rhi::Buffer histogram = {};
        rhi::Buffer exposure = {};
    };
    void writeSet(rhi::ResourceSet set, const SetBindings& b);

    rhi::Device* ctx_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler linear_ = {};
    std::string shaderDirectory_;
    std::unordered_map<std::string, rhi::ShaderModule> modules_;
    std::unordered_map<std::string, uint32_t> features_;
    LeanPipelines* lean_ = nullptr;  // the renderer's
    std::unordered_map<std::string, rhi::Pipeline> compute_;
    rhi::Pipeline histogram_ = {}, exposure_ = {}, bloomDown_ = {}, bloomUp_ = {},
               lut_ = {};
    std::unordered_map<std::string, rhi::Pipeline> graphics_;  // entry + format -> pipeline
    Image dummySampled_, dummyStorage_;
    Buffer dummyBuffer_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[rhi::Device::kFramesInFlight];
    size_t uniformAlignment_ = 256;
    bool ready_ = false;
};

}  // namespace me::render
