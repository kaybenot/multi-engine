#include "PostProcess.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/core/VirtualFiles.h"

namespace me::render {
namespace {

// Must match PostParams in shaders/post.slang (float4s only).
struct PostParams {
    float screen[4];
    float exposureA[4], exposureB[4], exposureC[4];
    float histogram[4];
    float bloomA[4], bloomB[4];
    float dirt[4];
    float grade0[4], grade1[4], grade2[4];
    float lift[4], gamma[4], gain[4];
    float smhShadows[4], smhMidtones[4], smhHighlights[4], smhRanges[4];
    float splitShadows[4], splitHighlights[4];
    float tonemap[4];
    float lutParams[4];
    float vignette0[4], vignette1[4];
    float lens[4];
    float grain[4];
    float output[4];
    float hdr[4];
};
static_assert(sizeof(PostParams) == 28 * 16);

struct PostPush {
    float a[4];
    float b[4];
};

constexpr uint32_t kBins = 128;
constexpr uint32_t kSetsPerPool = 32;
constexpr rhi::Format kHdrFormat = rhi::Format::RGBA16Float;

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

bool wantsBloom(const EnvironmentSettings& env, const QualityLevel& quality) { return quality.postProcessing && env.bloom.intensity > 0.0f; }
// The picture's size over that of the first downsample.
uint32_t bloomDivisor(const QualityLevel& quality) { return quality.highQualityBloom ? 2u : 4u; }

std::vector<uint32_t> readSpirv(const std::string& path) {
    auto file = vfs::open(path);  // loose, or in a game build's shader package
    if (!file) return {};
    const size_t size = static_cast<size_t>(file->size());
    if (size == 0) return {};
    // SPIR-V words, or WGSL text padded with zeros to whole words (rhi::ShaderCode)
    std::vector<uint32_t> words((size + 3) / 4, 0u);
    file->read(0, words.data(), size);
    return words;
}

float luma(const std::array<float, 4>& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }

// A trackball (rgb around 1, w offset) as a multiplier: the color's hue at constant brightness,
// scaled by 2^w.
void trackballMultiplier(const std::array<float, 4>& t, float out[4]) {
    const float l = std::max(luma(t), 1e-4f);
    for (int i = 0; i < 3; ++i) out[i] = std::max((1.0f + (t[static_cast<size_t>(i)] / l - 1.0f) * 0.5f) * std::exp2(t[3]), 0.0f);
    out[3] = 0;
}

// White balance as LMS coefficients (chromatic adaptation in LMS cone space).
void whiteBalanceCoefficients(float temperature, float tint, float out[4]) {
    const float t1 = temperature / 65.0f, t2 = tint / 65.0f;
    const float x = 0.31271f - t1 * (t1 < 0.0f ? 0.1f : 0.05f);
    const float y = 2.87f * x - 3.0f * x * x - 0.27509507f + t2 * 0.05f;
    auto xyToLms = [](float x, float y, float lms[3]) {
        const float Y = 1.0f, X = Y * x / y, Z = Y * (1.0f - x - y) / y;
        lms[0] = 0.7328f * X + 0.4296f * Y - 0.1624f * Z;
        lms[1] = -0.7036f * X + 1.6975f * Y + 0.0061f * Z;
        lms[2] = 0.0030f * X + 0.0136f * Y + 0.9834f * Z;
    };
    const float w1[3] = {0.949237f, 1.03542f, 1.08728f};  // D65
    float w2[3];
    xyToLms(x, y, w2);
    for (int i = 0; i < 3; ++i) out[i] = w1[i] / w2[i];
    out[3] = 0;
}

uint64_t hashBytes(const void* data, size_t n, uint64_t h = 1469598103934665603ull) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

float fixedExposure(const ExposureSettings& e) {
    const float ev = e.mode == static_cast<int32_t>(ExposureMode::PhysicalCamera) ? ev100FromCamera(e.aperture, e.shutterSpeed, e.iso) : e.fixedEV;
    return exposureFromEV100(ev - e.compensation);
}

}  // namespace

PostProcess::~PostProcess() = default;

// ================================================================================== resources

bool PostProcess::createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible, bool readback) {
    out.buffer = ctx_->createBuffer({bytes, usage, !hostVisible ? rhi::Memory::GpuOnly : readback ? rhi::Memory::Readback : rhi::Memory::Upload, name});
    if (!out.buffer) return false;
    out.mapped = ctx_->mapped(out.buffer);
    out.size = bytes;
    return true;
}

void PostProcess::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    ctx_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool PostProcess::createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, uint32_t width, uint32_t height) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.format = format;
    ici.width = width;
    ici.height = height;
    ici.mips = 1;
    ici.layers = 1;
    ici.usage = usage;
    out.image = ctx_->createTexture(ici);
    if (!out.image) return false;
    const rhi::Texture vciTexture = out.image;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Tex2D;
    vci.format = format;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = 1;
    return static_cast<bool>(out.view = ctx_->createView(vciTexture, vci));
}

