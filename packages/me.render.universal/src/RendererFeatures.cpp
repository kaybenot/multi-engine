// Renderer features: the registry, the RenderContext helpers, the built-in features
// (Full Screen Pass, Render Objects) and how SceneRenderer runs them.
#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"

namespace me::render {

namespace {

struct InjectionInfo {
    InjectionPoint point;
    const char* name;
    const char* label;
};
constexpr InjectionInfo kInjection[kInjectionPointCount] = {
    {InjectionPoint::BeforeRendering, "beforeRendering", "Before Rendering"},
    {InjectionPoint::BeforeShadows, "beforeShadows", "Before Shadows"},
    {InjectionPoint::AfterShadows, "afterShadows", "After Shadows"},
    {InjectionPoint::BeforeOpaque, "beforeOpaque", "Before Opaque"},
    {InjectionPoint::AfterOpaque, "afterOpaque", "After Opaque"},
    {InjectionPoint::BeforeTransparent, "beforeTransparent", "Before Transparent"},
    {InjectionPoint::AfterTransparent, "afterTransparent", "After Transparent"},
    {InjectionPoint::BeforePostProcessing, "beforePostProcessing", "Before Post-processing"},
    {InjectionPoint::AfterPostProcessing, "afterPostProcessing", "After Post-processing"},
    {InjectionPoint::AfterRendering, "afterRendering", "After Rendering"},
};

template <class T>
T setting(const nlohmann::json& j, const char* key, T fallback) {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        return it->get<T>();
    } catch (...) {
        return fallback;
    }
}

// ---------------------------------------------------------------------------- Full Screen Pass

// A full-screen material over the camera image: a built-in effect, or a Shader Graph with the
// Full Screen material type (it reads the image as Blit Source and the depth as Scene Depth).
class FullScreenPassFeature final : public RendererFeature {
public:
    void configure(const nlohmann::json& s) override {
        effect_ = std::clamp(setting(s, "effect", 1), 0, 4);
        asset_ = setting<uint64_t>(s, "material", 0);
        intensity_ = setting(s, "intensity", 1.0f);
        dirty_ = true;
    }
    void destroy(SceneRenderer& r) override {
        if (own_) r.destroyMaterial(own_);
        own_ = 0;
    }
    void record(RenderContext& ctx) override {
        const MaterialHandle m = material(ctx.renderer(), ctx.name());
        if (m != kNoMaterial) ctx.fullScreen(ctx.name(), m, ctx.cameraColor(), ctx.cameraColor());
    }
    void prewarm(FeaturePrewarm& warm) override {
        // the shader graph's pipeline (loaded now, compiled in the background) or the built-in effect's
        const MaterialHandle m = material(warm.renderer(), "Full Screen Pass");
        if (m != kNoMaterial) warm.fullScreen(m);
    }

private:
    MaterialHandle material(SceneRenderer& r, const std::string& name) {
        if (effect_ == 0) {
            if (!asset_) return kNoMaterial;
            const MaterialHandle m = r.materialFor(asset_);
            if (!r.isFullScreen(m)) {
                if (!warned_) logWarn("renderer feature '{}': the material is not a Full Screen shader graph", name);
                warned_ = true;
                return kNoMaterial;
            }
            return m;
        }
        const ShaderHandle shader = r.builtinEffectShader(static_cast<BuiltinEffect>(effect_));
        if (!own_ || dirty_) {
            MaterialFile values;
            values.values["_Intensity"] = {intensity_, 0, 0, 0};
            if (!own_ || ownShader_ != shader) {
                if (own_) r.destroyMaterial(own_);
                own_ = r.createMaterial(shader, values);
                ownShader_ = shader;
            } else {
                r.updateMaterial(own_, values);
            }
        }
        dirty_ = false;
        return own_;
    }

