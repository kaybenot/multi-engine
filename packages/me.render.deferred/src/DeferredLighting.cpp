// The deferred lighting path (docs/design/deferred-rendering.md). Per view:
//   "G-Buffer"          the lit opaque items (LightingPathFrame::drawGBuffer: every shader's psGBuffer) into three
//                       color targets and the camera depth. With screen-space effects it takes the place of the depth
//                       prepass for these items: the effects read its normals and depth
//   "Deferred Lighting" where the Universal Render Pipeline's opaque pass would begin, a full-screen triangle into the
//                       camera color: shaders/deferred.slang reads the G-buffer and the depth and lights every covered
//                       pixel with meShadeLit() through the camera's frame set; with MSAA every surface of a pixel once.
//                       Leaves in view: a second triangle in the same pass lights them (shaders/deferredleaves.slang)
// The renderer then draws its forward opaque items over the result, then the sky, fog, transparent objects and
// post-processing as without this path.
#include "DeferredLighting.h"

#include <array>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/render/SceneRenderer.h"
#include "me/render/deferred/GBuffer.h"

namespace me::render::deferred {
namespace {

constexpr uint32_t kSetsPerPool = 16;
constexpr uint32_t kGBufferBindings = 5;  // three targets, the depth, the objects' light records (set 1 of shaders/deferred.slang)

std::vector<uint32_t> readShader(const std::string& path, std::string* error) {
    auto file = vfs::open(path);  // loose, or in a game build's shader package
    if (!file || file->size() == 0) {
        if (error) *error = "shader not found: " + path;
        return {};
    }
    const size_t size = static_cast<size_t>(file->size());
    std::vector<uint32_t> words((size + 3) / 4, 0u);  // SPIR-V words, or WGSL text padded to whole words
    file->read(0, words.data(), size);
    return words;
}

class DeferredLighting final : public LightingPath {
public:
    bool init(SceneRenderer&, const LightingPathInit& in, std::string* error) override {
        if (!in.device || !in.frameSetLayout) {
            if (error) *error = "no device";
            return false;
        }
        device_ = in.device;
        lean_ = in.lean;
        rhi::Device& device = *device_;
        const std::string suffix = rhi::shaderFileSuffix(device.caps());
        for (size_t i = 0; i < kKinds; ++i) {
            const Entries& e = kEntries[i % 2];
            const std::string vsName = std::string("deferred.") + e.vs, psName = (i < 2 ? "deferred." : "deferredleaves.") + std::string(e.ps);
            const std::vector<uint32_t> vs = readShader(in.shaderDirectory + "/" + vsName + suffix, error);
            const std::vector<uint32_t> ps = readShader(in.shaderDirectory + "/" + psName + suffix, error);
            if (vs.empty() || ps.empty()) return false;
            stages_[i].vs = device.createShader({vs, {}}, vsName.c_str());
            stages_[i].ps = device.createShader({ps, {}}, psName.c_str());
            stages_[i].features = shaderFeatures(ps);
            stages_[i].code = ps;
        }
        rhi::SamplerDesc point;
        point.magFilter = point.minFilter = rhi::Filter::Nearest;
        point.mipmapMode = rhi::MipmapMode::Nearest;
        point.addressU = point.addressV = point.addressW = rhi::AddressMode::ClampToEdge;
        sampler_ = device.createSampler(point);
        rhi::ResourceBinding b[kGBufferBindings]{};
        for (uint32_t i = 0; i < kGBufferBindings; ++i) b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, {}};
        setLayout_ = device.createSetLayout(b, "Deferred G-buffer");
        const rhi::ResourceSetLayout sets[2] = {in.frameSetLayout, setLayout_};
        if (setLayout_) layout_ = device.createPipelineLayout({sets, {}, "Deferred lighting"});
        bool complete = sampler_ && setLayout_ && layout_;
        for (const Stages& s : stages_) complete = complete && s.vs && s.ps;
        if (!complete) {
            if (error) *error = "cannot create the lighting pass's shaders or layouts";
            return false;
        }
        return true;
    }

