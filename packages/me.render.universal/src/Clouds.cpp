#include "Clouds.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;
constexpr uint32_t kSetsPerPool = 16;
constexpr float kPi = 3.14159265358979f;

// Must match CloudParams in shaders/clouds.slang.
struct CloudParams {
    float shell[4], shape[4], wind[4], light[4], weather[4], layer[4], layerTint[4], layerWind[4], size[4];
    float prevViewProj[16];
    float shadow[4], misc[4];
};
static_assert(sizeof(CloudParams) == 15 * 16);

float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

}  // namespace

bool Clouds::createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, rhi::TextureUsage usage) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.type = type;
    ici.format = format;
    ici.width = x;
    ici.height = y;
    ici.depth = z;
    ici.mips = 1;
    ici.layers = 1;
    ici.usage = usage;
    out.image = ctx_->createTexture(ici);
    if (!out.image) return false;
    const rhi::Texture vciTexture = out.image;
    rhi::ViewDesc vci;
    vci.type = type == rhi::TextureType::Tex3D ? rhi::ViewType::Tex3D : rhi::ViewType::Tex2D;
    vci.format = format;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = 1;
    return static_cast<bool>(out.view = ctx_->createView(vciTexture, vci));
}

void Clouds::destroyImage(Image& image) {
    if (!image.image) return;
    Image old = image;
    image = Image{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

bool Clouds::init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    rhi::Device& device = *ctx_;
    // the placeholder shadow map: no shadow (and a 1x1 2D texture for unused bindings)
    if (!createImage(dummyShadow_, "Clouds: dummy shadow", rhi::TextureType::Tex2D, kHdr, 1, 1, 1, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst) ||
        !createImage(dummy2D_, "Clouds: dummy2d", rhi::TextureType::Tex2D, kHdr, 1, 1, 1, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst)) {
        if (error) *error = "cloud placeholders";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        for (rhi::Texture image : {dummyShadow_.image, dummy2D_.image}) {
            rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                        rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
            const float value[4] = {1, 1, 1, 1};
            cmd.clearColor(image, rhi::Layout::TransferDst, value, 0, 1, 0, 1);
            rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferDst,
                                        rhi::Layout::ShaderReadOnly, rhi::stage::Clear, rhi::access::TransferWrite,
                                        rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
        }
    });
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    rhi::SamplerDesc si;
    si.magFilter = si.minFilter = rhi::Filter::Linear;
    si.mipmapMode = rhi::MipmapMode::Nearest;
    si.addressU = si.addressV = si.addressW = rhi::AddressMode::Repeat;
    rhi::SamplerDesc ci = si;
    ci.addressU = ci.addressV = ci.addressW = rhi::AddressMode::ClampToEdge;
    if (!(repeat_ = device.createSampler(si)) || !(clamp_ = device.createSampler(ci))) {
        if (error) *error = "cloud samplers";
        return false;
    }
    const rhi::ShaderStages stages = rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex;
    rhi::ResourceBinding b[8]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    b[1] = {1, rhi::ResourceType::StorageTexture, 1, stages, {}};
    for (uint32_t i = 2; i <= 4; ++i) b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, stages, repeat_};
    for (uint32_t i = 5; i <= 6; ++i) b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, stages, clamp_};
    b[7] = {7, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 8));
    if (!setLayout_) {
        if (error) *error = "cloud descriptor set layout";
        return false;
    }
    rhi::ResourceSetLayout sets[2] = {frameSetLayout, setLayout_};
    rhi::PushConstantRange range{rhi::shader_stage::Compute, 0, 16};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2), std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!layout_) {
        if (error) *error = "cloud pipeline layout";
        return false;
    }
    if (!generateNoise()) {
        if (error) *error = "cloud noise (cloudnoise.*.spv)";
        return false;
    }
    auto compute = [&](const char* entry, const char* name) {
        rhi::ShaderModule module = post_->module(entry);
        if (!module) return rhi::Pipeline{{}};
        const rhi::ComputePipelineDesc cpi{module, name, layout_};
        rhi::Pipeline p = {};
        if (!(p = device.createComputePipeline(cpi))) return rhi::Pipeline{{}};
        return p;
    };
    march_ = compute("clouds.csClouds", "csClouds");
    shadows_ = compute("clouds.csCloudShadows", "csCloudShadows");
    ambient_ = compute("clouds.csCloudAmbient", "csCloudAmbient");
    if (!march_ || !shadows_ || !ambient_) {
        if (error) *error = "cloud shaders (clouds.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

// The tileable noise textures, once (they never change).
bool Clouds::generateNoise() {
    rhi::Device& device = *ctx_;
    const rhi::TextureUsage usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
    if (!createImage(shape_, "Clouds: shape", rhi::TextureType::Tex3D, rhi::Format::RGBA8Unorm, kShapeSize, kShapeSize, kShapeSize, usage) ||
        !createImage(detail_, "Clouds: detail", rhi::TextureType::Tex3D, rhi::Format::RGBA8Unorm, kDetailSize, kDetailSize, kDetailSize, usage))
        return false;
    rhi::ShaderModule shapeModule = post_->module("cloudnoise.csShapeNoise"), detailModule = post_->module("cloudnoise.csDetailNoise");
    if (!shapeModule || !detailModule) return false;
    rhi::Pipeline pipelines[2] = {};
    const char* names[2] = {"csShapeNoise", "csDetailNoise"};
    rhi::ShaderModule modules[2] = {shapeModule, detailModule};
    for (int i = 0; i < 2; ++i) {
        const rhi::ComputePipelineDesc cpi{modules[i], names[i], layout_};
        if (!(pipelines[i] = device.createComputePipeline(cpi))) return false;
    }
    // the noise shaders use only binding 1 (and no frame set)
    const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, 2}, {rhi::ResourceType::StorageTexture, 2},
                                    {rhi::ResourceType::CombinedTextureSampler, 10}, {rhi::ResourceType::StorageBuffer, 2}};
    const rhi::ResourceSetPool pool = device.createSetPool(2, sizes);
    if (!pool) return false;
    rhi::ResourceSet sets[2] = {allocateSetFrom(pool), allocateSetFrom(pool)};
    const Image* targets[2] = {&shape_, &detail_};
    for (int i = 0; i < 2; ++i) {
        const rhi::ResourceWrite w = rhi::textureWrite(1, rhi::ResourceType::StorageTexture, targets[i]->view, rhi::Layout::General);
        device.updateSet(sets[i], std::span<const rhi::ResourceWrite>(&w, 1));
    }
    const bool ok = sets[0] && sets[1];
    if (ok)
        ctx_->immediate([&](rhi::CommandList& cmd) {
            const uint32_t sizesXyz[2] = {kShapeSize, kDetailSize};
            for (int i = 0; i < 2; ++i) {
                rhi::imageBarrier(cmd, targets[i]->image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::General,
                                            rhi::stage::None, 0, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite);
                cmd.bindPipeline(rhi::BindPoint::Compute, pipelines[i]);
                cmd.bindSets(rhi::BindPoint::Compute, layout_, 1, std::span<const rhi::ResourceSet>(&sets[i], 1));
                const float push[4] = {static_cast<float>(sizesXyz[i]), 0, 0, 0};
                cmd.pushConstants(layout_, rhi::shader_stage::Compute, 0, 16, push);
                const uint32_t groups = (sizesXyz[i] + 3) / 4;
                cmd.dispatch(groups, groups, groups);
                rhi::imageBarrier(cmd, targets[i]->image, rhi::aspect::Color, rhi::Layout::General,
                                            rhi::Layout::ShaderReadOnly, rhi::stage::ComputeShader,
                                            rhi::access::ShaderStorageWrite, rhi::stage::AllCommands,
                                            rhi::access::ShaderSampledRead);
            }
        });
    device.destroySetPool(pool);
    for (rhi::Pipeline p : pipelines) device.destroyPipeline(p);
    return ok;
}