    int effect_ = 1;
    uint64_t asset_ = 0;
    float intensity_ = 1.0f;
    MaterialHandle own_ = 0;
    ShaderHandle ownShader_ = 0;
    bool dirty_ = true;
    bool warned_ = false;
};

// ---------------------------------------------------------------------------- Render Objects

// Draws objects again: a queue and rendering layers, optionally with another material and depth
// state (outlines, x-ray through walls, a layer drawn on top of everything, ...).
class RenderObjectsFeature final : public RendererFeature {
public:
    void configure(const nlohmann::json& s) override {
        settings_ = {};
        settings_.queue = static_cast<RenderQueue>(std::clamp(setting(s, "queue", 0), 0, 2));
        settings_.layerMask = setting<uint32_t>(s, "layerMask", 0xFFFFFFFFu);
        asset_ = setting<uint64_t>(s, "overrideMaterial", 0);
        const int test = setting(s, "depthTest", 0);  // 0 = the material's, then DepthTest values + 1
        settings_.depthTest = test <= 0 ? -1 : std::min(test - 1, static_cast<int>(DepthTest::Never));
        const int write = setting(s, "depthWrite", 0);  // 0 = the material's, 1 on, 2 off
        settings_.depthWrite = write == 1 ? 1 : write == 2 ? 0 : -1;
    }
    void record(RenderContext& ctx) override {
        DrawRenderersSettings s = settings_;
        if (asset_) {
            s.overrideMaterial = ctx.renderer().materialFor(asset_);
            if (ctx.renderer().isFullScreen(s.overrideMaterial)) return;
        }
        ctx.drawRenderers(ctx.name(), s);
    }
    void prewarm(FeaturePrewarm& warm) override {
        // the same settings: the override material's variant, or the variant of every material of the queue
        DrawRenderersSettings s = settings_;
        if (asset_) {
            s.overrideMaterial = warm.renderer().materialFor(asset_);
            if (warm.renderer().isFullScreen(s.overrideMaterial)) return;
        }
        warm.drawRenderers(s);
    }

private:
    DrawRenderersSettings settings_;
    uint64_t asset_ = 0;
};

void registerBuiltins(RendererFeatureRegistry& registry) {
    using K = FeatureField::Kind;
    FeatureType fs;
    fs.id = "FullScreenPass";
    fs.displayName = "Full Screen Pass";
    fs.description = "Draws a material over the whole image: a built-in effect, or a Shader Graph whose material type is Full Screen "
                     "(Blit Source = the image so far, Scene Depth = the camera depth).";
    fs.defaultInjection = InjectionPoint::BeforePostProcessing;
    fs.fields = {
        {"effect", K::Enum, 1, 0, 0, {"Material", "Grayscale", "Invert", "Sepia", "Vignette"}, "A built-in effect, or Material for a Full Screen shader graph."},
        {"material", K::Material, uint64_t{0}, 0, 0, {}, "A .mat / .shadergraph with the Full Screen material type (effect: Material)."},
        {"intensity", K::Float, 1.0f, 0.0f, 1.0f, {}, "How strong a built-in effect is."},
    };
    fs.create = [] { return std::make_unique<FullScreenPassFeature>(); };
    fs.source = "me.render.universal";
    fs.tier = rhi::Tier::Compat;  // a material over the image: every device
    registry.add(fs);

    FeatureType ro;
    ro.id = "RenderObjects";
    ro.displayName = "Render Objects";
    ro.description = "Draws objects of a queue and rendering layers again, optionally with another material and depth test "
                     "(outlines, objects seen through walls, a layer drawn on top).";
    ro.defaultInjection = InjectionPoint::AfterOpaque;
    ro.fields = {
        {"queue", K::Enum, 0, 0, 0, {"Opaque", "Transparent", "All"}, "Which objects."},
        {"layerMask", K::LayerMask, 0xFFFFFFFFu, 0, 0, {}, "Rendering layers of the objects (Model component)."},
        {"overrideMaterial", K::Material, uint64_t{0}, 0, 0, {}, "Draw them with this material instead of their own (none = their own)."},
        {"depthTest", K::Enum, 0, 0, 0, {"Material", "Less Equal", "Less", "Equal", "Greater Equal", "Greater", "Not Equal", "Always"},
         "Greater: only where something is in front (x-ray)."},
        {"depthWrite", K::Enum, 0, 0, 0, {"Material", "On", "Off"}, ""},
    };
    ro.create = [] { return std::make_unique<RenderObjectsFeature>(); };
    ro.source = "me.render.universal";
    ro.tier = rhi::Tier::Compat;  // ordinary draws: every device
    registry.add(ro);
}

}  // namespace

