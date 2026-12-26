#include "me/render/Hdr.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "me/core/VirtualFiles.h"

namespace me::render {

namespace {

constexpr float kReferenceWhite = 203.0f;
constexpr float kUnknownPeak = 1000.0f;   // what most HDR10 pictures are made for
constexpr float kBrightest = 10000.0f;    // the end of PQ
constexpr uint32_t kSetsPerFrame = 16;

struct DisplayParams {  // of shaders/display.slang
    float output[4];
    float pattern[4];
    float square[4];
};

std::vector<uint32_t> readWords(const std::string& path) {
    auto f = vfs::open(path);  // loose, or in a game build's shader package
    if (!f) return {};
    const size_t size = static_cast<size_t>(f->size());
    std::vector<uint32_t> words((size + 3) / 4, 0u);
    f->read(0, words.data(), size);
    return words;
}

bool usable(float nits) { return std::isfinite(nits) && nits > 0.0f; }

}  // namespace

const char* hdrOutputName(HdrOutput output) {
    switch (output) {
        case HdrOutput::Auto: return "auto";
        case HdrOutput::Hdr10: return "hdr10";
        case HdrOutput::ScRgb: return "scrgb";
        case HdrOutput::Simulate: return "simulate";
        default: return "off";
    }
}

bool hdrOutputFromName(std::string_view name, HdrOutput& out) {
    if (name == "on") {
        out = HdrOutput::Auto;
        return true;
    }
    for (const HdrOutput o : {HdrOutput::Off, HdrOutput::Auto, HdrOutput::Hdr10, HdrOutput::ScRgb, HdrOutput::Simulate})
        if (name == hdrOutputName(o)) {
            out = o;
            return true;
        }
    return false;
}

HdrDisplay hdrDisplay(std::string_view videoDriver, HdrOutput encoding, bool enabled, float sdrWhiteLevel, float headroom) {
    HdrDisplay d;
    d.enabled = enabled && std::isfinite(headroom) && headroom > 1.0f;
    // (without HDR there is no telling: the level ITU-R BT.2408 gives for white in HDR10)
    if (!d.enabled || videoDriver == "wayland") d.white = kReferenceWhite;
    else if (videoDriver == "cocoa") d.white = encoding == HdrOutput::Hdr10 ? 100.0f : 80.0f;
    else d.white = 80.0f * (usable(sdrWhiteLevel) ? sdrWhiteLevel : 1.0f);
    if (d.enabled) d.peak = d.white * headroom;
    return d;
}

void resolveHdr(const HdrRequest& request, const HdrDisplay& display, HdrState& state) {
    state.display = display;
    state.paperWhite = std::min(usable(request.paperWhite) ? request.paperWhite : usable(display.white) ? display.white : 80.0f, kBrightest);
    state.uiWhite = std::min(usable(request.uiWhite) ? request.uiWhite : state.paperWhite, kBrightest);
    const float peak = usable(request.peak) ? request.peak : usable(display.peak) ? display.peak : kUnknownPeak;
    state.peak = std::clamp(peak, state.paperWhite, kBrightest);
    state.pattern = request.pattern;
}

float pqFromNits(float nits) {
    constexpr float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    const float y = std::pow(std::clamp(nits / kBrightest, 0.0f, 1.0f), m1);
    return std::pow((c1 + c2 * y) / (1.0f + c3 * y), m2);
}

float nitsFromPq(float signal) {
    constexpr float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
    const float p = std::pow(std::clamp(signal, 0.0f, 1.0f), 1.0f / m2);
    return kBrightest * std::pow(std::max(p - c1, 0.0f) / (c2 - c3 * p), 1.0f / m1);
}

// ================================================================================ the pass

bool DisplayPass::init(rhi::Device& device, const std::string& shaderDirectory, std::string* error) {
    shutdown();
    const std::string suffix = rhi::shaderFileSuffix(device.caps());
    const std::vector<uint32_t> vs = readWords(shaderDirectory + "/display.vsDisplay" + suffix);
    const std::vector<uint32_t> ps = readWords(shaderDirectory + "/display.psDisplay" + suffix);
    if (vs.empty() || ps.empty()) {
        if (error) *error = "the shader display.psDisplay" + suffix + " is missing";
        return false;
    }
    device_ = &device;
    vertex_ = device.createShader({vs, {}}, "vsDisplay");
    fragment_ = device.createShader({ps, {}}, "psDisplay");
    rhi::SamplerDesc sd;
    sd.magFilter = sd.minFilter = rhi::Filter::Nearest;
    sd.mipmapMode = rhi::MipmapMode::Nearest;
    sd.addressU = sd.addressV = sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.maxLod = 0.0f;
    sampler_ = device.createSampler(sd);
    const rhi::ResourceBinding binding{0, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, sampler_};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(&binding, 1), "Display");
    const rhi::PushConstantRange push{rhi::shader_stage::Fragment, 0, sizeof(DisplayParams)};
    rhi::PipelineLayoutDesc pl;
    pl.sets = std::span<const rhi::ResourceSetLayout>(&setLayout_, 1);
    pl.pushConstants = std::span<const rhi::PushConstantRange>(&push, 1);
    pl.name = "Display";
    layout_ = device.createPipelineLayout(pl);
    const rhi::PoolSize size{rhi::ResourceType::CombinedTextureSampler, kSetsPerFrame};
    bool pools = true;
    for (uint32_t i = 0; i < kFrames; ++i) {
        pools_[i] = device.createSetPool(kSetsPerFrame, std::span<const rhi::PoolSize>(&size, 1), false);
        pools = pools && pools_[i];
        frames_[i] = UINT64_MAX;
        used_[i] = 0;
    }
    if (!vertex_ || !fragment_ || !layout_ || !pools) {
        if (error) *error = "the pass for the display could not be made";
        shutdown();
        return false;
    }
    return true;
}