void Clouds::destroyTarget(TargetState& t) {
    destroyImage(t.clouds[0]);
    destroyImage(t.clouds[1]);
    destroyImage(t.shadow);
    t = TargetState{};
}

void Clouds::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void Clouds::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        f = FrameResources{};
    }
    for (auto& [k, p] : apply_)
        if (p) device.destroyPipeline(p);
    apply_.clear();
    if (march_) device.destroyPipeline(march_);
    if (shadows_) device.destroyPipeline(shadows_);
    if (ambient_) device.destroyPipeline(ambient_);
    march_ = shadows_ = ambient_ = {};
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    if (repeat_) device.destroySampler(repeat_);
    if (clamp_) device.destroySampler(clamp_);
    layout_ = {};
    setLayout_ = {};
    repeat_ = clamp_ = {};
    for (Image* image : {&shape_, &detail_, &dummyShadow_, &dummy2D_}) {
        if (image->view) device.destroyView(image->view);
        if (image->image) device.destroyTexture(image->image);
        *image = Image{};
    }
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Clouds::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
    f.pool = 0;
}

rhi::ResourceSet Clouds::allocateSetFrom(rhi::ResourceSetPool pool) { return ctx_->allocateSet(pool, setLayout_); }

rhi::ResourceSet Clouds::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool},
                                            {rhi::ResourceType::StorageTexture, kSetsPerPool},
                                            {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 5},
                                            {rhi::ResourceType::StorageBuffer, kSetsPerPool}};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
            fresh = true;
        }
        if (const rhi::ResourceSet set = allocateSetFrom(f.pools[f.pool])) return set;
        if (fresh) return {};
        ++f.pool;
    }
}

