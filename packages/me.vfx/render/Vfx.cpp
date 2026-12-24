#include "Vfx.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/RendererExtension.h"
#include "me/vfx/VfxRuntime.h"
#include "me/core/VirtualFiles.h"

namespace me::render {
namespace {

constexpr uint32_t kSetBindings = 16;     // set 3 (me_vfx.slang)
constexpr uint32_t kMaxSetBindings = 18;  // Compat: + 16 / 17, the vertices and indices Position: Mesh samples
constexpr uint32_t kSetsPerPool = 64;
constexpr uint32_t kForgetFrames = 240;   // an instance no view showed for this long is destroyed
constexpr uint64_t kEmptyFrames = 8;       // ... or this long when it has no particle left (a finished one-shot)
constexpr size_t kParkedPerEffect = 8;     // instances kept for reuse per effect (one-shots: no allocation per shot)
constexpr size_t kParkedMax = 64;
constexpr float kBudgetNear = 15.0f;       // m: effects this close keep spawning everything over the budget
constexpr uint64_t kReadbackBytes = 64 * 1024;
constexpr uint32_t kCounters = vfx::kCountersPerSystem;
constexpr uint32_t kDrawArgs = 16, kUpdateArgs = 8, kEventArgs = 12, kSortedCounter = 56;
constexpr uint32_t kTrailSlot = 5;  // + 1: sample this frame (me_vfx.slang)
constexpr uint32_t kAnchor = 57;    // x, y, z (floats): what the effect's positions count from
constexpr float kAnchorStep = 1024.0f;  // meters between anchors, and how far an effect may be from its own

// The anchor of an effect: the point of a coarse grid next to it.
Vec3 anchorFor(const WorldPosition& p) {
    const auto snap = [](double v) { return static_cast<float>(std::round(v / kAnchorStep) * kAnchorStep); };
    return {snap(p.exactX()), snap(p.exactY()), snap(p.exactZ())};
}


// Must match VfxPush in shaders/lib/me_vfx.slang.
struct Push {
    float t[12];
    uint32_t counts[4];
    float time[4];
    uint32_t seeds[4];
    float eventPos[4];
    float eventData[4];
};
static_assert(sizeof(Push) == 128);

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

uint64_t alignUp(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

uint32_t hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

uint32_t nextPow2(uint32_t v) {
    uint32_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

// The engine's rotation order (meRotate in me_core.slang): roll (Z), pitch (X), yaw (Y).
Vec3 rotate(Vec3 v, float yaw, float pitch, float roll) {
    const float sr = std::sin(roll), cr = std::cos(roll);
    v = {v.x * cr - v.y * sr, v.x * sr + v.y * cr, v.z};
    const float sp = std::sin(pitch), cp = std::cos(pitch);
    v = {v.x, v.y * cp - v.z * sp, v.y * sp + v.z * cp};
    const float sy = std::sin(yaw), cy = std::cos(yaw);
    return {v.x * cy + v.z * sy, v.y, -v.x * sy + v.z * cy};
}

void memoryBarrier(rhi::CommandList& cmd, rhi::Stages srcStages, rhi::Access srcAccess, rhi::Stages dstStages,
                   rhi::Access dstAccess) {
    rhi::MemoryBarrier b;
    b.srcStages = srcStages;
    b.srcAccess = srcAccess;
    b.dstStages = dstStages;
    b.dstAccess = dstAccess;
        cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&b, 1));
}

constexpr rhi::Stages kCompute = rhi::stage::ComputeShader;
constexpr rhi::Access kRW = rhi::access::ShaderStorageRead | rhi::access::ShaderStorageWrite;
void computeToCompute(rhi::CommandList& cmd) {
    memoryBarrier(cmd, kCompute, rhi::access::ShaderStorageWrite, kCompute | rhi::stage::DrawIndirect,
                  kRW | rhi::access::IndirectCommandRead);
}

double steadySeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool hasEvent(const std::vector<std::string>& names, const std::string& name) { return std::find(names.begin(), names.end(), name) != names.end(); }

}  // namespace

Vfx::Vfx() = default;
Vfx::~Vfx() = default;

// ================================================================================== init

bool Vfx::createBuffer(Buffer& out, const char* name, uint64_t size, rhi::BufferUsage usage, bool hostVisible) {
    const uint64_t bytes = std::max<uint64_t>(size, 16);
    // host-visible VFX buffers are read back (statistics) and written: random access, cached
    out.buffer = ctx_->createBuffer({bytes, usage, hostVisible ? rhi::Memory::Readback : rhi::Memory::GpuOnly, name});
    if (!out.buffer) return false;
    out.mapped = ctx_->mapped(out.buffer);
    out.size = bytes;
    return true;
}

void Vfx::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    ctx_->destroyBuffer(b.buffer);
    b = Buffer{};
}

rhi::Pipeline Vfx::computePipeline(const std::vector<uint32_t>& spirv, const char* entry) {
    if (spirv.empty()) return {};
    const rhi::ShaderModule module = ctx_->createShader({spirv, {}}, entry);
    if (!module) return {};
    const rhi::ComputePipelineDesc ci{module, entry, layout_};
    rhi::Pipeline pipeline = {};
    if (!(pipeline = ctx_->createComputePipeline(ci))) pipeline = {};
    ctx_->destroyShader(module);
    return pipeline;
}

bool Vfx::init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) {
    renderer_ = &renderer;
    ctx_ = in.device;
    alignment_ = in.bufferAlignment;
    compat_ = ctx_->caps().tier == rhi::Tier::Compat;
    setBindings_ = compat_ ? kMaxSetBindings : kSetBindings;
    rhi::Device& device = *ctx_;
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };

    // --- set 3: the particle buffers of one system (and the frame's particle lights)
    {
        rhi::ResourceBinding b[kMaxSetBindings]{};
        for (uint32_t i = 0; i < setBindings_; ++i)
            b[i] = {i, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, {}};
        setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, setBindings_));
        if (!setLayout_) return fail("vkCreateDescriptorSetLayout (vfx)");
        rhi::ResourceSetLayout sets[4] = {in.frameSetLayout, in.textureSetLayout, in.inputSetLayout, setLayout_};
        rhi::PushConstantRange range{rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(Push)};
        layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 4), std::span<const rhi::PushConstantRange>(&range, 1)});
        if (!layout_) return fail("vkCreatePipelineLayout (vfx)");
    }
    poolsRef_ = std::make_shared<std::vector<rhi::ResourceSetPool>>();

    // --- global buffers: particle lights, light count, cluster bins; a placeholder
    const rhi::BufferUsage storage = rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc;
    if (!createBuffer(lights_, "VFX: lights", uint64_t{lightCapacity_} * kLightBytes, storage, false) || !createBuffer(globals_, "VFX: globals", 256, storage, false) ||
        !createBuffer(bins_, "VFX: bins", uint64_t{in.lightClusters} * kBinStride * 4, storage, false) || !createBuffer(dummy_, "VFX: dummy", 256, storage, false))
        return fail("vfx buffers");
    // --- placeholders of set 2: a black color, a far depth
    {
        Image& c = dummyColor_;
        Image& d = dummyDepth_;
        if (!renderer.createImage(c.image, "VFX: scene color placeholder", SceneRenderer::kHdrFormat, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst, rhi::aspect::Color, 1, 1) ||
            !renderer.createImage(d.image, "VFX: depth placeholder", SceneRenderer::kDepthFormat, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst, rhi::aspect::Depth, 1, 1))
            return fail("vfx placeholder images");
        const rhi::Buffer globals = globals_.buffer, bins = bins_.buffer, dummy = dummy_.buffer;
        const rhi::Texture ci = c.image.image, di = d.image.image;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            const uint32_t init[2] = {0, lightCapacity_};
            cmd.updateBuffer(globals, 0, static_cast<uint32_t>(sizeof(init)), init);
            cmd.fillBuffer(bins, 0, UINT64_MAX, 0);
            cmd.fillBuffer(dummy, 0, UINT64_MAX, 0);
            rhi::imageBarrier(cmd, ci, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                        rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
            rhi::imageBarrier(cmd, di, rhi::aspect::Depth, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                        rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
            const float black[4] = {0, 0, 0, 0};
            cmd.clearColor(ci, rhi::Layout::TransferDst, black, 0, 1, 0, 1);
            cmd.clearDepth(di, rhi::Layout::TransferDst, kFarDepth);
            const rhi::Stages readers = rhi::stage::VertexShader | rhi::stage::FragmentShader | kCompute;
            rhi::imageBarrier(cmd, ci, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly,
                                        rhi::stage::Clear, rhi::access::TransferWrite, readers, rhi::access::ShaderSampledRead);
            rhi::imageBarrier(cmd, di, rhi::aspect::Depth, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly,
                                        rhi::stage::Clear, rhi::access::TransferWrite, readers, rhi::access::ShaderSampledRead);
            memoryBarrier(cmd, rhi::stage::AllTransfer | rhi::stage::Clear, rhi::access::TransferWrite,
                          rhi::stage::AllCommands, rhi::access::MemoryRead | rhi::access::MemoryWrite);
        });
        c.valid = d.valid = true;
    }
    for (Readback& r : readbacks_)
        if (!createBuffer(r.buffer, "VFX: readback", kReadbackBytes, rhi::buffer_usage::TransferDst, true)) return fail("vfx readback buffers");

    // --- the renderer's kernels
    const std::string dir = in.shaderDirectory + "/";
    auto builtin = [&](const char* entry) { return computePipeline(readSpirv(dir + "vfx." + entry + rhi::shaderFileSuffix(ctx_->caps())), entry); };
    reset_ = builtin("csReset");
    begin_ = builtin("csBegin");
    eventArgs_ = builtin("csEventArgs");
    finalize_ = builtin("csFinalize");
    sortKeys_ = builtin("csSortKeys");
    bitonic_ = builtin("csBitonicStep");
    lightBin_ = builtin("csLightBin");
    if (!reset_ || !begin_ || !eventArgs_ || !finalize_ || !sortKeys_ || !bitonic_ || !lightBin_) return fail("vfx kernels missing (shaders/vfx.*.spv)");

    // the global set: no system, only the lights and their bins
    if (!createGlobalSet()) return fail("vfx descriptor set");
    return true;
}

