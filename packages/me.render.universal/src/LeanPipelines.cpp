#include "me/render/LeanPipelines.h"

#include <algorithm>

#include "SceneRendererInternal.h"

namespace me::render {

uint32_t shaderFeatures(std::span<const uint32_t> code) {
    constexpr uint32_t kMagic = 0x07230203, kDecorate = 71, kFunction = 54, kSpecId = 1, kHeader = 5;
    if (code.size() < kHeader || code[0] != kMagic) return 0;
    uint32_t found = 0;
    for (size_t at = kHeader; at < code.size();) {
        const uint32_t words = code[at] >> 16, op = code[at] & 0xFFFF;
        if (words == 0 || at + words > code.size() || op == kFunction) break;
        if (op == kDecorate && words == 4 && code[at + 2] == kSpecId && code[at + 3] >= kFirstFeatureConstant && code[at + 3] < kFirstFeatureConstant + 32)
            found |= 1u << (code[at + 3] - kFirstFeatureConstant);
        at += words;
    }
    return found & kAllShaderFeatures;
}

std::vector<uint32_t> withoutShaderFeatures(std::vector<uint32_t> code, uint32_t features) {
    for (uint32_t bit = 0; (features >> bit) != 0; ++bit)
        if (features >> bit & 1u) code = scene_detail::withConstant(std::move(code), kFirstFeatureConstant + bit, false);
    return code;
}

void LeanPipelines::beginView(const rhi::Device& device, uint32_t features) {
    missing_ = 0;
    left_ = 0;
    if (mode_ == Mode::Off || device.caps().backend == rhi::Backend::WebGPU) return;
    missing_ = ~features & kAllShaderFeatures;
    if (mode_ == Mode::Always) return;
    // The ones in use come first: nothing is made while the game loads (its loading screen would wait) or while other
    // pipelines are being compiled, nor for features that are only gone for a moment.
    uint8_t& seen = seen_[missing_];
    if (seen < kSteadyViews) ++seen;
    if (seen >= kSteadyViews && device.caps().backgroundPipelines && device.pipelinePhase() != rhi::PipelinePhase::Loading &&
        device.pipelineStats().pending == 0)
        left_ = kPerView;
}

bool LeanPipelines::take() {
    if (mode_ == Mode::Always) return true;
    if (left_ == 0) return false;
    --left_;
    return true;
}

void LeanForms::forget(rhi::Device& device, rhi::Pipeline full) {
    std::erase_if(forms_, [&](const Form& f) {
        if (f.full != full) return false;
        if (f.pipeline) device.destroyPipeline(f.pipeline);
        return true;
    });
}

void LeanForms::destroy(rhi::Device& device) {
    for (const Form& f : forms_)
        if (f.pipeline) device.destroyPipeline(f.pipeline);
    forms_.clear();
}

}  // namespace me::render