void Clouds::writeSet(rhi::ResourceSet set, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::TextureView weather, rhi::TextureView history,
                      rhi::TextureView depth, rhi::Buffer harmonics) {
    using rhi::ResourceType;
    const rhi::ResourceWrite w[8] = {
        rhi::bufferWrite(0, ResourceType::UniformBuffer, uniform, offset, sizeof(CloudParams)),
        rhi::textureWrite(1, ResourceType::StorageTexture, storage ? storage : post_->dummyStorage_.view, rhi::Layout::General),
        rhi::textureWrite(2, ResourceType::CombinedTextureSampler, shape_.view),
        rhi::textureWrite(3, ResourceType::CombinedTextureSampler, detail_.view),
        rhi::textureWrite(4, ResourceType::CombinedTextureSampler, weather ? weather : dummy2D_.view),
        rhi::textureWrite(5, ResourceType::CombinedTextureSampler, history ? history : dummy2D_.view),
        rhi::textureWrite(6, ResourceType::CombinedTextureSampler, depth ? depth : dummy2D_.view),
        rhi::bufferWrite(7, ResourceType::StorageBuffer, harmonics ? harmonics : post_->dummyBuffer_.buffer),
    };
    ctx_->updateSet(set, w);
}

rhi::TextureView Clouds::shadowView(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.shadowActive) return dummyShadow_.view;
    return it->second.shadow.view;
}

// ================================================================================== the frame