bool Vfx::createGlobalSet() {
    globalSet_ = allocateSet(&globalSetPool_);
    if (!globalSet_) return false;
    rhi::ResourceWrite writes[kMaxSetBindings];
    for (uint32_t i = 0; i < setBindings_; ++i) writes[i] = rhi::bufferWrite(i, rhi::ResourceType::StorageBuffer, dummy_.buffer);
    writes[11].buffer = lights_.buffer;
    writes[12].buffer = globals_.buffer;
    writes[13].buffer = bins_.buffer;
    ctx_->updateSet(globalSet_, std::span<const rhi::ResourceWrite>(writes, setBindings_));
    return true;
}

// The quality level asks for another number of particle lights: new buffers, and every effect plays from the start
// (the sets of its systems name the old ones, which frames in flight may still read).
void Vfx::setLightCapacity(uint32_t lights) {
    // csLightBin runs 64 lights per group, and a dispatch has at most 65535 groups
    const uint32_t capacity = std::clamp<uint32_t>(lights, 64, 65535u * 64u) / 64u * 64u;
    if (capacity == lightCapacity_ || lights == refusedLights_) return;
    const rhi::BufferUsage storage = rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc;
    Buffer buffer, globals;
    if (!createBuffer(buffer, "VFX: lights", uint64_t{capacity} * kLightBytes, storage, false) || !createBuffer(globals, "VFX: globals", 256, storage, false)) {
        logError("visual effects: no memory for {} particle lights, {} are kept", capacity, lightCapacity_);
        if (buffer.buffer) destroyBuffer(buffer);
        refusedLights_ = lights;
        return;
    }
    const rhi::Buffer target = globals.buffer;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        const uint32_t init[2] = {0, capacity};
        cmd.updateBuffer(target, 0, static_cast<uint32_t>(sizeof(init)), init);
        memoryBarrier(cmd, rhi::stage::AllTransfer, rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::MemoryRead | rhi::access::MemoryWrite);
    });
    for (auto& inst : instances_) {
        destroyInstance(*inst);
        inst->effect = nullptr;
    }
    for (auto& inst : parked_) destroyInstance(*inst);
    parked_.clear();
    destroyBuffer(lights_);
    destroyBuffer(globals_);
    lights_ = buffer;
    globals_ = globals;
    lightCapacity_ = capacity;
    refusedLights_ = 0;
    lightsFrame_ = UINT64_MAX;
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> pools = poolsRef_;
    ctx_->defer([device = ctx_, pools, pool = globalSetPool_, set = globalSet_] {
        if (pools && !pools->empty()) device->freeSet(pool, set);
    });
    if (!createGlobalSet()) logError("visual effects: no descriptor set for the particle lights");
}

void Vfx::shutdown() {
    if (!ctx_) return;
    for (auto& inst : instances_) destroyInstance(*inst);
    instances_.clear();
    for (auto& inst : parked_) destroyInstance(*inst);
    parked_.clear();
    for (auto& e : effects_) destroyEffect(*e);
    effects_.clear();
    rhi::Device& device = *ctx_;
    for (rhi::Pipeline* p : {&reset_, &begin_, &eventArgs_, &finalize_, &sortKeys_, &bitonic_, &lightBin_})
        if (*p) {
            rhi::Pipeline old = *p;
            device.destroyPipeline(old);
            *p = {};
        }
    for (Buffer* b : {&lights_, &globals_, &bins_, &dummy_}) destroyBuffer(*b);
    for (Readback& r : readbacks_) destroyBuffer(r.buffer);
    for (auto& [target, image] : depthHistory_) renderer_->destroyImageLater(image.image);
    depthHistory_.clear();
    renderer_->destroyImageLater(dummyColor_.image);
    renderer_->destroyImageLater(dummyDepth_.image);
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> pools = poolsRef_;
    rhi::ResourceSetLayout setLayout = setLayout_;
    rhi::PipelineLayout layout = layout_;
    rhi::Device* dev = ctx_;
    ctx_->defer([dev, pools, setLayout, layout] {
        if (pools)
            for (rhi::ResourceSetPool p : *pools) dev->destroySetPool(p);
        if (pools) pools->clear();
        if (layout) dev->destroyPipelineLayout(layout);
        if (setLayout) dev->destroySetLayout(setLayout);
    });
    pools_.clear();
    setLayout_ = {};
    layout_ = {};
    globalSet_ = {};
    ctx_ = nullptr;
}

rhi::ResourceSet Vfx::allocateSet(rhi::ResourceSetPool* poolOut) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        for (rhi::ResourceSetPool pool : pools_)
            if (const rhi::ResourceSet set = ctx_->allocateSet(pool, setLayout_)) {
                if (poolOut) *poolOut = pool;
                return set;
            }
        const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kSetsPerPool * setBindings_};
        const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1), true);
        if (!pool) return {};
        pools_.push_back(pool);
        poolsRef_->push_back(pool);
    }
    return {};
}

// ================================================================================== effects

bool Vfx::effectReady(Effect& e) {
    if (e.ready) return true;
    for (size_t i = 0; i < e.init.size(); ++i)
        if (!rhi::pipelineReady(e.init[i]) || !rhi::pipelineReady(e.update[i])) return false;
    auto shaderReady = [&](ShaderHandle h) { return renderer_->shaderReady(h); };
    if (!shaderReady(e.propertyShader)) return false;
    for (const auto& system : e.outputShaders)
        for (ShaderHandle h : system)
            if (!shaderReady(h)) return false;
    e.ready = true;
    return true;
}

bool Vfx::prewarm(uint64_t asset) {
    rhi::AsyncPipelines async(*ctx_);
    return effectFor(asset) != nullptr;
}

Vfx::Effect* Vfx::effectFor(uint64_t asset) {
    for (auto& e : effects_)
        if (e->asset == asset) return e->ok ? e.get() : nullptr;
    // Visual effects never stall a frame: their pipelines compile in the background and the effect
    // shows up when they are ready (effectReady). A warm-up made them ahead of time.
    rhi::AsyncPipelines async(*ctx_);
    auto e = std::make_unique<Effect>();
    e->asset = asset;
    e->version = ++effectVersion_;
    Effect* out = e.get();
    effects_.push_back(std::move(e));
    auto data = std::make_shared<vfx::CompiledEffect>();
    const AssetLoader& loader = renderer_->assetLoader();
    if (!loader.effect || !loader.effect(asset, *data)) {
        out->error = "the visual effect is not compiled (open it in the VFX Graph and fix its errors, or reimport it)";
        logWarn("visual effect {}: {}", AssetDatabase::idToString(asset), out->error);
        return nullptr;
    }
    const bool webgpu = ctx_->caps().backend == rhi::Backend::WebGPU;
    if (webgpu ? !data->useWebGpuStages() : (compat_ && !data->useCompatStages())) {
        out->error = webgpu ? "the visual effect was compiled without its WebGPU shaders (reimport it)"
                            : "the visual effect was compiled without the Compat tier's shaders (reimport it)";
        logWarn("visual effect {}: {}", AssetDatabase::idToString(asset), out->error);
        return nullptr;
    }
    out->data = data;
    std::string why;
    out->propertyShader = renderer_->createShader(data->propertyShader, &why);
    bool ok = out->propertyShader != 0;
    for (const vfx::EffectSystem& s : data->systems) {
        out->init.push_back(computePipeline(s.initSpirv, "csInit"));
        out->update.push_back(computePipeline(s.updateSpirv, "csUpdate"));
        ok = ok && out->init.back() && out->update.back();
        std::vector<ShaderHandle> shaders;
        for (const vfx::EffectOutput& o : s.outputs) {
            ShaderHandle h = 0;
            if (o.kind != vfx::OutputKind::Light) {
                h = renderer_->createShader(o.shader, &why);
                ok = ok && h != 0;
            }
            shaders.push_back(h);
        }
        out->outputShaders.push_back(std::move(shaders));
    }
    out->ok = ok;
    if (!ok) {
        out->error = why.empty() ? "cannot create the effect's pipelines" : why;
        logWarn("visual effect {}: {}", AssetDatabase::idToString(asset), out->error);
        destroyEffect(*out);
        out->error = why.empty() ? "cannot create the effect's pipelines" : why;
        return nullptr;
    }
    return out;
}

void Vfx::destroyEffect(Effect& e) {
    rhi::Device& device = *ctx_;
    for (auto* list : {&e.init, &e.update})
        for (rhi::Pipeline p : *list)
            if (p) device.destroyPipeline(p);
    e.init.clear();
    e.update.clear();
    for (const auto& shaders : e.outputShaders)
        for (ShaderHandle h : shaders)
            if (h) renderer_->destroyShader(h);
    e.outputShaders.clear();
    if (e.propertyShader) renderer_->destroyShader(e.propertyShader);
    e.propertyShader = 0;
    e.ok = false;
}

std::string Vfx::effectError(uint64_t asset) const {
    for (const auto& e : effects_)
        if (e->asset == asset) return e->error;
    return {};
}

void Vfx::invalidate(uint64_t asset) {
    for (auto it = effects_.begin(); it != effects_.end(); ++it) {
        if ((*it)->asset != asset) continue;
        for (auto& inst : instances_)
            if (inst->effect == it->get()) {
                destroyInstance(*inst);
                inst->effect = nullptr;
            }
        for (auto p = parked_.begin(); p != parked_.end();)
            if ((*p)->effect == it->get()) {
                destroyInstance(**p);
                p = parked_.erase(p);
            } else {
                ++p;
            }
        destroyEffect(**it);
        effects_.erase(it);
        return;
    }
}

