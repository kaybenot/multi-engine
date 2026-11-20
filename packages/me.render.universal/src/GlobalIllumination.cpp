#include "GlobalIllumination.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr uint32_t kSetsPerPool = 64;
constexpr uint32_t kUploadBytes = 4u << 20;        // per frame in flight: instances + the trace list
constexpr uint32_t kMaxInstances = 32768;          // voxelized per frame at most
constexpr rhi::Format kVoxelFormat = rhi::Format::RGBA8Unorm;
constexpr rhi::Format kDistanceFormat = rhi::Format::R32Float;
constexpr rhi::Format kProbeFormat = rhi::Format::RGBA16Float;

// gi.slang: GiParams
struct GiParams {
    float level[4][4];
    float cascade[4][4];
    float rotation[3][4];
    float counts[4];
    float blend[4];
    float dispatch0[4], dispatch1[4], dispatch2[4], dispatch3[4];
    float origin[4];
};
static_assert(sizeof(GiParams) == 18 * 16);

struct Budget {
    uint32_t cascades, rays, probesPerFrame;
    float spacing;
};
// giQuality 1..3 (QualityLevel)
Budget budgetFor(uint32_t quality) {
    switch (quality) {
        case 1: return {2, 32, 256, 1.5f};  // (16 rays per probe: too sparse a visibility, light leaked through walls)
        case 2: return {3, 32, 768, 1.0f};
        default: return {4, 64, 1536, 1.0f};
    }
}

int floorDiv(float v, float step) { return static_cast<int>(std::floor(v / step)); }

// A random rotation (uniform: a random unit quaternion) for this frame's ray directions.
void randomRotation(uint64_t frame, float out[3][4]) {
    uint32_t s = static_cast<uint32_t>(frame * 2654435761u + 12345u);
    auto next = [&] {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    };
    const float u1 = next(), u2 = next() * 6.2831853f, u3 = next() * 6.2831853f;
    const float a = std::sqrt(1.0f - u1), b = std::sqrt(u1);
    const float x = a * std::sin(u2), y = a * std::cos(u2), z = b * std::sin(u3), w = b * std::cos(u3);
    const float m[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                           {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                           {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) out[r][c] = m[r][c];
        out[r][3] = 0.0f;
    }
}

}  // namespace

// ================================================================================== resources

bool GlobalIllumination::createImage(Image& out, rhi::TextureType type, rhi::Format format, uint32_t w, uint32_t h, uint32_t d, uint32_t layers,
                                     rhi::TextureUsage usage) {
    rhi::TextureDesc td;
    td.type = type;
    td.format = format;
    td.width = w;
    td.height = h;
    td.depth = d;
    td.mips = 1;
    td.layers = layers;
    td.usage = usage;
    out.image = ctx_->createTexture(td);
    if (!out.image) return false;
    rhi::ViewDesc vd;
    vd.type = type == rhi::TextureType::Tex3D ? rhi::ViewType::Tex3D : layers > 1 || format == kProbeFormat ? rhi::ViewType::Tex2DArray : rhi::ViewType::Tex2D;
    vd.format = format;
    vd.aspect = rhi::aspect::Color;
    vd.baseMip = 0;
    vd.mipCount = 1;
    vd.baseLayer = 0;
    vd.layerCount = layers;
    out.view = ctx_->createView(out.image, vd);
    out.valid = false;
    return static_cast<bool>(out.view);
}

void GlobalIllumination::destroyImage(Image& image) {
    if (image.view) ctx_->destroyView(image.view);
    if (image.image) ctx_->destroyTexture(image.image);
    image = Image{};
}

bool GlobalIllumination::createBuffer(Buffer& out, uint64_t bytes, rhi::BufferUsage usage, bool hostVisible) {
    out.buffer = ctx_->createBuffer({bytes, usage, hostVisible ? rhi::Memory::Upload : rhi::Memory::GpuOnly});
    if (!out.buffer) return false;
    out.mapped = hostVisible ? ctx_->mapped(out.buffer) : nullptr;
    out.size = bytes;
    return true;
}

