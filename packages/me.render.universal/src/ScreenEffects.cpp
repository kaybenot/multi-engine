#include "ScreenEffects.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;

// Must match FxParams in shaders/screenfx.slang.
struct FxParams {
    float invViewProj[16], viewProj[16], prevViewProj[16], view[16];
    float camera[4], target[4], source[4], params0[4], params1[4], normals[4];
};
static_assert(sizeof(FxParams) == 16 * 16 + 6 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

FxParams paramsFor(const ScreenEffects::Camera& cam, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh) {
    FxParams p{};
    std::memcpy(p.invViewProj, &cam.invViewProj.m[0][0], 64);
    std::memcpy(p.viewProj, &cam.viewProj.m[0][0], 64);
    std::memcpy(p.prevViewProj, &cam.prevViewProj.m[0][0], 64);
    std::memcpy(p.view, &cam.view.m[0][0], 64);
    set4(p.camera, cam.position.x, cam.position.y, cam.position.z, cam.focalPixels);
    set4(p.target, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(std::max(w, 1u)), 1.0f / static_cast<float>(std::max(h, 1u)));
    set4(p.normals, static_cast<float>(sw), static_cast<float>(sh));
    set4(p.source, static_cast<float>(sw), static_cast<float>(sh), 1.0f / static_cast<float>(std::max(sw, 1u)),
         1.0f / static_cast<float>(std::max(sh, 1u)));
    return p;
}

}  // namespace

bool ScreenEffects::createPlaceholder(Image& image, const char* name, float value) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.format = kHdr;
    ici.width = 1;
    ici.height = 1;
    ici.mips = 1;
    ici.layers = 1;
    ici.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    image.image = ctx_->createTexture(ici);
    if (!image.image) return false;
    const rhi::Texture vciTexture = image.image;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Tex2D;
    vci.format = kHdr;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = 1;
    if (!(image.view = ctx_->createView(vciTexture, vci))) return false;
    const rhi::Texture handle = image.image;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                    rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
        const float c[4] = {value, value, value, value};
        cmd.clearColor(handle, rhi::Layout::TransferDst, c, 0, 1, 0, 1);
        rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly,
                                    rhi::stage::Clear, rhi::access::TransferWrite, rhi::stage::AllCommands,
                                    rhi::access::ShaderSampledRead);
    });
    return true;
}

void ScreenEffects::prewarm(rhi::Format color, rhi::Format depth, uint32_t samples) {
    if (!post_) return;
    for (const char* e : {"screenpyramid.csDepthPyramid0", "screenpyramid.csDepthPyramid1", "screenhistory.csColorHistory0", "screenhistory.csColorHistory1", "reflections.csReflections", "reflections.csReflectionsFilter", "smoothness.csKnownNormals", "smoothness.csSmoothness"})
        screenPipeline(e);
    screenPipeline("occlusion.csOcclusionPyramid");
    screenPipeline("occlusion.csShadowPyramid");
    if (samples > 1) screenPipeline("occlusion.csOcclusionPyramidMS");  // (the first mips only)
    for (const char* e : {"screenfx.csGTAO", "screenfx.csAOBlur", "screenfx.csSSR", "shadowfx.csDepthRange", "shadowfx.csContactShadows"})
        post_->computePipeline(e);
    prewarmDepthOfField(color);
    prewarmMotionBlur(color);
    if (samples > 1) {
        post_->graphicsPipeline("msaa.psResolvePrepass", kNormalFormat, depth);
        post_->graphicsPipeline("msaa.psFarDepth", color, depth, false);
        post_->graphicsPipeline("msaa.psResolve", color, depth);
    }
}

bool ScreenEffects::init(rhi::Device& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    if (!createPlaceholder(white_, "Screen effects: white", 1.0f) || !createPlaceholder(black_, "Screen effects: black", 0.0f)) {
        if (error) *error = "screen effect placeholders";
        return false;
    }
    if (!post_) {
        if (error) *error = "no post-processing";
        return false;
    }
    if (!post_->computePipeline("screenfx.csGTAO") || !post_->computePipeline("screenfx.csSSR")) {
        if (error) *error = "screen effect shaders (screenfx.*.spv)";
        return false;
    }
    // the screen pass layout (several storage images per pass: depth pyramid, color history, SSGI)
    rhi::SamplerDesc sd;
    sd.magFilter = sd.minFilter = rhi::Filter::Linear;
    sd.mipmapMode = rhi::MipmapMode::Linear;
    sd.addressU = sd.addressV = sd.addressW = rhi::AddressMode::ClampToEdge;
    linearMip_ = ctx_->createSampler(sd);
    sd.magFilter = sd.minFilter = rhi::Filter::Nearest;
    sd.mipmapMode = rhi::MipmapMode::Nearest;
    pointMip_ = ctx_->createSampler(sd);
    if (!linearMip_ || !pointMip_) {
        if (error) *error = "screen pass samplers";
        return false;
    }
    {
        const rhi::ShaderStages stages = rhi::shader_stage::Compute;
        rhi::ResourceBinding b[1 + kScreenTextures + 2 + kScreenStorage]{};
        b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
        for (uint32_t i = 0; i < kScreenTextures; ++i) b[1 + i] = {1 + i, rhi::ResourceType::SampledTexture, 1, stages, {}};
        b[1 + kScreenTextures] = {1 + kScreenTextures, rhi::ResourceType::Sampler, 1, stages, linearMip_};
        b[2 + kScreenTextures] = {2 + kScreenTextures, rhi::ResourceType::Sampler, 1, stages, pointMip_};
        for (uint32_t i = 0; i < kScreenStorage; ++i)
            b[3 + kScreenTextures + i] = {3 + kScreenTextures + i, rhi::ResourceType::StorageTexture, 1, stages, {}};
        screenSetLayout_ = ctx_->createSetLayout(b);
        screenLayout_ = screenSetLayout_ ? ctx_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(&screenSetLayout_, 1), {}})
                                         : rhi::PipelineLayout{};
    }
    constexpr rhi::TextureUsage dummyUsage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
    constexpr uint32_t dummySize = 1u << (kScreenStorage - 1);  // as many mips as bindings
    if (!screenLayout_ || !ensure(dummyStorage_[0], "Screen effects: dummy storage", dummySize, dummySize, rhi::Format::RGBA16Float, dummyUsage) ||
        !ensure(dummyStorage_[1], "Screen effects: dummy depth storage", dummySize, dummySize, rhi::Format::R32Float, dummyUsage)) {
        if (error) *error = "screen pass layout";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {  // storage images are bound in GENERAL
        for (const MipImage& dummy : dummyStorage_)
            rhi::imageBarrier(cmd, dummy.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::General, rhi::stage::None, 0,
                              rhi::stage::AllCommands, rhi::access::ShaderStorageWrite);
    });
    ready_ = true;
    return true;
}

// ================================================================================== screen passes

rhi::Pipeline ScreenEffects::screenPipeline(const std::string& entry) {
    if (auto it = screenPipelines_.find(entry); it != screenPipelines_.end()) return it->second;
    rhi::Pipeline pipeline = {};
    if (rhi::ShaderModule m = post_ ? post_->module(entry) : rhi::ShaderModule{}) {
        const std::string name = entry.substr(entry.find('.') + 1);
        pipeline = ctx_->createComputePipeline(rhi::ComputePipelineDesc{m, name.c_str(), screenLayout_});
    }
    screenPipelines_[entry] = pipeline;
    return pipeline;
}

rhi::ResourceSet ScreenEffects::screenSet(uint32_t frameIndex, const ScreenBindings& b) {
    FrameSets& f = screenFrames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame != frame) {
        f.frame = frame;
        for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
        f.pool = 0;
    }
    rhi::ResourceSet set = {};
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            constexpr uint32_t kSets = 32;
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSets},
                                            {rhi::ResourceType::SampledTexture, kSets * kScreenTextures},
                                            {rhi::ResourceType::Sampler, kSets * 2},
                                            {rhi::ResourceType::StorageTexture, kSets * kScreenStorage}};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSets, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
            fresh = true;
        }
        if ((set = ctx_->allocateSet(f.pools[f.pool], screenSetLayout_))) break;
        if (fresh) return {};
        ++f.pool;
    }
    using rhi::ResourceType;
    rhi::ResourceWrite w[1 + kScreenTextures + kScreenStorage];
    w[0] = rhi::bufferWrite(0, ResourceType::UniformBuffer, b.uniform, b.uniformOffset, b.uniformSize);
    for (uint32_t i = 0; i < kScreenTextures; ++i)
        w[1 + i] = rhi::textureWrite(1 + i, ResourceType::SampledTexture, b.textures[i] ? b.textures[i] : white_.view,
                                     b.textures[i] && b.layouts[i] != rhi::Layout::Undefined ? b.layouts[i] : rhi::Layout::ShaderReadOnly);
    const MipImage& dummy = dummyStorage_[b.storageFormat == rhi::Format::R32Float ? 1 : 0];
    for (uint32_t i = 0; i < kScreenStorage; ++i)
        w[1 + kScreenTextures + i] = rhi::textureWrite(3 + kScreenTextures + i, ResourceType::StorageTexture,
                                                       b.storage[i] ? b.storage[i] : dummy.mips[i], rhi::Layout::General);
    ctx_->updateSet(set, w);
    return set;
}