void Vfx::invalidateAll() {
    for (auto& inst : instances_) {
        destroyInstance(*inst);
        inst->effect = nullptr;
    }
    for (auto& inst : parked_) destroyInstance(*inst);
    parked_.clear();
    for (auto& e : effects_) destroyEffect(*e);
    effects_.clear();
}

void Vfx::destroyTarget(uint32_t target) {
    auto it = depthHistory_.find(target);
    if (it == depthHistory_.end()) return;
    renderer_->destroyImageLater(it->second.image);
    depthHistory_.erase(it);
}

// ================================================================================== instances

bool Vfx::createInstance(Instance& inst, const SceneEffect& se) {
    const vfx::CompiledEffect& fx = *inst.effect->data;
    inst.effectVersion = inst.effect->version;
    inst.systems.assign(fx.systems.size(), System{});
    // the buffer: counters of every system, then each system's particles, lists, events, sort keys
    uint64_t at = alignUp(uint64_t{kCounters} * 4 * fx.systems.size(), alignment_);
    for (size_t i = 0; i < fx.systems.size(); ++i) {
        const vfx::EffectSystem& s = fx.systems[i];
        System& sys = inst.systems[i];
        const uint64_t cap = s.capacity;
        bool receives = false;
        for (const vfx::EffectSystem& other : fx.systems)
            for (uint32_t t : other.eventTargets) receives = receives || t == i;
        bool sorted = false;
        for (const vfx::EffectOutput& o : s.outputs) sorted = sorted || o.sort;
        sys.sortCount = sorted && s.capacity <= vfx::kMaxSortedCapacity ? nextPow2(s.capacity) : 0;
        sys.particlesSize = cap * s.stride * 16;
        sys.listSize = cap * 4;
        sys.eventsSize = receives ? cap * vfx::kEventStride * 16 : 64;
        sys.sortSize = sys.sortCount ? uint64_t{sys.sortCount} * 8 : 64;
        auto take = [&](uint64_t bytes) {
            const uint64_t offset = at;
            at = alignUp(at + bytes, alignment_);
            return offset;
        };
        sys.particles = take(sys.particlesSize);
        sys.alive0 = take(sys.listSize);
        sys.alive1 = take(sys.listSize);
        sys.dead = take(sys.listSize);
        sys.events = take(sys.eventsSize);
        sys.sort = take(sys.sortSize);
        sys.trailSize = s.trailPoints ? cap * s.trailPoints * 16 : 64;
        sys.trail = take(sys.trailSize);
        sys.meshInfo = take(sizeof(MeshInfo));
        sys.spawners.assign(s.spawners.size(), vfx::Spawner{});
        sys.reset = true;
    }
    if (!createBuffer(inst.buffer, "VFX: particles", at,
                      rhi::buffer_usage::Storage | rhi::buffer_usage::Indirect | rhi::buffer_usage::TransferDst |
                          rhi::buffer_usage::TransferSrc,
                      false)) {
        logError("visual effect: cannot allocate {} bytes of particles", at);
        return false;
    }
    for (size_t i = 0; i < inst.systems.size(); ++i) {
        inst.systems[i].set = allocateSet(&inst.systems[i].setPool);
        if (!inst.systems[i].set) return false;
        writeSystemSet(inst, i);
        const vfx::EffectSystem& s = inst.effect->data->systems[i];
        if (compat_ && (s.sampleMesh || s.sampleEntity))
            for (uint32_t f = 0; f < rhi::Device::kFramesInFlight; ++f) {
                System& sys = inst.systems[i];
                sys.meshSets[f] = allocateSet(&sys.meshPools[f]);
                if (!sys.meshSets[f]) return false;
                writeSystemSet(inst, i, sys.meshSets[f]);
            }
    }
    // materials: the simulation's (properties) and one per output, with this instance's values
    MaterialFile values;
    inst.propertyMaterial = renderer_->createMaterial(inst.effect->propertyShader, values);
    for (size_t i = 0; i < inst.systems.size(); ++i)
        for (ShaderHandle h : inst.effect->outputShaders[i]) inst.systems[i].materials.push_back(h ? renderer_->createMaterial(h, values) : 0);
    startInstance(inst, se);
    return true;
}

// A new or reused instance: plays from the start (every system is reset on its first simulation).
void Vfx::startInstance(Instance& inst, const SceneEffect& se) {
    for (System& sys : inst.systems) {
        sys.reset = true;
        for (vfx::Spawner& sp : sys.spawners) sp.reset();
        sys.batches.clear();
        sys.spawnIndex = 0;
        sys.spawnCarry = 0.0f;
        sys.alive = 0;
        sys.trailSlot = 0;
        sys.trailClock = 0.0f;
    }
    inst.overridesKey = "\x01";  // applied on the first frame
    inst.seed = se.seed ? se.seed : hash(static_cast<uint32_t>(inst.id) ^ static_cast<uint32_t>(inst.id >> 32) ^ static_cast<uint32_t>(steadySeconds() * 1000.0));
    inst.restart = se.restart;
    inst.started = false;
    inst.stopped = false;
    inst.time = 0.0f;
    inst.frames = 0;
    inst.clock = -1.0;
    inst.pending.clear();
    inst.hasPosition = false;
    inst.anchored = false;
    inst.lastSim = 0;
    inst.visible = false;
}

void Vfx::destroyInstance(Instance& inst) {
    destroyBuffer(inst.buffer);
    rhi::Device& device = *ctx_;
    for (System& sys : inst.systems) {
        for (uint32_t f = 0; f < rhi::Device::kFramesInFlight; ++f)
            if (sys.meshSets[f]) {
                const rhi::ResourceSet set = sys.meshSets[f];
                const rhi::ResourceSetPool pool = sys.meshPools[f];
                std::shared_ptr<std::vector<rhi::ResourceSetPool>> pools = poolsRef_;
                rhi::Device* dev = &device;
                ctx_->defer([dev, pools, pool, set] {
                    if (pools && std::find(pools->begin(), pools->end(), pool) != pools->end()) dev->freeSet(pool, set);
                });
            }
        if (sys.set) {
            const rhi::ResourceSet set = sys.set;
            const rhi::ResourceSetPool pool = sys.setPool;
            std::shared_ptr<std::vector<rhi::ResourceSetPool>> pools = poolsRef_;
            rhi::Device* dev = &device;
            // freed once the GPU is done with it, unless the pools are gone already (shutdown)
            ctx_->defer([dev, pools, pool, set] {
                if (pools && std::find(pools->begin(), pools->end(), pool) != pools->end()) dev->freeSet(pool, set);
            });
        }
        for (MaterialHandle m : sys.materials)
            if (m) renderer_->destroyMaterial(m);
    }
    if (inst.propertyMaterial) renderer_->destroyMaterial(inst.propertyMaterial);
    inst.propertyMaterial = 0;
    inst.systems.clear();
}

void Vfx::writeSystemSet(Instance& inst, size_t system, rhi::ResourceSet set, rhi::Buffer vertices, rhi::Buffer indices) {
    const vfx::CompiledEffect& fx = *inst.effect->data;
    const System& sys = inst.systems[system];
    const vfx::EffectSystem& s = fx.systems[system];
    const rhi::Buffer b = inst.buffer.buffer;
    using rhi::ResourceType;
    rhi::ResourceWrite infos[kMaxSetBindings] = {
        rhi::bufferWrite(0, ResourceType::StorageBuffer, b, 0, uint64_t{kCounters} * 4 * fx.systems.size()),
        rhi::bufferWrite(1, ResourceType::StorageBuffer, b, sys.particles, sys.particlesSize),
        rhi::bufferWrite(2, ResourceType::StorageBuffer, b, sys.alive0, sys.listSize),
        rhi::bufferWrite(3, ResourceType::StorageBuffer, b, sys.alive1, sys.listSize),
        rhi::bufferWrite(4, ResourceType::StorageBuffer, b, sys.dead, sys.listSize),
        rhi::bufferWrite(5, ResourceType::StorageBuffer, b, sys.events, sys.eventsSize),
        rhi::bufferWrite(6, ResourceType::StorageBuffer, b, sys.sort, sys.sortSize),
        rhi::bufferWrite(7, ResourceType::StorageBuffer, dummy_.buffer),
        rhi::bufferWrite(8, ResourceType::StorageBuffer, dummy_.buffer),
        rhi::bufferWrite(9, ResourceType::StorageBuffer, dummy_.buffer),
        rhi::bufferWrite(10, ResourceType::StorageBuffer, dummy_.buffer),
        rhi::bufferWrite(11, ResourceType::StorageBuffer, lights_.buffer),
        rhi::bufferWrite(12, ResourceType::StorageBuffer, globals_.buffer),
        rhi::bufferWrite(13, ResourceType::StorageBuffer, bins_.buffer),
        rhi::bufferWrite(14, ResourceType::StorageBuffer, b, sys.trail, sys.trailSize),
        rhi::bufferWrite(15, ResourceType::StorageBuffer, b, sys.meshInfo, sizeof(MeshInfo)),
        rhi::bufferWrite(16, ResourceType::StorageBuffer, vertices ? vertices : dummy_.buffer),
        rhi::bufferWrite(17, ResourceType::StorageBuffer, indices ? indices : dummy_.buffer),
    };
    for (size_t t = 0; t < s.eventTargets.size() && t < vfx::kMaxEventTargets; ++t) {
        const uint32_t target = s.eventTargets[t];
        if (target < inst.systems.size())
            infos[7 + t] = rhi::bufferWrite(static_cast<uint32_t>(7 + t), ResourceType::StorageBuffer, b, inst.systems[target].events,
                                            inst.systems[target].eventsSize);
    }
    ctx_->updateSet(set ? set : sys.set, std::span<const rhi::ResourceWrite>(infos, setBindings_));
}