void PostProcess::destroyImage(Image& image) {
    if (!image.image) return;
    Image old = image;
    image = Image{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

// ================================================================================== init

bool PostProcess::init(rhi::Device& context, const std::string& shaderDirectory, LeanPipelines& lean, std::string* error) {
    lean_ = &lean;
    ctx_ = &context;
    rhi::Device& device = *ctx_;
    uniformAlignment_ = std::max<size_t>(16, device.caps().uniformOffsetAlignment);

    rhi::SamplerDesc si;
    si.magFilter = si.minFilter = rhi::Filter::Linear;
    si.addressU = si.addressV = si.addressW = rhi::AddressMode::ClampToEdge;  // (mips: a panorama's, for the sky)
    if (!(linear_ = device.createSampler(si))) {
        if (error) *error = "vkCreateSampler (post-processing)";
        return false;
    }
    const rhi::ShaderStages stages = rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex;
    rhi::ResourceBinding b[8]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    for (uint32_t i = 1; i <= 4; ++i) b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, stages, linear_};
    b[5] = {5, rhi::ResourceType::StorageTexture, 1, stages, {}};
    b[6] = {6, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    b[7] = {7, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 8));
    if (!setLayout_) {
        if (error) *error = "vkCreateDescriptorSetLayout (post-processing)";
        return false;
    }
    rhi::PushConstantRange range{stages, 0, sizeof(PostPush)};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&setLayout_, 1), std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!layout_) {
        if (error) *error = "vkCreatePipelineLayout (post-processing)";
        return false;
    }

    shaderDirectory_ = shaderDirectory;
    histogram_ = computePipeline("post.csHistogram");
    exposure_ = computePipeline("post.csExposure");
    bloomDown_ = computePipeline("post.csBloomDown");
    bloomUp_ = computePipeline("post.csBloomUp");
    lut_ = computePipeline("post.csLut");
    if (!histogram_ || !exposure_ || !bloomDown_ || !bloomUp_ || !lut_ || !module("post.vsPost") || !module("post.psUber")) {
        if (error) *error = "post-processing shaders (post.*.spv)";
        return false;
    }

    // placeholders for unused bindings
    if (!createImage(dummySampled_, "Post: dummy sampled", kHdrFormat, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst, 1, 1) ||
        !createImage(dummyStorage_, "Post: dummy storage", kHdrFormat, rhi::texture_usage::Storage, 1, 1) ||
        !createBuffer(dummyBuffer_, "Post: dummy buffer", 1024, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, false)) {
        if (error) *error = "post-processing placeholders";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, dummySampled_.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                    rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
        const float black[4] = {0, 0, 0, 0};
        cmd.clearColor(dummySampled_.image, rhi::Layout::TransferDst, black, 0, 1, 0, 1);
        rhi::imageBarrier(cmd, dummySampled_.image, rhi::aspect::Color, rhi::Layout::TransferDst,
                                    rhi::Layout::ShaderReadOnly, rhi::stage::Clear, rhi::access::TransferWrite,
                                    rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
        rhi::imageBarrier(cmd, dummyStorage_.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::General,
                                    rhi::stage::None, 0, rhi::stage::AllCommands,
                                    rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite);
        cmd.fillBuffer(dummyBuffer_.buffer, 0, UINT64_MAX, 0);
    });
    ready_ = true;
    return true;
}

void PostProcess::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (auto& [id, t] : targets_) {
        destroyBuffer(t.exposure);
        for (Buffer& r : t.readback) destroyBuffer(r);
        destroyImage(t.lut);
        for (Image& h : t.history) destroyImage(h);
        destroyBuffer(t.cycle);
        for (Image& glow : t.glow) destroyImage(glow);
    }
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        f.pools.clear();
        for (Buffer& b : f.uniforms) destroyBuffer(b);
        f.uniforms.clear();
    }
    destroyImage(dummySampled_);
    destroyImage(dummyStorage_);
    destroyBuffer(dummyBuffer_);
    for (auto& [key, p] : graphics_)
        if (p) device.destroyPipeline(p);
    graphics_.clear();
    for (auto& [key, p] : compute_)
        if (p) device.destroyPipeline(p);
    compute_.clear();
    histogram_ = exposure_ = bloomDown_ = bloomUp_ = lut_ = {};
    for (auto& [key, m] : modules_)
        if (m) device.destroyShader(m);
    modules_.clear();
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    if (linear_) device.destroySampler(linear_);
    layout_ = {};
    setLayout_ = {};
    linear_ = {};
    ready_ = false;
}

void PostProcess::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyBuffer(it->second.exposure);
    for (Buffer& r : it->second.readback) destroyBuffer(r);
    destroyImage(it->second.lut);
    for (Image& h : it->second.history) destroyImage(h);
    destroyBuffer(it->second.cycle);
    for (Image& glow : it->second.glow) destroyImage(glow);
    targets_.erase(it);
}

void PostProcess::prewarm(AntiAliasing aa, rhi::Format output, rhi::Format hdr) {
    graphicsPipeline("post.psUber", output);
    graphicsPipeline("post.psUber", hdr);  // into an intermediate image before FXAA / SMAA
    graphicsPipeline("post.psEncode", output);
    // (with TAA and MSAA too: cameras that leave them out use FXAA, cameraQuality)
    if (aa != AntiAliasing::None && aa != AntiAliasing::SMAA) graphicsPipeline("post.psFxaa", output);
    if (aa == AntiAliasing::SMAA) {
        graphicsPipeline("post.psSmaaEdges", rhi::Format::RG8Unorm);
        graphicsPipeline("post.psSmaaWeights", rhi::Format::RGBA8Unorm);
        graphicsPipeline("post.psSmaaBlend", output);
    }
    for (const char* e : {"taa.csCameraMotion", "taa.csTaa", "taa.csTaaShared", "taa.csTaaGlow", "sky.csTransmittance", "sky.csMultiScattering", "sky.csSkyView", "skycube.csSkyFaces",
                          "skycube.csSkyPrefilter", "skycube.csSkyHarmonics", "skycube.csAerialPerspective"})
        computePipeline(e);
}

rhi::ShaderModule PostProcess::module(const std::string& entry, uint32_t without) {
    const std::string key = without ? entry + "-" + std::to_string(without) : entry;
    if (auto it = modules_.find(key); it != modules_.end()) return it->second;
    std::vector<uint32_t> code = readSpirv(shaderDirectory_ + "/" + entry + rhi::shaderFileSuffix(ctx_->caps()));
    if (without) code = withoutShaderFeatures(std::move(code), without);
    rhi::ShaderModule m = {};
    if (!code.empty()) {
        m = ctx_->createShader({code, {}}, entry.c_str());
    }
    if (!m) logError("post-processing: shader {}{} is missing or invalid", entry, rhi::shaderFileSuffix(ctx_->caps()));
    modules_[key] = m;
    return m;
}

uint32_t PostProcess::features(const std::string& entry) {
    const auto [it, added] = features_.try_emplace(entry, 0u);
    if (added) it->second = shaderFeatures(readSpirv(shaderDirectory_ + "/" + entry + rhi::shaderFileSuffix(ctx_->caps())));
    return it->second;
}

static std::string entryName(const std::string& entry) { return entry.substr(entry.find('.') + 1); }

rhi::Pipeline PostProcess::computePipeline(const std::string& entry) {
    if (auto it = compute_.find(entry); it != compute_.end()) return it->second;
    rhi::Pipeline pipeline = {};
    if (rhi::ShaderModule m = module(entry)) {
        const std::string name = entryName(entry);
        const rhi::ComputePipelineDesc ci{m, name.c_str(), layout_};
        if (!(pipeline = ctx_->createComputePipeline(ci))) pipeline = {};
    }
    compute_[entry] = pipeline;
    return pipeline;
}

