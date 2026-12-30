#include "Fog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {

// Must match FogVolume (std430). For lights that changed (jitter.z): one more of them per light, after the volumes, with what the light
// was in the last frame: worldToLocal = position, 1 = it changed; color, 1 = it moved; direction, cosine of the outer angle.
struct FogVolumeGpu {
    float worldToLocal[12];
    float halfSize[4];
    float albedoExtinction[4];
    float noise[4];
    float scroll[4];
};
static_assert(sizeof(FogVolumeGpu) == 112);

Fog::Fog() = default;
Fog::~Fog() = default;

namespace {

constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;
constexpr uint32_t kSetsPerPool = 16;
constexpr float kLightJump = 4.0f;  // the sun this many times brighter or darker in one frame: the last frame's fog is not kept
constexpr float kNoLight = 0.01f;   // lux: below it the sun counts as out

// Must match FogParams in shaders/lib/me_fog_params.slang.
struct FogParams {
    float grid[4];
    float prevCamera[4];
    float prevViewProj[16];
    float scatter[4];
    float mult[4];
    float noise[4];
    float wind[4];
    float prevForward[4];
    float jitter[4];
};
static_assert(sizeof(FogParams) == 12 * 16);

float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (i > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
        i /= base;
    }
    return r;
}

}  // namespace

bool Fog::init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    rhi::Device& device = *ctx_;
    // the placeholder: no fog (in-scattering 0, transmittance 1)
    if (!createVolume(dummy_, "Fog: dummy", 1, 1, 1, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst)) {
        if (error) *error = "fog placeholder";
        return false;
    }
    const rhi::Texture dummy = dummy_.image;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, dummy, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                    rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
        const float value[4] = {0, 0, 0, 1};
        cmd.clearColor(dummy, rhi::Layout::TransferDst, value, 0, 1, 0, 1);
        rhi::imageBarrier(cmd, dummy, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly,
                                    rhi::stage::Clear, rhi::access::TransferWrite, rhi::stage::AllCommands,
                                    rhi::access::ShaderSampledRead);
    });
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    rhi::SamplerDesc si;
    si.magFilter = si.minFilter = rhi::Filter::Linear;
    si.mipmapMode = rhi::MipmapMode::Nearest;
    si.addressU = si.addressV = si.addressW = rhi::AddressMode::ClampToEdge;
    if (!(sampler_ = device.createSampler(si))) {
        if (error) *error = "fog sampler";
        return false;
    }
    const rhi::ShaderStages stages = rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex;
    rhi::ResourceBinding b[5]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    b[1] = {1, rhi::ResourceType::StorageTexture, 1, stages, {}};
    b[2] = {2, rhi::ResourceType::CombinedTextureSampler, 1, stages, sampler_};
    b[3] = {3, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    b[4] = {4, rhi::ResourceType::CombinedTextureSampler, 1, stages, sampler_};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 5));
    if (!setLayout_) {
        if (error) *error = "fog descriptor set layout";
        return false;
    }
    rhi::ResourceSetLayout sets[2] = {frameSetLayout, setLayout_};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    if (!layout_) {
        if (error) *error = "fog pipeline layout";
        return false;
    }
    auto compute = [&](const char* entry, const char* name) {
        rhi::ShaderModule module = post_->module(entry);
        if (!module) return rhi::Pipeline{{}};
        const rhi::ComputePipelineDesc ci{module, name, layout_};
        rhi::Pipeline p = {};
        if (!(p = device.createComputePipeline(ci))) return rhi::Pipeline{{}};
        return p;
    };
    inject_ = compute("fog.csInject", "csInject");
    integrate_ = compute("fog.csIntegrate", "csIntegrate");
    if (!inject_ || !integrate_) {
        if (error) *error = "fog shaders (fog.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

bool Fog::createVolume(Volume3D& v, const char* name, uint32_t x, uint32_t y, uint32_t z, rhi::TextureUsage usage) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.type = rhi::TextureType::Tex3D;
    ici.format = kHdr;
    ici.width = x;
    ici.height = y;
    ici.depth = z;
    ici.mips = 1;
    ici.layers = 1;
    ici.usage = usage;
    v.image = ctx_->createTexture(ici);
    if (!v.image) return false;
    const rhi::Texture vciTexture = v.image;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Tex3D;
    vci.format = kHdr;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = 1;
    return static_cast<bool>(v.view = ctx_->createView(vciTexture, vci));
}