void Vfx::applyOverrides(Instance& inst, const vfx::PropertyOverrides& overrides) {
    const std::string key = vfx::formatOverrides(overrides);
    if (key == inst.overridesKey) return;
    inst.overridesKey = key;
    const vfx::CompiledEffect& fx = *inst.effect->data;
    MaterialFile values;
    for (const auto& [name, v] : overrides) {
        const int p = fx.findProperty(name);
        if (p < 0) continue;
        const ShaderProperty& prop = fx.properties[static_cast<size_t>(p)];
        if (prop.type == ShaderPropertyType::Texture2D) continue;
        values.values[prop.reference] = v;
    }
    renderer_->updateMaterial(inst.propertyMaterial, values);
    for (System& sys : inst.systems)
        for (MaterialHandle m : sys.materials)
            if (m) renderer_->updateMaterial(m, values);
}

// ================================================================================== per render

void Vfx::readStats(uint32_t frameIndex) {
    Readback& r = readbacks_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (r.frame == frame) return;  // this frame's (several views): keep appending
    if (r.frame != UINT64_MAX && r.buffer.mapped) {
        // this slot's commands are finished (its fence was waited before the frame began)
        ctx_->invalidate(r.buffer.buffer, 0, UINT64_MAX);
        const auto* words = static_cast<const uint32_t*>(r.buffer.mapped);
        uint32_t particles = 0;
        for (const Readback::Entry& e : r.entries) {
            uint32_t alive = 0;
            Instance* inst = nullptr;
            for (auto& i : instances_)
                if (i->id == e.id) inst = i.get();
            for (uint32_t s = 0; s < e.systems; ++s) {
                const uint32_t n = words[(e.offset / 4) + s];
                alive += n;
                if (inst && s < inst->systems.size()) inst->systems[s].alive = n;
            }
            particles += alive;
            vfx::VfxRuntime::instance().report(e.id, alive, e.finishedSpawning && alive == 0);  // C#: Vfx.IsAlive, OnFinished
        }
        stats_.lights = r.hasLights ? std::min(words[0], lightCapacity_) : 0u;  // a frame without particle lights has none
        stats_.particles = particles;
    }
    r.frame = frame;
    r.entries.clear();
    r.hasLights = false;
}

