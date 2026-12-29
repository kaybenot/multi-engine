#pragma once
// The second layer of the scene renderer (me/render/SceneRenderer.h): shaders and the pipelines made of them.
// A shader is a CompiledShader (a shader graph's, a built-in one, a preview's) with its main pipeline and the
// other pipelines drawing needs of it, each made on first use and kept: variants for other targets and states
// (renderer features), the depth + normals prepass, the shadow caster. It knows the layouts every shader
// shares and how a missing pipeline is treated during gameplay; it knows nothing about materials or frames.
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/render/GpuResources.h"
#include "me/render/LeanPipelines.h"

namespace me {
class ShaderTrace;
}

namespace me::render {

class PipelineCache : public GpuResources {
public:
    static constexpr rhi::Format kColorFormat = rhi::Format::RGBA8Unorm;     // the output (sRGB-encoded values)
    static constexpr rhi::Format kHdrOutputFormat = rhi::Format::RGBA16Float;  // the output for an HDR display (the same, on above 1)
    static constexpr rhi::Format kHdrFormat = rhi::Format::RGBA16Float;  // the camera color while drawing (linear)
    static constexpr rhi::Format kDepthFormat = rhi::Format::D32Float;

    // A shader that is not an asset (shader graph / material previews): created from a CompiledShader that has
    // not been written to disk. (MaterialSystem::destroyShader takes it away again.)
    ShaderHandle createShader(const CompiledShader& shader, std::string* error = nullptr);
    /// Whether the shader's main pipeline is compiled (pipelines made inside an rhi::AsyncPipelines scope
    /// compile on the pipeline threads). True for the default shader and for a handle that is no shader.
    bool shaderReady(ShaderHandle shader) const {
        return shader == 0 || shader >= shaders_.size() || rhi::pipelineReady(shaders_[shader].pipeline);
    }

    // ---- for renderer features and other code that records into this renderer's passes
    rhi::PipelineLayout pipelineLayout() const { return layout_; }

    /// A pipeline of a shader asset in a form that survives restarts (ProjectSettings/PipelineKeys.txt):
    /// what the warm-up replays for variants that cannot be known from the settings alone.
    struct PipelineRecipe {
        enum class Kind : uint8_t { Main, Variant, Prepass, Shadow };
        uint64_t shader = 0;  ///< the shader graph asset
        Kind kind = Kind::Main;
        rhi::Format color = rhi::Format::Undefined, depth = rhi::Format::Undefined;
        int depthTest = -1, depthWrite = -1, cull = -1;
        uint32_t samples = 1;
        bool operator==(const PipelineRecipe&) const = default;
    };
    /// One line: "<shader id> main|variant|prepass|shadow <color> <depth> <depthTest> <depthWrite> <cull> <samples>".
    static std::string recipeText(const PipelineRecipe& recipe);
    static bool parseRecipe(std::string_view line, PipelineRecipe& out);
    /// Called with the recipe of every material pipeline made while the device is in
    /// rhi::PipelinePhase::Gameplay (the editor's Play mode records them for the warm-up).
    void setRecipeRecorder(std::function<void(const PipelineRecipe&)> recorder) { recipeRecorder_ = std::move(recorder); }

    /// What happens when a material's pipeline is missing during gameplay (the project's default;
    /// materials can override it, .mat "missingPipeline"). Visual effects always skip until ready.
    void setMissingPipelinePolicy(MissingPipelinePolicy policy) { missingPolicy_ = policy; }
    MissingPipelinePolicy missingPipelinePolicy() const { return missingPolicy_; }

    /// The smaller pipelines of views that lack light probes, decals, ... (docs/design/lean-pipelines.md).
    LeanPipelines& leanPipelines() { return lean_; }
    const LeanPipelines& leanPipelines() const { return lean_; }

protected:
    PipelineCache() = default;
    ~PipelineCache() = default;

    // What the pipelines depend on that the frame decides (the layer above answers).
    virtual rhi::PipelineLayout particlePipelineLayout() const = 0;  // of the extension that draws particles ({}: there is none)
    virtual rhi::Format shadowMapFormat() const = 0;                // the depth format of the shadow maps
    virtual AntiAliasing antiAliasing() const = 0;                  // of the quality level (MSAA sample count)

