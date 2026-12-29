#include "ScreenSpaceGI.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <type_traits>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;
constexpr rhi::Format kNormal = rhi::Format::RGBA16Float;  // C: oct normal, history length (+ 64 x moving-object frames), luminance moment

// Temporal accumulation and filter (shaders/ssgi.slang, docs/design/ssgi.md §5, §16): how far the history may be from
// this frame's samples around a pixel before it is counted shorter (times their noise), and how far a neighbor's
// luminance may be from the pixel's in the filter (times the luminance's noise).
constexpr float kAntiLag = 1.0f;
constexpr float kAntiLagTraced = 1.5f;  // light found with rays (ExtensionTracing)
constexpr float kLuminanceTolerance = 4.0f;
constexpr float kExposureJump = 8.0f;  // the exposure times this in one frame: the light is not followed but found anew

constexpr uint32_t kSurfaceMips = 4;  // of the image csSsgiSurfaces writes (= SSGI_SURFACE_MIPS in the shader)

// The light in the air (shaders/ssgivolume.slang): columns over the screen, and slices (= ME_GI_VOLUME_SLICES in me_lighting.slang;
// twice as many in the texture).
constexpr uint32_t kVolumeWidth = 40, kVolumeHeight = 24, kVolumeSlices = 32;
constexpr uint32_t kVolumeTileTexels = 2 * 6;  // of a tile of the picture: near and far things apart (LAYERS x TEXELS in the shader)

// Must match SsgiVolumeParams in shaders/ssgivolume.slang.
struct SsgiVolumeParams {
    float uvToView[4], size[4];
};

// The memory of light (shaders/lib/me_lightmemory.slang: ME_MEMORY_*): levels, probes of one on a side, texels of a probe's
// distances on a side; from probe to probe in the first level, m.
constexpr int32_t kMemoryLevels = 4, kMemoryHome = 3, kMemoryProbes = 16, kMemoryOcta = 8;
constexpr float kMemorySpacing = 1.0f;
constexpr float kHomeSpacing = 0.5f;    // of the last level, which rides along with a car: a seat or two from probe to probe
constexpr uint32_t kHomeStart = 4;      // frames until its probes know enough to be asked
constexpr float kHomeFade = 1.0f / 12.0f;  // how much more it counts from frame to frame
constexpr uint32_t kMemoryStart = 8;     // frames after it began in which every probe has a turn: a place just reached is lit at once
constexpr float kMemoryReach = 4096.0f;  // m from its zero: farther away it begins anew (its cells stay exact)

// Must match MELightMemory.
struct LightMemory {
    float shift[4], size[4];
    int32_t corner[kMemoryLevels][4], before[kMemoryLevels][4];
};
// Must match SsgiMemoryParams in shaders/ssgimemory.slang.
struct SsgiMemoryParams {
    LightMemory memory;
};

// Must match SsgiParams in shaders/ssgi.slang.
struct SsgiParams {
    float uvToView[4], low[4], full[4], trace[4], trace2[4], light[4], temporal[4], filter[4];
    LightMemory memory;
};
static_assert(sizeof(SsgiParams) == 18 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

}  // namespace

ScreenSpaceGI::Quality ScreenSpaceGI::qualityFor(uint32_t level) {
    Quality q;
    switch (level) {
        case 1: q = {4, 1, 6, 3, 30}; break;   // Low: quarter resolution in each axis, one direction, three filter steps
        case 2: q = {4, 1, 8, 4, 30}; break;   // Medium: more samples, four filter steps
        case 3: q = {4, 2, 8, 4, 30}; break;   // High: two directions
        default: q = {2, 2, 8, 4, 30}; break;  // Ultra: half resolution in each axis (four times the pixels)
    }
    return q;
}