bool ScreenEffects::uploadParams(uint32_t frameIndex, const void* data, size_t bytes, rhi::Buffer& buffer, uint64_t& offset) {
    post_->beginFrame(frameIndex);
    return post_->uploadParams(frameIndex, data, bytes, buffer, offset);
}

void ScreenEffects::screenDispatch(rhi::CommandList& cmd, rhi::Pipeline pipeline, rhi::ResourceSet set, uint32_t gx, uint32_t gy, uint32_t gz) {
    if (!pipeline || !set) return;
    cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
    cmd.bindSets(rhi::BindPoint::Compute, screenLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    cmd.dispatch(std::max(gx, 1u), std::max(gy, 1u), gz);
}

bool ScreenEffects::ensure(MipImage& image, const char* name, uint32_t width, uint32_t height, rhi::Format format, rhi::TextureUsage usage,
                           rhi::VisualizeHint visualize, uint32_t maxMips) {
    uint32_t mips = 1;
    while (mips < maxMips && (std::max(width, height) >> mips) >= 1) ++mips;
    if (image.image && image.width == width && image.height == height && image.format == format) return true;
    destroy(image);
    rhi::TextureDesc td;
    td.format = format;
    td.width = width;
    td.height = height;
    td.mips = mips;
    td.layers = 1;
    td.usage = usage;
    td.name = name;
    td.visualize = visualize;
    if (!(image.image = ctx_->createTexture(td))) return false;
    rhi::ViewDesc vd;
    vd.type = rhi::ViewType::Tex2D;
    vd.format = format;
    vd.aspect = rhi::aspect::Color;
    vd.baseMip = 0;
    vd.mipCount = mips;
    vd.baseLayer = 0;
    vd.layerCount = 1;
    if (!(image.view = ctx_->createView(image.image, vd))) return false;
    for (uint32_t m = 0; m < mips; ++m) {
        vd.baseMip = m;
        vd.mipCount = 1;
        if (!(image.mips[m] = ctx_->createView(image.image, vd))) return false;
    }
    image.width = width;
    image.height = height;
    image.mipCount = mips;
    image.format = format;
    image.valid = false;
    return true;
}

void ScreenEffects::destroy(MipImage& image) {
    if (!image.image) return;
    const MipImage old = image;
    image = MipImage{};
    for (uint32_t m = 0; m < kMaxMipViews; ++m)
        if (old.mips[m]) ctx_->destroyView(old.mips[m]);
    if (old.view) ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

RGTexture ScreenEffects::import(RenderGraph& g, const char* name, MipImage& image, bool keep) {
    RGImportedTexture s;
    s.image = image.image;
    s.view = image.view;
    s.layout = keep && image.valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    s.finalLayout = rhi::Layout::ShaderReadOnly;
    s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    return g.importTexture(name, {image.width, image.height, image.format, 1, image.mipCount}, s);
}

void ScreenEffects::uvToView(const Mat4& invProj, float out[4]) {
    // the view ray at depth 1 through ndc (x, y): linear in x and y for any perspective projection
    auto ray = [&](float x, float y) {
        float p[4];
        for (int r = 0; r < 4; ++r) p[r] = invProj.m[0][r] * x + invProj.m[1][r] * y + invProj.m[2][r] * 0.5f + invProj.m[3][r];
        const float vx = p[0] / p[3], vy = p[1] / p[3], vz = p[2] / p[3];
        return Vec3{vx / -vz, vy / -vz, -1.0f};
    };
    const Vec3 o = ray(0, 0), rx = ray(1, 0), ry = ray(0, 1);
    out[0] = rx.x - o.x;
    out[1] = ry.y - o.y;
    out[2] = o.x;
    out[3] = o.y;
}

// ================================================================================== shared resources

void ScreenEffects::beginView() {
    frameAO_ = frameSSR_ = frameHistory_ = frameContact_ = framePyramid_ = {};
}

RGTexture ScreenEffects::recordDepthPyramid(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& invProj) {
    framePyramid_ = {};
    if (!ready_ || !depth) return {};
    const rhi::Pipeline first = screenPipeline("screenpyramid.csDepthPyramid0"), second = screenPipeline("screenpyramid.csDepthPyramid1");
    if (!first || !second) return {};
    ME_PROFILE_SCOPE("Render: depth pyramid");
    TargetState& t = targets_[target];
    const RGTextureDesc d = g.desc(depth);
    if (!ensure(t.pyramid, "Depth Pyramid", d.width, d.height, rhi::Format::R32Float, rhi::texture_usage::Storage | rhi::texture_usage::Sampled,
                rhi::VisualizeHint::DepthReversed)) return {};
    struct PyramidParams {
        float depthToEye[4], size[4];
    } p0{}, p1{};
    depthToEye(invProj, p0.depthToEye);
    set4(p0.size, static_cast<float>(d.width), static_cast<float>(d.height), 1.0f);
    const uint32_t w3 = std::max(d.width >> 3, 1u), h3 = std::max(d.height >> 3, 1u);
    set4(p1.size, static_cast<float>(w3), static_cast<float>(h3), 0.0f);
    rhi::Buffer ub0, ub1;
    uint64_t uo0, uo1;
    if (!uploadParams(frameIndex, &p0, sizeof(p0), ub0, uo0) || !uploadParams(frameIndex, &p1, sizeof(p1), ub1, uo1)) return {};
    const RGTexture pyramid = import(g, "Depth Pyramid", t.pyramid, false);
    const MipImage img = t.pyramid;
    const uint32_t mips = img.mipCount;
    ScreenEffects* self = this;
    g.addPass("Depth Pyramid", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.readWrite(pyramid, RGUsage::StorageReadWrite);
        return [=](RGContext& c) {
            ScreenBindings s0;
            s0.uniform = ub0;
            s0.uniformOffset = uo0;
            s0.uniformSize = sizeof(PyramidParams);
            s0.storageFormat = rhi::Format::R32Float;
            s0.textures[0] = c.view(depth);
            for (uint32_t m = 0; m < 4; ++m) s0.storage[m] = m < mips ? img.mips[m] : rhi::TextureView{};
            self->screenDispatch(c.cmd, first, self->screenSet(frameIndex, s0), (d.width + 15) / 16, (d.height + 15) / 16);
            if (mips <= 4) return;
            rhi::MemoryBarrier mb;
            mb.srcStages = rhi::stage::ComputeShader;
            mb.srcAccess = rhi::access::ShaderStorageWrite;
            mb.dstStages = rhi::stage::ComputeShader;
            mb.dstAccess = rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead;
            c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
            ScreenBindings s1;
            s1.uniform = ub1;
            s1.uniformOffset = uo1;
            s1.uniformSize = sizeof(PyramidParams);
            s1.storageFormat = rhi::Format::R32Float;
            s1.textures[0] = img.mips[3];
            s1.layouts[0] = rhi::Layout::General;
            for (uint32_t m = 0; m < 4; ++m) s1.storage[m] = 4 + m < mips ? img.mips[4 + m] : rhi::TextureView{};
            self->screenDispatch(c.cmd, second, self->screenSet(frameIndex, s1), (w3 + 15) / 16, (h3 + 15) / 16);
        };
    });
    framePyramid_ = pyramid;
    return pyramid;
}

// ================================================================================== the occlusion pyramid

bool ScreenEffects::prepareOcclusionPyramid(uint32_t target, uint32_t width, uint32_t height) {
    frameOcclusionPyramid_ = {};
    if (!ready_ || !width || !height) return false;
    TargetState& t = targets_[target];
    // powers of two, so that a texel of every mip covers whole texels of the one before it
    const uint32_t w = std::bit_ceil((width + 1) / 2), h = std::bit_ceil((height + 1) / 2);
    if (!ensure(t.occlusion, "Occlusion Pyramid", w, h, rhi::Format::R32Float, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, rhi::VisualizeHint::DepthReversed,
                kMaxMipViews)) {
        destroy(t.occlusion);
        return false;
    }
    if (t.occlusionWidth != width || t.occlusionHeight != height) t.occlusion.valid = false;
    t.occlusionWidth = width;
    t.occlusionHeight = height;
    return true;
}

ScreenEffects::OcclusionPyramid ScreenEffects::occlusionPyramid(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end()) return {};
    const TargetState& t = it->second;
    return {t.occlusion.view, t.occlusionViewProj, t.occlusionWidth, t.occlusionHeight, t.occlusion.mipCount, t.occlusion.valid};
}

