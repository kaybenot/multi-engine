#include "LiveLight.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "LiveLightRendering.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/render/GpuLight.h"
#include "me/render/ScreenEffects.h"

namespace me::render {
namespace {

// Must match LiveParams in shaders/lib/me_live.slang.
struct LiveParams {
    float uvToView[4], low[4], full[4], trace[4], history[4], cache[4], shift[4], reflect[4], sun[4];
    uint32_t table[4], counts[4];
    float patches[4], patches2[4];
    uint32_t tree[4];
    float treeShift[4];
    float switched[8][4];
    float wakes[8][4];
    struct Carrier {  // LiveCarrier: rows of render space -> its space, back, and to where that was in the last frame
        float toHome[3][4], toRender[3][4], before[3][4], low[4], high[4];
    } carriers[LiveCarriers::kCount];
};
static_assert(sizeof(LiveParams) == (31 + 11 * LiveCarriers::kCount) * 16);
constexpr uint64_t kPlaceBytes = 48;      // LivePlace
constexpr uint64_t kPatchBytes = 80;      // LivePatch
constexpr uint64_t kPatchGuideBytes = 64 * 2;  // LIVE_BINS halfs
constexpr uint32_t kListStart = 4;        // LIVE_LIST
constexpr uint64_t kArgumentsBytes = 96;  // the indirect dispatches (0, 36, 48, 64, 80), how many patches, how bright the day is, how many see their light change (csPatchArguments)
constexpr uint64_t kLookBytes = 4 * 48;   // PatchRay of the four rays of a look
constexpr uint32_t kMostLooks = 1u << 16;
constexpr uint64_t kGuideBytes = 64 * 4;  // LIVE_BINS directions of 8 x 8 pixels
constexpr float kGuidedShare = 0.5f;      // of the rays
constexpr float kPatchReach = 3.0f;       // patches: what a pixel sees is made of the patches up to so many of their sizes away
constexpr uint32_t kSweepParts = 32;      // the whole table in so many frames
constexpr uint32_t kFramesAwake = 120;    // after something moved: the light between the walls goes a bounce at a time
constexpr uint32_t kFramesKept = 180;     // a place nobody asks for
constexpr uint32_t kFramesFresh = 120;    // after a cut: everything is new and may cost more
constexpr uint32_t kFramesForgotten = 120;  // the whole cache, when nothing looked after it
constexpr float kMostShift = 8192.0f;     // m from the cache's origin: farther away floats get coarse
constexpr uint32_t kPassesPerPool = 32;
constexpr uint32_t kLampsLookedAt = 16;
constexpr float kHomeBeside = 4.0f;  // m from the camera: a car this near gets probes of its own (tracedHome)
constexpr uint32_t kMemoryProbes = 16 * 16 * 16 * 4;  // of screen-space GI's memory of light (me_lightmemory.slang)
constexpr float kBrightestRay = 12.0f;    // pre-exposed: a white wall in the sun is about 1

// What a quality of the surface cache does (QualityLevel::surfaceCacheQuality 1..kSurfaceCacheLevels).
struct PatchQuality {
    float lines;     // a patch covers about as many along a side, of a picture 1080 lines high: the same work at any resolution
    float rays;      // per patch and frame
    float firstRays; // of a patch that was just made
    float steps;     // along the way over the screen for what is smaller than a patch
    uint32_t divisor;
    float looks;     // most of them a frame, of four rays each: what asks for more waits its turn
    uint32_t askEvery;  // pixels along each axis: one of them asks for its patch, another one in every frame
    float patience;  // a patch whose light does not change averages so many times Settle Frames: fewer rays need more frames to be as calm
    uint32_t frames;    // 2: rays in one frame, what they found in the next. Most of a pass is a wait for its longest rays, whatever their number
                        // (a cap on the patches of a frame saves next to nothing): only passes that do not run save time
};
constexpr PatchQuality kPatchQuality[kSurfaceCacheLevels] = {
    {48, 8, 48, 4, 8, 8000, 2, 3, 2},
    {48, 8, 48, 4, 8, 8000, 2, 3, 1},
    {48, 8, 48, 4, 4, 8000, 2, 3, 1},
    {32, 12, 48, 6, 4, 16000, 1, 2, 1},
    {16, 24, 64, 12, 2, 40000, 1, 1, 1}};
PatchQuality patchQuality(const QualityLevel& q) {
    PatchQuality p = kPatchQuality[std::clamp(q.surfaceCacheQuality, 1u, kSurfaceCacheLevels) - 1];
    if (q.surfaceCachePatchPixels) p.lines = static_cast<float>(q.surfaceCachePatchPixels);
    if (q.surfaceCacheRays) p.rays = static_cast<float>(q.surfaceCacheRays);
    if (q.surfaceCacheFrameRays) p.looks = std::min(std::max(static_cast<float>(q.surfaceCacheFrameRays) / 4.0f, 1.0f), 0.9f * kMostLooks);
    if (q.surfaceCacheFrames) p.frames = std::min(q.surfaceCacheFrames, 2u);
    if (q.surfaceCacheResolution) p.divisor = std::bit_floor(std::min(q.surfaceCacheResolution, 8u));
    return p;
}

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
    RGTexture probes, distances;  // the light around the camera, whose rays go with those of the patches (recordTracedMemory)
    bool lit = false;       // the patches are recorded
    bool built = false;     // the scene is there (set while the passes run)
    bool updates = false;   // this view brings the cache a frame forward (patches: up to their rays)
    bool finishes = false;  // patches: what the rays found, of this frame or of the one before (PatchQuality::frames)
    bool clear = false;
};

std::string LiveLight::unavailable(const rhi::Caps& caps) {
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
    const char* forced = std::getenv("ME_LIVE_LIGHT_TREE");  // (tests, comparing both on one card)
    ownTree_ = !device_->caps().rayQuery || (forced && *forced == '1');
    if (ownTree_) logInfo("live light: only the surface cache, {}", device_->caps().rayQuery ? "asked for by ME_LIVE_LIGHT_TREE" : device_->caps().rayQueryReason);
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    using rhi::ResourceType;
    std::vector<rhi::ResourceBinding> b;
    const auto bind = [&](uint32_t binding, ResourceType type) { b.push_back({binding, type, 1, rhi::shader_stage::Compute, {}}); };
    bind(0, ResourceType::UniformBuffer);
    if (!ownTree_) bind(1, ResourceType::AccelerationStructure);
    for (uint32_t i = 2; i <= 7; ++i) bind(i, ResourceType::StorageBuffer);
    for (uint32_t i = 8; i <= 12; ++i) bind(i, ResourceType::SampledTexture);
    bind(13, ResourceType::Sampler);
    for (uint32_t i = 14; i <= 16; ++i) bind(i, ResourceType::StorageTexture);
    for (uint32_t i = 17; i <= 22; ++i) bind(i, ResourceType::StorageBuffer);
    bind(23, ResourceType::StorageTexture);
    bind(24, ResourceType::StorageTexture);
    setLayout_ = device_->createSetLayout(b, "Live light");
    const rhi::ResourceSetLayout sets[3] = {in.frameSetLayout, setLayout_, in.textureTableLayout};
    if (setLayout_) layout_ = device_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 3), {}, "Live light"});
    rhi::SamplerDesc clamp;
    clamp.addressU = clamp.addressV = clamp.addressW = rhi::AddressMode::ClampToEdge;
    sampler_ = device_->createSampler(clamp);
    if (!layout_ || !sampler_) return fail("live light: resource layouts");
    shaderDirectory_ = in.shaderDirectory;
    if (!shaderDirectory_.empty() && shaderDirectory_.back() != '/') shaderDirectory_ += '/';
    if (!ownTree_ && !createPipelines(Sweep, PatchSweep)) return fail("live light: its shaders are missing or do not compile (shaders/livelight.*.spv)");
    return scene_.init(renderer, *device_, ownTree_);
}