    void shutdown() override {
        if (!device_) return;
        rhi::Device& device = *device_;
        for (auto& [key, pipeline] : pipelines_)
            if (pipeline) device.destroyPipeline(pipeline);
        pipelines_.clear();
        leanForms_.destroy(device);
        for (FramePools& f : frames_) {
            for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
            f = FramePools{};
        }
        if (layout_) device.destroyPipelineLayout(layout_);
        if (setLayout_) device.destroySetLayout(setLayout_);
        if (sampler_) device.destroySampler(sampler_);
        for (Stages& s : stages_) {
            if (s.vs) device.destroyShader(s.vs);
            if (s.ps) device.destroyShader(s.ps);
            s = {};
        }
        layout_ = {};
        setLayout_ = {};
        sampler_ = {};
        device_ = nullptr;
    }

    std::span<const rhi::Format> gbufferFormats() const override { return kGBufferFormats; }

    // (a frame can go without the view's MSAA: when renderer features drew into the camera before the opaque objects)
    bool acceptsView(const LightingPathView& view) override {
        if (!device_) return false;
        for (const bool leaves : {false, true})
            if (!lightingPipeline(view.color, 1, leaves) || (view.samples > 1 && !lightingPipeline(view.color, view.samples, leaves))) return false;
        return true;
    }

    bool splitsGBuffer() const override { return true; }

    void recordGBuffer(const LightingPathFrame& f) override {
        RenderGraph& g = *f.graph;
        RGGroup group(g, "Deferred");
        const bool msaa = f.samples > 1;
        targets_[0] = g.createTexture(msaa ? "G-Buffer Albedo (MSAA)" : "G-Buffer Albedo", {f.width, f.height, kGBufferFormats[0], 1, 1, f.samples});
        targets_[kGBufferNormals] = f.normals;
        targets_[2] = g.createTexture(msaa ? "G-Buffer Emission (MSAA)" : "G-Buffer Emission",
                                      {f.width, f.height, kGBufferFormats[2], 1, 1, f.samples, rhi::VisualizeHint::HdrColor});
        g.addPass(msaa ? "G-Buffer (MSAA)" : "G-Buffer", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            for (uint32_t i = 0; i < 3; ++i)  // target 2 alpha 0: no surface
                b.setColor(i, targets_[i], i == kGBufferNormals ? f.normalsLoad : RGLoad::Clear, {0, 0, 0, 0});
            b.setDepth(f.depth, f.depthLoad, kFarDepth, true);
            return [draw = f.drawGBuffer](RGContext& c) { draw(c); };
        });
        if (f.recordOcclusion && f.recordOcclusion()) {  // what the last frame hid and this one shows
            g.addPass(msaa ? "G-Buffer (Disoccluded, MSAA)" : "G-Buffer (Disoccluded)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                for (uint32_t i = 0; i < 3; ++i) b.setColor(i, targets_[i], RGLoad::Load);
                b.setDepth(f.depth, RGLoad::Load, kFarDepth, true);
                return [draw = f.drawDisoccluded](RGContext& c) { draw(c); };
            });
        }
    }

    void recordLighting(const LightingPathFrame& f) override {
        RenderGraph& g = *f.graph;
        // one for each material type in view: each lights only the surfaces of its own
        std::array<rhi::Pipeline, 2> pipelines{};
        for (const bool leaves : {false, true}) {
            if (!(f.surfaceTypes & 1u << static_cast<uint32_t>(leaves ? SurfaceType::Leaves : SurfaceType::Standard))) continue;
            const rhi::Format color = g.desc(f.color).format;
            pipelines[leaves] = leanPipeline(lightingPipeline(color, f.samples, leaves), color, f.samples, leaves);
            if (!pipelines[leaves]) return;
        }
        RGGroup group(g, "Deferred");
        const std::array<RGTexture, 3> targets = targets_;
        const uint32_t samples = f.samples;
        const uint32_t frameIndex = f.frameIndex;
        const rhi::ResourceSet* frameSet = f.frameSet;
        const size_t* frameOffset = f.frameOffset;
        const rhi::PipelineLayout layout = layout_;
        const RGTexture depth = f.depth, lights = f.surfaceLights;
        const rhi::TextureView noLights = f.noSurfaceLights;
        DeferredLighting* self = this;
        g.addPass(samples > 1 ? "Deferred Lighting (MSAA)" : "Deferred Lighting", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            if (f.reads) f.reads(b);
            for (const RGTexture t : targets) b.read(t);
            b.read(depth);
            if (lights) b.read(lights);
            b.setColor(0, f.color, f.colorLoad, f.clearColor);
            return [=](RGContext& c) {
                if (!*frameSet) return;
                const rhi::TextureView views[kGBufferBindings] = {c.view(targets[0]), c.view(targets[1]), c.view(targets[2]), c.view(depth),
                                                                  lights ? c.view(lights) : noLights};
                const rhi::ResourceSet set = self->writeSet(frameIndex, views);
                if (!set) return;
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                const rhi::ResourceSet sets[2] = {*frameSet, set};
                for (size_t i = 0; i < pipelines.size(); ++i) {
                    if (!pipelines[i]) continue;
                    c.cmd.bindPipeline(rhi::BindPoint::Graphics, pipelines[i]);
                    c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                    if (c.cmd.capturing()) c.cmd.objectTag(0, 0, {}, i ? "deferred lighting, leaves" : "deferred lighting");
                    c.cmd.draw(3, samples, 0, 0);  // (with MSAA a triangle per sample: psDeferredLightingMsaa)
                }
            };
        });
        if (f.stats)
            for (const rhi::Pipeline p : pipelines) f.stats->drawCalls += p ? 1 : 0;
    }

    void prewarm(const LightingPathPrewarm& p) override {
        if (p.color != rhi::Format::Undefined) acceptsView({p.samples, false, p.color, p.quality});
    }