void Vfx::begin(const ExtensionFrame& in) {
    ME_PROFILE_SCOPE("Render: vfx");
    const SceneView& view = *in.view;
    const uint32_t frameIndex = in.frameIndex;
    const Mat4& viewProj = in.viewProj;  // without jitter (culling)
    view_ = &view;
    frameSet_ = in.frameSet;
    frameOffset_ = in.frameOffset;
    frameIndex_ = frameIndex;
    target_ = in.target;
    simulated_.clear();
    visible_.clear();
    sorted_.clear();
    opaque_.clear();
    transparent_.clear();
    binLights_ = false;
    depthCopy_ = colorCopy_ = false;
    viewInputs_ = {};
    stats_.instances = stats_.systems = 0;
    if (!ctx_) return;
    readStats(frameIndex);
    const uint64_t frame = ctx_->frameNumber();
    const double now = steadySeconds();
    // the quality level's particle budget: over it, effects farther than kBudgetNear spawn fewer
    const QualityLevel& quality = renderer_->quality();
    setLightCapacity(quality.vfxMaxLights);
    if (frame != budgetFrame_) {
        budgetFrame_ = frame;
        const float target = quality.vfxParticleBudget && stats_.particles > quality.vfxParticleBudget
                                 ? std::max(static_cast<float>(quality.vfxParticleBudget) / static_cast<float>(stats_.particles), 0.1f)
                                 : 1.0f;
        budgetScale_ += (target - budgetScale_) * 0.1f;
        stats_.budgetScale = budgetScale_;
    }

    for (const SceneEffect& se : view.lighting.effects) {
        if (!se.asset) continue;
        Instance* inst = nullptr;
        for (auto& i : instances_)
            if (i->id == se.id) inst = i.get();
        if (inst && inst->asset != se.asset) {
            destroyInstance(*inst);
            inst->effect = nullptr;
        }
        if (!inst) {
            // a parked instance of the same effect (and version) is reused: no new buffers
            Effect* effect = effectFor(se.asset);
            for (auto p = parked_.begin(); effect && p != parked_.end(); ++p)
                if ((*p)->asset == se.asset && (*p)->effect == effect && (*p)->effectVersion == effect->version) {
                    instances_.push_back(std::move(*p));
                    parked_.erase(p);
                    inst = instances_.back().get();
                    inst->id = se.id;
                    startInstance(*inst, se);
                    ++stats_.reused;
                    break;
                }
        }
        if (!inst) {
            instances_.push_back(std::make_unique<Instance>());
            inst = instances_.back().get();
            inst->id = se.id;
        }
        inst->asset = se.asset;
        inst->entity = se.entity;
        inst->lastSeen = frame;
        if (!inst->effect) {
            Effect* effect = effectFor(se.asset);
            if (!effect || !effectReady(*effect)) continue;  // missing, or still compiling (shown when ready)
            inst->effect = effect;
            if (!createInstance(*inst, se)) {
                destroyInstance(*inst);
                inst->effect = nullptr;
                continue;
            }
        }
        const vfx::CompiledEffect& fx = *inst->effect->data;
        // transform (rows of local -> world, counted from the effect's anchor)
        const Vec3 ax = rotate({se.scale.x, 0, 0}, se.yaw, se.pitch, se.roll);
        const Vec3 ay = rotate({0, se.scale.y, 0}, se.yaw, se.pitch, se.roll);
        const Vec3 az = rotate({0, 0, se.scale.z}, se.yaw, se.pitch, se.roll);
        if (inst->lastSim != frame) {  // (the views of a frame share the simulation and its anchor)
            const Vec3 away = se.position - WorldPosition(inst->anchor);
            if (!inst->anchored || std::max({std::abs(away.x), std::abs(away.y), std::abs(away.z)}) > kAnchorStep) inst->anchor = anchorFor(se.position);
            inst->anchored = true;
        }
        const Vec3 at = se.position - WorldPosition(inst->anchor);
        const Vec3 toRender = inst->anchor - view.renderOrigin;  // (whole meters: exact)
        const float t[12] = {ax.x, ay.x, az.x, at.x, ax.y, ay.y, az.y, at.y, ax.z, ay.z, az.z, at.z};
        std::memcpy(inst->transform, t, sizeof(t));
        applyOverrides(*inst, se.overrides);

        // --- the simulation: once per frame (the first view that shows the effect)
        if (inst->lastSim != frame) {
            inst->lastSim = frame;
            float dt = inst->clock < 0.0 ? 0.0f : static_cast<float>(std::min(now - inst->clock, 0.1));
            inst->clock = now;
            dt *= std::max(se.playRate, 0.0f);
            if (se.paused) dt = 0.0f;
            inst->simDt = dt;
            ++inst->frames;
            inst->frameSeed = hash(inst->frames * 0x9E3779B9u ^ inst->seed);
            std::vector<vfx::EffectEvent> events = std::move(inst->pending);
            inst->pending.clear();
            events.insert(events.end(), se.events.begin(), se.events.end());
            if (se.restart != inst->restart) {  // from the start: every particle goes
                inst->restart = se.restart;
                for (System& sys : inst->systems) {
                    sys.reset = true;
                    for (vfx::Spawner& sp : sys.spawners) sp.reset();
                    sys.spawnIndex = 0;
                }
                inst->started = false;
                inst->time = 0.0f;
            }
            if (!inst->started) {
                inst->started = true;
                inst->stopped = se.stopped;
                if (!se.stopped) events.insert(events.begin(), vfx::EffectEvent{"OnPlay"});
            } else if (se.stopped != inst->stopped) {
                inst->stopped = se.stopped;
                events.push_back(vfx::EffectEvent{se.stopped ? "OnStop" : "OnPlay"});
            }
            std::vector<std::array<float, 4>> values;
            vfx::effectPropertyValues(fx, se.overrides, values);
            const float moved = inst->hasPosition ? std::sqrt(distanceSq(se.position, inst->position)) : 0.0f;
            const float distance = std::sqrt(distanceSq(at + toRender, view.cameraPosition));
            inst->position = se.position;
            inst->hasPosition = true;
            for (size_t si = 0; si < inst->systems.size(); ++si) {
                System& sys = inst->systems[si];
                const vfx::EffectSystem& s = fx.systems[si];
                sys.batches.clear();
                uint32_t batchIndex = 0;
                auto addBatch = [&](uint32_t count, const vfx::EffectEvent* e) {
                    if (count == 0) return;
                    Batch b;
                    b.count = std::min(count, s.capacity);
                    b.seed = hash(inst->frameSeed ^ hash(static_cast<uint32_t>(si) * 7919u + batchIndex++));
                    b.firstIndex = sys.spawnIndex;
                    sys.spawnIndex += b.count;
                    if (e) {
                        b.event = true;
                        const Vec3 where = e->position - WorldPosition(inst->anchor);
                        b.eventPos[0] = where.x;
                        b.eventPos[1] = where.y;
                        b.eventPos[2] = where.z;
                        b.eventPos[3] = e->hasPosition ? 1.0f : 0.0f;
                        b.eventData[0] = e->velocity.x;
                        b.eventData[1] = e->velocity.y;
                        b.eventData[2] = e->velocity.z;
                        uint32_t packed = 0;
                        for (int c = 0; c < 4; ++c)
                            packed |= static_cast<uint32_t>(std::lround(std::clamp(e->color[static_cast<size_t>(c)], 0.0f, 1.0f) * 255.0f)) << (c * 8);
                        std::memcpy(&b.eventData[3], &packed, 4);
                    }
                    sys.batches.push_back(b);
                };
                for (const vfx::EffectEvent& e : events) {
                    for (size_t k = 0; k < s.spawners.size(); ++k) {
                        if (hasEvent(s.spawners[k].startEvents, e.name)) sys.spawners[k].start();
                        else if (hasEvent(s.spawners[k].stopEvents, e.name)) sys.spawners[k].stop();
                    }
                    for (const vfx::DirectEvent& d : s.directEvents)
                        if (d.name == e.name) addBatch(e.count ? e.count : d.count, &e);
                }
                uint32_t count = 0;
                for (size_t k = 0; k < s.spawners.size(); ++k)
                    count += sys.spawners[k].step(s.spawners[k], dt, values, moved, inst->frameSeed ^ static_cast<uint32_t>(k));
                // fewer particles far away (LOD Distance), on lower quality levels and over the budget;
                // the fraction carries over, so slow rates keep spawning
                float scale = quality.vfxSpawnScale * (distance > kBudgetNear ? budgetScale_ : 1.0f);
                if (s.lodDistance > 0.0f) {
                    const float full = s.lodDistance * quality.vfxDistanceScale;
                    const float fade = std::clamp((distance - full) / full, 0.0f, 1.0f);  // all until LOD Distance, none at twice it
                    scale *= 1.0f - fade * fade * (3.0f - 2.0f * fade);
                }
                if (scale < 0.999f) {
                    sys.spawnCarry += static_cast<float>(count) * scale;
                    count = static_cast<uint32_t>(sys.spawnCarry);
                    sys.spawnCarry -= static_cast<float>(count);
                }
                addBatch(count, nullptr);
            }
            inst->time += dt;
            simulated_.push_back(inst);
            renderer_->useMaterial(inst->propertyMaterial);
            for (const vfx::EffectSystem& s : fx.systems)
                if (s.lights) lightsFrame_ = frame;
        } else if (!se.events.empty()) {
            inst->pending.insert(inst->pending.end(), se.events.begin(), se.events.end());  // the next simulation gets them
        }

        // --- what this view draws: culled by the systems' bounds
        Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        for (const vfx::EffectSystem& s : fx.systems)
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 l{s.boundsCenter.x + s.boundsSize.x * ((corner & 1) ? 0.5f : -0.5f), s.boundsCenter.y + s.boundsSize.y * ((corner & 2) ? 0.5f : -0.5f),
                             s.boundsCenter.z + s.boundsSize.z * ((corner & 4) ? 0.5f : -0.5f)};
                const Vec3 w{t[0] * l.x + t[1] * l.y + t[2] * l.z + t[3], t[4] * l.x + t[5] * l.y + t[6] * l.z + t[7], t[8] * l.x + t[9] * l.y + t[10] * l.z + t[11]};
                lo = {std::min(lo.x, w.x), std::min(lo.y, w.y), std::min(lo.z, w.z)};
                hi = {std::max(hi.x, w.x), std::max(hi.y, w.y), std::max(hi.z, w.z)};
            }
        int outside[6] = {};
        for (int corner = 0; corner < 8; ++corner) {
            const Vec3 p = Vec3{(corner & 1) ? hi.x : lo.x, (corner & 2) ? hi.y : lo.y, (corner & 4) ? hi.z : lo.z} + toRender;
            float c[4];
            for (int r = 0; r < 4; ++r) c[r] = viewProj.m[0][r] * p.x + viewProj.m[1][r] * p.y + viewProj.m[2][r] * p.z + viewProj.m[3][r];
            outside[0] += c[0] < -c[3];
            outside[1] += c[0] > c[3];
            outside[2] += c[1] < -c[3];
            outside[3] += c[1] > c[3];
            outside[4] += c[2] < 0.0f;
            outside[5] += c[2] > c[3];
        }
        inst->visible = std::none_of(std::begin(outside), std::end(outside), [](int n) { return n == 8; });
        if (!inst->visible) continue;
        const uint32_t vi = static_cast<uint32_t>(visible_.size());
        visible_.push_back(inst);
        ++stats_.instances;
        stats_.systems += static_cast<uint32_t>(fx.systems.size());
        for (size_t si = 0; si < fx.systems.size(); ++si) {
            const vfx::EffectSystem& s = fx.systems[si];
            const System& sys = inst->systems[si];
            bool sortedHere = false;
            for (size_t o = 0; o < s.outputs.size(); ++o) {
                const vfx::EffectOutput& out = s.outputs[o];
                if (out.kind == vfx::OutputKind::Light || !sys.materials[o]) continue;
                renderer_->useMaterial(sys.materials[o]);
                const CompiledShader& sh = out.shader;
                if (sh.state.transparent) {
                    TransparentDraw d;
                    const Vec3 lc = s.boundsCenter;
                    const Vec3 c{t[0] * lc.x + t[1] * lc.y + t[2] * lc.z + t[3], t[4] * lc.x + t[5] * lc.y + t[6] * lc.z + t[7],
                                 t[8] * lc.x + t[9] * lc.y + t[10] * lc.z + t[11]};
                    d.distance2 = distanceSq(c + toRender, view.cameraPosition);
                    d.queue = sh.state.queue;
                    d.instance = vi;
                    d.system = static_cast<uint32_t>(si);
                    d.output = static_cast<uint32_t>(o);
                    transparent_.push_back(d);
                } else {
                    opaque_.push_back({vi, static_cast<uint32_t>(si), static_cast<uint32_t>(o)});
                }
                if (out.sort && sys.sortCount) sortedHere = true;
                depthCopy_ = depthCopy_ || out.sceneDepth;
                colorCopy_ = colorCopy_ || out.sceneColor;
            }
            if (sortedHere) sorted_.push_back({inst, static_cast<uint32_t>(si)});
            if (s.depthCollision) depthCopy_ = true;
        }
    }
    // depth collisions read the next frame's copy: keep copying while a simulated system needs it
    for (Instance* inst : simulated_)
        for (const vfx::EffectSystem& s : inst->effect->data->systems) depthCopy_ = depthCopy_ || s.depthCollision;
    // transparent outputs: far to near (sorted with the transparent meshes by the renderer)
    std::stable_sort(transparent_.begin(), transparent_.end(), [](const TransparentDraw& a, const TransparentDraw& b) {
        if (a.queue != b.queue) return a.queue < b.queue;
        return a.distance2 > b.distance2;
    });
    binLights_ = lightsFrame_ == frame;  // particle lights of this frame (a frame without simulation has none)

    // effects no view showed for a while (or briefly, when nothing of them is left): parked for
    // reuse by the next instance of the same effect, or destroyed
    for (auto it = instances_.begin(); it != instances_.end();) {
        Instance& i = **it;
        const uint64_t unseen = frame - i.lastSeen;
        bool empty = true;
        for (const System& sys : i.systems) empty = empty && sys.alive == 0;
        if (unseen > kForgetFrames || (unseen > kEmptyFrames && empty)) {
            size_t sameEffect = 0;
            for (const auto& p : parked_) sameEffect += p->asset == i.asset;
            if (i.effect && i.effectVersion == i.effect->version && sameEffect < kParkedPerEffect && parked_.size() < kParkedMax) {
                parked_.push_back(std::move(*it));
            } else {
                destroyInstance(i);
            }
            it = instances_.erase(it);
        } else {
            ++it;
        }
    }
    stats_.parked = static_cast<uint32_t>(parked_.size());
}

// ================================================================================== recording

void Vfx::bindCommon(rhi::CommandList& cmd, rhi::BindPoint point, MaterialHandle material, rhi::ResourceSet inputs, rhi::ResourceSet systemSet,
                     rhi::ResourceSet frameSet, size_t frameOffset) {
    SceneRenderer& r = *renderer_;
    const size_t materialOffset = r.materialBlockOffset(material);
    if (!frameSet) {  // the camera's
        frameSet = *frameSet_;
        frameOffset = *frameOffset_;
    }
    const uint32_t offsets[2] = {static_cast<uint32_t>(frameOffset), static_cast<uint32_t>(materialOffset)};
    cmd.bindSets(point, layout_, 0, std::span<const rhi::ResourceSet>(&frameSet, 1), std::span<const uint32_t>(offsets, 2));
    if (const rhi::ResourceSet textures = material ? r.materialTextureSet(material) : rhi::ResourceSet{})
        cmd.bindSets(point, layout_, 1, std::span<const rhi::ResourceSet>(&textures, 1));
    if (inputs) cmd.bindSets(point, layout_, 2, std::span<const rhi::ResourceSet>(&inputs, 1));
    if (systemSet) cmd.bindSets(point, layout_, 3, std::span<const rhi::ResourceSet>(&systemSet, 1));
}

void Vfx::push(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t list, Vec3 moved) {
    Push p{};
    std::memcpy(p.t, inst.transform, sizeof(p.t));
    p.counts[1] = inst.effect->data->systems[system].capacity;
    p.counts[2] = list;
    p.counts[3] = system;
    p.time[0] = inst.simDt;
    p.time[1] = inst.time;
    p.time[2] = static_cast<float>(inst.frames % 16777216);
    p.seeds[0] = inst.seed;
    p.eventPos[0] = moved.x;
    p.eventPos[1] = moved.y;
    p.eventPos[2] = moved.z;
    cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
}

void Vfx::dispatchBuiltin(rhi::CommandList& cmd, rhi::Pipeline pipeline, const Instance& inst, uint32_t system, uint32_t groups) {
    cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
    push(cmd, inst, system, inst.systems[system].simRead);
    cmd.dispatch(std::max(groups, 1u), 1, 1);
}