RGTexture ScreenEffects::occlusionPyramidTexture(RenderGraph& g, uint32_t target) {
    if (!frameOcclusionPyramid_) frameOcclusionPyramid_ = import(g, "Occlusion Pyramid", targets_[target].occlusion, true);
    return frameOcclusionPyramid_;
}

bool ScreenEffects::recordOcclusionPyramid(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& viewProj) {
    const RGTextureDesc d = g.desc(depth);
    const bool ms = d.samples > 1;
    const rhi::Pipeline first = screenPipeline(ms ? "occlusion.csOcclusionPyramidMS" : "occlusion.csOcclusionPyramid");
    const rhi::Pipeline next = screenPipeline("occlusion.csOcclusionPyramid");
    TargetState& t = targets_[target];
    if (!first || !next || !t.occlusion.image || t.occlusionWidth != d.width || t.occlusionHeight != d.height) return false;
    // four mips per dispatch; the source: the depth buffer, then the last mip written (its part over the screen)
    struct Step {
        rhi::Buffer buffer;
        uint64_t offset = 0;
        uint32_t width = 0, height = 0;
    };
    constexpr uint32_t kSteps = (kMaxMipViews + 3) / 4;
    std::array<Step, kSteps> steps{};
    uint32_t w = d.width, h = d.height;
    for (uint32_t i = 0; i * 4 < t.occlusion.mipCount; ++i) {
        OcclusionParams params;
        set4(params.size, static_cast<float>(w), static_cast<float>(h), static_cast<float>(d.samples), 65536.0f);
        steps[i].width = w;
        steps[i].height = h;
        if (!uploadParams(frameIndex, &params, sizeof(params), steps[i].buffer, steps[i].offset)) return false;
        w = (w + 15) / 16;
        h = (h + 15) / 16;
    }
    const RGTexture pyramid = occlusionPyramidTexture(g, target);
    const MipImage img = t.occlusion;
    ScreenEffects* self = this;
    g.addPass("Occlusion Pyramid", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.readWrite(pyramid, RGUsage::StorageReadWrite);
        b.sideEffects();  // the next frame reads it too
        return [=](RGContext& c) {
            for (uint32_t i = 0; i * 4 < img.mipCount; ++i) {
                if (i > 0)
                    c.cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::ComputeShader,
                                                     rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead});
                ScreenBindings s;
                s.uniform = steps[i].buffer;
                s.uniformOffset = steps[i].offset;
                s.uniformSize = sizeof(OcclusionParams);
                s.storageFormat = rhi::Format::R32Float;
                if (i > 0) {
                    s.textures[0] = img.mips[i * 4 - 1];
                    s.layouts[0] = rhi::Layout::General;
                } else {
                    s.textures[ms ? 1 : 0] = c.view(depth);
                }
                for (uint32_t m = 0; m < 4; ++m) s.storage[m] = i * 4 + m < img.mipCount ? img.mips[i * 4 + m] : rhi::TextureView{};
                self->screenDispatch(c.cmd, i > 0 ? next : first, self->screenSet(frameIndex, s), (steps[i].width + 15) / 16, (steps[i].height + 15) / 16);
            }
        };
    });
    t.occlusionViewProj = viewProj;
    t.occlusion.valid = true;
    return true;
}

bool ScreenEffects::prepareShadowPyramid(uint32_t resolution, uint32_t cascades, Vec3 origin) {
    frameShadowPyramid_ = {};
    if (!ready_ || resolution < 8 || cascades == 0 || cascades > kShadowPyramidCascades) return false;
    const uint32_t part = std::bit_ceil((resolution + 3) / 4);  // texels a side; two parts beside each other, two below
    const uint32_t mips = std::min<uint32_t>(static_cast<uint32_t>(std::countr_zero(part)) + 1, kMaxMipViews);
    const uint32_t w = cascades > 1 ? part * 2 : part, h = cascades > 2 ? part * 2 : part;
    const rhi::Texture before = shadowPyramidImage_.image;
    if (!ensure(shadowPyramidImage_, "Shadow Occlusion Pyramid", w, h, rhi::Format::R32Float, rhi::texture_usage::Storage | rhi::texture_usage::Sampled,
                rhi::VisualizeHint::DepthReversed, mips)) {
        destroy(shadowPyramidImage_);
        shadowPyramid_ = {};
        return false;
    }
    if (shadowPyramidImage_.image != before || shadowPyramidResolution_ != resolution || lengthSq(origin - shadowPyramidOrigin_) > 0.0f)
        for (bool& valid : shadowPyramid_.valid) valid = false;
    shadowPyramidResolution_ = resolution;
    shadowPyramidOrigin_ = origin;
    shadowPyramid_.view = shadowPyramidImage_.view;
    shadowPyramid_.size = static_cast<float>(resolution) * 0.5f;  // (mip 0 covers 4 x 4 texels of the map: 2 x 2 of these)
    shadowPyramid_.mips = shadowPyramidImage_.mipCount;
    for (uint32_t c = 0; c < kShadowPyramidCascades; ++c) {
        shadowPyramid_.place[c][0] = (c & 1) * part * 2;
        shadowPyramid_.place[c][1] = (c >> 1) * part * 2;
    }
    return true;
}

RGTexture ScreenEffects::shadowPyramidTexture(RenderGraph& g) {
    if (!frameShadowPyramid_) frameShadowPyramid_ = import(g, "Shadow Occlusion Pyramid", shadowPyramidImage_, true);
    return frameShadowPyramid_;
}

bool ScreenEffects::recordShadowPyramid(RenderGraph& g, uint32_t frameIndex, RGTexture cascades, std::span<const ShadowLayer> layers) {
    if (!shadowPyramidImage_.image || !cascades || layers.empty()) return false;
    std::vector<PyramidPart> parts;
    for (const ShadowLayer& l : layers)
        parts.push_back({l.view, 0, 0, shadowPyramidResolution_, shadowPyramid_.place[l.cascade][0], shadowPyramid_.place[l.cascade][1], shadowPyramidImage_.mipCount});
    if (!recordShadowParts(g, frameIndex, "Shadow Occlusion Pyramid", cascades, shadowPyramidTexture(g), shadowPyramidImage_, parts)) return false;
    for (const ShadowLayer& l : layers) {
        shadowPyramid_.viewProj[l.cascade] = l.viewProj;
        shadowPyramid_.valid[l.cascade] = true;
    }
    shadowPyramidImage_.valid = true;
    return true;
}

uint32_t ScreenEffects::atlasTileMips(uint32_t size) { return static_cast<uint32_t>(std::countr_zero(std::max(size / 4, 1u))) + 1; }

bool ScreenEffects::prepareAtlasPyramid(uint32_t atlasSize, Vec3 origin, bool& lost) {
    frameAtlasPyramid_ = {};
    lost = false;
    if (!ready_ || atlasSize < 64 || !std::has_single_bit(atlasSize)) return false;  // (the settings only have powers of two)
    const rhi::Texture before = atlasPyramidImage_.image;
    const uint32_t size = atlasSize / 4;
    // (the largest tiles are a quarter of the atlas)
    if (!ensure(atlasPyramidImage_, "Local Shadow Occlusion Pyramid", size, size, rhi::Format::R32Float, rhi::texture_usage::Storage | rhi::texture_usage::Sampled,
                rhi::VisualizeHint::DepthReversed, atlasTileMips(atlasSize / 4))) {
        destroy(atlasPyramidImage_);
        lost = true;
        return false;
    }
    lost = atlasPyramidImage_.image != before || lengthSq(origin - atlasPyramidOrigin_) > 0.0f;
    atlasPyramidOrigin_ = origin;
    return true;
}

RGTexture ScreenEffects::atlasPyramidTexture(RenderGraph& g) {
    if (!frameAtlasPyramid_) frameAtlasPyramid_ = import(g, "Local Shadow Occlusion Pyramid", atlasPyramidImage_, true);
    return frameAtlasPyramid_;
}

