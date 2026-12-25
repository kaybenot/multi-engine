#include "LiveLight.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "LiveLightRendering.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/render/GpuLight.h"
#include "me/render/ScreenEffects.h"

namespace me::render {
namespace {

// Must match LiveParams in shaders/livelight.slang.
struct LiveParams {
    float uvToView[4], low[4], full[4], trace[4], history[4], cache[4], shift[4], reflect[4], sun[4];
    uint32_t table[4], counts[4];
};
static_assert(sizeof(LiveParams) == 11 * 16);
constexpr uint64_t kPlaceBytes = 48;      // LivePlace
constexpr uint32_t kListStart = 4;        // LIVE_LIST
constexpr uint64_t kGuideBytes = 64 * 4;  // LIVE_BINS directions of 8 x 8 pixels
constexpr float kGuidedShare = 0.5f;      // of the rays
constexpr uint32_t kSweepParts = 32;      // the whole table in so many frames
constexpr uint32_t kFramesKept = 180;     // a place nobody asks for
constexpr float kMostShift = 8192.0f;     // m from the cache's origin: farther away floats get coarse
constexpr uint32_t kPassesPerPool = 32;
constexpr uint32_t kLampsLookedAt = 16;
constexpr float kBrightestRay = 12.0f;    // pre-exposed: a white wall in the sun is about 1

struct LightData {  // what collect() stores for a view
    std::shared_ptr<LiveGround> ground;
};

template <class... T>
void set4(float (&out)[4], T... v) {
    const float values[] = {static_cast<float>(v)...};
    std::copy(std::begin(values), std::end(values), out);
}
std::vector<uint32_t> readShader(const std::string& path) {
    auto file = vfs::open(path);
    if (!file) return {};
    std::vector<uint32_t> words(static_cast<size_t>(file->size() + 3) / 4, 0u);
    file->read(0, words.data(), static_cast<size_t>(file->size()));
    return words;
}
// Everything compute shaders wrote is there for the next ones.
void computeBarrier(rhi::CommandList& cmd) {
    using namespace rhi;
    cmd.barrier(MemoryBarrier{stage::ComputeShader | stage::Clear | stage::Copy, access::ShaderWrite | access::TransferWrite, stage::ComputeShader | stage::DrawIndirect,
                              access::ShaderRead | access::ShaderWrite | access::IndirectCommandRead});
}

}  // namespace

struct LiveLight::View {
    LiveParams params{};
    const ExtensionFrame* frame = nullptr;
    rhi::ResourceSet frameSet = {};
    uint64_t frameOffset = 0;
    rhi::Buffer lamps = {};
    uint64_t lampsOffset = 0, lampsBytes = 0;
    RGTexture pyramid, normals, motion, history;
    bool built = false;     // the scene is there (set while the passes run)
    bool updates = false;   // this view brings the cache a frame forward
    bool clear = false;
};

std::string LiveLight::unavailable(const rhi::Caps& caps) {
    if (!caps.rayQuery) return "the graphics card or its driver does not trace rays (" + caps.rayQueryReason + ")";
    if (!caps.bufferDeviceAddress || !caps.shaderInt64) return "the graphics driver has no 64-bit addresses in shaders";
    if (caps.resourceTables == 0) return "the graphics driver has no resource tables";
    return {};
}

void LiveLight::destroy(Buffer& b) {
    if (b.buffer) device_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool LiveLight::init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) {
    renderer_ = &renderer;
    device_ = in.device;
    alignment_ = std::max<uint64_t>(in.bufferAlignment, 16);
    if (!unavailable(device_->caps()).empty() || !in.textureTableLayout) {
        logInfo("live light: not on this device, {}", in.textureTableLayout ? unavailable(device_->caps()) : "there is no table of textures");
        return true;  // (tracesLight() says no: maps show their bake, probes, SSGI)
    }
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    using rhi::ResourceType;
    std::vector<rhi::ResourceBinding> b;
    const auto bind = [&](uint32_t binding, ResourceType type) { b.push_back({binding, type, 1, rhi::shader_stage::Compute, {}}); };
    bind(0, ResourceType::UniformBuffer);
    bind(1, ResourceType::AccelerationStructure);
    for (uint32_t i = 2; i <= 7; ++i) bind(i, ResourceType::StorageBuffer);
    for (uint32_t i = 8; i <= 12; ++i) bind(i, ResourceType::SampledTexture);
    bind(13, ResourceType::Sampler);
    for (uint32_t i = 14; i <= 16; ++i) bind(i, ResourceType::StorageTexture);
    for (uint32_t i = 17; i <= 18; ++i) bind(i, ResourceType::StorageBuffer);
    setLayout_ = device_->createSetLayout(b, "Live light");
    const rhi::ResourceSetLayout sets[3] = {in.frameSetLayout, setLayout_, in.textureTableLayout};
    if (setLayout_) layout_ = device_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 3), {}, "Live light"});
    rhi::SamplerDesc clamp;
    clamp.addressU = clamp.addressV = clamp.addressW = rhi::AddressMode::ClampToEdge;
    sampler_ = device_->createSampler(clamp);
    if (!layout_ || !sampler_) return fail("live light: resource layouts");
    static constexpr const char* kEntries[PassCount] = {"csLiveSweep", "csLiveArguments", "csLiveUpdate", "csLiveTrace", "csLiveReflect", "csLiveSun"};
    for (int i = 0; i < PassCount; ++i) {
        const std::string name = std::string("livelight.") + kEntries[i];
        const std::vector<uint32_t> code = readShader(in.shaderDirectory + (in.shaderDirectory.empty() || in.shaderDirectory.back() == '/' ? "" : "/") + name +
                                                      rhi::shaderFileSuffix(device_->caps()));
        const rhi::ShaderModule module = code.empty() ? rhi::ShaderModule{} : device_->createShader({code, {}}, name.c_str());
        if (!module) return fail("live light: its shaders are missing (shaders/livelight.*.spv)");
        rhi::ComputePipelineDesc desc;
        desc.shader = module;
        desc.entry = kEntries[i];
        desc.layout = layout_;
        desc.name = kEntries[i];
        desc.mode = rhi::PipelineMode::Background;  // (most maps never turn it on)
        pipelines_[i] = device_->createComputePipeline(desc);
        device_->destroyShader(module);
        if (!pipelines_[i]) return fail("live light: a pipeline could not be created");
    }
    return scene_.init(renderer, *device_);
}