bool ScreenSpaceGI::init(rhi::Device& context, ScreenEffects* effects, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    effects_ = effects;
    // placeholders of the frame set bindings while it is off (materials do not read them then)
    for (Image* img : {&black_, &white_, &noVolume_}) {
        const bool volume = img == &noVolume_;
        rhi::TextureDesc td;
        td.name = volume ? "SSGI: no volume" : img == &black_ ? "SSGI: black" : "SSGI: white";
        td.type = volume ? rhi::TextureType::Tex3D : rhi::TextureType::Tex2D;
        td.format = kHdr;
        td.width = td.height = 1;
        td.mips = td.layers = 1;
        td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
        rhi::ViewDesc vd;
        vd.type = volume ? rhi::ViewType::Tex3D : rhi::ViewType::Tex2D;
        if (!(img->image = ctx_->createTexture(td)) || !(img->view = ctx_->createView(img->image, vd))) {
            if (error) *error = "placeholders";
            return false;
        }
        const rhi::Texture handle = img->image;
        const float v = img == &white_ ? 1.0f : 0.0f;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::Clear,
                              rhi::access::TransferWrite);
            const float c[4] = {v, v, v, v};
            cmd.clearColor(handle, rhi::Layout::TransferDst, c, 0, 1, 0, 1);
            rhi::imageBarrier(cmd, handle, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                              rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::ShaderSampledRead);
        });
    }
    if (!effects_ || !frameSetLayout || !effects_->screenSetLayout()) {
        if (error) *error = "no screen-space effects";
        return false;
    }
    const rhi::ResourceSetLayout sets[2] = {frameSetLayout, effects_->screenSetLayout()};
    layout_ = ctx_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    surfaces_ = pipeline("csSsgiSurfaces");
    trace_ = pipeline("csSsgiTrace");
    temporal_ = pipeline("csSsgiTemporal");
    filter_ = pipeline("csSsgiFilter");
    stabilize_ = pipeline("csSsgiStabilize");
    if (!layout_ || !surfaces_ || !trace_ || !temporal_ || !filter_ || !stabilize_) {
        if (error) *error = "shaders (ssgi.*)";
        return false;
    }
    // (without it transparent surfaces take the light they take without GI)
    if (ctx_->caps().tier == rhi::Tier::Full) {
        ledges_ = pipeline("csSsgiLedges");
        if (!ledges_) logWarn("global illumination without the light of ledges narrower than its texels (ssgi.csSsgiLedges)");
        volumeTiles_ = pipeline("csSsgiVolumeTiles", "ssgivolume");
        volumeReduce_ = pipeline("csSsgiVolumeReduce", "ssgivolume");
        volume_ = pipeline("csSsgiVolume", "ssgivolume");
        if (!volumeTiles_ || !volumeReduce_ || !volume_) logWarn("the light of global illumination for transparent surfaces is unavailable (ssgivolume.*)");
        forget_ = pipeline("csSsgiMemoryForget", "ssgimemory");
        if (!forget_) logWarn("screen-space global illumination without the light around the camera that rays find (ssgimemory.*)");
    }
    ready_ = true;
    return true;
}

rhi::Pipeline ScreenSpaceGI::pipeline(const char* entry, const char* file) {
    const rhi::ShaderModule m = effects_ ? effects_->shaderModule(std::string(file) + "." + entry) : rhi::ShaderModule{};
    if (!m || !layout_) return {};
    return ctx_->createComputePipeline(rhi::ComputePipelineDesc{m, entry, layout_});
}

void ScreenSpaceGI::destroy(Image& image) {
    if (!image.image) return;
    const Image old = image;
    image = Image{};
    for (rhi::TextureView mip : old.mips)
        if (mip) ctx_->destroyView(mip);
    if (old.view) ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

void ScreenSpaceGI::destroyTarget(TargetState& t) {
    for (int i = 0; i < 2; ++i) {
        destroy(t.historyA[i]);
        destroy(t.historyB[i]);
        destroy(t.historyC[i]);
        destroy(t.finalA[i]);
        destroy(t.finalB[i]);
    }
    destroy(t.ledges);
    destroy(t.surfaces);
    destroy(t.volume);
    for (Image& tiles : t.volumeTiles) destroy(tiles);
    destroy(t.probes);
    destroy(t.distances);
}

void ScreenSpaceGI::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void ScreenSpaceGI::shutdown() {
    if (!ctx_) return;
    for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    for (rhi::Pipeline* p : {&surfaces_, &trace_, &temporal_, &filter_, &stabilize_, &ledges_, &volumeTiles_, &volumeReduce_, &volume_, &forget_})
        if (*p) {
            ctx_->destroyPipeline(*p);
            *p = {};
        }
    leanTrace_.destroy(*ctx_);
    if (layout_) ctx_->destroyPipelineLayout(layout_);
    layout_ = {};
    destroy(black_);
    destroy(white_);
    destroy(noVolume_);
    ready_ = false;
    effects_ = nullptr;
    ctx_ = nullptr;
}

bool ScreenSpaceGI::ensure(Image& image, const char* name, uint32_t width, uint32_t height, rhi::Format format, rhi::VisualizeHint visualize, uint32_t mips,
                           uint32_t depth) {
    if (image.image && image.width == width && image.height == height && image.format == format) return true;
    destroy(image);
    rhi::TextureDesc td;
    td.format = format;
    td.width = width;
    td.height = height;
    td.depth = depth;
    td.type = depth > 1 ? rhi::TextureType::Tex3D : rhi::TextureType::Tex2D;
    td.mips = mips;
    td.layers = 1;
    td.usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
    td.name = name;
    td.visualize = visualize;
    if (!(image.image = ctx_->createTexture(td))) return false;
    rhi::ViewDesc vd;
    vd.type = depth > 1 ? rhi::ViewType::Tex3D : rhi::ViewType::Tex2D;
    vd.format = format;
    vd.mipCount = mips;
    if (!(image.view = ctx_->createView(image.image, vd))) return false;
    vd.mipCount = 1;
    for (uint32_t m = 0; mips > 1 && m < mips; ++m) {
        vd.baseMip = m;
        if (!(image.mips[m] = ctx_->createView(image.image, vd))) return false;
    }
    image.mipCount = mips;
    image.width = width;
    image.height = height;
    image.format = format;
    image.valid = false;
    return true;
}

RGTexture ScreenSpaceGI::import(RenderGraph& g, const char* name, Image& image, bool keep) {
    RGImportedTexture s;
    s.image = image.image;
    s.view = image.view;
    s.layout = keep && image.valid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    s.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    s.finalLayout = rhi::Layout::ShaderReadOnly;
    s.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    return g.importTexture(name, {image.width, image.height, image.format, 1, image.mipCount}, s);
}

rhi::TextureView ScreenSpaceGI::lightView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.active ? it->second.finalA[it->second.current].view : black_.view;
}