bool ScreenEffects::recordAtlasPyramid(RenderGraph& g, uint32_t frameIndex, RGTexture atlas, rhi::TextureView atlasView, std::span<const AtlasTile> tiles) {
    if (!atlasPyramidImage_.image || !atlas || tiles.empty()) return false;
    std::vector<PyramidPart> parts;
    for (const AtlasTile& t : tiles) parts.push_back({atlasView, t.x, t.y, t.size, t.x / 2, t.y / 2, std::min(atlasTileMips(t.size), atlasPyramidImage_.mipCount)});
    if (!recordShadowParts(g, frameIndex, "Local Shadow Occlusion Pyramid", atlas, atlasPyramidTexture(g), atlasPyramidImage_, parts)) return false;
    atlasPyramidImage_.valid = true;
    return true;
}

bool ScreenEffects::recordShadowParts(RenderGraph& g, uint32_t frameIndex, const char* name, RGTexture source, RGTexture pyramid, const MipImage& image,
                                      std::span<const PyramidPart> parts) {
    const rhi::Pipeline first = screenPipeline("occlusion.csShadowPyramid"), next = screenPipeline("occlusion.csOcclusionPyramid");
    if (!first || !next) return false;
    struct Step {
        rhi::TextureView source;  // of the first step: the shadow map
        uint32_t from = 0;        // the first mip written: 0, 4, 8 ...
        rhi::Buffer buffer;
        uint64_t offset = 0;
        uint32_t groups = 0, count = 0;
    };
    // parts that one dispatch can fill: of one source and size (tiles come in a few sizes, the largest first)
    std::vector<std::pair<size_t, size_t>> runs;  // parts [first, last)
    uint32_t mips = 0;
    for (size_t p = 0; p < parts.size(); ++p) {
        mips = std::max(mips, parts[p].mips);
        const PyramidPart& head = parts[runs.empty() ? 0 : runs.back().first];
        if (runs.empty() || parts[p].source != head.source || parts[p].size != head.size || p - runs.back().first >= kPyramidParts) runs.push_back({p, p});
        runs.back().second = p + 1;
    }
    std::vector<Step> steps;  // (step by step, every run in each)
    for (uint32_t to = 0; to < mips; to += 4)
        for (const auto& [begin, end] : runs) {
            const PyramidPart& head = parts[begin];
            if (to >= head.mips) continue;
            const uint32_t from = to - 1;  // the mip read
            // (of the source: what the mips before it left of the part)
            const uint32_t size = to == 0 ? head.size : (head.size + (2u << to) - 1) >> (to + 1);
            OcclusionParams params;
            set4(params.size, static_cast<float>(size), static_cast<float>(size), 1.0f, static_cast<float>(1u << (head.mips - 1 - to)));
            for (size_t k = begin; k < end; ++k) {
                const PyramidPart& p = parts[k];
                set4(params.places[k - begin], static_cast<float>(to > 0 ? p.toX >> (from + 1) : p.x), static_cast<float>(to > 0 ? p.toY >> (from + 1) : p.y),
                     static_cast<float>(p.toX >> (to + 1)), static_cast<float>(p.toY >> (to + 1)));
            }
            Step& s = steps.emplace_back();
            s.source = head.source;
            s.from = to;
            s.groups = to == 0 ? (size + 31) / 32 : (size + 15) / 16;
            s.count = static_cast<uint32_t>(end - begin);
            if (!uploadParams(frameIndex, &params, sizeof(params), s.buffer, s.offset)) return false;
        }
    const MipImage img = image;
    ScreenEffects* self = this;
    g.addPass(name, RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(source);
        b.readWrite(pyramid, RGUsage::StorageReadWrite);
        b.sideEffects();  // later frames read it too
        return [=, steps = std::move(steps)](RGContext& c) {
            uint32_t last = 0;
            for (const Step& step : steps) {
                if (step.from != last)
                    c.cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::ComputeShader,
                                                     rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead});
                last = step.from;
                ScreenBindings s;
                s.uniform = step.buffer;
                s.uniformOffset = step.offset;
                s.uniformSize = sizeof(OcclusionParams);
                s.storageFormat = rhi::Format::R32Float;
                s.textures[0] = step.from > 0 ? img.mips[step.from - 1] : step.source;
                if (step.from > 0) s.layouts[0] = rhi::Layout::General;
                for (uint32_t m = 0; m < 4; ++m) s.storage[m] = step.from + m < img.mipCount ? img.mips[step.from + m] : rhi::TextureView{};
                self->screenDispatch(c.cmd, step.from > 0 ? next : first, self->screenSet(frameIndex, s), step.groups, step.groups, step.count);
            }
        };
    });
    return true;
}

RGTexture ScreenEffects::colorHistory(RenderGraph& g, uint32_t target) {
    if (frameHistory_) return frameHistory_;
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.history.valid || it->second.historyExposure <= 0.0f) return {};
    frameHistory_ = import(g, "Color History", it->second.history, true);
    return frameHistory_;
}

float ScreenEffects::colorHistoryExposure(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() ? it->second.historyExposure : 0.0f;
}

uint32_t ScreenEffects::depthPyramidMips(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() ? it->second.pyramid.mipCount : 0;
}

bool ScreenEffects::colorHistoryHasMips(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.historyMips;
}

RGTexture ScreenEffects::recordColorHistory(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color, float preExposure) {
    if (!ready_ || !color || !framePyramid_) return {};
    ME_PROFILE_SCOPE("Render: color history");
    TargetState& t = targets_[target];
    const RGTextureDesc d = g.desc(color);
    if (t.history.image && (t.history.width != d.width || t.history.height != d.height)) {
        // a new image: this frame's materials must not read it for the reflections (frame set binding 24) before
        // it is written, so SSR is off this frame
        frameHistory_ = {};
        frameSSR_ = {};
        t.ssrActive = false;
    }
    if (!ensure(t.history, "Color History", d.width, d.height, kHdr, rhi::texture_usage::Storage | rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst))
        return {};
    const RGTexture history = frameHistory_ ? frameHistory_ : import(g, "Color History", t.history, false);
    frameHistory_ = {};
    if (!recordColorMips(g, frameIndex, "Color History", color, framePyramid_, nullptr, t.history, history)) return {};
    t.history.valid = true;
    t.historyMips = true;  // (also the depth in alpha)
    t.historyExposure = preExposure;
    return history;
}

RGTexture ScreenEffects::recordSceneBehind(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color, RGTexture depth, const Mat4& invProj, RGTexture behind) {
    if (!ready_ || !color || !depth) return {};
    ME_PROFILE_SCOPE("Render: scene behind glass");
    MipImage& image = targets_[target].behind;
    if (!behind) {
        const RGTextureDesc d = g.desc(color);
        if (!ensure(image, "Scene Behind Glass", d.width, d.height, kHdr, rhi::texture_usage::Storage | rhi::texture_usage::Sampled)) return {};
        behind = import(g, "Scene Behind Glass", image, false);
    }
    return recordColorMips(g, frameIndex, "Scene Behind Glass", color, depth, &invProj, image, behind) ? behind : RGTexture{};
}