rhi::ResourceSet Vfx::inputSet(uint32_t frameIndex, rhi::TextureView color, rhi::TextureView depth) {
    rhi::ResourceSet set = renderer_->allocateInputSet(frameIndex);
    if (!set) return {};
    const rhi::ResourceWrite writes[2] = {
        rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, color ? color : dummyColor_.image.view, rhi::Layout::ShaderReadOnly,
                          renderer_->samplerFor(SamplerFilter::Linear, SamplerWrap::Clamp)),
        rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, depth ? depth : dummyDepth_.image.view, rhi::Layout::ShaderReadOnly,
                          renderer_->samplerFor(SamplerFilter::Point, SamplerWrap::Clamp)),
    };
    ctx_->updateSet(set, writes);
    return set;
}

uint64_t Vfx::deviceAddress(rhi::Buffer buffer) const {
    if (!buffer) return 0;
    return ctx_->bufferAddress(buffer);
}

// The mesh a system's Position: Mesh blocks sample this frame: a model asset (in the effect's
// space), or the model of the entity playing the effect (its biggest drawn part; skinned ones as
// this frame's skinning posed them). No mesh: 0 triangles (particles start at the effect).
Vfx::MeshInfo Vfx::meshInfo(const Instance& inst, const vfx::EffectSystem& s, rhi::Buffer* vertexBuffer, rhi::Buffer* indexBuffer) const {
    static_assert(sizeof(MeshInfo) == 80);
    SceneRenderer& r = *renderer_;
    MeshInfo m;
    // Full: device addresses (+ byte offsets); Compat: the buffers are bound, offsets in floats / indices
    auto setMesh = [&](rhi::Buffer vb, uint64_t vertexOffset, rhi::Buffer ib, uint64_t indexOffset) {
        *vertexBuffer = vb;
        *indexBuffer = ib;
        if (compat_) {
            m.vertices[0] = static_cast<uint32_t>(vertexOffset / 4);
            m.indices[0] = static_cast<uint32_t>(indexOffset / 4);
            return vb && ib;
        }
        const uint64_t vertices = vb ? deviceAddress(vb) + vertexOffset : 0, indices = ib ? deviceAddress(ib) + indexOffset : 0;
        m.vertices[0] = static_cast<uint32_t>(vertices);
        m.vertices[1] = static_cast<uint32_t>(vertices >> 32);
        m.indices[0] = static_cast<uint32_t>(indices);
        m.indices[1] = static_cast<uint32_t>(indices >> 32);
        return vertices != 0;
    };
    SceneRenderer::MeshBuffers mesh;
    if (!s.sampleEntity) {
        if (!r.meshBuffers(r.meshFor(s.sampleMesh), mesh) || !mesh.indexCount) return m;
        std::memcpy(m.rows, inst.transform, sizeof(m.rows));
        m.triangles = mesh.indexCount / 3;
        if (!setMesh(mesh.vertices, mesh.vertexOffset(), mesh.indices, mesh.indexOffset())) m.triangles = 0;
        return m;
    }
    if (!inst.entity) return m;
    const std::span<const DrawItem> items = r.frameItems();  // this render()'s, in draw order
    size_t best = SIZE_MAX;
    for (size_t i = 0; i < items.size(); ++i) {
        const DrawItem& item = items[i];
        SceneRenderer::MeshBuffers part;
        if (item.entity != inst.entity || !r.meshBuffers(item.mesh, part) || !part.indexCount) continue;
        if (best == SIZE_MAX || part.vertexCount > mesh.vertexCount) {
            best = i;
            mesh = part;
        }
    }
    if (best == SIZE_MAX) return m;
    const DrawItem& item = items[best];
    const SceneInstance& o = item.instance;
    const Vec3 ax = rotate({o.scale[0], 0, 0}, o.yaw, o.pitch, o.roll);
    const Vec3 ay = rotate({0, o.scale[1], 0}, o.yaw, o.pitch, o.roll);
    const Vec3 az = rotate({0, 0, o.scale[2]}, o.yaw, o.pitch, o.roll);
    // (the items are in render space, the effect's positions count from its anchor)
    const Vec3 at = Vec3{o.position[0], o.position[1], o.position[2]} + (view_->renderOrigin - inst.anchor);
    const float rows[12] = {ax.x, ay.x, az.x, at.x, ax.y, ay.y, az.y, at.y, ax.z, ay.z, az.z, at.z};
    std::memcpy(m.rows, rows, sizeof(rows));
    rhi::Buffer vertices = mesh.vertices;
    uint64_t vertexOffset = mesh.vertexOffset();
    r.skinnedVertices(best, frameIndex_, vertices, vertexOffset);  // a skinned model: as this frame's skinning posed it
    const uint32_t first = item.indexCount ? item.firstIndex : 0;
    const uint32_t count = item.indexCount ? item.indexCount : mesh.indexCount;
    m.triangles = setMesh(vertices, vertexOffset, mesh.indices, mesh.indexOffset() + uint64_t{first} * 4) ? count / 3 : 0;
    return m;
}

SceneRenderer::MeshBuffers Vfx::outputMesh(uint64_t asset) {
    SceneRenderer::MeshBuffers mesh;
    if (!renderer_->meshBuffers(renderer_->meshFor(asset), mesh)) renderer_->meshBuffers(0, mesh);
    return mesh;
}