void Fog::destroyVolume(Volume3D& v) {
    if (!v.image) return;
    Volume3D old = v;
    v = Volume3D{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

void Fog::destroyTarget(TargetState& t) {
    destroyVolume(t.scatter[0]);
    destroyVolume(t.scatter[1]);
    destroyVolume(t.integrated);
    t = TargetState{};
}

void Fog::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void Fog::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    for (FrameResources& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        f.pools.clear();
        for (VolumeBuffer& v : f.volumes)
            if (v.buffer.buffer) device.destroyBuffer(v.buffer.buffer);
        f = FrameResources{};
    }
    for (auto& [k, p] : apply_)
        if (p) device.destroyPipeline(p);
    apply_.clear();
    if (inject_) device.destroyPipeline(inject_);
    leanInject_.destroy(device);
    if (integrate_) device.destroyPipeline(integrate_);
    inject_ = integrate_ = {};
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    if (sampler_) device.destroySampler(sampler_);
    layout_ = {};
    setLayout_ = {};
    sampler_ = {};
    if (dummy_.view) device.destroyView(dummy_.view);
    if (dummy_.image) device.destroyTexture(dummy_.image);
    dummy_ = Volume3D{};
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Fog::beginFrame(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
    f.pool = 0;
    f.volumesUsed = 0;
}

rhi::ResourceSet Fog::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool},
                                            {rhi::ResourceType::StorageTexture, kSetsPerPool},
                                            {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 2},
                                            {rhi::ResourceType::StorageBuffer, kSetsPerPool}};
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

void Fog::writeSet(rhi::ResourceSet set, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::TextureView sampled,
                   rhi::Layout sampledLayout, rhi::Buffer volumes, rhi::TextureView depth) {
    const rhi::ResourceWrite w[5] = {
        rhi::bufferWrite(0, rhi::ResourceType::UniformBuffer, uniform, offset, sizeof(FogParams)),
        rhi::textureWrite(1, rhi::ResourceType::StorageTexture, storage ? storage : post_->dummyStorage_.view, rhi::Layout::General),
        rhi::textureWrite(2, rhi::ResourceType::CombinedTextureSampler, sampled ? sampled : dummy_.view,
                          sampled ? sampledLayout : rhi::Layout::ShaderReadOnly),
        rhi::bufferWrite(3, rhi::ResourceType::StorageBuffer, volumes ? volumes : post_->dummyBuffer_.buffer),
        rhi::textureWrite(4, rhi::ResourceType::CombinedTextureSampler, depth ? depth : post_->dummySampled_.view, rhi::Layout::ShaderReadOnly),
    };
    ctx_->updateSet(set, w);
}

rhi::TextureView Fog::volumeView(uint32_t target) const {
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.active) return dummy_.view;
    return it->second.integrated.view;
}

// ================================================================================== the frame