rhi::TextureView ScreenSpaceGI::chromaView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.active ? it->second.finalB[it->second.current].view : white_.view;
}

rhi::TextureView ScreenSpaceGI::normalView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.active ? it->second.historyC[it->second.current].view : black_.view;
}

rhi::TextureView ScreenSpaceGI::ledgeView(uint32_t target) const {
    auto it = targets_.find(target);
    return frameLedges_ && it != targets_.end() ? it->second.ledges.view : black_.view;
}

rhi::TextureView ScreenSpaceGI::volumeView(uint32_t target) const {
    auto it = targets_.find(target);
    return frameVolume_ && it != targets_.end() ? it->second.volume.view : noVolume_.view;
}

rhi::TextureView ScreenSpaceGI::memoryDistancesView(uint32_t target) const {
    auto it = targets_.find(target);
    return frameDistances_ && it != targets_.end() ? it->second.distances.view : noVolume_.view;
}

rhi::TextureView ScreenSpaceGI::memoryView(uint32_t target) const {
    auto it = targets_.find(target);
    return frameMemory_ && it != targets_.end() ? it->second.probes.view : noVolume_.view;
}

void ScreenSpaceGI::beginView() {
    std::memset(memoryData_, 0, sizeof(memoryData_));
    frameLight_ = frameChroma_ = frameNormal_ = frameLedges_ = frameVolume_ = frameMemory_ = frameDistances_ = {};
    std::memset(frameData_, 0, sizeof(frameData_));
}