void GlobalIllumination::destroyBuffer(Buffer& b) {
    if (b.buffer) ctx_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool GlobalIllumination::init(rhi::Device& device, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    ctx_ = &device;
    post_ = post;
    auto fail = [&](const char* what) {
        if (error) *error = what;
        return false;
    };
    using rhi::texture_usage::Sampled;
    using rhi::texture_usage::Storage;
    const rhi::TextureUsage copyable = rhi::texture_usage::TransferSrc | rhi::texture_usage::TransferDst;
    // placeholders first (bindings 21-23 must hold something even when GI is off or unavailable)
    if (!createImage(dummyArray_, rhi::TextureType::Tex2D, kProbeFormat, 1, 1, 1, 1, Sampled | Storage | rhi::texture_usage::TransferDst) ||
        !createBuffer(dummyBuffer_, 256, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, false))
        return fail("global illumination placeholders");
    {
        const rhi::Texture t = dummyArray_.image;
        const rhi::Buffer b = dummyBuffer_.buffer;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            rhi::imageBarrier(cmd, t, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear,
                              rhi::access::TransferWrite);
            const float zero[4] = {0, 0, 0, 0};
            cmd.clearColor(t, rhi::Layout::TransferDst, zero, 0, 1, 0, 1);
            rhi::imageBarrier(cmd, t, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                              rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
            cmd.fillBuffer(b, 0, 256, 0);
        });
        dummyArray_.valid = true;
    }
    if (!post_ || !frameSetLayout) return fail("no post-processing");

    const rhi::ShaderStages cs = rhi::shader_stage::Compute;
    rhi::ResourceBinding b[16]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, cs, {}};
    b[1] = {1, rhi::ResourceType::StorageTexture, 1, cs, {}};
    b[2] = {2, rhi::ResourceType::StorageTexture, 1, cs, {}};
    b[3] = {3, rhi::ResourceType::SampledTexture, 1, cs, {}};
    b[4] = {4, rhi::ResourceType::SampledTexture, 1, cs, {}};
    for (uint32_t i = 5; i <= 9; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, cs, {}};
    b[10] = {10, rhi::ResourceType::StorageTexture, 1, cs, {}};
    b[11] = {11, rhi::ResourceType::StorageTexture, 1, cs, {}};
    b[12] = {12, rhi::ResourceType::SampledTexture, 1, cs, {}};
    b[13] = {13, rhi::ResourceType::SampledTexture, 1, cs, {}};
    b[14] = {14, rhi::ResourceType::StorageBuffer, 1, cs, {}};
    b[15] = {15, rhi::ResourceType::SampledTexture, 1, cs, {}};
    if (!(setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 16)))) return fail("global illumination set layout");
    rhi::ResourceSetLayout sets[2] = {frameSetLayout, setLayout_};
    if (!(layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)}))) return fail("global illumination pipeline layout");
    auto compute = [&](const char* name) {
        const rhi::ShaderModule module = post_->module(std::string("gi.") + name);
        if (!module) return rhi::Pipeline{};
        rhi::ComputePipelineDesc desc;
        desc.shader = module;
        desc.entry = name;
        desc.layout = layout_;
        return device.createComputePipeline(desc);
    };
    clear_ = compute("csClearLevel");
    voxelize_ = compute("csVoxelize");
    heightfield_ = compute("csHeightfield");
    distance_[0] = compute("csDistanceX");
    distance_[1] = compute("csDistanceY");
    distance_[2] = compute("csDistanceZ");
    probeState_ = compute("csProbeState");
    trace_ = compute("csTrace");
    blendIrradiance_ = compute("csBlendIrradiance");
    blendVisibility_ = compute("csBlendVisibility");
    if (!clear_ || !voxelize_ || !heightfield_ || !distance_[0] || !distance_[1] || !distance_[2] || !probeState_ || !trace_ || !blendIrradiance_ ||
        !blendVisibility_)
        return fail("global illumination shaders (gi.*)");

    // the scene's voxels and distances (levels stacked along z), the probe atlases and their history
    const uint32_t cascades = kMaxCascades;
    const uint32_t irrW = kGridX * kGridY * kIrradianceTile, irrH = kGridZ * kIrradianceTile;
    const uint32_t visW = kGridX * kGridY * kVisibilityTile, visH = kGridZ * kVisibilityTile;
    if (!createImage(voxels_, rhi::TextureType::Tex3D, kVoxelFormat, kVox, kVox, kVox * kMaxCascades, 1, Sampled | Storage | copyable) ||
        !createImage(distance_A_, rhi::TextureType::Tex3D, kDistanceFormat, kVox, kVox, kVox * kMaxCascades, 1, Sampled | Storage | copyable) ||
        !createImage(distanceTmp_[0], rhi::TextureType::Tex3D, kDistanceFormat, kVox, kVox, kVox, 1, Sampled | Storage | copyable) ||
        !createImage(distanceTmp_[1], rhi::TextureType::Tex3D, kDistanceFormat, kVox, kVox, kVox, 1, Sampled | Storage | copyable) ||
        !createImage(irradiance_, rhi::TextureType::Tex2D, kProbeFormat, irrW, irrH, 1, cascades, Sampled | Storage | copyable) ||
        !createImage(irradianceHistory_, rhi::TextureType::Tex2D, kProbeFormat, irrW, irrH, 1, cascades, Sampled | copyable) ||
        !createImage(visibility_, rhi::TextureType::Tex2D, kProbeFormat, visW, visH, 1, cascades, Sampled | Storage | copyable) ||
        !createImage(visibilityHistory_, rhi::TextureType::Tex2D, kProbeFormat, visW, visH, 1, cascades, Sampled | copyable) ||
        !createImage(dummy3D_, rhi::TextureType::Tex3D, kVoxelFormat, 1, 1, 1, 1, Sampled | Storage | copyable) ||
        !createImage(dummyR32_, rhi::TextureType::Tex3D, kDistanceFormat, 1, 1, 1, 1, Sampled | Storage | copyable) ||
        !createImage(dummy2D_, rhi::TextureType::Tex2D, kDistanceFormat, 1, 1, 1, 1, Sampled | Storage | copyable) ||
        !createBuffer(probes_, uint64_t{kProbesPerCascade} * kMaxCascades * 16, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, false) ||
        !createBuffer(rays_, uint64_t{kMaxListed} * kMaxRays * 16, rhi::buffer_usage::Storage, false))
        return fail("global illumination textures");
    // everything starts readable: probes off, nothing voxelized
    {
        const rhi::Texture all[] = {voxels_.image, distance_A_.image, distanceTmp_[0].image, distanceTmp_[1].image, irradiance_.image,
                                    irradianceHistory_.image, visibility_.image, visibilityHistory_.image, dummy3D_.image, dummyR32_.image,
                                    dummy2D_.image};
        const rhi::Buffer probes = probes_.buffer;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            for (rhi::Texture t : all) {
                rhi::imageBarrier(cmd, t, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0,
                                  rhi::stage::Clear, rhi::access::TransferWrite);
                const float zero[4] = {0, 0, 0, 0};
                cmd.clearColor(t, rhi::Layout::TransferDst, zero, 0, 1, 0, UINT32_MAX);
                rhi::imageBarrier(cmd, t, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                                  rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
            }
            cmd.fillBuffer(probes, 0, uint64_t{kProbesPerCascade} * kMaxCascades * 16, 0);
        });
        for (Image* i : {&voxels_, &distance_A_, &distanceTmp_[0], &distanceTmp_[1], &irradiance_, &irradianceHistory_, &visibility_,
                         &visibilityHistory_, &dummy3D_, &dummyR32_, &dummy2D_})
            i->valid = true;
    }
    for (FrameResources& f : frames_)
        if (!createBuffer(f.upload, kUploadBytes, rhi::buffer_usage::Storage, true)) return fail("global illumination upload buffer");
    fresh_.assign(kProbesPerCascade * kMaxCascades, 1);
    list_.reserve(kMaxListed);
    levelDone_.assign(kMaxCascades, 0);
    ready_ = true;
    return true;
}