// color with mips and the view depth in alpha (shaders/screenhistory.slang). depth: mip 0 of the depth pyramid, or with
// invProj the depth buffer.
bool ScreenEffects::recordColorMips(RenderGraph& g, uint32_t frameIndex, const char* name, RGTexture color, RGTexture depth, const Mat4* invProj, const MipImage& image,
                                    RGTexture target) {
    const rhi::Pipeline first = screenPipeline("screenhistory.csColorHistory0"), second = screenPipeline("screenhistory.csColorHistory1");
    if (!first || !second) return false;
    const RGTextureDesc d = g.desc(color);
    struct HistoryParams {
        float size[4], depthToEye[4];
    } p0{}, p1{};
    set4(p0.size, static_cast<float>(d.width), static_cast<float>(d.height), invProj ? 1.0f : 0.0f);
    if (invProj) depthToEye(*invProj, p0.depthToEye);
    const uint32_t w3 = std::max(d.width >> 3, 1u), h3 = std::max(d.height >> 3, 1u);
    set4(p1.size, static_cast<float>(w3), static_cast<float>(h3));
    rhi::Buffer ub0, ub1;
    uint64_t uo0, uo1;
    if (!uploadParams(frameIndex, &p0, sizeof(p0), ub0, uo0) || !uploadParams(frameIndex, &p1, sizeof(p1), ub1, uo1)) return false;
    const MipImage img = image;
    const uint32_t count = img.mipCount;
    const bool chain = count > 4;
    ScreenEffects* self = this;
    g.addPass(name, RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(depth);
        b.readWrite(target, RGUsage::StorageReadWrite);
        return [=](RGContext& c) {
            ScreenBindings s0;
            s0.uniform = ub0;
            s0.uniformOffset = uo0;
            s0.uniformSize = sizeof(HistoryParams);
            s0.textures[0] = c.view(color);
            s0.textures[1] = c.view(depth);
            for (uint32_t m = 0; m < 4; ++m) s0.storage[m] = m < count ? img.mips[m] : rhi::TextureView{};
            self->screenDispatch(c.cmd, first, self->screenSet(frameIndex, s0), (d.width + 15) / 16, (d.height + 15) / 16);
            if (!chain) return;
            rhi::MemoryBarrier mb;
            mb.srcStages = rhi::stage::ComputeShader;
            mb.srcAccess = rhi::access::ShaderStorageWrite;
            mb.dstStages = rhi::stage::ComputeShader;
            mb.dstAccess = rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead;
            c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
            ScreenBindings s1;
            s1.uniform = ub1;
            s1.uniformOffset = uo1;
            s1.uniformSize = sizeof(HistoryParams);
            s1.textures[0] = img.mips[3];
            s1.layouts[0] = rhi::Layout::General;
            for (uint32_t m = 0; m < 4; ++m) s1.storage[m] = 4 + m < count ? img.mips[4 + m] : rhi::TextureView{};
            self->screenDispatch(c.cmd, second, self->screenSet(frameIndex, s1), (w3 + 15) / 16, (h3 + 15) / 16);
        };
    });
    return true;
}

void ScreenEffects::destroy(Image& image) {
    if (!image.image) return;
    const Image old = image;
    image = Image{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

void ScreenEffects::destroyTarget(TargetState& t) {
    destroy(t.ao);
    destroy(t.ssr);
    destroy(t.reflections);
    destroy(t.filtered);
    destroy(t.smoothness);
    for (Image* images : {t.resolved, t.resolvedState})
        for (uint32_t i = 0; i < 2; ++i) destroy(images[i]);
    destroy(t.history);
    destroy(t.behind);
    destroy(t.pyramid);
    destroy(t.occlusion);
    destroy(t.contact);
    for (FocusSlot& f : t.focus.slots) {
        if (f.readback) ctx_->destroyBuffer(f.readback);
        f = {};
    }
    for (RangeSlot& r : t.range) {
        if (r.readback) ctx_->destroyBuffer(r.readback);
        r = RangeSlot{};
    }
}

void ScreenEffects::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void ScreenEffects::shutdown() {
    if (!ctx_) return;
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    destroy(shadowPyramidImage_);
    shadowPyramid_ = {};
    destroy(atlasPyramidImage_);
    rhi::Device& device = *ctx_;
    for (auto& [entry, p] : screenPipelines_)
        if (p) device.destroyPipeline(p);
    screenPipelines_.clear();
    for (FrameSets& f : screenFrames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        f = FrameSets{};
    }
    if (screenLayout_) device.destroyPipelineLayout(screenLayout_);
    if (screenSetLayout_) device.destroySetLayout(screenSetLayout_);
    if (linearMip_) device.destroySampler(linearMip_);
    if (pointMip_) device.destroySampler(pointMip_);
    screenLayout_ = {};
    screenSetLayout_ = {};
    linearMip_ = pointMip_ = {};
    for (Image* i : {&white_, &black_}) {
        if (i->view) device.destroyView(i->view);
        if (i->image) device.destroyTexture(i->image);
        *i = Image{};
    }
    for (MipImage& i : dummyStorage_) destroy(i);
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

bool ScreenEffects::ensure(Image& image, const char* name, uint32_t width, uint32_t height, rhi::TextureUsage usage, rhi::Format format,
                           rhi::VisualizeHint visualize) {
    if (image.image && image.width == width && image.height == height && image.format == format) return true;
    destroy(image);
    rhi::TextureDesc ici;
    ici.format = format;
    ici.width = width;
    ici.height = height;
    ici.mips = 1;
    ici.layers = 1;
    ici.usage = usage;
    ici.name = name;
    ici.visualize = visualize;
    image.image = ctx_->createTexture(ici);
    if (!image.image) return false;
    const rhi::Texture vciTexture = image.image;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Tex2D;
    vci.format = format;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = 1;
    if (!(image.view = ctx_->createView(vciTexture, vci))) return false;
    image.width = width;
    image.height = height;
    image.format = format;
    image.valid = false;
    return true;
}

RGTexture ScreenEffects::import(RenderGraph& g, const char* name, Image& image, bool keep) {
    RGImportedTexture s;
    s.image = image.image;
    s.view = image.view;
    s.layout = keep && image.valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    s.finalLayout = rhi::Layout::ShaderReadOnly;
    s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    image.valid = true;
    return g.importTexture(name, {image.width, image.height, image.format == rhi::Format::Undefined ? kHdr : image.format}, s);
}

bool ScreenEffects::wantsAO(const EnvironmentSettings& env, const QualityLevel& q) const {
    return ready_ && q.ambientOcclusion && env.ambientOcclusion.intensity > 0.0f;
}

bool ScreenEffects::wantsSSR(const EnvironmentSettings& env, const QualityLevel& q) const {
    return ready_ && q.screenSpaceReflections && q.ssrQuality > 0 && env.ssr.enabled && env.ssr.intensity > 0.0f;
}

rhi::TextureView ScreenEffects::occlusionView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.aoActive ? it->second.ao.view : white_.view;
}

rhi::TextureView ScreenEffects::reflectionsView(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.ssrActive) return black_.view;
    if (it->second.reflectionsFiltered) return it->second.filtered.view;
    if (it->second.reflectionsResolved) return it->second.resolved[it->second.resolvedNow].view;
    return it->second.reflectionsTraced ? it->second.reflections.view : it->second.ssr.view;
}

rhi::TextureView ScreenEffects::reflectionHistoryView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.ssrActive && it->second.reflectionHistory && it->second.history.view ? it->second.history.view : black_.view;
}

float ScreenEffects::reflectionsExposureRatio(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.ssrActive ? it->second.ssrExposureRatio : 0.0f;
}

uint32_t ScreenEffects::colorHistoryMips(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.historyMips ? it->second.history.mipCount : 1u;
}

// ================================================================================== shadows

namespace {
// shadowfx.slang: ShadowFxParams
struct ShadowFxParams {
    float invViewProj[16], viewProj[16], view[16];
    float camera[4], target[4], sun[4], params[4], depthToEye[4];
};
static_assert(sizeof(ShadowFxParams) == 3 * 64 + 5 * 16);
// the depth range buffer: min, ~max, then DepthFit::kBins pixel counts
constexpr uint64_t kRangeBytes = (2 + DepthFit::kBins) * 4;
}  // namespace

// Eye depth of a raw depth d from the inverse projection: -(x d + y) / (z d + w).
void ScreenEffects::depthToEye(const Mat4& invProj, float out[4]) {
    out[0] = invProj.m[2][2];
    out[1] = invProj.m[3][2];
    out[2] = invProj.m[2][3];
    out[3] = invProj.m[3][3];
}