bool ScreenSpaceGI::record(const Inputs& in) {
    beginView();
    if (!ready_ || !in.graph || !in.env) return false;
    TargetState& t = targets_[in.target];
    const bool wasActive = t.active;
    t.active = false;
    const ScreenSpaceGISettings& s = in.env->ssgi;
    if ((!in.traced && in.quality == 0) || !in.pyramid || !in.normals || !in.motion || !in.frameSet || !in.frameOffset) {
        if (wasActive) {  // off: forget the history (a fresh start when it comes back)
            for (int i = 0; i < 2; ++i) t.historyA[i].valid = t.historyB[i].valid = t.historyC[i].valid = false;
        }
        return false;
    }
    ME_PROFILE_SCOPE("Render: screen-space GI");
    RenderGraph& g = *in.graph;
    RGGroup group(g, "SSGI");
    Quality q = qualityFor(in.quality ? in.quality : 3u);
    if (in.traced) {
        q.divisor = std::clamp(in.traced->divisor, 1u, 8u);
        q.filterPasses = std::clamp(in.traced->filterPasses, 1u, kMaxFilterPasses);
        q.maxHistory = std::clamp(in.traced->maxHistory, 1u, 63u);  // (its image has 6 bits for them)
    }
    const RGTextureDesc full = g.desc(in.pyramid);
    const uint32_t lw = std::max(1u, (full.width + q.divisor - 1) / q.divisor), lh = std::max(1u, (full.height + q.divisor - 1) / q.divisor);
    const uint32_t cur = t.current ^ 1u, prev = t.current;
    bool reset = in.reset || !wasActive || !t.historyA[prev].valid || t.historyA[prev].width != lw || t.historyA[prev].height != lh;
    {
        Image* const sh[] = {&t.historyA[0], &t.historyA[1], &t.historyB[0], &t.historyB[1], &t.finalA[0], &t.finalA[1], &t.finalB[0], &t.finalB[1]};
        const char* const names[] = {"SSGI History A0", "SSGI History A1", "SSGI History B0", "SSGI History B1", "SSGI A0", "SSGI A1", "SSGI B0", "SSGI B1"};
        for (size_t i = 0; i < std::size(sh); ++i)
            if (!ensure(*sh[i], names[i], lw, lh, kHdr, rhi::VisualizeHint::ShYCoCg)) return false;
    }
    // (twice as wide: the right half is the accumulation's own, what it watches to notice that the light changed)
    for (Image* img : {&t.historyC[0], &t.historyC[1]})
        if (!ensure(*img, img == &t.historyC[0] ? "SSGI History C0" : "SSGI History C1", lw * 2, lh, kNormal, rhi::VisualizeHint::None)) return false;
    // (rays took over from the screen, or gave up: in a dark hall the screen's guess was hundreds of times too bright)
    reset = reset || t.changed || !t.historyA[prev].valid;
    // An exposure many times another from one frame to the next is another light (noon turned into night by a menu): last frame's light in
    // this frame's units would be thousands of times too bright, and fade for seconds.
    if (t.exposure > 0.0f && (in.preExposure > t.exposure * kExposureJump || in.preExposure * kExposureJump < t.exposure)) reset = true;

    // The same without a jump of the exposure (it follows the light slowly): the sun many times brighter or darker than a frame ago. The
    // last picture would hand the old light on from bounce to bounce, and the exposure would brighten what is left of it.
    bool otherLight = false;
    if (in.lighting) {
        const SceneLighting& l = *in.lighting;
        const float sun = l.sunIntensity * (l.sunColor[0] + l.sunColor[1] + l.sunColor[2]), before = t.sun;
        otherLight = before >= 0.0f && std::max(sun, before) > kExposureJump * std::max(std::min(sun, before), 1e-3f);
        t.sun = sun;
        reset = reset || (otherLight && !in.traced);  // (rays that go through the scene find the new light themselves)
    }

    // last frame's color history: only one made with the depth in alpha and the mips (made with SSGI on)
    const RGTexture history = effects_->colorHistoryHasMips(in.target) ? effects_->colorHistory(g, in.target) : RGTexture{};
    const float historyExposure = effects_->colorHistoryExposure(in.target);
    const float historyRatio = history && historyExposure > 0.0f && !in.reset && (!otherLight || in.traced) ? in.preExposure / historyExposure : 0.0f;

    // parameters: trace + temporal, then one block per filter step (its a-trous step)
    SsgiParams p{};
    ScreenEffects::uvToView(in.invProj, p.uvToView);
    set4(p.low, static_cast<float>(lw), static_cast<float>(lh), 1.0f / static_cast<float>(lw), 1.0f / static_cast<float>(lh));
    set4(p.full, static_cast<float>(full.width), static_cast<float>(full.height), 1.0f / static_cast<float>(full.width),
         1.0f / static_cast<float>(full.height));
    const float maxRadiusPx = 256.0f * static_cast<float>(full.height) / 1080.0f;
    set4(p.trace, std::clamp(s.radius, 0.25f, 50.0f), std::clamp(s.thickness, 0.01f, 10.0f), maxRadiusPx, static_cast<float>(q.steps));
    set4(p.trace2, static_cast<float>(q.slices), static_cast<float>(t.frame++ % 1024), historyRatio, static_cast<float>(std::max(in.pyramidMips, 1u)));
    set4(p.light, std::clamp(s.bounce, 0.0f, 1.0f), std::max(s.fallbackIntensity, 0.0f), static_cast<float>(q.divisor),
         static_cast<float>(std::max(in.pyramidMips, 1u)));
    const float growth = in.traced ? 0.25f : 1.0f;
    set4(p.temporal, static_cast<float>(q.maxHistory), reset ? 1.0f : 0.0f, in.traced ? kAntiLagTraced : kAntiLag, static_cast<float>(in.debug));
    // the history's pre-exposure against this frame's (the accumulated light is in the
    // units of the frame it was made in)
    set4(p.filter, growth, in.traced ? std::max(in.traced->brightSample, 0.0f) : 4.0f, 0.0f, !reset && t.exposure > 0.0f ? in.preExposure / t.exposure : 1.0f);
    t.exposure = in.preExposure;
    const bool remembers = (!in.traced || in.traced->memory) && placeMemory(in, t, in.reset || !wasActive || otherLight, &p.memory);
    rhi::Buffer ub[1 + kMaxFilterPasses];
    uint64_t uo[1 + kMaxFilterPasses];
    if (!effects_->uploadParams(in.frameIndex, &p, sizeof(p), ub[0], uo[0])) return false;
    for (uint32_t i = 0; i < q.filterPasses; ++i) {
        SsgiParams f = p;
        set4(f.filter, static_cast<float>(1u << i), kLuminanceTolerance, static_cast<float>(in.debug));
        if (!effects_->uploadParams(in.frameIndex, &f, sizeof(f), ub[1 + i], uo[1 + i])) return false;
    }

    const RGTexture rawA = g.createTexture("SSGI Raw A", {lw, lh, kHdr});
    const RGTexture rawB = g.createTexture("SSGI Raw B", {lw, lh, kHdr});
    const RGTexture histA = reset ? RGTexture{} : import(g, "SSGI History A", t.historyA[prev], true);
    const RGTexture histB = reset ? RGTexture{} : import(g, "SSGI History B", t.historyB[prev], true);
    const RGTexture histC = reset ? RGTexture{} : import(g, "SSGI History C", t.historyC[prev], true);
    const RGTexture accA = import(g, "SSGI Accumulated A", t.historyA[cur], false);
    const RGTexture accB = import(g, "SSGI Accumulated B", t.historyB[cur], false);
    const RGTexture accC = import(g, "SSGI Accumulated C", t.historyC[cur], false);
    const RGTexture lastA = reset ? RGTexture{} : import(g, "SSGI Last A", t.finalA[prev], true);
    const RGTexture lastB = reset ? RGTexture{} : import(g, "SSGI Last B", t.finalB[prev], true);
    const RGTexture outA = import(g, "SSGI A", t.finalA[cur], false);
    const RGTexture outB = import(g, "SSGI B", t.finalB[cur], false);

    ScreenEffects* fx = effects_;
    const rhi::PipelineLayout layout = layout_;
    const rhi::ResourceSet* frameSet = in.frameSet;
    const size_t* frameOffset = in.frameOffset;
    const uint32_t frameIndex = in.frameIndex;
    auto dispatch = [fx, layout, frameSet, frameOffset, frameIndex](RGContext& c, rhi::Pipeline pipeline, const ScreenEffects::ScreenBindings& b, uint32_t width,
                                                                        uint32_t height) {
        const rhi::ResourceSet set = fx->screenSet(frameIndex, b);
        if (!set || !*frameSet || !pipeline) return;
        const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
        const rhi::ResourceSet sets[2] = {*frameSet, set};
        c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
        c.cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
        c.cmd.dispatch((width + 7) / 8, (height + 7) / 8, 1);
    };
    auto params = [&](uint32_t i) {
        ScreenEffects::ScreenBindings b;
        b.uniform = ub[i];
        b.uniformOffset = uo[i];
        b.uniformSize = sizeof(SsgiParams);
        return b;
    };
    const RGTexture pyramid = in.pyramid, normals = in.normals, motion = in.motion, lights = in.surfaceLights;
    const rhi::TextureView noLights = in.noSurfaceLights;
    const rhi::Pipeline tracePipe = effects_->postProcess()->lean(leanTrace_, trace_, "ssgi.csSsgiTrace", [&](uint32_t without, rhi::PipelineMode mode) {
        rhi::ComputePipelineDesc d{effects_->shaderModule("ssgi.csSsgiTrace", without), "csSsgiTrace", layout_, "SSGI trace (lean)"};
        d.mode = mode;
        return d.shader ? ctx_->createComputePipeline(d) : rhi::Pipeline{};
    });
    const rhi::Pipeline temporalPipe = temporal_, filterPipe = filter_;
    const auto reads = in.reads;

    const ScreenEffects::ScreenBindings traceParams = params(0);
    // For what shines through leaves and curtains: the light on their front is that of the rays. Its own rays are asked for first, so that
    // both can run side by side.
    const bool rememberFirst = in.traced && in.trace && remembers;
    if (rememberFirst) recordMemory(in, t, &p.memory);
    const bool traced = in.traced && in.trace && in.trace(rawA, rawB);
    t.changed = traced != t.traced;
    t.traced = traced;
    if (traced && remembers) memoryData_[7] = 1.0f;
    if (!traced) {
        // --- what the trace asks about the surfaces it finds (half resolution; at least 8 pixels: all of its mips exist)
        const uint32_t sw = std::max(full.width >> 1, 8u), sh = std::max(full.height >> 1, 8u);
        static_assert(kSurfaceMips == std::extent_v<decltype(Image::mips)>);
        if (!ensure(t.surfaces, "SSGI Surfaces", sw, sh, rhi::Format::RGBA16Uint, rhi::VisualizeHint::None, kSurfaceMips)) return false;
        const RGTexture surfaces = import(g, "SSGI Surfaces", t.surfaces, false);
        const std::array<rhi::TextureView, kSurfaceMips> surfaceMips = std::to_array(t.surfaces.mips);
        const rhi::Pipeline surfacesPipe = surfaces_;
        g.addPass("SSGI Surfaces", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            b.read(pyramid);
            b.read(normals);
            b.read(motion);  // (samples on moving objects: their last position, and the pixel's history kept short)
            if (history) b.read(history);
            if (lights) b.read(lights);
            b.write(surfaces, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                ScreenEffects::ScreenBindings sb = traceParams;
                sb.textures[0] = c.view(pyramid);
                sb.textures[1] = c.view(normals);
                sb.textures[2] = history ? c.view(history) : rhi::TextureView{};
                sb.textures[3] = lights ? c.view(lights) : noLights;
                sb.textures[7] = c.view(motion);
                for (uint32_t m = 0; m < kSurfaceMips; ++m) sb.storage[m] = surfaceMips[m];
                dispatch(c, surfacesPipe, sb, sw, sh);
            };
        });
        if (rememberFirst) {}
        else if (remembers) recordMemory(in, t, &p.memory);
        else if (in.traceMemory) in.traceMemory({}, {}, false);  // (the rays get to know the scene)
        const RGTexture memory = frameMemory_, memoryDistances = frameDistances_;
        const rhi::TextureView noMemory = noVolume_.view;
        const bool full3D = ctx_->caps().tier == rhi::Tier::Full;
        // --- trace
        g.addPass("SSGI Trace", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            b.read(pyramid);
            b.read(normals);
            b.read(surfaces);
            if (history) b.read(history);
            if (lights) b.read(lights);
            if (memory) {
                b.read(memory);
                b.read(memoryDistances);
            }
            if (histB) b.read(histB);  // (how open the view was, for directions the screen does not show)
            b.write(rawA, RGUsage::StorageWrite);
            b.write(rawB, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                ScreenEffects::ScreenBindings sb = traceParams;
                sb.textures[0] = c.view(pyramid);
                sb.textures[1] = c.view(normals);
                sb.textures[2] = history ? c.view(history) : rhi::TextureView{};
                sb.textures[3] = lights ? c.view(lights) : noLights;
                sb.textures[4] = c.view(surfaces);
                sb.textures[5] = histB ? c.view(histB) : rhi::TextureView{};
                if (full3D) {
                    sb.textures[6] = memory ? c.view(memory) : noMemory;
                    sb.textures[7] = memory ? c.view(memoryDistances) : noMemory;
                }
                sb.storage[0] = c.view(rawA);
                sb.storage[1] = c.view(rawB);
                dispatch(c, tracePipe, sb, lw, lh);
            };
        });
    }
    // --- temporal accumulation
    g.addPass("SSGI Temporal", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(pyramid);
        b.read(normals);
        b.read(motion);
        b.read(rawA);
        b.read(rawB);
        if (histA) {
            b.read(histA);
            b.read(histB);
            b.read(histC);
        }
        b.write(accA, RGUsage::StorageWrite);
        b.write(accB, RGUsage::StorageWrite);
        b.write(accC, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenEffects::ScreenBindings sb = traceParams;
            sb.textures[0] = c.view(pyramid);
            sb.textures[1] = c.view(normals);
            sb.textures[2] = c.view(rawA);
            sb.textures[3] = c.view(rawB);
            sb.textures[4] = histA ? c.view(histA) : rhi::TextureView{};
            sb.textures[5] = histB ? c.view(histB) : rhi::TextureView{};
            sb.textures[6] = histC ? c.view(histC) : rhi::TextureView{};
            sb.textures[7] = c.view(motion);
            sb.storage[0] = c.view(accA);
            sb.storage[1] = c.view(accB);
            sb.storage[2] = c.view(accC);
            dispatch(c, temporalPipe, sb, lw, lh);
        };
    });
    // --- spatial filter
    RGTexture srcA = accA, srcB = accB;
    const uint32_t passes = q.filterPasses;
    for (uint32_t i = 0; i < passes; ++i) {
        const RGTexture dstA = g.createTexture("SSGI Filter A", {lw, lh, kHdr});
        const RGTexture dstB = g.createTexture("SSGI Filter B", {lw, lh, kHdr});
        const ScreenEffects::ScreenBindings filterParams = params(1 + i);
        const RGTexture a = srcA, bb = srcB;
        g.addPass("SSGI Filter", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            b.read(a);
            b.read(bb);
            b.read(accC);
            b.write(dstA, RGUsage::StorageWrite);
            b.write(dstB, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                ScreenEffects::ScreenBindings sb = filterParams;
                sb.textures[2] = c.view(a);
                sb.textures[3] = c.view(bb);
                sb.textures[4] = c.view(accC);
                sb.storage[0] = c.view(dstA);
                sb.storage[1] = c.view(dstB);
                dispatch(c, filterPipe, sb, lw, lh);
            };
        });
        srcA = dstA;
        srcB = dstB;
    }
    // --- the result, steady from frame to frame
    const rhi::Pipeline stabilizePipe = stabilize_;
    g.addPass("SSGI Stabilize", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(srcA);
        b.read(srcB);
        b.read(accC);
        b.read(motion);
        if (lastA) {
            b.read(lastA);
            b.read(lastB);
        }
        if (histC) b.read(histC);
        b.write(outA, RGUsage::StorageWrite);
        b.write(outB, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            ScreenEffects::ScreenBindings sb = traceParams;
            sb.textures[0] = histC ? c.view(histC) : rhi::TextureView{};
            sb.textures[2] = c.view(srcA);
            sb.textures[3] = c.view(srcB);
            sb.textures[4] = c.view(accC);
            sb.textures[5] = lastA ? c.view(lastA) : rhi::TextureView{};
            sb.textures[6] = lastB ? c.view(lastB) : rhi::TextureView{};
            sb.textures[7] = c.view(motion);
            sb.storage[0] = c.view(outA);
            sb.storage[1] = c.view(outB);
            dispatch(c, stabilizePipe, sb, lw, lh);
        };
    });
    // --- the light of what is narrower than a texel (the pass reads the result through the frame set)
    if (ledges_ && q.divisor > 1 && ensure(t.ledges, "SSGI Ledges", lw * 3, lh, kHdr, rhi::VisualizeHint::None)) {
        const RGTexture ledges = import(g, "SSGI Ledges", t.ledges, false);
        const rhi::Pipeline ledgesPipe = ledges_;
        g.addPass("SSGI Ledges", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (reads) reads(b);
            b.read(pyramid);
            b.read(normals);
            b.read(outA);
            b.read(outB);
            b.read(accC);
            b.write(ledges, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                ScreenEffects::ScreenBindings sb = traceParams;
                sb.textures[0] = c.view(pyramid);
                sb.textures[1] = c.view(normals);
                sb.storage[0] = c.view(ledges);
                dispatch(c, ledgesPipe, sb, lw, lh);
            };
        });
        frameLedges_ = ledges;
    }
    for (Image* img : {&t.historyA[cur], &t.historyB[cur], &t.historyC[cur], &t.finalA[cur], &t.finalB[cur]}) img->valid = true;
    t.current = cur;
    t.active = true;
    frameLight_ = outA;
    frameChroma_ = outB;
    frameNormal_ = accC;
    set4(frameData_, 1.0f, std::max(in.traced ? in.traced->intensity : s.intensity, 0.0f), static_cast<float>(lw), static_cast<float>(lh));
    return true;
}