// ============================================================================ names

const char* injectionPointName(InjectionPoint p) { return kInjection[static_cast<size_t>(p)].name; }
const char* injectionPointLabel(InjectionPoint p) { return kInjection[static_cast<size_t>(p)].label; }
bool parseInjectionPoint(std::string_view name, InjectionPoint& out) {
    for (const InjectionInfo& i : kInjection)
        if (name == i.name) {
            out = i.point;
            return true;
        }
    return false;
}

// ============================================================================ registry

RendererFeatureRegistry& RendererFeatureRegistry::instance() {
    static RendererFeatureRegistry* registry = [] {
        auto* r = new RendererFeatureRegistry();  // never destroyed: features of unloaded libraries may still refer to it
        registerBuiltins(*r);
        return r;
    }();
    return *registry;
}

void RendererFeatureRegistry::add(FeatureType type) {
    for (FeatureType& t : types_)
        if (t.id == type.id) {
            t = std::move(type);
            ++version_;
            return;
        }
    types_.push_back(std::move(type));
    ++version_;
}

void RendererFeatureRegistry::remove(std::string_view id) {
    const size_t before = types_.size();
    std::erase_if(types_, [&](const FeatureType& t) { return t.id == id; });
    if (types_.size() != before) ++version_;
}

void RendererFeatureRegistry::removeSource(std::string_view source) {
    const size_t before = types_.size();
    std::erase_if(types_, [&](const FeatureType& t) { return t.source == source; });
    if (types_.size() != before) ++version_;
}

const FeatureType* RendererFeatureRegistry::find(std::string_view id) const {
    for (const FeatureType& t : types_)
        if (t.id == id) return &t;
    return nullptr;
}

nlohmann::json RendererFeatureRegistry::withDefaults(const FeatureType& type, const nlohmann::json& settings) const {
    nlohmann::json out = settings.is_object() ? settings : nlohmann::json::object();
    for (const FeatureField& f : type.fields)
        if (!out.contains(f.name)) out[f.name] = f.defaultValue;
    return out;
}

// ============================================================================ FeaturePrewarm

// What features see at every injection point (SceneRenderer::render): the HDR camera color (also after
// post-processing when a feature runs there) and the resolved camera depth, one sample.
rhi::Format FeaturePrewarm::cameraColorFormat() const { return SceneRenderer::kHdrFormat; }
rhi::Format FeaturePrewarm::cameraDepthFormat() const { return SceneRenderer::kDepthFormat; }

void FeaturePrewarm::drawRenderers(const DrawRenderersSettings& settings, rhi::Format color, rhi::Format depth) {
    SceneRenderer& r = *renderer_;
    // as RenderContext::drawRenderers + SceneRenderer::recordDrawRenderers ask for them
    SceneRenderer::FeatureVariant v;
    v.queue = settings.queue;
    v.color = color != rhi::Format::Undefined ? color : cameraColorFormat();
    v.depth = settings.noDepth ? rhi::Format::Undefined : depth != rhi::Format::Undefined ? depth : cameraDepthFormat();
    v.depthTest = settings.depthTest;
    v.depthWrite = settings.depthWrite;
    v.cull = settings.cull;
    if (settings.overrideMaterial != kNoMaterial) {
        r.pipelineFor(settings.overrideMaterial, v.color, v.depth, v.depthTest, v.depthWrite, v.cull, 1);
        return;
    }
    if (std::find(r.featureVariants_.begin(), r.featureVariants_.end(), v) != r.featureVariants_.end()) return;
    r.featureVariants_.push_back(v);
    for (ShaderHandle h = 0; h < r.shaders_.size(); ++h) r.prewarmFeatureVariant(h, v);  // the materials loaded so far
}