rhi::Pipeline PostProcess::graphicsPipeline(const std::string& entry, rhi::Format format, rhi::Format depthFormat, bool writeColor) {
    std::string key = entry + "/" + std::to_string(static_cast<int>(format));
    if (depthFormat != rhi::Format::Undefined) key += "/d" + std::to_string(static_cast<int>(depthFormat));
    if (!writeColor) key += "/nc";
    if (auto it = graphics_.find(key); it != graphics_.end()) return it->second;
    rhi::ShaderModule vs = module("post.vsPost"), ps = module(entry);
    const std::string psName = entryName(entry);
    if (!vs || !ps) {
        graphics_[key] = {};
        return {};
    }
    rhi::GraphicsPipelineDesc pci;
    pci.vertex = vs;
    pci.vertexEntry = "vsPost";
    pci.fragment = ps;
    pci.fragmentEntry = psName.c_str();
    pci.topology = rhi::Topology::TriangleList;
    pci.cull = rhi::CullMode::None;
    pci.samples = 1;
    if (depthFormat != rhi::Format::Undefined) {
        pci.depthTest = true;
        pci.depthWrite = true;
        pci.depthCompare = rhi::CompareOp::Always;
    }
    rhi::BlendState blend;
    blend.writeMask = writeColor ? rhi::kColorAll : 0;
    pci.blend = std::span<const rhi::BlendState>(&blend, 1);
    pci.colorFormats = std::span<const rhi::Format>(&format, 1);
    pci.depthFormat = depthFormat;
    pci.layout = layout_;
    rhi::Pipeline pipeline = {};
    if (!(pipeline = ctx_->createGraphicsPipeline(pci))) {
        logError("post-processing: vkCreateGraphicsPipelines ({}) failed", entry);
        pipeline = {};
    }
    graphics_[key] = pipeline;
    return pipeline;
}

// ================================================================================== per frame

void PostProcess::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
    f.pool = 0;
    f.chunk = 0;
    f.used = 0;
}

rhi::ResourceSet PostProcess::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool},
                                            {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 4},
                                            {rhi::ResourceType::StorageTexture, kSetsPerPool},
                                            {rhi::ResourceType::StorageBuffer, kSetsPerPool * 2}};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
            fresh = true;
        }
        if (const rhi::ResourceSet set = ctx_->allocateSet(f.pools[f.pool], setLayout_)) return set;
        if (fresh) return {};
        ++f.pool;
    }
}

bool PostProcess::uploadParams(uint32_t frameIndex, const void* data, size_t bytes, rhi::Buffer& buffer, uint64_t& offset) {
    FrameResources& f = frames_[frameIndex];
    constexpr size_t kChunk = 64 * 1024;
    for (;;) {
        if (f.chunk == f.uniforms.size()) {
            Buffer b;
            if (!createBuffer(b, "Post: uniform chunk", kChunk, rhi::buffer_usage::Uniform, true)) return false;
            f.uniforms.push_back(b);
        }
        const size_t start = (f.used + uniformAlignment_ - 1) / uniformAlignment_ * uniformAlignment_;
        // writeSet binds sizeof(PostParams) when a caller sets no uniformSize: never less than that, or
        // the binding could reach past the end of the buffer
        const size_t reserved = std::max(bytes, sizeof(PostParams));
        if (start + reserved <= f.uniforms[f.chunk].size) {
            Buffer& b = f.uniforms[f.chunk];
            std::memcpy(static_cast<uint8_t*>(b.mapped) + start, data, bytes);
            ctx_->flush(b.buffer, start, bytes);
            f.used = start + reserved;
            buffer = b.buffer;
            offset = start;
            return true;
        }
        ++f.chunk;
        f.used = 0;
    }
}

void PostProcess::writeSet(rhi::ResourceSet set, const SetBindings& b) {
    using rhi::ResourceType;
    rhi::ResourceWrite w[8];
    w[0] = rhi::bufferWrite(0, ResourceType::UniformBuffer, b.uniform, b.uniformOffset, b.uniformSize ? b.uniformSize : sizeof(PostParams));
    for (uint32_t i = 0; i < 4; ++i)
        w[1 + i] = rhi::textureWrite(1 + i, ResourceType::CombinedTextureSampler, b.textures[i] ? b.textures[i] : dummySampled_.view,
                                     b.textures[i] && b.layouts[i] != rhi::Layout::Undefined ? b.layouts[i] : rhi::Layout::ShaderReadOnly);
    w[5] = rhi::textureWrite(5, ResourceType::StorageTexture, b.storage ? b.storage : dummyStorage_.view, rhi::Layout::General);
    w[6] = rhi::bufferWrite(6, ResourceType::StorageBuffer, b.histogram ? b.histogram : dummyBuffer_.buffer);
    w[7] = rhi::bufferWrite(7, ResourceType::StorageBuffer, b.exposure ? b.exposure : dummyBuffer_.buffer);
    ctx_->updateSet(set, w);
}

// ================================================================================== exposure

float PostProcess::preExposure(uint32_t target, const EnvironmentSettings& env, uint32_t frameIndex) {
    const ExposureSettings& e = env.exposure;
    TargetState& t = targets_[target];
    if (e.mode != static_cast<int32_t>(ExposureMode::Automatic)) {
        t.lastExposure = fixedExposure(e);
        return t.lastExposure;
    }
    if (frameIndex < rhi::Device::kFramesInFlight && t.readbackWritten[frameIndex] && t.readback[frameIndex].mapped) {
        ctx_->invalidate(t.readback[frameIndex].buffer, 0, UINT64_MAX);
        float v[4];
        std::memcpy(v, t.readback[frameIndex].mapped, sizeof(v));
        if (v[3] > 0.5f && v[0] > 0.0f && std::isfinite(v[0])) t.lastExposure = v[0];
    }
    if (t.lastExposure > 0.0f) return t.lastExposure;
    return exposureFromEV100(std::clamp(12.0f, e.minEV, std::max(e.minEV, e.maxEV)) - e.compensation);
}

// ================================================================================== passes