void GlobalIllumination::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (rhi::Pipeline* p : {&clear_, &voxelize_, &heightfield_, &distance_[0], &distance_[1], &distance_[2], &probeState_, &trace_,
                             &blendIrradiance_, &blendVisibility_})
        if (*p) {
            device.destroyPipeline(*p);
            *p = {};
        }
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    layout_ = {};
    setLayout_ = {};
    for (Image* i : {&voxels_, &distance_A_, &distanceTmp_[0], &distanceTmp_[1], &irradiance_, &irradianceHistory_, &visibility_,
                     &visibilityHistory_, &dummy3D_, &dummyR32_, &dummyArray_, &dummy2D_})
        destroyImage(*i);
    destroyBuffer(probes_);
    destroyBuffer(rays_);
    destroyBuffer(dummyBuffer_);
    for (FrameResources& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        f.pools.clear();
        destroyBuffer(f.upload);
    }
    ready_ = false;
    ctx_ = nullptr;
}

rhi::TextureView GlobalIllumination::irradianceView() const { return ready_ && frameData_[0] > 0.5f ? irradiance_.view : dummyArray_.view; }
rhi::TextureView GlobalIllumination::visibilityView() const { return ready_ && frameData_[0] > 0.5f ? visibility_.view : dummyArray_.view; }
rhi::Buffer GlobalIllumination::probeBuffer() const { return ready_ && frameData_[0] > 0.5f ? probes_.buffer : dummyBuffer_.buffer; }

rhi::ResourceSet GlobalIllumination::allocateSet(uint32_t frameIndex) {
    FrameResources& f = frames_[frameIndex];
    if (f.frame != ctx_->frameNumber()) {
        f.frame = ctx_->frameNumber();
        for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
        f.pool = 0;
        f.used = 0;
    }
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool},
                                            {rhi::ResourceType::StorageTexture, kSetsPerPool * 4},
                                            {rhi::ResourceType::SampledTexture, kSetsPerPool * 5},
                                            {rhi::ResourceType::StorageBuffer, kSetsPerPool * 6}};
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

uint64_t GlobalIllumination::upload(uint32_t frameIndex, const void* data, uint64_t bytes) {
    FrameResources& f = frames_[frameIndex];
    if (f.frame != ctx_->frameNumber()) {
        f.frame = ctx_->frameNumber();
        for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
        f.pool = 0;
        f.used = 0;
    }
    const uint64_t start = (f.used + 255) & ~uint64_t{255};
    if (start + bytes > f.upload.size || !f.upload.mapped) return UINT64_MAX;
    std::memcpy(static_cast<uint8_t*>(f.upload.mapped) + start, data, bytes);
    ctx_->flush(f.upload.buffer, start, bytes);
    f.used = start + bytes;
    return start;
}

void GlobalIllumination::writeSet(rhi::ResourceSet set, const Bindings& b) {
    using rhi::ResourceType;
    auto view = [](rhi::TextureView v, rhi::TextureView fallback) { return v ? v : fallback; };
    auto buf = [&](rhi::Buffer v) { return v ? v : dummyBuffer_.buffer; };
    const rhi::ResourceWrite w[16] = {
        rhi::bufferWrite(0, ResourceType::UniformBuffer, b.uniform, b.uniformOffset, sizeof(GiParams)),
        rhi::textureWrite(1, ResourceType::StorageTexture, view(b.outVoxels, dummy3D_.view), rhi::Layout::General),
        rhi::textureWrite(2, ResourceType::StorageTexture, view(b.outDistance, dummyR32_.view), rhi::Layout::General),
        rhi::textureWrite(3, ResourceType::SampledTexture, view(b.voxels, dummy3D_.view)),
        rhi::textureWrite(4, ResourceType::SampledTexture, view(b.distance, dummyR32_.view)),
        rhi::bufferWrite(5, ResourceType::StorageBuffer, buf(b.rays)),
        b.list ? rhi::bufferWrite(6, ResourceType::StorageBuffer, b.list, b.listOffset, std::max<uint64_t>(b.listSize, 4))
               : rhi::bufferWrite(6, ResourceType::StorageBuffer, dummyBuffer_.buffer),
        b.instances ? rhi::bufferWrite(7, ResourceType::StorageBuffer, b.instances, b.instanceOffset, std::max<uint64_t>(b.instanceSize, 64))
                    : rhi::bufferWrite(7, ResourceType::StorageBuffer, dummyBuffer_.buffer),
        rhi::bufferWrite(8, ResourceType::StorageBuffer, buf(b.vertices)),
        rhi::bufferWrite(9, ResourceType::StorageBuffer, buf(b.indices)),
        rhi::textureWrite(10, ResourceType::StorageTexture, view(b.outIrradiance, dummyArray_.view), rhi::Layout::General),
        rhi::textureWrite(11, ResourceType::StorageTexture, view(b.outVisibility, dummyArray_.view), rhi::Layout::General),
        rhi::textureWrite(12, ResourceType::SampledTexture, view(b.irradianceHistory, dummyArray_.view)),
        rhi::textureWrite(13, ResourceType::SampledTexture, view(b.visibilityHistory, dummyArray_.view)),
        rhi::bufferWrite(14, ResourceType::StorageBuffer, buf(b.probes)),
        rhi::textureWrite(15, ResourceType::SampledTexture, view(b.heightfield, dummy2D_.view)),
    };
    ctx_->updateSet(set, w);
}