void LiveLight::shutdown() {
    if (!device_) return;
    view_.reset();
    scene_.shutdown();
    for (rhi::Pipeline& p : pipelines_) {
        if (p) device_->destroyPipeline(p);
        p = {};
    }
    for (Frame& f : frames_) {
        for (Buffer& b : f.blocks) destroy(b);
        for (const rhi::ResourceSetPool p : f.pools) device_->destroySetPool(p);
        f = Frame{};
    }
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_}) destroy(*b);
    for (Guide& guide : guides_)
        for (Buffer& b : guide.buffers) destroy(b);
    guides_.clear();
    if (sampler_) device_->destroySampler(sampler_);
    if (layout_) device_->destroyPipelineLayout(layout_);
    if (setLayout_) device_->destroySetLayout(setLayout_);
    sampler_ = {};
    layout_ = {};
    setLayout_ = {};
    device_ = nullptr;
}

// ================================================================================== memory

uint8_t* LiveLight::upload(uint64_t bytes, rhi::Buffer& buffer, uint64_t& offset) {
    Frame& f = frames_[frameIndex_];
    while (f.block < f.blocks.size() && f.used + bytes > f.blocks[f.block].size) {
        ++f.block;
        f.used = 0;
    }
    if (f.block == f.blocks.size()) {
        Buffer b;
        b.size = std::max<uint64_t>(bytes, 256 << 10);
        b.buffer = device_->createBuffer({b.size, rhi::buffer_usage::Uniform | rhi::buffer_usage::Storage, rhi::Memory::Upload, "Live light upload"});
        if (!b.buffer) return nullptr;
        b.mapped = static_cast<uint8_t*>(device_->mapped(b.buffer));
        f.blocks.push_back(b);
    }
    buffer = f.blocks[f.block].buffer;
    offset = f.used;
    f.used += (bytes + alignment_ - 1) / alignment_ * alignment_;
    return f.blocks[f.block].mapped + offset;
}