void Vfx::recordSimulation(RenderGraph& graph) {
    if (simulated_.empty()) return;
    // the depth history this target had at the start of the frame (collisions)
    rhi::TextureView history = {};
    if (auto it = depthHistory_.find(target_); it != depthHistory_.end() && it->second.valid) history = it->second.image.view;
    for (Instance* inst : simulated_)
        for (System& sys : inst->systems) {
            sys.simRead = sys.readList;
            sys.readList = 1 - sys.readList;  // what this frame's simulation writes is drawn
        }
    // readback of the living particles (statistics, finished one-shots)
    Readback& rb = readbacks_[frameIndex_];
    std::vector<std::pair<Instance*, uint64_t>> copies;
    uint64_t at = rb.entries.empty() ? 16 : 0;  // word 0: the light count
    for (const Readback::Entry& e : rb.entries) at = std::max(at, e.offset + e.systems * 4);
    if (rb.entries.empty() && binLights_) rb.hasLights = true;
    for (Instance* inst : simulated_) {
        const uint32_t n = static_cast<uint32_t>(inst->systems.size());
        if (at + n * 4 > kReadbackBytes) break;
        bool spawning = false;
        for (const System& sys : inst->systems) {
            spawning = spawning || !sys.batches.empty();
            for (const vfx::Spawner& sp : sys.spawners) spawning = spawning || sp.active();
        }
        rb.entries.push_back({inst->id, at, n, !spawning && inst->time > 0.25f});
        copies.push_back({inst, at});
        at += n * 4;
    }
    const bool firstOfFrame = rb.hasLights;
    // trails: a new point every trailInterval seconds, in the next slot of the ring
    struct TrailStep {
        Instance* inst;
        uint32_t system, slot, sample;
    };
    std::vector<TrailStep> trails;
    for (Instance* inst : simulated_)
        for (size_t si = 0; si < inst->systems.size(); ++si) {
            const vfx::EffectSystem& s = inst->effect->data->systems[si];
            if (s.trailPoints < 2) continue;
            System& sys = inst->systems[si];
            if (sys.reset) sys.trailSlot = 0, sys.trailClock = 0.0f;
            sys.trailClock += inst->simDt;
            const bool sample = inst->simDt > 0.0f && (s.trailInterval <= 0.0f || sys.trailClock >= s.trailInterval);
            if (sample) {
                sys.trailClock = s.trailInterval > 0.0f ? std::fmod(sys.trailClock, s.trailInterval) : 0.0f;
                sys.trailSlot = (sys.trailSlot + 1) % s.trailPoints;
            }
            trails.push_back({inst, static_cast<uint32_t>(si), sys.trailSlot, sample ? 1u : 0u});
        }
    // Position: Mesh: where this frame's vertices are (a skinned model: as posed by this frame's skinning)
    struct MeshStep {
        Instance* inst;
        uint32_t system;
        MeshInfo info;
    };
    std::vector<MeshStep> meshes;
    for (Instance* inst : simulated_)
        for (size_t si = 0; si < inst->systems.size(); ++si) {
            const vfx::EffectSystem& s = inst->effect->data->systems[si];
            if (!s.sampleMesh && !s.sampleEntity) continue;
            rhi::Buffer vertices = {}, indices = {};
            meshes.push_back({inst, static_cast<uint32_t>(si), meshInfo(*inst, s, &vertices, &indices)});
            // Compat: this frame's copy of the system's set binds the mesh (the GPU is done with that copy)
            if (System& sys = inst->systems[si]; sys.meshSets[frameIndex_]) writeSystemSet(*inst, si, sys.meshSets[frameIndex_], vertices, indices);
        }
    std::vector<Instance*> list = simulated_;
    const uint32_t frameIndex = frameIndex_;
    RGGroup group(graph, "VFX");
    graph.addPass("VFX Simulation", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        return [this, list, copies, history, frameIndex, firstOfFrame, trails, meshes](RGContext& c) {
            ME_PROFILE_SCOPE("Render: vfx simulation");
            rhi::CommandList& cmd = c.cmd;
            const rhi::Stages all = rhi::stage::AllCommands;
            auto ready = [&](Instance* inst) { return static_cast<bool>(renderer_->materialTextureSet(inst->propertyMaterial)); };
            memoryBarrier(cmd, all, rhi::access::MemoryRead | rhi::access::MemoryWrite, rhi::stage::AllTransfer | kCompute,
                          rhi::access::TransferWrite | kRW);
            cmd.fillBuffer(globals_.buffer, 0, 4, 0);  // no particle light yet this frame
            lightsOrigin_ = view_->renderOrigin;
            // new systems: the outputs' draw arguments (vertices / indices per particle)
            for (Instance* inst : list) {
                const vfx::CompiledEffect& fx = *inst->effect->data;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    if (!inst->systems[si].reset) continue;
                    uint32_t args[vfx::kMaxOutputs * 5] = {};
                    for (size_t o = 0; o < fx.systems[si].outputs.size(); ++o) {
                        const vfx::EffectOutput& out = fx.systems[si].outputs[o];
                        if (out.kind == vfx::OutputKind::Mesh) {
                            args[o * 5] = outputMesh(out.mesh).indexCount;
                        } else if (out.kind == vfx::OutputKind::Strip) {
                            const uint32_t points = fx.systems[si].trailPoints;
                            args[o * 5] = points > 1 ? (points - 1) * 6 : 0;  // a segment between two points: 2 triangles
                        } else {
                            args[o * 5] = 6;
                        }
                    }
                    cmd.updateBuffer(inst->buffer.buffer, (si * kCounters + kDrawArgs) * 4, static_cast<uint32_t>(sizeof(args)), args);
                }
            }
            for (const MeshStep& m : meshes)
                cmd.updateBuffer(m.inst->buffer.buffer, m.inst->systems[m.system].meshInfo, static_cast<uint32_t>(sizeof(MeshInfo)), &m.info);
            for (const TrailStep& t : trails) {
                const uint32_t values[2] = {t.slot, t.sample};
                cmd.updateBuffer(t.inst->buffer.buffer, (uint64_t{t.system} * kCounters + kTrailSlot) * 4, static_cast<uint32_t>(sizeof(values)), values);
            }
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si)
                    if (inst->systems[si].reset || lengthSq(inst->gpuAnchor - inst->anchor) != 0.0f)
                        cmd.updateBuffer(inst->buffer.buffer, (si * kCounters + kAnchor) * 4, sizeof(Vec3), &inst->anchor);
            }
            memoryBarrier(cmd, rhi::stage::AllTransfer, rhi::access::TransferWrite, kCompute, kRW);
            // every instance binds its own material (the property block); set 2 is shared
            const rhi::ResourceSet inputs = inputSet(frameIndex, {}, history);
            auto bind = [&](Instance* inst, size_t si) {
                bindCommon(cmd, rhi::BindPoint::Compute, inst->propertyMaterial, inputs, simulationSet(inst->systems[si], frameIndex));
                if (cmd.capturing()) {  // Frame Debugger: the entity, the effect and its system
                    char text[32];
                    const int n = std::snprintf(text, sizeof text, "system %zu", si);
                    const uint32_t entity = inst->entity;
                    cmd.objectTag(0, inst->effect->asset, std::span<const uint32_t>(&entity, entity ? 1 : 0), std::string_view(text, static_cast<size_t>(n)));
                }
            };
            // reset
            cmd.beginLabel("Reset");
            bool any = false;
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    if (!inst->systems[si].reset) continue;
                    bind(inst, si);
                    dispatchBuiltin(cmd, reset_, *inst, static_cast<uint32_t>(si), (inst->effect->data->systems[si].capacity + 63) / 64);
                    inst->systems[si].reset = false;
                    any = true;
                }
            }
            if (any) computeToCompute(cmd);
            cmd.endLabel();
            // begin
            cmd.beginLabel("Begin");
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    bind(inst, si);
                    dispatchBuiltin(cmd, begin_, *inst, static_cast<uint32_t>(si), 1);
                }
            }
            computeToCompute(cmd);
            cmd.endLabel();
            // update: last frame's living particles (moved to the effect's new anchor when it got one)
            cmd.beginLabel("Update");
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    bind(inst, si);
                    cmd.bindPipeline(rhi::BindPoint::Compute, inst->effect->update[si]);
                    push(cmd, *inst, static_cast<uint32_t>(si), inst->systems[si].simRead, inst->gpuAnchor - inst->anchor);
                    cmd.dispatchIndirect(inst->buffer.buffer, (si * kCounters + kUpdateArgs) * 4);
                }
                inst->gpuAnchor = inst->anchor;
            }
            computeToCompute(cmd);
            cmd.endLabel();
            // GPU events received: how many to spawn
            cmd.beginLabel("GPU events");
            any = false;
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    if (inst->effect->data->systems[si].eventParent < 0) continue;
                    bind(inst, si);
                    dispatchBuiltin(cmd, eventArgs_, *inst, static_cast<uint32_t>(si), 1);
                    any = true;
                }
            }
            if (any) computeToCompute(cmd);
            cmd.endLabel();
            // initialize: the CPU's spawn batches, then the GPU events
            cmd.beginLabel("Initialize");
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    const System& sys = inst->systems[si];
                    const bool events = inst->effect->data->systems[si].eventParent >= 0;
                    if (sys.batches.empty() && !events) continue;
                    bind(inst, si);
                    cmd.bindPipeline(rhi::BindPoint::Compute, inst->effect->init[si]);
                    for (const Batch& batch : sys.batches) {
                        Push p{};
                        std::memcpy(p.t, inst->transform, sizeof(p.t));
                        p.counts[0] = batch.count;
                        p.counts[1] = inst->effect->data->systems[si].capacity;
                        p.counts[2] = sys.simRead;
                        p.counts[3] = static_cast<uint32_t>(si);
                        p.time[0] = inst->simDt;
                        p.time[1] = inst->time;
                        p.time[2] = static_cast<float>(inst->frames % 16777216);
                        p.time[3] = static_cast<float>(batch.firstIndex);
                        p.seeds[0] = inst->seed;
                        p.seeds[1] = batch.seed;
                        p.seeds[2] = batch.event ? 2u : 0u;
                        std::memcpy(p.eventPos, batch.eventPos, sizeof(p.eventPos));
                        std::memcpy(p.eventData, batch.eventData, sizeof(p.eventData));
                        cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
                        cmd.dispatch((batch.count + 63) / 64, 1, 1);
                    }
                    if (events) {
                        Push p{};
                        std::memcpy(p.t, inst->transform, sizeof(p.t));
                        p.counts[1] = inst->effect->data->systems[si].capacity;
                        p.counts[2] = sys.simRead;
                        p.counts[3] = static_cast<uint32_t>(si);
                        p.time[0] = inst->simDt;
                        p.time[1] = inst->time;
                        p.seeds[0] = inst->seed;
                        p.seeds[1] = inst->frameSeed ^ 0xE7E47u;
                        p.seeds[2] = 1u;
                        cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
                        cmd.dispatchIndirect(inst->buffer.buffer, (si * kCounters + kEventArgs) * 4);
                    }
                }
            }
            computeToCompute(cmd);
            cmd.endLabel();
            // finalize: instance counts of the indirect draws
            cmd.beginLabel("Finalize");
            for (Instance* inst : list) {
                if (!ready(inst)) continue;
                for (size_t si = 0; si < inst->systems.size(); ++si) {
                    bind(inst, si);
                    dispatchBuiltin(cmd, finalize_, *inst, static_cast<uint32_t>(si), 1);
                }
            }
            memoryBarrier(cmd, kCompute, rhi::access::ShaderStorageWrite,
                          kCompute | rhi::stage::VertexShader | rhi::stage::FragmentShader |
                              rhi::stage::DrawIndirect | rhi::stage::AllTransfer,
                          kRW | rhi::access::IndirectCommandRead | rhi::access::TransferRead);
            cmd.endLabel();
            // living particles -> the readback (read when this frame slot comes around again)
            rhi::ScopedLabel readbackLabel(cmd, "Readback");
            const rhi::Buffer readback = readbacks_[frameIndex].buffer.buffer;
            if (firstOfFrame) {
                rhi::BufferCopy lights{0, 0, 4};
                cmd.copyBuffer(globals_.buffer, readback, std::span<const rhi::BufferCopy>(&lights, 1));
            }
            for (const auto& [inst, offset] : copies) {
                std::vector<rhi::BufferCopy> regions;
                for (size_t si = 0; si < inst->systems.size(); ++si)
                    regions.push_back({(si * kCounters + kSortedCounter) * 4, offset + si * 4, 4});
                cmd.copyBuffer(inst->buffer.buffer, readback, std::span<const rhi::BufferCopy>(regions.data(), static_cast<uint32_t>(regions.size())));
            }
        };
    });
}

void Vfx::recordViewCompute(RenderGraph& graph) {
    if (!binLights_ && sorted_.empty()) return;
    RGGroup group(graph, "VFX");
    graph.addPass("VFX Lights & Sort", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        return [this](RGContext& c) { viewCompute(c.cmd); };
    });
}