bool PostProcess::record(const Inputs& in) {
    if (!ready_ || !in.graph || !in.env || !in.hdr || !in.destination) return false;
    ME_PROFILE_SCOPE("Render: post-processing");
    RenderGraph& g = *in.graph;
    const EnvironmentSettings& env = *in.env;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const bool fullPost = quality.postProcessing;
    beginFrame(in.frameIndex);
    TargetState& t = targets_[in.target];

    // ---- persistent per-target resources
    if (!t.exposure.buffer) {
        if (!createBuffer(t.exposure, "Exposure", 16, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferSrc | rhi::buffer_usage::TransferDst,
                          false))
            return false;
        t.reset = true;
    }
    if (!t.readback[in.frameIndex].buffer &&
        !createBuffer(t.readback[in.frameIndex], "Exposure Readback", 16, rhi::buffer_usage::TransferDst, true, true))
        return false;
    const uint32_t lutSize = quality.lutSize <= 16 ? 16 : quality.lutSize <= 32 ? 32 : 64;
    if (t.lutSize != lutSize || !t.lut.image) {
        destroyImage(t.lut);
        if (!createImage(t.lut, "Color Grading LUT", kHdrFormat, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, lutSize * lutSize, lutSize)) return false;
        t.lutSize = lutSize;
        t.lutValid = false;
    }

    const RGTextureDesc hdrDesc = g.desc(in.hdr);
    const RGTextureDesc outDesc = g.desc(in.destination);
    const uint32_t width = hdrDesc.width, height = hdrDesc.height;

    // ---- parameters
    PostParams p{};
    set4(p.screen, static_cast<float>(width), static_cast<float>(height), 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height));
    set4(p.output, static_cast<float>(outDesc.width), static_cast<float>(outDesc.height), 1.0f / static_cast<float>(outDesc.width),
         1.0f / static_cast<float>(outDesc.height));
    const ExposureSettings& ex = env.exposure;
    const bool automatic = ex.mode == static_cast<int32_t>(ExposureMode::Automatic);
    set4(p.exposureA, automatic ? 1.0f : 0.0f, fixedExposure(ex), in.preExposure, std::clamp(in.deltaTime, 0.0f, 0.5f));
    const float minEV = std::min(ex.minEV, ex.maxEV), maxEV = std::max(ex.minEV, ex.maxEV);
    set4(p.exposureB, minEV, maxEV, std::max(ex.speedUp, 0.01f), std::max(ex.speedDown, 0.01f));
    const float lowP = std::clamp(ex.histogramLow, 0.0f, 99.0f) / 100.0f;
    const float highP = std::clamp(std::max(ex.histogramHigh, ex.histogramLow + 1.0f), 1.0f, 100.0f) / 100.0f;
    set4(p.exposureC, lowP, highP, ex.compensation, static_cast<float>(ex.metering));
    const float histLo = minEV - 4.0f, histHi = maxEV + 4.0f;
    const uint32_t stride = width * height > 1920u * 1080u ? 4u : 2u;
    set4(p.histogram, histLo, static_cast<float>(kBins) / (histHi - histLo), static_cast<float>(kBins), static_cast<float>(stride));

    const BloomSettings& bl = env.bloom;
    const bool bloom = wantsBloom(env, quality);
    set4(p.bloomA, std::max(bl.threshold, 0.0f), std::clamp(bl.knee, 0.0f, 1.0f), std::max(bl.clamp, 1.0f), std::clamp(bl.scatter, 0.0f, 1.0f));
    set4(p.bloomB, bl.tint[0] * bl.intensity, bl.tint[1] * bl.intensity, bl.tint[2] * bl.intensity, bloom ? 1.0f : 0.0f);
    const bool dirt = bloom && in.dirtTexture && bl.dirtIntensity > 0.0f;
    set4(p.dirt, bl.dirtIntensity, dirt ? 1.0f : 0.0f);

    // color grading (neutral when post-processing is off: tonemapping only)
    EnvironmentSettings neutral;
    const EnvironmentSettings& gs = fullPost ? env : neutral;
    whiteBalanceCoefficients(gs.whiteBalance.temperature, gs.whiteBalance.tint, p.grade0);
    const auto& ca = gs.colorAdjustments;
    set4(p.grade1, ca.colorFilter[0], ca.colorFilter[1], ca.colorFilter[2], 1);
    set4(p.grade2, ca.hueShift / 360.0f, std::max(ca.saturation / 100.0f + 1.0f, 0.0f), std::max(ca.contrast / 100.0f + 1.0f, 0.0f));
    {
        const auto& lgg = gs.liftGammaGain;
        const float ll = std::max(luma(lgg.lift), 1e-4f);
        for (int i = 0; i < 3; ++i) p.lift[i] = ((lgg.lift[static_cast<size_t>(i)] / ll - 1.0f) * 0.5f + lgg.lift[3]) * 0.05f;
        float gm[4];
        trackballMultiplier(lgg.gamma, gm);
        for (int i = 0; i < 3; ++i) p.gamma[i] = 1.0f / std::max(gm[i], 0.05f);
        trackballMultiplier(lgg.gain, p.gain);
    }
    {
        const auto& smh = gs.shadowsMidtonesHighlights;
        trackballMultiplier(smh.shadows, p.smhShadows);
        trackballMultiplier(smh.midtones, p.smhMidtones);
        trackballMultiplier(smh.highlights, p.smhHighlights);
        set4(p.smhRanges, smh.shadowsStart, std::max(smh.shadowsEnd, smh.shadowsStart + 1e-3f), smh.highlightsStart,
             std::max(smh.highlightsEnd, smh.highlightsStart + 1e-3f));
    }
    {
        const auto& st = gs.splitToning;
        for (int i = 0; i < 3; ++i) {
            p.splitShadows[i] = std::pow(std::max(st.shadows[static_cast<size_t>(i)], 0.0f), 1.0f / 2.2f);
            p.splitHighlights[i] = std::pow(std::max(st.highlights[static_cast<size_t>(i)], 0.0f), 1.0f / 2.2f);
        }
        p.splitShadows[3] = std::clamp(st.balance, -100.0f, 100.0f) / 100.0f;
    }
    set4(p.tonemap, static_cast<float>(std::clamp(env.tonemapping.mode, 0, 4)), static_cast<float>(env.tonemapping.agxLook),
         static_cast<float>(lutSize), 1.0f / static_cast<float>(lutSize - 1));
    set4(p.lutParams, 1.0f / static_cast<float>(lutSize * lutSize), 1.0f / static_cast<float>(lutSize), static_cast<float>(lutSize - 1),
         std::exp2(gs.colorAdjustments.postExposure));
    const auto& vg = env.vignette;
    const float aspect = static_cast<float>(outDesc.width) / static_cast<float>(std::max(outDesc.height, 1u));
    set4(p.vignette0, vg.color[0], vg.color[1], vg.color[2], fullPost ? std::clamp(vg.intensity, 0.0f, 1.0f) * 3.0f : 0.0f);
    set4(p.vignette1, vg.center[0], vg.center[1], std::max(vg.smoothness, 0.01f), vg.rounded ? aspect : 1.0f);
    set4(p.lens, fullPost ? std::clamp(env.chromaticAberration.intensity, 0.0f, 1.0f) : 0.0f,
         fullPost ? std::clamp(env.lensDistortion.intensity, -1.0f, 1.0f) : 0.0f, std::clamp(env.lensDistortion.scale, 0.1f, 4.0f),
         in.encodeSRGB ? 1.0f : 0.0f);
    set4(p.grain, fullPost ? std::clamp(env.filmGrain.intensity, 0.0f, 1.0f) : 0.0f, std::clamp(env.filmGrain.response, 0.0f, 1.0f),
         std::max(env.filmGrain.size, 0.5f), std::fmod(in.time * 7.31f, 97.0f));

    if (in.hdrHeadroom > 0.0f) set4(p.hdr, std::max(in.hdrHeadroom, 1.0f), in.hdrScale);

    // the LUT depends on the grading parameters (and the display's peak) only: re-baked when they change
    const size_t gradeBegin = offsetof(PostParams, grade0), gradeEnd = offsetof(PostParams, lutParams);
    const uint64_t lutHash = hashBytes(p.hdr, sizeof(float), hashBytes(reinterpret_cast<const uint8_t*>(&p) + gradeBegin, gradeEnd - gradeBegin));
    const bool bakeLut = !t.lutValid || t.lutHash != lutHash;

    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return false;

    // ---- graph resources
    RGImportedBuffer exposureState;
    exposureState.buffer = t.exposure.buffer;
    exposureState.size = 16;
    exposureState.stages = rhi::stage::AllCommands;
    exposureState.access = rhi::access::MemoryWrite;
    const RGBuffer exposureBuf = g.importBuffer("Exposure", exposureState);
    RGImportedTexture lutState;
    lutState.image = t.lut.image;
    lutState.view = t.lut.view;
    lutState.layout = t.lutValid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    lutState.stages = rhi::stage::FragmentShader | rhi::stage::ComputeShader;
    lutState.finalLayout = rhi::Layout::ShaderReadOnly;
    lutState.finalStages = rhi::stage::FragmentShader;
    lutState.finalAccess = rhi::access::ShaderSampledRead;
    const RGTexture lutTex = g.importTexture("Color Grading LUT", {lutSize * lutSize, lutSize, kHdrFormat}, lutState);
    const RGTexture hdr = in.hdr;
    const uint32_t frameIndex = in.frameIndex;
    PostProcess* self = this;
    auto bindCompute = [self, frameIndex, uniform, uniformOffset](RGContext& c, rhi::Pipeline pipeline, SetBindings b, const PostPush& push) {
        rhi::ResourceSet set = self->allocateSet(frameIndex);
        if (!set) return false;
        b.uniform = uniform;
        b.uniformOffset = uniformOffset;
        self->writeSet(set, b);
        c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
        c.cmd.bindSets(rhi::BindPoint::Compute, self->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
        c.cmd.pushConstants(self->layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, sizeof(push), &push);
        return true;
    };

    // ---- exposure: clear the histogram, fill it, average + adapt, copy for the CPU
    g.beginGroup("Exposure");
    if (t.reset || in.resetExposure) {
        g.addPass("Exposure Reset", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.write(exposureBuf, RGUsage::TransferDst);
            return [exposureBuf](RGContext& c) { c.cmd.fillBuffer(c.buffer(exposureBuf), c.bufferOffset(exposureBuf), 16, 0); };
        });
        t.reset = false;
    }
    RGBuffer histogramBuf;
    if (automatic) {
        g.addPass("Exposure Histogram Clear", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            histogramBuf = b.createBuffer("Exposure Histogram", kBins * 4);
            b.write(histogramBuf, RGUsage::TransferDst);
            return [histogramBuf](RGContext& c) { c.cmd.fillBuffer(c.buffer(histogramBuf), c.bufferOffset(histogramBuf), kBins * 4, 0); };
        });
        const uint32_t gx = (width / stride + 15) / 16, gy = (height / stride + 15) / 16;
        g.addPass("Exposure Histogram", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(hdr);
            b.write(histogramBuf, RGUsage::StorageReadWrite);
            return [=, this](RGContext& c) {
                SetBindings sb;
                sb.textures[0] = c.view(hdr);
                sb.histogram = c.buffer(histogramBuf);
                if (bindCompute(c, histogram_, sb, PostPush{})) c.cmd.dispatch(std::max(gx, 1u), std::max(gy, 1u), 1);
            };
        });
    }
    g.addPass("Exposure", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (histogramBuf) b.read(histogramBuf, RGUsage::StorageRead);
        b.write(exposureBuf, RGUsage::StorageReadWrite);
        return [=, this](RGContext& c) {
            SetBindings sb;
            if (histogramBuf) sb.histogram = c.buffer(histogramBuf);
            sb.exposure = c.buffer(exposureBuf);
            if (bindCompute(c, exposure_, sb, PostPush{})) c.cmd.dispatch(1, 1, 1);
        };
    });
    if (automatic) {
        const rhi::Buffer readback = t.readback[in.frameIndex].buffer;
        g.addPass("Exposure Readback", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.read(exposureBuf, RGUsage::TransferSrc);
            b.sideEffects();
            return [exposureBuf, readback](RGContext& c) {
                rhi::BufferCopy region{c.bufferOffset(exposureBuf), 0, 16};
                c.cmd.copyBuffer(c.buffer(exposureBuf), readback, std::span<const rhi::BufferCopy>(&region, 1));
                rhi::MemoryBarrier mb;
                mb.srcStages = rhi::stage::AllTransfer;
                mb.srcAccess = rhi::access::TransferWrite;
                mb.dstStages = rhi::stage::Host;
                mb.dstAccess = rhi::access::HostRead;
                                c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
            };
        });
        t.readbackWritten[in.frameIndex] = true;
    }

    g.endGroup();  // Exposure

    // ---- bloom: down the chain from half (or quarter) resolution, then back up
    RGTexture bloomResult;
    if (bloom) {
        RGGroup bloomGroup(g, "Bloom");
        const uint32_t divisor = bloomDivisor(quality);
        std::vector<RGTexture> down, up;
        uint32_t w = std::max(width / divisor, 1u), h = std::max(height / divisor, 1u);
        const uint32_t maxLevels = quality.highQualityBloom ? 8u : 6u;
        for (uint32_t level = 0; level < maxLevels; ++level) {
            down.push_back(g.createTexture("Bloom Down " + std::to_string(level), {w, h, kHdrFormat}));
            if (std::min(w, h) <= 8) break;
            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
        }
        const bool hq = quality.highQualityBloom;
        for (size_t i = 0; i < down.size(); ++i) {
            const RGTexture src = i == 0 ? hdr : down[i - 1];
            const RGTexture dst = down[i];
            const RGTextureDesc sd = g.desc(src), dd = g.desc(dst);
            PostPush push{};
            set4(push.a, 1.0f / static_cast<float>(sd.width), 1.0f / static_cast<float>(sd.height), hq || i > 0 ? 1.0f : 0.0f, i == 0 ? 1.0f : 0.0f);
            const RGTexture glow = i == 0 ? in.glow : RGTexture{};
            // (nothing between the resolve and here changed the picture: no depth of field, motion blur or lens flares)
            const bool average = glow && t.glowOf == src;
            set4(push.b, average ? 2.0f : glow ? 1.0f : 0.0f);
            g.addPass(i == 0 ? "Bloom Prefilter" : "Bloom Down", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(src);
                if (glow) b.read(glow);
                if (i == 0) b.read(exposureBuf, RGUsage::StorageRead);
                b.write(dst, RGUsage::StorageWrite);
                return [=, this](RGContext& c) {
                    SetBindings sb;
                    sb.textures[0] = c.view(src);
                    if (glow) sb.textures[1] = c.view(glow);
                    sb.storage = c.view(dst);
                    sb.exposure = i == 0 ? c.buffer(exposureBuf) : rhi::Buffer{};
                    if (bindCompute(c, bloomDown_, sb, push)) c.cmd.dispatch((dd.width + 7) / 8, (dd.height + 7) / 8, 1);
                };
            });
        }
        RGTexture smaller = down.back();
        for (size_t k = down.size() - 1; k-- > 0;) {
            const RGTexture high = down[k];
            const RGTextureDesc hd = g.desc(high), ld = g.desc(smaller);
            const RGTexture dst = g.createTexture("Bloom Up " + std::to_string(k), {hd.width, hd.height, kHdrFormat});
            const RGTexture low = smaller;
            PostPush push{};
            set4(push.a, 1.0f / static_cast<float>(ld.width), 1.0f / static_cast<float>(ld.height));
            g.addPass("Bloom Up", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(high);
                b.read(low);
                b.write(dst, RGUsage::StorageWrite);
                return [=, this](RGContext& c) {
                    SetBindings sb;
                    sb.textures[0] = c.view(high);
                    sb.textures[1] = c.view(low);
                    sb.storage = c.view(dst);
                    if (bindCompute(c, bloomUp_, sb, push)) c.cmd.dispatch((hd.width + 7) / 8, (hd.height + 7) / 8, 1);
                };
            });
            smaller = dst;
        }
        bloomResult = smaller;
    }

    // ---- the LUT
    if (bakeLut) {
        g.addPass("Color Grading LUT", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.write(lutTex, RGUsage::StorageWrite);
            return [=, this](RGContext& c) {
                SetBindings sb;
                sb.storage = c.view(lutTex);
                if (bindCompute(c, lut_, sb, PostPush{})) c.cmd.dispatch((lutSize * lutSize + 7) / 8, (lutSize + 7) / 8, 1);
            };
        });
        t.lutHash = lutHash;
        t.lutValid = true;
    }

    // ---- uber pass into the destination (or, with FXAA / SMAA, into an image they read)
    const rhi::Pipeline uberPipeline = graphicsPipeline("post.psUber", outDesc.format);
    if (!uberPipeline) return false;
    const AntiAliasing postAA = in.encodeSRGB ? quality.antiAliasing : AntiAliasing::None;
    const bool aaAfter = postAA == AntiAliasing::FXAA || postAA == AntiAliasing::SMAA;
    const RGTexture destination = aaAfter ? g.createTexture("Graded", outDesc) : in.destination;
    const rhi::TextureView dirtView = dirt ? in.dirtTexture : rhi::TextureView{};
    g.addPass("Uber Post", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(hdr);
        if (bloomResult) b.read(bloomResult);
        b.read(lutTex);
        b.read(exposureBuf, RGUsage::StorageRead);
        b.setColor(0, destination, RGLoad::DontCare);
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.textures[0] = c.view(hdr);
            sb.textures[1] = bloomResult ? c.view(bloomResult) : rhi::TextureView{};
            sb.textures[2] = c.view(lutTex);
            sb.textures[3] = dirtView;
            sb.exposure = c.buffer(exposureBuf);
            writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, uberPipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    if (aaAfter) recordPostAA(g, in.frameIndex, postAA, destination, in.destination);
    return true;
}