void ScreenEffects::recordDepthRange(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture depth, const Mat4& invProj, float nearPlane,
                                     float shadowDistance) {
    if (!ready_ || !depth || frameIndex >= rhi::Device::kFramesInFlight) return;
    RGGroup group(g, "Depth Range");
    const rhi::Pipeline pipeline = post_->computePipeline("shadowfx.csDepthRange");
    if (!pipeline) return;
    TargetState& t = targets_[target];
    RangeSlot& slot = t.range[frameIndex];
    if (!slot.readback) {
        slot.readback = ctx_->createBuffer({kRangeBytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Depth Range Readback"});
        if (!slot.readback) return;
        slot.mapped = ctx_->mapped(slot.readback);
    }
    const RGTextureDesc d = g.desc(depth);
    post_->beginFrame(frameIndex);
    ShadowFxParams p{};
    p.target[0] = static_cast<float>(d.width);
    p.target[1] = static_cast<float>(d.height);
    p.target[2] = 1.0f / static_cast<float>(std::max(d.width, 1u));
    p.target[3] = 1.0f / static_cast<float>(std::max(d.height, 1u));
    set4(p.params, nearPlane, shadowDistance);
    depthToEye(invProj, p.depthToEye);
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    RGBuffer range;
    g.addPass("Depth Range Clear", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        range = b.createBuffer("Depth Range", kRangeBytes);
        b.write(range, RGUsage::TransferDst);
        return [range](RGContext& c) {
            c.cmd.fillBuffer(c.buffer(range), c.bufferOffset(range), 8, 0xFFFFFFFFu);  // min, ~max
            c.cmd.fillBuffer(c.buffer(range), c.bufferOffset(range) + 8, kRangeBytes - 8, 0);  // the histogram
        };
    });
    PostProcess* kit = post_;
    const uint32_t gx = (d.width + 31) / 32, gy = (d.height + 31) / 32;
    g.addPass("Depth Range", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.write(range, RGUsage::StorageReadWrite);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(ShadowFxParams);
            sb.textures[0] = c.view(depth);
            sb.histogram = c.buffer(range);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch(std::max(gx, 1u), std::max(gy, 1u), 1);
        };
    });
    const rhi::Buffer readback = slot.readback;
    g.addPass("Depth Range Readback", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(range, RGUsage::TransferSrc);
        b.sideEffects();
        return [range, readback](RGContext& c) {
            rhi::BufferCopy region{c.bufferOffset(range), 0, kRangeBytes};
            c.cmd.copyBuffer(c.buffer(range), readback, std::span<const rhi::BufferCopy>(&region, 1));
            rhi::MemoryBarrier mb;
            mb.srcStages = rhi::stage::AllTransfer;
            mb.srcAccess = rhi::access::TransferWrite;
            mb.dstStages = rhi::stage::Host;
            mb.dstAccess = rhi::access::HostRead;
            c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
        };
    });
    slot.invProj = invProj;
    slot.binNear = nearPlane;
    slot.binFar = shadowDistance;
    slot.written = true;
}

DepthFit ScreenEffects::depthRange(uint32_t target, uint32_t frameIndex) {
    DepthFit fit;
    auto it = targets_.find(target);
    if (it == targets_.end() || frameIndex >= rhi::Device::kFramesInFlight) return fit;
    RangeSlot& slot = it->second.range[frameIndex];
    if (!slot.written || !slot.mapped) return fit;
    ctx_->invalidate(slot.readback, 0, UINT64_MAX);
    uint32_t bits[2 + DepthFit::kBins];
    std::memcpy(bits, slot.mapped, sizeof(bits));
    if (bits[0] == 0xFFFFFFFFu || bits[1] == 0xFFFFFFFFu) return fit;  // nothing but background
    std::memcpy(fit.bins, bits + 2, sizeof(fit.bins));
    fit.binNear = slot.binNear;
    fit.binFar = slot.binFar;
    float nearRaw, farRaw;  // (reversed: the nearest depth is the largest)
    const uint32_t nearBits = ~bits[1];
    std::memcpy(&nearRaw, &nearBits, 4);
    std::memcpy(&farRaw, &bits[0], 4);
    float e[4];
    depthToEye(slot.invProj, e);
    auto eye = [&](float d) { return -(e[0] * d + e[1]) / (e[2] * d + e[3]); };
    fit.nearZ = eye(nearRaw);
    fit.farZ = eye(farRaw);
    fit.valid = std::isfinite(fit.nearZ) && std::isfinite(fit.farZ) && fit.farZ > 0.0f && fit.farZ >= fit.nearZ;
    return fit;
}

void ScreenEffects::resetDepthRange(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    for (RangeSlot& r : it->second.range) r.written = false;
}

void ScreenEffects::recordContactShadows(RenderGraph& g, uint32_t target, uint32_t frameIndex, const ContactShadowSettings& s, uint32_t steps,
                                         const Camera& cam, const Mat4& invProj, Vec3 towardsSun, RGTexture depth, RGTexture normals, bool temporal) {
    frameContact_ = {};
    contactTraced_ = false;
    TargetState& t = targets_[target];
    t.contactActive = false;
    if (!ready_ || !depth || steps == 0) return;
    const rhi::Pipeline pipeline = post_->computePipeline("shadowfx.csContactShadows");
    if (!pipeline) return;
    ME_PROFILE_SCOPE("Render: contact shadows");
    const RGTextureDesc d = g.desc(depth);
    if (!ensure(t.contact, "Contact Shadows", d.width, d.height, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, rhi::Format::RGBA8Unorm)) return;
    post_->beginFrame(frameIndex);
    ShadowFxParams p{};
    std::memcpy(p.invViewProj, &cam.invViewProj.m[0][0], 64);
    std::memcpy(p.viewProj, &cam.viewProj.m[0][0], 64);
    std::memcpy(p.view, &cam.view.m[0][0], 64);
    set4(p.camera, cam.position.x, cam.position.y, cam.position.z, normals ? 1.0f : 0.0f);  // w = 1: normals bound
    set4(p.target, static_cast<float>(d.width), static_cast<float>(d.height), 1.0f / static_cast<float>(std::max(d.width, 1u)),
         1.0f / static_cast<float>(std::max(d.height, 1u)));
    const Vec3 sun = normalize(towardsSun);
    set4(p.sun, sun.x, sun.y, sun.z, temporal ? static_cast<float>(t.contactFrame++ % 64) : -1.0f);
    set4(p.params, s.length, s.thickness, s.distance, static_cast<float>(steps));
    depthToEye(invProj, p.depthToEye);
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture out = import(g, "Contact Shadows", t.contact, false);
    PostProcess* kit = post_;
    const uint32_t w = d.width, h = d.height;
    g.addPass("Contact Shadows", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        if (normals) b.read(normals);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(ShadowFxParams);
            sb.textures[0] = c.view(depth);
            if (normals) sb.textures[1] = c.view(normals);
            sb.storage = c.view(out);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    frameContact_ = out;
    t.contactActive = true;
}

void ScreenEffects::recordTracedShadows(RenderGraph& g, uint32_t target, uint32_t width, uint32_t height, const std::function<bool(RGTexture out)>& trace) {
    frameContact_ = {};
    contactTraced_ = false;
    TargetState& t = targets_[target];
    t.contactActive = false;
    if (!ready_ || !ensure(t.contact, "Contact Shadows", width, height, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, rhi::Format::RGBA8Unorm))
        return;
    const RGTexture out = import(g, "Traced Shadows", t.contact, false);
    if (!trace(out)) return;
    frameContact_ = out;
    contactTraced_ = t.contactActive = true;
}

rhi::TextureView ScreenEffects::contactShadowView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.contactActive ? it->second.contact.view : white_.view;
}

// ================================================================================== AO, SSR

void ScreenEffects::recordOcclusion(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam,
                                    RGTexture depth, RGTexture normals, bool temporal, float detail, float detailByDepth, bool normalMaps) {
    frameAO_ = {};
    TargetState& t = targets_[target];
    t.aoActive = false;
    if (!ready_ || !depth || !normals) return;
    ME_PROFILE_SCOPE("Render: ambient occlusion");
    RGGroup group(g, "GTAO");
    const RGTextureDesc full = g.desc(depth);
    const uint32_t w = std::max(1u, full.width / 2), h = std::max(1u, full.height / 2);
    if (!ensure(t.ao, "AO", w, h, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, rhi::Format::RGBA16Float, rhi::VisualizeHint::Mask)) return;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, w, h, full.width, full.height);
    const AmbientOcclusionSettings& ao = env.ambientOcclusion;
    // w: the frame (the noise turns, TAA averages it), or -1 without TAA (always the same noise)
    set4(p.params0, std::max(ao.radius, 0.05f), std::max(ao.intensity, 0.0f), std::clamp(ao.thickness, 0.0f, 1.0f),
         temporal ? static_cast<float>(t.frame++ % 64) : -1.0f);
    if (detail > 0.0f || detailByDepth > 0.0f) set4(p.params1, std::max(detail, 0.0f), std::max(detailByDepth, 0.0f), 0.0f, 0.0f);
    else set4(p.params1, 1.0e6f, 0.0f, 0.0f, 0.0f);
    p.normals[2] = normalMaps ? 1.0f : 0.0f;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture raw = g.createTexture("AO (raw)", {w, h, kHdr});
    const RGTexture out = import(g, "Ambient Occlusion", t.ao, false);
    PostProcess* kit = post_;
    const rhi::Pipeline gtao = post_->computePipeline("screenfx.csGTAO"), blur = post_->computePipeline("screenfx.csAOBlur");
    auto dispatch = [kit, frameIndex, ub, uo, w, h](RGContext& c, rhi::Pipeline pipeline, PostProcess::SetBindings sb) {
        rhi::ResourceSet set = kit->allocateSet(frameIndex);
        if (!set || !pipeline) return;
        sb.uniform = ub;
        sb.uniformOffset = uo;
        sb.uniformSize = sizeof(FxParams);
        kit->writeSet(set, sb);
        c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
        c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
        c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    g.addPass("GTAO", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(normals);
        b.write(raw, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(normals);
            sb.storage = c.view(raw);
            dispatch(c, gtao, sb);
        };
    });
    g.addPass("GTAO Blur", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(raw);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = c.view(depth);
            sb.textures[2] = c.view(raw);
            sb.storage = c.view(out);
            dispatch(c, blur, sb);
        };
    });
    frameAO_ = out;
    t.aoActive = true;
}

