#include "SceneRendererInternal.h"

namespace me::render {

std::vector<uint32_t> scene_detail::withConstant(std::vector<uint32_t> code, uint32_t id, bool value) {
    constexpr uint32_t kMagic = 0x07230203, kDecorate = 71, kSpecId = 1, kTrue = 48, kFalse = 49, kHeader = 5;
    if (code.size() < kHeader || code[0] != kMagic) return code;
    uint32_t target = 0;  // the constant's own id (decorations come before constants)
    for (size_t at = kHeader; at < code.size();) {
        const uint32_t words = code[at] >> 16, op = code[at] & 0xFFFF;
        if (words == 0 || at + words > code.size()) break;
        if (op == kDecorate && words == 4 && code[at + 2] == kSpecId && code[at + 3] == id) target = code[at + 1];
        if ((op == kTrue || op == kFalse) && words == 3 && target != 0 && code[at + 2] == target) {
            code[at] = words << 16 | (value ? kTrue : kFalse);
            break;
        }
        at += words;
    }
    return code;
}

// ================================================================================== pipelines

rhi::Pipeline PipelineCache::createPipeline(const PipelineDesc& desc) {
    const bool shadow = desc.shadow;
    const ShaderRenderState& state = desc.state;
    static const rhi::VertexBufferLayout bindings[3] = {
        {0, sizeof(MeshVertex), rhi::VertexRate::Vertex},
        {1, sizeof(SceneInstance), rhi::VertexRate::Instance},
        {2, sizeof(MeshVertex), rhi::VertexRate::Vertex},  // bind pose (skinned meshes: the stored vertices)
    };
    static const rhi::VertexAttribute attributes[13] = {
        {0, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {1, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, normal)},
        {2, 0, rhi::Format::RGBA8Unorm, offsetof(MeshVertex, color)},
        {3, 0, rhi::Format::RG32Float, offsetof(MeshVertex, uv)},
        {4, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {5, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {6, 1, rhi::Format::RGBA8Unorm, offsetof(SceneInstance, tint)},
        {7, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
        {8, 2, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {9, 2, rhi::Format::RGB32Float, offsetof(MeshVertex, normal)},
        {10, 1, rhi::Format::RG32Uint, offsetof(SceneInstance, light)},
        {11, 0, rhi::Format::RGBA8Snorm, offsetof(MeshVertex, tangent)},
        {12, 0, rhi::Format::RG16Unorm, offsetof(MeshVertex, lightUv)},
    };
    rhi::GraphicsPipelineDesc p;
    p.vertex = desc.vs;
    p.vertexEntry = desc.vsEntry;
    p.fragment = desc.ps;  // shadow casters without alpha clip: depth only, no fragment stage
    p.fragmentEntry = desc.psEntry;
    const auto source = static_cast<ShaderVertexSource>(desc.vertexSource);
    if (source == ShaderVertexSource::ParticleMesh) {  // a mesh per particle: its vertices only (the particle is the instance)
        p.vertexBuffers = std::span<const rhi::VertexBufferLayout>(bindings, 1);
        p.vertexAttributes = std::span<const rhi::VertexAttribute>(attributes, 4);
    } else if (source == ShaderVertexSource::ParticleQuad || source == ShaderVertexSource::ParticleStrip) {
        // no vertex buffers: quads and trail ribbons come from the particle buffers
    } else if (desc.meshes) {
        p.vertexBuffers = bindings;
        p.vertexAttributes = attributes;
    }
    p.topology = rhi::Topology::TriangleList;
    const CullMode cull = desc.cull >= 0 ? static_cast<CullMode>(desc.cull) : state.cull;
    p.cull = cull == CullMode::Back ? rhi::CullMode::Back : cull == CullMode::Front ? rhi::CullMode::Front : rhi::CullMode::None;
    p.frontFace = rhi::FrontFace::CounterClockwise;
    // shadow maps: casters in front of a cascade's near plane are clamped to it instead of clipped
    p.depthClamp = shadow && depthClamp_;
    p.samples = std::max(1u, desc.samples);
    const bool hasDepth = desc.depth != rhi::Format::Undefined;
    const bool depthWrite = desc.depthWrite >= 0 ? desc.depthWrite == 1 : state.depthWrite;
    p.depthTest = hasDepth;
    p.depthWrite = hasDepth && (shadow || depthWrite);
    p.depthCompare = shadow ? rhi::CompareOp::LessOrEqual : compareOp(desc.depthTest >= 0 ? static_cast<DepthTest>(desc.depthTest) : state.depthTest);
    rhi::BlendState blendState;
    if (state.transparent) {
        blendState.enable = true;
        blendState.colorOp = rhi::BlendOp::Add;
        blendState.alphaOp = rhi::BlendOp::Add;
        blendState.srcAlpha = rhi::BlendFactor::One;
        blendState.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
        switch (state.blend) {
            case BlendMode::Premultiply:
                blendState.srcColor = rhi::BlendFactor::One;
                blendState.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
                break;
            case BlendMode::Additive:
                blendState.srcColor = rhi::BlendFactor::SrcAlpha;
                blendState.dstColor = rhi::BlendFactor::One;
                blendState.srcAlpha = rhi::BlendFactor::Zero;
                blendState.dstAlpha = rhi::BlendFactor::One;
                break;
            case BlendMode::Multiply:
                blendState.srcColor = rhi::BlendFactor::DstColor;
                blendState.dstColor = rhi::BlendFactor::Zero;
                blendState.srcAlpha = rhi::BlendFactor::Zero;
                blendState.dstAlpha = rhi::BlendFactor::One;
                break;
            default:
                blendState.srcColor = rhi::BlendFactor::SrcAlpha;
                blendState.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
                break;
        }
    }
    const bool hasColor = desc.color != rhi::Format::Undefined;
    const rhi::Format colorFormat = desc.color;
    std::array<rhi::BlendState, 8> targetBlends{};  // several targets (a G-buffer): written, not blended
    if (!desc.colors.empty() && desc.colors.size() <= targetBlends.size()) {
        p.colorFormats = desc.colors;
        p.blend = std::span<const rhi::BlendState>(targetBlends.data(), desc.colors.size());
    } else if (hasColor) {
        p.colorFormats = std::span<const rhi::Format>(&colorFormat, 1);
        p.blend = std::span<const rhi::BlendState>(&blendState, 1);
    }
    p.depthFormat = desc.depth;
    const rhi::PipelineLayout particles = source != ShaderVertexSource::Mesh ? particlePipelineLayout() : rhi::PipelineLayout{};
    p.layout = source != ShaderVertexSource::Mesh ? particles : layout_;
    if (source != ShaderVertexSource::Mesh && !particles) return {};
    p.name = desc.name.empty() ? nullptr : desc.name.c_str();
    p.asset = desc.asset;
    p.mode = desc.mode;
    return ctx_->createGraphicsPipeline(p);
}

rhi::Pipeline PipelineCache::createShaderPipeline(const CompiledShader& shader, std::string* error, ShaderHandle handle, uint64_t asset, bool background) {
    rhi::Device& device = *ctx_;
    rhi::ShaderModule vs = createModule(device, shader.vertexSpirv, shader.name + " (vertex)");
    rhi::ShaderModule ps = createModule(device, shader.fragmentSpirv, shader.name + " (fragment)");
    rhi::Pipeline pipeline = {};
    PipelineDesc d;
    d.name = shader.name;
    d.asset = handle != kNoShader && handle < shaders_.size() ? shaders_[handle].asset : asset;
    d.vs = vs;
    d.ps = ps;
    if (handle != kNoShader && handle < shaders_.size()) {
        d.vsEntry = shaders_[handle].vsEntry;
        d.psEntry = shaders_[handle].psEntry;
    }
    d.state = shader.state;
    d.vertexSource = shader.state.vertexSource;
    if (background) d.mode = rhi::PipelineMode::Background;
    if (shader.state.fullScreen) {
        d.meshes = false;
        d.depth = rhi::Format::Undefined;
    }
    if (vs && ps) pipeline = createPipeline(d);
    device.destroyShader(vs);
    device.destroyShader(ps);
    if (!pipeline && error) *error = "cannot create the pipeline of shader '" + shader.name + "' (invalid SPIR-V?)";
    return pipeline;
}

rhi::Pipeline MaterialSystem::pipelineFor(MaterialHandle material, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples) {
    if (material >= materials_.size() || !materials_[material].alive) material = 0;
    const ShaderHandle shader = materials_[material].shader;
    const rhi::Pipeline full = variantFor(shader, color, depth, depthTest, depthWrite, cull, samples, backgroundFor(material));
    return leanVariantFor(shader, full, {color, depth, depthTest, depthWrite, cull, std::max(1u, samples)});
}

bool MaterialSystem::backgroundFor(MaterialHandle material) const {
    return ctx_->pipelinePhase() == rhi::PipelinePhase::Gameplay && material < materials_.size() && skipsMissing(material);
}

void PipelineCache::recordRecipe(const GpuShader& s, PipelineRecipe::Kind kind, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite,
                                 int cull, uint32_t samples) {
    if (!recipeRecorder_ || !s.asset || ctx_->pipelinePhase() != rhi::PipelinePhase::Gameplay) return;
    PipelineRecipe r;
    r.shader = s.asset;
    r.kind = kind;
    r.color = color;
    r.depth = depth;
    r.depthTest = depthTest;
    r.depthWrite = depthWrite;
    r.cull = cull;
    r.samples = samples;
    recipeRecorder_(r);
}

rhi::Pipeline PipelineCache::createVariant(const GpuShader& s, const PipelineVariant& v, rhi::PipelineMode mode, uint32_t without) {
    rhi::Device& device = *ctx_;
    const CompiledShader& meta = *s.meta;
    const char* kind = without ? " (lean)" : " (variant)";
    rhi::ShaderModule vs = createModule(device, without ? withoutShaderFeatures(meta.vertexSpirv, without) : meta.vertexSpirv, meta.name + " (vertex)");
    rhi::ShaderModule ps = createModule(device, without ? withoutShaderFeatures(meta.fragmentSpirv, without) : meta.fragmentSpirv, meta.name + " (fragment)");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        PipelineDesc d;
        d.name = meta.name + kind;
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = s.psEntry;
        d.meshes = !meta.state.fullScreen;
        d.state = meta.state;
        d.vertexSource = meta.state.vertexSource;
        d.color = v.color;
        d.depth = v.depth;
        d.depthTest = v.depthTest;
        d.depthWrite = v.depthWrite;
        d.cull = v.cull;
        d.samples = v.samples;
        d.mode = mode;
        pipeline = createPipeline(d);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    return pipeline;
}

rhi::Pipeline PipelineCache::leanVariantFor(ShaderHandle handle, rhi::Pipeline full, const PipelineVariant& targets) {
    if (!full || lean_.missing() == 0) return full;
    GpuShader& s = shaders_[handle];
    if (s.meta->state.fullScreen) return full;
    if (s.features == UINT32_MAX) s.features = shaderFeatures(s.meta->fragmentSpirv) | shaderFeatures(s.meta->vertexSpirv);
    return s.lean.pick(lean_, full, s.features, [&](uint32_t without, rhi::PipelineMode mode) { return createVariant(s, targets, mode, without); });
}

rhi::Pipeline PipelineCache::variantFor(ShaderHandle handle, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples,
                                        bool background) {
    samples = std::max(1u, samples);
    if (handle >= shaders_.size() || !shaders_[handle].alive) return {};
    GpuShader& s = shaders_[handle];
    const bool fullScreen = s.meta->state.fullScreen;
    if (fullScreen) depth = rhi::Format::Undefined, depthTest = depthWrite = cull = -1;
    if (color == kHdrFormat && (depth == kDepthFormat || fullScreen) && depthTest < 0 && depthWrite < 0 && cull < 0 && samples == 1) return s.pipeline;
    for (const PipelineVariant& v : s.variants)
        if (v.color == color && v.depth == depth && v.depthTest == depthTest && v.depthWrite == depthWrite && v.cull == cull && v.samples == samples)
            return v.failed ? rhi::Pipeline{} : v.pipeline;
    PipelineVariant v;
    v.color = color;
    v.depth = depth;
    v.depthTest = depthTest;
    v.depthWrite = depthWrite;
    v.cull = cull;
    v.samples = samples;
    v.pipeline = createVariant(s, v, background ? rhi::PipelineMode::Background : rhi::PipelineMode::Default, 0);
    v.failed = !v.pipeline;
    if (v.failed) logWarn("shader '{}': no pipeline for these targets", s.meta->name);
    else recordRecipe(s, PipelineRecipe::Kind::Variant, color, depth, depthTest, depthWrite, cull, samples);
    s.variants.push_back(v);
    return v.pipeline;
}

rhi::Pipeline PipelineCache::shadowPipelineFor(ShaderHandle handle, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive) return {};
    GpuShader& s = shaders_[handle];
    // particles: only mesh particles cast shadows (quads and trails do not)
    const uint8_t source = s.meta->state.vertexSource;
    if (source != 0 && (source != static_cast<uint8_t>(ShaderVertexSource::ParticleMesh) || s.meta->state.transparent || !particlePipelineLayout()))
        return {};
    const rhi::Format format = shadowMapFormat();
    if (s.shadowPipeline && s.shadowFormat == format) return s.shadowPipeline;
    if (s.shadowFailed && s.shadowFormat == format) return {};
    rhi::Device& device = *ctx_;
    if (s.shadowPipeline) {
        rhi::Pipeline old = s.shadowPipeline;
        device.destroyPipeline(old);
        s.shadowPipeline = {};
    }
    s.shadowFormat = format;
    const CompiledShader& meta = *s.meta;
    // alpha clip needs the graph's fragment stage (psShadow); everything else is depth only
    const bool clip = meta.state.alphaClip && !meta.shadowSpirv.empty();
    rhi::ShaderModule vs = createModule(device, clip ? meta.vertexSpirv : withConstant(meta.vertexSpirv, kDepthOnlyConstant, true), meta.name + " (vertex)");
    rhi::ShaderModule ps = clip ? createModule(device, meta.shadowSpirv, meta.name + " (shadow)") : rhi::ShaderModule{};
    PipelineDesc d;
    d.name = meta.name + " (shadow)";
    d.asset = s.asset;
    d.vs = vs;
    d.ps = ps;
    d.psEntry = "psShadow";
    d.state = meta.state;
    d.color = rhi::Format::Undefined;
    d.depth = format;
    d.shadow = true;
    d.vertexSource = source;
    if (background) d.mode = rhi::PipelineMode::Background;
    if (vs && (ps || !clip)) s.shadowPipeline = createPipeline(d);
    device.destroyShader(vs);
    device.destroyShader(ps);
    s.shadowFailed = !s.shadowPipeline;
    if (s.shadowFailed) logWarn("shader '{}': no shadow pipeline (it casts no shadows)", meta.name);
    else recordRecipe(s, PipelineRecipe::Kind::Shadow, rhi::Format::Undefined, format, -1, -1, -1, 1);
    return s.shadowPipeline;
}

// The depth + normals prepass of a shader: its own vertex stage, the prepass fragment stage. None
// for transparent and full-screen shaders (they are not in the prepass).
uint32_t PipelineCache::msaaSamples() const {
    const uint32_t wanted = me::msaaSamples(antiAliasing());
    if (wanted <= 1) return 1;
    // the largest supported count up to the wanted one, else the smallest above it
    for (uint32_t n = wanted; n >= 2; n /= 2)
        if (msaaSupported_ & n) return n;
    for (uint32_t n = wanted * 2; n <= 8; n *= 2)
        if (msaaSupported_ & n) return n;
    return 1;
}

// Where a pipeline per sample count (1, 2, 4, 8) is kept.
static uint32_t sampleSlot(uint32_t samples) { return samples >= 8 ? 3 : samples >= 4 ? 2 : samples >= 2 ? 1 : 0; }

rhi::Pipeline PipelineCache::prepassPipelineFor(ShaderHandle handle, uint32_t samples, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive || prepassSpirv_.empty()) return {};
    GpuShader& s = shaders_[handle];
    // alpha-clipped shaders: the graph's psShadow (the same clip as the shadow maps), which writes the normal too
    // (docs/design/ssgi.md §2.2). Without them here the effects would see what is behind these surfaces.
    const bool clip = s.meta->state.alphaClip;
    const uint32_t slot = sampleSlot(samples);
    if (s.prepassPipeline[slot] || s.prepassFailed[slot]) return s.prepassPipeline[slot];
    const CompiledShader& meta = *s.meta;
    if (meta.state.transparent || meta.state.fullScreen || meta.state.vertexSource != 0 || (clip && meta.shadowSpirv.empty())) {
        s.prepassFailed[slot] = true;
        return {};
    }
    rhi::Device& device = *ctx_;
    rhi::ShaderModule vs = createModule(device, meta.vertexSpirv, meta.name + " (vertex)");
    rhi::ShaderModule ps = clip ? createModule(device, meta.shadowSpirv, meta.name + " (shadow)") : createModule(device, prepassSpirv_, "prepass.psPrepass");
    if (vs && ps) {
        PipelineDesc d;
        d.name = meta.name + " (prepass)";
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = clip ? "psShadow" : "psPrepass";
        d.state = meta.state;
        d.color = ScreenEffects::kNormalFormat;
        d.depth = kDepthFormat;
        d.depthWrite = 1;
        d.samples = 1u << slot;
        if (background) d.mode = rhi::PipelineMode::Background;
        s.prepassPipeline[slot] = createPipeline(d);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    s.prepassFailed[slot] = !s.prepassPipeline[slot];
    if (s.prepassPipeline[slot]) recordRecipe(s, PipelineRecipe::Kind::Prepass, ScreenEffects::kNormalFormat, kDepthFormat, -1, 1, -1, 1u << slot);
    return s.prepassPipeline[slot];
}

rhi::Pipeline PipelineCache::depthPipelineFor(ShaderHandle handle, uint32_t samples, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive) return {};
    GpuShader& s = shaders_[handle];
    const uint32_t slot = sampleSlot(samples);
    if (s.depthPipeline[slot] || s.depthFailed[slot]) return s.depthPipeline[slot];
    const CompiledShader& meta = *s.meta;
    const ShaderRenderState& state = meta.state;
    s.depthFailed[slot] = true;
    // (the opaque pass draws the surface again where it is the nearest: its test has to pass at the same depth)
    const bool sameDepthPasses = state.depthTest == DepthTest::LessEqual || state.depthTest == DepthTest::Equal;
    if (state.transparent || state.fullScreen || state.vertexSource != 0 || !state.depthWrite || !sameDepthPasses || (state.alphaClip && meta.shadowSpirv.empty())) return {};
    rhi::Device& device = *ctx_;
    rhi::ShaderModule vs = createModule(device, meta.vertexSpirv, meta.name + " (vertex)");
    rhi::ShaderModule ps = state.alphaClip ? createModule(device, meta.shadowSpirv, meta.name + " (shadow)") : rhi::ShaderModule{};
    if (vs && (ps || !state.alphaClip)) {
        PipelineDesc d;
        d.name = meta.name + " (depth)";
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = "psShadow";
        d.state = state;
        d.color = rhi::Format::Undefined;
        d.depth = kDepthFormat;
        d.depthTest = static_cast<int>(DepthTest::LessEqual);
        d.samples = 1u << slot;
        if (background) d.mode = rhi::PipelineMode::Background;
        s.depthPipeline[slot] = createPipeline(d);
    }
    device.destroyShader(vs);
    if (ps) device.destroyShader(ps);
    s.depthFailed[slot] = !s.depthPipeline[slot];
    return s.depthPipeline[slot];
}

rhi::Pipeline PipelineCache::surfaceLightPipelineFor(ShaderHandle handle, uint32_t samples, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive || surfaceLightSpirv_.empty()) return {};
    GpuShader& s = shaders_[handle];
    const uint32_t slot = sampleSlot(samples);
    if (s.lightPipeline[slot] || s.lightFailed[slot]) return s.lightPipeline[slot];
    const CompiledShader& meta = *s.meta;
    s.lightFailed[slot] = true;
    if (meta.state.transparent || meta.state.fullScreen || meta.state.vertexSource != 0) return {};
    rhi::Device& device = *ctx_;
    rhi::ShaderModule vs = createModule(device, meta.vertexSpirv, meta.name + " (vertex)");
    rhi::ShaderModule ps = createModule(device, surfaceLightSpirv_, "surfacelight.psSurfaceLight");
    if (vs && ps) {
        PipelineDesc d;
        d.name = meta.name + " (surface light)";
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = "psSurfaceLight";
        d.state = meta.state;
        d.color = kSurfaceLightFormat;
        d.depth = kDepthFormat;
        d.depthWrite = 0;
        // the depth has the holes of alpha-clipped surfaces, this fragment stage does not make them
        d.depthTest = static_cast<int>(meta.state.alphaClip ? DepthTest::Equal : DepthTest::LessEqual);
        d.samples = 1u << slot;
        if (background) d.mode = rhi::PipelineMode::Background;
        s.lightPipeline[slot] = createPipeline(d);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    s.lightFailed[slot] = !s.lightPipeline[slot];
    return s.lightPipeline[slot];
}

rhi::Pipeline PipelineCache::createGBuffer(const GpuShader& s, std::span<const rhi::Format> colors, uint32_t samples, rhi::PipelineMode mode, uint32_t without) {
    rhi::Device& device = *ctx_;
    const CompiledShader& meta = *s.meta;
    rhi::ShaderModule vs = createModule(device, meta.vertexSpirv, meta.name + " (vertex)");
    rhi::ShaderModule ps = createModule(device, without ? withoutShaderFeatures(meta.gbufferSpirv, without) : meta.gbufferSpirv, meta.name + " (G-buffer)");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        PipelineDesc d;
        d.name = meta.name + (without ? " (G-buffer, lean)" : " (G-buffer)");
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = "psGBuffer";
        d.state = meta.state;
        d.colors = colors;
        d.depth = kDepthFormat;
        d.samples = samples;
        d.mode = mode;
        pipeline = createPipeline(d);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    return pipeline;
}

rhi::Pipeline PipelineCache::leanGBufferFor(ShaderHandle handle, rhi::Pipeline full, std::span<const rhi::Format> colors, uint32_t samples) {
    if (!full || lean_.missing() == 0) return full;
    GpuShader& s = shaders_[handle];
    if (s.gbufferFeatures == UINT32_MAX) s.gbufferFeatures = shaderFeatures(s.meta->gbufferSpirv);
    return s.lean.pick(lean_, full, s.gbufferFeatures,
                       [&](uint32_t without, rhi::PipelineMode mode) { return createGBuffer(s, colors, 1u << sampleSlot(samples), mode, without); });
}

rhi::Pipeline PipelineCache::gbufferPipelineFor(ShaderHandle handle, std::span<const rhi::Format> colors, uint32_t samples, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive || colors.empty()) return {};
    GpuShader& s = shaders_[handle];
    const bool same = s.gbufferFormats.size() == colors.size() && std::equal(colors.begin(), colors.end(), s.gbufferFormats.begin());
    const uint32_t slot = sampleSlot(samples);
    if (same && (s.gbufferPipeline[slot] || s.gbufferFailed)) return s.gbufferPipeline[slot];
    rhi::Device& device = *ctx_;
    if (!same) {  // other targets than before (another lighting path)
        for (rhi::Pipeline& old : s.gbufferPipeline) {
            if (old) {
                s.lean.forget(device, old);
                device.destroyPipeline(old);
            }
            old = {};
        }
    }
    s.gbufferFormats.assign(colors.begin(), colors.end());
    s.gbufferFailed = true;
    const CompiledShader& meta = *s.meta;
    if (!surfacePictureEligible(meta)) return {};
    s.gbufferPipeline[slot] = createGBuffer(s, colors, 1u << slot, background ? rhi::PipelineMode::Background : rhi::PipelineMode::Default, 0);
    s.gbufferFailed = !s.gbufferPipeline[slot];
    if (s.gbufferFailed) logWarn("shader '{}': no G-buffer pipeline (it is lit forward)", meta.name);
    return s.gbufferPipeline[slot];
}

void SceneRenderer::drawPrepass(RGContext& c, size_t begin, size_t end, uint32_t cullView, bool normals) {
    if (begin >= end || (cullView > 0 && !build_.gpuCulling)) return;
    rhi::CommandList& cmd = c.cmd;
    if (build_.gpuCulling && (begin == 0 || begin == build_.gbufferCount) && end == build_.opaqueCount) {  // the camera's culled draws (as the opaque pass)
        drawCulled(cmd, cullView, normals ? CulledPass::Prepass : CulledPass::Depth, begin, end, {}, c.depthFormat, c.samples, build_.frameSet, build_.frameOffset);
        return;
    }
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    BoundMaterial bound;
    BoundMesh boundMesh;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    size_t first = begin;
    while (first < end) {
        size_t last = first;
        if (skinnedItem(first)) ++last;
        else
            while (last < end && sameDraw(first, last)) ++last;
        const MaterialHandle mat = sorted_[first].material;
        const MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const uint32_t count = static_cast<uint32_t>(last - first);
        const DrawItem& head = sorted_[first];
        const auto [firstIndex, indexCount] = itemIndices(head);
        const ShaderHandle shader = materials_[mat].shader;
        const rhi::Pipeline pipeline = !materials_[mat].textures ? rhi::Pipeline{}
                                       : normals                ? prepassPipelineFor(shader, c.samples, backgroundFor(mat))
                                                                : depthPipelineFor(shader, c.samples, backgroundFor(mat));
        if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
            bindMaterial(cmd, pipeline, mat, build_.frameSet, build_.frameOffset, bound);
            const int32_t firstVertex = bindMesh(cmd, first, mesh, mat, boundMesh);
            cmd.drawIndexed(indexCount, count, mesh.firstIndex + firstIndex, firstVertex, static_cast<uint32_t>(first));
        }
        first = last;
    }
}

void PipelineCache::destroyShadowPipelines() {
    rhi::Device& device = *ctx_;
    for (GpuShader& s : shaders_) {
        if (s.shadowPipeline) {
            rhi::Pipeline old = s.shadowPipeline;
            device.destroyPipeline(old);
        }
        s.shadowPipeline = {};
        s.shadowFormat = rhi::Format::Undefined;
        s.shadowFailed = false;
    }
}

}  // namespace me::render