// (what the profiler shows of each dispatch)
namespace {
constexpr const char* kPassNames[] = {"Sweep", "Arguments", "Update", "Trace", "Reflections", "Sun", "Sweep", "Arguments", "Ask", "Plan", "Starts", "Rays", "Update", "Filter", "Gather", "Reflections", "Rays"};
}  // namespace

bool LiveLight::createPipelines(Pass first, Pass end) {
    static constexpr const char* kEntries[PassCount] = {"csLiveSweep", "csLiveArguments", "csLiveUpdate",     "csLiveTrace", "csLiveReflect", "csLiveSun",
                                                        "csPatchSweep", "csPatchArguments", "csPatchAsk", "csPatchPlan", "csPatchStart", "csPatchShoot", "csPatchUpdate", "csPatchFilter", "csPatchGather", "csPatchReflect",
                                                        "csLiveMemory"};
    static_assert(std::size(kPassNames) == PassCount);
    for (int i = first; i < end; ++i) {
        const std::string name = std::string(i == Memory ? (ownTree_ ? "livememorytree." : "livememory.") : i < PatchSweep ? "livelight." : ownTree_ ? "surfacecachetree." : "surfacecache.") + kEntries[i];
        const std::vector<uint32_t> code = readShader(shaderDirectory_ + name + rhi::shaderFileSuffix(device_->caps()));
        const rhi::ShaderModule module = code.empty() ? rhi::ShaderModule{} : device_->createShader({code, {}}, name.c_str());
        if (!module) return false;
        rhi::ComputePipelineDesc desc;
        desc.shader = module;
        desc.entry = kEntries[i];
        desc.layout = layout_;
        desc.name = kEntries[i];
        desc.mode = rhi::PipelineMode::Background;  // (most maps never turn it on)
        pipelines_[i] = device_->createComputePipeline(desc);
        device_->destroyShader(module);
        if (!pipelines_[i]) return false;
    }
    return true;
}