void ScreenEffects::recordReflections(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam,
                                      RGTexture depth, RGTexture normals, float preExposure,
                                      const std::function<bool(RGTexture screen, RGTexture out)>& traced, bool screen, float minSmoothness, bool temporal, bool gbuffer, RGTexture motion, bool cut, uint32_t quality,
                                      bool normalMaps) {
    frameSSR_ = {};
    TargetState& t = targets_[target];
    t.ssrActive = t.reflectionsTraced = t.reflectionHistory = false;
    t.ssrExposureRatio = 0.0f;
    t.reflectionsResolved = t.reflectionsFiltered = false;
    const bool kept = std::exchange(t.resolvedKept, false);
    if (!ready_ || !depth || !normals) return;
    if (screen) recordScreenReflections(g, t, target, frameIndex, env, cam, depth, normals, motion, preExposure, minSmoothness, temporal, quality, normalMaps);
    if (traced) {
        const RGTextureDesc full = g.desc(depth);
        if (ensure(t.reflections, "Reflections", std::max(1u, full.width / 2), std::max(1u, full.height / 2), rhi::texture_usage::Storage | rhi::texture_usage::Sampled,
                   rhi::Format::RGBA16Float, rhi::VisualizeHint::HdrColor)) {
            const RGTexture out = import(g, "Reflections (Traced)", t.reflections, false);
            if (traced(frameSSR_, out)) {
                frameSSR_ = out;
                t.ssrActive = t.reflectionsTraced = true;
            }
        }
    }
    if (gbuffer && frameSSR_) recordReflectionLight(g, t, target, frameIndex, cam, depth, normals, frameSSR_, motion, preExposure, cut || !kept, quality);
}

namespace {
struct ReflectionParams {  // reflections.slang
    float invViewProj[16], viewProj[16], prevViewProj[16];
    float camera[4], target[4], source[4], params[4], params1[4], params2[4];
};
static_assert(sizeof(ReflectionParams) == 3 * 64 + 6 * 16);
}  // namespace

void ScreenEffects::recordReflectionLight(RenderGraph& g, TargetState& t, uint32_t target, uint32_t frameIndex, const Camera& cam, RGTexture depth, RGTexture normals,
                                          RGTexture reflections, RGTexture motion, float preExposure, bool cut, uint32_t quality) {
    const rhi::Pipeline pipeline = screenPipeline("reflections.csReflections");
    if (!pipeline) return;
    const RGTextureDesc full = g.desc(depth), half = g.desc(reflections);
    constexpr rhi::TextureUsage usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
    const uint32_t now = t.resolvedNow ^ 1u, last = t.resolvedNow;
    for (uint32_t i = 0; i < 2; ++i)
        if (!ensure(t.resolved[i], i ? "Reflected Light B" : "Reflected Light A", half.width, half.height, usage, rhi::Format::RGBA16Float, rhi::VisualizeHint::HdrColor) ||
            !ensure(t.resolvedState[i], i ? "Reflected Light State B" : "Reflected Light State A", half.width, half.height, usage))
            return;
    const bool history = !cut && t.resolved[last].valid && t.resolvedState[last].valid && t.resolvedExposure > 0.0f;
    const FxParams f = paramsFor(cam, half.width, half.height, full.width, full.height);
    ReflectionParams p{};
    std::memcpy(p.invViewProj, f.invViewProj, 64), std::memcpy(p.viewProj, f.viewProj, 64), std::memcpy(p.prevViewProj, f.prevViewProj, 64);
    std::memcpy(p.camera, f.camera, 16), std::memcpy(p.target, f.target, 16), std::memcpy(p.source, f.source, 16);
    // (the picture the rays hit and the last reflected light are of the same frame)
    set4(p.params, static_cast<float>(t.resolvedFrame % 64), motion ? 1.0f : 0.0f, history ? preExposure / t.resolvedExposure : 0.0f, static_cast<float>(t.history.mipCount) - 1.0f);
    // (how many texels around each one are averaged with it, how many pixels of the picture one of them is wide, and how many the filter averages)
    set4(p.params1, t.ssrExposureRatio, quality <= 1 ? 5.0f : 8.0f, static_cast<float>(full.width) / static_cast<float>(half.width), quality >= 3 ? 12.0f : 8.0f);
    set4(p.params2, g.desc(normals).width != full.width ? 1.0f : 0.0f);
    rhi::Buffer ub;
    uint64_t uo;
    if (!uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture picture = t.reflectionHistory ? colorHistory(g, target) : RGTexture{};
    const RGTexture light = import(g, "Reflected Light", t.resolved[now], false), state = import(g, "Reflected Light State", t.resolvedState[now], false);
    const RGTexture before = history ? import(g, "Reflected Light (Last Frame)", t.resolved[last], true) : RGTexture{};
    const RGTexture stateBefore = history ? import(g, "Reflected Light State (Last Frame)", t.resolvedState[last], true) : RGTexture{};
    const uint32_t w = half.width, h = half.height;
    ScreenEffects* self = this;
    g.addPass("Reflected Light", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture r : {depth, normals, reflections, picture, before, stateBefore, motion})
            if (r) b.read(r);
        b.write(light, RGUsage::StorageWrite);
        b.write(state, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.uniform = ub, s.uniformOffset = uo, s.uniformSize = sizeof(ReflectionParams);
            const RGTexture read[] = {depth, normals, reflections, picture, before, stateBefore, motion};
            for (uint32_t i = 0; i < std::size(read); ++i)
                if (read[i]) s.textures[i] = c.view(read[i]);
            s.storage[0] = c.view(light), s.storage[1] = c.view(state);
            self->screenDispatch(c.cmd, pipeline, self->screenSet(frameIndex, s), (w + 7) / 8, (h + 7) / 8);
        };
    });
    t.resolvedNow = now;
    t.resolvedKept = t.reflectionsResolved = true;
    t.resolvedExposure = preExposure;
    ++t.resolvedFrame;
    frameSSR_ = light;
    // once more around each texel, for the materials only: the next frame goes on with the light before it, or it would spread from frame to frame
    const rhi::Pipeline filter = screenPipeline("reflections.csReflectionsFilter");
    if (!filter || !ensure(t.filtered, "Reflected Light (Filtered)", half.width, half.height, usage, rhi::Format::RGBA16Float, rhi::VisualizeHint::HdrColor)) return;
    const RGTexture filtered = import(g, "Reflected Light (Filtered)", t.filtered, false);
    g.addPass("Reflected Light Filter", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture r : {depth, normals, light, state}) b.read(r);
        b.write(filtered, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.uniform = ub, s.uniformOffset = uo, s.uniformSize = sizeof(ReflectionParams);
            s.textures[0] = c.view(depth), s.textures[1] = c.view(normals), s.textures[2] = c.view(light), s.textures[6] = c.view(state);
            s.storage[0] = c.view(filtered);
            self->screenDispatch(c.cmd, filter, self->screenSet(frameIndex, s), (w + 7) / 8, (h + 7) / 8);
        };
    });
    t.reflectionsFiltered = true;
    frameSSR_ = filtered;
}