bool ScreenSpaceGI::placeMemory(const Inputs& in, TargetState& t, bool reset, void* out) {
    // From the moment the rays know the whole scene. (Not complete again for a while, because something new was loaded: it stays.)
    MemoryState& m = t.memory;
    m.ready = forget_ && in.lighting && in.traceMemory && (in.memoryReady || m.ready);
    if (!m.ready) {
        m.placed = false;
        return false;
    }
    constexpr uint32_t probes = kMemoryProbes, levels = kMemoryLevels;
    if (!ensure(t.probes, "Light Memory Probes", probes, probes, kHdr, rhi::VisualizeHint::None, 1, probes * levels * 3)) return false;
    if (!ensure(t.distances, "Light Memory Distances", probes * kMemoryOcta, probes * kMemoryOcta, kHdr, rhi::VisualizeHint::None, 1,
                probes * levels * 2)) return false;  // (the second half: what the turns of a probe found, csLiveMemory's own)
    LightMemory p{};
    bool clear = reset || !m.placed || !t.probes.valid || !t.distances.valid;
    Vec3 shift = in.origin - m.origin;
    if (clear || lengthSq(shift + in.camera) > kMemoryReach * kMemoryReach) {
        m.origin = in.origin;
        shift = {};
        clear = true;
    }
    m.placed = true;
    m.frames = clear ? 1 : std::min(m.frames + 1, 1000u);
    // the light that was found is that of its time: as far as the sun and the sky are others now, it is forgotten
    const SceneLighting& l = *in.lighting;
    const float now[7] = {l.sunDirection.x, l.sunDirection.y, l.sunDirection.z, l.sunIntensity * (l.sunColor[0] + l.sunColor[1] + l.sunColor[2]),
                          l.ambientIntensity, 0.0f, 0.0f};
    float forget = 0.0f;
    if (!clear) {
        const Vec3 turned = Vec3{now[0], now[1], now[2]} - Vec3{m.light[0], m.light[1], m.light[2]};
        const auto other = [](float a, float b) { return std::abs(a - b) / std::max({std::abs(a), std::abs(b), 1e-3f}); };
        if (now[3] > 0.0f || m.light[3] > 0.0f) forget += std::sqrt(lengthSq(turned)) * 10.0f + other(now[3], m.light[3]);
        forget = std::clamp(forget + other(now[4], m.light[4]), 0.0f, 1.0f);
    }
    std::copy_n(now, 7, m.light);
    set4(p.shift, shift.x, shift.y, shift.z, 1.0f);
    set4(p.size, kMemorySpacing, 0.0f, clear ? 1.0f : 0.0f, forget);
    const Vec3 eye = shift + in.camera;
    for (int32_t i = 0; i < kMemoryHome; ++i) {
        const float probe = kMemorySpacing * static_cast<float>(1 << i);
        const float at[3] = {eye.x, eye.y, eye.z};
        for (int k = 0; k < 3; ++k) {
            p.corner[i][k] = static_cast<int32_t>(std::floor(at[k] / probe + 0.5f)) - kMemoryProbes / 2;
            p.before[i][k] = clear ? p.corner[i][k] : m.corner[i][k];
            m.corner[i][k] = p.corner[i][k];
        }
    }
    // the level that rides along
    const ExtensionHome home = in.findHome ? in.findHome(m.home) : ExtensionHome{};
    float* rides = memoryData_ + 16;  // MEFrame::lightMemoryHome
    if (home.id == 0) m.home = 0;
    else {
        const bool other = clear || home.id != m.home;
        if (other) {
            m.homeFrames = 0;
            m.homeShare = 0.0f;
        }
        m.home = home.id;
        ++m.homeFrames;
        m.homeShare = std::clamp(m.homeShare + (m.homeFrames > kHomeStart ? kHomeFade : 0.0f), 0.0f, 1.0f);
        int32_t(&corner)[4] = p.corner[kMemoryHome];
        for (int k = 0; k < 3; ++k) {
            const float* row = home.toHome[k];
            const float at = row[0] * in.camera.x + row[1] * in.camera.y + row[2] * in.camera.z + row[3];
            corner[k] = static_cast<int32_t>(std::floor(at / kHomeSpacing + 0.5f)) - kMemoryProbes / 2;
            p.before[kMemoryHome][k] = other ? corner[k] + kMemoryProbes : m.corner[kMemoryHome][k];  // (another one: nothing of it is known)
            m.corner[kMemoryHome][k] = corner[k];
            set4(rides + 4 * k, row[0], row[1], row[2], row[3]);
        }
        set4(rides + 12, home.low.x, home.low.y, home.low.z, m.homeShare * home.share);
        set4(rides + 16, home.high.x, home.high.y, home.high.z, kHomeSpacing);
        set4(rides + 20, static_cast<float>(corner[0]), static_cast<float>(corner[1]), static_cast<float>(corner[2]));
    }
    std::memcpy(out, &p, sizeof(p));
    set4(memoryData_, shift.x, shift.y, shift.z, kMemorySpacing);
    for (int32_t i = 0; i < kMemoryHome; ++i)
        set4(memoryData_ + 4 + 4 * i, static_cast<float>(p.corner[i][0]), static_cast<float>(p.corner[i][1]), static_cast<float>(p.corner[i][2]));
    return true;
}