bool LiveLight::pipelinesReady(Pass first, Pass end) const {
    return std::all_of(pipelines_ + first, pipelines_ + end, [](rhi::Pipeline p) { return p && rhi::pipelineReady(p); });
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
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_, &patchData_, &patchGuides_, &patchWork_, &patchFound_}) destroy(*b);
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
            const rhi::PoolSize sizes[] = {{rhi::ResourceType::UniformBuffer, kPassesPerPool},      {rhi::ResourceType::StorageTexture, kPassesPerPool * 5},
                                           {rhi::ResourceType::StorageBuffer, kPassesPerPool * 12},  {rhi::ResourceType::SampledTexture, kPassesPerPool * 5},
                                           {rhi::ResourceType::Sampler, kPassesPerPool},            {rhi::ResourceType::AccelerationStructure, kPassesPerPool}};
            const std::span<const rhi::PoolSize> all(sizes);
            const rhi::ResourceSetPool pool = device_->createSetPool(kPassesPerPool, ownTree_ ? all.first(all.size() - 1) : all);
            if (!pool) return {};
            f.pools.push_back(pool);
        }
        if (const rhi::ResourceSet set = device_->allocateSet(f.pools[f.pool], setLayout_)) return set;
    }
}

bool LiveLight::prepareCache(uint32_t places, uint32_t updates, bool patches) {
    places = std::bit_ceil(std::max(places, 1024u));
    const uint32_t list = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{updates} * 2, places));
    if (keys_.buffer && placeCount_ == places && listSize_ == list && withPatches_ == patches) return true;
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_, &patchData_, &patchGuides_, &patchWork_, &patchFound_}) destroy(*b);
    const auto make = [&](Buffer& b, uint64_t bytes, rhi::BufferUsage usage, const char* name) {
        b.size = bytes;
        b.buffer = device_->createBuffer({bytes, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst | usage, rhi::Memory::GpuOnly, name});
        return static_cast<bool>(b.buffer);
    };
    placeCount_ = places;
    listSize_ = list;
    withPatches_ = patches;
    clear_ = true;
    const uint64_t known = patches ? places : 1;
    if (make(keys_, uint64_t{places} * 4, 0, "Live light keys") && make(places_, uint64_t{places} * kPlaceBytes, 0, "Live light places") &&
        make(requests_, (kListStart + uint64_t{list} * 2) * 4, 0, "Live light requests") && make(arguments_, kArgumentsBytes, rhi::buffer_usage::Indirect, "Live light arguments") &&
        make(patchData_, known * kPatchBytes, 0, "Surface cache patches") && make(patchGuides_, known * kPatchGuideBytes, 0, "Surface cache directions") &&
        make(patchWork_, patches ? (kListStart + uint64_t{list} + kMostLooks * 3) * 4 : 16, 0, "Surface cache work") &&
        make(patchFound_, patches ? kMostLooks * kLookBytes : kLookBytes, 0, "Surface cache rays"))
        return true;
    for (Buffer* b : {&keys_, &places_, &requests_, &arguments_, &patchData_, &patchGuides_, &patchWork_, &patchFound_}) destroy(*b);
    logError("live light: no video memory for {} places", places);
    return false;
}

// ================================================================================== a view

// What the map, the quality level, the player and the graphics card come to in this view.
ExtensionTracing LiveLight::tracesLight(const ExtensionFrame& frame) {
    view_.reset();
    traces_ = patches_ = false;
    ExtensionTracing t;
    if (!layout_ || !frame.quality) return t;
    const EnvironmentSettings& env = frame.view->environment;
    const LiveLightSettings& s = env.liveLight;
    const QualityLevel& q = *frame.quality;
    // (pipelines still compiling: the picture goes on as without them)
    const GlobalIlluminationChoice gi = globalIlluminationOf(env, q);
    const bool rays = !ownTree_ && q.liveLightQuality > 0 && pipelinesReady(Sweep, PatchSweep);
    traces_ = rays && gi.rayTraced;
    const bool extras = rays && (s.enabled || gi.rayTraced);  // reflections and the sun's shadows go with any way of finding the light
    t.reflections = extras && s.reflections != 0;
    t.sunShadows = extras && s.sunShadows != 0;
    if (!traces_ && gi.surfaceCache) {
        const Pass end = ownTree_ ? PatchReflect : Memory;
        if (!std::exchange(patchPipelines_, true) && !createPipelines(PatchSweep, end)) logError("surface cache: its shaders are missing or do not compile (shaders/surfacecache*.spv)");
        patches_ = pipelinesReady(PatchSweep, end);
    }
    t.light = traces_ || patches_;
    if (t.light ? frame.leaves : gi.screenSpace) {
        if (!std::exchange(memoryPipeline_, true) && !createPipelines(Memory, PassCount)) logError("the light around the camera: the shader of its rays is missing or does not compile (shaders/livememory*.spv)");
        t.memory = pipelinesReady(Memory, PassCount);
        t.memoryReady = scene_.complete();
    }
    if (!t.any()) return t;
    // (the probes of screen-space GI ask the cache for nothing: it is only there to be bound)
    cached_ = t.light || t.reflections || t.sunShadows;
    if (!prepareCache(cached_ ? q.liveLightPlaces : 1024, cached_ ? q.liveLightUpdates : 64, patches_)) return {};

    const float range = patches_ ? env.surfaceCache.range : s.range;
    if (const auto* data = static_cast<const LightData*>(frame.data); data && data->ground) {
        data->ground->want(frame.view->renderOrigin + WorldPosition(frame.camera), std::min(std::max(range, 1.0f), std::max(frame.farPlane, 1.0f)));
        const uint64_t now = device_->frameNumber();
        std::erase_if(grounds_, [&](const auto& g) { return g.second + 60 < now; });
        const auto known = std::find_if(grounds_.begin(), grounds_.end(), [&](const auto& g) { return g.first == data->ground; });
        if (known == grounds_.end()) grounds_.push_back({data->ground, now});
        else known->second = now;
    }
    if (patches_) {
        const PatchQuality quality = patchQuality(q);
        t.divisor = quality.divisor;
        // ambient occlusion reaches as far as the patches are smoothed: what is larger, they know themselves. (Only as far as one patch it
        // could hardly be seen: against path traced pictures of a building 44 % of the fine shading was there, now 77 %.)
        t.detail = kPatchReach * env.surfaceCache.patchSize;
        t.detailByDepth = kPatchReach * 2.0f * std::tan(frame.view->fovY * 0.5f) * quality.lines / 1080.0f;
        t.filterPasses = 3;
        t.maxHistory = 12;
        t.intensity = std::max(env.surfaceCache.intensity, 0.0f);
    }
    else {
        t.divisor = q.liveLightQuality == 1 ? 4 : 2;
        t.filterPasses = 4;
        t.maxHistory = 32;
        // (light after many bounces comes by few rays, each of them bright: with less, a hall that the sun reaches only so had half of it)
        t.brightSample = 8.0f;
        t.intensity = std::max(s.intensity, 0.0f);
    }
    t.minSmoothness = std::clamp(s.minSmoothness, 0.0f, 1.0f);
    return t;
}