rhi::ResourceSet LiveLight::allocateSet() {
    Frame& f = frames_[frameIndex_];
    for (;; ++f.pool) {
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[] = {{rhi::ResourceType::UniformBuffer, kPassesPerPool},      {rhi::ResourceType::AccelerationStructure, kPassesPerPool},
                                           {rhi::ResourceType::StorageBuffer, kPassesPerPool * 8},  {rhi::ResourceType::SampledTexture, kPassesPerPool * 5},
                                           {rhi::ResourceType::Sampler, kPassesPerPool},            {rhi::ResourceType::StorageTexture, kPassesPerPool * 3}};
            const rhi::ResourceSetPool pool = device_->createSetPool(kPassesPerPool, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
        }
        if (const rhi::ResourceSet set = device_->allocateSet(f.pools[f.pool], setLayout_)) return set;
    }
}

bool LiveLight::prepareCache(uint32_t places, uint32_t updates) {
    places = std::bit_ceil(std::max(places, 1024u));
    const uint32_t list = std::min(updates * 2, places);
    if (keys_.buffer && placeCount_ == places && listSize_ == list) return true;
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_}) destroy(*b);
    const auto make = [&](Buffer& b, uint64_t bytes, rhi::BufferUsage usage, const char* name) {
        b.size = bytes;
        b.buffer = device_->createBuffer({bytes, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst | usage, rhi::Memory::GpuOnly, name});
        return static_cast<bool>(b.buffer);
    };
    placeCount_ = places;
    listSize_ = list;
    clear_ = true;
    if (make(keys_, uint64_t{places} * 4, 0, "Live light keys") && make(places_, uint64_t{places} * kPlaceBytes, 0, "Live light places") &&
        make(requests_, (kListStart + uint64_t{list} * 2) * 4, 0, "Live light requests") && make(arguments_, 16, rhi::buffer_usage::Indirect, "Live light arguments"))
        return true;
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_}) destroy(*b);
    logError("live light: no video memory for {} places", places);
    return false;
}

// ================================================================================== a view

ExtensionTracing LiveLight::tracesLight(const ExtensionFrame& frame) {
    view_.reset();
    ExtensionTracing t;
    if (getenv("LLDBG")) printf("DBG layout %d enabled %d q %p %u ready", !!layout_, frame.view->environment.liveLight.enabled, (void*)frame.quality, frame.quality ? frame.quality->liveLightQuality : 99), [&]{ for (auto p : pipelines_) printf(" %d", rhi::pipelineReady(p)); printf("\n"); }();
    const LiveLightSettings& s = frame.view->environment.liveLight;
    if (!layout_ || !s.enabled || !frame.quality || frame.quality->liveLightQuality == 0) return t;
    for (const rhi::Pipeline p : pipelines_)
        if (!rhi::pipelineReady(p)) return t;  // still compiling: the picture goes on as without it
    const uint32_t quality = std::min(frame.quality->liveLightQuality, 3u);
    if (!prepareCache(frame.quality->liveLightPlaces, frame.quality->liveLightUpdates)) return t;

    if (const auto* data = static_cast<const LightData*>(frame.data); data && data->ground) {
        data->ground->want(frame.view->renderOrigin + WorldPosition(frame.camera), std::min(std::max(s.range, 1.0f), std::max(frame.farPlane, 1.0f)));
        const uint64_t now = device_->frameNumber();
        std::erase_if(grounds_, [&](const auto& g) { return g.second + 60 < now; });
        const auto known = std::find_if(grounds_.begin(), grounds_.end(), [&](const auto& g) { return g.first == data->ground; });
        if (known == grounds_.end()) grounds_.push_back({data->ground, now});
        else known->second = now;
    }
    t.light = true;
    t.reflections = s.reflections != 0;
    t.sunShadows = s.sunShadows != 0;
    t.divisor = quality == 1 ? 4 : 2;
    t.filterPasses = 4;
    t.maxHistory = 32;
    t.intensity = std::max(s.intensity, 0.0f);
    t.minSmoothness = std::clamp(s.minSmoothness, 0.0f, 1.0f);
    return t;
}

