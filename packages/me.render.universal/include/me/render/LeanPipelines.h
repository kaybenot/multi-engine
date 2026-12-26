#pragma once
// Lean pipelines (docs/design/lean-pipelines.md): the same shader without the code of features a view has none of. A
// graphics card sets registers aside for the longest way through a shader, so code that never runs slows every pixel down.
//
// The full pipeline of a shader draws every view and is made as always. For views that lack some of the features below, a
// second one is made from the same SPIR-V with these switched off (shaders/lib/me_core.slang: meUses...), in the background and
// one or two at a time; until it is compiled, and as soon as a feature appears, the full one draws. So nothing waits for it.
#include <cstdint>
#include <span>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::render {

/// What a shader may leave out. The bits are the constant_ids of me_core.slang from kFirstFeatureConstant on.
enum ShaderFeature : uint32_t {
    kFeatureProbes = 1u << 0,            ///< light probes
    kFeatureLightRecords = 1u << 1,      ///< objects with baked light (lightmaps, prefabs baked on their own)
    kFeatureDecals = 1u << 2,
    kFeatureLightPatterns = 1u << 3,     ///< cookies and light profiles
    kFeatureReflectionProbes = 1u << 4,
    kAllShaderFeatures = (1u << 5) - 1,
};
inline constexpr uint32_t kFirstFeatureConstant = 65;

/// The features this SPIR-V has code of that can be left out (0 for WGSL and for shaders without any).
uint32_t shaderFeatures(std::span<const uint32_t> code);
/// The same SPIR-V with these features switched off.
std::vector<uint32_t> withoutShaderFeatures(std::vector<uint32_t> code, uint32_t features);

/// When lean pipelines are made and used, for all of a renderer's shaders.
class LeanPipelines {
public:
    enum class Mode : uint8_t {
        Auto,    ///< in the background, for what a view has lacked for a while
        Off,
        Always,  ///< made at once, waiting for them (tests, measurements)
    };
    void setMode(Mode mode) { mode_ = mode; }
    Mode mode() const { return mode_; }

    /// A view begins that has only these features (ShaderFeature); endView() when its passes are recorded.
    void beginView(const rhi::Device& device, uint32_t features);
    void endView() { missing_ = 0; }
    /// What this view has none of (0 outside of views, and while no lean pipelines may be used).
    uint32_t missing() const { return missing_; }
    /// True when one more pipeline may be made now.
    bool take();

private:
    static constexpr uint32_t kSteadyViews = 30;  // so many views without a feature before pipelines are made without it
    static constexpr uint32_t kPerView = 2;       // so many pipelines are asked for at a time
    Mode mode_ = Mode::Auto;
    uint32_t missing_ = 0;
    uint32_t left_ = 0;
    uint8_t seen_[kAllShaderFeatures + 1] = {};  // views with exactly these features missing, up to kSteadyViews
};

/// The lean forms of the pipelines of one owner, by the full pipeline they stand in for.
class LeanForms {
public:
    /// The pipeline to draw with: `full`, or its lean form for this view. `features`: what the shader has (shaderFeatures);
    /// make(without, mode) creates the pipeline without these features.
    template <class Make>
    rhi::Pipeline pick(LeanPipelines& lean, rhi::Pipeline full, uint32_t features, Make&& make) {
        const uint32_t without = lean.missing() & features;
        if (without == 0 || !full) return full;
        for (const Form& f : forms_)
            if (f.full == full && f.without == without) return rhi::pipelineReady(f.pipeline) ? f.pipeline : full;
        if (!lean.take()) return full;
        const bool wait = lean.mode() == LeanPipelines::Mode::Always;
        const rhi::Pipeline made = make(without, wait ? rhi::PipelineMode::Immediate : rhi::PipelineMode::Background);
        forms_.push_back({full, made, without});  // (one that failed is kept too: not tried again)
        return rhi::pipelineReady(made) ? made : full;
    }
    /// The full pipeline is destroyed: its lean forms with it.
    void forget(rhi::Device& device, rhi::Pipeline full);
    void destroy(rhi::Device& device);

private:
    struct Form {
        rhi::Pipeline full, pipeline;
        uint32_t without = 0;
    };
    std::vector<Form> forms_;
};

}  // namespace me::render