bool Fog::record(const Inputs& in) {
    std::memset(frameData_, 0, sizeof(frameData_));
    frameVolume_ = {};
    frameTarget_ = in.target;
    if (!ready_ || !in.graph || !in.env || !in.env->fog.enabled) {
        if (auto it = targets_.find(in.target); it != targets_.end()) it->second.active = false;
        return false;
    }
    ME_PROFILE_SCOPE("Render: fog");
    const FogSettings& f = in.env->fog;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    TargetState& t = targets_[in.target];
    t.active = false;

    // ---- frame data: the analytic fog (and where the volume is)
    float* fd = frameData_;
    fd[0] = 1.0f;
    fd[1] = 1.0f / std::max(f.meanFreePath, 0.01f);
    fd[2] = f.baseHeight;
    fd[3] = std::max(f.maxHeight - f.baseHeight, 0.01f);
    if (f.colorMode == static_cast<int32_t>(FogColorMode::Constant)) {
        const float k = std::max(f.colorIntensity, 0.0f) * in.preExposure;
        fd[4] = f.color[0] * k;
        fd[5] = f.color[1] * k;
        fd[6] = f.color[2] * k;
        fd[7] = 1.0f;
    } else {
        fd[4] = f.tint[0];
        fd[5] = f.tint[1];
        fd[6] = f.tint[2];
        fd[7] = 0.0f;
    }
    const float maxDistance = std::max(f.maxDistance, 0.1f);
    fd[8] = maxDistance;
    const bool volumetric = f.volumetric && quality.volumetricFog && in.width > 0 && in.height > 0 && in.frameSet && in.frameOffset;
    if (!volumetric) {
        t.historyValid = false;
        return true;
    }

    // ---- the froxel grid
    const uint32_t tile = quality.fogTileSize <= 8 ? 8u : 16u;
    const uint32_t gx = (in.width + tile - 1) / tile, gy = (in.height + tile - 1) / tile;
    const uint32_t slices = std::clamp<uint32_t>(quality.fogSlices, 16, 2048);
    if (t.gx != gx || t.gy != gy || t.slices != slices || !t.integrated.image) {
        destroyVolume(t.scatter[0]);
        destroyVolume(t.scatter[1]);
        destroyVolume(t.integrated);
        const rhi::TextureUsage usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
        if (!createVolume(t.scatter[0], "Fog: scatter A", gx, gy, slices, usage) || !createVolume(t.scatter[1], "Fog: scatter B", gx, gy, slices, usage) ||
            !createVolume(t.integrated, "Fog: integrated", gx, gy, slices, usage)) {
            logError("fog: cannot create the froxel volume ({} x {} x {})", gx, gy, slices);
            destroyTarget(t);
            return true;
        }
        t.gx = gx;
        t.gy = gy;
        t.slices = slices;
        t.historyValid = false;
        t.integratedValid = false;
    }
    const float distance = std::min(std::max(f.volumetricDistance, 1.0f), maxDistance);
    fd[9] = distance;
    fd[10] = 1.0f + 2.0f * std::clamp(f.sliceDistribution, 0.0f, 1.0f);
    fd[11] = static_cast<float>(slices);
    fd[12] = static_cast<float>(in.width) / static_cast<float>(gx * tile);
    fd[13] = static_cast<float>(in.height) / static_cast<float>(gy * tile);

    RenderGraph& g = *in.graph;
    RGGroup group(g, "Volumetric Fog");
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);
    FrameResources& fr = frames_[in.frameIndex];

    // ---- lights that are not what they were in the last frame
    const uint32_t frameNumber = t.frame;
    auto followed = [](const SceneLight* l) { return l && l->id && l->type != LightType::Directional; };
    // Those of the last frame that are not here any more. A game may make a lamp anew instead of keeping it, even every frame: one that
    // comes where another has gone is the same lamp. Taken for a new one, it would brighten the last frame's fog again and again.
    lightsGone_.clear();
    bool anyNew = false;
    for (const SceneLight* l : in.lights) {
        if (!followed(l)) continue;
        const auto it = t.lights.find(l->id);
        if (it == t.lights.end() || it->second.frame + 1 != frameNumber) anyNew = true;
        else it->second.here = true;
    }
    for (auto& [id, l] : t.lights) {
        if (anyNew && !l.here && l.frame + 1 == frameNumber) lightsGone_.push_back(l);
        l.here = false;
    }
    auto replaced = [&](const TargetState::Light& now, TargetState::Light& before) {
        constexpr float kSamePlace = 0.25f;  // m
        size_t nearest = lightsGone_.size();
        float least = kSamePlace * kSamePlace;
        for (size_t i = 0; i < lightsGone_.size(); ++i) {
            const Vec3 d = lightsGone_[i].position - now.position;
            if (lightsGone_[i].type != now.type || dot(d, d) > least) continue;
            least = dot(d, d);
            nearest = i;
        }
        if (nearest == lightsGone_.size()) return false;
        before = lightsGone_[nearest];
        lightsGone_[nearest] = lightsGone_.back();
        lightsGone_.pop_back();
        return true;
    };
    lightsBefore_.clear();
    bool lightsChanged = false;
    for (const SceneLight* l : in.lights) {
        FogVolumeGpu& r = lightsBefore_.emplace_back();
        if (!followed(l)) continue;
        const Vec3 direction = normalize(l->direction);
        const float k = std::max(l->fogIntensity, 0.0f) / std::max(in.preExposure, 1e-12f);
        const TargetState::Light now{l->position, direction, {l->color[0] * l->intensity * k, l->color[1] * l->intensity * k, l->color[2] * l->intensity * k},
                                     std::cos(std::clamp(l->outerAngle, 0.001f, 3.13f)), frameNumber, l->type};
        const auto [it, added] = t.lights.try_emplace(l->id, now);
        TargetState::Light before = it->second;
        const bool there = (!added && before.frame + 1 == frameNumber) || replaced(now, before);
        if (!there) {
            before = now;
            before.color[0] = before.color[1] = before.color[2] = 0.0f;
        }
        it->second = now;
        const Vec3 moved = before.position - now.position, turned = before.direction - now.direction;
        const bool movedOrTurned = dot(moved, moved) > 1e-10f || dot(turned, turned) > 1e-10f;
        bool changed = movedOrTurned || before.cosOuter != now.cosOuter;
        for (int c = 0; c < 3; ++c) changed |= std::abs(before.color[c] - now.color[c]) > 1e-3f * std::max(before.color[c], now.color[c]);
        if (!changed) continue;
        lightsChanged = true;
        const float record[12] = {before.position.x, before.position.y, before.position.z, 1.0f,
                                  before.color[0] * in.preExposure, before.color[1] * in.preExposure, before.color[2] * in.preExposure, there && movedOrTurned ? 1.0f : 0.0f,
                                  before.direction.x, before.direction.y, before.direction.z, before.cosOuter};
        std::memcpy(r.worldToLocal, record, sizeof(record));
    }
    if (t.lights.size() > 2 * in.lights.size() + 64) std::erase_if(t.lights, [&](const auto& l) { return l.second.frame != frameNumber; });
    if (!lightsChanged) lightsBefore_.clear();

    // ---- local fog volumes
    uint32_t volumeCount = 0;
    const size_t records = (in.volumes ? in.volumes->size() : 0) + lightsBefore_.size();
    rhi::Buffer volumesBuffer = {};
    if (records) {
        if (fr.volumesUsed == fr.volumes.size()) fr.volumes.emplace_back();
        VolumeBuffer& vb = fr.volumes[fr.volumesUsed++];
        if (vb.capacity < records) {  // grows with the scene: any number of volumes
            const size_t capacity = std::max<size_t>({64, records, size_t{vb.capacity} * 2});
            post_->destroyBuffer(vb.buffer);
            vb.capacity = 0;
            if (!post_->createBuffer(vb.buffer, "Fog: volumes", capacity * sizeof(FogVolumeGpu), rhi::buffer_usage::Storage, true)) return true;
            vb.capacity = static_cast<uint32_t>(capacity);
        }
        volumesBuffer = vb.buffer.buffer;
        auto* out = static_cast<FogVolumeGpu*>(vb.buffer.mapped);
        for (const SceneFogVolume& v : in.volumes ? std::span<const SceneFogVolume>(*in.volumes) : std::span<const SceneFogVolume>()) {
            FogVolumeGpu gv{};
            const Vec3 axes[3] = {v.right, v.up, v.forward};
            for (int r = 0; r < 3; ++r) {
                gv.worldToLocal[r * 4 + 0] = axes[r].x;
                gv.worldToLocal[r * 4 + 1] = axes[r].y;
                gv.worldToLocal[r * 4 + 2] = axes[r].z;
                gv.worldToLocal[r * 4 + 3] = -(axes[r].x * v.position.x + axes[r].y * v.position.y + axes[r].z * v.position.z);
            }
            gv.halfSize[0] = std::abs(v.size.x) * 0.5f;
            gv.halfSize[1] = std::abs(v.size.y) * 0.5f;
            gv.halfSize[2] = std::abs(v.size.z) * 0.5f;
            gv.halfSize[3] = std::max(v.blendDistance, 0.0f);
            for (int c = 0; c < 3; ++c) gv.albedoExtinction[c] = v.albedo[c];
            gv.albedoExtinction[3] = 1.0f / std::max(v.meanFreePath, 0.01f);
            gv.noise[0] = std::clamp(v.noiseIntensity, 0.0f, 1.0f);
            gv.noise[1] = 1.0f / std::max(v.noiseScale, 0.01f);
            gv.scroll[0] = v.noiseScroll.x;
            gv.scroll[1] = v.noiseScroll.y;
            gv.scroll[2] = v.noiseScroll.z;
            out[volumeCount++] = gv;
        }
        if (!lightsBefore_.empty()) std::memcpy(out + volumeCount, lightsBefore_.data(), lightsBefore_.size() * sizeof(FogVolumeGpu));
        ctx_->flush(volumesBuffer, 0, records * sizeof(FogVolumeGpu));
    }

    // ---- parameters
    FogParams p{};
    const uint32_t jitterIndex = t.frame++ % 16 + 1;
    p.grid[0] = static_cast<float>(gx);
    p.grid[1] = static_cast<float>(gy);
    p.grid[2] = static_cast<float>(slices);
    p.grid[3] = halton(jitterIndex, 2) - 0.5f;
    const float sunLight = std::max(in.sunLight, kNoLight);
    const bool lightJumped = sunLight > t.prevSunLight * kLightJump || sunLight * kLightJump < t.prevSunLight;
    const bool history = !in.reset && !lightJumped && t.historyValid && f.temporalBlend > 0.0f && t.prevPreExposure > 0.0f;
    const Mat4& prev = history ? t.prevViewProj : in.viewProj;
    std::memcpy(p.prevViewProj, &prev.m[0][0], sizeof(p.prevViewProj));
    p.prevCamera[0] = t.prevCamera.x;
    p.prevCamera[1] = t.prevCamera.y;
    p.prevCamera[2] = t.prevCamera.z;
    p.prevCamera[3] = t.prevOrthographic ? 1.0f : 0.0f;
    p.prevForward[0] = t.prevForward.x;
    p.prevForward[1] = t.prevForward.y;
    p.prevForward[2] = t.prevForward.z;
    p.prevForward[3] = in.depth ? 1.0f : 0.0f;
    p.jitter[0] = halton(jitterIndex, 3);
    p.jitter[1] = halton(jitterIndex, 5);
    p.jitter[2] = lightsBefore_.empty() ? 0.0f : 1.0f;
    for (int c = 0; c < 3; ++c) p.scatter[c] = std::clamp(f.albedo[static_cast<size_t>(c)], 0.0f, 1.0f);
    p.scatter[3] = std::clamp(f.anisotropy, -0.95f, 0.95f);
    p.mult[0] = std::max(f.sunIntensity * in.sunFogIntensity, 0.0f);
    p.mult[1] = std::max(f.lightsIntensity, 0.0f);
    p.mult[2] = std::max(f.ambientIntensity, 0.0f);
    p.mult[3] = history ? std::clamp(f.temporalBlend, 0.0f, 0.98f) : 0.0f;
    p.noise[0] = std::clamp(f.noiseIntensity, 0.0f, 1.0f);
    p.noise[1] = 1.0f / std::max(f.noiseScale, 0.01f);
    p.noise[2] = in.time;
    p.noise[3] = static_cast<float>(volumeCount);
    p.wind[0] = f.wind[0];
    p.wind[1] = f.wind[1];
    p.wind[2] = f.wind[2];
    p.wind[3] = history ? in.preExposure / t.prevPreExposure : 1.0f;
    rhi::Buffer ub = {};
    uint64_t uo = 0;
    if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), ub, uo)) return true;

    // ---- the passes
    const uint32_t cur = t.current, prv = 1 - t.current;
    t.current = prv;  // next frame writes the other one
    auto import = [&](const char* name, const Volume3D& v, bool valid) {
        RGImportedTexture s;
        s.image = v.image;
        s.view = v.view;
        s.layout = valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
        s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        s.finalLayout = rhi::Layout::ShaderReadOnly;
        s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        return g.importTexture(name, {gx, gy, kHdr}, s);
    };
    const RGTexture froxels = import("Fog Froxels", t.scatter[cur], false);
    const RGTexture historyTex = history ? import("Fog History", t.scatter[prv], true) : RGTexture{};
    const RGTexture integrated = import("Fog Volume", t.integrated, t.integratedValid);
    const rhi::ResourceSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    const uint32_t frameIndex = in.frameIndex;
    const rhi::PipelineLayout layout = layout_;
    const rhi::Pipeline integratePipe = integrate_;
    const rhi::Pipeline inject = post_->lean(leanInject_, inject_, "fog.csInject", [&](uint32_t without, rhi::PipelineMode mode) {
        rhi::ComputePipelineDesc d{post_->module("fog.csInject", without), "csInject", layout_, "Fog inject (lean)"};
        d.mode = mode;
        return d.shader ? ctx_->createComputePipeline(d) : rhi::Pipeline{};
    });
    auto bindSets = [this, frameSet, frameOffset, frameIndex, layout](rhi::CommandList& cmd, rhi::Buffer buffer, uint64_t offset, rhi::TextureView storage,
                                                                        rhi::TextureView sampled, rhi::Layout sampledLayout, rhi::Buffer volumes, rhi::TextureView depth) {
        rhi::ResourceSet set = allocateSet(frameIndex);
        if (!set || !*frameSet) return false;
        writeSet(set, buffer, offset, storage, sampled, sampledLayout, volumes, depth);
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        rhi::ResourceSet sets[2] = {*frameSet, set};
        cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
        return true;
    };
    const auto reads = in.reads;
    const RGTexture depth = in.depth;
    g.addPass("Fog Inject", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        if (historyTex) b.read(historyTex);
        if (depth) b.read(depth);
        b.write(froxels, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            c.cmd.bindPipeline( rhi::BindPoint::Compute, inject);
            if (!bindSets(c.cmd, ub, uo, c.view(froxels), historyTex ? c.view(historyTex) : rhi::TextureView{}, rhi::Layout::ShaderReadOnly,
                          volumesBuffer, depth ? c.view(depth) : rhi::TextureView{}))
                return;
            c.cmd.dispatch((gx + 7) / 8, (gy + 7) / 8, slices);
        };
    });
    g.addPass("Fog Integrate", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(froxels);
        b.write(integrated, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            c.cmd.bindPipeline( rhi::BindPoint::Compute, integratePipe);
            if (!bindSets(c.cmd, ub, uo, c.view(integrated), c.view(froxels), rhi::Layout::ShaderReadOnly, {}, {})) return;
            c.cmd.dispatch((gx + 7) / 8, (gy + 7) / 8, 1);
        };
    });
    g.setTexture("FogVolume", integrated);
    frameVolume_ = integrated;
    t.active = true;
    t.integratedValid = true;
    t.historyValid = true;
    t.prevViewProj = in.viewProj;
    t.prevCamera = in.cameraPosition;
    t.prevForward = in.cameraForward;
    t.prevOrthographic = in.orthographic;
    t.prevPreExposure = in.preExposure;
    t.prevSunLight = sunLight;
    return true;
}