void PostProcess::recordEncode(RenderGraph& g, uint32_t frameIndex, RGTexture source, RGTexture finalDestination, AntiAliasing aa,
                               float hdrHeadroom, float hdrScale) {
    if (!ready_ || !source || !finalDestination) return;
    beginFrame(frameIndex);
    const bool aaAfter = aa == AntiAliasing::FXAA || aa == AntiAliasing::SMAA;
    const RGTexture destination = aaAfter ? g.createTexture("Encoded", g.desc(finalDestination)) : finalDestination;
    const rhi::Pipeline pipeline = graphicsPipeline("post.psEncode", g.desc(destination).format);
    if (!pipeline) return;
    PostParams p{};
    if (hdrHeadroom > 0.0f) set4(p.hdr, std::max(hdrHeadroom, 1.0f), hdrScale);
    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(frameIndex, &p, sizeof(p), uniform, uniformOffset)) return;
    g.addPass("Encode sRGB", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(source);
        b.setColor(0, destination, RGLoad::DontCare);
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.textures[0] = c.view(source);
            writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    if (aaAfter) recordPostAA(g, frameIndex, aa, destination, finalDestination);
}

// ================================================================================== FXAA / SMAA

void PostProcess::recordPostAA(RenderGraph& g, uint32_t frameIndex, AntiAliasing aa, RGTexture source, RGTexture destination) {
    const RGTextureDesc d = g.desc(destination);
    PostPush push{};
    set4(push.a, 1.0f / static_cast<float>(d.width), 1.0f / static_cast<float>(d.height));
    PostParams p{};
    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(frameIndex, &p, sizeof(p), uniform, uniformOffset)) return;
    // one full-screen draw: entry, inputs (tex0, tex1), target, load
    auto draw = [&](const char* name, const std::string& entry, RGTexture in0, RGTexture in1, RGTexture out, RGLoad load) {
        const rhi::Pipeline pipeline = graphicsPipeline(entry, g.desc(out).format);
        if (!pipeline) return false;
        g.addPass(name, RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.read(in0);
            if (in1) b.read(in1);
            b.setColor(0, out, load, {0, 0, 0, 0});
            return [=, this](RGContext& c) {
                rhi::ResourceSet set = allocateSet(frameIndex);
                if (!set) return;
                SetBindings sb;
                sb.uniform = uniform;
                sb.uniformOffset = uniformOffset;
                sb.textures[0] = c.view(in0);
                sb.textures[1] = in1 ? c.view(in1) : rhi::TextureView{};
                writeSet(set, sb);
                c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
                c.cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
                c.cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, sizeof(push), &push);
                c.cmd.draw(3, 1, 0, 0);
            };
        });
        return true;
    };
    if (aa == AntiAliasing::FXAA) {
        draw("FXAA", "post.psFxaa", source, {}, destination, RGLoad::DontCare);
        return;
    }
    const RGTexture edges = g.createTexture("SMAA Edges", {d.width, d.height, rhi::Format::RG8Unorm});
    const RGTexture weights = g.createTexture("SMAA Weights", {d.width, d.height, rhi::Format::RGBA8Unorm});
    if (!draw("SMAA Edges", "post.psSmaaEdges", source, {}, edges, RGLoad::Clear)) return;
    draw("SMAA Weights", "post.psSmaaWeights", edges, edges, weights, RGLoad::Clear);  // tex1 = edges
    draw("SMAA Blend", "post.psSmaaBlend", source, weights, destination, RGLoad::DontCare);
}