    // A pipeline of a shader for other targets / states than the scene's (renderer features).
    struct PipelineVariant {
        rhi::Format color = rhi::Format::Undefined;
        rhi::Format depth = rhi::Format::Undefined;
        int depthTest = -1, depthWrite = -1, cull = -1;
        uint32_t samples = 1;
        rhi::Pipeline pipeline = {};
        bool failed = false;
    };
    struct GpuShader {
        std::shared_ptr<const CompiledShader> meta;
        rhi::Pipeline pipeline = {};
        std::vector<PipelineVariant> variants;
        const char* vsEntry = "vsMain";
        const char* psEntry = "psMain";
        rhi::Pipeline shadowPipeline = {};  // depth-only, created on first use
        rhi::Format shadowFormat = rhi::Format::Undefined; // the depth format it was made for
        bool shadowFailed = false;
        rhi::Pipeline prepassPipeline[4] = {};  // depth + normals prepass (1, 2, 4, 8 samples), created on first use
        bool prepassFailed[4] = {};
        rhi::Pipeline depthPipeline[4] = {};    // depth alone, before the opaque pass (depthPipelineFor)
        bool depthFailed[4] = {};
        rhi::Pipeline lightPipeline[4] = {};    // the pass Surface Lights, per sample count, created on first use
        bool lightFailed[4] = {};
        // the G-buffer of a lighting path (LightingPath.h): the shader's psGBuffer into these targets, made on first use
        rhi::Pipeline gbufferPipeline[4] = {};    // per sample count: 1, 2, 4, 8
        std::vector<rhi::Format> gbufferFormats;  // what it was made for (other formats: made again)
        bool gbufferFailed = false;
        LeanForms lean;                      // of the main pipeline, the variants and the G-buffer
        uint32_t features = UINT32_MAX, gbufferFeatures = UINT32_MAX;  // shaderFeatures() of the stages, UINT32_MAX: not asked yet
        uint64_t asset = 0;  // 0: built-in or transient
        bool alive = false;
        ShaderHandle flat = 0;  // the same without the silhouettes of its relief (flatFormOf), made on first use
        // its fragment stage for the CPU, made when first asked for (MaterialSystem::surfaceUv); nullptr then: it has none
        std::shared_ptr<const ShaderTrace> trace;
        bool traced = false;
        uint32_t namedLevels = 0;  // with `traced`: a bit per texture slot it reads at a level of its own choice (SampleLevel, Load)
    };
    // Pipeline creation: what the pipeline draws into and how.
    struct PipelineDesc {
        rhi::ShaderModule vs = {}, ps = {};
        const char* vsEntry = "vsMain";
        const char* psEntry = "psMain";
        bool meshes = true;                       // mesh + instance vertex input (false: SV_VertexID only)
        ShaderRenderState state;
        rhi::Format color = kHdrFormat;              // UNDEFINED: no color target
        std::span<const rhi::Format> colors;         // several color targets (a G-buffer): used instead of `color`, no blending
        rhi::Format depth = kDepthFormat;            // UNDEFINED: no depth target
        bool shadow = false;                      // shadow caster: depth clamp, LESS_OR_EQUAL, writes depth
        int depthTest = -1, depthWrite = -1, cull = -1;  // overrides of state
        uint32_t samples = 1;                     // MSAA sample count of the targets
        uint8_t vertexSource = 0;                 // ShaderVertexSource: particles use the effects' pipeline layout
        std::string name;                         // debugging tools
        uint64_t asset = 0;                       // the shader asset it comes from
        rhi::PipelineMode mode = rhi::PipelineMode::Default;  // Background: compiled on the pipeline threads
    };
    rhi::Pipeline createPipeline(const PipelineDesc& desc);
    // From a shader's stages, without some of their features (ShaderFeature).
    rhi::Pipeline createVariant(const GpuShader& shader, const PipelineVariant& targets, rhi::PipelineMode mode, uint32_t without);
    rhi::Pipeline createGBuffer(const GpuShader& shader, std::span<const rhi::Format> colors, uint32_t samples, rhi::PipelineMode mode, uint32_t without);
    // shadowFormat != UNDEFINED: a depth-only shadow caster pipeline (ps may be null).
    static constexpr ShaderHandle kNoShader = UINT32_MAX;
    // handle: the shader the pipeline is for (its entry point names), kNoShader = vsMain / psMain
    rhi::Pipeline createShaderPipeline(const CompiledShader& shader, std::string* error, ShaderHandle handle = kNoShader, uint64_t asset = 0,
                                       bool background = false);
    // The form of a shader without the silhouettes of its relief (ShaderRenderState::silhouettes, docs/design/parallax-relief.md): it cuts no
    // pixels for them, so it is drawn like any other surface. The shader itself when it has none, or its form cannot be made.
    ShaderHandle flatFormOf(ShaderHandle shader, bool background = false);
    rhi::Pipeline shadowPipelineFor(ShaderHandle shader, bool background = false);
    rhi::Pipeline prepassPipelineFor(ShaderHandle shader, uint32_t samples = 1, bool background = false);
    // The same without the normals, for a view without the effects that read them. None for materials that do not write depth.
    rhi::Pipeline depthPipelineFor(ShaderHandle shader, uint32_t samples = 1, bool background = false);
    // The pass Surface Lights (shaders/surfacelight.slang): over the finished depth.
    rhi::Pipeline surfaceLightPipelineFor(ShaderHandle shader, uint32_t samples = 1, bool background = false);
    // The G-buffer stage of a shader into these color targets + kDepthFormat (LightingPath.h). None for shaders
    // gbufferEligible() refuses.
    rhi::Pipeline gbufferPipelineFor(ShaderHandle shader, std::span<const rhi::Format> colors, uint32_t samples, bool background = false);
    // The pipeline to draw this view with (LeanPipelines): what the getters below return, or its lean form.
    rhi::Pipeline leanVariantFor(ShaderHandle shader, rhi::Pipeline full, const PipelineVariant& targets);
    rhi::Pipeline leanGBufferFor(ShaderHandle shader, rhi::Pipeline full, std::span<const rhi::Format> colors, uint32_t samples);
    // pipelineFor() of a shader (variants)
    rhi::Pipeline variantFor(ShaderHandle shader, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples,
                             bool background = false);
    void recordRecipe(const GpuShader& shader, PipelineRecipe::Kind kind, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull,
                      uint32_t samples);
    // MSAA samples this frame may use (the quality level clamped to what the device supports), 1 = off.
    uint32_t msaaSamples() const;
    void destroyShadowPipelines();
    // The shader of a shader graph asset (compiled on first use; 0 with `error` when it cannot be).
    ShaderHandle shaderFor(uint64_t assetId, std::string* error, bool background = false);