// The passes before the first that traces: the scene of the view, and the cache's next frame (once a frame).
std::shared_ptr<LiveLight::View> LiveLight::prepareView(const ExtensionTraceInputs& in) {
    if (view_) return view_;
    const ExtensionFrame& f = *in.frame;
    const EnvironmentSettings& env = f.view->environment;
    const LiveLightSettings& s = env.liveLight;
    const QualityLevel& q = *f.quality;
    RenderGraph& g = *f.graph;
    frameIndex_ = f.frameIndex;
    Frame& frame = frames_[frameIndex_];
    if (frame.number != device_->frameNumber()) {
        frame.number = device_->frameNumber();
        frame.block = 0;
        frame.used = 0;
        for (const rhi::ResourceSetPool p : frame.pools) device_->resetSetPool(p);
        frame.pool = 0;
        nextGuide_ = 0;
    }
    auto v = std::make_shared<View>();
    v->frame = in.frame;
    v->pyramid = in.depthPyramid;
    v->normals = in.normals;
    v->motion = in.motion;
    v->history = in.colorHistory ? in.colorHistory : in.depthPyramid;  // (something has to be bound; not read without a history)
    v->updates = updated_ != device_->frameNumber();

    LiveScene::Settings scene;
    scene.range = std::max(s.range, 1.0f);
    scene.characters = q.liveLightCharacters;
    if (in.cut) scene.trianglesPerFrame *= 8;
    const auto* data = static_cast<const LightData*>(f.data);
    scene_.gather(f, scene, data ? data->ground.get() : nullptr);

    // the cache's space: world space from a fixed origin, so its places stay when the render origin moves
    Vec3 shift = f.origin - cacheOrigin_;
    if (!placed_ || lengthSq(shift + f.camera) > kMostShift * kMostShift) {
        cacheOrigin_ = f.origin;
        shift = {};
        placed_ = true;
        clear_ = true;
    }
    if (f.view->cut && v->updates && scene_.replaced()) {  // another map: its light is not this one's
        clear_ = true;
        if (data && data->ground) data->ground->forget();
    }
    v->clear = std::exchange(clear_, false);
    if (v->updates) {
        updated_ = device_->frameNumber();
        ++tick_;
        const uint32_t part = std::max(placeCount_ / kSweepParts, 64u);
        sweepAt_ = (sweepAt_ + part) & (placeCount_ - 1);
    }

    // --- the lamps, all of them (what is off the screen is lit by lamps off the screen)
    const std::vector<SceneLight>& lights = f.view->lighting.lights;
    const uint32_t lamps = static_cast<uint32_t>(lights.size());
    v->lampsBytes = std::max<uint64_t>(lamps, 1) * sizeof(GpuLight);
    auto* lampData = upload(v->lampsBytes, v->lamps, v->lampsOffset);
    if (!lampData) return nullptr;
    uint32_t lit = 0;
    for (SceneLight l : lights) {
        l.intensity = shaderIntensity(l, 1.0f);
        if (!(l.intensity > 0.0f)) continue;
        const GpuLight packed = packLight(l);
        std::memcpy(lampData + size_t{lit++} * sizeof(GpuLight), &packed, sizeof(packed));
    }
    device_->flush(v->lamps, v->lampsOffset, v->lampsBytes);

    LiveParams& p = v->params;
    const float pixel = 2.0f * std::tan(f.view->fovY * 0.5f) / static_cast<float>(std::max(f.height, 1u));  // size at 1 m
    ScreenEffects::uvToView(in.invProj, p.uvToView);
    set4(p.full, f.width, f.height, 1.0f / static_cast<float>(f.width), 1.0f / static_cast<float>(f.height));
    set4(p.trace, q.liveLightQuality >= 3 ? 2 : 1, scene.range, std::max(env.ssgi.radius, 0.25f), 1);
    set4(p.history, in.colorHistory ? in.historyExposure : 0.0f, in.colorHistoryMips - 1, kBrightestRay, std::clamp(s.bounce, 0.0f, 1.0f));
    // a place covers no less than some pixels: the distance up to which the smallest ones are used
    const float size = std::max(s.placeSize, 0.01f);
    set4(p.cache, size, std::max(size / (pixel * 24.0f), 1.0f), std::max(s.settleFrames, 1.0f), kLampsLookedAt);
    set4(p.shift, shift.x, shift.y, shift.z, pixel);
    set4(p.reflect, std::clamp(s.minSmoothness, 0.0f, 1.0f), 0, 0, 0);
    set4(p.sun, renderer_->shadowSettings().sunAngle * 0.5f * 3.14159265f / 180.0f, 0, 0, 0);
    const uint32_t table[4] = {placeCount_ - 1, listSize_ / 2, tick_, kFramesKept}, counts[4] = {lit, tick_ & 1u, sweepAt_, listSize_};
    std::copy_n(table, 4, p.table);
    std::copy_n(counts, 4, p.counts);

    const auto run = [this, v](RGContext& c) {
        rhi::CommandList& cmd = c.cmd;
        v->frameSet = *v->frame->frameSet;
        v->frameOffset = *v->frame->frameOffset;
        v->built = v->frameSet && scene_.build(cmd);
    };
    g.addPass("Live Light Scene", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        return run;
    });
    g.addPass("Live Light Places", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        if (f.reads) f.reads(b);
        return [this, v](RGContext& c) {
            rhi::CommandList& cmd = c.cmd;
            if (v->clear) {
                cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderWrite, rhi::stage::Clear | rhi::stage::Copy, rhi::access::TransferWrite});
                for (const Buffer* b : {&keys_, &places_, &requests_, &arguments_}) cmd.fillBuffer(b->buffer, 0, b->size, 0);
            }
            computeBarrier(cmd);
            if (!v->built || !v->updates) return;
            const uint32_t part = std::max(placeCount_ / kSweepParts, 64u);
            dispatch(cmd, *v, Sweep, {}, (part + 63) / 64, 1);
            dispatch(cmd, *v, Arguments, {}, 1, 1);
            computeBarrier(cmd);
            dispatch(cmd, *v, Update, {}, 0, 0, true);
            computeBarrier(cmd);
        };
    });
    view_ = v;
    return v;
}