// ================================================================================== temporal AA

namespace {
// Must match TaaParams in shaders/taa.slang.
struct TaaParams {
    float invViewProj[16], viewProj[16], prevViewProj[16];
    float input[4], output[4];
    float jitter[4];
    float settings[4];
    float cycle[4];
};
static_assert(sizeof(TaaParams) == 17 * 16);
void copyMatrix(const Mat4& m, float out[16]) { std::memcpy(out, &m.m[0][0], sizeof(float) * 16); }
}  // namespace

RGTexture PostProcess::recordCameraMotion(const TemporalInputs& in) {
    if (!ready_ || !in.graph || !in.depth) return {};
    RenderGraph& g = *in.graph;
    beginFrame(in.frameIndex);
    const rhi::Pipeline pipeline = computePipeline("taa.csCameraMotion");
    if (!pipeline) return {};
    const RGTextureDesc dd = g.desc(in.depth);
    TaaParams p{};
    copyMatrix(in.invViewProj, p.invViewProj);
    copyMatrix(in.viewProj, p.viewProj);
    copyMatrix(in.prevViewProj, p.prevViewProj);
    set4(p.input, static_cast<float>(dd.width), static_cast<float>(dd.height), 1.0f / static_cast<float>(dd.width), 1.0f / static_cast<float>(dd.height));
    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return {};
    const RGTexture motion = g.createTexture("Motion Vectors", {dd.width, dd.height, rhi::Format::RGBA16Float, 1, 1, 1, rhi::VisualizeHint::MotionVectors,
                                                              rhi::texture_usage::TransferSrc});  // (frame generators may copy it)
    const RGTexture depth = in.depth;
    const uint32_t frameIndex = in.frameIndex;
    g.addPass("Camera Motion", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.write(motion, RGUsage::StorageWrite);
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.uniformSize = sizeof(TaaParams);
            sb.textures[3] = c.view(depth);
            sb.storage = c.view(motion);
            writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((dd.width + 7) / 8, (dd.height + 7) / 8, 1);
        };
    });
    return motion;
}