void FeaturePrewarm::fullScreen(MaterialHandle material, rhi::Format destination) {
    SceneRenderer& r = *renderer_;
    if (!r.isFullScreen(material)) return;
    const rhi::Format format = destination != rhi::Format::Undefined ? destination : cameraColorFormat();
    r.pipelineFor(material, format, rhi::Format::Undefined, -1, -1, -1, 1);
    // source == destination copies the source first (the built-in Copy effect into the same format)
    r.pipelineFor(r.builtinEffect(BuiltinEffect::Copy), format, rhi::Format::Undefined, -1, -1, -1, 1);
}

// ============================================================================ RenderContext

RGTexture RenderContext::cameraColor() const { return renderer_->build_.color; }
RGTexture RenderContext::cameraDepth() const { return renderer_->build_.depth; }
void RenderContext::setCameraColor(RGTexture color) {
    if (!color) return;
    renderer_->build_.color = color;
    renderer_->build_.colorStarted = true;  // the feature filled it
}

RGLoad RenderContext::cameraColorLoad() {
    auto& b = renderer_->build_;
    const RGLoad l = b.colorStarted ? RGLoad::Load : RGLoad::Clear;
    b.colorStarted = true;
    return l;
}
RGLoad RenderContext::cameraDepthLoad() {
    auto& b = renderer_->build_;
    const RGLoad l = b.depthStarted ? RGLoad::Load : RGLoad::Clear;
    b.depthStarted = true;
    return l;
}

RGTexture RenderContext::createTexture(std::string_view name, uint32_t width, uint32_t height, rhi::Format format) {
    return graph_->createTexture(name, {width, height, format});
}

void RenderContext::drawRenderers(std::string_view passName, const DrawRenderersSettings& settings) {
    SceneRenderer& r = *renderer_;
    if (settings.overrideMaterial != kNoMaterial) r.useMaterial(settings.overrideMaterial);
    DrawRenderersSettings s = settings;
    const RGTexture color = settings.color ? settings.color : cameraColor();
    const RGTexture depth = settings.noDepth ? RGTexture{} : settings.depth ? settings.depth : cameraDepth();
    const std::array<float, 4> clear{view_->clearColor[0], view_->clearColor[1], view_->clearColor[2], view_->clearColor[3]};
    RGLoad colorLoad = settings.colorLoad, depthLoad = settings.depthLoad;
    if (color == cameraColor() && colorLoad == RGLoad::Load) colorLoad = cameraColorLoad();
    if (depth && depth == cameraDepth() && depthLoad == RGLoad::Load) depthLoad = cameraDepthLoad();
    const auto& b = r.build_;
    graph_->addPass(passName, RGPassType::Raster, [&](RGBuilder& builder) -> RGExecute {
        builder.setColor(0, color, colorLoad, colorLoad == RGLoad::Clear && color == cameraColor() ? clear : settings.clearColor);
        if (depth) builder.setDepth(depth, depthLoad, kFarDepth, settings.depthWrite != 0);
        if (b.cascades) builder.read(b.cascades);
        if (b.atlas) builder.read(b.atlas);
        return [&r, s](RGContext& c) { r.recordDrawRenderers(c, s); };
    });
}