// The passes before the first that traces: the scene of the view, and the cache's next frame (once a frame).
std::shared_ptr<LiveLight::View> LiveLight::prepareView(const ExtensionTraceInputs& in) {
    if (view_) return view_;
    const ExtensionFrame& f = *in.frame;
    const EnvironmentSettings& env = f.view->environment;
    const LiveLightSettings& s = env.liveLight;
    const SurfaceCacheSettings& cache = env.surfaceCache;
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
    const bool first = updated_ != device_->frameNumber();  // (one view a frame looks after the cache)

    LiveScene::Settings scene;
    scene.range = std::max(patches_ ? cache.range : s.range, 1.0f);
    scene.characters = q.liveLightCharacters;
    scene.groupTriangles = q.liveLightGroupTriangles;
    if (in.cut) scene.trianglesPerFrame *= 8;
    const auto* data = static_cast<const LightData*>(f.data);
    scene_.gather(f, scene, data ? data->ground.get() : nullptr);

    // the cache's space: world space from a fixed origin, so its places stay when the render origin moves
    Vec3 shift = f.origin - cacheOrigin_;
    if (!placed_ || lengthSq(shift + f.camera) > kMostShift * kMostShift) {
        // (a third off the borders of the cells, whatever their size: a floor at height 0 would lie on one, and belong now to the
        // patches above it and now to those below)
        const float aside = std::max(patches_ ? cache.patchSize : s.placeSize, 0.01f) * 256.0f / 3.0f;
        shift = {aside, aside, aside};
        cacheOrigin_ = f.origin - shift;
        placed_ = true;
        clear_ = true;
        carriers_.clear();
    }
    if (f.view->cut && first && scene_.replaced()) {  // another map: its light is not this one's
        clear_ = true;
        carriers_.clear();
        if (data && data->ground) data->ground->forget();
    }
    // Nobody kept it up for a while (another way of lighting was chosen, and is no more): the day may be another one, and doors stand
    // elsewhere. To begin anew takes less time than to forget. The same when the scene's walls have only just come.
    if (first && ((updated_ != UINT64_MAX && updated_ + kFramesForgotten < device_->frameNumber()) || (scene_.complete() && !wasComplete_))) clear_ = true;
    if (first) wasComplete_ = scene_.complete();
    // --- what moves takes the places of its light along
    if (first) {
        bodies_ = scene_.bodies();
        for (LiveCarriers::Body& b : bodies_) {
            b.now.at = b.now.at + shift;
            b.before.at = b.before.at + shift;
        }
        carriers_.update(bodies_, f.view->deltaTime, f.view->cut);
    }
    scene_.carry(carriers_);
    v->clear = clear_;
    if (clear_ || in.cut) freshUntil_ = tick_ + kFramesFresh;
    const PatchQuality pq = patchQuality(q);
    if (first) {
        // (after a cut and in a new cache both halves at once: everything there is new)
        const bool fresh = v->clear || static_cast<int32_t>(freshUntil_ - tick_) > 0;
        v->updates = !std::exchange(half_, false) || v->clear;
        half_ = patches_ && v->updates && pq.frames > 1 && !fresh;
        v->finishes = !half_;
        updated_ = device_->frameNumber();
    }
    if (v->updates) {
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
    if (v->clear) lampsKnown_ = false;
    if (first && patches_) {
        switchedLamps(lights, shift, p.switched);
        wakePatches(f.view->lighting, shift, p.wakes);
    }
    for (uint32_t i = 0; i < LiveCarriers::kCount; ++i) {
        const LiveCarriers::Carrier& c = carriers_[i];
        LiveParams::Carrier& to = p.carriers[i];
        if (c.id == 0) continue;
        const LiveCarriers::Pose render{.at = shift * -1.0f};  // the cache's space -> render space
        const auto rows = [](const LiveCarriers::Pose& pose, float (&out)[3][4]) {
            const float at[3] = {pose.at.x, pose.at.y, pose.at.z};
            for (int r = 0; r < 3; ++r) set4(out[r], pose.rows[r].x, pose.rows[r].y, pose.rows[r].z, at[r]);
        };
        rows(render * c.pose, to.toRender);
        rows((render * c.pose).inverse(), to.toHome);
        rows(render * c.before, to.before);
        set4(to.low, c.low.x, c.low.y, c.low.z, 0);
        set4(to.high, c.high.x, c.high.y, c.high.z, 0);
        const uint32_t state = (c.moves ? 1u : 0u) | (c.young ? 2u : 0u);
        std::memcpy(&to.low[3], &c.id, 4);
        std::memcpy(&to.high[3], &state, 4);
    }
    const float pixel = 2.0f * std::tan(f.view->fovY * 0.5f) / static_cast<float>(std::max(f.height, 1u));  // size at 1 m
    ScreenEffects::uvToView(in.invProj, p.uvToView);
    set4(p.full, f.width, f.height, 1.0f / static_cast<float>(f.width), 1.0f / static_cast<float>(f.height));
    set4(p.trace, q.liveLightQuality >= 3 ? 4 : 1, scene.range, std::max(env.ssgi.radius, 0.25f), 1);
    set4(p.history, in.colorHistory ? in.historyExposure : 0.0f, in.colorHistoryMips - 1, kBrightestRay, std::clamp(patches_ ? cache.bounce : s.bounce, 0.0f, 1.0f));
    // a place covers no less than some of the picture: the distance up to which the smallest ones are used
    const float covers = patches_ ? pixel * pq.lines * static_cast<float>(f.height) / 1080.0f : pixel * 24.0f;  // at 1 m
    const float size = std::max(patches_ ? cache.patchSize : s.placeSize, 0.01f);
    set4(p.cache, size, std::max(size / covers, 1.0f), std::max(patches_ ? cache.settleFrames * pq.patience : s.settleFrames, 1.0f), kLampsLookedAt);
    set4(p.shift, shift.x, shift.y, shift.z, pixel);
    set4(p.reflect, std::clamp(s.minSmoothness, 0.0f, 1.0f), 0, 0, 0);
    set4(p.sun, renderer_->shadowSettings().sunAngle * 0.5f * 3.14159265f / 180.0f, 0, 0, pq.askEvery);
    const uint32_t table[4] = {placeCount_ - 1, listSize_ / 2, tick_, kFramesKept}, counts[4] = {lit, tick_ & 1u, sweepAt_, listSize_};
    std::copy_n(table, 4, p.table);
    std::copy_n(counts, 4, p.counts);
    set4(p.patches, pq.rays, pq.firstRays, static_cast<int32_t>(freshUntil_ - tick_) > 0 ? 0.9f * kMostLooks : pq.looks, kMostLooks);
    // (with ambient occlusion on, that darkens what is smaller than a patch, and calmer than a ray per pixel; both would do it twice)
    set4(p.patches2, f.ambientOcclusion ? 0.0f : std::clamp(cache.smallDetail, 0.0f, 1.0f), pq.steps, kGuidedShare, v->updates ? 1 : 0);

    const auto run = [this, v](RGContext& c) {
        rhi::CommandList& cmd = c.cmd;
        v->frameSet = *v->frame->frameSet;
        v->frameOffset = *v->frame->frameOffset;
        v->built = v->frameSet && scene_.build(cmd);
        const uint64_t nodes = ownTree_ ? scene_.treeNodes() : scene_.transforms(), instances = scene_.treeInstances();
        const uint32_t tree[4] = {static_cast<uint32_t>(nodes), static_cast<uint32_t>(nodes >> 32), static_cast<uint32_t>(instances), static_cast<uint32_t>(instances >> 32)};
        std::copy_n(tree, 4, v->params.tree);
        const Vec3 shift = scene_.treeShift();
        set4(v->params.treeShift, shift.x, shift.y, shift.z, 0);
    };
    g.addPass("Live Light Scene", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        return run;
    });
    view_ = v;
    if (patches_ || !cached_) return v;  // (recordPatches; recordTracedMemory needs no cache)
    g.addPass("Live Light Places", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.sideEffects();
        if (f.reads) f.reads(b);
        return [this, v](RGContext& c) {
            rhi::CommandList& cmd = c.cmd;
            beginCache(cmd, *v);
            if (!v->built || !v->updates) return;
            dispatch(cmd, *v, Arguments, {}, 1, 1);
            computeBarrier(cmd);
            dispatch(cmd, *v, Sweep, {}, placeCount_ / 64, 1);  // (all but a part of it only looks whether the day changed)
            computeBarrier(cmd);
            dispatch(cmd, *v, Update, {}, 0, 0, true);
            computeBarrier(cmd);
        };
    });
    return v;
}