bool Clouds::record(const Inputs& in) {
    std::memset(frameData_, 0, sizeof(frameData_));
    frameShadow_ = {};
    frameClouds_ = {};
    applyActive_ = false;
    TargetState* state = nullptr;
    if (auto it = targets_.find(in.target); it != targets_.end()) {
        state = &it->second;
        state->shadowActive = false;
    }
    if (!ready_ || !in.graph || !in.env || in.env->sky.type == static_cast<int32_t>(SkyType::None)) return false;
    const EnvironmentSettings& env = *in.env;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const VolumetricCloudsSettings& vc = env.clouds;
    const CloudLayerSettings& cl = env.cloudLayer;
    const bool volumetric = vc.enabled && quality.cloudsQuality > 0 && env.sky.type == static_cast<int32_t>(SkyType::Physical) &&
                            in.width > 0 && in.height > 0 && in.frameSet && in.frameOffset;
    const bool layer = cl.enabled && cl.opacity > 0.0f;
    if (!volumetric && !layer) return false;
    ME_PROFILE_SCOPE("Render: clouds");
    TargetState& t = state ? *state : targets_[in.target];
    RenderGraph& g = *in.graph;
    RGGroup group(g, "Clouds");
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);

    // ---- parameters
    CloudParams p{};
    const float base = std::max(vc.bottomAltitude, 0.0f), top = base + std::max(vc.thickness, 10.0f);
    set4(p.shell, base, top, std::max(env.physicalSky.planetRadius, 1.0f) * 1000.0f, 0.04f);
    // shape noise: one tile of the 3D noise is 4.5 km (its Perlin-Worley cells ~1.1 km) in every axis, so a cloud's
    // billows change with height as much as across: about as wide as the layer is thick
    set4(p.shape, std::clamp(vc.coverage, 0.0f, 1.0f), std::max(vc.shapeScale, 0.01f) / 4500.0f, std::clamp(vc.erosion, 0.0f, 1.0f),
         std::max(vc.erosionScale, 0.01f) / 900.0f);
    const float windAngle = vc.windDirection * kPi / 180.0f, windDistance = vc.windSpeed / 3.6f * in.time;
    // the wind's offset also brings render-space positions back to the world: the clouds stay put when the render origin moves
    set4(p.wind, -std::cos(windAngle) * windDistance + in.renderOrigin.x, -std::sin(windAngle) * windDistance + in.renderOrigin.z,
         std::max(vc.ambientDimmer, 0.0f), std::max(vc.sunDimmer, 0.0f));
    const uint32_t q = std::clamp<uint32_t>(quality.cloudsQuality, 1, 3);
    const uint32_t steps = q == 1 ? 32 : q == 2 ? 48 : 64, lightSteps = q == 1 ? 4 : 6;
    set4(p.light, std::clamp(vc.powderEffect, 0.0f, 1.0f), static_cast<float>(steps), static_cast<float>(lightSteps),
         halton(t.frame++ % 16 + 1, 2));
    set4(p.weather, in.weatherMap ? 1.0f : 0.0f, 1.0f / (std::max(vc.weatherMapSize, 0.1f) * 1000.0f), std::max(vc.density, 0.0f), in.time);
    const float layerAngle = cl.windDirection * kPi / 180.0f, layerDistance = cl.windSpeed / 3.6f * in.time;
    set4(p.layer, std::max(cl.altitude, 100.0f), std::max(cl.scale, 0.01f) / 20000.0f, std::clamp(cl.coverage, 0.0f, 1.0f),
         std::clamp(cl.opacity, 0.0f, 1.0f));
    set4(p.layerTint, cl.tint[0], cl.tint[1], cl.tint[2], layer ? 1.0f : 0.0f);
    set4(p.layerWind, -std::cos(layerAngle) * layerDistance + in.renderOrigin.x, -std::sin(layerAngle) * layerDistance + in.renderOrigin.z,
         volumetric ? 1.0f : 0.0f, 0.0f);
    set4(p.misc, 1.0f, in.layerTexture ? 1.0f : 0.0f, in.cubeScale / std::max(in.preExposure, 1e-30f));

    const rhi::ResourceSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    const uint32_t frameIndex = in.frameIndex;
    const rhi::PipelineLayout layout = layout_;
    const auto reads = in.reads;
    auto bind = [this, frameSet, frameOffset, frameIndex, layout](rhi::CommandList& cmd, rhi::Buffer ub, uint64_t uo, rhi::TextureView storage,
                                                                  rhi::TextureView weather, rhi::TextureView history) {
        rhi::ResourceSet set = allocateSet(frameIndex);
        if (!set || !*frameSet) return false;
        writeSet(set, ub, uo, storage, weather, history, {});
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        rhi::ResourceSet sets[2] = {*frameSet, set};
        cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
        return true;
    };
    auto importImage = [&](const char* name, const Image& image, uint32_t w, uint32_t h, bool valid) {
        RGImportedTexture s;
        s.image = image.image;
        s.view = image.view;
        s.layout = valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
        s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        s.finalLayout = rhi::Layout::ShaderReadOnly;
        s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        return g.importTexture(name, {w, h, kHdr}, s);
    };

    if (volumetric) {
        // ---- the shadow map on the ground, around the camera (snapped to its texels)
        if (vc.shadows && vc.shadowOpacity > 0.0f) {
            if (!t.shadow.image &&
                !createImage(t.shadow, "Clouds: shadow", rhi::TextureType::Tex2D, kHdr, kShadowSize, kShadowSize, 1, rhi::texture_usage::Storage | rhi::texture_usage::Sampled))
                return false;
            const float texel = kShadowExtent / kShadowSize;
            const float cx = std::round(in.cameraPosition.x / texel) * texel, cz = std::round(in.cameraPosition.z / texel) * texel;
            CloudParams sp = p;
            set4(sp.size, static_cast<float>(kShadowSize), static_cast<float>(kShadowSize), 1.0f / kShadowSize, 1.0f / kShadowSize);
            set4(sp.shadow, cx, cz, kShadowExtent, std::clamp(vc.shadowOpacity, 0.0f, 1.0f));
            rhi::Buffer sb;
            uint64_t so;
            if (!post_->uploadParams(in.frameIndex, &sp, sizeof(sp), sb, so)) return false;
            const RGTexture shadow = importImage("Cloud Shadows", t.shadow, kShadowSize, kShadowSize, t.shadowValid);
            const rhi::Pipeline pipeline = shadows_;
            const rhi::TextureView weather = in.weatherMap;
            g.addPass("Cloud Shadows", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                if (reads) reads(b);
                b.write(shadow, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
                    if (!bind(c.cmd, sb, so, c.view(shadow), weather, {})) return;
                    c.cmd.dispatch((kShadowSize + 7) / 8, (kShadowSize + 7) / 8, 1);
                };
            });
            t.shadowValid = true;
            t.shadowActive = true;
            frameShadow_ = shadow;
            frameData_[0] = 1.0f;
            frameData_[1] = cx;
            frameData_[2] = cz;
            frameData_[3] = 1.0f / kShadowExtent;
            frameData_[4] = base;
        }

        // ---- the sky's ambient light and reflections under the clouds
        if (in.skyHarmonics) {
            rhi::Buffer ab;
            uint64_t ao;
            if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), ab, ao)) return false;
            const RGBuffer harmonics = in.skyHarmonics;
            const rhi::Pipeline pipeline = ambient_;
            const rhi::TextureView weather = in.weatherMap;
            g.addPass("Cloud Ambient", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(harmonics, RGUsage::StorageReadWrite);
                return [=, this](RGContext& c) {
                    c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
                    rhi::ResourceSet set = allocateSet(frameIndex);
                    if (!set || !*frameSet) return;
                    writeSet(set, ab, ao, {}, weather, {}, {}, c.buffer(harmonics));
                    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                    rhi::ResourceSet sets[2] = {*frameSet, set};
                    c.cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                    c.cmd.dispatch(1, 1, 1);
                };
            });
        }

        // ---- the clouds at a reduced resolution, accumulated over frames
        const uint32_t divisor = q == 1 ? 4 : 2;
        const uint32_t w = std::max(1u, (in.width + divisor - 1) / divisor), h = std::max(1u, (in.height + divisor - 1) / divisor);
        if (t.width != w || t.height != h || !t.clouds[0].image) {
            destroyImage(t.clouds[0]);
            destroyImage(t.clouds[1]);
            const rhi::TextureUsage usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
            if (!createImage(t.clouds[0], "Clouds: history A", rhi::TextureType::Tex2D, kHdr, w, h, 1, usage) || !createImage(t.clouds[1], "Clouds: history B", rhi::TextureType::Tex2D, kHdr, w, h, 1, usage)) {
                logError("clouds: cannot create their images ({} x {})", w, h);
                destroyTarget(t);
                return false;
            }
            t.width = w;
            t.height = h;
            t.historyValid = false;
        }
        const bool history = !in.reset && t.historyValid && t.prevPreExposure > 0.0f;
        set4(p.size, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h));
        const Mat4& prev = history ? t.prevViewProj : in.viewProj;
        std::memcpy(p.prevViewProj, &prev.m[0][0], sizeof(p.prevViewProj));
        p.layerWind[3] = history ? 0.85f : 0.0f;
        p.misc[0] = history ? in.preExposure / t.prevPreExposure : 1.0f;
        rhi::Buffer cb;
        uint64_t co;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), cb, co)) return false;
        const uint32_t cur = t.current;
        t.current = 1 - t.current;
        const RGTexture clouds = importImage("Clouds", t.clouds[cur], w, h, false);
        const RGTexture historyTex = history ? importImage("Clouds History", t.clouds[1 - cur], w, h, true) : RGTexture{};
        const rhi::Pipeline pipeline = march_;
        const rhi::TextureView weather = in.weatherMap;
        g.addPass("Clouds", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            if (historyTex) b.read(historyTex);
            b.write(clouds, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
                if (!bind(c.cmd, cb, co, c.view(clouds), weather, historyTex ? c.view(historyTex) : rhi::TextureView{})) return;
                c.cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
            };
        });
        frameClouds_ = clouds;
        t.historyValid = true;
        t.prevViewProj = in.viewProj;
        t.prevPreExposure = in.preExposure;
    } else {
        t.historyValid = false;
    }

    // ---- what the apply pass needs
    if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), applyUniform_, applyOffset_)) return false;
    applyLayerTexture_ = in.layerTexture;
    reads_ = in.reads;
    frameSet_ = in.frameSet;
    frameOffset_ = in.frameOffset;
    applyActive_ = true;
    return true;
}

