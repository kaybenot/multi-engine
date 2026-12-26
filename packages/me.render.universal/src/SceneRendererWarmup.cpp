// The shader warm-up of SceneRenderer (docs/design/pipeline-cache.md): pipelines asked for before
// they are needed, compiled on the pipeline threads (rhi::AsyncPipelines). Nothing here runs per frame.
#include <algorithm>
#include <charconv>
#include <format>

#include "Clouds.h"
#include "Fog.h"
#include "LensLight.h"
#include "PostProcess.h"
#include "ScreenEffects.h"
#include "ScreenSpaceGI.h"
#include "Sky.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Hash.h"
#include "me/core/Profiler.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"

namespace me::render {

namespace {

// Light from the surroundings that needs the prepass (screen-space GI, the surface cache, live light).
bool surroundingsAllowed(const QualityLevel& q) { return q.ssgiQuality > 0 || q.surfaceCacheQuality > 0 || q.liveLightQuality > 0; }
// The prepass is drawn when one of the effects that read it may be on (volumes turn AO / SSR / GI on
// per map, so the quality level is what allows them).
bool prepassAllowed(const QualityLevel& q, const ShadowSettings& shadows) {
    return q.ambientOcclusion || q.screenSpaceReflections || surroundingsAllowed(q) || (shadows.enabled && shadows.contact.enabled && q.contactShadowSteps > 0);
}

}  // namespace

uint64_t SceneRenderer::pipelineSettingsHash() const {
    uint64_t h = 0x5057524dull;
    h = hashCombine(h, msaaSamples());
    h = hashCombine(h, static_cast<uint64_t>(quality_.antiAliasing));
    h = hashCombine(h, (uint64_t{quality_.postProcessing} << 0) | (uint64_t{quality_.volumetricFog} << 1) | (uint64_t{quality_.ambientOcclusion} << 2) |
                           (uint64_t{quality_.screenSpaceReflections} << 3) | (uint64_t{quality_.depthOfField} << 4) |
                           (uint64_t{quality_.motionBlur} << 5) | (uint64_t{quality_.highQualityBloom} << 6));
    h = hashCombine(h, (uint64_t{quality_.cloudsQuality} << 8) | (uint64_t{quality_.waterQuality} << 16) | (uint64_t{surroundingsAllowed(quality_)} << 24) |
                           (uint64_t{quality_.contactShadowSteps > 0} << 32));
    h = hashCombine(h, (uint64_t{shadowSettings_.enabled} << 0) | (uint64_t{shadowSettings_.contact.enabled} << 1) |
                           (uint64_t{shadowSettings_.precision == ShadowPrecision::Depth16} << 2));
    h = hashCombine(h, static_cast<uint64_t>(renderPath_) + 1);  // a lighting path: the shaders' G-buffer pipelines
    return h;
}

void SceneRenderer::prewarmEngine() {
    if (!ctx_) return;
    ME_PROFILE_SCOPE("Shader warm-up: engine");
    rhi::AsyncPipelines async(*ctx_);
    const uint32_t samples = msaaSamples();
    const bool prepass = prepassAllowed(quality_, shadowSettings_) && !prepassSpirv_.empty();
    // post-processing: the uber pass into the output, the anti-aliasing passes, temporal AA
    if (post_) post_->prewarm(quality_.antiAliasing, targets_[current_].hdr.active ? kHdrOutputFormat : kColorFormat, kHdrFormat);
    if (sky_) sky_->prewarm(kHdrFormat, kDepthFormat);
    if (fog_) fog_->prewarm(kHdrFormat);
    if (clouds_) clouds_->prewarm(kHdrFormat);
    if (lensLight_) lensLight_->prewarm(kHdrFormat);
    if (effects_) effects_->prewarm(kHdrFormat, kDepthFormat, samples);
    // the lighting path of the render path (LightingPath.h): its own pipelines
    syncLightingPath();
    if (lightingPath_) {
        LightingPathPrewarm lp;
        lp.color = kHdrFormat;
        lp.samples = samples;
        lp.quality = &quality_;
        lightingPath_->prewarm(lp);
    }
    // the built-in and default materials (and any shader loaded so far): MSAA, prepass, shadows, G-buffer
    for (ShaderHandle h = 0; h < shaders_.size(); ++h)
        if (shaders_[h].alive && !shaders_[h].meta->state.fullScreen) prewarmShader(h);
    // renderer extensions (terrain, water): their pipelines for these targets
    syncExtensions();
    ExtensionPrewarm p;
    p.color = kHdrFormat;
    p.depth = kDepthFormat;
    p.samples = samples;
    p.prepass = prepass;
    p.shadowFormat = ensureShadowMaps() ? shadowMaps_.format : rhi::Format::Undefined;
    p.depthClamp = depthClamp_;
    p.quality = &quality_;
    for (ExtensionSlot& slot : extensions_)
        if (slot.extension) slot.extension->prewarm(p);
    // renderer features: what record() draws with (DrawRenderers variants, full-screen materials)
    prewarmFeatures();
}

bool SceneRenderer::prewarmMaterial(uint64_t assetId) {
    if (!ctx_) return false;
    ME_PROFILE_SCOPE("Shader warm-up: material");
    rhi::AsyncPipelines async(*ctx_);
    const MaterialHandle material = materialFor(assetId);
    if (material == errorMaterial_ && assetId != 0) return false;
    if (material >= materials_.size()) return false;
    const ShaderHandle shader = materials_[material].shader;
    if (shader >= shaders_.size() || !shaders_[shader].alive) return false;
    prewarmShader(shader);
    return true;
}

void SceneRenderer::prewarmShader(ShaderHandle shader) {
    const uint32_t samples = msaaSamples();
    if (samples > 1) variantFor(shader, kHdrFormat, kDepthFormat, -1, -1, -1, samples);
    if (prepassAllowed(quality_, shadowSettings_) && !prepassSpirv_.empty()) {
        const bool clip = prepassAlphaClip_;
        prepassAlphaClip_ = surroundingsAllowed(quality_);  // alpha-clipped shaders are in the prepass with GI
        prepassPipelineFor(shader, samples);
        prepassAlphaClip_ = clip;
    }
    if (ensureShadowMaps()) shadowPipelineFor(shader);
    if (lightingPath_ && gbufferEligible(*shaders_[shader].meta)) gbufferPipelineFor(shader, lightingPath_->gbufferFormats(), samples);
    // objects with baked light: the pass Surface Lights, for what sees only the screen
    const auto& types = RendererExtensionRegistry::instance().types();
    if ((lightingPath_ || surroundingsAllowed(quality_)) && std::any_of(types.begin(), types.end(), [](const ExtensionType& t) { return bool(t.light); }))
        surfaceLightPipelineFor(shader, samples);
    // the DrawRenderers variants of renderer features (prewarmFeatures)
    for (const FeatureVariant& v : featureVariants_) prewarmFeatureVariant(shader, v);
}

bool SceneRenderer::prewarmEffect(uint64_t assetId) {
    EffectPlayer* effects = effectPlayer();
    if (!effects) return false;
    ME_PROFILE_SCOPE("Shader warm-up: effect");
    return effects->prewarm(assetId);
}

void SceneRenderer::prewarmLoadedMaterials() {
    if (!ctx_) return;
    std::vector<uint64_t> assets;
    for (const auto& [asset, handle] : materialsByAsset_)
        if (handle != errorMaterial_) assets.push_back(asset);
    for (uint64_t asset : assets) prewarmMaterial(asset);
}

std::string PipelineCache::recipeText(const PipelineRecipe& r) {
    static const char* kKinds[] = {"main", "variant", "prepass", "shadow"};
    return std::format("{} {} {} {} {} {} {} {}", AssetDatabase::idToString(r.shader), kKinds[static_cast<int>(r.kind)], static_cast<uint32_t>(r.color),
                       static_cast<uint32_t>(r.depth), r.depthTest, r.depthWrite, r.cull, r.samples);
}

bool PipelineCache::parseRecipe(std::string_view line, PipelineRecipe& out) {
    out = PipelineRecipe{};
    std::vector<std::string_view> parts;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        const size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') ++i;
        if (i > start) parts.push_back(line.substr(start, i - start));
    }
    if (parts.size() != 8 || parts[0].starts_with('#')) return false;
    out.shader = AssetDatabase::idFromString(std::string(parts[0]));
    if (!out.shader) return false;
    if (parts[1] == "main") out.kind = PipelineRecipe::Kind::Main;
    else if (parts[1] == "variant") out.kind = PipelineRecipe::Kind::Variant;
    else if (parts[1] == "prepass") out.kind = PipelineRecipe::Kind::Prepass;
    else if (parts[1] == "shadow") out.kind = PipelineRecipe::Kind::Shadow;
    else return false;
    auto number = [](std::string_view text, auto& value) {
        return std::from_chars(text.data(), text.data() + text.size(), value).ec == std::errc{};
    };
    uint32_t color = 0, depth = 0;
    if (!number(parts[2], color) || !number(parts[3], depth) || !number(parts[4], out.depthTest) || !number(parts[5], out.depthWrite) ||
        !number(parts[6], out.cull) || !number(parts[7], out.samples))
        return false;
    out.color = static_cast<rhi::Format>(color);
    out.depth = static_cast<rhi::Format>(depth);
    out.samples = std::clamp(out.samples, 1u, 8u);
    return true;
}

bool SceneRenderer::prewarmRecipe(const PipelineRecipe& r) {
    if (!ctx_) return false;
    rhi::AsyncPipelines async(*ctx_);
    std::string error;
    const ShaderHandle shader = shaderFor(r.shader, &error);  // Main: this is it
    if (!shader || shader >= shaders_.size() || !shaders_[shader].alive) return false;
    switch (r.kind) {
        case PipelineRecipe::Kind::Main: break;
        case PipelineRecipe::Kind::Variant: variantFor(shader, r.color, r.depth, r.depthTest, r.depthWrite, r.cull, r.samples); break;
        case PipelineRecipe::Kind::Prepass: {
            const bool clip = prepassAlphaClip_;
            prepassAlphaClip_ = true;  // recorded: the prepass drew it
            prepassPipelineFor(shader, r.samples);
            prepassAlphaClip_ = clip;
            break;
        }
        case PipelineRecipe::Kind::Shadow:
            if (ensureShadowMaps() && shadowMaps_.format == r.depth) shadowPipelineFor(shader);
            break;
    }
    return true;
}

}  // namespace me::render