// Lamps whose light is not what the averages in the cache know of: switched on or off, flashing, just made or gone.
void LiveLight::switchedLamps(const std::vector<SceneLight>& lights, Vec3 shift, float (&out)[8][4]) {
    if (!lampsKnown_) lamps_.clear();
    std::vector<std::pair<float, Vec3>> news;
    const auto follow = [&](Lamp& lamp, float now) {
        const float change = std::abs(now - lamp.light);
        if (change > 0.03f * std::max(now, lamp.light)) news.emplace_back(change, lamp.position);
        if (change > 0.15f * std::max(now, lamp.light)) wake(lamp.position, lamp.range);
        lamp.light += (now - lamp.light) / 12.0f;
    };
    for (const SceneLight& l : lights) {
        if (l.id == 0 || l.type == LightType::Directional) continue;
        const float now = (0.2126f * l.color[0] + 0.7152f * l.color[1] + 0.0722f * l.color[2]) * shaderIntensity(l, 1.0f);
        Lamp& lamp = lamps_[l.id];
        const Vec3 at = l.position + shift;
        if (lamp.seen != 0 && lengthSq(at - lamp.position) > 1e-6f) wake(at, l.range);
        lamp.position = at;
        lamp.range = l.range;
        if (lamp.seen == 0 && !lampsKnown_) lamp.light = now;  // (a map that begins: nothing is out of date)
        lamp.seen = tick_;
        follow(lamp, now);
    }
    for (auto it = lamps_.begin(); it != lamps_.end();) {
        if (it->second.seen != tick_) follow(it->second, 0.0f);
        it = tick_ - it->second.seen > 60 ? lamps_.erase(it) : std::next(it);
    }
    lampsKnown_ = true;
    const size_t count = std::min<size_t>(news.size(), 8);
    std::partial_sort(news.begin(), news.begin() + static_cast<std::ptrdiff_t>(count), news.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < 8; ++i) {
        const Vec3 at = i < count ? news[i].second : Vec3{};
        set4(out[i], at.x, at.y, at.z, i < count ? news[i].first : 0.0f);
    }
}