void LiveLight::dispatch(rhi::CommandList& cmd, const View& v, Pass pass, std::span<const rhi::ResourceWrite> own, uint32_t x, uint32_t y, bool indirect) {
    const rhi::ResourceSet set = allocateSet();
    rhi::Buffer uniform;
    uint64_t offset = 0;
    uint8_t* data = set ? upload(sizeof(LiveParams), uniform, offset) : nullptr;
    if (!data) return;
    std::memcpy(data, &v.params, sizeof(LiveParams));
    device_->flush(uniform, offset, sizeof(LiveParams));
    using rhi::ResourceType;
    std::vector<rhi::ResourceWrite> writes(own.begin(), own.end());
    writes.push_back(rhi::bufferWrite(0, ResourceType::UniformBuffer, uniform, offset, sizeof(LiveParams)));
    writes.push_back(rhi::accelerationStructureWrite(1, scene_.top()));
    writes.push_back(rhi::bufferWrite(2, ResourceType::StorageBuffer, scene_.instances()));
    writes.push_back(rhi::bufferWrite(3, ResourceType::StorageBuffer, v.lamps, v.lampsOffset, v.lampsBytes));
    writes.push_back(rhi::bufferWrite(4, ResourceType::StorageBuffer, keys_.buffer));
    writes.push_back(rhi::bufferWrite(5, ResourceType::StorageBuffer, places_.buffer));
    writes.push_back(rhi::bufferWrite(6, ResourceType::StorageBuffer, requests_.buffer));
    writes.push_back(rhi::bufferWrite(7, ResourceType::StorageBuffer, arguments_.buffer));
    writes.push_back(rhi::textureWrite(13, ResourceType::Sampler, {}, rhi::Layout::Undefined, sampler_));
    device_->updateSet(set, writes);
    const rhi::ResourceSet sets[3] = {v.frameSet, set, renderer_->textureTable()};
    const uint32_t offsets[2] = {static_cast<uint32_t>(v.frameOffset), 0};
    cmd.bindPipeline(rhi::BindPoint::Compute, pipelines_[pass]);
    cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(sets, 3), std::span<const uint32_t>(offsets, 2));
    if (indirect) cmd.dispatchIndirect(arguments_.buffer, 0);
    else cmd.dispatch(x, y, 1);
}

