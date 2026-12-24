// The deferred lighting path (docs/design/deferred-rendering.md). Per view, where the Universal Render Pipeline's
// opaque pass would begin:
//   "G-Buffer"          the lit opaque items (LightingPathFrame::drawGBuffer: every shader's psGBuffer) into three
//                       color targets and the camera depth (loaded when the depth prepass drew it already)
//   "Deferred Lighting" one full-screen triangle into the camera color: shaders/deferred.slang reads the G-buffer and
//                       the depth and lights every covered pixel with meShadeLit() through the camera's frame set
// The renderer then draws its forward opaque items over the result, then the sky, fog, transparent objects and
// post-processing as without this path.
#include "DeferredLighting.h"

#include <unordered_map>
#include <vector>

#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/render/SceneRenderer.h"
#include "me/render/deferred/GBuffer.h"

namespace me::render::deferred {
namespace {

constexpr uint32_t kSetsPerPool = 16;
constexpr uint32_t kGBufferBindings = 4;  // three targets + the depth (set 1 of shaders/deferred.slang)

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
        rhi::Device& device = *device_;
        const std::string suffix = rhi::shaderFileSuffix(device.caps());
        const std::vector<uint32_t> vs = readShader(in.shaderDirectory + "/deferred.vsDeferred" + suffix, error);
        const std::vector<uint32_t> ps = readShader(in.shaderDirectory + "/deferred.psDeferredLighting" + suffix, error);
        if (vs.empty() || ps.empty()) return false;
        vs_ = device.createShader({vs, {}}, "deferred.vsDeferred");
        ps_ = device.createShader({ps, {}}, "deferred.psDeferredLighting");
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
        if (!vs_ || !ps_ || !sampler_ || !setLayout_ || !layout_) {
            if (error) *error = "cannot create the lighting pass's shaders or layouts";
            return false;
        }
        return true;
    }

    void shutdown() override {
        if (!device_) return;
        rhi::Device& device = *device_;
        for (auto& [format, pipeline] : pipelines_)
            if (pipeline) device.destroyPipeline(pipeline);
        pipelines_.clear();
        for (FramePools& f : frames_) {
            for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
            f = FramePools{};
        }
        if (layout_) device.destroyPipelineLayout(layout_);
        if (setLayout_) device.destroySetLayout(setLayout_);
        if (sampler_) device.destroySampler(sampler_);
        if (vs_) device.destroyShader(vs_);
        if (ps_) device.destroyShader(ps_);
        layout_ = {};
        setLayout_ = {};
        sampler_ = {};
        vs_ = ps_ = {};
        device_ = nullptr;
    }

    std::span<const rhi::Format> gbufferFormats() const override { return kGBufferFormats; }

    // a G-buffer has one sample per pixel: views with MSAA are lit forward
    bool acceptsView(const LightingPathView& view) override { return view.samples <= 1; }

    bool splitsGBuffer() const override { return true; }
    bool recordOpaque(const LightingPathFrame& f) override {
        if (!f.graph || !f.color || !f.depth || f.items == 0 || !f.frameSet || !f.frameOffset || !f.drawGBuffer) return false;
        RenderGraph& g = *f.graph;
        const rhi::Pipeline pipeline = lightingPipeline(g.desc(f.color).format);
        if (!pipeline) return false;
        RGGroup group(g, "Deferred");
        RGTexture targets[3];
        static const char* const kNames[3] = {"G-Buffer Albedo", "G-Buffer Normal", "G-Buffer Emission"};
        static const rhi::VisualizeHint kHints[3] = {rhi::VisualizeHint::None, rhi::VisualizeHint::None, rhi::VisualizeHint::HdrColor};
        for (uint32_t i = 0; i < 3; ++i) targets[i] = g.createTexture(kNames[i], {f.width, f.height, kGBufferFormats[i], 1, 1, 1, kHints[i]});
        const auto drawGBuffer = f.drawGBuffer;
        g.addPass("G-Buffer", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            for (uint32_t i = 0; i < 3; ++i) b.setColor(i, targets[i], RGLoad::Clear, {0, 0, 0, 0});  // target 2 alpha 0: no surface
            b.setDepth(f.depth, f.depthLoad, kFarDepth, true);
            return [drawGBuffer](RGContext& c) { drawGBuffer(c); };
        });
        if (f.recordOcclusion && f.recordOcclusion()) {  // what the last frame hid and this one shows
            g.addPass("G-Buffer (Disoccluded)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                for (uint32_t i = 0; i < 3; ++i) b.setColor(i, targets[i], RGLoad::Load);
                b.setDepth(f.depth, RGLoad::Load, kFarDepth, true);
                return [draw = f.drawDisoccluded](RGContext& c) { draw(c); };
            });
        }
        const uint32_t frameIndex = f.frameIndex;
        const rhi::ResourceSet* frameSet = f.frameSet;
        const size_t* frameOffset = f.frameOffset;
        const rhi::PipelineLayout layout = layout_;
        const RGTexture depth = f.depth;
        DeferredLighting* self = this;
        g.addPass("Deferred Lighting", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            if (f.reads) f.reads(b);
            for (const RGTexture t : targets) b.read(t);
            b.read(depth);
            b.setColor(0, f.color, f.colorLoad, f.clearColor);
            return [=](RGContext& c) {
                if (!*frameSet) return;
                const rhi::TextureView views[kGBufferBindings] = {c.view(targets[0]), c.view(targets[1]), c.view(targets[2]), c.view(depth)};
                const rhi::ResourceSet set = self->writeSet(frameIndex, views);
                if (!set) return;
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                const rhi::ResourceSet sets[2] = {*frameSet, set};
                c.cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                if (c.cmd.capturing()) c.cmd.objectTag(0, 0, {}, "deferred lighting");
                c.cmd.draw(3, 1, 0, 0);
            };
        });
        if (f.stats) ++f.stats->drawCalls;
        return true;
    }

    void prewarm(const LightingPathPrewarm& p) override {
        if (p.color != rhi::Format::Undefined) lightingPipeline(p.color);
    }

private:
    struct FramePools {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
    };

    rhi::Pipeline lightingPipeline(rhi::Format color) {
        if (auto it = pipelines_.find(static_cast<uint32_t>(color)); it != pipelines_.end()) return it->second;
        rhi::GraphicsPipelineDesc d;
        d.vertex = vs_;
        d.vertexEntry = "vsDeferred";
        d.fragment = ps_;
        d.fragmentEntry = "psDeferredLighting";
        d.layout = layout_;
        d.topology = rhi::Topology::TriangleList;
        d.cull = rhi::CullMode::None;
        rhi::BlendState blend;
        blend.writeMask = rhi::kColorAll;
        d.colorFormats = std::span<const rhi::Format>(&color, 1);
        d.blend = std::span<const rhi::BlendState>(&blend, 1);
        d.name = "Deferred lighting";
        rhi::Pipeline pipeline = device_->createGraphicsPipeline(d);
        if (!pipeline) logWarn("deferred lighting: no pipeline for the camera color (format {})", static_cast<uint32_t>(color));
        pipelines_[static_cast<uint32_t>(color)] = pipeline;
        return pipeline;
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
    rhi::ShaderModule vs_ = {}, ps_ = {};
    rhi::Sampler sampler_ = {};
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    std::unordered_map<uint32_t, rhi::Pipeline> pipelines_;  // per camera color format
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