// ================================================================================== applying them

rhi::Pipeline Clouds::applyPipeline(rhi::Format color) {
    if (auto it = apply_.find(static_cast<uint32_t>(color)); it != apply_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("clouds.vsClouds"), ps = post_->module("clouds.psClouds");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsClouds";
        pci.fragment = ps;
        pci.fragmentEntry = "psClouds";
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;
        pci.samples = 1;
        rhi::BlendState blend;
        blend.enable = true;
        blend.srcColor = rhi::BlendFactor::One;
        blend.dstColor = rhi::BlendFactor::SrcAlpha;
        blend.colorOp = rhi::BlendOp::Add;
        blend.srcAlpha = rhi::BlendFactor::Zero;
        blend.dstAlpha = rhi::BlendFactor::One;
        blend.alphaOp = rhi::BlendOp::Add;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&color, 1);
        pci.layout = layout_;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
    }
    apply_[static_cast<uint32_t>(color)] = pipeline;
    return pipeline;
}

void Clouds::recordApply(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!applyActive_ || !color || !depth || !frameSet_ || !frameOffset_) return;
    const rhi::Pipeline pipeline = applyPipeline(g.desc(color).format);
    if (!pipeline) return;
    const RGTexture clouds = frameClouds_;
    const rhi::Buffer ub = applyUniform_;
    const uint64_t uo = applyOffset_;
    const rhi::TextureView layerTexture = applyLayerTexture_;
    const rhi::ResourceSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const rhi::PipelineLayout layout = layout_;
    const auto reads = reads_;
    g.addPass("Clouds (apply)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        if (clouds) b.read(clouds);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set || !*frameSet) return;
            writeSet(set, ub, uo, {}, layerTexture, clouds ? c.view(clouds) : rhi::TextureView{}, c.view(depth));
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            rhi::ResourceSet sets[2] = {*frameSet, set};
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
