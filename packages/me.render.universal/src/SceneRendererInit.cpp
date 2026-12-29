#include "SceneRendererInternal.h"

namespace me::render {

// ================================================================================== init

SceneRenderer::SceneRenderer() : clusters_(std::make_unique<ClusteredLights>()) {}
SceneRenderer::~SceneRenderer() = default;

bool SceneRenderer::init(rhi::Device& context, const std::string& shaderDirectory, std::string* error, uint32_t maxMaterials) {
    ctx_ = &context;
    shaderDirectory_ = shaderDirectory;
    rhi::Device& device = *ctx_;
    // the start-up pipelines (built-in shaders, the modules' kernels) compile side by side on the
    // pipeline threads; what init() runs right away (sky tables, noise) waits only for its own
    rhi::AsyncPipelines async(device);
    const rhi::Caps& caps = device.caps();
    setBlockSupport(deviceBlockSupport(caps));  // compressed textures it cannot sample are unpacked while they load
    // the defaults within the tier too (setQuality / setShadowSettings limit what is set later)
    quality_ = tierLimits(quality_, caps.tier);
    shadowSettings_ = tierLimits(shadowSettings_, caps.tier);
    alignment_ = std::max({size_t{16}, static_cast<size_t>(caps.uniformOffsetAlignment), static_cast<size_t>(caps.storageOffsetAlignment)});
    depthClamp_ = caps.depthClamp;
    // MSAA: the counts usable for the HDR color, the depth and the normals (rendered, then sampled by the resolve)
    msaaSupported_ = caps.msaaSampleCounts;

    // --- shadow samplers (immutable in the frame set layout): hardware PCF compare + point
    {
        // Linear filtering of depth comparisons is required for D16 but optional for D32.
        shadowLinearFilter_ = device.linearFilter(rhi::Format::D32Float);
        rhi::SamplerDesc si;
        si.magFilter = si.minFilter = rhi::Filter::Linear;
        si.mipmapMode = rhi::MipmapMode::Nearest;
        si.addressU = si.addressV = si.addressW = rhi::AddressMode::ClampToEdge;
        si.compare = true;
        si.compareOp = rhi::CompareOp::LessOrEqual;  // lit when the receiver is not farther than the stored depth
        si.maxLod = 0.0f;
        rhi::SamplerDesc pi = si;
        pi.magFilter = pi.minFilter = rhi::Filter::Nearest;
        pi.compare = false;
        rhi::SamplerDesc ki;
        ki.magFilter = ki.minFilter = rhi::Filter::Linear;
        ki.mipmapMode = rhi::MipmapMode::Linear;
        ki.addressU = ki.addressV = ki.addressW = rhi::AddressMode::ClampToEdge;
        shadowCompareSampler_ = device.createSampler(si);
        shadowPointSampler_ = device.createSampler(pi);
        skySampler_ = device.createSampler(ki);
        ki.maxAnisotropy = 8.0f;  // (floors seen at flat angles)
        decalSampler_ = device.createSampler(ki);
        if (!decalSampler_ || !shadowCompareSampler_ || !shadowPointSampler_ || !skySampler_) {
            if (error) *error = "sampler (shadows)";
            return false;
        }
    }

    // --- resource set layouts: frame (+ material block, lights, clusters, shadows), material textures
    {
        // compute too: the volumetric fog lights its froxels with the scene's lights and shadows
        const rhi::ShaderStages stages = rhi::shader_stage::Vertex | rhi::shader_stage::Fragment | rhi::shader_stage::Compute;
        rhi::ResourceBinding b[kFrameBindings]{};
        b[0] = {0, rhi::ResourceType::UniformBufferDynamic, 1, stages, {}};  // camera or shadow view
        b[1] = {1, rhi::ResourceType::UniformBufferDynamic, 1, stages, {}};
        for (uint32_t i = 2; i < 6; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, stages, {}};
        b[6] = {6, rhi::ResourceType::SampledTexture, 1, stages, {}};
        b[7] = {7, rhi::ResourceType::SampledTexture, 1, stages, {}};
        b[8] = {8, rhi::ResourceType::Sampler, 1, stages, shadowCompareSampler_};
        b[9] = {9, rhi::ResourceType::Sampler, 1, stages, shadowPointSampler_};
        b[10] = {10, rhi::ResourceType::SampledTexture, 1, stages, {}};  // sky cubemap
        b[11] = {11, rhi::ResourceType::SampledTexture, 1, stages, {}};  // aerial perspective
        b[12] = {12, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // sky harmonics
        b[13] = {13, rhi::ResourceType::Sampler, 1, stages, skySampler_};
        b[14] = {14, rhi::ResourceType::SampledTexture, 1, stages, {}};  // fog volume
        b[15] = {15, rhi::ResourceType::SampledTexture, 1, stages, {}};  // cloud shadows
        b[16] = {16, rhi::ResourceType::SampledTexture, 1, stages, {}};  // ambient occlusion
        b[17] = {17, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space reflections
        b[18] = {18, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // lights of extensions (particle lights)
        b[19] = {19, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // their cluster bins
        b[20] = {20, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space shadows of the main light (contact)
        b[21] = {21, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space GI: luminance harmonics
        b[22] = {22, rhi::ResourceType::SampledTexture, 1, stages, {}};  // chroma, visibility, depth
        b[23] = {23, rhi::ResourceType::SampledTexture, 1, stages, {}};  // normals, history length
        b[24] = {24, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space reflections: last frame's color with mips
        b[25] = {25, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // per-entity material values (MaterialValues)
        b[26] = {26, rhi::ResourceType::SampledTexture, 1, stages, {}};  // light probes: table
        b[27] = {27, rhi::ResourceType::SampledTexture, 1, stages, {}};  // their light
        b[28] = {28, rhi::ResourceType::SampledTexture, 1, stages, {}};  // how far they see
        b[29] = {29, rhi::ResourceType::SampledTexture, 1, stages, {}};  // the cubes of the reflection probes
        b[30] = {36, rhi::ResourceType::SampledTexture, 1, stages, {}};  // lightmaps: light
        b[31] = {37, rhi::ResourceType::SampledTexture, 1, stages, {}};  // lightmaps: directions, openness, shadow masks
        b[32] = {30, rhi::ResourceType::SampledTexture, 1, stages, {}};  // the maps of the decals
        b[33] = {31, rhi::ResourceType::Sampler, 1, stages, decalSampler_};
        b[34] = {38, rhi::ResourceType::SampledTexture, 1, stages, {}};  // global illumination in the air, for transparent surfaces
        b[35] = {39, rhi::ResourceType::SampledTexture, 1, stages, {}};  // its memory of light, for leaves
        b[36] = {40, rhi::ResourceType::SampledTexture, 1, stages, {}};  // and how far its probes see
        b[37] = {41, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space GI: ledges narrower than its texels
        frameSetLayout_ = device.createSetLayout(b);
        if (!frameSetLayout_) {
            if (error) *error = "resource set layout (frame)";
            return false;
        }
    }
    {
        rhi::ResourceBinding b[kMaxMaterialTextures]{};
        for (uint32_t i = 0; i < kMaxMaterialTextures; ++i)
            b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment | rhi::shader_stage::Compute, {}};
        textureSetLayout_ = device.createSetLayout(b);
        if (!textureSetLayout_) {
            if (error) *error = "resource set layout (textures)";
            return false;
        }
    }
    {
        setsPerTexturePool_ = std::max(maxMaterials, 4u);
        texturePools_ = std::make_shared<std::vector<rhi::ResourceSetPool>>();
        rhi::ResourceSetPool pool;
        const rhi::ResourceSet first = allocateTextureSet(pool);  // (makes the first pool)
        if (!first) {
            if (error) *error = "resource set pool";
            return false;
        }
        device.freeSet(pool, first);
    }
    {
        // set 2: what a pass hands its shaders (full-screen passes: Blit Source, Scene Depth)
        rhi::ResourceBinding b[2]{};
        // compute too: visual effects read the scene depth in their simulation (depth collisions)
        for (uint32_t i = 0; i < 2; ++i)
            b[i] = {i, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment | rhi::shader_stage::Compute, {}};
        inputSetLayout_ = device.createSetLayout(b);
        if (!inputSetLayout_) {
            if (error) *error = "resource set layout (pass inputs)";
            return false;
        }
    }
    if (caps.resourceTables > 0) {
        // set 3: the textures of all materials (TextureTable), indexed by the shaders of shader graphs
        rhi::ResourceBinding b{0, rhi::ResourceType::CombinedTextureSampler, caps.resourceTables,
                               rhi::shader_stage::Vertex | rhi::shader_stage::Fragment | rhi::shader_stage::Compute, {}};
        b.table = true;
        textureTableLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(&b, 1), "material textures (table)");
        if (textureTableLayout_) textureTable_ = std::make_unique<TextureTable>(device, textureTableLayout_);
    }
    const rhi::PushConstantRange range{rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(PushData)};
    const rhi::ResourceSetLayout setLayouts[4] = {frameSetLayout_, textureSetLayout_, inputSetLayout_, textureTableLayout_};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(setLayouts, textureTable_ ? 4 : 3), std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!layout_) {
        if (error) *error = "pipeline layout";
        return false;
    }
    if (!createSkinning(shaderDirectory)) logWarn("GPU skinning is unavailable: skinned meshes are drawn in their bind pose");
    if (!createMotionPipeline(shaderDirectory)) logWarn("object motion vectors are unavailable: moving objects may smear with TAA");
    if (!createGpuDriven(shaderDirectory)) logWarn("GPU light assignment and culling are unavailable: both run on the CPU");

    // --- samplers [filter][wrap]
    if (!createSamplers(0.0f)) {
        if (error) *error = "sampler";
        return false;
    }
    // --- built-in textures: white, black, gray, flat normal (1x1)
    const uint8_t pixels[4][4] = {{255, 255, 255, 255}, {0, 0, 0, 255}, {128, 128, 128, 255}, {128, 128, 255, 255}};
    for (const auto& p : pixels) {
        TextureData t;
        t.width = t.height = 1;
        t.srgb = false;
        t.mips.push_back(std::vector<uint8_t>(p, p + 4));
        uploadTexture(t, 0);
    }
    if (textures_.size() < 4) {
        if (error) *error = "built-in textures";
        return false;
    }
    if (textureStreaming_.enabled) streamer_ = std::make_unique<TextureStreamer>(*ctx_);
    if (textureTable_ && !textureTable_->setFallback({textures_[0].serial, textures_[0].image.view, samplers_[1][0]})) {
        logWarn("no table of material textures: materials with different textures are drawn one by one");
        textureTable_.reset();  // (its set stays in the layout, unused)
    }

    // --- shaders: the grid and the default material
    const std::string dir = shaderDirectory + "/";
    const std::string spv = rhi::shaderFileSuffix(ctx_->caps());  // the tier's variant
    const std::vector<uint32_t> gridVS = readSpirv(dir + "scene.gridVS" + spv, error);
    const std::vector<uint32_t> gridPS = readSpirv(dir + "scene.gridPS" + spv, error);
    defaultVS_ = readSpirv(dir + "default.vsMain" + spv, error);
    {
        std::string prepassError;
        prepassSpirv_ = readSpirv(dir + "prepass.psPrepass" + spv, &prepassError);
        surfaceLightSpirv_ = readSpirv(dir + "surfacelight.psSurfaceLight" + spv, &prepassError);
        if (prepassSpirv_.empty()) logWarn("the depth prepass is unavailable ({}): no ambient occlusion and screen-space reflections", prepassError);
    }
    defaultPS_ = readSpirv(dir + "default.psMain" + spv, error);
    if (gridVS.empty() || gridPS.empty() || defaultVS_.empty() || defaultPS_.empty()) return false;
    {
        rhi::ShaderModule vs = createModule(device, gridVS, "grid.gridVS"), ps = createModule(device, gridPS, "grid.gridPS");
        ShaderRenderState grid;
        grid.transparent = true;
        grid.cull = CullMode::Off;
        grid.depthWrite = false;
        PipelineDesc d;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = "gridVS";
        d.psEntry = "gridPS";
        d.meshes = false;
        d.state = grid;
        d.name = "Editor grid";
        if (vs && ps) gridPipeline_ = createPipeline(d);
        device.destroyShader(vs);
        device.destroyShader(ps);
    }
    auto defaultShader = std::make_shared<CompiledShader>();
    defaultShader->name = "Default";
    defaultShader->state.bindPose = false;
    defaultShader->state.cull = CullMode::Off;  // imported models are not guaranteed to be closed / consistently wound
    defaultShader->vertexSpirv = defaultVS_;
    defaultShader->fragmentSpirv = defaultPS_;
    {
        // its G-buffer stage (lighting paths, LightingPath.h): optional, without it the default material is lit forward
        std::string gbufferError;
        defaultShader->gbufferSpirv = readSpirv(dir + "default.psGBuffer" + spv, &gbufferError);
    }
    GpuShader shader;
    shader.meta = defaultShader;
    shader.pipeline = createShaderPipeline(*defaultShader, error);
    shader.alive = true;
    shaders_.push_back(shader);
    GpuMaterial material;
    material.shader = 0;
    material.alive = true;
    materials_.push_back(material);
    if (!gridPipeline_ || !shaders_[0].pipeline) {
        if (error && error->empty()) *error = "pipeline creation failed";
        return false;
    }
    upload(makeCubeMesh());  // handle 0 (the cube of previews and particles; Models name BuiltinMesh::Cube)
    // --- the error material (error.slang: a magenta checker) and the error mesh (a cube drawn with it): what a Model
    // shows when its material or mesh is missing or broken (never a silent default)
    {
        auto errorShader = std::make_shared<CompiledShader>();
        errorShader->name = "Error";
        errorShader->state.cull = CullMode::Off;
        errorShader->state.bindPose = false;
        errorShader->vertexSpirv = readSpirv(dir + "error.vsMain" + spv, error);
        errorShader->fragmentSpirv = readSpirv(dir + "error.psMain" + spv, error);
        if (errorShader->vertexSpirv.empty() || errorShader->fragmentSpirv.empty()) return false;
        GpuShader es;
        es.meta = errorShader;
        es.alive = true;
        es.pipeline = createShaderPipeline(*errorShader, error);
        if (!es.pipeline) return false;
        errorShader_ = static_cast<ShaderHandle>(shaders_.size());
        shaders_.push_back(es);
        errorMaterial_ = createMaterial(errorShader_, MaterialFile{});
        errorMesh_ = upload(makeCubeMesh());
    }
    // --- the ghost material (ghost.slang): see-through copies of meshes (onion skin); optional
    {
        auto ghostShader = std::make_shared<CompiledShader>();
        ghostShader->name = "Ghost";
        ghostShader->state.transparent = true;
        ghostShader->state.depthWrite = false;
        ghostShader->state.bindPose = false;
        std::string ghostError;
        ghostShader->vertexSpirv = readSpirv(dir + "ghost.vsMain" + spv, &ghostError);
        ghostShader->fragmentSpirv = readSpirv(dir + "ghost.psMain" + spv, &ghostError);
        if (!ghostShader->vertexSpirv.empty() && !ghostShader->fragmentSpirv.empty()) {
            GpuShader gs;
            gs.meta = ghostShader;
            gs.alive = true;
            gs.pipeline = createShaderPipeline(*ghostShader, &ghostError);
            if (gs.pipeline) {
                const ShaderHandle handle = static_cast<ShaderHandle>(shaders_.size());
                shaders_.push_back(gs);
                ghostMaterial_ = createMaterial(handle, MaterialFile{});
            }
        }
        if (!ghostMaterial_) logWarn("renderer: no ghost material ({})", ghostError);
    }

    // --- built-in full-screen effects (renderer features): one shader each, one material each
    {
        const std::vector<uint32_t> fsVS = readSpirv(dir + "fullscreen.vsFullscreen" + spv, error);
        const char* entries[5] = {"psCopy", "psGrayscale", "psInvert", "psSepia", "psVignette"};
        const char* names[5] = {"Copy", "Grayscale", "Invert", "Sepia", "Vignette"};
        for (int i = 0; i < 5; ++i) {
            CompiledShader fx;
            fx.name = std::string("Built-in ") + names[i];
            fx.state.fullScreen = true;
            fx.state.depthWrite = false;
            fx.state.cull = CullMode::Off;
            fx.vertexSpirv = fsVS;
            fx.fragmentSpirv = readSpirv(dir + "fullscreen." + entries[i] + spv, error);
            ShaderProperty intensity;
            intensity.name = "Intensity";
            intensity.reference = "_Intensity";
            intensity.value = {1, 0, 0, 0};
            intensity.slider = true;
            fx.properties.push_back(intensity);
            fx.uniformBytes = 16;
            if (fx.vertexSpirv.empty() || fx.fragmentSpirv.empty()) return false;
            GpuShader gs;
            gs.meta = std::make_shared<CompiledShader>(fx);
            gs.vsEntry = "vsFullscreen";
            gs.psEntry = entries[i];
            gs.alive = true;
            shaders_.push_back(gs);
            const ShaderHandle sh = static_cast<ShaderHandle>(shaders_.size() - 1);
            shaders_[sh].pipeline = createShaderPipeline(*gs.meta, error, sh);
            if (!shaders_[sh].pipeline) return false;
            builtinShaders_[i] = sh;
            builtinMaterials_[i] = createMaterial(sh, MaterialFile{});
        }
        // the shadows' debug views (setShadowDebugView): optional, the renderer works without them
        std::string debugError;
        CompiledShader dbg;
        dbg.name = "Built-in Shadow Debug";
        dbg.state.fullScreen = true;
        dbg.state.depthWrite = false;
        dbg.state.cull = CullMode::Off;
        dbg.vertexSpirv = fsVS;
        dbg.fragmentSpirv = readSpirv(dir + "shadowdebug.psShadowDebug" + spv, &debugError);
        for (uint32_t i = 0; i < 2; ++i) {
            ShaderProperty p;
            p.name = i == 0 ? "Mode" : "Drawn";
            p.reference = i == 0 ? "_Mode" : "_Drawn";
            p.type = ShaderPropertyType::Vector4;
            p.offset = i * 16;
            p.exposed = false;
            dbg.properties.push_back(p);
        }
        dbg.uniformBytes = 32;
        if (!dbg.fragmentSpirv.empty()) {
            GpuShader gs;
            gs.meta = std::make_shared<CompiledShader>(dbg);
            gs.vsEntry = "vsFullscreen";
            gs.psEntry = "psShadowDebug";
            gs.alive = true;
            shaders_.push_back(gs);
            const ShaderHandle sh = static_cast<ShaderHandle>(shaders_.size() - 1);
            shaders_[sh].pipeline = createShaderPipeline(*gs.meta, &debugError, sh);
            if (shaders_[sh].pipeline) shadowDebugMaterial_ = createMaterial(sh, MaterialFile{});
        }
        if (!shadowDebugMaterial_) logWarn("shadow debug views are unavailable: {}", debugError);
    }
    graph_.init(context);
    post_ = std::make_unique<PostProcess>();
    {
        std::string postError;
        if (!post_->init(context, shaderDirectory, lean_, &postError)) {
            logWarn("post-processing is unavailable ({}): the image is shown without exposure and tonemapping", postError);
            post_->shutdown();
            post_.reset();
        }
    }
    sky_ = std::make_unique<Sky>();
    {
        std::string skyError;
        if (!sky_->init(context, post_.get(), &skyError)) {
            if (!sky_->bindings(0).harmonics) {
                if (error) *error = "sky placeholders: " + skyError;
                return false;
            }
            if (post_) logWarn("the sky is unavailable ({})", skyError);
        }
    }
    reflections_ = std::make_unique<ReflectionProbes>();
    {
        std::string probeError;
        if (!reflections_->init(context, post_.get(), &probeError)) {
            if (!reflections_->cubes()) {
                if (error) *error = probeError;
                return false;
            }
            if (post_) logWarn("reflection probes are unavailable ({})", probeError);
        }
    }
    decals_ = std::make_unique<Decals>();
    {
        std::string decalError;
        if (!decals_->init(context, post_.get(), &decalError)) {
            if (!decals_->maps()) {
                if (error) *error = decalError;
                return false;
            }
            if (post_) logWarn("decals are unavailable ({})", decalError);
        }
    }
    effects_ = std::make_unique<ScreenEffects>();
    {
        std::string fxError;
        if (!effects_->init(context, post_.get(), &fxError)) {
            if (!effects_->occlusionView(0)) {
                if (error) *error = "screen effect placeholders: " + fxError;
                return false;
            }
            if (post_) logWarn("screen-space effects are unavailable ({})", fxError);
        }
    }
    // screen-space global illumination (off unless a map turns it on): its placeholders are always bound
    ssgi_ = std::make_unique<ScreenSpaceGI>();
    {
        std::string ssgiError;
        if (!ssgi_->init(context, effects_.get(), frameSetLayout_, &ssgiError)) {
            if (!ssgi_->lightView(0)) {
                if (error) *error = "screen-space GI placeholders: " + ssgiError;
                return false;
            }
            if (post_) logWarn("screen-space global illumination is unavailable ({})", ssgiError);
        }
    }
    probes_ = std::make_unique<ProbeLights>();
    if (!probes_->init(context, error)) return false;
    probes_->screen().init(context, effects_.get(), frameSetLayout_);
    clouds_ = std::make_unique<Clouds>();
    {
        std::string cloudError;
        if (!clouds_->init(context, post_.get(), frameSetLayout_, &cloudError)) {
            if (!clouds_->shadowView(0)) {
                if (error) *error = "cloud placeholder: " + cloudError;
                return false;
            }
            if (post_) logWarn("clouds are unavailable ({})", cloudError);
        }
    }
    lensLight_ = std::make_unique<LensLight>();
    lensLight_->init(context, post_.get());
    fog_ = std::make_unique<Fog>();
    {
        std::string fogError;
        if (!fog_->init(context, post_.get(), frameSetLayout_, &fogError)) {
            if (!fog_->volumeView(0)) {
                if (error) *error = "fog placeholder: " + fogError;
                return false;
            }
            if (post_) logWarn("fog is unavailable ({})", fogError);
        }
    }

    // --- 1x1 shadow maps at depth 1 ("lit"): bound whenever there are no real ones
    {
        const rhi::TextureUsage usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
        if (!createImage(shadowMaps_.dummyArray, "Shadow map placeholder (array)", rhi::Format::D16Unorm, usage, rhi::aspect::Depth, 1, 1, 1, 1, true) ||
            !createImage(shadowMaps_.dummy, "Shadow map placeholder", rhi::Format::D16Unorm, usage, rhi::aspect::Depth, 1, 1)) {
            if (error) *error = "cannot create the shadow map placeholders";
            return false;
        }
        const rhi::Texture images[2] = {shadowMaps_.dummyArray.image, shadowMaps_.dummy.image};
        ctx_->immediate([&](rhi::CommandList& cmd) {
            for (rhi::Texture image : images) {
                rhi::imageBarrier(cmd, image, rhi::aspect::Depth, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0,
                                  rhi::stage::Clear, rhi::access::TransferWrite);
                cmd.clearDepth(image, rhi::Layout::TransferDst, 1.0f);
                rhi::imageBarrier(cmd, image, rhi::aspect::Depth, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Clear,
                                  rhi::access::TransferWrite, rhi::stage::VertexShader | rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
            }
        });
    }

    // GPU timing of the scene pass (optional: some devices have no timestamps on this queue).
    if (caps.timestamps && caps.timestampPeriodNs > 0.0f) {
        timestamps_ = device.createTimestampPool(kTimestampsPerFrame * rhi::Device::kFramesInFlight);
        if (timestamps_) timestampPeriodNs_ = caps.timestampPeriodNs;
    }
    return true;
}

}  // namespace me::render