void DisplayPass::shutdown() {
    if (!device_) return;
    rhi::Device& d = *device_;
    for (Made& m : made_) {
        if (m.pipeline) d.destroyPipeline(m.pipeline);
        m = {};
    }
    for (rhi::ResourceSetPool& pool : pools_) {
        if (pool) d.destroySetPool(pool);
        pool = {};
    }
    if (layout_) d.destroyPipelineLayout(layout_);
    if (setLayout_) d.destroySetLayout(setLayout_);
    if (sampler_) d.destroySampler(sampler_);
    if (vertex_) d.destroyShader(vertex_);
    if (fragment_) d.destroyShader(fragment_);
    layout_ = {};
    setLayout_ = {};
    sampler_ = {};
    vertex_ = fragment_ = {};
    device_ = nullptr;
}

bool DisplayPass::prepare(rhi::Format format) {
    if (!device_) return false;
    Made* free = nullptr;
    for (Made& m : made_) {
        if (m.format == format) return static_cast<bool>(m.pipeline);
        if (m.format == rhi::Format::Undefined && !free) free = &m;
    }
    if (!free) return false;  // (there are three encodings)
    rhi::GraphicsPipelineDesc pd;
    pd.vertex = vertex_;
    pd.vertexEntry = "vsDisplay";
    pd.fragment = fragment_;
    pd.fragmentEntry = "psDisplay";
    pd.layout = layout_;
    const rhi::BlendState blend;
    pd.blend = std::span<const rhi::BlendState>(&blend, 1);
    pd.colorFormats = std::span<const rhi::Format>(&format, 1);
    pd.name = "Display";
    free->format = format;
    free->pipeline = device_->createGraphicsPipeline(pd);
    return static_cast<bool>(free->pipeline);
}

rhi::ResourceSet DisplayPass::set(rhi::TextureView source) {
    const uint64_t frame = device_->frameNumber();
    const uint32_t slot = static_cast<uint32_t>(frame % kFrames);
    if (frames_[slot] != frame) {
        device_->resetSetPool(pools_[slot]);
        frames_[slot] = frame;
        used_[slot] = 0;
    }
    if (used_[slot] >= kSetsPerFrame) return {};
    ++used_[slot];
    const rhi::ResourceSet set = device_->allocateSet(pools_[slot], setLayout_);
    if (!set) return {};
    const rhi::ResourceWrite write = rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, source, rhi::Layout::ShaderReadOnly);
    device_->updateSet(set, std::span<const rhi::ResourceWrite>(&write, 1));
    return set;
}

bool DisplayPass::draw(rhi::CommandList& cmd, rhi::TextureView source, rhi::Format format, uint32_t width, uint32_t height, const HdrState& state,
                       bool pattern) {
    if (!prepare(format)) return false;
    rhi::Pipeline pipeline;
    for (const Made& m : made_)
        if (m.format == format) pipeline = m.pipeline;
    const rhi::ResourceSet resources = set(source);
    if (!resources) return false;
    DisplayParams p{};
    p.output[0] = state.uiWhite;
    p.output[1] = state.output == HdrOutput::Hdr10 ? 1.0f : state.output == HdrOutput::ScRgb ? 2.0f : 0.0f;
    p.output[2] = state.output == HdrOutput::Hdr10 ? 1.0f / 1023.0f : 1.0f / 255.0f;
    p.output[3] = kBrightest;
    if (pattern && state.pattern.on) {
        const float w = static_cast<float>(width), h = static_cast<float>(height);
        p.pattern[0] = state.pattern.x * w;
        p.pattern[1] = state.pattern.y * h;
        p.pattern[2] = std::max(state.pattern.width * w, 0.0f);
        p.pattern[3] = std::max(state.pattern.height * h, 0.0f);
        p.square[0] = state.peak;
    }
    const rhi::Viewport viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const rhi::Rect scissor{0, 0, width, height};
    cmd.setViewport(viewport);
    cmd.setScissor(scissor);
    cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&resources, 1));
    cmd.pushConstants(layout_, rhi::shader_stage::Fragment, 0, sizeof p, &p);
    cmd.draw(3, 1, 0, 0);
    return true;
}

bool DisplayPass::record(rhi::CommandList& cmd, rhi::TextureView source, rhi::TextureView target, rhi::Format format, uint32_t width, uint32_t height,
                         const HdrState& state, bool pattern) {
    if (!prepare(format)) return false;
    rhi::RenderingInfo info;
    info.width = width;
    info.height = height;
    info.colorCount = 1;
    info.colors[0].view = target;
    info.colors[0].load = rhi::LoadOp::DontCare;
    info.colorFormats[0] = format;
    cmd.beginRendering(info);
    const bool drawn = draw(cmd, source, format, width, height, state, pattern);
    cmd.endRendering();
    return drawn;
}

}  // namespace me::render