// ================================================================================== what the renderer asks for

bool LiveLight::recordTracedLight(const ExtensionTraceInputs& in, RGTexture lightA, RGTexture lightB) {
    const std::shared_ptr<View> v = prepareView(in);
    if (!v) return false;
    RenderGraph& g = *in.frame->graph;
    const RGTextureDesc low = g.desc(lightA);
    set4(v->params.low, low.width, low.height, 1.0f / static_cast<float>(low.width), 1.0f / static_cast<float>(low.height));
    v->params.trace[3] = in.frame->quality->liveLightQuality == 1 ? 4.0f : 2.0f;
    // where the light came from in this view's last frame
    if (nextGuide_ == guides_.size()) guides_.emplace_back();
    Guide& guide = guides_[nextGuide_++];
    const uint32_t groupsX = (low.width + 7) / 8, groupsY = (low.height + 7) / 8;
    if (guide.width != low.width || guide.height != low.height || !guide.buffers[0].buffer || !guide.buffers[1].buffer) {
        for (Buffer& b : guide.buffers) {
            destroy(b);
            b.size = uint64_t{groupsX} * groupsY * kGuideBytes;
            b.buffer = device_->createBuffer({b.size, rhi::buffer_usage::Storage, rhi::Memory::GpuOnly, "Live light directions"});
            if (!b.buffer) return false;
        }
        guide.width = low.width;
        guide.height = low.height;
        guide.used = UINT64_MAX;
    }
    const bool guided = guide.used + 1 == device_->frameNumber() && !in.cut;
    guide.used = device_->frameNumber();
    guide.now ^= 1u;
    const rhi::Buffer now = guide.buffers[guide.now].buffer, before = guide.buffers[guide.now ^ 1u].buffer;
    v->params.sun[1] = guided ? kGuidedShare : 0.0f;
    v->params.sun[2] = static_cast<float>(groupsX);
    g.addPass("Live Light", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {v->pyramid, v->normals, v->motion, v->history}) b.read(t);
        if (in.frame->reads) in.frame->reads(b);
        b.write(lightA);
        b.write(lightB);
        b.sideEffects();  // (asks the cache for places)
        return [this, v, lightA, lightB, now, before, groupsX, groupsY](RGContext& c) {
            if (!v->built) return;
            using rhi::ResourceType;
            const rhi::ResourceWrite own[] = {rhi::textureWrite(8, ResourceType::SampledTexture, c.view(v->pyramid)),
                                              rhi::textureWrite(9, ResourceType::SampledTexture, c.view(v->normals)),
                                              rhi::textureWrite(10, ResourceType::SampledTexture, c.view(v->motion)),
                                              rhi::textureWrite(11, ResourceType::SampledTexture, c.view(v->history)),
                                              rhi::textureWrite(14, ResourceType::StorageTexture, c.view(lightA), rhi::Layout::General),
                                              rhi::textureWrite(15, ResourceType::StorageTexture, c.view(lightB), rhi::Layout::General),
                                              rhi::bufferWrite(17, ResourceType::StorageBuffer, before),
                                              rhi::bufferWrite(18, ResourceType::StorageBuffer, now)};
            dispatch(c.cmd, *v, Trace, own, groupsX, groupsY);
            computeBarrier(c.cmd);
        };
    });
    return true;
}