void LiveLight::wake(Vec3 position, float radius) {
    Wake* w = nullptr;
    for (Wake& other : wakes_) {
        const float apart = std::sqrt(lengthSq(other.position - position));
        if (apart + radius <= other.radius * 1.25f) w = &other;  // (inside of one, or it moved on a little)
    }
    if (!w && wakes_.size() == 8) {  // too many: the nearest one grows
        w = &*std::min_element(wakes_.begin(), wakes_.end(), [&](const Wake& a, const Wake& b) { return lengthSq(a.position - position) < lengthSq(b.position - position); });
        w->radius = std::max(w->radius, std::sqrt(lengthSq(w->position - position)) + radius);
    }
    if (!w) {
        w = &wakes_.emplace_back();
        w->position = position;
        w->radius = radius;
    }
    w->until = tick_ + kFramesAwake;
}

// A patch that has come to rest is asked less often and would notice late that its light changes. Where a door moves, a lamp is
// switched or the sun jumps we know it: there every patch is awake for a while.
void LiveLight::wakePatches(const SceneLighting& lighting, Vec3 shift, float (&out)[8][4]) {
    const float light = lighting.sunIntensity * (0.2126f * lighting.sunColor[0] + 0.7152f * lighting.sunColor[1] + 0.0722f * lighting.sunColor[2]);
    const Vec3 sun = lighting.sunDirection * light;
    if (lengthSq(sun - sun_) > 0.03f * 0.03f * std::max(lengthSq(sun), lengthSq(sun_))) sunUntil_ = tick_ + kFramesAwake;
    sun_ = sun_ + (sun - sun_) * (1.0f / 12.0f);
    for (const LiveScene::Moved& m : scene_.moved()) wake(m.position + shift, m.radius * 5.0f);
    std::erase_if(wakes_, [&](const Wake& w) { return static_cast<int32_t>(w.until - tick_) <= 0; });
    for (size_t i = 0; i < 8; ++i) {
        if (i < wakes_.size())
            set4(out[i], wakes_[i].position.x, wakes_[i].position.y, wakes_[i].position.z, wakes_[i].radius);
        else
            set4(out[i], 0, 0, 0, 0);
    }
    if (static_cast<int32_t>(sunUntil_ - tick_) > 0) set4(out[0], 0, 0, 0, 1e9f);
}

void LiveLight::beginCache(rhi::CommandList& cmd, View& v) {
    // (asked here and not when the view was prepared: a view may leave the cache alone, as long as the scene is not there yet)
    if (std::exchange(v.clear, false) && std::exchange(clear_, false)) {
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderWrite, rhi::stage::Clear | rhi::stage::Copy, rhi::access::TransferWrite});
        for (const Buffer* b : {&keys_, &places_, &requests_, &arguments_, &patchData_, &patchWork_}) cmd.fillBuffer(b->buffer, 0, b->size, 0);
    }
    computeBarrier(cmd);
}