void GlobalIllumination::resetHistory() {
    std::fill(fresh_.begin(), fresh_.end(), uint8_t{1});
    std::fill(levelDone_.begin(), levelDone_.end(), uint8_t{0});
    for (Cascade& c : cascades_) c.placed = false;
    cursor_ = 0;
    clearAtlas_ = true;  // the probes' tiles of an earlier picture must not show (alpha 0: not traced yet)
    nextLevel_ = 0;
}

// ================================================================================== the frame

bool GlobalIllumination::record(const Inputs& in) {
    std::memset(frameData_, 0, sizeof(frameData_));
    frameIrradiance_ = frameVisibility_ = {};
    frameProbes_ = {};
    stats_ = Stats{};
    const bool on = ready_ && in.graph && in.env && in.quality && in.frameSet && in.frameOffset && in.env->globalIllumination.enabled &&
                    in.quality->giQuality > 0;
    if (!on) {
        if (cascadeCount_) {
            cascadeCount_ = 0;  // a fresh start when it comes back
            resetHistory();
        }
        return false;
    }
    ME_PROFILE_SCOPE("Render: global illumination");
    RenderGraph& g = *in.graph;
    const uint32_t frameIndex = in.frameIndex;
    const Budget budget = budgetFor(in.quality->giQuality);
    if (in.cut || budget.cascades != cascadeCount_ || budget.spacing != baseSpacing_) {
        resetHistory();
        cascadeCount_ = budget.cascades;
        baseSpacing_ = budget.spacing;
    }
    ++frame_;

    // --- the clipmaps follow the camera in whole cells (probes) and in steps of 4 voxels (scene)
    const Vec3 cam = in.cameraWorld;
    const int dims[3] = {static_cast<int>(kGridX), static_cast<int>(kGridY), static_cast<int>(kGridZ)};
    bool levelMoved[kMaxCascades] = {};
    for (uint32_t c = 0; c < cascadeCount_; ++c) {
        Cascade& cs = cascades_[c];
        // three times as far apart per cascade: 1 / 3 / 9 / 27 m reach ~430 m around the camera (doubling
        // reached only ~64 m: beyond it materials fell back to the sky's light)
        cs.spacing = baseSpacing_ * std::pow(3.0f, static_cast<float>(c));
        cs.voxel = cs.spacing / 4.0f;
        const float camv[3] = {cam.x, cam.y, cam.z};
        int first[3];
        // the camera's cell sits (dims - 1) / 2 cells from the first: then the grid always covers -7..+7 cells
        // (vertically -5..+5) around the camera, which is where materials blend it in (me_gi.slang)
        for (int a = 0; a < 3; ++a) first[a] = floorDiv(camv[a], cs.spacing) - (dims[a] - 1) / 2;
        // probes that entered the grid: fresh (traced first, no history)
        const uint32_t base = c * kProbesPerCascade;
        if (!cs.placed) {
            std::fill(fresh_.begin() + base, fresh_.begin() + base + kProbesPerCascade, uint8_t{1});
        } else if (first[0] != cs.first[0] || first[1] != cs.first[1] || first[2] != cs.first[2]) {
            for (uint32_t i = 0; i < kProbesPerCascade; ++i) {
                const int phys[3] = {static_cast<int>(i % kGridX), static_cast<int>((i / kGridX) % kGridY), static_cast<int>(i / (kGridX * kGridY))};
                bool inside = true;
                for (int a = 0; a < 3; ++a) {
                    const int local = (((phys[a] - first[a]) % dims[a]) + dims[a]) % dims[a];
                    const int cell = first[a] + local;
                    inside &= cell >= cs.first[a] && cell < cs.first[a] + dims[a];
                }
                if (!inside) fresh_[base + i] = 1;
            }
        }
        std::memcpy(cs.first, first, sizeof(first));
        // the scene level: re-centered when the camera is more than 4 voxels from its center
        for (int a = 0; a < 3; ++a) {
            const int want = floorDiv(camv[a], cs.voxel) - static_cast<int>(kVox) / 2;
            if (!cs.placed || std::abs(want - cs.levelFirst[a]) > 4) {
                if (cs.placed && want != cs.levelFirst[a]) levelMoved[c] = true;
                cs.levelFirst[a] = want;
            }
        }
        if (!cs.placed) levelMoved[c] = true;
        cs.placed = true;
    }

    // --- the levels voxelized this frame: every one that moved (its new edge holds stale voxels from
    // the clipmap's other side: tracing through them would put phantom geometry into the probes) or
    // was never done; else one in turn (moving objects show up within `cascades` frames)
    uint32_t levels[kMaxCascades];
    uint32_t levelCount = 0;
    for (uint32_t c = 0; c < cascadeCount_; ++c)
        if (levelMoved[c] || !levelDone_[c]) levels[levelCount++] = c;
    if (levelCount == 0) {
        levels[levelCount++] = nextLevel_ % cascadeCount_;
        nextLevel_ = (nextLevel_ + 1) % cascadeCount_;
    }
    for (uint32_t k = 0; k < levelCount; ++k) levelDone_[levels[k]] = 1;
    stats_.voxelizedLevel = levels[0];

    // --- parameters shared by every pass
    GiParams p{};
    for (uint32_t c = 0; c < kMaxCascades; ++c) {
        const Cascade& cs = cascades_[std::min(c, cascadeCount_ - 1)];
        for (int a = 0; a < 3; ++a) {
            p.level[c][a] = static_cast<float>(cs.levelFirst[a]);
            p.cascade[c][a] = static_cast<float>(cs.first[a]);
        }
        p.level[c][3] = cs.voxel;
        p.cascade[c][3] = cs.spacing;
    }
    randomRotation(frame_, p.rotation);
    const float maxDistance = cascades_[cascadeCount_ - 1].voxel * static_cast<float>(kVox);
    p.counts[0] = static_cast<float>(cascadeCount_);
    p.counts[1] = static_cast<float>(std::min(budget.rays, kMaxRays));
    p.counts[3] = in.shadowRays ? 1.0f : 0.0f;
    // hysteresis per update: a probe is updated every total / budget frames, and its light should follow
    // changes in under two seconds whatever the quality: 0.99 per frame, compounded over that interval
    {
        const float interval = static_cast<float>(cascadeCount_ * kProbesPerCascade) / static_cast<float>(std::max(budget.probesPerFrame, 1u));
        p.blend[0] = std::clamp(std::pow(0.99f, interval), 0.6f, 0.97f);
    }
    p.blend[1] = in.preExposure;
    p.blend[2] = 1.0f / std::max(in.preExposure, 1e-30f);
    p.blend[3] = maxDistance;
    p.origin[0] = in.renderOrigin.x;
    p.origin[1] = in.renderOrigin.y;
    p.origin[2] = in.renderOrigin.z;

    // --- this frame's probes: new ones first, then in turn (cascade 0 twice as often). Not before every
    // level was voxelized since the last reset: rays through stale voxels (the scene before a cut) would
    // put light into the probes that takes long to fade (until then materials use the sky's light).
    bool sceneReady = true;
    for (uint32_t c = 0; c < cascadeCount_; ++c) sceneReady &= levelDone_[c] != 0;
    list_.clear();
    const uint32_t total = cascadeCount_ * kProbesPerCascade;
    const uint32_t want = sceneReady ? std::min(budget.probesPerFrame, kMaxListed) : 0u;
    for (uint32_t i = 0; i < total && list_.size() < want; ++i)
        if (fresh_[i]) list_.push_back(i | 0x80000000u);
    for (uint32_t n = 0; n < total * 2 && list_.size() < want; ++n) {
        cursor_ = (cursor_ + 1) % (total + kProbesPerCascade);
        const uint32_t i = cursor_ < total ? cursor_ : cursor_ - total;  // the extra turn goes over cascade 0 again
        if (!fresh_[i]) list_.push_back(i);
    }
    for (uint32_t e : list_) fresh_[e & 0x7FFFFFFFu] = 0;
    p.counts[2] = static_cast<float>(list_.size());
    const uint64_t listOffset = list_.empty() ? UINT64_MAX : upload(frameIndex, list_.data(), list_.size() * 4);
    stats_.cascades = cascadeCount_;
    stats_.probesTraced = static_cast<uint32_t>(list_.size());
    stats_.rays = static_cast<uint32_t>(list_.size()) * static_cast<uint32_t>(p.counts[1]);

    // --- the instances of a voxelized level, grouped by mesh part (one dispatch per group)
    struct Group {
        uint32_t source = 0;  // first MeshSource of the group
        uint64_t offset = 0;  // its instances in the upload buffer
        uint32_t count = 0;
        bool proxy = false;   // the instances are bounding boxes (the cube mesh)
    };
    auto gather = [&](uint32_t level) {
        std::vector<Group> groups;
        if (!in.meshes) return groups;
        const Cascade& lv = cascades_[level];
        const float lo[3] = {static_cast<float>(lv.levelFirst[0]) * lv.voxel, static_cast<float>(lv.levelFirst[1]) * lv.voxel,
                             static_cast<float>(lv.levelFirst[2]) * lv.voxel};
        const float extent = lv.voxel * static_cast<float>(kVox);
        order_.clear();
        const std::vector<MeshSource>& meshes = *in.meshes;
        for (uint32_t i = 0; i < meshes.size(); ++i) {
            const MeshSource& m = meshes[i];
            if (level > 0 && m.radius < lv.voxel * 0.25f) continue;  // smaller than the level can show
            const Vec3 w = m.center + in.renderOrigin;
            const float wc[3] = {w.x, w.y, w.z};
            bool overlap = true;
            for (int a = 0; a < 3; ++a) overlap &= wc[a] + m.radius >= lo[a] && wc[a] - m.radius <= lo[a] + extent;
            if (overlap) order_.push_back(i);
        }
        // (no sort: the renderer's items come sorted by material and mesh, so instances of a mesh part
        // mostly come in runs; a mesh split over runs only costs another dispatch)
        if (order_.size() > kMaxInstances) order_.resize(kMaxInstances);
        // On coarse levels a mesh with far more triangles than voxels it can touch (a sphere of 3600
        // triangles in two voxels) becomes its bounding box: 12 triangles of the cube, transformed.
        // Level 0 always takes the real triangles.
        const float voxelArea = lv.voxel * lv.voxel;
        auto proxied = [&](const MeshSource& m) {
            if (level == 0 || !in.cubeVertices || !in.cubeIndices || in.cubeIndexCount == 0) return false;
            const float span = 2.0f * m.radius;
            return static_cast<float>(m.indexCount / 3) > 4.0f * span * span / voxelArea + 12.0f;
        };
        std::stable_partition(order_.begin(), order_.end(), [&](uint32_t i) { return !proxied(meshes[i]); });
        instances_.resize(order_.size());
        size_t firstProxy = order_.size();
        for (size_t k = 0; k < order_.size(); ++k) {
            const MeshSource& m = meshes[order_[k]];
            SceneInstance inst = *m.instance;
            if (proxied(m)) {
                firstProxy = std::min(firstProxy, k);
                // the unit cube stands on y = 0 with x, z centered: scale to the bounds, move to their bottom center
                const Vec3 size = m.boundsMax - m.boundsMin;
                const Vec3 bottom{(m.boundsMin.x + m.boundsMax.x) * 0.5f * inst.scale[0], m.boundsMin.y * inst.scale[1],
                                  (m.boundsMin.z + m.boundsMax.z) * 0.5f * inst.scale[2]};
                float r[3][3];
                rotationMatrix(inst.yaw, inst.pitch, inst.roll, r);
                for (int a = 0; a < 3; ++a) inst.position[a] += r[a][0] * bottom.x + r[a][1] * bottom.y + r[a][2] * bottom.z;
                inst.scale[0] *= std::max(size.x, 1e-3f);
                inst.scale[1] *= std::max(size.y, 1e-3f);
                inst.scale[2] *= std::max(size.z, 1e-3f);
            }
            instances_[k] = inst;
        }
        const uint64_t instancesOffset = instances_.empty() ? UINT64_MAX : upload(frameIndex, instances_.data(), instances_.size() * sizeof(SceneInstance));
        if (instancesOffset == UINT64_MAX) return groups;
        for (size_t k = 0; k < firstProxy;) {
            size_t e = k + 1;
            while (e < firstProxy && meshes[order_[e]].mesh == meshes[order_[k]].mesh && e - k < 65535) ++e;
            groups.push_back({order_[k], instancesOffset + k * sizeof(SceneInstance), static_cast<uint32_t>(e - k), false});
            stats_.voxelizedTriangles += meshes[order_[k]].indexCount / 3 * static_cast<uint32_t>(e - k);
            k = e;
        }
        for (size_t k = firstProxy; k < order_.size(); k += 65535) {
            const uint32_t n = static_cast<uint32_t>(std::min<size_t>(65535, order_.size() - k));
            groups.push_back({order_[k], instancesOffset + k * sizeof(SceneInstance), n, true});
            stats_.voxelizedTriangles += in.cubeIndexCount / 3 * n;
        }
        stats_.voxelDispatches += static_cast<uint32_t>(groups.size());
        return groups;
    };

    // --- the graph: persistent textures and buffers, every pass on set 0 (the frame) + set 1
    auto import = [&](const char* name, Image& image, uint32_t w, uint32_t h, rhi::Format format, uint32_t layers) {
        RGImportedTexture s;
        s.image = image.image;
        s.view = image.view;
        s.layout = rhi::Layout::ShaderReadOnly;
        s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        s.finalLayout = rhi::Layout::ShaderReadOnly;
        s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader | rhi::stage::VertexShader;
        s.finalAccess = rhi::access::ShaderSampledRead;
        return g.importTexture(name, {w, h, format, layers}, s);
    };
    const uint32_t irrW = kGridX * kGridY * kIrradianceTile, irrH = kGridZ * kIrradianceTile;
    const uint32_t visW = kGridX * kGridY * kVisibilityTile, visH = kGridZ * kVisibilityTile;
    const RGTexture voxelsTex = import("GI Voxels", voxels_, kVox, kVox, kVoxelFormat, 1);
    const RGTexture distanceTex = import("GI Distance", distance_A_, kVox, kVox, kDistanceFormat, 1);
    const RGTexture tmp0 = import("GI Distance (x)", distanceTmp_[0], kVox, kVox, kDistanceFormat, 1);
    const RGTexture tmp1 = import("GI Distance (y)", distanceTmp_[1], kVox, kVox, kDistanceFormat, 1);
    const RGTexture irradiance = import("GI Irradiance", irradiance_, irrW, irrH, kProbeFormat, kMaxCascades);
    const RGTexture visibility = import("GI Visibility", visibility_, visW, visH, kProbeFormat, kMaxCascades);
    const RGTexture irradianceHistory = import("GI Irradiance (history)", irradianceHistory_, irrW, irrH, kProbeFormat, kMaxCascades);
    const RGTexture visibilityHistory = import("GI Visibility (history)", visibilityHistory_, visW, visH, kProbeFormat, kMaxCascades);
    RGImportedBuffer pb;
    pb.buffer = probes_.buffer;
    pb.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    pb.access = rhi::access::ShaderStorageRead;
    const RGBuffer probesBuf = g.importBuffer("GI Probes", pb);
    RGImportedBuffer rb;
    rb.buffer = rays_.buffer;
    const RGBuffer raysBuf = g.importBuffer("GI Rays", rb);

    const rhi::ResourceSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    PostProcess* kit = post_;
    const rhi::PipelineLayout layout = layout_;
    const rhi::Buffer uploadBuffer = frames_[frameIndex].upload.buffer;
    // uploads a copy of the parameters with this dispatch's fields; binds both sets
    auto bind = [this, kit, frameSet, frameOffset, frameIndex, layout](rhi::CommandList& cmd, rhi::Pipeline pipeline, const GiParams& params,
                                                                       Bindings b) {
        rhi::ResourceSet set = allocateSet(frameIndex);
        if (!set || !*frameSet || !pipeline) return false;
        if (!kit->uploadParams(frameIndex, &params, sizeof(params), b.uniform, b.uniformOffset)) return false;
        writeSet(set, b);
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        const rhi::ResourceSet sets[2] = {*frameSet, set};
        cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
        cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
        return true;
    };
    post_->beginFrame(frameIndex);

    // 0. after a reset: every tile empty (alpha 0 = not traced yet: materials skip such probes)
    if (clearAtlas_) {
        clearAtlas_ = false;
        g.addPass("GI Reset", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.write(irradiance, RGUsage::TransferDst);
            b.write(visibility, RGUsage::TransferDst);
            return [=](RGContext& c) {
                const float zero[4] = {0, 0, 0, 0};
                c.cmd.clearColor(c.image(irradiance), rhi::Layout::TransferDst, zero);
                c.cmd.clearColor(c.image(visibility), rhi::Layout::TransferDst, zero);
            };
        });
    }

    // 1. the scene, per level: clear it, voxelize its meshes and terrains, then the distances
    for (uint32_t li = 0; li < levelCount; ++li) {
        const uint32_t level = levels[li];
        std::vector<Group> groups = gather(level);
        GiParams lp = p;
        lp.dispatch0[0] = static_cast<float>(level);
        g.addPass("GI Clear", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.readWrite(voxelsTex, RGUsage::StorageReadWrite);  // the other levels' voxels stay
            return [=](RGContext& c) {
                Bindings bb;
                bb.outVoxels = c.view(voxelsTex);
                if (bind(c.cmd, clear_, lp, bb)) c.cmd.dispatch(kVox / 4, kVox / 4, kVox / 4);
            };
        });
        g.addPass("GI Voxelize", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.readWrite(voxelsTex, RGUsage::StorageReadWrite);
            return [=, this, groups = std::move(groups), meshes = in.meshes, heightfields = in.heightfields, cubeVertices = in.cubeVertices,
                    cubeIndices = in.cubeIndices, cubeIndexCount = in.cubeIndexCount](RGContext& c) {
                Bindings bb;
                bb.outVoxels = c.view(voxelsTex);
                for (const Group& gr : groups) {
                    const MeshSource& source = (*meshes)[gr.source];
                    MeshSource m = source;
                    if (gr.proxy) {
                        m.vertices = cubeVertices;
                        m.indices = cubeIndices;
                        m.firstIndex = 0;
                        m.indexCount = cubeIndexCount;
                    }
                    GiParams dp = lp;
                    const uint32_t triangles = m.indexCount / 3;
                    dp.dispatch0[1] = static_cast<float>(triangles);
                    dp.dispatch0[2] = static_cast<float>(gr.count);
                    dp.dispatch0[3] = static_cast<float>(m.firstIndex);
                    dp.dispatch1[0] = 1.0f;
                    Bindings vb = bb;
                    vb.instances = uploadBuffer;
                    vb.instanceOffset = gr.offset;
                    vb.instanceSize = uint64_t{gr.count} * sizeof(SceneInstance);
                    vb.vertices = m.vertices;
                    vb.indices = m.indices;
                    if (triangles && bind(c.cmd, voxelize_, dp, vb)) c.cmd.dispatch((triangles + 63) / 64, gr.count, 1);
                }
                for (const GiHeightfield& h : heightfields) {
                    if (!h.heights || h.resolution < 2) continue;
                    GiParams hp = lp;
                    hp.dispatch1[1] = h.albedo[0];
                    hp.dispatch1[2] = h.albedo[1];
                    hp.dispatch1[3] = h.albedo[2];
                    hp.dispatch2[0] = h.corner.x;
                    hp.dispatch2[1] = h.corner.z;
                    hp.dispatch2[2] = h.size;
                    hp.dispatch2[3] = static_cast<float>(h.resolution);
                    hp.dispatch3[0] = h.corner.y;
                    Bindings hb = bb;
                    hb.heightfield = h.heights;
                    if (bind(c.cmd, heightfield_, hp, hb)) c.cmd.dispatch(kVox / 8, kVox / 8, 1);
                }
            };
        });
        // distances: x (from the voxels) -> tmp0, y -> tmp1, z -> the level's slice of the distance field
        const RGTexture sources[3] = {voxelsTex, tmp0, tmp1};
        const RGTexture targets[3] = {tmp0, tmp1, distanceTex};
        static const char* kNames[3] = {"GI Distance X", "GI Distance Y", "GI Distance Z"};
        for (int axis = 0; axis < 3; ++axis) {
            const RGTexture src = sources[axis], dst = targets[axis];
            const rhi::Pipeline pipeline = distance_[axis];
            g.addPass(kNames[axis], RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(src);
                if (axis == 2) b.readWrite(dst, RGUsage::StorageReadWrite);  // the other levels' slices stay
                else b.write(dst, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    Bindings db;
                    if (axis == 0) db.voxels = c.view(src);
                    else db.distance = c.view(src);
                    db.outDistance = c.view(dst);
                    if (bind(c.cmd, pipeline, lp, db)) c.cmd.dispatch(kVox / 4, kVox / 4, kVox / 4);
                };
            });
        }
    }
    // 2. the probes: out of geometry, or off
    g.addPass("GI Probe State", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(distanceTex);
        b.write(probesBuf, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            Bindings sb;
            sb.distance = c.view(distanceTex);
            sb.probes = c.buffer(probesBuf);
            if (bind(c.cmd, probeState_, p, sb)) c.cmd.dispatch((cascadeCount_ * kProbesPerCascade + 63) / 64, 1, 1);
        };
    });
    if (listOffset != UINT64_MAX) {
        const uint32_t listed = static_cast<uint32_t>(list_.size());
        const uint64_t listBytes = uint64_t{listed} * 4;
        // 3. rays from this frame's probes (the light of the probes' last update gives the next bounce)
        g.addPass("GI Trace", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (in.reads) in.reads(b);
            b.read(voxelsTex);
            b.read(distanceTex);
            b.read(irradiance);
            b.read(visibility);
            b.read(probesBuf, RGUsage::StorageRead);
            b.write(raysBuf, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                Bindings tb;
                tb.voxels = c.view(voxelsTex);
                tb.distance = c.view(distanceTex);

                tb.rays = c.buffer(raysBuf);
                tb.list = uploadBuffer;
                tb.listOffset = listOffset;
                tb.listSize = listBytes;
                if (bind(c.cmd, trace_, p, tb)) c.cmd.dispatch(listed, 1, 1);
            };
        });
        // 4. the probes' history (what the blend mixes with), then the rays into their tiles
        g.addPass("GI History", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
            b.read(irradiance, RGUsage::TransferSrc);
            b.read(visibility, RGUsage::TransferSrc);
            b.write(irradianceHistory, RGUsage::TransferDst);
            b.write(visibilityHistory, RGUsage::TransferDst);
            return [=](RGContext& c) {
                auto copy = [&](RGTexture src, RGTexture dst, uint32_t w, uint32_t h) {
                    rhi::TextureCopy region;
                    region.src.layerCount = region.dst.layerCount = kMaxCascades;
                    region.src.width = region.dst.width = w;
                    region.src.height = region.dst.height = h;
                    c.cmd.copyTexture(c.image(src), rhi::Layout::TransferSrc, c.image(dst), rhi::Layout::TransferDst,
                                      std::span<const rhi::TextureCopy>(&region, 1));
                };
                copy(irradiance, irradianceHistory, irrW, irrH);
                copy(visibility, visibilityHistory, visW, visH);
            };
        });
        g.addPass("GI Blend", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(raysBuf, RGUsage::StorageRead);
            b.read(irradianceHistory);
            b.read(visibilityHistory);
            b.readWrite(irradiance, RGUsage::StorageReadWrite);
            b.readWrite(visibility, RGUsage::StorageReadWrite);
            return [=](RGContext& c) {
                Bindings bb;
                bb.rays = c.buffer(raysBuf);
                bb.list = uploadBuffer;
                bb.listOffset = listOffset;
                bb.listSize = listBytes;
                bb.irradianceHistory = c.view(irradianceHistory);
                bb.visibilityHistory = c.view(visibilityHistory);
                bb.outIrradiance = c.view(irradiance);
                bb.outVisibility = c.view(visibility);
                if (bind(c.cmd, blendIrradiance_, p, bb)) c.cmd.dispatch(listed, 1, 1);
                if (bind(c.cmd, blendVisibility_, p, bb)) c.cmd.dispatch(listed, 1, 1);
            };
        });
    }

    // --- what materials read (MEFrame::gi0, giCascade)
    const GlobalIlluminationSettings& s = in.env->globalIllumination;
    frameData_[0] = 1.0f;
    frameData_[1] = std::max(s.intensity, 0.0f) * in.preExposure;
    frameData_[2] = static_cast<float>(cascadeCount_);
    frameData_[3] = std::clamp(s.skyOcclusion, 0.0f, 1.0f);
    for (uint32_t c = 0; c < kMaxCascades; ++c) {
        const Cascade& cs = cascades_[std::min(c, cascadeCount_ - 1)];
        for (int a = 0; a < 3; ++a) frameData_[4 + c * 4 + static_cast<uint32_t>(a)] = static_cast<float>(cs.first[a]);
        frameData_[4 + c * 4 + 3] = cs.spacing;
    }
    frameIrradiance_ = irradiance;
    frameVisibility_ = visibility;
    frameProbes_ = probesBuf;
    return true;
}

}  // namespace me::render