bool LiveLight::recordTracedReflections(const ExtensionTraceInputs& in, RGTexture screen, RGTexture out) {
    const std::shared_ptr<View> v = prepareView(in);
    if (!v) return false;
    RenderGraph& g = *in.frame->graph;
    const RGTextureDesc size = g.desc(out);
    set4(v->params.reflect, v->params.reflect[0], screen ? 1.0f : 0.0f, 1.0f / static_cast<float>(size.width), 1.0f / static_cast<float>(size.height));
    g.addPass("Live Reflections", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {v->pyramid, v->normals, v->motion, v->history}) b.read(t);
        if (screen) b.read(screen);
        if (in.frame->reads) in.frame->reads(b);
        b.write(out);
        b.sideEffects();
        return [this, v, screen, out, size](RGContext& c) {
            if (!v->built) return;
            using rhi::ResourceType;
            const rhi::ResourceWrite own[] = {rhi::textureWrite(8, ResourceType::SampledTexture, c.view(v->pyramid)),
                                              rhi::textureWrite(9, ResourceType::SampledTexture, c.view(v->normals)),
                                              rhi::textureWrite(10, ResourceType::SampledTexture, c.view(v->motion)),
                                              rhi::textureWrite(11, ResourceType::SampledTexture, c.view(v->history)),
                                              rhi::textureWrite(12, ResourceType::SampledTexture, c.view(screen ? screen : v->pyramid)),
                                              rhi::textureWrite(14, ResourceType::StorageTexture, c.view(out), rhi::Layout::General)};
            dispatch(c.cmd, *v, Reflect, own, (size.width + 7) / 8, (size.height + 7) / 8);
            computeBarrier(c.cmd);
        };
    });
    return true;
}

bool LiveLight::recordTracedShadows(const ExtensionTraceInputs& in, RGTexture out) {
    const std::shared_ptr<View> v = prepareView(in);
    if (!v) return false;
    RenderGraph& g = *in.frame->graph;
    const RGTextureDesc size = g.desc(out);
    g.addPass("Live Sun Shadows", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(v->pyramid);
        b.read(v->normals);
        b.write(out);
        return [this, v, out, size](RGContext& c) {
            if (!v->built) return;
            using rhi::ResourceType;
            const rhi::ResourceWrite own[] = {rhi::textureWrite(8, ResourceType::SampledTexture, c.view(v->pyramid)),
                                              rhi::textureWrite(9, ResourceType::SampledTexture, c.view(v->normals)),
                                              rhi::textureWrite(16, ResourceType::StorageTexture, c.view(out), rhi::Layout::General)};
            dispatch(c.cmd, *v, Sun, own, (size.width + 7) / 8, (size.height + 7) / 8);
        };
    });
    return true;
}

// ================================================================================== registration

namespace {
void collect(const World& world, const WorldHost*, SceneLighting&, std::shared_ptr<void>& out) {
    auto data = std::make_shared<LightData>();
    data->ground = LiveGround::of(world);
    data->ground->update(world);
    out = data;
}
int g_registered = 0;
}  // namespace

void registerLiveLight() {
    if (g_registered++) return;
    ExtensionType type;
    type.id = "me.livelight";
    type.order = 90;  // (after what puts lights and probes into the view)
    type.create = [] { return std::unique_ptr<RendererExtension>(std::make_unique<LiveLight>()); };
    type.collect = collect;
    type.tier = rhi::Tier::Compat;  // (there it says why it does nothing)
    RendererExtensionRegistry::instance().add(std::move(type));
}

void unregisterLiveLight() {
    if (g_registered == 0 || --g_registered) return;
    RendererExtensionRegistry::instance().remove("me.livelight");
}

}  // namespace me::render