void RenderContext::fullScreen(std::string_view passName, MaterialHandle material, RGTexture source, RGTexture destination) {
    SceneRenderer& r = *renderer_;
    if (!destination) return;
    if (!r.isFullScreen(material)) {
        logWarn("{}: the material is not a full-screen material", passName);
        return;
    }
    r.useMaterial(material);
    RGTexture src = source;
    if (src && src == destination) {
        // a pass cannot sample what it renders into: work on a copy
        const RGTextureDesc d = graph_->desc(source);
        const RGTexture copy = graph_->createTexture(std::string(passName) + " (source)", {d.width, d.height, d.format});
        blit(std::string(passName) + " (copy)", source, copy);
        src = copy;
    }
    const RGTexture depth = cameraDepth();
    const bool blend = r.isTransparent(material);
    RGLoad load = blend ? RGLoad::Load : RGLoad::DontCare;
    if (destination == cameraColor()) {
        const RGLoad camera = cameraColorLoad();
        if (blend) load = camera;
    }
    graph_->addPass(passName, RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (src) b.read(src);
        if (depth) b.read(depth);
        b.setColor(0, destination, load);
        return [&r, material, src, depth](RGContext& c) { r.recordFullScreen(c, material, src, depth); };
    });
}

void RenderContext::blit(std::string_view passName, RGTexture source, RGTexture destination) {
    SceneRenderer& r = *renderer_;
    if (!source || !destination || source == destination) return;
    const MaterialHandle copy = r.builtinEffect(BuiltinEffect::Copy);
    r.useMaterial(copy);
    graph_->addPass(passName, RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(source);
        b.setColor(0, destination, RGLoad::DontCare);
        return [&r, copy, source](RGContext& c) { r.recordFullScreen(c, copy, source, RGTexture{}); };
    });
}

// ============================================================================ SceneRenderer: features

void SceneRenderer::destroyFeatures() {
    for (ActiveFeature& f : features_)
        if (f.created && f.feature) {
            try {
                f.feature->destroy(*this);
            } catch (const std::exception& e) {
                logError("renderer feature '{}': {}", f.entry.name, e.what());
            }
        }
    features_.clear();
}

void SceneRenderer::setFeatures(const std::vector<RendererFeatureEntry>& entries) {
    const RendererFeatureRegistry& registry = RendererFeatureRegistry::instance();
    const uint64_t version = registry.version();
    if (entries == featureEntries_ && version == featureRegistryVersion_ && features_.size() == entries.size()) return;
    // Same types in the same order: only reconfigure (keeps GPU resources of features).
    bool sameTypes = version == featureRegistryVersion_ && entries.size() == featureEntries_.size() && features_.size() == entries.size();
    for (size_t i = 0; sameTypes && i < entries.size(); ++i) sameTypes = entries[i].type == featureEntries_[i].type && features_[i].feature;
    featureErrors_.clear();
    if (sameTypes) {
        for (size_t i = 0; i < entries.size(); ++i) {
            ActiveFeature& f = features_[i];
            const FeatureType* type = registry.find(entries[i].type);
            if (!(f.entry.settings == entries[i].settings)) {
                try {
                    f.feature->configure(registry.withDefaults(*type, entries[i].settings));
                    f.failed = false;
                } catch (const std::exception& e) {
                    featureErrors_.push_back(entries[i].name + ": " + e.what());
                    f.failed = true;
                }
            }
            f.point = type->defaultInjection;
            if (!entries[i].injection.empty()) parseInjectionPoint(entries[i].injection, f.point);
            f.entry = entries[i];
        }
        featureEntries_ = entries;
        return;
    }
    if (ctx_ && !features_.empty()) ctx_->waitIdle();  // the old features' resources may be in use
    destroyFeatures();
    featureEntries_ = entries;
    featureRegistryVersion_ = version;
    for (const RendererFeatureEntry& e : entries) {
        ActiveFeature f;
        f.entry = e;
        if (f.entry.name.empty()) f.entry.name = e.type;
        const FeatureType* type = registry.find(e.type);
        if (!type || !type->create) {
            featureErrors_.push_back(f.entry.name + ": unknown feature type '" + e.type + "' (its package or script is missing)");
            f.failed = true;
            features_.push_back(std::move(f));
            continue;
        }
        if (type->tier == rhi::Tier::Full && ctx_ && ctx_->caps().tier == rhi::Tier::Compat) {
            featureErrors_.push_back(f.entry.name + ": needs the Full renderer tier, this device runs the Compat tier");
            f.failed = true;
            features_.push_back(std::move(f));
            continue;
        }
        f.point = type->defaultInjection;
        if (!e.injection.empty() && !parseInjectionPoint(e.injection, f.point))
            featureErrors_.push_back(f.entry.name + ": unknown injection point '" + e.injection + "'");
        try {
            f.feature = type->create();
            if (f.feature) f.feature->configure(registry.withDefaults(*type, e.settings));
        } catch (const std::exception& ex) {
            featureErrors_.push_back(f.entry.name + ": " + ex.what());
            f.feature.reset();
        }
        f.failed = !f.feature;
        features_.push_back(std::move(f));
    }
}