void LiveLight::dispatchMemory(RGContext& c, const View& v, RGTexture probes, RGTexture distances) {
    const rhi::ResourceWrite own[] = {rhi::textureWrite(23, rhi::ResourceType::StorageTexture, c.view(probes), rhi::Layout::General),
                                      rhi::textureWrite(24, rhi::ResourceType::StorageTexture, c.view(distances), rhi::Layout::General)};
    dispatch(c.cmd, v, Memory, own, kMemoryProbes, 1);  // (an eighth of them has its turn, and each that is new)
}

// The surface cache: the patches this view shows, their light, and the pixels' look at them.
bool LiveLight::recordPatches(const ExtensionTraceInputs& in, const std::shared_ptr<View>& v, RGTexture lightA, RGTexture lightB) {
    RenderGraph& g = *in.frame->graph;
    v->lit = true;
    const uint32_t groupsX = (static_cast<uint32_t>(v->params.low[0]) + 7) / 8, groupsY = (static_cast<uint32_t>(v->params.low[1]) + 7) / 8;
    const auto textures = [v](RGContext& c) {
        using rhi::ResourceType;
        return std::array{rhi::textureWrite(8, ResourceType::SampledTexture, c.view(v->pyramid)), rhi::textureWrite(9, ResourceType::SampledTexture, c.view(v->normals)),
                          rhi::textureWrite(10, ResourceType::SampledTexture, c.view(v->motion)), rhi::textureWrite(11, ResourceType::SampledTexture, c.view(v->history))};
    };
    g.addPass("Surface Cache Patches", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {v->pyramid, v->normals, v->motion, v->history}) b.read(t);
        if (in.frame->reads) in.frame->reads(b);
        if (v->probes) {
            b.write(v->probes, RGUsage::StorageReadWrite);
            b.write(v->distances, RGUsage::StorageReadWrite);
        }
        b.sideEffects();
        return [this, v, textures, groupsX, groupsY](RGContext& c) {
            beginCache(c.cmd, *v);
            if (!v->built) return;
            // Passes of few and long threads leave most of the card empty. The rays for the light around the camera have nothing to do
            // with the patches: beside theirs they take hardly any time of their own.
            const auto memory = [&] {
                if (v->probes) dispatchMemory(c, *v, v->probes, v->distances);
            };
            const auto own = textures(c);
            if (v->updates) {
                dispatch(c.cmd, *v, PatchSweep, {}, 0, 0, true);
                computeBarrier(c.cmd);
            }
            const auto run = [&](Pass pass) {
                dispatch(c.cmd, *v, pass, {}, 0, 0, true);
                if (pass == PatchShoot) memory();
                computeBarrier(c.cmd);
            };
            if (v->updates || !v->finishes) {
                const uint32_t every = static_cast<uint32_t>(v->params.sun[3]);
                dispatch(c.cmd, *v, PatchAsk, own, (groupsX + every - 1) / every, (groupsY + every - 1) / every);
                computeBarrier(c.cmd);
            }
            if (v->updates) {
                dispatch(c.cmd, *v, PatchArguments, {}, 1, 1);
                computeBarrier(c.cmd);
                for (const Pass pass : {PatchPlan, PatchStart, PatchShoot}) run(pass);
                shot_ = true;
            }
            else if (!v->finishes) memory();  // (another view of the frame)
            if (v->finishes && std::exchange(shot_, false))
                for (const Pass pass : {PatchUpdate, PatchFilter}) run(pass);
        };
    });
    g.addPass("Surface Cache Gather", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        for (const RGTexture t : {v->pyramid, v->normals, v->motion, v->history}) b.read(t);
        if (in.frame->reads) in.frame->reads(b);
        b.write(lightA);
        b.write(lightB);
        b.sideEffects();  // (its rays ask the cache for places)
        return [this, v, textures, lightA, lightB, groupsX, groupsY](RGContext& c) {
            if (!v->built) return;
            const auto shared = textures(c);
            std::vector<rhi::ResourceWrite> own(shared.begin(), shared.end());
            own.push_back(rhi::textureWrite(14, rhi::ResourceType::StorageTexture, c.view(lightA), rhi::Layout::General));
            own.push_back(rhi::textureWrite(15, rhi::ResourceType::StorageTexture, c.view(lightB), rhi::Layout::General));
            dispatch(c.cmd, *v, PatchGather, own, groupsX, groupsY);
            computeBarrier(c.cmd);
        };
    });
    return true;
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
    if (!ownTree_) writes.push_back(rhi::accelerationStructureWrite(1, scene_.top()));
    writes.push_back(rhi::bufferWrite(2, ResourceType::StorageBuffer, scene_.instances()));
    writes.push_back(rhi::bufferWrite(3, ResourceType::StorageBuffer, v.lamps, v.lampsOffset, v.lampsBytes));
    writes.push_back(rhi::bufferWrite(4, ResourceType::StorageBuffer, keys_.buffer));
    writes.push_back(rhi::bufferWrite(5, ResourceType::StorageBuffer, places_.buffer));
    writes.push_back(rhi::bufferWrite(6, ResourceType::StorageBuffer, requests_.buffer));
    writes.push_back(rhi::bufferWrite(7, ResourceType::StorageBuffer, arguments_.buffer));
    writes.push_back(rhi::bufferWrite(19, ResourceType::StorageBuffer, patchData_.buffer));
    writes.push_back(rhi::bufferWrite(20, ResourceType::StorageBuffer, patchGuides_.buffer));
    writes.push_back(rhi::bufferWrite(21, ResourceType::StorageBuffer, patchWork_.buffer));
    writes.push_back(rhi::bufferWrite(22, ResourceType::StorageBuffer, patchFound_.buffer));
    writes.push_back(rhi::textureWrite(13, ResourceType::Sampler, {}, rhi::Layout::Undefined, sampler_));
    device_->updateSet(set, writes);
    const rhi::ScopedLabel label(cmd, kPassNames[pass]);
    const rhi::ResourceSet sets[3] = {v.frameSet, set, renderer_->textureTable()};
    const uint32_t offsets[2] = {static_cast<uint32_t>(v.frameOffset), 0};
    cmd.bindPipeline(rhi::BindPoint::Compute, pipelines_[pass]);
    cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(sets, 3), std::span<const uint32_t>(offsets, 2));
    if (indirect) {  // (csPatchArguments, csPatchPlan)
        const uint64_t at = pass == PatchSweep ? 36 : pass == PatchStart ? 48 : pass == PatchShoot ? 64 : pass == PatchUpdate || pass == PatchFilter ? 80 : 0;
        cmd.dispatchIndirect(arguments_.buffer, at);
    }
    else cmd.dispatch(x, y, 1);
}