// ================================================================================== applying it

rhi::Pipeline Fog::applyPipeline(rhi::Format color) {
    if (auto it = apply_.find(static_cast<uint32_t>(color)); it != apply_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("fogapply.vsFog"), ps = post_->module("fogapply.psFog");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsFog";
        pci.fragment = ps;
        pci.fragmentEntry = "psFog";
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

void Fog::recordApply(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth, const rhi::ResourceSet* frameSet,
                      const size_t* frameOffset, const std::function<void(RGBuilder&)>& reads) {
    if (!ready_ || frameData_[0] < 0.5f || !color || !depth || !frameSet || !frameOffset) return;
    const rhi::Pipeline pipeline = applyPipeline(g.desc(color).format);
    if (!pipeline) return;
    rhi::Buffer ub = {};
    uint64_t uo = 0;
    const FogParams p{};
    // plain fog has no volumetric part that began the frame already: without this its sets would never be used again
    post_->beginFrame(frameIndex);
    beginFrame(frameIndex);
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture volume = frameVolume_;
    const rhi::PipelineLayout layout = layout_;
    g.addPass("Fog", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        if (volume) b.read(volume);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=, this](RGContext& c) {
            rhi::ResourceSet set = allocateSet(frameIndex);
            if (!set || !*frameSet) return;
            writeSet(set, ub, uo, {}, c.view(depth), rhi::Layout::ShaderReadOnly, {});
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            rhi::ResourceSet sets[2] = {*frameSet, set};
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