RGTexture PostProcess::recordTemporal(const TemporalInputs& in) {
    if (!ready_ || !in.graph || !in.color || !in.depth || !in.motion || !in.outputWidth || !in.outputHeight) return {};
    RenderGraph& g = *in.graph;
    RGGroup group(g, "TAA");
    beginFrame(in.frameIndex);
    const RGTextureDesc cd = g.desc(in.color);
    // (a frame of the output's size: neighbors read the same places, so a group reads them once)
    const rhi::Pipeline pipeline = computePipeline(cd.width == in.outputWidth && cd.height == in.outputHeight ? "taa.csTaaShared" : "taa.csTaa");
    if (!pipeline) return {};
    TargetState& t = targets_[in.target];
    if (t.historyWidth != in.outputWidth || t.historyHeight != in.outputHeight || !t.history[0].image || !t.cycle.buffer) {
        for (Image& h : t.history) destroyImage(h);
        for (Image& h : t.history)
            if (!createImage(h, "TAA History", kHdrFormat,
                             rhi::texture_usage::Storage | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc | rhi::texture_usage::TransferDst,
                             in.outputWidth,
                             in.outputHeight))
                return {};
        destroyBuffer(t.cycle);
        if (!createBuffer(t.cycle, "TAA Cycle", size_t{in.outputWidth} * in.outputHeight * 8, rhi::buffer_usage::Storage, false)) return {};
        t.historyWidth = in.outputWidth;
        t.historyHeight = in.outputHeight;
        t.historyValid = false;
    }
    const bool valid = t.historyValid && !in.reset;
    const uint32_t readIndex = t.historyIndex, writeIndex = 1 - t.historyIndex;
    TaaParams p{};
    set4(p.input, static_cast<float>(cd.width), static_cast<float>(cd.height), 1.0f / static_cast<float>(cd.width), 1.0f / static_cast<float>(cd.height));
    set4(p.output, static_cast<float>(in.outputWidth), static_cast<float>(in.outputHeight), 1.0f / static_cast<float>(in.outputWidth),
         1.0f / static_cast<float>(in.outputHeight));
    const float historyScale = valid && t.historyExposure > 0.0f ? in.preExposure / t.historyExposure : 1.0f;
    set4(p.jitter, in.jitterX, in.jitterY, valid ? 1.0f : 0.0f, historyScale);
    // feedback: lower = smoother (more history); upscaling needs a bit more of the new frame
    const float upscale = static_cast<float>(in.outputWidth) / static_cast<float>(std::max(cd.width, 1u));
    set4(p.settings, upscale > 1.01f ? 0.12f : 0.08f, in.sharpness, 1.0f, 0.05f);
    const uint32_t slot = in.phase % kTemporalPhases;
    set4(p.cycle, static_cast<float>(slot), t.cycleExposure[slot] > 0.0f ? in.preExposure / t.cycleExposure[slot] : 1.0f);
    t.cycleExposure[slot] = in.preExposure;
    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return {};

    // the two history images, imported in their states
    RGImportedTexture state;
    state.stages = rhi::stage::ComputeShader;
    state.finalStages = rhi::stage::ComputeShader;
    state.finalAccess = rhi::access::ShaderSampledRead;
    state.image = t.history[readIndex].image;
    state.view = t.history[readIndex].view;
    state.layout = valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    state.finalLayout = rhi::Layout::ShaderReadOnly;
    const RGTexture history = g.importTexture("TAA History", {in.outputWidth, in.outputHeight, kHdrFormat}, state);
    state.image = t.history[writeIndex].image;
    state.view = t.history[writeIndex].view;
    state.layout = rhi::Layout::Undefined;  // fully rewritten
    const RGTexture resolved = g.importTexture("TAA Output", {in.outputWidth, in.outputHeight, kHdrFormat}, state);
    if (!valid) {
        // the history image must hold something readable: clear it (it is ignored this frame)
        g.addPass("TAA History Clear", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.write(history, RGUsage::TransferDst);
            return [history](RGContext& c) {
                const float black[4] = {0, 0, 0, 0};
                c.cmd.clearColor(c.image(history), rhi::Layout::TransferDst, black, 0, 1, 0, 1);
            };
        });
    }
    RGImportedBuffer cycleState;
    cycleState.buffer = t.cycle.buffer;
    cycleState.size = t.cycle.size;
    cycleState.stages = rhi::stage::ComputeShader;
    cycleState.access = rhi::access::ShaderStorageWrite;
    const RGBuffer cycle = g.importBuffer("TAA Cycle", cycleState);
    const RGTexture color = in.color, depth = in.depth, motion = in.motion;
    const uint32_t frameIndex = in.frameIndex, w = in.outputWidth, h = in.outputHeight;
    g.addPass("TAA Resolve", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(history);
        b.read(motion);
        b.read(depth);
        b.write(resolved, RGUsage::StorageWrite);
        b.write(cycle, RGUsage::StorageReadWrite);
        b.sideEffects();  // next frame reads it even when nothing else does
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.uniformSize = sizeof(TaaParams);
            sb.textures[0] = c.view(color);
            sb.textures[1] = c.view(history);
            sb.textures[2] = c.view(motion);
            sb.textures[3] = c.view(depth);
            sb.storage = c.view(resolved);
            sb.histogram = c.buffer(cycle);
            writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    t.historyIndex = writeIndex;
    t.historyValid = true;
    t.historyExposure = in.preExposure;
    if (t.glowAge) ++t.glowAge;
    return resolved;
}

