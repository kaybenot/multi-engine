#include "ProbeScreen.h"

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {
constexpr rhi::Format kFormat = rhi::Format::RGBA16Float;
}

void ProbeScreen::init(rhi::Device& device, ScreenEffects* effects, rhi::ResourceSetLayout frameSetLayout) {
    device_ = &device;
    effects_ = effects;
    if (!effects_ || !frameSetLayout || !effects_->screenSetLayout() || device.caps().tier != rhi::Tier::Full) return;
    const rhi::ResourceSetLayout sets[2] = {frameSetLayout, effects_->screenSetLayout()};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    const rhi::ShaderModule shader = effects_->shaderModule("probescreen.csProbeScreen");
    if (shader && layout_) pipeline_ = device.createComputePipeline(rhi::ComputePipelineDesc{shader, "csProbeScreen", layout_, "Light probes on the screen"});
    if (!pipeline_) logWarn("light probes are asked by every pixel (probescreen.csProbeScreen)");
}

void ProbeScreen::destroy(Image& image) {
    if (image.view) device_->destroyView(image.view);
    if (image.image) device_->destroyTexture(image.image);
    image = {};
}

void ProbeScreen::dropTarget(uint32_t target) {
    const auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroy(it->second);
    targets_.erase(it);
}

void ProbeScreen::shutdown() {
    if (!device_) return;
    for (auto& [id, image] : targets_) destroy(image);
    targets_.clear();
    if (pipeline_) device_->destroyPipeline(pipeline_);
    if (layout_) device_->destroyPipelineLayout(layout_);
    pipeline_ = {};
    layout_ = {};
    effects_ = nullptr;
    device_ = nullptr;
}

rhi::TextureView ProbeScreen::view(uint32_t target) const {
    const auto it = targets_.find(target);
    return it != targets_.end() ? it->second.view : rhi::TextureView{};
}

void ProbeScreen::record(const Inputs& in) {
    frame_ = {};
    if (!pipeline_ || !in.graph || !in.depth || !in.normals || !in.frameSet || !in.frameOffset) return;
    ME_PROFILE_SCOPE("Render: light probes on the screen");
    RenderGraph& g = *in.graph;
    const RGTextureDesc full = g.desc(in.depth);
    const uint32_t width = (full.width + 1) / 2, height = (full.height + 1) / 2;
    Image& image = targets_[in.target];
    if (image.width != width || image.height != height) {
        destroy(image);
        rhi::TextureDesc td;
        td.name = "Light Probes on the Screen";
        td.format = kFormat;
        td.width = width * 2;  // four parts beside each other, and four more below them
        td.height = height * 4;
        td.mips = td.layers = 1;
        td.usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
        rhi::ViewDesc vd;
        vd.format = kFormat;
        if (!(image.image = device_->createTexture(td)) || !(image.view = device_->createView(image.image, vd))) {
            destroy(image);
            return;
        }
        image.width = width;
        image.height = height;
    }
    RGImportedTexture s;
    s.image = image.image;
    s.view = image.view;
    s.layout = rhi::Layout::Undefined;  // (made anew in every frame)
    s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    s.finalLayout = rhi::Layout::ShaderReadOnly;
    s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    const RGTexture out = g.importTexture("Light Probes", {width * 2, height * 4, kFormat}, s);
    ScreenEffects* fx = effects_;
    g.addPass("Light Probes", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (in.reads) in.reads(b);
        b.read(in.depth);
        b.read(in.normals);
        b.write(out, RGUsage::StorageWrite);
        return [=, pipeline = pipeline_, layout = layout_, depth = in.depth, normals = in.normals, frameSet = in.frameSet, frameOffset = in.frameOffset,
                frameIndex = in.frameIndex](RGContext& c) {
            static const float kNothing[4] = {};
            ScreenEffects::ScreenBindings b;
            if (!fx->uploadParams(frameIndex, kNothing, sizeof(kNothing), b.uniform, b.uniformOffset)) return;
            b.uniformSize = sizeof(kNothing);
            b.textures[0] = c.view(depth);
            b.textures[1] = c.view(normals);
            b.storage[0] = c.view(out);
            const rhi::ResourceSet set = fx->screenSet(frameIndex, b);
            if (!set || !*frameSet) return;
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            const rhi::ResourceSet sets[2] = {*frameSet, set};
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.dispatch((width + 7) / 8, (height + 7) / 8, 1);
        };
    });
    frame_ = out;
}

}  // namespace me::render