private:
    struct FramePools {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };

    struct Stages {
        rhi::ShaderModule vs = {}, ps = {};
        uint32_t features = 0;       // of the fragment stage (ShaderFeature)
        std::vector<uint32_t> code;  // the fragment stage, for its lean forms
    };
    struct Entries {
        const char *vs, *ps;
    };
    static constexpr Entries kEntries[2] = {{"vsDeferred", "psDeferredLighting"}, {"vsDeferredMsaa", "psDeferredLightingMsaa"}};
    static constexpr size_t kKinds = 4;  // standard: one sample per pixel, MSAA; leaves: the same two
    static size_t kindOf(uint32_t samples, bool leaves) { return (samples > 1 ? 1 : 0) + (leaves ? 2 : 0); }

    rhi::Pipeline lightingPipeline(rhi::Format color, uint32_t samples, bool leaves) {
        const std::tuple<rhi::Format, uint32_t, bool> key{color, samples, leaves};
        if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
        const rhi::Pipeline pipeline = createLighting(color, samples, leaves, stages_[kindOf(samples, leaves)].ps, rhi::PipelineMode::Default);
        if (!pipeline) logWarn("deferred lighting: no pipeline for the camera color (format {}, {} samples)", static_cast<uint32_t>(color), samples);
        pipelines_[key] = pipeline;
        return pipeline;
    }

    rhi::Pipeline createLighting(rhi::Format color, uint32_t samples, bool leaves, rhi::ShaderModule fragment, rhi::PipelineMode mode) {
        rhi::GraphicsPipelineDesc d;
        d.vertex = stages_[kindOf(samples, leaves)].vs;
        d.vertexEntry = kEntries[samples > 1 ? 1 : 0].vs;
        d.fragment = fragment;
        d.fragmentEntry = kEntries[samples > 1 ? 1 : 0].ps;
        d.samples = samples;
        d.layout = layout_;
        d.topology = rhi::Topology::TriangleList;
        d.cull = rhi::CullMode::None;
        rhi::BlendState blend;
        blend.writeMask = rhi::kColorAll;
        d.colorFormats = std::span<const rhi::Format>(&color, 1);
        d.blend = std::span<const rhi::BlendState>(&blend, 1);
        d.name = leaves ? (samples > 1 ? "Deferred lighting, leaves (MSAA)" : "Deferred lighting, leaves")
                        : (samples > 1 ? "Deferred lighting (MSAA)" : "Deferred lighting");
        d.mode = mode;
        return device_->createGraphicsPipeline(d);
    }

    // Without the light probes, lightmaps, ... that the view has none of (docs/design/lean-pipelines.md).
    rhi::Pipeline leanPipeline(rhi::Pipeline full, rhi::Format color, uint32_t samples, bool leaves) {
        if (!lean_) return full;
        const Stages& stages = stages_[kindOf(samples, leaves)];
        return leanForms_.pick(*lean_, full, stages.features, [&](uint32_t without, rhi::PipelineMode mode) {
            const std::vector<uint32_t> code = withoutShaderFeatures(stages.code, without);
            const rhi::ShaderModule fragment = device_->createShader({code, {}}, "deferred.psDeferredLighting (lean)");
            const rhi::Pipeline pipeline = fragment ? createLighting(color, samples, leaves, fragment, mode) : rhi::Pipeline{};
            device_->destroyShader(fragment);
            return pipeline;
        });
    }

    // A set 1 from this frame slot's pools (reset when the slot comes around again).
    rhi::ResourceSet writeSet(uint32_t frameIndex, const rhi::TextureView (&views)[kGBufferBindings]) {
        FramePools& f = frames_[frameIndex % rhi::Device::kFramesInFlight];
        const uint64_t frame = device_->frameNumber();
        if (f.frame != frame) {
            f.frame = frame;
            for (rhi::ResourceSetPool p : f.pools) device_->resetSetPool(p);
            f.pool = 0;
        }
        rhi::ResourceSet set = {};
        for (;;) {
            bool fresh = false;
            if (f.pool == f.pools.size()) {
                const rhi::PoolSize size{rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * kGBufferBindings};
                const rhi::ResourceSetPool pool = device_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
                if (!pool) return {};
                f.pools.push_back(pool);
                fresh = true;
            }
            if ((set = device_->allocateSet(f.pools[f.pool], setLayout_))) break;
            if (fresh) return {};
            ++f.pool;
        }
        rhi::ResourceWrite writes[kGBufferBindings];
        for (uint32_t i = 0; i < kGBufferBindings; ++i)
            writes[i] = rhi::textureWrite(i, rhi::ResourceType::CombinedTextureSampler, views[i], rhi::Layout::ShaderReadOnly, sampler_);
        device_->updateSet(set, writes);
        return set;
    }

    rhi::Device* device_ = nullptr;
    LeanPipelines* lean_ = nullptr;  // the renderer's
    LeanForms leanForms_;
    Stages stages_[kKinds];  // (kindOf)
    std::array<RGTexture, 3> targets_{};  // of the view between recordGBuffer() and recordLighting()
    rhi::Sampler sampler_ = {};
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    std::map<std::tuple<rhi::Format, uint32_t, bool>, rhi::Pipeline> pipelines_;  // per camera color format, sample count, leaves
    FramePools frames_[rhi::Device::kFramesInFlight];
};

int g_registered = 0;

}  // namespace

std::unique_ptr<LightingPath> createDeferredLighting() { return std::make_unique<DeferredLighting>(); }

LightingPathType deferredLightingType() {
    LightingPathType type;
    type.id = kLightingPathId;
    type.path = RenderPath::Deferred;
    type.create = createDeferredLighting;
    type.tier = rhi::Tier::Compat;  // three color targets and a full-screen pass: every device the renderer runs on
    return type;
}

void registerDeferredLighting() {
    if (g_registered++) return;
    LightingPathRegistry::instance().add(deferredLightingType());
}

void unregisterDeferredLighting() {
    if (g_registered == 0 || --g_registered) return;
    LightingPathRegistry::instance().remove(kLightingPathId);
}

}  // namespace me::render::deferred