    rhi::PipelineLayout layout_ = {};
    rhi::ResourceSetLayout frameSetLayout_ = {};
    rhi::ResourceSetLayout textureSetLayout_ = {};
    rhi::ResourceSetLayout inputSetLayout_ = {};  // set 2: pass inputs
    std::vector<uint32_t> defaultVS_, defaultPS_;  // SPIR-V of the default shader
    std::vector<uint32_t> prepassSpirv_;  // prepass.psPrepass: the normals of the depth prepass
    std::vector<uint32_t> surfaceLightSpirv_;  // surfacelight.psSurfaceLight
    static constexpr rhi::Format kSurfaceLightFormat = rhi::Format::RGBA16Uint;
    bool depthClamp_ = false;
    uint32_t msaaSupported_ = 1;  // sample counts (bit n: 2^n samples) of color + depth targets, sampled
    ShaderHandle errorShader_ = 0;
    std::vector<GpuShader> shaders_;                     // index = ShaderHandle (0 = default)
    std::unordered_map<uint64_t, ShaderHandle> shadersByAsset_;
    std::function<void(const PipelineRecipe&)> recipeRecorder_;
    MissingPipelinePolicy missingPolicy_ = MissingPipelinePolicy::Wait;
    LeanPipelines lean_;
};

}  // namespace me::render