RGTexture ScreenEffects::knownNormals(RenderGraph& g, uint32_t target, uint32_t frameIndex, const Camera& cam, RGTexture depth, RGTexture normals, RGTexture motion, bool cut, uint32_t divisor) {
    TargetState& t = targets_[target];
    frameSmoothness_ = {};
    const bool kept = std::exchange(t.smoothnessKept, false);
    if (!ready_ || !depth || !normals || cut || !kept || !t.smoothness.valid) return {};
    const rhi::Pipeline pipeline = screenPipeline("smoothness.csKnownNormals");
    if (!pipeline) return {};
    const RGTextureDesc full = g.desc(depth);
    if (t.smoothness.width != std::max(1u, full.width / 2) || t.smoothness.height != std::max(1u, full.height / 2)) return {};
    FxParams p = paramsFor(cam, t.smoothness.width, t.smoothness.height, full.width, full.height);
    const uint32_t w = std::max(1u, full.width / divisor), h = std::max(1u, full.height / divisor);
    set4(p.params0, motion ? 1.0f : 0.0f);
    set4(p.params1, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
    rhi::Buffer ub;
    uint64_t uo;
    if (!uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return {};
    frameSmoothness_ = import(g, "Surface Smoothness", t.smoothness, true);
    const RGTexture last = frameSmoothness_;
    const RGTexture out = g.createTexture("Normals and Smoothness", {w, h, kNormalFormat, 1, 1, 1, rhi::VisualizeHint::NormalsWorld});
    ScreenEffects* self = this;
    g.addPass("Normals and Smoothness", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture r : {depth, normals, last, motion})
            if (r) b.read(r);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.uniform = ub, s.uniformOffset = uo, s.uniformSize = sizeof(FxParams);
            s.textures[0] = c.view(depth), s.textures[1] = c.view(normals), s.textures[2] = c.view(last);
            if (motion) s.textures[3] = c.view(motion);
            s.storage[0] = c.view(out);
            self->screenDispatch(c.cmd, pipeline, self->screenSet(frameIndex, s), (w + 7) / 8, (h + 7) / 8);
        };
    });
    return out;
}

void ScreenEffects::recordSmoothness(RenderGraph& g, uint32_t target, uint32_t frameIndex, RGTexture color) {
    if (!ready_ || !color || !framePyramid_) return;
    const rhi::Pipeline pipeline = screenPipeline("smoothness.csSmoothness");
    if (!pipeline) return;
    TargetState& t = targets_[target];
    const RGTextureDesc full = g.desc(color);
    const uint32_t w = std::max(1u, full.width / 2), h = std::max(1u, full.height / 2);
    if (t.smoothness.width != w || t.smoothness.height != h) frameSmoothness_ = {};
    if (!ensure(t.smoothness, "Surface Smoothness", w, h, rhi::texture_usage::Storage | rhi::texture_usage::Sampled)) return;
    FxParams p{};
    set4(p.target, static_cast<float>(w), static_cast<float>(h));
    set4(p.source, static_cast<float>(full.width), static_cast<float>(full.height));
    rhi::Buffer ub;
    uint64_t uo;
    if (!uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture pyramid = framePyramid_, out = frameSmoothness_ ? frameSmoothness_ : import(g, "Surface Smoothness", t.smoothness, false);
    frameSmoothness_ = {};
    ScreenEffects* self = this;
    g.addPass("Surface Smoothness", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(pyramid);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenBindings s;
            s.uniform = ub, s.uniformOffset = uo, s.uniformSize = sizeof(FxParams);
            s.textures[0] = c.view(color), s.textures[1] = c.view(pyramid);
            s.storage[0] = c.view(out);
            self->screenDispatch(c.cmd, pipeline, self->screenSet(frameIndex, s), (w + 7) / 8, (h + 7) / 8);
        };
    });
    t.smoothnessKept = true;
}

void ScreenEffects::recordScreenReflections(RenderGraph& g, TargetState& t, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env,
                                            const Camera& cam, RGTexture depth, RGTexture normals, RGTexture motion, float preExposure, float minSmoothness, bool temporal, uint32_t quality, bool normalMaps) {
    // no image of last frame yet: nothing to reflect (next frame will have one). Materials blur the reflection with its
    // mips (their roughness), so a history without them (made before SSR was on) does not count either.
    if (!t.history.valid || !t.historyMips || t.historyExposure <= 0.0f) return;
    const RGTexture history = colorHistory(g, target);  // shared with SSGI (imported once per view)
    if (!history) return;
    ME_PROFILE_SCOPE("Render: screen-space reflections");
    const RGTextureDesc full = g.desc(depth);
    const uint32_t part = reflectionDivisor(quality);
    const uint32_t w = std::max(1u, full.width / part), h = std::max(1u, full.height / part);
    if (!ensure(t.ssr, "SSR", w, h, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, rhi::Format::RGBA16Float, rhi::VisualizeHint::HdrColor)) return;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, w, h, full.width, full.height);
    const ScreenSpaceReflectionsSettings& s = env.ssr;
    set4(p.params0, std::max(s.maxDistance, 1.0f), std::max(s.thickness, 0.01f), std::clamp(s.intensity, 0.0f, 1.0f), minSmoothness);
    set4(p.params1, temporal ? static_cast<float>(t.reflectionsFrame++ % 64) : 0.0f, static_cast<float>(t.resolvedFrame % 64), motion ? 1.0f : 0.0f, quality >= 4 ? 64.0f : quality >= 3 ? 48.0f : 24.0f);
    set4(p.normals, static_cast<float>(g.desc(normals).width), static_cast<float>(g.desc(normals).height), normalMaps ? 1.0f : 0.0f);
    // the color is read by the materials (binding 24), after this frame's history replaced last frame's exposure
    t.ssrExposureRatio = preExposure / t.historyExposure;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture out = import(g, "Screen-Space Reflections", t.ssr, false);
    PostProcess* kit = post_;
    const rhi::Pipeline pipeline = post_->computePipeline("screenfx.csSSR");
    g.addPass("SSR", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(normals);
        b.read(history);
        if (motion) b.read(motion);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set || !pipeline) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(FxParams);
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(normals);
            if (motion) sb.textures[2] = c.view(motion);
            sb.textures[3] = c.view(history);
            sb.storage = c.view(out);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    frameSSR_ = out;
    t.ssrActive = t.reflectionHistory = true;
}

// ======================================================================================== MSAA

bool ScreenEffects::msaaReady() {
    if (msaaReady_ < 0) {
        msaaReady_ = ready_ && post_->module("msaa.psResolvePrepass") && post_->module("msaa.psFarDepth") && post_->module("msaa.psResolve") ? 1 : 0;
        if (!msaaReady_) logWarn("MSAA: resolve shaders (msaa.*.spv) missing, drawing without it");
    }
    return msaaReady_ == 1;
}

namespace {
// The resolve shaders read only textures, but the set's uniform binding must hold something.
struct MsaaParams {
    float unused[4] = {};
};

}  // namespace

void ScreenEffects::recordMsaaPrepassResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture msNormals, RGTexture depth,
                                             RGTexture normals) {
    if (!msaaReady()) return;
    const rhi::Pipeline pipeline = post_->graphicsPipeline("msaa.psResolvePrepass", g.desc(normals).format, g.desc(depth).format);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Resolve (prepass)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msDepth);
        b.read(msNormals);
        b.setColor(0, normals, RGLoad::DontCare);
        b.setDepth(depth, RGLoad::DontCare, kFarDepth, true);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[0] = c.view(msNormals);
            sb.textures[1] = c.view(msDepth);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

RGTexture ScreenEffects::recordMsaaLightsResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msLights) {
    if (!msaaReady()) return {};
    const RGTextureDesc d = g.desc(msLights);
    const rhi::Pipeline pipeline = post_->graphicsPipeline("msaa.psResolveLights", d.format);
    if (!pipeline) return {};
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return {};
    PostProcess* kit = post_;
    const RGTexture out = g.createTexture("Surface Lights", {d.width, d.height, d.format});
    g.addPass("MSAA Resolve (surface lights)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msLights);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[0] = c.view(msLights);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
    return out;
}

void ScreenEffects::recordMsaaFarDepth(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture background, RGTexture depth,
                                       const std::array<float, 4>& clear) {
    if (!msaaReady()) return;
    const rhi::Pipeline pipeline = post_->graphicsPipeline("msaa.psFarDepth", g.desc(background).format, g.desc(depth).format, false);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Far Depth", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msDepth);
        b.setColor(0, background, RGLoad::Clear, clear);
        b.setDepth(depth, RGLoad::DontCare, kFarDepth, true);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[1] = c.view(msDepth);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

void ScreenEffects::recordMsaaResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msColor, RGTexture msDepth, RGTexture background,
                                      RGTexture color, RGTexture depth) {
    if (!msaaReady()) return;
    const rhi::Pipeline pipeline = post_->graphicsPipeline("msaa.psResolve", g.desc(color).format, g.desc(depth).format);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    rhi::Buffer ub;
    uint64_t uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Resolve", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msColor);
        b.read(msDepth);
        b.read(background);
        b.setColor(0, color, RGLoad::DontCare);
        b.setDepth(depth, RGLoad::DontCare, kFarDepth, true);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[0] = c.view(msColor);
            sb.textures[1] = c.view(msDepth);
            sb.textures[2] = c.view(background);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