void ScreenSpaceGI::recordMemory(const Inputs& in, TargetState& t, const void* placed) {
    RenderGraph& g = *in.graph;
    SsgiMemoryParams p{};
    std::memcpy(&p.memory, placed, sizeof(p.memory));
    ScreenEffects::ScreenBindings sb;
    sb.uniformSize = sizeof(p);
    if (!effects_->uploadParams(in.frameIndex, &p, sizeof(p), sb.uniform, sb.uniformOffset)) return;
    RGGroup group(g, "Light Memory");
    const RGTexture probes = import(g, "Light Memory Probes", t.probes, true), distances = import(g, "Light Memory Distances", t.distances, true);
    g.addPass("Light Memory Forget", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (in.reads) in.reads(b);
        b.write(probes, RGUsage::StorageReadWrite);
        return [=, fx = effects_, layout = layout_, pipeline = forget_, frameSet = in.frameSet, frameOffset = in.frameOffset, frameIndex = in.frameIndex](RGContext& c) {
            ScreenEffects::ScreenBindings bindings = sb;
            bindings.storage[0] = c.view(probes);
            const rhi::ResourceSet set = fx->screenSet(frameIndex, bindings);
            if (!set || !*frameSet) return;
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            const rhi::ResourceSet sets[2] = {*frameSet, set};
            c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.dispatch(kMemoryProbes / 4, kMemoryProbes / 4, kMemoryProbes / 4 * kMemoryLevels);
        };
    });
    in.traceMemory(probes, distances, t.memory.frames <= kMemoryStart);
    t.probes.valid = t.distances.valid = true;
    frameMemory_ = probes;
    frameDistances_ = distances;
}