void Vfx::viewCompute(rhi::CommandList& cmd) {
    ME_PROFILE_SCOPE("Render: vfx lights & sort");
    // the previous view's draws may still read the bins and sort keys
    memoryBarrier(cmd, rhi::stage::AllCommands, rhi::access::MemoryRead | rhi::access::MemoryWrite,
                  rhi::stage::AllTransfer | kCompute, rhi::access::TransferWrite | kRW);
    const rhi::ResourceSet frameSet = *frameSet_;  // the camera's
    const uint32_t frameOffsets[2] = {static_cast<uint32_t>(*frameOffset_), 0};
    if (binLights_) {
        rhi::ScopedLabel label(cmd, "Particle lights");
        cmd.fillBuffer(bins_.buffer, 0, UINT64_MAX, 0);
        memoryBarrier(cmd, rhi::stage::AllTransfer, rhi::access::TransferWrite, kCompute, kRW);
        cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&frameSet, 1), std::span<const uint32_t>(frameOffsets, 2));
        cmd.bindSets(rhi::BindPoint::Compute, layout_, 3, std::span<const rhi::ResourceSet>(&globalSet_, 1));
        cmd.bindPipeline(rhi::BindPoint::Compute, lightBin_);
        Push p{};
        const Vec3 moved = lightsOrigin_ - view_->renderOrigin;
        p.eventPos[0] = moved.x;
        p.eventPos[1] = moved.y;
        p.eventPos[2] = moved.z;
        lightsOrigin_ = view_->renderOrigin;
        cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
        cmd.dispatch(lightCapacity_ / 64, 1, 1);
    }
    if (!sorted_.empty()) {
        cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&frameSet, 1), std::span<const uint32_t>(frameOffsets, 2));
        for (const auto& [inst, si] : sorted_) {
            const System& sys = inst->systems[si];
            const vfx::EffectSystem& s = inst->effect->data->systems[si];
            rhi::ScopedLabel label(cmd, "Sort system", static_cast<uint32_t>(si), 0u);
            if (cmd.capturing()) {
                const uint32_t entity = inst->entity;
                cmd.objectTag(0, inst->effect->asset, std::span<const uint32_t>(&entity, entity ? 1 : 0));
            }
            cmd.bindSets(rhi::BindPoint::Compute, layout_, 3, std::span<const rhi::ResourceSet>(&sys.set, 1));
            Push p{};
            std::memcpy(p.t, inst->transform, sizeof(p.t));
            p.counts[0] = sys.sortCount;
            p.counts[2] = sys.readList;
            p.counts[3] = si;
            p.seeds[1] = s.stride;
            p.seeds[2] = s.worldSpace ? 1u : 0u;
            cmd.bindPipeline(rhi::BindPoint::Compute, sortKeys_);
            cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
            cmd.dispatch((sys.sortCount + 63) / 64, 1, 1);
            cmd.bindPipeline(rhi::BindPoint::Compute, bitonic_);
            for (uint32_t k = 2; k <= sys.sortCount; k <<= 1)
                for (uint32_t j = k >> 1; j > 0; j >>= 1) {
                    memoryBarrier(cmd, kCompute, rhi::access::ShaderStorageWrite, kCompute, kRW);
                    p.seeds[1] = j;
                    p.seeds[3] = k;
                    cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
                    cmd.dispatch((sys.sortCount + 63) / 64, 1, 1);
                }
        }
    }
    memoryBarrier(cmd, kCompute, rhi::access::ShaderStorageWrite,
                  rhi::stage::VertexShader | rhi::stage::FragmentShader | kCompute | rhi::stage::DrawIndirect,
                  rhi::access::ShaderStorageRead | rhi::access::IndirectCommandRead);
}

RGTexture Vfx::recordDepthCopy(RenderGraph& graph, RGTexture depth) {
    if (!depthCopy_ || !depth) return {};
    const RGTextureDesc desc = graph.desc(depth);
    if (desc.samples > 1) return {};
    Image& h = depthHistory_[target_];
    if (h.width != desc.width || h.height != desc.height || !h.image.image) {
        renderer_->destroyImageLater(h.image);
        h = Image{};
        if (!renderer_->createImage(h.image, "VFX: depth copy", desc.format, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst, rhi::aspect::Depth,
                                    desc.width, desc.height)) {
            depthHistory_.erase(target_);
            return {};
        }
        h.width = desc.width;
        h.height = desc.height;
    }
    RGImportedTexture imp;
    imp.image = h.image.image;
    imp.view = h.image.view;
    imp.layout = h.valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    imp.stages = rhi::stage::FragmentShader | kCompute;
    imp.finalLayout = rhi::Layout::ShaderReadOnly;
    imp.finalStages = rhi::stage::FragmentShader | kCompute;
    imp.finalAccess = rhi::access::ShaderSampledRead;
    const RGTexture copy = graph.importTexture("VFX Depth", desc, imp);
    graph.addPass("VFX Depth", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(depth, RGUsage::TransferSrc);
        b.write(copy, RGUsage::TransferDst);
        return [=](RGContext& c) {
            rhi::TextureCopy region;
            region.src.aspect = region.dst.aspect = rhi::aspect::Depth;
            region.src.width = region.dst.width = desc.width;
            region.src.height = region.dst.height = desc.height;
            c.cmd.copyTexture(c.image(depth), rhi::Layout::TransferSrc, c.image(copy), rhi::Layout::TransferDst,
                              std::span<const rhi::TextureCopy>(&region, 1));
        };
    });
    h.valid = true;
    return copy;
}

RGTexture Vfx::recordColorCopy(RenderGraph& graph, RGTexture color) {
    if (!colorCopy_ || !color) return {};
    const RGTextureDesc desc = graph.desc(color);
    if (desc.samples > 1) return {};
    const RGTexture copy = graph.createTexture("VFX Scene Color", desc);
    graph.addPass("VFX Scene Color", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(color, RGUsage::TransferSrc);
        b.write(copy, RGUsage::TransferDst);
        return [=](RGContext& c) {
            rhi::TextureCopy region;
            region.src.aspect = region.dst.aspect = rhi::aspect::Color;
            region.src.width = region.dst.width = desc.width;
            region.src.height = region.dst.height = desc.height;
            c.cmd.copyTexture(c.image(color), rhi::Layout::TransferSrc, c.image(copy), rhi::Layout::TransferDst,
                              std::span<const rhi::TextureCopy>(&region, 1));
        };
    });
    return copy;
}

// ================================================================================== drawing

void Vfx::drawOutput(RGContext& c, Instance& inst, uint32_t system, uint32_t output, rhi::ResourceSet inputs, RenderStats* stats) {
    SceneRenderer& r = *renderer_;
    const System& sys = inst.systems[system];
    const MaterialHandle material = sys.materials[output];
    if (!material || !r.materialTextureSet(material)) return;
    if (stats) ++stats->drawCalls;
    const rhi::Format colorFormat = c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined;
    const rhi::Pipeline pipeline = r.pipelineFor(material, colorFormat, c.depthFormat, -1, -1, -1, c.samples);
    if (!pipeline) return;
    rhi::CommandList& cmd = c.cmd;
    cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
    bindCommon(cmd, rhi::BindPoint::Graphics, material, inputs, sys.set);
    pushOutput(cmd, inst, system, output);
    drawOutputArgs(cmd, inst, system, output);
}

void Vfx::pushOutput(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t output) {
    const System& sys = inst.systems[system];
    Push p{};
    std::memcpy(p.t, inst.transform, sizeof(p.t));
    p.counts[1] = inst.effect->data->systems[system].capacity;
    p.counts[2] = sys.readList;
    p.counts[3] = system;
    p.time[1] = inst.time;
    p.seeds[0] = inst.seed;
    p.seeds[3] = output;
    cmd.pushConstants(layout_, rhi::shader_stage::Compute | rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(p), &p);
}

void Vfx::drawOutputArgs(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t output) {
    const vfx::EffectOutput& out = inst.effect->data->systems[system].outputs[output];
    const uint64_t args = (uint64_t{system} * kCounters + kDrawArgs + output * 5) * 4;
    if (out.kind == vfx::OutputKind::Mesh) {
        const SceneRenderer::MeshBuffers mesh = outputMesh(out.mesh);
        const uint64_t vertexOffset = mesh.vertexOffset();  // (the arguments count from the mesh's first vertex and index)
        cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&mesh.vertices, 1), std::span<const uint64_t>(&vertexOffset, 1));
        cmd.bindIndexBuffer(mesh.indices, mesh.indexOffset(), rhi::IndexType::Uint32);
        cmd.drawIndexedIndirect(inst.buffer.buffer, args, 1, 20);
    } else {
        cmd.drawIndirect(inst.buffer.buffer, args, 1, 16);
    }
}

void Vfx::drawOpaque(RGContext& c, RenderStats* stats) {
    if (opaque_.empty()) return;
    const rhi::ResourceSet inputs = inputSet(frameIndex_, {}, {});
    for (const auto& [vi, si, o] : opaque_) drawOutput(c, *visible_[vi], si, o, inputs, stats);
}

void Vfx::drawShadows(rhi::CommandList& cmd, rhi::ResourceSet frameSet, size_t frameOffset, RenderStats* stats) {
    if (opaque_.empty() || !frameSet) return;
    SceneRenderer& r = *renderer_;
    rhi::ResourceSet inputs = {};
    rhi::Pipeline bound = {};
    for (const auto& [vi, si, o] : opaque_) {
        Instance& inst = *visible_[vi];
        const System& sys = inst.systems[si];
        const vfx::EffectOutput& out = inst.effect->data->systems[si].outputs[o];
        if (!out.castShadows || out.kind != vfx::OutputKind::Mesh || sys.alive == 0) continue;
        const MaterialHandle material = sys.materials[o];
        if (!material || !r.materialTextureSet(material)) continue;
        const rhi::Pipeline pipeline = r.shadowPipelineForMaterial(material);
        if (!pipeline) continue;
        if (!inputs) inputs = inputSet(frameIndex_, {}, {});
        if (pipeline != bound) {
            cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
            bound = pipeline;
        }
        bindCommon(cmd, rhi::BindPoint::Graphics, material, inputs, sys.set, frameSet, frameOffset);
        pushOutput(cmd, inst, si, o);
        drawOutputArgs(cmd, inst, si, o);
        if (stats) ++stats->shadowDrawCalls;
    }
}

void Vfx::drawTransparent(RGContext& c, const TransparentDraw& draw, RGTexture depthCopy, RGTexture colorCopy, RenderStats* stats) {
    if (draw.instance >= visible_.size()) return;
    if (!viewInputs_) viewInputs_ = inputSet(frameIndex_, colorCopy ? c.view(colorCopy) : rhi::TextureView{}, depthCopy ? c.view(depthCopy) : rhi::TextureView{});
    drawOutput(c, *visible_[draw.instance], draw.system, draw.output, viewInputs_, stats);
}

}  // namespace me::render