// ================================================================================== what the renderer asks for

bool LiveLight::recordTracedLight(const ExtensionTraceInputs& in, RGTexture lightA, RGTexture lightB) {
    const std::shared_ptr<View> v = prepareView(in);
    if (!v) return false;
    RenderGraph& g = *in.frame->graph;
    const RGTextureDesc low = g.desc(lightA);
    set4(v->params.low, low.width, low.height, 1.0f / static_cast<float>(low.width), 1.0f / static_cast<float>(low.height));
    if (patches_) {
        v->params.trace[3] = static_cast<float>(patchQuality(*in.frame->quality).divisor);
        return scene_.complete() && recordPatches(in, v, lightA, lightB);  // (until the scene is there: screen-space GI)
    }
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

// What the camera is in, or right beside: seen from outside, the light in a car matters too.
ExtensionHome LiveLight::tracedHome(const ExtensionTraceInputs& in, uint32_t was) {
    ExtensionHome home;
    const std::shared_ptr<View> v = prepareView(in);
    if (!v) return home;
    float nearest = kHomeBeside;
    const Vec3 eye = in.frame->camera;
    for (uint32_t i = 0; i < LiveCarriers::kCount; ++i) {
        const LiveCarriers::Carrier& c = carriers_[i];
        if (c.id == 0) continue;
        const LiveParams::Carrier& p = v->params.carriers[i];
        const auto row = [&](int r) { return p.toHome[r][0] * eye.x + p.toHome[r][1] * eye.y + p.toHome[r][2] * eye.z + p.toHome[r][3]; };
        const Vec3 at{row(0), row(1), row(2)};
        const Vec3 out = at - Vec3{std::clamp(at.x, c.low.x, c.high.x), std::clamp(at.y, c.low.y, c.high.y), std::clamp(at.z, c.low.z, c.high.z)};
        const float away = std::sqrt(lengthSq(out)), counts = away - (c.id == was ? 1.0f : 0.0f);  // (last frame's stays until another is clearly nearer)
        if (away >= kHomeBeside || counts >= nearest) continue;
        nearest = counts;
        home.share = std::min(kHomeBeside - away, 1.0f);
        home.id = c.id;
        std::memcpy(home.toHome, p.toHome, sizeof(home.toHome));
        home.low = c.low;
        home.high = c.high;
    }
    return home;
}

// The light at the probes around the camera, for screen-space GI (lib/me_livememory.slang). When it begins, all probes are new, and new ones
// have their turn in every frame: `all` asks for nothing more.
bool LiveLight::recordTracedMemory(const ExtensionTraceInputs& in, RGTexture probes, RGTexture distances, bool /*all*/) {
    const std::shared_ptr<View> v = prepareView(in);
    if (!v || !scene_.complete() || !distances) return false;
    if (patches_ && !v->lit) {  // (they go with the rays of the patches, which are asked for next)
        v->probes = probes;
        v->distances = distances;
        return true;
    }
    RenderGraph& g = *in.frame->graph;
    g.addPass("Light Memory Rays", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (in.frame->reads) in.frame->reads(b);
        b.write(probes, RGUsage::StorageReadWrite);
        b.write(distances, RGUsage::StorageReadWrite);
        return [this, v, probes, distances](RGContext& c) {
            if (v->built) dispatchMemory(c, *v, probes, distances);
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
            dispatch(c.cmd, *v, patches_ ? PatchReflect : Reflect, own, (size.width + 7) / 8, (size.height + 7) / 8);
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