bool ScreenSpaceGI::recordVolume(const VolumeInputs& in) {
    if (!volumeTiles_ || !volumeReduce_ || !volume_ || !in.graph || !in.picture || !frameLight_ || !in.frameSet || !in.frameOffset) return false;
    ME_PROFILE_SCOPE("Render: GI in the air");
    RenderGraph& g = *in.graph;
    TargetState& t = targets_[in.target];
    if (!ensure(t.volume, "GI Volume", kVolumeWidth, kVolumeHeight, kHdr, rhi::VisualizeHint::None, 1, 2 * kVolumeSlices)) return false;
    for (uint32_t level = 0; level < kVolumeLevels; ++level)
        if (!ensure(t.volumeTiles[level], "GI Volume Tiles", kVolumeWidth >> level, kVolumeHeight >> level, kHdr, rhi::VisualizeHint::None, 1, kVolumeTileTexels))
            return false;
    SsgiVolumeParams p{};
    ScreenEffects::uvToView(in.invProj, p.uvToView);
    // the picture's mip whose texels are as large as the gaps between the 16 x 16 places looked up in a tile; a tile's solid angle in the middle
    const float texels = static_cast<float>(g.desc(in.picture).height) / (16.0f * kVolumeHeight);
    set4(p.size, kVolumeWidth, kVolumeHeight, std::clamp(std::log2(std::max(texels, 1.0f)), 0.0f, static_cast<float>(std::max(in.pictureMips, 1u) - 1)),
         std::abs(2.0f * p.uvToView[0] / kVolumeWidth * 2.0f * p.uvToView[1] / kVolumeHeight));
    ScreenEffects::ScreenBindings sb;
    sb.uniformSize = sizeof(p);
    if (!effects_->uploadParams(in.frameIndex, &p, sizeof(p), sb.uniform, sb.uniformOffset)) return false;

    RGGroup group(g, "GI Volume");
    using Pictures = std::array<RGTexture, 8>;  // bindings 1 to 8
    auto pass = [&](const char* name, rhi::Pipeline pipeline, const Pictures& textures, RGTexture out, uint32_t gx, uint32_t gy) {
        g.addPass(name, RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            if (in.reads) in.reads(b);
            for (const RGTexture& texture : textures)
                if (texture) b.read(texture);
            b.write(out, RGUsage::StorageWrite);
            return [sb, fx = effects_, layout = layout_, pipeline, textures, out, gx, gy, frameSet = in.frameSet, frameOffset = in.frameOffset,
                    frameIndex = in.frameIndex](RGContext& c) {
                ScreenEffects::ScreenBindings bindings = sb;
                for (size_t i = 0; i < textures.size(); ++i)
                    if (textures[i]) bindings.textures[i] = c.view(textures[i]);
                bindings.storage[0] = c.view(out);
                const rhi::ResourceSet set = fx->screenSet(frameIndex, bindings);
                if (!set || !*frameSet) return;
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                const rhi::ResourceSet sets[2] = {*frameSet, set};
                c.cmd.bindPipeline(rhi::BindPoint::Compute, pipeline);
                c.cmd.bindSets(rhi::BindPoint::Compute, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                c.cmd.dispatch(gx, gy, 1);
            };
        });
    };
    RGTexture tiles[kVolumeLevels];
    for (uint32_t level = 0; level < kVolumeLevels; ++level) {
        tiles[level] = import(g, "GI Volume Tiles", t.volumeTiles[level], false);
        const uint32_t width = kVolumeWidth >> level, height = kVolumeHeight >> level;
        if (level == 0)
            pass("GI Volume Tiles", volumeTiles_, Pictures{frameLight_, frameChroma_, frameNormal_, in.picture}, tiles[0], width, height);
        else
            pass("GI Volume Tiles", volumeReduce_, Pictures{RGTexture{}, RGTexture{}, RGTexture{}, RGTexture{}, tiles[level - 1]}, tiles[level], (width + 3) / 4, (height + 3) / 4);
    }
    frameVolume_ = import(g, "GI Volume", t.volume, false);
    pass("GI Volume", volume_, Pictures{RGTexture{}, RGTexture{}, RGTexture{}, RGTexture{}, tiles[0], tiles[1], tiles[2], tiles[3]}, frameVolume_, kVolumeWidth, kVolumeHeight);
    frameData_[0] = 2.0f;
    return true;
}

}  // namespace me::render