RGTexture PostProcess::recordTemporalGlow(const TemporalInputs& in, RGTexture resolved, const EnvironmentSettings& env, const QualityLevel& quality) {
    targets_[in.target].glowOf = {};
    if (!ready_ || !resolved || !wantsBloom(env, quality)) return {};
    const rhi::Pipeline pipeline = computePipeline("taa.csTaaGlow");
    if (!pipeline) return {};
    RenderGraph& g = *in.graph;
    RGGroup group(g, "TAA");
    TargetState& t = targets_[in.target];
    const uint32_t w = std::max(in.outputWidth / bloomDivisor(quality), 1u), h = std::max(in.outputHeight / bloomDivisor(quality), 1u);
    if (t.glowWidth != w || t.glowHeight != h || !t.glow[0].image || !t.glow[1].image) {
        for (Image& image : t.glow) destroyImage(image);
        t.glowAge = 0;
        for (Image& image : t.glow)
            if (!createImage(image, "TAA Glow", kHdrFormat, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, w, h)) return {};
        t.glowWidth = w;
        t.glowHeight = h;
    }
    const bool valid = t.glowAge == 2 && !in.reset;  // written in the frame of the last resolve
    const uint32_t readIndex = t.glowIndex, writeIndex = 1 - t.glowIndex;
    const RGTextureDesc cd = g.desc(in.color);
    TaaParams p{};
    set4(p.input, static_cast<float>(cd.width), static_cast<float>(cd.height), 1.0f / static_cast<float>(cd.width), 1.0f / static_cast<float>(cd.height));
    set4(p.output, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
    set4(p.jitter, in.jitterX, in.jitterY, valid ? 1.0f : 0.0f, valid && t.glowExposure > 0.0f ? in.preExposure / t.glowExposure : 1.0f);
    // the offsets repeat every 8 frames: at rest the average covers a few rounds of them
    set4(p.settings, 1.0f / static_cast<float>(in.outputWidth), 1.0f / static_cast<float>(in.outputHeight), 0.05f, 0.5f);
    set4(p.cycle, quality.highQualityBloom ? 1.0f : 0.0f);
    rhi::Buffer uniform = {};
    uint64_t uniformOffset = 0;
    if (!uploadParams(in.frameIndex, &p, sizeof(p), uniform, uniformOffset)) return {};

    RGImportedTexture state;
    state.stages = rhi::stage::ComputeShader;
    state.finalStages = rhi::stage::ComputeShader;
    state.finalAccess = rhi::access::ShaderSampledRead;
    state.finalLayout = rhi::Layout::ShaderReadOnly;
    RGTexture last;
    if (valid) {
        state.image = t.glow[readIndex].image;
        state.view = t.glow[readIndex].view;
        state.layout = rhi::Layout::ShaderReadOnly;
        last = g.importTexture("TAA Glow History", {w, h, kHdrFormat}, state);
    }
    state.image = t.glow[writeIndex].image;
    state.view = t.glow[writeIndex].view;
    state.layout = rhi::Layout::Undefined;  // fully rewritten
    const RGTexture glow = g.importTexture("TAA Glow", {w, h, kHdrFormat}, state);
    const RGTexture color = in.color, motion = in.motion;
    const uint32_t frameIndex = in.frameIndex;
    g.addPass("TAA Glow", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        if (last) b.read(last);
        b.read(motion);
        b.read(resolved);
        b.write(glow, RGUsage::StorageWrite);
        b.sideEffects();  // next frame reads it
        return [=, this](RGContext& c) {
            const rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set) return;
            SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = uniformOffset;
            sb.uniformSize = sizeof(TaaParams);
            sb.textures[0] = c.view(color);
            if (last) sb.textures[1] = c.view(last);
            sb.textures[2] = c.view(motion);
            sb.textures[3] = c.view(resolved);
            sb.storage = c.view(glow);
            writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    t.glowIndex = writeIndex;
    t.glowAge = 1;
    t.glowOf = resolved;
    t.glowExposure = in.preExposure;
    return glow;
}


}  // namespace me::render