void SceneRenderer::prewarmFeatures() {
    featureVariants_.clear();
    if (features_.empty()) return;
    if (featureRegistryVersion_ != RendererFeatureRegistry::instance().version())
        setFeatures(std::vector<RendererFeatureEntry>(featureEntries_));  // a feature type was (re)registered
    FeaturePrewarm warm;
    warm.renderer_ = this;
    for (ActiveFeature& f : features_) {
        if (!f.entry.enabled || f.failed || !f.feature) continue;
        warm.point_ = f.point;
        try {
            if (!f.created) {  // create() comes before prewarm() as it comes before the first record()
                f.created = true;
                f.feature->create(*this);
            }
            f.feature->prewarm(warm);
        } catch (const std::exception& e) {
            // a broken warm-up does not switch the feature off: its pipelines are made when it draws
            logError("renderer feature '{}': prewarm failed: {}", f.entry.name, e.what());
        }
    }
}

void SceneRenderer::prewarmFeatureVariant(ShaderHandle h, const FeatureVariant& v) {
    if (h >= shaders_.size() || !shaders_[h].alive || !shaders_[h].meta) return;
    const auto& state = shaders_[h].meta->state;
    if (state.fullScreen || state.vertexSource != 0) return;  // DrawRenderers draws neither (render() swaps them for the default)
    if ((v.queue == RenderQueue::Opaque && state.transparent) || (v.queue == RenderQueue::Transparent && !state.transparent)) return;
    variantFor(h, v.color, v.depth, v.depthTest, v.depthWrite, v.cull, 1);
}

void SceneRenderer::runFeatures(InjectionPoint point) {
    if (features_.empty() || capture_.active) return;
    RenderContext ctx;
    ctx.graph_ = &graph_;
    ctx.renderer_ = this;
    ctx.view_ = build_.view;
    ctx.point_ = point;
    // the size of the camera color: the render resolution until post-processing, then the output's
    const bool beforePost = static_cast<int>(point) <= static_cast<int>(InjectionPoint::BeforePostProcessing) && build_.renderWidth;
    ctx.width_ = beforePost ? build_.renderWidth : width();
    ctx.height_ = beforePost ? build_.renderHeight : height();
    ctx.frameIndex_ = build_.frameIndex;
    for (ActiveFeature& f : features_) {
        if (!f.entry.enabled || f.failed || f.point != point || !f.feature) continue;
        ME_PROFILE_SCOPE("Render: feature");
        ctx.name_ = &f.entry.name;
        try {
            if (!f.created) {
                f.created = true;
                f.feature->create(*this);
            }
            RGGroup group(graph_, f.entry.name);  // each feature's passes under its name (the Frame Debugger, the GPU track)
            f.feature->record(ctx);
        } catch (const std::exception& e) {
            // a broken feature never stops the frame: it is switched off until the list changes
            logError("renderer feature '{}' failed and is switched off: {}", f.entry.name, e.what());
            featureErrors_.push_back(f.entry.name + ": " + e.what());
            f.failed = true;
        }
    }
}

}  // namespace me::render
