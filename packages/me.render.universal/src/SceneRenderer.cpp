#include "me/render/SceneRenderer.h"

#include "ClusteredForward.h"
#include "PostProcess.h"
#include "Clouds.h"
#include "Fog.h"
#include "ScreenEffects.h"
#include "ScreenSpaceGI.h"
#include "Sky.h"
#include "Vfx.h"
#include "Shadows.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

// Push constants of the editor grid (the only pipeline that does not use the frame data).
struct PushData {
    float c0[4], c1[4], c2[4], c3[4];  // view-projection matrix, column by column
    float cameraPos[4];                // xyz = camera position, w = grid extent
};
static_assert(sizeof(PushData) == 80);

// set 0, binding 0. Must match MEFrame in shaders/lib/me_core.slang (everything is float4, so
// the layout is the same under every buffer layout rule).
struct FrameData {
    float view[16], proj[16], viewProj[16], invView[16], invProj[16], invViewProj[16];  // column-major
    float cameraPos[4];     // xyz, w = 1 orthographic / 0 perspective
    float cameraDir[4];     // xyz = forward, w = vertical field of view (radians)
    float cameraParams[4];  // near, far, 1 / far, aspect
    float screen[4];        // width, height, 1 / width, 1 / height (pixels)
    float time[4];          // time, sin(time), cos(time), delta time
    float sunDir[4];        // xyz = towards the light, w = intensity
    float sunColor[4];      // linear rgb
    float ambientSky[4];    // linear rgb * intensity
    float ambientEquator[4];
    float ambientGround[4];
    float clusterGrid[4];   // clusters x, y, z, global (directional) lights
    float clusterDepth[4];  // slice = log(depth) * x + y; z = lights in total
    // shadows (me_shadows.slang)
    float shadowCaster[4];  // shadow pass: x = 0 camera / 1 cascade / 2 local light, y = depth bias (texels), w = texel size
    float shadowMain[4];    // x = cascades, y = strength, z = filter (0 PCF, 1 PCSS), w = PCF kernel
    float shadowFade[4];    // x = shadow distance, y = 1 / fade length, z = tan(sun angle / 2), w = cascade resolution
    float shadowAtlas[4];   // x = normal bias (texels), y = atlas size, z = 1 / atlas size, w = local PCF kernel
    float cascadeSplits[4];
    float cascadeTexel[4];
    float cascadeDepth[4];
    float cascades[16][4];  // 4 matrices, column by column
    float exposure[4];      // x = pre-exposure (lights are multiplied by it), y = 1 / x, z = its EV100
    // temporal anti-aliasing / motion vectors (view, proj and their products above are jittered)
    float prevViewProj[16];
    float viewProjNoJitter[16];
    float jitter[4];        // xy = this frame's clip-space jitter, zw = last frame's
    float sky[4];           // x = ambient + reflections from the sky, y = reflection multiplier, z = mips (roughness 0..1), w = ambient multiplier
    float atmosphere[4];    // x = aerial perspective slices (0 = off), y = km, z = in-scattering multiplier, w = distance scale
    float fog[16];          // fog0..fog3 (me_fog.slang; Fog::frameData)
    float clouds[8];        // cloudShadow, cloudShadow2 (me_lighting.slang; Clouds::frameData)
    float ao[4];            // x = 1 ambient occlusion (binding 16), y = how much it darkens direct light
    float ssr[4];           // x = 1 screen-space reflections (bindings 17, 24), y = min smoothness, z = color history exposure ratio, w = its last mip
    float vfx[4];           // x = 1 particle lights binned (bindings 18, 19), y = lights per cluster
    float origin[4];        // xyz = the render origin: world = render space + origin (camera-relative rendering)
    float screenShadows[4]; // x = 1 contact shadows of the main light (binding 20)
    float reserved0[4];     // always 0 (where shaders compiled with the removed probe GI read their "GI on" flag)
    float ssgi[4];          // x = 1 screen-space global illumination (bindings 21-23), y = intensity, zw = its resolution
};
static_assert(sizeof(FrameData) == 1344);

// One local light shadow view (MEShadowView in me_shadows.slang; std430, 96 bytes).
struct ShadowViewGpu {
    float viewProj[16];
    float rect[4];    // atlas uv: xy = corner, zw = size
    float params[4];  // x = world size of a texel 1 m from the light
};
static_assert(sizeof(ShadowViewGpu) == 96);

constexpr uint32_t kSetsPerPool = 16;
constexpr uint32_t kFrameBindings = 25;
constexpr uint32_t kTimestampsPerFrame = 3;  // start, shadows done, end

// 64-bit FNV-1a: what a cached shadow tile shows.
struct Hasher {
    uint64_t h = 1469598103934665603ull;
    void bytes(const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
    }
    template <class T>
    void value(const T& v) {
        bytes(&v, sizeof(T));
    }
};

std::vector<uint32_t> readSpirv(const std::string& path, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        if (error) *error = "shader not found: " + path;
        return {};
    }
    const size_t size = static_cast<size_t>(file.tellg());
    if (size == 0) {
        if (error) *error = "empty shader file: " + path;
        return {};
    }
    // SPIR-V words, or WGSL text padded with zeros to whole words (rhi::ShaderCode)
    std::vector<uint32_t> words((size + 3) / 4, 0u);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(size));
    return words;
}

rhi::ShaderModule createModule(rhi::Device& device, const std::vector<uint32_t>& code, const std::string& name) {
    if (code.empty()) return {};
    return device.createShader({code, {}}, name.c_str());
}

size_t alignUp(size_t v, size_t a) { return (v + a - 1) / a * a; }

rhi::CompareOp compareOp(DepthTest t) {
    switch (t) {
        case DepthTest::Less: return rhi::CompareOp::Less;
        case DepthTest::Equal: return rhi::CompareOp::Equal;
        case DepthTest::GreaterEqual: return rhi::CompareOp::GreaterOrEqual;
        case DepthTest::Greater: return rhi::CompareOp::Greater;
        case DepthTest::NotEqual: return rhi::CompareOp::NotEqual;
        case DepthTest::Always: return rhi::CompareOp::Always;
        case DepthTest::Never: return rhi::CompareOp::Never;
        default: return rhi::CompareOp::LessOrEqual;
    }
}

void copyMatrix(const Mat4& m, float out[16]) { std::memcpy(out, &m.m[0][0], sizeof(float) * 16); }

// Physical light units -> the value shaders multiply by (diffuse = albedo x N.L x value, no 1/pi),
// pre-exposed: lux / pi; a point or spot light of P lumens has P / 4pi candela; a one-sided area
// light (Lambertian) P / pi.
constexpr float kPi = 3.14159265358979f;

// Halton sequence (jitter of temporal anti-aliasing): low-discrepancy points in [0, 1).
float halton(uint32_t index, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    while (index > 0) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

// A projection moved by (x, y) in clip space (NDC units), for perspective and orthographic alike.
Mat4 jittered(Mat4 p, float x, float y) {
    for (int c = 0; c < 4; ++c) {
        p.m[c][0] += x * p.m[c][3];
        p.m[c][1] += y * p.m[c][3];
    }
    return p;
}
float shaderIntensity(const SceneLight& l, float preExposure) {
    switch (l.type) {
        case LightType::Directional: return l.intensity / kPi * preExposure;
        case LightType::Rect:
        case LightType::Disc: return l.intensity / (kPi * kPi * (l.twoSided ? 2.0f : 1.0f)) * preExposure;
        default: return l.intensity / (4.0f * kPi * kPi) * preExposure;
    }
}

}  // namespace

// ================================================================================== asset loader

AssetLoader defaultAssetLoader(const AssetDatabase& assets) {
    const AssetDatabase* db = &assets;
    AssetLoader loader;
    loader.material = [db](uint64_t id, MaterialFile& out) {
        const AssetInfo* info = db->find(id);
        if (!info) return false;
        if (info->type == AssetType::ShaderGraph) {
            out = MaterialFile{};
            out.shader = id;
            return true;
        }
        return info->type == AssetType::Material && readMaterialFile(info->path, out);
    };
    loader.shader = [db](uint64_t id, CompiledShader& out) { return readCompiledShader(db->importedPath(id, ".shader"), out); };
    loader.texture = [db](uint64_t id, TextureData& out) { return readTexture(db->importedPath(id, ".tex"), out); };
    loader.effect = [db](uint64_t id, vfx::CompiledEffect& out) { return vfx::readCompiledEffect(db->importedPath(id, ".vfxc"), out); };
    return loader;
}

// ================================================================================== init

SceneRenderer::SceneRenderer() : clusters_(std::make_unique<ClusteredLights>()), shadowPlanner_(std::make_unique<ShadowPlanner>()) {}
SceneRenderer::~SceneRenderer() = default;

bool SceneRenderer::init(rhi::Device& context, const std::string& shaderDirectory, std::string* error, uint32_t maxMaterials) {
    ctx_ = &context;
    rhi::Device& device = *ctx_;
    // the start-up pipelines (built-in shaders, the modules' kernels) compile side by side on the
    // pipeline threads; what init() runs right away (sky tables, noise) waits only for its own
    rhi::AsyncPipelines async(device);
    const rhi::Caps& caps = device.caps();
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
        if (!shadowCompareSampler_ || !shadowPointSampler_ || !skySampler_) {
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
        b[18] = {18, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // particle lights (visual effects)
        b[19] = {19, rhi::ResourceType::StorageBuffer, 1, stages, {}};   // their cluster bins
        b[20] = {20, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space shadows of the main light (contact)
        b[21] = {21, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space GI: luminance harmonics
        b[22] = {22, rhi::ResourceType::SampledTexture, 1, stages, {}};  // chroma, visibility, depth
        b[23] = {23, rhi::ResourceType::SampledTexture, 1, stages, {}};  // normals, history length
        b[24] = {24, rhi::ResourceType::SampledTexture, 1, stages, {}};  // screen-space reflections: last frame's color with mips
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
        const uint32_t kMaxSets = std::max(maxMaterials, 4u);
        const rhi::PoolSize sizes[1] = {{rhi::ResourceType::CombinedTextureSampler, kMaxSets * kMaxMaterialTextures}};
        descriptorPool_ = device.createSetPool(kMaxSets, sizes, true);
        if (!descriptorPool_) {
            if (error) *error = "resource set pool";
            return false;
        }
        poolRef_ = std::make_shared<rhi::ResourceSetPool>(descriptorPool_);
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
    const rhi::PushConstantRange range{rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(PushData)};
    const rhi::ResourceSetLayout setLayouts[3] = {frameSetLayout_, textureSetLayout_, inputSetLayout_};
    layout_ = device.createPipelineLayout({setLayouts, std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!layout_) {
        if (error) *error = "pipeline layout";
        return false;
    }
    if (!createSkinning(shaderDirectory)) logWarn("GPU skinning is unavailable: skinned meshes are drawn in their bind pose");
    if (!createMotionPipeline(shaderDirectory)) logWarn("object motion vectors are unavailable: moving objects may smear with TAA");

    // --- samplers [filter][wrap]
    for (int f = 0; f < 3; ++f)
        for (int w = 0; w < 3; ++w) {
            rhi::SamplerDesc si;
            si.magFilter = f == 0 ? rhi::Filter::Nearest : rhi::Filter::Linear;
            si.minFilter = si.magFilter;
            si.mipmapMode = f == 2 ? rhi::MipmapMode::Linear : rhi::MipmapMode::Nearest;
            const rhi::AddressMode mode = w == 0   ? rhi::AddressMode::Repeat
                                          : w == 1 ? rhi::AddressMode::ClampToEdge
                                                   : rhi::AddressMode::MirroredRepeat;
            si.addressU = si.addressV = si.addressW = mode;
            samplers_[f][w] = device.createSampler(si);
            if (!samplers_[f][w]) {
                if (error) *error = "sampler";
                return false;
            }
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

    // --- shaders: the grid and the default material
    const std::string dir = shaderDirectory + "/";
    const std::string spv = rhi::shaderFileSuffix(ctx_->caps());  // the tier's variant
    const std::vector<uint32_t> gridVS = readSpirv(dir + "scene.gridVS" + spv, error);
    const std::vector<uint32_t> gridPS = readSpirv(dir + "scene.gridPS" + spv, error);
    defaultVS_ = readSpirv(dir + "default.vsMain" + spv, error);
    {
        std::string prepassError;
        prepassSpirv_ = readSpirv(dir + "prepass.psPrepass" + spv, &prepassError);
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
    defaultShader->state.cull = CullMode::Off;  // imported models are not guaranteed to be closed / consistently wound
    defaultShader->vertexSpirv = defaultVS_;
    defaultShader->fragmentSpirv = defaultPS_;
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
        if (!post_->init(context, shaderDirectory, &postError)) {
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

    vfx_ = std::make_unique<Vfx>();
    {
        std::string vfxError;
        if (!vfx_->init(*this, shaderDirectory, &vfxError)) {
            logWarn("visual effects are unavailable ({})", vfxError);
            vfx_->shutdown();
            vfx_.reset();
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

rhi::Pipeline SceneRenderer::createPipeline(const PipelineDesc& desc) {
    const bool shadow = desc.shadow;
    const ShaderRenderState& state = desc.state;
    static const rhi::VertexBufferLayout bindings[3] = {
        {0, sizeof(MeshVertex), rhi::VertexRate::Vertex},
        {1, sizeof(SceneInstance), rhi::VertexRate::Instance},
        {2, sizeof(MeshVertex), rhi::VertexRate::Vertex},  // bind pose (skinned meshes: the stored vertices)
    };
    static const rhi::VertexAttribute attributes[10] = {
        {0, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {1, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, normal)},
        {2, 0, rhi::Format::RGBA8Unorm, offsetof(MeshVertex, color)},
        {3, 0, rhi::Format::RG32Float, offsetof(MeshVertex, uv)},
        {4, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {5, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {6, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, color)},
        {7, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
        {8, 2, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {9, 2, rhi::Format::RGB32Float, offsetof(MeshVertex, normal)},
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
    blendState.writeMask = desc.writeColor ? rhi::kColorAll : 0;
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
    if (hasColor) {
        p.colorFormats = std::span<const rhi::Format>(&colorFormat, 1);
        p.blend = std::span<const rhi::BlendState>(&blendState, 1);
    }
    p.depthFormat = desc.depth;
    p.layout = source != ShaderVertexSource::Mesh && vfx_ ? vfx_->pipelineLayout() : layout_;
    if (source != ShaderVertexSource::Mesh && !vfx_) return {};
    p.name = desc.name.empty() ? nullptr : desc.name.c_str();
    p.asset = desc.asset;
    p.mode = desc.mode;
    return ctx_->createGraphicsPipeline(p);
}

rhi::Pipeline SceneRenderer::createShaderPipeline(const CompiledShader& shader, std::string* error, ShaderHandle handle, uint64_t asset, bool background) {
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

rhi::Pipeline SceneRenderer::pipelineFor(MaterialHandle material, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples) {
    if (material >= materials_.size() || !materials_[material].alive) material = 0;
    return variantFor(materials_[material].shader, color, depth, depthTest, depthWrite, cull, samples, backgroundFor(material));
}

bool SceneRenderer::backgroundFor(MaterialHandle material) const {
    return ctx_->pipelinePhase() == rhi::PipelinePhase::Gameplay && material < materials_.size() && skipsMissing(material);
}

void SceneRenderer::recordRecipe(const GpuShader& s, PipelineRecipe::Kind kind, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite,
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

rhi::Pipeline SceneRenderer::variantFor(ShaderHandle handle, rhi::Format color, rhi::Format depth, int depthTest, int depthWrite, int cull, uint32_t samples,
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
    rhi::Device& device = *ctx_;
    PipelineVariant v;
    v.color = color;
    v.depth = depth;
    v.depthTest = depthTest;
    v.depthWrite = depthWrite;
    v.cull = cull;
    v.samples = samples;
    rhi::ShaderModule vs = createModule(device, s.meta->vertexSpirv, s.meta->name + " (vertex)");
    rhi::ShaderModule ps = createModule(device, s.meta->fragmentSpirv, s.meta->name + " (fragment)");
    if (vs && ps) {
        PipelineDesc d;
        d.name = s.meta->name + " (variant)";
        d.asset = s.asset;
        d.vs = vs;
        d.ps = ps;
        d.vsEntry = s.vsEntry;
        d.psEntry = s.psEntry;
        d.meshes = !fullScreen;
        d.state = s.meta->state;
        d.vertexSource = s.meta->state.vertexSource;
        d.color = color;
        d.depth = depth;
        d.depthTest = depthTest;
        d.depthWrite = depthWrite;
        d.cull = cull;
        d.samples = samples;
        if (background) d.mode = rhi::PipelineMode::Background;
        v.pipeline = createPipeline(d);
    }
    device.destroyShader(vs);
    device.destroyShader(ps);
    v.failed = !v.pipeline;
    if (v.failed) logWarn("shader '{}': no pipeline for these targets", s.meta->name);
    else recordRecipe(s, PipelineRecipe::Kind::Variant, color, depth, depthTest, depthWrite, cull, samples);
    s.variants.push_back(v);
    return v.pipeline;
}

rhi::Pipeline SceneRenderer::shadowPipelineFor(ShaderHandle handle, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive) return {};
    GpuShader& s = shaders_[handle];
    // particles: only mesh particles cast shadows (quads and trails do not)
    const uint8_t source = s.meta->state.vertexSource;
    if (source != 0 && (source != static_cast<uint8_t>(ShaderVertexSource::ParticleMesh) || s.meta->state.transparent || !vfx_))
        return {};
    const rhi::Format format = shadowMaps_.format;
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
    rhi::ShaderModule vs = createModule(device, meta.vertexSpirv, meta.name + " (vertex)");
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
// for transparent, full-screen and alpha-clipped shaders (they are not in the prepass).
uint32_t SceneRenderer::msaaSamples() const {
    const uint32_t wanted = me::msaaSamples(quality_.antiAliasing);
    if (wanted <= 1) return 1;
    // the largest supported count up to the wanted one, else the smallest above it
    for (uint32_t n = wanted; n >= 2; n /= 2)
        if (msaaSupported_ & n) return n;
    for (uint32_t n = wanted * 2; n <= 8; n *= 2)
        if (msaaSupported_ & n) return n;
    return 1;
}

rhi::Pipeline SceneRenderer::prepassPipelineFor(ShaderHandle handle, uint32_t samples, bool background) {
    if (handle >= shaders_.size() || !shaders_[handle].alive || prepassSpirv_.empty()) return {};
    GpuShader& s = shaders_[handle];
    // alpha-clipped shaders only when screen-space global illumination asks for them (docs/design/ssgi.md
    // §2.2): depth only, through the graph's psShadow (the same clip as the shadow maps); no normal is
    // written there (the effects rebuild it from the depth)
    const bool clip = s.meta->state.alphaClip;
    if (clip && !prepassAlphaClip_) return {};
    const uint32_t slot = samples >= 8 ? 3 : samples >= 4 ? 2 : samples >= 2 ? 1 : 0;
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
        d.writeColor = !clip;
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

void SceneRenderer::drawPrepass(RGContext& c, size_t begin, size_t end) {
    if (begin >= end) return;
    rhi::CommandList& cmd = c.cmd;
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    rhi::Pipeline boundPipeline = {};
    MaterialHandle boundMaterial = UINT32_MAX;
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
        const bool part = h == head.mesh && head.indexCount > 0 && uint64_t{head.firstIndex} + head.indexCount <= mesh.indexCount;
        const uint32_t indexCount = part ? head.indexCount : mesh.indexCount, firstIndex = part ? head.firstIndex : 0;
        const rhi::Pipeline pipeline = materials_[mat].textures ? prepassPipelineFor(materials_[mat].shader, c.samples, backgroundFor(mat)) : rhi::Pipeline{};
        if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
            if (pipeline != boundPipeline) {
                cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                boundPipeline = pipeline;
                boundMaterial = UINT32_MAX;
            }
            if (mat != boundMaterial) {
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(materialOffsets_[mat])};
                rhi::ResourceSet sets[2] = {build_.frameSet, materials_[mat].textures};
                cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                boundMaterial = mat;
            }
            bindMeshVertices(cmd, first, mesh);
            cmd.bindIndexBuffer(mesh.indices.buffer, 0, rhi::IndexType::Uint32);
            cmd.drawIndexed(indexCount, count, firstIndex, 0, static_cast<uint32_t>(first));
        }
        first = last;
    }
}

void SceneRenderer::destroyShadowPipelines() {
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

// ================================================================================== buffers & meshes

bool SceneRenderer::createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible) {
    out = Buffer{};
    out.buffer = ctx_->createBuffer({bytes, usage, hostVisible ? rhi::Memory::Upload : rhi::Memory::GpuOnly, name});
    if (!out.buffer) return false;
    out.mapped = ctx_->mapped(out.buffer);
    out.capacity = bytes;
    return true;
}

void SceneRenderer::destroyBufferLater(Buffer& buffer) {
    if (!buffer.buffer) return;
    ctx_->destroyBuffer(buffer.buffer);
    buffer = Buffer{};
}

MeshHandle SceneRenderer::upload(const MeshData& mesh) {
    GpuMesh gpu;
    const bool skinned = mesh.skinned() && skinPipeline_;
    const size_t vbytes = mesh.vertices.size() * sizeof(MeshVertex);
    const size_t ibytes = mesh.indices.size() * sizeof(uint32_t);
    const size_t sbytes = skinned ? mesh.skin.size() * sizeof(SkinVertex) : 0;
    // skinned meshes: the compute pass reads the vertices as a storage buffer
    // device addresses: visual effects read vertices / indices directly (Position: Mesh); the Compat
    // tier has none, effects bind the buffers as storage buffers instead
    const bool compat = ctx_->caps().tier == rhi::Tier::Compat;
    const rhi::BufferUsage vertexUsage = rhi::buffer_usage::Vertex | rhi::buffer_usage::TransferDst | rhi::buffer_usage::DeviceAddress |
                                           (skinned || compat ? rhi::buffer_usage::Storage : 0u);
    const rhi::BufferUsage indexUsage = rhi::buffer_usage::Index | rhi::buffer_usage::TransferDst | rhi::buffer_usage::DeviceAddress |
                                          (compat ? rhi::buffer_usage::Storage : 0u);
    Buffer staging;
    if (vbytes == 0 || ibytes == 0 || !createBuffer(gpu.vertices, "Mesh vertices", vbytes, vertexUsage, false) ||
        !createBuffer(gpu.indices, "Mesh indices", ibytes, indexUsage, false) ||
        (skinned && !createBuffer(gpu.skin, "Mesh skin weights", sbytes, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, false)) ||
        !createBuffer(staging, "Upload staging", vbytes + ibytes + sbytes, rhi::buffer_usage::TransferSrc, true)) {
        logError("mesh upload failed ({} vertices)", mesh.vertices.size());
        destroyBufferLater(gpu.vertices);
        destroyBufferLater(gpu.indices);
        destroyBufferLater(gpu.skin);
        destroyBufferLater(staging);
        return 0;
    }
    std::memcpy(staging.mapped, mesh.vertices.data(), vbytes);
    std::memcpy(static_cast<uint8_t*>(staging.mapped) + vbytes, mesh.indices.data(), ibytes);
    if (skinned) std::memcpy(static_cast<uint8_t*>(staging.mapped) + vbytes + ibytes, mesh.skin.data(), sbytes);
    ctx_->flush(staging.buffer, 0, vbytes + ibytes + sbytes);
    rhi::Buffer src = staging.buffer, vb = gpu.vertices.buffer, ib = gpu.indices.buffer, sb = gpu.skin.buffer;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::BufferCopy v{0, 0, vbytes};
        rhi::BufferCopy i{vbytes, 0, ibytes};
        cmd.copyBuffer(src, vb, std::span<const rhi::BufferCopy>(&v, 1));
        cmd.copyBuffer(src, ib, std::span<const rhi::BufferCopy>(&i, 1));
        if (sbytes) {
            rhi::BufferCopy w{vbytes + ibytes, 0, sbytes};
            cmd.copyBuffer(src, sb, std::span<const rhi::BufferCopy>(&w, 1));
        }
    });
    destroyBufferLater(staging);
    gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());
    gpu.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    gpu.submeshes = mesh.submeshes;
    if (skinned) {
        gpu.skinSet = ctx_->allocateSet(skinMeshPool_, skinMeshLayout_);
        if (gpu.skinSet) {
            rhi::ResourceWrite writes[2]{};
            for (uint32_t i = 0; i < 2; ++i) {
                writes[i].binding = i;
                writes[i].type = rhi::ResourceType::StorageBuffer;
                writes[i].buffer = i == 0 ? gpu.vertices.buffer : gpu.skin.buffer;
            }
            ctx_->updateSet(gpu.skinSet, writes);
            gpu.boneCount = mesh.boneCount;
        } else {
            gpu.skinSet = {};
            logWarn("skinned mesh: out of skinning descriptor sets, drawn in its bind pose");
        }
    }
    gpu.boundsMin = mesh.boundsMin;
    gpu.boundsMax = mesh.boundsMax;
    meshes_.push_back(gpu);
    return static_cast<MeshHandle>(meshes_.size() - 1);
}

MeshHandle SceneRenderer::addMesh(const MeshData& mesh) { return upload(mesh); }

// ================================================================================== loading in the background

// One worker thread reads mesh and texture files (the slow part: disk, decompression); the main
// thread uploads what it finished at the start of render(). A ticket per asset: invalidating an
// asset while it is read drops the result.
struct SceneRenderer::AsyncLoads {
    struct Job {
        bool texture = false;
        uint64_t id = 0;
        uint64_t ticket = 0;
        MeshLoader mesh;
        std::function<bool(uint64_t, TextureData&)> tex;
    };
    struct Done {
        bool texture = false;
        uint64_t id = 0;
        uint64_t ticket = 0;
        bool ok = false;
        MeshData mesh;
        TextureData tex;
    };
    std::mutex mutex;
    std::condition_variable wake, idle;
    std::deque<Job> jobs;
    std::deque<Done> done;
    int busy = 0;
    bool stop = false;
    std::thread thread;
    // main thread only: what is on its way
    std::unordered_map<uint64_t, uint64_t> meshTickets, textureTickets;
    uint64_t nextTicket = 1;

    AsyncLoads() : thread([this] { run(); }) {}
    ~AsyncLoads() {
        {
            std::lock_guard lock(mutex);
            stop = true;
            jobs.clear();
        }
        wake.notify_all();
        thread.join();
    }
    void run() {
        profiling::setThreadName("Asset loader");
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [this] { return stop || !jobs.empty(); });
            if (stop) return;
            Job job = std::move(jobs.front());
            jobs.pop_front();
            ++busy;
            lock.unlock();
            Done d;
            d.texture = job.texture;
            d.id = job.id;
            d.ticket = job.ticket;
            try {
                ME_PROFILE_SCOPE_VALUE("Assets: read file", job.id);  // the value: the asset id
                d.ok = job.texture ? (job.tex && job.tex(job.id, d.tex) && !d.tex.mips.empty())
                                   : (job.mesh && job.mesh(job.id, d.mesh) && !d.mesh.indices.empty());
            } catch (...) {
                d.ok = false;
            }
            lock.lock();
            done.push_back(std::move(d));
            --busy;
            idle.notify_all();
        }
    }
    void request(bool texture, uint64_t id, MeshLoader mesh, std::function<bool(uint64_t, TextureData&)> tex) {
        auto& tickets = texture ? textureTickets : meshTickets;
        if (tickets.contains(id)) return;
        const uint64_t ticket = nextTicket++;
        tickets[id] = ticket;
        {
            std::lock_guard lock(mutex);
            jobs.push_back({texture, id, ticket, std::move(mesh), std::move(tex)});
        }
        wake.notify_one();
    }
    // Waits for the file being read, forgets everything queued or finished.
    void drain() {
        std::unique_lock lock(mutex);
        jobs.clear();
        idle.wait(lock, [this] { return busy == 0; });
        done.clear();
        meshTickets.clear();
        textureTickets.clear();
    }
};

void SceneRenderer::setAsyncLoading(bool on) {
    if (on == (async_ != nullptr)) return;
    if (on) async_ = std::make_unique<AsyncLoads>();
    else async_.reset();
}

size_t SceneRenderer::loadingAssets() const { return async_ ? async_->meshTickets.size() + async_->textureTickets.size() : 0; }

void SceneRenderer::applyAsyncLoads() {
    ME_PROFILE_SCOPE("Assets: upload loaded");
    static const perf::MetricId uploads = perf::metric("Assets: time uploading", perf::Unit::Milliseconds, perf::Kind::Time, "Assets");
    perf::Measure measure(uploads);
    if (!async_ || (async_->meshTickets.empty() && async_->textureTickets.empty())) return;
    ME_PROFILE_SCOPE("Renderer: background loads");
    const auto start = std::chrono::steady_clock::now();
    const auto budget = std::chrono::milliseconds(4);  // uploads per call (the scene view and the game view each call)
    bool meshes = false, textures = false;
    for (;;) {
        AsyncLoads::Done d;
        {
            std::lock_guard lock(async_->mutex);
            if (async_->done.empty()) break;
            d = std::move(async_->done.front());
            async_->done.pop_front();
        }
        auto& tickets = d.texture ? async_->textureTickets : async_->meshTickets;
        auto it = tickets.find(d.id);
        if (it == tickets.end() || it->second != d.ticket) continue;  // invalidated meanwhile
        tickets.erase(it);
        if (d.texture) {
            texturesByAsset_[d.id] = d.ok ? storeTexture(d.tex, d.id) : 0;
            textures = true;
        } else {
            MeshHandle handle = d.ok ? upload(d.mesh) : 0;
            if (handle) meshes_[handle].asset = d.id;
            else handle = meshFailed(d.id);
            byAsset_[d.id] = handle;
            meshes = true;
        }
        if (std::chrono::steady_clock::now() - start > budget) break;
    }
    if (meshes) shadowPlanner_->clearCache();  // cached shadows were drawn without the new meshes
    if (textures)
        for (GpuMaterial& m : materials_)
            if (m.alive) m.dirty = true;  // their texture sets point at the defaults until now
}

MeshHandle SceneRenderer::meshFailed(uint64_t assetId) {
    auto [it, inserted] = meshErrors_.try_emplace(assetId, "the model is not imported or its mesh file cannot be read");
    if (inserted) logWarn("mesh {}: {} (drawn as the error mesh)", AssetDatabase::idToString(assetId), it->second);
    return errorMesh_;
}

std::string SceneRenderer::meshError(uint64_t assetId) const {
    if (assetId == 0) return "no mesh";
    auto it = meshErrors_.find(assetId);
    return it == meshErrors_.end() ? std::string() : it->second;
}

MeshHandle SceneRenderer::meshFor(uint64_t assetId) {
    if (assetId == 0) return kMeshNone;  // "none": nothing is drawn
    auto it = byAsset_.find(assetId);
    if (it != byAsset_.end()) return it->second;
    MeshHandle handle = 0;
    MeshData data;
    if (async_ && loader_ && !builtinMesh(assetId, data)) {
        async_->request(false, assetId, loader_, {});
        return kMeshLoading;
    }
    if (builtinMesh(assetId, data) || (loader_ && loader_(assetId, data) && !data.indices.empty())) handle = upload(data);
    if (handle) meshes_[handle].asset = assetId;
    else handle = meshFailed(assetId);
    byAsset_[assetId] = handle;  // the error mesh is cached too: no retry every frame until invalidated
    return handle;
}

void SceneRenderer::invalidateMesh(uint64_t assetId) {
    if (async_) async_->meshTickets.erase(assetId);  // a read on its way is dropped
    meshErrors_.erase(assetId);
    auto it = byAsset_.find(assetId);
    if (it == byAsset_.end()) return;
    if (it->second != 0 && it->second != errorMesh_) {
        GpuMesh& m = meshes_[it->second];
        destroyBufferLater(m.vertices);
        destroyBufferLater(m.indices);
        destroyBufferLater(m.skin);
        if (m.skinSet) {
            std::shared_ptr<rhi::ResourceSetPool> pool = skinPoolRef_;
            rhi::Device* device = ctx_;
            rhi::ResourceSet set = m.skinSet;
            ctx_->defer([pool, device, set] {
                if (pool && *pool) device->freeSet(*pool, set);
            });
            m.skinSet = {};
        }
        m.indexCount = 0;
        m.boneCount = 0;
    }
    byAsset_.erase(it);
}

void SceneRenderer::invalidateAllMeshes() {
    std::vector<uint64_t> ids;
    for (auto& [id, h] : byAsset_) ids.push_back(id);
    for (uint64_t id : ids) invalidateMesh(id);
}

const std::vector<SubMesh>& SceneRenderer::submeshes(MeshHandle mesh) const {
    static const std::vector<SubMesh> none;
    return mesh < meshes_.size() && meshes_[mesh].indexCount ? meshes_[mesh].submeshes : none;
}

void SceneRenderer::meshBounds(MeshHandle mesh, Vec3& mn, Vec3& mx) const {
    if (mesh >= meshes_.size()) mesh = 0;
    mn = meshes_.empty() ? Vec3{-0.5f, 0, -0.5f} : meshes_[mesh].boundsMin;
    mx = meshes_.empty() ? Vec3{0.5f, 1, 0.5f} : meshes_[mesh].boundsMax;
}

// ================================================================================== textures

TextureHandle SceneRenderer::uploadTexture(const TextureData& data, uint64_t asset) {
    GpuTexture tex;
    tex.width = data.width;
    tex.height = data.height;
    tex.asset = asset;
    const uint32_t mips = static_cast<uint32_t>(data.mips.size());
    const rhi::Format format = data.srgb ? rhi::Format::RGBA8Srgb : rhi::Format::RGBA8Unorm;
    size_t total = 0;
    for (const auto& m : data.mips) total += m.size();
    Buffer staging;
    if (mips == 0 || !createImage(tex.image, "Texture", format, rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst, rhi::aspect::Color,
                                  data.width, data.height, mips) ||
        !createBuffer(staging, "Upload staging", total, rhi::buffer_usage::TransferSrc, true)) {
        logError("texture upload failed ({}x{})", data.width, data.height);
        destroyImageLater(tex.image);
        destroyBufferLater(staging);
        return 0;
    }
    std::vector<rhi::BufferTextureCopy> copies;
    size_t offset = 0;
    uint32_t w = data.width, h = data.height;
    for (uint32_t i = 0; i < mips; ++i) {
        std::memcpy(static_cast<uint8_t*>(staging.mapped) + offset, data.mips[i].data(), data.mips[i].size());
        rhi::BufferTextureCopy c{};
        c.bufferOffset = offset;
        c.texture.mip = i;
        c.texture.width = w;
        c.texture.height = h;
        copies.push_back(c);
        offset += data.mips[i].size();
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    ctx_->flush(staging.buffer, 0, total);
    rhi::Texture image = tex.image.image;
    rhi::Buffer src = staging.buffer;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::TextureBarrier b;
        b.texture = image;
        b.srcStages = rhi::stage::None;
        b.dstStages = rhi::stage::AllTransfer;
        b.dstAccess = rhi::access::TransferWrite;
        b.oldLayout = rhi::Layout::Undefined;
        b.newLayout = rhi::Layout::TransferDst;
        b.mipCount = mips;
        b.layerCount = 1;
        cmd.barrier(b);
        cmd.copyBufferToTexture(src, image, rhi::Layout::TransferDst, copies);
        b.srcStages = rhi::stage::AllTransfer;
        b.srcAccess = rhi::access::TransferWrite;
        b.dstStages = rhi::stage::FragmentShader | rhi::stage::VertexShader;
        b.dstAccess = rhi::access::ShaderSampledRead;
        b.oldLayout = rhi::Layout::TransferDst;
        b.newLayout = rhi::Layout::ShaderReadOnly;
        cmd.barrier(b);
    });
    destroyBufferLater(staging);
    textures_.push_back(tex);
    return static_cast<TextureHandle>(textures_.size() - 1);
}

void SceneRenderer::destroyTexture(GpuTexture& texture) {
    destroyImageLater(texture.image);
    texture = GpuTexture{};
}

TextureHandle SceneRenderer::storeTexture(const TextureData& data, uint64_t assetId) {
    // reuse a free slot (a texture dropped after re-import)
    for (TextureHandle i = 4; i < textures_.size(); ++i)
        if (!textures_[i].image.image) {
            TextureHandle fresh = uploadTexture(data, assetId);
            if (!fresh) return 0;
            textures_[i] = textures_[fresh];
            textures_.pop_back();
            return i;
        }
    return uploadTexture(data, assetId);
}

TextureHandle SceneRenderer::textureFor(uint64_t assetId) {
    if (assetId == 0) return 0;
    auto it = texturesByAsset_.find(assetId);
    if (it != texturesByAsset_.end()) return it->second;
    if (async_ && assetLoader_.texture) {  // read in the background: the default until it is there
        async_->request(true, assetId, {}, assetLoader_.texture);
        return 0;
    }
    TextureHandle handle = 0;
    TextureData data;
    if (assetLoader_.texture && assetLoader_.texture(assetId, data) && !data.mips.empty()) handle = storeTexture(data, assetId);
    texturesByAsset_[assetId] = handle;
    return handle;
}

rhi::TextureView SceneRenderer::textureView(uint64_t assetId, uint32_t* width, uint32_t* height) {
    const TextureHandle t = textureFor(assetId);
    if (t == 0 || t >= textures_.size()) return {};
    if (width) *width = textures_[t].width;
    if (height) *height = textures_[t].height;
    return textures_[t].image.view;
}

rhi::Sampler SceneRenderer::samplerFor(SamplerFilter filter, SamplerWrap wrap) const {
    return samplers_[std::min<int>(static_cast<int>(filter), 2)][std::min<int>(static_cast<int>(wrap), 2)];
}

// ================================================================================== shaders & materials

ShaderHandle SceneRenderer::shaderFor(uint64_t assetId, std::string* error, bool background) {
    auto it = shadersByAsset_.find(assetId);
    if (it != shadersByAsset_.end()) return it->second;
    auto meta = std::make_shared<CompiledShader>();
    ShaderHandle handle = 0;
    if (!assetLoader_.shader || !assetLoader_.shader(assetId, *meta)) {
        if (error) *error = "the shader graph is not compiled (open it and fix its errors, or reimport it)";
    } else if (ctx_->caps().backend == rhi::Backend::WebGPU && !meta->useWebGpuStages()) {
        if (error) *error = "the shader graph was compiled without its WebGPU stages (reimport it)";
    } else if (ctx_->caps().backend != rhi::Backend::WebGPU && ctx_->caps().tier == rhi::Tier::Compat && !meta->useCompatStages()) {
        if (error) *error = "the shader graph was compiled without the Compat tier's stages (reimport it)";
    } else if (rhi::Pipeline pipeline = createShaderPipeline(*meta, error, kNoShader, assetId, background)) {
        GpuShader s;
        s.meta = meta;
        s.pipeline = pipeline;
        s.asset = assetId;
        s.alive = true;
        recordRecipe(s, PipelineRecipe::Kind::Main, kHdrFormat, kDepthFormat, -1, -1, -1, 1);
        handle = static_cast<ShaderHandle>(shaders_.size());
        for (ShaderHandle i = 1; i < shaders_.size(); ++i)
            if (!shaders_[i].alive && !shaders_[i].pipeline) {
                handle = i;
                break;
            }
        if (handle == shaders_.size()) shaders_.push_back(s);
        else shaders_[handle] = s;
    }
    shadersByAsset_[assetId] = handle;  // 0 = failed (cached until invalidated)
    return handle;
}

ShaderHandle SceneRenderer::createShader(const CompiledShader& source, std::string* error) {
    // the stages of this device's tier (a visual effect's shaders arrive with them chosen already)
    auto meta = std::make_shared<CompiledShader>(source);
    if (ctx_->caps().backend == rhi::Backend::WebGPU) {
        if (!meta->wgslVertex.empty()) meta->useWebGpuStages();
    } else if (ctx_->caps().tier == rhi::Tier::Compat && !meta->compatVertexSpirv.empty()) {
        meta->useCompatStages();
    }
    rhi::Pipeline pipeline = createShaderPipeline(*meta, error);
    if (!pipeline) return 0;
    GpuShader s;
    s.meta = std::move(meta);
    s.pipeline = pipeline;
    s.alive = true;
    for (ShaderHandle i = 1; i < shaders_.size(); ++i)
        if (!shaders_[i].alive && !shaders_[i].pipeline) {
            shaders_[i] = s;
            return i;
        }
    shaders_.push_back(s);
    return static_cast<ShaderHandle>(shaders_.size() - 1);
}

void SceneRenderer::destroyShader(ShaderHandle handle) {
    if (handle == 0 || handle >= shaders_.size() || !shaders_[handle].alive) return;
    GpuShader& s = shaders_[handle];
    rhi::Device& device = *ctx_;
    rhi::Pipeline pipeline = s.pipeline;
    if (pipeline) device.destroyPipeline(pipeline);
    rhi::Pipeline shadowPipeline = s.shadowPipeline;
    if (shadowPipeline) device.destroyPipeline(shadowPipeline);
    for (rhi::Pipeline prepassPipeline : s.prepassPipeline)
        if (prepassPipeline) device.destroyPipeline(prepassPipeline);
    for (const PipelineVariant& v : s.variants)
        if (rhi::Pipeline p = v.pipeline) device.destroyPipeline(p);
    s = GpuShader{};
    // materials still pointing at it fall back to the default shader
    for (GpuMaterial& m : materials_)
        if (m.alive && m.shader == handle) {
            m.shader = 0;
            m.dirty = true;
        }
}

MaterialHandle SceneRenderer::allocMaterial() {
    for (MaterialHandle i = 1; i < materials_.size(); ++i)
        if (!materials_[i].alive && !materials_[i].textures) return i;
    materials_.emplace_back();
    return static_cast<MaterialHandle>(materials_.size() - 1);
}

MaterialHandle SceneRenderer::materialFor(uint64_t assetId) {
    if (!ctx_) return 0;
    if (assetId == static_cast<uint64_t>(BuiltinMaterial::DefaultLit)) return 0;  // the default material (its parts: their own)
    if (assetId == 0) return errorMaterial_;                                       // "none": visibly so
    auto it = materialsByAsset_.find(assetId);
    if (it != materialsByAsset_.end()) return it->second;
    MaterialHandle handle = 0;
    std::string error;
    MaterialFile file;
    if (!assetLoader_.material || !assetLoader_.material(assetId, file)) {
        error = "not a material or shader graph";
    } else if (file.shader == 0) {
        error = "the material has no shader graph";
    } else if (ShaderHandle shader = shaderFor(file.shader, &error,
                                              ctx_->pipelinePhase() == rhi::PipelinePhase::Gameplay &&
                                                  (file.missingPipeline == 2 || (file.missingPipeline == 0 && missingPolicy_ == MissingPipelinePolicy::SkipUntilReady)))) {
        handle = allocMaterial();
        GpuMaterial& m = materials_[handle];
        m = GpuMaterial{};
        m.shader = shader;
        m.missingPipeline = file.missingPipeline;
        m.values = std::move(file);
        m.asset = assetId;
        m.alive = true;
    }
    if (handle == 0) {
        auto [entry, inserted] = materialErrors_.insert_or_assign(assetId, error);
        if (inserted) logWarn("material {}: {} (drawn with the error material)", AssetDatabase::idToString(assetId), error);
        handle = errorMaterial_;  // a broken material shows, it is never replaced by a default silently
    } else {
        materialErrors_.erase(assetId);
    }
    materialsByAsset_[assetId] = handle;
    return handle;
}

std::string SceneRenderer::materialError(uint64_t assetId) const {
    if (assetId == 0) return "no material";
    auto it = materialErrors_.find(assetId);
    return it == materialErrors_.end() ? std::string() : it->second;
}

MaterialHandle SceneRenderer::createMaterial(ShaderHandle shader, const MaterialFile& values) {
    MaterialHandle handle = allocMaterial();
    GpuMaterial& m = materials_[handle];
    m = GpuMaterial{};
    m.shader = shader < shaders_.size() && shaders_[shader].alive ? shader : 0;
    m.values = values;
    m.alive = true;
    return handle;
}

void SceneRenderer::updateMaterial(MaterialHandle handle, const MaterialFile& values) {
    if (handle == 0 || handle == errorMaterial_ || handle >= materials_.size() || !materials_[handle].alive) return;  // shared: never edited
    materials_[handle].values = values;
    materials_[handle].dirty = true;
}

void SceneRenderer::freeSetLater(rhi::ResourceSet set) {
    if (!set) return;
    // The pool may be gone by the time this runs (shutdown): the shared handle says so.
    rhi::Device* device = ctx_;
    std::shared_ptr<rhi::ResourceSetPool> pool = poolRef_;
    ctx_->defer([device, pool, set] {
        if (*pool) device->freeSet(*pool, set);
    });
}

MaterialHandle SceneRenderer::createMaterialFrom(uint64_t assetId) {
    const MaterialHandle shared = materialFor(assetId);
    if (shared == 0 && assetId != 0) return 0;
    return createMaterial(materials_[shared].shader, materials_[shared].values);
}

void SceneRenderer::setMaterialValue(MaterialHandle handle, const std::string& reference, std::array<float, 4> value) {
    if (handle >= materials_.size() || !materials_[handle].alive) return;
    MaterialFile values = materials_[handle].values;
    values.values[reference] = value;
    updateMaterial(handle, values);
}

void SceneRenderer::destroyMaterial(MaterialHandle handle) {
    if (handle == 0 || handle >= materials_.size() || !materials_[handle].alive) return;
    GpuMaterial& m = materials_[handle];
    freeSetLater(m.textures);
    m = GpuMaterial{};
}

void SceneRenderer::dropAssetMaterials() {
    for (MaterialHandle i = 1; i < materials_.size(); ++i) {
        if (!materials_[i].alive) continue;
        if (materials_[i].asset) destroyMaterial(i);
        else materials_[i].dirty = true;  // previews: re-resolve their textures
    }
    materialsByAsset_.clear();
    materialErrors_.clear();
}

void SceneRenderer::invalidateAsset(uint64_t assetId) {
    if (!ctx_ || assetId == 0) return;
    shadowPlanner_->clearCache();  // handles of meshes / shaders may be reused for different content
    if (async_) async_->textureTickets.erase(assetId);
    invalidateMesh(assetId);
    if (auto it = texturesByAsset_.find(assetId); it != texturesByAsset_.end()) {
        if (it->second >= 4) destroyTexture(textures_[it->second]);
        texturesByAsset_.erase(it);
    }
    if (auto it = shadersByAsset_.find(assetId); it != shadersByAsset_.end()) {
        if (it->second) destroyShader(it->second);
        shadersByAsset_.erase(it);
    }
    if (vfx_) vfx_->invalidate(assetId);
    for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(assetId);
    dropAssetMaterials();
}

void SceneRenderer::invalidateAllAssets() {
    if (!ctx_) return;
    if (async_) async_->drain();  // the loaders may read the project that is about to close
    shadowPlanner_->clearCache();
    invalidateAllMeshes();
    for (auto& [id, h] : texturesByAsset_)
        if (h >= 4) destroyTexture(textures_[h]);
    texturesByAsset_.clear();
    for (auto& [id, h] : shadersByAsset_)
        if (h) destroyShader(h);
    shadersByAsset_.clear();
    if (vfx_) vfx_->invalidateAll();
    for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(0);
    dropAssetMaterials();
}

void SceneRenderer::prepareMaterial(GpuMaterial& m) {
    if (!m.dirty) return;
    m.dirty = false;
    const CompiledShader& shader = *shaders_[m.shader].meta;
    buildMaterialBlock(shader, &m.values, m.block);
    std::vector<AssetId> ids;
    materialTextures(shader, &m.values, ids);

    rhi::ResourceWrite images[kMaxMaterialTextures];
    for (uint32_t i = 0; i < kMaxMaterialTextures; ++i) {
        images[i].binding = i;
        images[i].type = rhi::ResourceType::CombinedTextureSampler;
        images[i].sampler = samplers_[1][0];
        images[i].view = textures_[0].image.view;
    }
    for (const ShaderProperty& p : shader.properties) {
        if (p.type != ShaderPropertyType::Texture2D || p.slot < 0 || p.slot >= static_cast<int32_t>(kMaxMaterialTextures)) continue;
        const AssetId id = static_cast<size_t>(p.slot) < ids.size() ? ids[static_cast<size_t>(p.slot)] : 0;
        TextureHandle t = textureFor(id);
        if (t == 0 || !textures_[t].image.view) t = static_cast<TextureHandle>(p.textureDefault);  // built-in 0..3
        const GpuTexture& tex = textures_[t];
        images[p.slot].sampler = samplerFor(p.filter, p.wrap);
        images[p.slot].view = tex.image.view;
        if (p.offset + 16 <= m.block.size()) {
            const float texel[4] = {1.0f / static_cast<float>(tex.width), 1.0f / static_cast<float>(tex.height), static_cast<float>(tex.width),
                                    static_cast<float>(tex.height)};
            std::memcpy(m.block.data() + p.offset, texel, sizeof(texel));
        }
    }

    // A set in use by a frame in flight must not change: always write a fresh one.
    freeSetLater(m.textures);
    m.textures = ctx_->allocateSet(descriptorPool_, textureSetLayout_);
    if (!m.textures) {
        logError("out of material descriptor sets");
        return;
    }
    ctx_->updateSet(m.textures, images);
}

// ================================================================================== target

bool SceneRenderer::createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, rhi::Aspect aspect, uint32_t width,
                                uint32_t height, uint32_t mips, uint32_t layers, bool arrayView) {
    rhi::TextureDesc td;
    td.format = format;
    td.width = width;
    td.height = height;
    td.mips = mips;
    td.layers = layers;
    td.usage = usage;
    td.dedicated = (usage & (rhi::texture_usage::ColorAttachment | rhi::texture_usage::DepthStencilAttachment)) != 0;
    td.name = name;
    out.image = ctx_->createTexture(td);
    if (!out.image) return false;
    rhi::ViewDesc vd;
    vd.type = arrayView ? rhi::ViewType::Tex2DArray : rhi::ViewType::Tex2D;
    vd.aspect = aspect;
    vd.mipCount = mips;
    vd.layerCount = layers;
    out.view = ctx_->createView(out.image, vd);
    return static_cast<bool>(out.view);
}

// ================================================================================== shadow maps

void SceneRenderer::setShadowSettings(const ShadowSettings& settings) {
    shadowSettings_ = tierLimits(settings, ctx_ ? ctx_->caps().tier : rhi::Tier::Full);
    shadowsConfigured_ = true;
}

void SceneRenderer::setQuality(const QualityLevel& quality) { quality_ = tierLimits(quality, ctx_ ? ctx_->caps().tier : rhi::Tier::Full); }

QualityLevel SceneRenderer::tierLimits(const QualityLevel& quality, rhi::Tier tier) {
    QualityLevel q = quality;
    if (tier != rhi::Tier::Compat) return q;
    q.cloudsQuality = std::min(q.cloudsQuality, 1u);
    q.fogTileSize = std::max(q.fogTileSize, 16u);
    q.fogSlices = std::min(q.fogSlices, 32u);
    q.ambientOcclusion = false;
    q.screenSpaceReflections = false;
    q.ssgiQuality = std::min(q.ssgiQuality, 2u);  // Medium at most (docs/design/ssgi.md §10)
    q.waterQuality = std::min(q.waterQuality, 1u);
    return q;
}

ShadowSettings SceneRenderer::tierLimits(const ShadowSettings& shadows, rhi::Tier tier) {
    ShadowSettings s = shadows;
    if (tier == rhi::Tier::Compat) s.cascadeCount = std::min(s.cascadeCount, 2u);
    return s;
}

void SceneRenderer::destroyShadowMaps() {
    for (rhi::TextureView v : shadowMaps_.cascadeLayers) ctx_->destroyView(v);
    shadowMaps_.cascadeLayers.clear();
    destroyImageLater(shadowMaps_.cascades);
    destroyImageLater(shadowMaps_.atlas);
    shadowMaps_.cascadeCount = shadowMaps_.cascadeResolution = shadowMaps_.atlasSize = 0;
    shadowPlanner_->clearCache();
}

bool SceneRenderer::ensureShadowMaps() {
    if (!shadowsConfigured_ || !shadowSettings_.enabled) {
        if (shadowMaps_.cascades.image || shadowMaps_.atlas.image) destroyShadowMaps();  // give the memory back
        return false;
    }
    const ShadowSettings& s = shadowSettings_;
    // D32 without linear comparison filtering (rare, mobile): D16 keeps hardware PCF working
    const rhi::Format format = s.precision == ShadowPrecision::Depth16 || !shadowLinearFilter_ ? rhi::Format::D16Unorm : rhi::Format::D32Float;
    const uint32_t cascades = std::clamp<uint32_t>(s.cascadeCount, 1, ShadowPlanner::kMaxCascades);
    if (shadowMaps_.cascades.image && shadowMaps_.atlas.image && shadowMaps_.format == format && shadowMaps_.cascadeCount == cascades &&
        shadowMaps_.cascadeResolution == s.cascadeResolution && shadowMaps_.atlasSize == s.atlasSize)
        return true;

    destroyShadowMaps();
    if (shadowMaps_.format != format) destroyShadowPipelines();  // pipelines are made for one depth format
    shadowMaps_.format = format;
    const rhi::TextureUsage usage = rhi::texture_usage::DepthStencilAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    if (!createImage(shadowMaps_.cascades, "Shadow Cascades", format, usage, rhi::aspect::Depth, s.cascadeResolution, s.cascadeResolution, 1, cascades, true) ||
        !createImage(shadowMaps_.atlas, "Shadow Atlas", format, usage, rhi::aspect::Depth, s.atlasSize, s.atlasSize)) {
        logError("cannot create shadow maps ({} x {}^2 cascades, {}^2 atlas): shadows are off", cascades, s.cascadeResolution, s.atlasSize);
        destroyShadowMaps();
        shadowSettings_.enabled = false;  // until the settings change
        return false;
    }
    for (uint32_t i = 0; i < cascades; ++i) {
        rhi::ViewDesc vd;
        vd.aspect = rhi::aspect::Depth;
        vd.mipCount = 1;
        vd.baseLayer = i;
        vd.layerCount = 1;
        shadowMaps_.cascadeLayers.push_back(ctx_->createView(shadowMaps_.cascades.image, vd));
    }
    shadowMaps_.cascadeCount = cascades;
    shadowMaps_.cascadeResolution = s.cascadeResolution;
    shadowMaps_.atlasSize = s.atlasSize;
    // Start cleared ("lit") and readable: the atlas keeps tiles between frames, so it is never
    // discarded later.
    const rhi::Texture images[2] = {shadowMaps_.cascades.image, shadowMaps_.atlas.image};
    ctx_->immediate([&](rhi::CommandList& cmd) {
        for (rhi::Texture image : images) {
            rhi::imageBarrier(cmd, image, rhi::aspect::Depth, rhi::Layout::Undefined, rhi::Layout::TransferDst,
                                        rhi::stage::None, 0, rhi::stage::Clear, rhi::access::TransferWrite);
            cmd.clearDepth(image, rhi::Layout::TransferDst, 1.0f);
            rhi::imageBarrier(cmd, image, rhi::aspect::Depth, rhi::Layout::TransferDst,
                                        rhi::Layout::ShaderReadOnly, rhi::stage::Clear, rhi::access::TransferWrite,
                                        rhi::stage::VertexShader | rhi::stage::FragmentShader,
                                        rhi::access::ShaderSampledRead);
        }
    });
    return true;
}

void SceneRenderer::destroyImageLater(Image& image) {
    if (!image.image) return;
    Image old = image;
    image = Image{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

SceneRenderer::TargetHandle SceneRenderer::createTarget() {
    for (size_t i = 1; i < targets_.size(); ++i)
        if (!targets_[i].used) {
            targets_[i] = Target{.used = true};
            return static_cast<TargetHandle>(i);
        }
    targets_.push_back(Target{.used = true});
    return static_cast<TargetHandle>(targets_.size() - 1);
}

void SceneRenderer::destroyTarget(TargetHandle target) {
    if (target == 0 || target >= targets_.size() || !targets_[target].used) return;
    destroyImageLater(targets_[target].color);
    destroyImageLater(targets_[target].depth);
    targets_[target] = Target{};
    if (post_) post_->dropTarget(target);
    if (sky_) sky_->dropTarget(target);
    if (fog_) fog_->dropTarget(target);
    if (clouds_) clouds_->dropTarget(target);
    if (effects_) effects_->dropTarget(target);
    if (ssgi_) ssgi_->dropTarget(target);
    if (shadowPlanner_) shadowPlanner_->dropTarget(target);
    if (vfx_) vfx_->destroyTarget(target);
    if (current_ == target) current_ = 0;
}

void SceneRenderer::setTarget(TargetHandle target) { current_ = target < targets_.size() && targets_[target].used ? target : 0; }

bool SceneRenderer::ensureTarget(uint32_t width, uint32_t height) {
    width = width ? width : 1;
    height = height ? height : 1;
    Target& t = targets_[current_];
    if (width == t.width && height == t.height && t.color.image) return false;
    destroyImageLater(t.color);
    destroyImageLater(t.depth);
    t.width = width;
    t.height = height;
    // TRANSFER_SRC: the image may be copied (thumbnails atlas, tests reading pixels back)
    if (!createImage(t.color, "View Color", kColorFormat, rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc,
                     rhi::aspect::Color, t.width, t.height) ||
        // SAMPLED: renderer features read the depth (Scene Depth in full-screen passes)
        !createImage(t.depth, "View Depth", kDepthFormat, rhi::texture_usage::DepthStencilAttachment | rhi::texture_usage::Sampled, rhi::aspect::Depth,
                     t.width, t.height)) {
        logError("failed to create a {}x{} scene target", width, height);
        return true;
    }
    // Start in the layout the UI samples from, so it is valid even before the first render.
    rhi::Texture image = t.color.image;
    ctx_->immediate([image](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::Undefined,
                                    rhi::Layout::ShaderReadOnly, rhi::stage::None, 0,
                                    rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    });
    return true;
}

void SceneRenderer::beginRingFrame(uint32_t frameIndex) {
    FrameRing& ring = rings_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (ring.frame == frame) return;
    // This frame slot's previous commands are finished (its fence was waited): reuse everything.
    ring.frame = frame;
    ring.used = 0;
    ring.timed = false;
    for (rhi::ResourceSetPool pool : ring.pools) ctx_->resetSetPool(pool);
    ring.pool = 0;
    for (rhi::ResourceSetPool pool : ring.inputPools) ctx_->resetSetPool(pool);
    ring.inputPool = 0;
    for (rhi::ResourceSetPool pool : ring.skinPools) ctx_->resetSetPool(pool);
    ring.skinPool = 0;
    ring.skinnedUsed = 0;
}

uint8_t* SceneRenderer::reserve(uint32_t frameIndex, size_t bytes, size_t& offset) {
    FrameRing& ring = rings_[frameIndex];
    size_t start = alignUp(ring.used, alignment_);
    if (!ring.buffer.buffer || start + bytes > ring.buffer.capacity) {
        // Earlier render() calls of this frame keep using the old buffer: it is destroyed only
        // after the GPU is done with this frame.
        size_t capacity = std::max<size_t>(ring.buffer.capacity * 2, 256 * 1024);
        while (capacity < bytes) capacity *= 2;
        destroyBufferLater(ring.buffer);
        if (!createBuffer(ring.buffer, "Frame ring", capacity,
                          rhi::buffer_usage::Uniform | rhi::buffer_usage::Storage | rhi::buffer_usage::Vertex, true)) {
            logError("frame buffer allocation failed ({} bytes)", capacity);
            return nullptr;
        }
        start = 0;
    }
    ring.used = start + bytes;
    offset = start;
    return static_cast<uint8_t*>(ring.buffer.mapped) + start;
}

rhi::ResourceSet SceneRenderer::allocateFrameSet(uint32_t frameIndex) {
    FrameRing& ring = rings_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (ring.pool == ring.pools.size()) {
            const rhi::PoolSize sizes[4] = {
                {rhi::ResourceType::UniformBufferDynamic, kSetsPerPool * 2},
                {rhi::ResourceType::StorageBuffer, kSetsPerPool * 7},
                {rhi::ResourceType::SampledTexture, kSetsPerPool * 12},
                {rhi::ResourceType::Sampler, kSetsPerPool * 3},
            };
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
            if (!pool) return {};
            ring.pools.push_back(pool);
            fresh = true;
        }
        if (const rhi::ResourceSet set = ctx_->allocateSet(ring.pools[ring.pool], frameSetLayout_)) return set;
        if (fresh) return {};  // not a full pool: something else is wrong
        ++ring.pool;           // full: next pool
    }
}

rhi::ResourceSet SceneRenderer::allocateInputSet(uint32_t frameIndex) {
    FrameRing& ring = rings_[frameIndex];
    for (;;) {
        bool fresh = false;
        if (ring.inputPool == ring.inputPools.size()) {
            const rhi::PoolSize size{rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 2};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
            if (!pool) return {};
            ring.inputPools.push_back(pool);
            fresh = true;
        }
        if (const rhi::ResourceSet set = ctx_->allocateSet(ring.inputPools[ring.inputPool], inputSetLayout_)) return set;
        if (fresh) return {};
        ++ring.inputPool;
    }
}

// ================================================================================== render

void SceneRenderer::useMaterial(MaterialHandle m) {
    if (m >= materials_.size() || !materials_[m].alive) return;
    if (materialOffsets_.size() < materials_.size()) materialOffsets_.resize(materials_.size(), SIZE_MAX);
    if (materialOffsets_[m] != SIZE_MAX) return;
    materialOffsets_[m] = 0;  // the real offset once the blocks are uploaded
    build_.used.push_back(m);
}

MaterialHandle SceneRenderer::builtinEffect(BuiltinEffect effect) const {
    const size_t i = static_cast<size_t>(effect);
    return i < std::size(builtinMaterials_) ? builtinMaterials_[i] : 0;
}

// Camera-relative rendering: everything the GPU gets is relative to a render origin near the camera
// (world - origin), so vertex positions keep their precision far from the world's center. The origin
// moves in steps of kRenderOriginStep (on the XZ plane; heights stay): a step resets the temporal
// history like a camera cut, so it should be rare, and its size keeps the editor grid's lines in place.
// Visual effects keep their particles in world space (they live across steps); their shaders and the
// noise of terrain, water, clouds and fog add the origin back where world positions matter.
void SceneRenderer::reportPerformance() const {
    using perf::Kind;
    using perf::Unit;
    static const perf::MetricId instances = perf::metric("Instances", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowDraws = perf::metric("Shadow draw calls", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowTiles = perf::metric("Shadow tiles rendered", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId shadowGpu = perf::metric("Shadows GPU", Unit::Milliseconds, Kind::Value, "Rendering");
    static const perf::MetricId barriers = perf::metric("Barriers", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId transient = perf::metric("Transient textures", Unit::Count, Kind::Value, "Rendering");
    static const perf::MetricId pool = perf::metric("Render graph pool", Unit::Bytes, Kind::Value, "Memory");
    perf::set(perf::Stat::DrawCalls, stats_.drawCalls);
    perf::set(perf::Stat::Triangles, static_cast<double>(stats_.triangles));
    perf::set(instances, stats_.instances);
    perf::set(shadowDraws, stats_.shadowDrawCalls);
    perf::set(shadowTiles, stats_.shadowViews);
    perf::set(shadowGpu, std::max(stats_.shadowGpuMs, 0.0f));
    // the GPU time of the frame: every execution of the graph, from its first pass to its last
    double gpuMs = 0;
    uint32_t passes = 0;
    for (const RGExecutionInfo& e : graph_.lastFrame()) {
        uint64_t first = UINT64_MAX, last = 0;
        for (const RGPassInfo& p : e.passes) {
            if (p.culled) continue;
            ++passes;
            if (p.gpuEndNs > p.gpuBeginNs) {
                first = std::min(first, p.gpuBeginNs);
                last = std::max(last, p.gpuEndNs);
            }
        }
        if (last > first) gpuMs += static_cast<double>(last - first) * 1e-6;
    }
    perf::set(perf::Stat::GpuFrame, gpuMs);
    perf::set(perf::Stat::RenderPasses, passes);
    const RGStats& g = graph_.stats();
    perf::set(barriers, g.barriers);
    perf::set(transient, g.textures);
    perf::set(pool, static_cast<double>(g.pooledBytes));
    static const perf::MetricId skinned = perf::metric("Animation: skinned meshes", Unit::Count, Kind::Value, "Animation");
    static const perf::MetricId skinnedVertices = perf::metric("Animation: skinned vertices", Unit::Count, Kind::Value, "Animation");
    perf::set(skinned, stats_.skinnedMeshes);
    perf::set(skinnedVertices, static_cast<double>(stats_.skinnedVertices));
}

void SceneRenderer::render(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& world, std::span<const DrawItem> worldItems) {
    applyAsyncLoads();
    // items whose mesh is still being read, or that have none, are left out; a mesh that could not be loaded is
    // drawn with the error material; a visual effect that did not compile shows as the error mesh where it plays
    bool brokenEffects = false;
    if (vfx_)
        for (const SceneEffect& se : world.lighting.effects)
            if (se.asset && vfx_->failed(se.asset)) brokenEffects = true;
    if (brokenEffects ||
        std::any_of(worldItems.begin(), worldItems.end(), [this](const DrawItem& i) { return i.mesh == kMeshLoading || i.mesh == kMeshNone || i.mesh == errorMesh_; })) {
        drawable_.clear();
        for (const DrawItem& i : worldItems) {
            if (i.mesh == kMeshLoading || i.mesh == kMeshNone) continue;
            drawable_.push_back(i);
            if (i.mesh == errorMesh_) drawable_.back().material = errorMaterial_;
        }
        if (brokenEffects)
            for (const SceneEffect& se : world.lighting.effects) {
                if (!se.asset || !vfx_->failed(se.asset)) continue;
                DrawItem d;
                d.mesh = errorMesh_;
                d.material = errorMaterial_;
                d.castShadows = false;
                d.entity = se.entity;
                SceneInstance& in = d.instance;
                in.position[0] = se.position.x;
                in.position[1] = se.position.y;
                in.position[2] = se.position.z;
                in.yaw = se.yaw;
                in.pitch = se.pitch;
                in.roll = se.roll;
                for (int k = 0; k < 3; ++k) in.scale[k] = 0.5f;
                in.color[0] = in.color[1] = in.color[2] = in.color[3] = 1.0f;
                drawable_.push_back(d);
            }
        worldItems = drawable_;
    }
    Target& target = targets_[current_];
    const Vec3 origin{std::round(world.cameraPosition.x / kRenderOriginStep) * kRenderOriginStep, 0.0f,
                      std::round(world.cameraPosition.z / kRenderOriginStep) * kRenderOriginStep};
    if (origin.x != target.origin.x || origin.z != target.origin.z) {
        target.prevInstances.clear();  // in the old render space (the camera cut drops the rest)
        target.origin = origin;
    }
    if (origin.x == 0.0f && origin.z == 0.0f) {  // near the world's center: render space is world space
        renderView(cmd, frameIndex, world, worldItems);
        return;
    }
    SceneView view = world;
    view.renderOrigin = origin;
    view.cameraPosition = world.cameraPosition - origin;
    Mat4 shift = Mat4::identity();  // render space -> world space
    shift.m[3][0] = origin.x;
    shift.m[3][2] = origin.z;
    view.view = world.view * shift;
    for (SceneLight& l : view.lighting.lights) l.position = l.position - origin;
    for (SceneFogVolume& f : view.lighting.fogVolumes) f.position = f.position - origin;
    // (view.lighting.effects and the extensions' data stay in world space: ExtensionFrame::origin)
    std::vector<DrawItem>& items = rebased_;
    items.assign(worldItems.begin(), worldItems.end());
    for (DrawItem& item : items) {
        item.instance.position[0] -= origin.x;
        item.instance.position[2] -= origin.z;
    }
    renderView(cmd, frameIndex, view, items);
}

void SceneRenderer::renderView(rhi::CommandList& cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items) {
    ME_PROFILE_SCOPE("Render: scene");
    Target& target = targets_[current_];
    if (!target.color.image) return;
    // render resolution (render scale) and the output's
    const uint32_t outWidth = target.width, outHeight = target.height;
    const float renderScale = std::clamp(quality_.renderScale, 0.5f, 1.0f);
    const uint32_t width_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outWidth) * renderScale)));
    const uint32_t height_ = std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(outHeight) * renderScale)));
    if (target.depthWidth != width_ || target.depthHeight != height_ || !target.depth.image) {
        destroyImageLater(target.depth);
        if (!createImage(target.depth, "Target Depth", kDepthFormat, rhi::texture_usage::DepthStencilAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc,
                         rhi::aspect::Depth, width_, height_))
            return;
        target.depthWidth = width_;
        target.depthHeight = height_;
    }
    // temporal anti-aliasing: a sub-pixel jitter every frame, last frame's camera for motion vectors
    const bool temporal = quality_.antiAliasing == AntiAliasing::TAA && post_ != nullptr;
    float jitterX = 0.0f, jitterY = 0.0f;
    if (temporal) {
        const uint32_t i = target.frame++ % 8 + 1;
        jitterX = (halton(i, 2) - 0.5f) * 2.0f / static_cast<float>(width_);
        jitterY = (halton(i, 3) - 0.5f) * 2.0f / static_cast<float>(height_);
    }
    const Mat4 viewProjNoJitter = view.viewProj();
    const Mat4 projection = temporal ? jittered(view.projection, jitterX, jitterY) : view.projection;
    // a cut: the caller says so, the camera jumped, or this target was not drawn for a while (a view that was
    // hidden, e.g. the editor's Game view behind another tab): last frame's histories (anti-aliasing, motion,
    // screen-space GI) are too old to reproject
    const bool cameraCut = view.cut || !target.hasPrev || target.prevAA != quality_.antiAliasing ||
                           lengthSq(view.cameraPosition - target.prevCamera) > 50.0f * 50.0f || std::abs(view.time - target.prevTime) > 0.5f;
    const Mat4 prevViewProj = target.hasPrev && !cameraCut ? target.prevViewProj : viewProjNoJitter;

    beginRingFrame(frameIndex);
    FrameRing& ring = rings_[frameIndex];
    // GPU time of the whole frame: the first render() of a frame (later ones are thumbnails etc.).
    // Read when this frame slot comes around again (its fence was waited before recording began).
    const uint32_t q = frameIndex * kTimestampsPerFrame;
    const bool timed = timestamps_ && !ring.timed;
    if (timed && timestampsWritten_[frameIndex]) {
        uint64_t t[kTimestampsPerFrame] = {};
        if (ctx_->timestamps(timestamps_, q, kTimestampsPerFrame, t) && t[2] >= t[0])
            stats_.gpuMs = static_cast<float>(static_cast<double>(t[2] - t[0]) * timestampPeriodNs_ / 1e6);
    }
    stats_.drawCalls = 0;
    stats_.instances = 0;
    stats_.triangles = 0;
    stats_.shadowCascades = stats_.shadowCascadesCached = stats_.shadowViews = stats_.shadowViewsCached = stats_.shadowLights = stats_.shadowDrawCalls = 0;
    stats_.shadowTriangles = 0;
    stats_.skinnedMeshes = 0;
    stats_.skinnedVertices = 0;
    if (timed) {
        ring.timed = true;
        cmd.resetQueries(timestamps_, q, kTimestampsPerFrame);
        cmd.writeTimestamp(rhi::stage::TopOfPipe, timestamps_, q);
    }

    // --- sort: opaque by (queue, shader, material, mesh) for instancing, then transparent back to front
    auto validMaterial = [&](MaterialHandle m) {
        if (m >= materials_.size() || !materials_[m].alive) return MaterialHandle{0};
        const GpuShader& sh = shaders_[materials_[m].shader];
        // full-screen materials (renderer features) cannot draw meshes: the default instead
        return sh.alive && sh.pipeline && !sh.meta->state.fullScreen && sh.meta->state.vertexSource == 0 ? m : MaterialHandle{0};
    };
    sorted_.assign(items.begin(), items.end());
    for (DrawItem& item : sorted_) item.material = validMaterial(item.material);
    auto shaderOf = [&](const DrawItem& i) -> const GpuShader& { return shaders_[materials_[i.material].shader]; };
    auto transparent = [&](const DrawItem& i) { return shaderOf(i).meta->state.transparent; };
    const auto firstTransparent = std::stable_partition(sorted_.begin(), sorted_.end(), [&](const DrawItem& i) { return !transparent(i); });
    std::stable_sort(sorted_.begin(), firstTransparent, [&](const DrawItem& a, const DrawItem& b) {
        const int qa = shaderOf(a).meta->state.queue, qb = shaderOf(b).meta->state.queue;
        if (qa != qb) return qa < qb;
        const ShaderHandle sa = materials_[a.material].shader, sb = materials_[b.material].shader;
        if (sa != sb) return sa < sb;
        if (a.material != b.material) return a.material < b.material;
        if (a.mesh != b.mesh) return a.mesh < b.mesh;
        return a.firstIndex < b.firstIndex;
    });
    const Vec3 eye = view.cameraPosition;
    auto distance2 = [&](const DrawItem& i) {
        const float dx = i.instance.position[0] - eye.x, dy = i.instance.position[1] - eye.y, dz = i.instance.position[2] - eye.z;
        return dx * dx + dy * dy + dz * dz;
    };
    std::stable_sort(firstTransparent, sorted_.end(), [&](const DrawItem& a, const DrawItem& b) {
        const int qa = shaderOf(a).meta->state.queue, qb = shaderOf(b).meta->state.queue;
        if (qa != qb) return qa < qb;
        return distance2(a) > distance2(b);
    });
    const size_t opaqueCount = static_cast<size_t>(firstTransparent - sorted_.begin());

    build_ = FrameBuild{};
    build_.view = &view;
    build_.frameIndex = frameIndex;
    build_.opaqueCount = opaqueCount;
    build_.renderWidth = width_;
    build_.renderHeight = height_;
    // --- moving items (motion vectors): entities whose transform changed since this target's last frame
    movingItems_.clear();
    std::vector<SceneInstance> prevInstances;
    if (temporal) {
        std::unordered_map<uint64_t, SceneInstance> seen;
        seen.reserve(sorted_.size());
        for (size_t i = 0; i < sorted_.size(); ++i) {
            const DrawItem& item = sorted_[i];
            if (item.entity == 0) continue;
            const uint64_t key = (uint64_t{item.entity} << 32) | ((uint64_t{item.mesh} << 20) ^ item.firstIndex);
            seen[key] = item.instance;
            if (cameraCut) continue;
            auto it = target.prevInstances.find(key);
            if (it == target.prevInstances.end()) continue;
            const SceneInstance& a = it->second;
            const SceneInstance& b = item.instance;
            const bool moved = std::memcmp(a.position, b.position, sizeof(a.position)) != 0 || a.yaw != b.yaw || a.pitch != b.pitch ||
                               a.roll != b.roll || std::memcmp(a.scale, b.scale, sizeof(a.scale)) != 0;
            if (moved) {
                movingItems_.push_back(static_cast<uint32_t>(i));
                prevInstances.push_back(a);
            }
        }
        target.prevInstances = std::move(seen);
    } else if (!target.prevInstances.empty()) {
        target.prevInstances.clear();
    }
    materialOffsets_.assign(materials_.size(), SIZE_MAX);
    for (const DrawItem& item : sorted_) useMaterial(item.material);
    planSkinning(frameIndex);  // which items the compute pass deforms, where their vertices go
    // visual effects: their instances, this frame's spawns, the materials they draw with
    if (vfx_) vfx_->begin(view, frameIndex, current_, viewProjNoJitter);

    // --- exposure: lights are drawn pre-exposed (in half floats 100000 lux would not fit)
    preExposure_ = post_ ? post_->preExposure(current_, view.environment, frameIndex) : 1.0f / kPi;
    scaledLights_.assign(view.lighting.lights.begin(), view.lighting.lights.end());
    for (SceneLight& l : scaledLights_) l.intensity = shaderIntensity(l, preExposure_);

    // --- lights -> clusters (the render path)
    switch (renderPath_) {
        case RenderPath::ClusteredForward:
        default: clusters_->build(view, scaledLights_, maxLights_); break;
    }
    ClusteredLights& cl = *clusters_;
    const bool clustered = cl.lights().size() > cl.globalCount();

    // --- shadows: cascades and atlas tiles to render, their casters (patches the lights' shadow indices)
    planShadows(view, opaqueCount, cameraCut);
    const ShadowPlanner& planner = *shadowPlanner_;
    const bool shadowMapsBound = shadowMaps_.cascades.image && shadowMaps_.atlas.image;
    build_.shadowMapsBound = shadowMapsBound;

    // --- the render graph: the pipeline's passes and the features' passes around them
    if (!features_.empty() && featureRegistryVersion_ != RendererFeatureRegistry::instance().version())
        setFeatures(std::vector<RendererFeatureEntry>(featureEntries_));  // a feature type was (re)registered
    graph_.begin(frameIndex);
    {
        RGImportedTexture color;
        color.image = target.color.image;
        color.view = target.color.view;
        color.layout = rhi::Layout::ShaderReadOnly;  // where every frame leaves it (the UI samples it)
        color.stages = rhi::stage::FragmentShader | rhi::stage::AllTransfer;
        color.access = 0;
        color.finalLayout = rhi::Layout::ShaderReadOnly;
        color.finalStages = rhi::stage::FragmentShader;
        color.finalAccess = rhi::access::ShaderSampledRead;
        build_.output = graph_.importTexture("Camera Output", {outWidth, outHeight, kColorFormat}, color);
        build_.color = graph_.createTexture("Camera Color", {width_, height_, kHdrFormat, 1, 1, 1, rhi::VisualizeHint::HdrColor});  // HDR, linear, pre-exposed
        RGImportedTexture depth;
        depth.image = target.depth.image;
        depth.view = target.depth.view;
        depth.layout = rhi::Layout::Undefined;  // cleared every frame
        depth.stages = rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests | rhi::stage::FragmentShader;
        build_.depth = graph_.importTexture("Camera Depth", {width_, height_, kDepthFormat, 1, 1, 1, rhi::VisualizeHint::Depth}, depth);
        graph_.setTexture("CameraColor", build_.color);
        graph_.setTexture("CameraDepth", build_.depth);
        if (shadowMapsBound) {
            // kept between frames (the atlas caches tiles), always left readable
            RGImportedTexture sm;
            sm.layout = rhi::Layout::ShaderReadOnly;
            sm.stages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
            sm.finalLayout = rhi::Layout::ShaderReadOnly;
            sm.finalStages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
            sm.image = shadowMaps_.cascades.image;
            sm.view = shadowMaps_.cascades.view;
            sm.layerViews = shadowMaps_.cascadeLayers;
            build_.cascades = graph_.importTexture("Shadow Cascades", {shadowMaps_.cascadeResolution, shadowMaps_.cascadeResolution,
                                                                       shadowMaps_.format, shadowMaps_.cascadeCount, 1, 1, rhi::VisualizeHint::Depth}, sm);
            sm.image = shadowMaps_.atlas.image;
            sm.view = shadowMaps_.atlas.view;
            sm.layerViews.clear();
            build_.atlas = graph_.importTexture("Shadow Atlas", {shadowMaps_.atlasSize, shadowMaps_.atlasSize, shadowMaps_.format, 1, 1, 1, rhi::VisualizeHint::TileAtlas}, sm);
            graph_.setTexture("ShadowCascades", build_.cascades);
            graph_.setTexture("ShadowAtlas", build_.atlas);
        }
    }
    // the background: shown as given (post-processing scales the image by exposure / pre-exposure,
    // which is 1 once automatic exposure has settled)
    const std::array<float, 4> clearColor{srgbToLinear(view.clearColor[0]), srgbToLinear(view.clearColor[1]), srgbToLinear(view.clearColor[2]),
                                          view.clearColor[3]};
    auto cameraColorLoad = [&] {
        const RGLoad l = build_.colorStarted ? RGLoad::Load : RGLoad::Clear;
        build_.colorStarted = true;
        return l;
    };
    auto cameraDepthLoad = [&] {
        const RGLoad l = build_.depthStarted ? RGLoad::Load : RGLoad::Clear;
        build_.depthStarted = true;
        return l;
    };
    auto readShadows = [this](RGBuilder& b) {
        if (build_.cascades) b.read(build_.cascades);
        if (build_.atlas) b.read(build_.atlas);
    };

    // --- renderer extensions (terrains, water, ...): uploads, culling of the camera and the cascades
    syncExtensions();
    ExtensionFrame extensionFrame;
    extensionFrame.graph = &graph_;
    extensionFrame.frameIndex = frameIndex;
    extensionFrame.view = &view;
    extensionFrame.origin = view.renderOrigin;
    extensionFrame.camera = view.cameraPosition;
    extensionFrame.viewProj = viewProjNoJitter;
    // the same detail on screen at any resolution and field of view (1080 lines at 60 degrees = 1)
    extensionFrame.lodScale = view.orthographic ? 1.0f : static_cast<float>(height_) / (2.0f * std::tan(view.fovY * 0.5f)) / 935.3f;
    extensionFrame.width = width_;
    extensionFrame.height = height_;
    extensionFrame.time = view.time;
    extensionFrame.farPlane = view.farPlane;
    extensionFrame.quality = &quality_;
    extensionFrame.reflections = quality_.screenSpaceReflections && view.environment.ssr.enabled && view.environment.ssr.intensity > 0.0f;
    if (shadowMapsBound) extensionFrame.cascades = &planner.cascades();
    extensionFrame.frameSet = &build_.frameSet;
    extensionFrame.frameOffset = &build_.frameOffset;
    bool anyExtension = false;
    // The frame's phases as groups of passes (the Frame Debugger's tree, the profiler's GPU track,
    // labels in graphics debuggers). Renderer features get a group of their own (runFeatures).
    graph_.beginGroup("Prepare");
    for (ExtensionSlot& s : extensions_) {
        auto data = view.lighting.extensions.find(s.id);
        extensionFrame.data = data != view.lighting.extensions.end() ? data->second.get() : nullptr;
        s.active = s.extension->prepare(extensionFrame);
        anyExtension |= s.active;
    }
    if (anyExtension) useMaterial(0);  // its block fills the material binding of extensions' set 0 (terrains)
    const bool terrainVisible = anyExtension;  // something to draw in the camera's opaque / prepass passes
    if (!skinJobs_.empty()) {
        graph_.addPass("Skinning", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes vertex buffers the graph does not track
            return [this](RGContext& c) { recordSkinning(c.cmd); };
        });
    }
    if (vfx_) vfx_->recordSimulation(graph_);  // particles: once per frame, before anything draws them
    graph_.endGroup();  // Prepare
    runFeatures(InjectionPoint::BeforeRendering);
    runFeatures(InjectionPoint::BeforeShadows);
    if (!shadowDraws_.empty() && shadowMapsBound) {
        RGGroup group(graph_, "Shadows");
        bool anyCascade = false, anyTile = false;
        for (const ShadowDraw& d : shadowDraws_) (d.layer >= 0 ? anyCascade : anyTile) = true;
        graph_.addPass("Shadows", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            if (anyCascade) {
                // a cascade kept from an earlier frame must survive the pass: read-write keeps the layers' content
                bool kept = false;
                for (const ShadowCascade& c : planner.cascades()) kept |= !c.render;
                if (kept) b.readWrite(build_.cascades, RGUsage::DepthAttachment);
                else b.write(build_.cascades, RGUsage::DepthAttachment);
            }
            if (anyTile) b.readWrite(build_.atlas, RGUsage::DepthAttachment);  // cached tiles are kept
            return [this](RGContext& c) { recordShadows(c.cmd, build_.casterSet, build_.ringBuffer, build_.casterInstanceOffset); };
        });
    }
    runFeatures(InjectionPoint::AfterShadows);
    graph_.beginGroup("Environment");
    // --- the sky: LUTs, its cubemap and harmonics (ambient + reflections), the aerial perspective
    const bool skyRecorded = sky_ && view.environment.sky.type != static_cast<int32_t>(SkyType::None) && [&] {
        Sky::Inputs si;
        si.graph = &graph_;
        si.target = current_;
        si.frameIndex = frameIndex;
        si.env = &view.environment;
        si.quality = &quality_;
        si.invViewProj = inverse(projection * view.view);
        si.cameraPosition = view.cameraPosition;
        si.sunDirection = view.lighting.sunDirection;
        si.sunIlluminance = view.lighting.sunIntensity;
        for (int i = 0; i < 3; ++i) si.sunColor[i] = view.lighting.sunColor[i];
        si.preExposure = preExposure_;
        if (view.environment.sky.type == static_cast<int32_t>(SkyType::Cubemap) && view.environment.cubemapSky.texture)
            si.panorama = textureView(view.environment.cubemapSky.texture);
        return sky_->record(si);
    }();
    auto readSky = [this, skyRecorded](RGBuilder& b) {
        if (!skyRecorded) return;
        if (const RGTexture t = sky_->cubeTexture()) b.read(t);
        if (const RGTexture t = sky_->aerialTexture()) b.read(t);
        if (const RGBuffer h = sky_->harmonicsBuffer()) b.read(h);
    };
    // --- clouds: their shadow map on the ground, the volumetric clouds at a reduced resolution
    const bool cloudsRecorded = clouds_ && [&] {
        Clouds::Inputs ci;
        ci.graph = &graph_;
        ci.target = current_;
        ci.frameIndex = frameIndex;
        ci.env = &view.environment;
        ci.quality = &quality_;
        ci.width = width_;
        ci.height = height_;
        ci.cameraPosition = view.cameraPosition;
        ci.renderOrigin = view.renderOrigin;
        ci.viewProj = viewProjNoJitter;
        ci.preExposure = preExposure_;
        ci.time = view.time;
        if (view.environment.clouds.weatherMap) ci.weatherMap = textureView(view.environment.clouds.weatherMap);
        if (view.environment.cloudLayer.texture) ci.layerTexture = textureView(view.environment.cloudLayer.texture);
        ci.frameSet = &build_.frameSet;
        ci.frameOffset = &build_.frameOffset;
        ci.reads = readSky;
        if (skyRecorded && view.environment.sky.ambientFromSky) ci.skyHarmonics = sky_->harmonicsBuffer();
        ci.cubeScale = Sky::kCubeScale;
        return clouds_->record(ci);
    }();
    // everything materials read through the frame set besides the shadow maps
    auto readEnvironment = [this, readSky, cloudsRecorded](RGBuilder& b) {
        readSky(b);
        if (cloudsRecorded && clouds_->shadowTexture()) b.read(clouds_->shadowTexture());
    };
    // --- fog: its frame data, the volumetric froxels (lit by the shadow maps, the sky and the lights)
    const bool fogRecorded = fog_ && [&] {
        Fog::Inputs fi;
        fi.graph = &graph_;
        fi.target = current_;
        fi.frameIndex = frameIndex;
        fi.env = &view.environment;
        fi.quality = &quality_;
        fi.width = width_;
        fi.height = height_;
        fi.cameraPosition = view.cameraPosition;
        const Mat4 invView = inverse(view.view);
        fi.cameraForward = normalize(Vec3{-invView.m[2][0], -invView.m[2][1], -invView.m[2][2]});
        fi.orthographic = view.orthographic;
        fi.viewProj = viewProjNoJitter;
        fi.preExposure = preExposure_;
        fi.time = view.time;
        fi.volumes = &view.lighting.fogVolumes;
        fi.frameSet = &build_.frameSet;
        fi.frameOffset = &build_.frameOffset;
        fi.reads = [readShadows, readEnvironment](RGBuilder& b) {
            readShadows(b);
            readEnvironment(b);
        };
        return fog_->record(fi);
    }();
    // --- extensions' compute passes of this frame (the waves; drawn after the opaque objects and the sky)
    extensionFrame.reads = [readShadows, readEnvironment](RGBuilder& b) {
        readShadows(b);
        readEnvironment(b);
    };
    bool underwater = false;
    for (ExtensionSlot& s : extensions_) {
        if (!s.active) continue;
        auto data = view.lighting.extensions.find(s.id);
        extensionFrame.data = data != view.lighting.extensions.end() ? data->second.get() : nullptr;
        s.active = s.extension->record(extensionFrame);
        underwater |= s.active && s.extension->cameraInside();
    }
    graph_.endGroup();  // Environment
    // --- depth + normals prepass (when screen-space ambient occlusion or reflections are on)
    ScreenEffects::Camera fxCamera;
    fxCamera.viewProj = projection * view.view;
    fxCamera.invViewProj = inverse(fxCamera.viewProj);
    fxCamera.prevViewProj = prevViewProj;
    fxCamera.view = view.view;
    fxCamera.position = view.cameraPosition;
    fxCamera.focalPixels = std::abs(projection.m[1][1]) * static_cast<float>(height_) * 0.5f;  // (Vulkan: y flipped)
    fxCamera.nearPlane = view.nearPlane;
    fxCamera.farPlane = view.farPlane;
    if (effects_) effects_->beginView();
    prepassAlphaClip_ = prepassAlphaClipForced_;
    // features drawing before the opaque objects run first (the prepass then keeps what they drew)
    runFeatures(InjectionPoint::BeforeOpaque);
    graph_.beginGroup("Depth and Screen Effects");
    // particle lights into this view's clusters (every lit material reads them), sorted particles
    if (vfx_) vfx_->recordViewCompute(graph_);
    // MSAA: the opaque objects into multisampled targets, resolved before the sky (unless features
    // already drew into the camera targets: then this frame goes without)
    const uint32_t samples = msaaSamples();
    const bool anyOpaque = opaqueCount > 0 || terrainVisible;
    const bool msaa = samples > 1 && anyOpaque && !build_.colorStarted && !build_.depthStarted && effects_ && effects_->msaaReady();
    RGTexture msColor, msDepth;
    bool msDepthStarted = false;
    if (msaa) {
        msColor = graph_.createTexture("Camera Color (MSAA)", {width_, height_, kHdrFormat, 1, 1, samples, rhi::VisualizeHint::HdrColor});
        msDepth = graph_.createTexture("Camera Depth (MSAA)", {width_, height_, kDepthFormat, 1, 1, samples, rhi::VisualizeHint::Depth});
    }
    const bool wantAO = effects_ && effects_->wantsAO(view.environment, quality_) && !view.orthographic;
    const bool wantSSR = effects_ && effects_->wantsSSR(view.environment, quality_) && !view.orthographic;
    // screen-space global illumination (docs/design/ssgi.md): replaces GTAO, needs the prepass (with alpha clip)
    const bool wantSSGI = ssgi_ && effects_ && view.environment.ssgi.enabled && quality_.ssgiQuality > 0 && !view.orthographic &&
                          !prepassSpirv_.empty() && anyOpaque;
    if (wantSSGI) prepassAlphaClip_ = true;
    ScreenSpaceGI::Inputs ssgiOff;  // off for this view: placeholders in the frame set, the history forgotten
    ssgiOff.graph = &graph_;
    ssgiOff.target = current_;
    ssgiOff.env = &view.environment;
    if (ssgi_) {
        ssgi_->beginView();
        if (!wantSSGI) ssgi_->record(ssgiOff);
    }
    // motion vectors: the camera's (from the depth), then objects that moved since the last frame (TAA, motion
    // blur; with SSGI right after the prepass, otherwise after the opaque objects)
    auto recordMotionVectors = [&]() {
        RGGroup group(graph_, "Motion Vectors");
        PostProcess::TemporalInputs t;
        t.graph = &graph_;
        t.target = current_;
        t.frameIndex = frameIndex;
        t.depth = build_.depth;
        t.invViewProj = inverse(projection * view.view);
        t.viewProj = viewProjNoJitter;
        t.prevViewProj = prevViewProj;
        build_.motion = post_ ? post_->recordCameraMotion(t) : RGTexture{};
        graph_.setTexture("MotionVectors", build_.motion);
        if (build_.motion && !movingItems_.empty() && motionPipeline_) {
            graph_.addPass("Object Motion", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.motion, RGLoad::Load);
                b.setDepth(build_.depth, RGLoad::Load, 1.0f, false);
                return [this](RGContext& c) { drawObjectMotion(c); };
            });
        }
    };
    // contact shadows of the main light: from the prepass depth (which they turn on)
    const ContactShadowSettings& contact = shadowSettings_.contact;
    const bool wantContact = effects_ && contact.enabled && quality_.contactShadowSteps > 0 && !planner.cascades().empty() && !view.orthographic;
    auto recordContact = [&](RGTexture depth, RGTexture normals) {
        if (!effects_) return;
        effects_->recordContactShadows(graph_, current_, frameIndex, contact, wantContact && depth ? quality_.contactShadowSteps : 0, fxCamera,
                                       inverse(projection), view.lighting.sunDirection, depth, normals, temporal);
    };
    if ((wantAO || wantSSR || wantContact || wantSSGI) && !prepassSpirv_.empty() && anyOpaque) {
        const RGTexture normals = graph_.createTexture("Normals", {width_, height_, ScreenEffects::kNormalFormat, 1, 1, 1, rhi::VisualizeHint::NormalsWorld});
        if (msaa) {
            // multisampled depth + normals (the opaque pass reuses the depth), sample 0 of both for the effects
            const RGTexture msNormals = graph_.createTexture("Normals (MSAA)", {width_, height_, ScreenEffects::kNormalFormat, 1, 1, samples, rhi::VisualizeHint::NormalsWorld});
            graph_.addPass("Depth Prepass", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, msNormals, RGLoad::Clear, {0, 0, 0, 0});
                b.setDepth(msDepth, RGLoad::Clear, 1.0f, true);
                return [this, opaqueCount, terrainVisible](RGContext& c) {
                    drawPrepass(c, 0, opaqueCount);
                    if (terrainVisible) drawExtensionsPrepass(c);
                };
            });
            msDepthStarted = true;
            effects_->recordMsaaPrepassResolve(graph_, frameIndex, msDepth, msNormals, build_.depth, normals);
            build_.depthStarted = true;
        } else {
            graph_.addPass("Depth Prepass", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, normals, RGLoad::Clear, {0, 0, 0, 0});
                b.setDepth(build_.depth, cameraDepthLoad(), 1.0f, true);
                return [this, opaqueCount, terrainVisible](RGContext& c) {
                    drawPrepass(c, 0, opaqueCount);
                    if (terrainVisible) drawExtensionsPrepass(c);
                };
            });
        }
        graph_.setTexture("CameraNormals", normals);
        // the depth pyramid shared by SSR and SSGI (docs/design/ssgi.md §3.1; SSR: for the color history's mips)
        const RGTexture pyramid =
            wantSSGI || wantSSR ? effects_->recordDepthPyramid(graph_, current_, frameIndex, build_.depth, inverse(projection)) : RGTexture{};
        // SSGI accumulates over frames before the opaque objects: the motion vectors (camera, then moving
        // objects) right after the prepass, which has every opaque surface then; TAA uses the same ones
        if (pyramid && wantSSGI) {
            recordMotionVectors();
            ScreenSpaceGI::Inputs si;
            si.graph = &graph_;
            si.target = current_;
            si.frameIndex = frameIndex;
            si.env = &view.environment;
            si.quality = quality_.ssgiQuality;
            si.pyramid = pyramid;
            si.normals = normals;
            si.motion = build_.motion;
            si.invProj = inverse(projection);
            si.preExposure = preExposure_;
            si.pyramidMips = effects_->depthPyramidMips(current_);
            si.reset = cameraCut;
            si.debug = shadowDebug_ == ShadowDebugView::SsgiAccumulated ? 1u : shadowDebug_ == ShadowDebugView::SsgiRaw ? 2u : 0u;
            si.frameSet = &build_.frameSet;
            si.frameOffset = &build_.frameOffset;
            si.reads = readEnvironment;
            ssgi_->record(si);
        }
        // without AO / SSR the prepass is there for contact shadows alone: the calls below then only
        // reset what those effects left from earlier frames (their passes need the flags)
        // (SSGI on: its visibility bitmask gives the ambient occlusion, GTAO does not run)
        const bool gtao = wantAO && !wantSSGI;
        effects_->recordOcclusion(graph_, current_, frameIndex, view.environment, fxCamera, gtao ? build_.depth : RGTexture{},
                                  gtao ? normals : RGTexture{}, temporal);
        effects_->recordReflections(graph_, current_, frameIndex, view.environment, fxCamera, wantSSR ? build_.depth : RGTexture{},
                                    wantSSR ? normals : RGTexture{}, preExposure_);
        recordContact(build_.depth, normals);
    } else if (effects_) {
        effects_->recordOcclusion(graph_, current_, frameIndex, view.environment, fxCamera, {}, {});
        effects_->recordReflections(graph_, current_, frameIndex, view.environment, fxCamera, {}, {}, preExposure_);
        recordContact({}, {});
    }
    auto readScreenEffects = [this](RGBuilder& b) {
        if (!effects_) return;
        if (const RGTexture t = effects_->occlusionTexture()) b.read(t);
        if (const RGTexture t = effects_->reflectionsTexture()) b.read(t);
        if (const RGTexture t = effects_->reflectionHistoryTexture()) b.read(t);
        if (const RGTexture t = effects_->contactShadowTexture()) b.read(t);
        if (ssgi_ && ssgi_->lightTexture()) {
            b.read(ssgi_->lightTexture());
            b.read(ssgi_->chromaTexture());
            b.read(ssgi_->normalTexture());
        }
    };
    graph_.endGroup();  // Depth and Screen Effects
    graph_.beginGroup("Opaque");
    if (msaa) {
        graph_.addPass("Opaque (MSAA)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, msColor, RGLoad::Clear, clearColor);
            b.setDepth(msDepth, msDepthStarted ? RGLoad::Load : RGLoad::Clear, 1.0f, true);
            readShadows(b);
            readEnvironment(b);
            readScreenEffects(b);
            return [this, opaqueCount, terrainVisible](RGContext& c) {
                drawRange(c, 0, opaqueCount, false);
                if (terrainVisible) drawExtensionsOpaque(c);
                if (vfx_) vfx_->drawOpaque(c);
            };
        });
    } else {
        graph_.addPass("Opaque", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, build_.color, cameraColorLoad(), clearColor);
            b.setDepth(build_.depth, cameraDepthLoad(), 1.0f, true);
            readShadows(b);
            readEnvironment(b);
            readScreenEffects(b);
            return [this, opaqueCount, terrainVisible](RGContext& c) {
                drawRange(c, 0, opaqueCount, false);
                if (terrainVisible) drawExtensionsOpaque(c);
                if (vfx_) vfx_->drawOpaque(c);
            };
        });
    }
    if (temporal && !build_.motion) recordMotionVectors();
    // the sky where nothing was drawn, then the air in front of what was
    if (msaa) {
        // the sky + clouds behind every pixel any sample sees them through, then the samples averaged over it
        const RGTexture background = graph_.createTexture("Background", {width_, height_, kHdrFormat});
        effects_->recordMsaaFarDepth(graph_, frameIndex, msDepth, background, build_.depth, clearColor);
        if (skyRecorded) {
            sky_->recordBackground(graph_, frameIndex, background, build_.depth);
            if (cloudsRecorded) clouds_->recordApply(graph_, frameIndex, background, build_.depth);
        }
        effects_->recordMsaaResolve(graph_, frameIndex, msColor, msDepth, background, build_.color, build_.depth);
        build_.colorStarted = build_.depthStarted = true;
    } else if (skyRecorded) {
        sky_->recordBackground(graph_, frameIndex, build_.color, build_.depth);
        if (cloudsRecorded) clouds_->recordApply(graph_, frameIndex, build_.color, build_.depth);
    }
    // this frame's opaque scene + sky for the next frame's SSR: before the water, the air, the fog and the
    // transparent surfaces (their color does not belong to the surfaces in the depth buffer)
    if ((wantSSR || wantSSGI) && build_.colorStarted)
        effects_->recordColorHistory(graph_, current_, frameIndex, build_.color, preExposure_);  // (with mips: SSGI, SSR on rough surfaces)
    for (ExtensionSlot& s : extensions_)
        if (s.active) s.extension->recordAfterSky(graph_, build_.color, build_.depth);
    graph_.endGroup();  // Opaque
    graph_.beginGroup("Atmosphere");
    // the air in front of everything (not under water: the water is in front instead)
    if (skyRecorded && !underwater) sky_->recordAerialPerspective(graph_, frameIndex, build_.color, build_.depth);
    if (fogRecorded && !underwater) fog_->recordApply(graph_, frameIndex, build_.color, build_.depth, &build_.frameSet, &build_.frameOffset);
    if (underwater)
        for (ExtensionSlot& s : extensions_)
            if (s.active && s.extension->cameraInside()) s.extension->recordCameraInside(graph_, build_.color, build_.depth);
    // the depth range this frame sees (opaque objects, terrains, water): next frames fit the cascades to it
    if (effects_ && shadowSettings_.fitToDepth && !planner.cascades().empty() && !view.orthographic && build_.depthStarted)
        effects_->recordDepthRange(graph_, current_, frameIndex, build_.depth, inverse(projection), view.nearPlane,
                                   std::min(view.farPlane, shadowSettings_.distance));
    graph_.endGroup();  // Atmosphere
    // the shadows' debug views (editor): tints the picture after the opaque objects
    if (shadowDebug_ != ShadowDebugView::None && shadowDebugMaterial_ && build_.colorStarted && build_.depthStarted) {
        RGGroup group(graph_, "Debug Views");
        const std::array<float, 4> mode{static_cast<float>(shadowDebug_), 0, 0, 0};
        std::array<float, 4> drawn{};
        for (size_t c = 0; c < planner.cascades().size() && c < 4; ++c) drawn[c] = planner.cascades()[c].render ? 1.0f : 0.0f;
        if (mode != shadowDebugValues_[0] || drawn != shadowDebugValues_[1]) {
            MaterialFile values = materials_[shadowDebugMaterial_].values;
            values.values["_Mode"] = mode;
            values.values["_Drawn"] = drawn;
            updateMaterial(shadowDebugMaterial_, values);
            shadowDebugValues_[0] = mode;
            shadowDebugValues_[1] = drawn;
        }
        RenderContext ctx;
        ctx.graph_ = &graph_;
        ctx.renderer_ = this;
        ctx.view_ = &view;
        ctx.width_ = width_;
        ctx.height_ = height_;
        ctx.frameIndex_ = frameIndex;
        ctx.fullScreen("Shadow Debug", shadowDebugMaterial_, build_.color, build_.color);
    }
    runFeatures(InjectionPoint::AfterOpaque);
    if (view.drawGrid) {
        RGGroup group(graph_, "Editor");
        graph_.addPass("Grid", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, build_.color, cameraColorLoad(), clearColor);
            b.setDepth(build_.depth, cameraDepthLoad(), 1.0f, true);
            return [this](RGContext& c) { drawGrid(c); };
        });
    }
    runFeatures(InjectionPoint::BeforeTransparent);
    graph_.beginGroup("Transparent");
    // visual effects: the scene behind them (soft particles, distortion; depth collisions next frame)
    RGTexture vfxDepth, vfxColor;
    if (vfx_) {
        RGGroup group(graph_, "VFX");
        if (build_.depthStarted) vfxDepth = vfx_->recordDepthCopy(graph_, build_.depth);
        if (build_.colorStarted && vfx_->hasTransparent()) vfxColor = vfx_->recordColorCopy(graph_, build_.color);
    }
    if (opaqueCount < sorted_.size() || (vfx_ && vfx_->hasTransparent())) {
        graph_.addPass("Transparent", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
            b.setColor(0, build_.color, cameraColorLoad(), clearColor);
            b.setDepth(build_.depth, cameraDepthLoad(), 1.0f, true);
            readShadows(b);
            readEnvironment(b);
            if (fogRecorded && fog_->volumeTexture()) b.read(fog_->volumeTexture());
            if (vfxDepth) b.read(vfxDepth);
            if (vfxColor) b.read(vfxColor);
            return [this, opaqueCount, vfxDepth, vfxColor](RGContext& c) {
                if (!vfx_ || !vfx_->hasTransparent()) {
                    drawRange(c, opaqueCount, sorted_.size(), true);
                    return;
                }
                // meshes and effects together, back to front (queue first)
                const Vec3 eye = build_.view->cameraPosition;
                auto meshFirst = [&](size_t item, const Vfx::TransparentDraw& fx) {
                    const DrawItem& d = sorted_[item];
                    const int queue = shaders_[materials_[d.material].shader].meta->state.queue;
                    if (queue != fx.queue) return queue < fx.queue;
                    const float dx = d.instance.position[0] - eye.x, dy = d.instance.position[1] - eye.y, dz = d.instance.position[2] - eye.z;
                    return dx * dx + dy * dy + dz * dz >= fx.distance2;
                };
                size_t next = opaqueCount;
                for (const Vfx::TransparentDraw& fx : vfx_->transparentDraws()) {
                    size_t end = next;
                    while (end < sorted_.size() && meshFirst(end, fx)) ++end;
                    drawRange(c, next, end, true);
                    next = end;
                    vfx_->drawTransparent(c, fx, vfxDepth, vfxColor);
                }
                drawRange(c, next, sorted_.size(), true);
            };
        });
    }
    graph_.endGroup();  // Transparent
    runFeatures(InjectionPoint::AfterTransparent);
    runFeatures(InjectionPoint::BeforePostProcessing);
    // --- post-processing: HDR camera color -> the output (or, when features run after it, a
    // linear image they work on, encoded into the output at the end)
    {
        RGGroup group(graph_, "Post-processing");
        bool featuresAfter = false;
        for (const ActiveFeature& f : features_)
            if (f.entry.enabled && !f.failed && f.feature && (f.point == InjectionPoint::AfterPostProcessing || f.point == InjectionPoint::AfterRendering))
                featuresAfter = true;
        if (!build_.colorStarted) {  // nothing was drawn at all: the background
            graph_.addPass("Clear", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
                b.setColor(0, build_.color, cameraColorLoad(), clearColor);
                return {};
            });
        }
        // motion blur without TAA: the camera's motion vectors
        const bool wantMotionBlur = effects_ && post_ && quality_.motionBlur && view.environment.motionBlur.intensity > 0.0f;
        if (wantMotionBlur && !build_.motion) {
            PostProcess::TemporalInputs t;
            t.graph = &graph_;
            t.target = current_;
            t.frameIndex = frameIndex;
            t.depth = build_.depth;
            t.invViewProj = inverse(projection * view.view);
            t.viewProj = viewProjNoJitter;
            t.prevViewProj = prevViewProj;
            build_.motion = post_->recordCameraMotion(t);
        }
        // temporal anti-aliasing: this frame + the history -> the output's size (upscaling below a render scale of 1)
        if (temporal && build_.motion) {
            PostProcess::TemporalInputs t;
            t.graph = &graph_;
            t.target = current_;
            t.frameIndex = frameIndex;
            t.color = build_.color;
            t.depth = build_.depth;
            t.motion = build_.motion;
            t.outputWidth = outWidth;
            t.outputHeight = outHeight;
            t.invViewProj = inverse(projection * view.view);
            t.viewProj = viewProjNoJitter;
            t.prevViewProj = prevViewProj;
            t.jitterX = jitterX * 0.5f;
            t.jitterY = jitterY * 0.5f;
            t.preExposure = preExposure_;
            t.sharpness = quality_.taaSharpness;
            t.reset = cameraCut;
            if (const RGTexture resolved = post_->recordTemporal(t)) build_.color = resolved;
        }
        // lens effects on the HDR image
        if (effects_) {
            build_.color = effects_->recordDepthOfField(graph_, frameIndex, view.environment, quality_, fxCamera, build_.color, build_.depth);
            if (wantMotionBlur) build_.color = effects_->recordMotionBlur(graph_, frameIndex, view.environment, quality_, fxCamera, build_.color, build_.motion);
        }
        const RGTexture post = featuresAfter ? graph_.createTexture("Camera Color (graded)", {outWidth, outHeight, kHdrFormat}) : build_.output;
        PostProcess::Inputs in;
        in.graph = &graph_;
        in.target = current_;
        in.frameIndex = frameIndex;
        in.hdr = build_.color;
        in.destination = post;
        in.encodeSRGB = !featuresAfter;
        in.env = &view.environment;
        in.quality = &quality_;
        in.preExposure = preExposure_;
        in.deltaTime = view.deltaTime;
        in.time = view.time;
        in.resetExposure = cameraCut;  // a new map, a jump: the exposure of the new picture at once, not adapting to it
        if (view.environment.bloom.dirtTexture && view.environment.bloom.dirtIntensity > 0.0f)
            in.dirtTexture = textureView(view.environment.bloom.dirtTexture);
        if (post_ && post_->record(in)) {
            build_.color = post;
            graph_.setTexture("CameraColor", build_.color);
        }
    }
    runFeatures(InjectionPoint::AfterPostProcessing);
    runFeatures(InjectionPoint::AfterRendering);
    if (build_.color != build_.output) {
        RGGroup group(graph_, "Output");
        // linear (features after post-processing, or no post-processing at all): encode into the output
        if (post_) {
            post_->recordEncode(graph_, frameIndex, build_.color, build_.output, quality_.antiAliasing);
        } else {
            RenderContext ctx;
            ctx.graph_ = &graph_;
            ctx.renderer_ = this;
            ctx.view_ = &view;
            ctx.width_ = outWidth;
            ctx.height_ = outHeight;
            ctx.frameIndex_ = frameIndex;
            ctx.blit("Final", build_.color, build_.output);
        }
    }

    // --- this call's data in the frame ring: frame (camera + one per shadow view), material
    // blocks, lights, clusters, indices, shadow views, instances (camera, then shadow casters)
    for (MaterialHandle m : build_.used) prepareMaterial(materials_[m]);  // may add textures: before writing uniforms
    const size_t frameBytes = alignUp(sizeof(FrameData), alignment_);
    const size_t blockStride = alignUp(kMaxMaterialBytes, alignment_);
    const size_t lightBytes = std::max<size_t>(cl.lights().size() * sizeof(GpuLight), sizeof(GpuLight));
    const size_t clusterBytes = clustered ? cl.clusters().size() * sizeof(uint32_t) : 16;
    const size_t indexBytes = std::max<size_t>(cl.indices().size() * sizeof(uint32_t), 16);
    const size_t shadowViewBytes = std::max<size_t>(planner.views().size(), 1) * sizeof(ShadowViewGpu);
    const size_t instanceBytes = (sorted_.size() + shadowCasters_.size()) * sizeof(SceneInstance);
    const size_t oCasterFrames = frameBytes;
    const size_t oMaterials = oCasterFrames + shadowDraws_.size() * frameBytes;
    const size_t oLights = oMaterials + build_.used.size() * blockStride;
    const size_t oClusters = alignUp(oLights + lightBytes, alignment_);
    const size_t oIndices = alignUp(oClusters + clusterBytes, alignment_);
    const size_t oShadowViews = alignUp(oIndices + indexBytes, alignment_);
    const size_t oInstances = alignUp(oShadowViews + shadowViewBytes, alignment_);
    const size_t oPalettes = alignUp(oInstances + std::max<size_t>(instanceBytes, sizeof(SceneInstance)), alignment_);
    const size_t oPrevInstances = alignUp(oPalettes + std::max<size_t>(skinPaletteBytes_, 16), alignment_);
    const size_t prevInstanceBytes = std::max<size_t>(prevInstances.size(), 1) * sizeof(SceneInstance);
    size_t base = 0;
    uint8_t* data = reserve(frameIndex, oPrevInstances + prevInstanceBytes, base);
    rhi::ResourceSet frameSet = data ? allocateFrameSet(frameIndex) : rhi::ResourceSet{};
    rhi::ResourceSet casterSet = frameSet && !shadowDraws_.empty() ? allocateFrameSet(frameIndex) : rhi::ResourceSet{};
    if (!data || !frameSet || (!shadowDraws_.empty() && !casterSet)) return;
    {
        FrameData fd{};
        const Mat4 viewProj = projection * view.view;  // jittered with temporal anti-aliasing
        frameViewProj_ = viewProj;  // the grid rasterizes its plane exactly like the meshes (same jitter)
        const Mat4 invView = inverse(view.view);
        copyMatrix(view.view, fd.view);
        copyMatrix(projection, fd.proj);
        copyMatrix(viewProj, fd.viewProj);
        copyMatrix(invView, fd.invView);
        copyMatrix(inverse(projection), fd.invProj);
        copyMatrix(inverse(viewProj), fd.invViewProj);
        copyMatrix(prevViewProj, fd.prevViewProj);
        copyMatrix(viewProjNoJitter, fd.viewProjNoJitter);
        fd.jitter[0] = jitterX;
        fd.jitter[1] = jitterY;
        fd.cameraPos[0] = view.cameraPosition.x;
        fd.cameraPos[1] = view.cameraPosition.y;
        fd.cameraPos[2] = view.cameraPosition.z;
        fd.cameraPos[3] = view.orthographic ? 1.0f : 0.0f;
        const Vec3 forward = normalize(Vec3{-invView.m[2][0], -invView.m[2][1], -invView.m[2][2]});
        fd.cameraDir[0] = forward.x;
        fd.cameraDir[1] = forward.y;
        fd.cameraDir[2] = forward.z;
        fd.cameraDir[3] = view.fovY;
        fd.cameraParams[0] = view.nearPlane;
        fd.cameraParams[1] = view.farPlane;
        fd.cameraParams[2] = view.farPlane > 0 ? 1.0f / view.farPlane : 0.0f;
        fd.cameraParams[3] = static_cast<float>(width_) / static_cast<float>(std::max(height_, 1u));
        fd.screen[0] = static_cast<float>(width_);
        fd.screen[1] = static_cast<float>(height_);
        fd.screen[2] = 1.0f / static_cast<float>(std::max(width_, 1u));
        fd.screen[3] = 1.0f / static_cast<float>(std::max(height_, 1u));
        fd.time[0] = view.time;
        fd.time[1] = std::sin(view.time);
        fd.time[2] = std::cos(view.time);
        fd.time[3] = view.deltaTime;
        const SceneLighting& l = view.lighting;
        const Vec3 sun = normalize(l.sunDirection);
        fd.sunDir[0] = sun.x;
        fd.sunDir[1] = sun.y;
        fd.sunDir[2] = sun.z;
        const float toShader = preExposure_ / kPi;  // lux -> what shaders multiply by
        fd.sunDir[3] = l.sunIntensity * toShader;
        for (int i = 0; i < 3; ++i) {
            fd.sunColor[i] = l.sunColor[i];
            fd.ambientSky[i] = l.ambientSky[i] * l.ambientIntensity * toShader;
            fd.ambientEquator[i] = l.ambientEquator[i] * l.ambientIntensity * toShader;
            fd.ambientGround[i] = l.ambientGround[i] * l.ambientIntensity * toShader;
        }
        fd.exposure[0] = preExposure_;
        fd.exposure[1] = 1.0f / std::max(preExposure_, 1e-30f);
        fd.exposure[2] = -std::log2(std::max(preExposure_, 1e-30f) * 1.2f);
        const EnvironmentSettings& env = view.environment;
        if (fogRecorded) std::memcpy(fd.fog, fog_->frameData(), sizeof(fd.fog));
        if (cloudsRecorded) std::memcpy(fd.clouds, clouds_->frameData(), sizeof(fd.clouds));
        fd.origin[0] = view.renderOrigin.x;
        fd.origin[1] = view.renderOrigin.y;
        fd.origin[2] = view.renderOrigin.z;
        if (effects_ && effects_->occlusionTexture()) {
            fd.ao[0] = 1.0f;
            fd.ao[1] = std::clamp(env.ambientOcclusion.directLightingStrength, 0.0f, 1.0f);
        }
        if (vfx_ && vfx_->binsLights()) {
            fd.vfx[0] = 1.0f;
            fd.vfx[1] = static_cast<float>(Vfx::kBinStride - 1);
        }
        if (effects_ && effects_->contactShadowTexture()) fd.screenShadows[0] = 1.0f;
        if (ssgi_ && ssgi_->lightTexture()) {
            std::memcpy(fd.ssgi, ssgi_->frameData(), sizeof(fd.ssgi));
            fd.ao[1] = std::clamp(env.ambientOcclusion.directLightingStrength, 0.0f, 1.0f);  // its visibility instead of GTAO's
        }
        if (effects_ && effects_->reflectionsTexture()) {
            fd.ssr[0] = 1.0f;
            fd.ssr[1] = std::clamp(env.ssr.minSmoothness, 0.0f, 0.99f);
            fd.ssr[2] = effects_->reflectionsExposureRatio(current_);
            fd.ssr[3] = static_cast<float>(effects_->colorHistoryMips(current_) - 1);
        }
        // the sky: ambient light and reflections from its cubemap, the air (physically based sky)
        const Sky::Bindings skyBindings = sky_ ? sky_->bindings(current_) : Sky::Bindings{};
        if (skyRecorded) {
            if (skyBindings.skyLighting && env.sky.ambientFromSky) {
                const float fromCube = preExposure_ / Sky::kCubeScale;
                fd.sky[0] = 1.0f;
                fd.sky[1] = fromCube * std::max(env.sky.reflectionIntensity, 0.0f);
                fd.sky[2] = static_cast<float>(Sky::kReflectionMips - 1);
                fd.sky[3] = fromCube * std::max(env.sky.ambientIntensity, 0.0f);
            }
            if (skyBindings.aerialPerspective) {
                fd.atmosphere[0] = static_cast<float>(Sky::kAerialSize);
                fd.atmosphere[1] = Sky::kAerialDistance;
                fd.atmosphere[2] = l.sunIntensity * std::exp2(env.sky.exposure) * preExposure_;
                fd.atmosphere[3] = std::max(env.physicalSky.aerialPerspective, 0.0f);
            }
            // the sun's light after crossing the atmosphere (redder and dimmer low in the sky)
            if (env.sky.type == static_cast<int32_t>(SkyType::Physical)) {
                float t[3];
                Sky::sunTransmittance(env.physicalSky, view.cameraPosition.y, sun, env.physicalSky.sunDiskSize, t);
                for (int i = 0; i < 3; ++i) fd.sunColor[i] *= t[i];
            }
        }
        fd.clusterGrid[0] = static_cast<float>(ClusteredLights::kX);
        fd.clusterGrid[1] = static_cast<float>(ClusteredLights::kY);
        fd.clusterGrid[2] = static_cast<float>(ClusteredLights::kZ);
        fd.clusterGrid[3] = static_cast<float>(cl.globalCount());
        fd.clusterDepth[0] = cl.depthScale();
        fd.clusterDepth[1] = cl.depthBias();
        fd.clusterDepth[2] = static_cast<float>(cl.lights().size());
        // shadows
        const ShadowSettings& ss = shadowSettings_;
        const std::vector<ShadowCascade>& cascades = planner.cascades();
        const uint32_t kernel = ss.pcfKernel;
        fd.shadowMain[0] = static_cast<float>(cascades.size());
        fd.shadowMain[1] = std::clamp(l.sunShadowStrength, 0.0f, 1.0f);
        fd.shadowMain[2] = ss.filter == ShadowFilter::PCSS ? 1.0f : 0.0f;
        fd.shadowMain[3] = static_cast<float>(kernel);
        const float shadowEnd = cascades.empty() ? 0.0f : cascades.back().splitFar;
        fd.shadowFade[0] = shadowEnd;
        fd.shadowFade[1] = 1.0f / std::max(shadowEnd * ss.fadeRange, 1e-3f);
        fd.shadowFade[2] = std::tan(ss.sunAngle * 0.5f * 3.14159265f / 180.0f);
        fd.shadowFade[3] = static_cast<float>(std::max(shadowMaps_.cascadeResolution, 1u));
        fd.shadowAtlas[0] = ss.normalBias;
        fd.shadowAtlas[1] = static_cast<float>(std::max(shadowMaps_.atlasSize, 1u));
        fd.shadowAtlas[2] = 1.0f / fd.shadowAtlas[1];
        fd.shadowAtlas[3] = static_cast<float>(kernel);
        for (size_t i = 0; i < cascades.size() && i < ShadowPlanner::kMaxCascades; ++i) {
            fd.cascadeSplits[i] = cascades[i].splitFar;
            fd.cascadeTexel[i] = cascades[i].texelWorld;
            fd.cascadeDepth[i] = cascades[i].depthRange;
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) fd.cascades[i * 4 + static_cast<size_t>(c)][r] = cascades[i].viewProj.m[c][r];
        }
        std::memcpy(data, &fd, sizeof(fd));

        // the frame data of each shadow view: the light is the camera
        for (size_t d = 0; d < shadowDraws_.size(); ++d) {
            ShadowDraw& draw = shadowDraws_[d];
            FrameData cf = fd;
            Mat4 v, p;
            Vec3 lightEye, dir;
            float mode, texel;
            if (draw.layer >= 0) {
                const ShadowCascade& c = cascades[static_cast<size_t>(draw.layer)];
                v = c.view;
                p = c.projection;
                lightEye = c.eye;
                dir = c.direction;
                mode = 1.0f;
                texel = c.texelWorld;
                cf.cameraPos[3] = 1.0f;
            } else {
                const ShadowView& sv = planner.views()[draw.view];
                v = sv.view;
                p = sv.projection;
                lightEye = sv.position;
                const Mat4 inv = inverse(sv.view);
                dir = normalize(Vec3{-inv.m[2][0], -inv.m[2][1], -inv.m[2][2]});
                mode = 2.0f;
                texel = sv.texelPerMeter;
                cf.cameraPos[3] = 0.0f;
            }
            const Mat4 vp = p * v;
            copyMatrix(v, cf.view);
            copyMatrix(p, cf.proj);
            copyMatrix(vp, cf.viewProj);
            copyMatrix(inverse(v), cf.invView);
            copyMatrix(inverse(p), cf.invProj);
            copyMatrix(inverse(vp), cf.invViewProj);
            cf.cameraPos[0] = lightEye.x;
            cf.cameraPos[1] = lightEye.y;
            cf.cameraPos[2] = lightEye.z;
            cf.cameraDir[0] = dir.x;
            cf.cameraDir[1] = dir.y;
            cf.cameraDir[2] = dir.z;
            cf.shadowCaster[0] = mode;
            cf.shadowCaster[1] = ss.depthBias;
            cf.shadowCaster[3] = texel;
            cf.shadowMain[0] = 0.0f;  // nothing samples shadow maps while they are being drawn
            const size_t offset = oCasterFrames + d * frameBytes;
            std::memcpy(data + offset, &cf, sizeof(cf));
            draw.frameOffset = base + offset;
        }

        size_t offset = oMaterials;
        for (MaterialHandle m : build_.used) {
            const std::vector<uint8_t>& block = materials_[m].block;
            std::memset(data + offset, 0, kMaxMaterialBytes);
            std::memcpy(data + offset, block.data(), std::min<size_t>(block.size(), kMaxMaterialBytes));
            materialOffsets_[m] = base + offset;
            offset += blockStride;
        }
        std::memset(data + oLights, 0, lightBytes);
        if (!cl.lights().empty()) std::memcpy(data + oLights, cl.lights().data(), cl.lights().size() * sizeof(GpuLight));
        std::memset(data + oClusters, 0, clusterBytes);
        if (clustered) std::memcpy(data + oClusters, cl.clusters().data(), clusterBytes);
        std::memset(data + oIndices, 0, indexBytes);
        if (!cl.indices().empty()) std::memcpy(data + oIndices, cl.indices().data(), cl.indices().size() * sizeof(uint32_t));
        std::memset(data + oShadowViews, 0, shadowViewBytes);
        const float atlas = static_cast<float>(std::max(shadowMaps_.atlasSize, 1u));
        for (size_t i = 0; i < planner.views().size(); ++i) {
            const ShadowView& sv = planner.views()[i];
            ShadowViewGpu g{};
            copyMatrix(sv.viewProj, g.viewProj);
            g.rect[0] = static_cast<float>(sv.x) / atlas;
            g.rect[1] = static_cast<float>(sv.y) / atlas;
            g.rect[2] = g.rect[3] = static_cast<float>(sv.size) / atlas;
            g.params[0] = sv.texelPerMeter;
            g.params[1] = sv.render ? 1.0f : 0.0f;  // redrawn this frame (debug view "updates")
            std::memcpy(data + oShadowViews + i * sizeof(ShadowViewGpu), &g, sizeof(g));
        }
        for (size_t i = 0; i < sorted_.size(); ++i)
            std::memcpy(data + oInstances + i * sizeof(SceneInstance), &sorted_[i].instance, sizeof(SceneInstance));
        for (size_t i = 0; i < shadowCasters_.size(); ++i)
            std::memcpy(data + oInstances + (sorted_.size() + i) * sizeof(SceneInstance), &sorted_[shadowCasters_[i]].instance,
                        sizeof(SceneInstance));
        for (const SkinJob& job : skinJobs_) {
            const DrawItem& item = sorted_[job.item];
            std::memcpy(data + oPalettes + size_t{job.paletteRow} * 16, item.bones, size_t{item.boneCount} * 12 * sizeof(float));
        }
        if (!prevInstances.empty()) std::memcpy(data + oPrevInstances, prevInstances.data(), prevInstances.size() * sizeof(SceneInstance));
        ctx_->flush(ring.buffer.buffer, base, oPrevInstances + prevInstanceBytes);

        // Two frame sets: the camera's samples the shadow maps, the shadow pass's binds the 1x1
        // placeholders instead (a map is never bound for sampling while it is a render target).
        const rhi::Buffer buffer = ring.buffer.buffer;
        auto writeSet = [&](rhi::ResourceSet set, bool realShadowMaps) {
            using rhi::ResourceType;
            const Sky::Bindings sb = sky_->bindings(current_);
            const rhi::ResourceWrite writes[22] = {
                rhi::bufferWrite(0, ResourceType::UniformBufferDynamic, buffer, 0, sizeof(FrameData)),  // + dynamic offset: camera or shadow view
                rhi::bufferWrite(1, ResourceType::UniformBufferDynamic, buffer, 0, kMaxMaterialBytes),  // + dynamic offset per material
                rhi::bufferWrite(2, ResourceType::StorageBuffer, buffer, base + oLights, lightBytes),
                rhi::bufferWrite(3, ResourceType::StorageBuffer, buffer, base + oClusters, clusterBytes),
                rhi::bufferWrite(4, ResourceType::StorageBuffer, buffer, base + oIndices, indexBytes),
                rhi::bufferWrite(5, ResourceType::StorageBuffer, buffer, base + oShadowViews, shadowViewBytes),
                rhi::textureWrite(6, ResourceType::SampledTexture, realShadowMaps ? shadowMaps_.cascades.view : shadowMaps_.dummyArray.view),
                rhi::textureWrite(7, ResourceType::SampledTexture, realShadowMaps ? shadowMaps_.atlas.view : shadowMaps_.dummy.view),
                rhi::textureWrite(10, ResourceType::SampledTexture, sb.cube),
                rhi::textureWrite(11, ResourceType::SampledTexture, sb.aerial),
                rhi::bufferWrite(12, ResourceType::StorageBuffer, sb.harmonics),
                rhi::textureWrite(14, ResourceType::SampledTexture, fog_->volumeView(current_)),
                rhi::textureWrite(15, ResourceType::SampledTexture, clouds_->shadowView(current_)),
                rhi::textureWrite(16, ResourceType::SampledTexture, effects_->occlusionView(current_)),
                rhi::textureWrite(17, ResourceType::SampledTexture, effects_->reflectionsView(current_)),
                rhi::textureWrite(20, ResourceType::SampledTexture, effects_->contactShadowView(current_)),
                rhi::textureWrite(21, ResourceType::SampledTexture, ssgi_->lightView(current_)),
                rhi::textureWrite(22, ResourceType::SampledTexture, ssgi_->chromaView(current_)),
                rhi::textureWrite(23, ResourceType::SampledTexture, ssgi_->normalView(current_)),
                rhi::textureWrite(24, ResourceType::SampledTexture, effects_->reflectionHistoryView(current_)),
                // particle lights (placeholders without visual effects: the shaders do not read them then)
                vfx_ ? rhi::bufferWrite(18, ResourceType::StorageBuffer, vfx_->lightBuffer())
                     : rhi::bufferWrite(18, ResourceType::StorageBuffer, buffer, base + oLights, lightBytes),
                vfx_ ? rhi::bufferWrite(19, ResourceType::StorageBuffer, vfx_->binBuffer())
                     : rhi::bufferWrite(19, ResourceType::StorageBuffer, buffer, base + oIndices, indexBytes),
            };
            ctx_->updateSet(set, writes);
        };
        writeSet(frameSet, shadowMapsBound);
        if (casterSet) writeSet(casterSet, false);

        // the skinning pass's set 0: this frame's palettes and the output vertices
        if (!skinJobs_.empty()) {
            rhi::ResourceSet skinSet = {};
            for (;;) {
                bool fresh = false;
                if (ring.skinPool == ring.skinPools.size()) {
                    const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kSetsPerPool * 2};
                    const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
                    if (!pool) break;
                    ring.skinPools.push_back(pool);
                    fresh = true;
                }
                skinSet = ctx_->allocateSet(ring.skinPools[ring.skinPool], skinFrameLayout_);
                if (skinSet || fresh) break;
                ++ring.skinPool;  // full: the next one
            }
            if (skinSet) {
                const rhi::ResourceWrite writes[2] = {
                    rhi::bufferWrite(0, rhi::ResourceType::StorageBuffer, buffer, base + oPalettes, std::max<size_t>(skinPaletteBytes_, 16)),
                    rhi::bufferWrite(1, rhi::ResourceType::StorageBuffer, ring.skinned.buffer),
                };
                ctx_->updateSet(skinSet, writes);
            }
            build_.skinFrameSet = skinSet;
            build_.skinnedBuffer = ring.skinned.buffer;
            if (!skinSet) {  // nothing gets deformed: draw the bind poses rather than garbage
                skinJobs_.clear();
                std::fill(skinnedOffset_.begin(), skinnedOffset_.end(), kNotSkinned);
            }
        }
    }
    build_.frameSet = frameSet;
    build_.casterSet = casterSet;
    build_.frameOffset = base;  // dynamic offset of the camera's frame data
    build_.ringBuffer = ring.buffer.buffer;
    build_.instanceOffset = base + oInstances;
    prevInstanceOffset_ = base + oPrevInstances;
    build_.casterInstanceOffset = base + oInstances + sorted_.size() * sizeof(SceneInstance);

    // --- run it
    graph_.compile();
    graph_.execute(cmd);
    stats_.terrains = stats_.terrainPatches = 0;
    for (const ExtensionSlot& s : extensions_)
        if (s.active) s.extension->addStats(stats_);
    target.prevViewProj = viewProjNoJitter;
    target.prevCamera = view.cameraPosition;
    target.prevTime = view.time;
    target.hasPrev = true;
    target.prevAA = quality_.antiAliasing;
    for (const RGPassInfo& p : graph_.passInfo())
        if (p.name == "Shadows") stats_.shadowGpuMs = p.gpuMs;
    if (timed) {
        cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, q + 1);
        cmd.writeTimestamp(rhi::stage::AllCommands, timestamps_, q + 2);
        timestampsWritten_[frameIndex] = true;
    }
}

// ================================================================================== visual effects

SceneRenderer::EffectStats SceneRenderer::effectStats() const {
    EffectStats s;
    if (!vfx_) return s;
    const Vfx::Stats& v = vfx_->stats();
    s.effects = v.instances;
    s.systems = v.systems;
    s.particles = v.particles;
    s.lights = v.lights;
    s.parked = v.parked;
    s.reused = v.reused;
    s.budgetScale = v.budgetScale;
    return s;
}

std::string SceneRenderer::effectError(uint64_t assetId) const {
    if (!vfx_) return "visual effects are unavailable on this device";
    return vfx_->effectError(assetId);
}

// ================================================================================== motion vectors

bool SceneRenderer::createMotionPipeline(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    std::string error;
    const std::vector<uint32_t> vsCode = readSpirv(shaderDirectory + "/motion.vsMotion" + rhi::shaderFileSuffix(device.caps()), &error);
    const std::vector<uint32_t> psCode = readSpirv(shaderDirectory + "/motion.psMotion" + rhi::shaderFileSuffix(device.caps()), &error);
    rhi::ShaderModule vs = createModule(device, vsCode, "motion.vsObjectMotion"), ps = createModule(device, psCode, "motion.psObjectMotion");
    if (!vs || !ps) {
        if (vs) device.destroyShader(vs);
        if (ps) device.destroyShader(ps);
        return false;
    }
    static const rhi::VertexBufferLayout bindings[3] = {
        {0, sizeof(MeshVertex), rhi::VertexRate::Vertex},
        {1, sizeof(SceneInstance), rhi::VertexRate::Instance},
        {3, sizeof(SceneInstance), rhi::VertexRate::Instance},  // last frame's transform
    };
    static const rhi::VertexAttribute attributes[7] = {
        {0, 0, rhi::Format::RGB32Float, offsetof(MeshVertex, position)},
        {4, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {5, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {7, 1, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
        {10, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, position)},
        {11, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, scale)},
        {13, 3, rhi::Format::RGBA32Float, offsetof(SceneInstance, roll)},
    };
    rhi::GraphicsPipelineDesc p;
    p.vertex = vs;
    p.vertexEntry = "vsMotion";
    p.fragment = ps;
    p.fragmentEntry = "psMotion";
    p.layout = layout_;
    p.vertexBuffers = bindings;
    p.vertexAttributes = attributes;
    p.cull = rhi::CullMode::None;
    p.depthTest = true;
    p.depthWrite = false;
    p.depthCompare = rhi::CompareOp::LessOrEqual;
    const rhi::Format colorFormat = kHdrFormat;  // the motion vector texture (RGBA16F, xy used)
    rhi::BlendState blend;
    blend.writeMask = 0x3;  // r, g
    p.colorFormats = std::span<const rhi::Format>(&colorFormat, 1);
    p.blend = std::span<const rhi::BlendState>(&blend, 1);
    p.depthFormat = kDepthFormat;
    p.name = "object motion";
    motionPipeline_ = device.createGraphicsPipeline(p);
    const bool ok = static_cast<bool>(motionPipeline_);
    device.destroyShader(vs);
    device.destroyShader(ps);
    if (!ok) motionPipeline_ = {};
    return ok;
}

void SceneRenderer::drawObjectMotion(RGContext& c) {
    if (!motionPipeline_ || movingItems_.empty()) return;
    rhi::CommandList& cmd = c.cmd;
    cmd.bindPipeline(rhi::BindPoint::Graphics, motionPipeline_);
    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), 0};
    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&build_.frameSet, 1), std::span<const uint32_t>(dynamicOffsets, 2));
    for (size_t k = 0; k < movingItems_.size(); ++k) {
        const uint32_t i = movingItems_[k];
        const DrawItem& item = sorted_[i];
        const MeshHandle h = item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const bool part = h == item.mesh && item.indexCount > 0 && uint64_t{item.firstIndex} + item.indexCount <= mesh.indexCount;
        const uint32_t indexCount = part ? item.indexCount : mesh.indexCount, firstIndex = part ? item.firstIndex : 0;
        const uint64_t current = build_.instanceOffset + uint64_t{i} * sizeof(SceneInstance);
        const uint64_t previous = prevInstanceOffset_ + uint64_t{k} * sizeof(SceneInstance);
        cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&build_.ringBuffer, 1), std::span<const uint64_t>(&current, 1));
        cmd.bindVertexBuffers(3, std::span<const rhi::Buffer>(&build_.ringBuffer, 1), std::span<const uint64_t>(&previous, 1));
        bindMeshVertices(cmd, i, mesh);
        cmd.bindIndexBuffer(mesh.indices.buffer, 0, rhi::IndexType::Uint32);
        cmd.drawIndexed(indexCount, 1, firstIndex, 0, 0);
    }
}

// ================================================================================== GPU skinning

bool SceneRenderer::createSkinning(const std::string& shaderDirectory) {
    rhi::Device& device = *ctx_;
    std::string error;
    const std::vector<uint32_t> code = readSpirv(shaderDirectory + "/skinning.csSkin" + rhi::shaderFileSuffix(device.caps()), &error);
    if (code.empty()) return false;
    rhi::ResourceBinding b[2]{};
    for (uint32_t i = 0; i < 2; ++i) b[i] = {i, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}};
    skinFrameLayout_ = device.createSetLayout(b);
    skinMeshLayout_ = device.createSetLayout(b);
    if (!skinFrameLayout_ || !skinMeshLayout_) return false;
    const rhi::PushConstantRange range{rhi::shader_stage::Compute, 0, 16};
    const rhi::ResourceSetLayout sets[2] = {skinFrameLayout_, skinMeshLayout_};
    skinLayout_ = device.createPipelineLayout({sets, std::span<const rhi::PushConstantRange>(&range, 1)});
    if (!skinLayout_) return false;
    // one set per skinned mesh asset that is loaded
    constexpr uint32_t kMaxSkinnedMeshes = 4096;
    const rhi::PoolSize size{rhi::ResourceType::StorageBuffer, kMaxSkinnedMeshes * 2};
    skinMeshPool_ = device.createSetPool(kMaxSkinnedMeshes, std::span<const rhi::PoolSize>(&size, 1), true);
    if (!skinMeshPool_) return false;
    skinPoolRef_ = std::make_shared<rhi::ResourceSetPool>(skinMeshPool_);
    rhi::ShaderModule module = createModule(device, code, "skin.csSkin");
    if (!module) return false;
    skinPipeline_ = device.createComputePipeline({module, "csSkin", skinLayout_, "skinning"});
    device.destroyShader(module);
    return static_cast<bool>(skinPipeline_);
}

void SceneRenderer::planSkinning(uint32_t frameIndex) {
    skinJobs_.clear();
    skinnedOffset_.assign(sorted_.size(), kNotSkinned);
    skinPaletteBytes_ = 0;
    if (!skinPipeline_) return;
    uint32_t rows = 0;
    size_t outBytes = 0;
    // the parts of one posed mesh (several materials) share its palette: skinned once
    std::unordered_map<const float*, size_t> jobOfPalette;
    std::vector<std::pair<uint32_t, size_t>> sharing;  // item, job
    for (size_t i = 0; i < sorted_.size(); ++i) {
        const DrawItem& item = sorted_[i];
        if (!item.bones || item.boneCount == 0 || item.mesh >= meshes_.size()) continue;
        const GpuMesh& mesh = meshes_[item.mesh];
        if (!mesh.skinSet || !mesh.indexCount || mesh.boneCount != item.boneCount) continue;
        auto shared = jobOfPalette.find(item.bones);
        if (shared != jobOfPalette.end() && skinJobs_[shared->second].mesh == item.mesh) {
            sharing.push_back({static_cast<uint32_t>(i), shared->second});
            continue;
        }
        jobOfPalette[item.bones] = skinJobs_.size();
        skinJobs_.push_back({static_cast<uint32_t>(i), item.mesh, rows, static_cast<uint32_t>(outBytes)});
        rows += item.boneCount * 3;
        outBytes += size_t{mesh.vertexCount} * sizeof(MeshVertex);
    }
    if (skinJobs_.empty()) return;
    // the output lives in a per-frame-slot buffer (render() may run several times per frame: each
    // call appends; a buffer that grows is replaced, earlier calls keep the old one alive)
    FrameRing& ring = rings_[frameIndex];
    if (!ring.skinned.buffer || ring.skinnedUsed + outBytes > ring.skinned.capacity) {
        size_t capacity = std::max<size_t>(ring.skinned.capacity * 2, 4u << 20);
        while (capacity < outBytes) capacity *= 2;
        destroyBufferLater(ring.skinned);
        if (!createBuffer(ring.skinned, "Skinned vertices", capacity, rhi::buffer_usage::Vertex | rhi::buffer_usage::Storage | rhi::buffer_usage::DeviceAddress, false)) {
            logError("skinning buffer allocation failed ({} bytes)", capacity);
            ring.skinned = Buffer{};
            skinJobs_.clear();
            return;
        }
        ring.skinnedUsed = 0;
    }
    const size_t start = ring.skinnedUsed;
    ring.skinnedUsed += outBytes;
    for (SkinJob& job : skinJobs_) {
        job.outByte += static_cast<uint32_t>(start);
        skinnedOffset_[job.item] = job.outByte;
        ++stats_.skinnedMeshes;
        stats_.skinnedVertices += meshes_[job.mesh].vertexCount;
    }
    for (const auto& [item, job] : sharing) skinnedOffset_[item] = skinJobs_[job].outByte;
    skinPaletteBytes_ = size_t{rows} * 16;
}

void SceneRenderer::tagDraw(rhi::CommandList& cmd, MeshHandle mesh, MaterialHandle material, size_t first, size_t last, const uint32_t* items) {
    if (!cmd.capturing()) return;
    tagEntities_.clear();
    for (size_t i = first; i < last; ++i) {
        const DrawItem& d = sorted_[items ? items[i] : i];
        if (d.entity) tagEntities_.push_back(d.entity);
    }
    const uint64_t meshAsset = mesh < meshes_.size() ? meshes_[mesh].asset : 0;
    const uint64_t materialAsset = material < materials_.size() ? materials_[material].asset : 0;
    cmd.objectTag(meshAsset, materialAsset, tagEntities_);
}

void SceneRenderer::recordSkinning(rhi::CommandList& cmd) {
    if (skinJobs_.empty() || !build_.skinFrameSet) return;
    // earlier draws of this frame may still read the buffer (another render() call): wait for them
    cmd.barrier(rhi::MemoryBarrier{rhi::stage::VertexAttributeInput, 0, rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite});

    cmd.bindPipeline(rhi::BindPoint::Compute, skinPipeline_);
    cmd.bindSets(rhi::BindPoint::Compute, skinLayout_, 0, std::span<const rhi::ResourceSet>(&build_.skinFrameSet, 1));
    for (const SkinJob& job : skinJobs_) {
        const GpuMesh& mesh = meshes_[job.mesh];
        cmd.bindSets(rhi::BindPoint::Compute, skinLayout_, 1, std::span<const rhi::ResourceSet>(&mesh.skinSet, 1));
        if (cmd.capturing()) cmd.objectTag(mesh.asset, 0, {}, "skinned mesh");
        const uint32_t push[4] = {mesh.vertexCount, job.paletteRow, job.outByte, 0};
        cmd.pushConstants(skinLayout_, rhi::shader_stage::Compute, 0, sizeof(push), push);
        cmd.dispatch((mesh.vertexCount + 63) / 64, 1, 1);
    }

    cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::VertexAttributeInput,
                                   rhi::access::VertexAttributeRead});
}

bool SceneRenderer::sameDraw(size_t a, size_t b) const {
    const DrawItem& x = sorted_[a];
    const DrawItem& y = sorted_[b];
    return !skinnedItem(a) && !skinnedItem(b) && x.mesh == y.mesh && x.material == y.material && x.firstIndex == y.firstIndex &&
           x.indexCount == y.indexCount;
}

void SceneRenderer::bindMeshVertices(rhi::CommandList& cmd, size_t item, const GpuMesh& mesh) const {
    const uint64_t zero = 0;
    if (skinnedItem(item) && build_.skinnedBuffer) {
        const uint64_t offset = skinnedOffset_[item];
        cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&build_.skinnedBuffer, 1), std::span<const uint64_t>(&offset, 1));
    } else {
        cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&mesh.vertices.buffer, 1), std::span<const uint64_t>(&zero, 1));
    }
    cmd.bindVertexBuffers(2, std::span<const rhi::Buffer>(&mesh.vertices.buffer, 1), std::span<const uint64_t>(&zero, 1));  // the bind pose
}

void SceneRenderer::drawRange(RGContext& c, size_t begin, size_t end, bool transparentPass) {
    if (begin >= end) return;
    rhi::CommandList& cmd = c.cmd;
    const rhi::Format colorFormat = c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined;
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    rhi::Pipeline boundPipeline = {};
    MaterialHandle boundMaterial = UINT32_MAX;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    size_t first = begin;
    while (first < end) {
        size_t last = first;
        // skinned items have vertices of their own: never instanced together
        if (skinnedItem(first)) ++last;
        else
            while (last < end && sameDraw(first, last)) ++last;
        const MaterialHandle mat = sorted_[first].material;
        MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const uint32_t count = static_cast<uint32_t>(last - first);
        const DrawItem& head = sorted_[first];
        const bool part = h == head.mesh && head.indexCount > 0 && uint64_t{head.firstIndex} + head.indexCount <= mesh.indexCount;
        const uint32_t indexCount = part ? head.indexCount : mesh.indexCount, firstIndex = part ? head.firstIndex : 0;
        (void)transparentPass;
        if (materials_[mat].textures) {
            const rhi::Pipeline pipeline = pipelineFor(mat, colorFormat, c.depthFormat, -1, -1, -1, c.samples);
            // SkipUntilReady: not drawn while its pipeline compiles (one atomic load, only for such materials)
            if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
                if (pipeline != boundPipeline) {
                    cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                    boundPipeline = pipeline;
                    boundMaterial = UINT32_MAX;
                }
                if (mat != boundMaterial) {
                    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(materialOffsets_[mat])};
                    rhi::ResourceSet sets[2] = {build_.frameSet, materials_[mat].textures};
                    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                    boundMaterial = mat;
                }
                bindMeshVertices(cmd, first, mesh);
                cmd.bindIndexBuffer(mesh.indices.buffer, 0, rhi::IndexType::Uint32);
                if (cmd.capturing()) tagDraw(cmd, h, mat, first, last);
                cmd.drawIndexed(indexCount, count, firstIndex, 0, static_cast<uint32_t>(first));
                stats_.instances += count;
                stats_.triangles += uint64_t{indexCount / 3} * count;
            }
        }
        ++stats_.drawCalls;
        first = last;
    }
}

void SceneRenderer::syncExtensions() {
    const RendererExtensionRegistry& registry = RendererExtensionRegistry::instance();
    if (extensionsVersion_ == registry.version()) return;
    extensionsVersion_ = registry.version();
    shutdownExtensions();  // a package came or went: build the list again
    ExtensionInit init;
    init.device = ctx_;
    init.post = post_.get();
    init.frameSetLayout = frameSetLayout_;
    for (const ExtensionType& type : registry.types()) {
        if (!type.create) continue;
        if (type.tier == rhi::Tier::Full && ctx_->caps().tier == rhi::Tier::Compat) {
            logInfo("{} is not drawn: it needs the Full renderer tier, this device runs the Compat tier", type.id);
            continue;
        }
        std::unique_ptr<RendererExtension> extension = type.create();
        std::string error;
        if (!extension || !extension->init(*this, init, &error)) {
            if (extension) extension->shutdown();
            if (post_) logWarn("{} cannot draw ({})", type.id, error);
            continue;
        }
        extensions_.push_back({type.id, std::move(extension), false});
    }
}

void SceneRenderer::shutdownExtensions() {
    if (extensions_.empty()) return;
    if (ctx_) ctx_->waitIdle();
    for (auto it = extensions_.rbegin(); it != extensions_.rend(); ++it) it->extension->shutdown();
    extensions_.clear();
}

ExtensionDraw SceneRenderer::extensionDraw() const {
    const size_t material = materialOffsets_.empty() || materialOffsets_[0] == SIZE_MAX ? 0 : materialOffsets_[0];
    return {build_.frameSet, static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(material)};
}

void SceneRenderer::drawExtensionsOpaque(RGContext& c) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_)
        if (s.active) {
            rhi::ScopedLabel label(c.cmd, s.id);
            s.extension->drawOpaque(c, d);
        }
}

void SceneRenderer::drawExtensionsPrepass(RGContext& c) {
    const ExtensionDraw d = extensionDraw();
    for (ExtensionSlot& s : extensions_)
        if (s.active) {
            rhi::ScopedLabel label(c.cmd, s.id);
            s.extension->drawPrepass(c, d);
        }
}

void SceneRenderer::drawGrid(RGContext& c) {
    const SceneView& view = *build_.view;
    {
        PushData push{};
        // the frame's (jittered) view-projection: the grid's plane gets the same depth as a mesh lying in it
        const Mat4& viewProj = frameViewProj_;
        for (int col = 0; col < 4; ++col) {
            float* dst = col == 0 ? push.c0 : col == 1 ? push.c1 : col == 2 ? push.c2 : push.c3;
            for (int r = 0; r < 4; ++r) dst[r] = viewProj.m[col][r];
        }
        push.cameraPos[0] = view.cameraPosition.x;
        push.cameraPos[1] = view.cameraPosition.y;
        push.cameraPos[2] = view.cameraPosition.z;
        push.cameraPos[3] = view.gridExtent;
        c.cmd.bindPipeline( rhi::BindPoint::Graphics, gridPipeline_);
        c.cmd.pushConstants(layout_, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(push), &push);
        c.cmd.draw(6, 1, 0, 0);
    }
    ++stats_.drawCalls;
}

void SceneRenderer::recordDrawRenderers(RGContext& c, const DrawRenderersSettings& settings) {
    rhi::CommandList& cmd = c.cmd;
    const rhi::Format colorFormat = c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined;
    const bool overridden = settings.overrideMaterial != kNoMaterial && settings.overrideMaterial < materials_.size() &&
                            materials_[settings.overrideMaterial].alive;
    size_t begin = 0, end = sorted_.size();
    if (settings.queue == RenderQueue::Opaque) end = build_.opaqueCount;
    else if (settings.queue == RenderQueue::Transparent) begin = build_.opaqueCount;
    const rhi::Buffer instanceBuffer = build_.ringBuffer;
    const uint64_t instanceOffset = build_.instanceOffset;
    cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&instanceBuffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
    rhi::Pipeline boundPipeline = {};
    MaterialHandle boundMaterial = UINT32_MAX;
    auto passes = [&](const DrawItem& d) { return (d.layers & settings.layerMask) != 0; };
    size_t first = begin;
    while (first < end) {
        if (!passes(sorted_[first])) {
            ++first;
            continue;
        }
        const MaterialHandle mat = overridden ? settings.overrideMaterial : sorted_[first].material;
        size_t last = first + 1;
        while (!skinnedItem(first) && last < end && !skinnedItem(last) && passes(sorted_[last]) && sorted_[last].mesh == sorted_[first].mesh &&
               sorted_[last].firstIndex == sorted_[first].firstIndex && sorted_[last].indexCount == sorted_[first].indexCount &&
               (overridden || sorted_[last].material == sorted_[first].material))
            ++last;
        const MeshHandle h = sorted_[first].mesh < meshes_.size() && meshes_[sorted_[first].mesh].indexCount ? sorted_[first].mesh : 0;
        const GpuMesh& mesh = meshes_[h];
        const rhi::Pipeline pipeline = materials_[mat].textures && materialOffsets_[mat] != SIZE_MAX
                                        ? pipelineFor(mat, colorFormat, c.depthFormat, settings.depthTest, settings.depthWrite, settings.cull, c.samples)
                                        : rhi::Pipeline{};
        if (pipeline) {
            if (pipeline != boundPipeline) {
                cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                boundPipeline = pipeline;
                boundMaterial = UINT32_MAX;
            }
            if (mat != boundMaterial) {
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(materialOffsets_[mat])};
                rhi::ResourceSet sets[2] = {build_.frameSet, materials_[mat].textures};
                cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                boundMaterial = mat;
            }
            const DrawItem& head = sorted_[first];
            const bool part = h == head.mesh && head.indexCount > 0 && uint64_t{head.firstIndex} + head.indexCount <= mesh.indexCount;
            const uint32_t indexCount = part ? head.indexCount : mesh.indexCount, firstIndex = part ? head.firstIndex : 0;
            bindMeshVertices(cmd, first, mesh);
            cmd.bindIndexBuffer(mesh.indices.buffer, 0, rhi::IndexType::Uint32);
            cmd.drawIndexed(indexCount, static_cast<uint32_t>(last - first), firstIndex, 0, static_cast<uint32_t>(first));
            ++stats_.drawCalls;
            stats_.instances += static_cast<uint32_t>(last - first);
            stats_.triangles += uint64_t{indexCount / 3} * (last - first);
        }
        first = last;
    }
}

bool SceneRenderer::isFullScreen(MaterialHandle m) const {
    if (m >= materials_.size() || !materials_[m].alive) return false;
    const ShaderHandle s = materials_[m].shader;
    return s < shaders_.size() && shaders_[s].alive && shaders_[s].meta && shaders_[s].meta->state.fullScreen;
}

bool SceneRenderer::isTransparent(MaterialHandle m) const {
    if (m >= materials_.size() || !materials_[m].alive) return false;
    const ShaderHandle s = materials_[m].shader;
    return s < shaders_.size() && shaders_[s].alive && shaders_[s].meta && shaders_[s].meta->state.transparent;
}

void SceneRenderer::recordFullScreen(RGContext& c, MaterialHandle material, RGTexture source, RGTexture depth) {
    if (!isFullScreen(material) || !materials_[material].textures || materialOffsets_[material] == SIZE_MAX) return;
    const rhi::Pipeline pipeline = pipelineFor(material, c.colorCount ? c.colorFormats[0] : rhi::Format::Undefined, rhi::Format::Undefined, -1, -1, -1, c.samples);
    rhi::ResourceSet inputs = allocateInputSet(c.frameIndex);
    if (!pipeline || !inputs) return;
    const rhi::ResourceWrite writes[2] = {
        rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, source ? c.view(source) : textures_[0].image.view, rhi::Layout::ShaderReadOnly,
                          samplers_[1][1]),
        rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, depth ? c.view(depth) : shadowMaps_.dummy.view, rhi::Layout::ShaderReadOnly,
                          samplers_[0][1]),
    };
    ctx_->updateSet(inputs, writes);
    c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(build_.frameOffset), static_cast<uint32_t>(materialOffsets_[material])};
    rhi::ResourceSet sets[3] = {build_.frameSet, materials_[material].textures, inputs};
    c.cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 3), std::span<const uint32_t>(dynamicOffsets, 2));
    c.cmd.draw(3, 1, 0, 0);
    ++stats_.drawCalls;
}

// ================================================================================== shadow pass

void SceneRenderer::planShadows(const SceneView& view, size_t opaqueCount, bool cut) {
    ME_PROFILE_SCOPE("Render: shadow planning");
    shadowDraws_.clear();
    shadowCasters_.clear();
    ShadowPlanner& planner = *shadowPlanner_;
    ShadowSettings settings = shadowSettings_;
    const bool on = ensureShadowMaps();
    if (!on) settings.enabled = false;  // the planner then plans nothing

    // what wants shadows: the main light, and the visible local lights that cast them
    const SceneLighting& lighting = view.lighting;
    const bool sun = lighting.sunCastShadows && lighting.sunIntensity > 0.0f && lighting.sunShadowStrength > 0.0f;
    // the sun direction of the shadows: the real one, or one following it in steps (edges stand still between them)
    const Vec3 realSun = normalize(lighting.sunDirection);
    if (settings.sunDirectionStep <= 0.0f || dot(shadowSun_, shadowSun_) < 0.5f || cut ||
        dot(shadowSun_, realSun) < std::cos(settings.sunDirectionStep * kPi / 180.0f))
        shadowSun_ = realSun;
    // the depth range the camera saw a couple of frames ago (cascades fitted to it); forgotten on cuts
    CascadeFitState& fit = planner.fitState(current_);
    DepthFit measured;
    if (cut || !settings.fitToDepth) {
        fit.reset();
        if (effects_) effects_->resetDepthRange(current_);
    } else if (effects_) {
        measured = effects_->depthRange(current_, build_.frameIndex);
    }
    planner.planCascades(view, settings, sun ? shadowSun_ : Vec3{0, 0, 0}, &fit, measured, view.deltaTime);
    planner.scheduleCascades(settings.cascadeUpdate, current_, view.renderOrigin, cut);
    ClusteredLights& cl = *clusters_;
    std::vector<ShadowPlanner::Candidate> candidates;
    if (on)
        for (uint32_t i = cl.globalCount(); i < cl.lights().size(); ++i) {
            const SceneLight* l = cl.sources()[i];
            if (l->castShadows && l->shadowStrength > 0.0f && l->type != LightType::Directional) candidates.push_back({l, i});
        }
    planner.planLocal(view, settings, candidates);
    for (const ShadowedLight& s : planner.lights()) {
        GpuLight& g = cl.lights()[s.gpuLight];
        g.up[3] = static_cast<float>(s.firstView + 1);
        g.right[3] = s.strength;
    }
    stats_.shadowLights = static_cast<uint32_t>(planner.lights().size());
    if (planner.cascades().empty() && planner.views().empty()) {
        planner.resolveCache(false);  // forget tiles: nothing keeps them this frame
        return;
    }

    // casters: opaque items that cast shadows, as bounding spheres (the same mesh fallback as drawing)
    casterCenter_.resize(opaqueCount);
    casterRadius_.resize(opaqueCount);
    for (size_t i = 0; i < opaqueCount; ++i) {
        const DrawItem& item = sorted_[i];
        const MeshHandle h = item.mesh < meshes_.size() && meshes_[item.mesh].indexCount ? item.mesh : 0;
        if (!item.castShadows || !meshes_[h].indexCount) {
            casterRadius_[i] = -1.0f;
            continue;
        }
        const bool posed = skinnedItem(i);  // a skinned item's bounds follow its pose
        const Sphere s = instanceBounds(item.instance, posed ? item.boundsMin : meshes_[h].boundsMin, posed ? item.boundsMax : meshes_[h].boundsMax);
        casterCenter_[i] = s.center;
        casterRadius_[i] = s.radius;
    }

    // Moving casters (skinned poses, entities whose transform changed this frame) big on screen: a cascade kept from
    // an earlier frame (staggered updates) that holds one is drawn again now. (Otherwise the shadow map shows them
    // where they were one or two frames ago: a character running away from the sun was shadowed by its own earlier
    // body, a black shadow on its back. docs/design/shadows-gi.md §3.2.) Far, small ones keep the stagger: their lag
    // is a pixel or two.
    if (!view.orthographic && !planner.cascades().empty()) {
        casterMoving_.assign(opaqueCount, 0);
        for (const uint32_t i : movingItems_)
            if (i < opaqueCount) casterMoving_[i] = 1;
        const float tanHalf = std::tan(view.fovY * 0.5f);
        const Mat4& v = view.view;
        for (size_t c = 0; c < planner.cascades().size(); ++c) {
            if (planner.cascades()[c].render) continue;
            const ShadowCascade& cascade = planner.cascades()[c];
            for (size_t i = 0; i < opaqueCount; ++i) {
                const float radius = casterRadius_[i];
                if (radius < 0.0f || !(casterMoving_[i] || skinnedItem(i))) continue;
                const Vec3 p = casterCenter_[i];
                const float depth = -(v.m[0][2] * p.x + v.m[1][2] * p.y + v.m[2][2] * p.z + v.m[3][2]);
                if (depth < -radius) continue;  // behind the camera
                if (radius < 0.05f * std::max(depth, 0.1f) * tanHalf) continue;  // under 5% of the screen's height
                if (!cascade.frustum.intersects({p, radius}, true)) continue;
                planner.redrawCascade(c);
                break;
            }
        }
    }

    // cascades: always drawn (they follow the camera); casters behind the near plane count (depth clamp)
    for (size_t c = 0; c < planner.cascades().size(); ++c) {
        const ShadowCascade& cascade = planner.cascades()[c];
        if (!cascade.render) {  // kept from an earlier frame (staggered updates)
            ++stats_.shadowCascadesCached;
            continue;
        }
        ShadowDraw d;
        d.layer = static_cast<int>(c);
        d.size = shadowMaps_.cascadeResolution;
        d.first = static_cast<uint32_t>(shadowCasters_.size());
        for (size_t i = 0; i < opaqueCount; ++i)
            if (casterRadius_[i] >= 0.0f && cascade.frustum.intersects({casterCenter_[i], casterRadius_[i]}, true))
                shadowCasters_.push_back(static_cast<uint32_t>(i));
        d.count = static_cast<uint32_t>(shadowCasters_.size()) - d.first;
        shadowDraws_.push_back(d);
        ++stats_.shadowCascades;
    }

    // atlas tiles: hash what each one shows; unchanged tiles are kept from earlier frames
    std::vector<ShadowView>& views = shadowPlanner_->views();
    localCasters_.clear();
    std::vector<std::pair<uint32_t, uint32_t>> ranges(views.size());
    for (size_t v = 0; v < views.size(); ++v) {
        ShadowView& sv = views[v];
        Hasher h;
        h.value(sv.x);
        h.value(sv.y);
        h.value(sv.size);
        h.bytes(&sv.viewProj, sizeof(Mat4));
        h.value(settings.depthBias);
        h.value(shadowMaps_.format);
        bool animated = false;
        const uint32_t first = static_cast<uint32_t>(localCasters_.size());
        for (size_t i = 0; i < opaqueCount; ++i) {
            if (casterRadius_[i] < 0.0f) continue;
            const Sphere s{casterCenter_[i], casterRadius_[i]};
            const Vec3 d = s.center - sv.reach.center;
            const float reach = sv.reach.radius + s.radius;
            if (dot(d, d) > reach * reach || !sv.frustum.intersects(s, true)) continue;
            localCasters_.push_back(static_cast<uint32_t>(i));
            const DrawItem& item = sorted_[i];
            const ShaderHandle shader = materials_[item.material].shader;
            h.value(item.mesh);
            h.value(item.material);
            h.value(shader);
            h.bytes(&item.instance, offsetof(SceneInstance, roll) + sizeof(float));  // all but the editor highlight
            if (shaders_[shader].meta->state.vertexOffset || skinnedItem(i)) animated = true;
        }
        if (animated) h.value(ctx_->frameNumber());  // moving vertices: never trust the cached tile
        sv.hash = h.h;
        ranges[v] = {first, static_cast<uint32_t>(localCasters_.size()) - first};
    }
    planner.resolveCache(settings.cacheLocalShadows);
    for (size_t v = 0; v < views.size(); ++v) {
        const ShadowView& sv = views[v];
        if (!sv.render) {
            ++stats_.shadowViewsCached;
            continue;
        }
        ShadowDraw d;
        d.layer = -1;
        d.view = static_cast<uint32_t>(v);
        d.x = sv.x;
        d.y = sv.y;
        d.size = sv.size;
        d.first = static_cast<uint32_t>(shadowCasters_.size());
        shadowCasters_.insert(shadowCasters_.end(), localCasters_.begin() + ranges[v].first,
                              localCasters_.begin() + ranges[v].first + ranges[v].second);
        d.count = ranges[v].second;
        shadowDraws_.push_back(d);
        ++stats_.shadowViews;
    }
}

void SceneRenderer::recordShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, rhi::Buffer buffer, uint64_t instanceOffset) {
    ME_PROFILE_SCOPE("Render: shadow pass");
    // The render graph moved both maps to DEPTH_STENCIL_ATTACHMENT_OPTIMAL before this pass and
    // makes them readable again after it.

    // The casters of one view, instanced like the camera pass: one draw per (material, mesh) run.
    auto drawCasters = [&](const ShadowDraw& d) {
        if (d.count == 0) return;
        cmd.bindVertexBuffers(1, std::span<const rhi::Buffer>(&buffer, 1), std::span<const uint64_t>(&instanceOffset, 1));
        rhi::Pipeline bound = {};
        MaterialHandle boundMaterial = UINT32_MAX;
        uint32_t k = d.first;
        const uint32_t end = d.first + d.count;
        while (k < end) {
            const DrawItem& head = sorted_[shadowCasters_[k]];
            uint32_t last = k + 1;
            while (!skinnedItem(shadowCasters_[k]) && last < end && sameDraw(shadowCasters_[k], shadowCasters_[last])) ++last;
            const MaterialHandle mat = head.material;
            const GpuMaterial& material = materials_[mat];
            const rhi::Pipeline pipeline = material.textures ? shadowPipelineFor(material.shader, backgroundFor(mat)) : rhi::Pipeline{};
            if (pipeline && (!skipsMissing(mat) || rhi::pipelineReady(pipeline))) {
                if (pipeline != bound) {
                    cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
                    bound = pipeline;
                    boundMaterial = UINT32_MAX;
                }
                if (mat != boundMaterial) {
                    const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(d.frameOffset), static_cast<uint32_t>(materialOffsets_[mat])};
                    rhi::ResourceSet sets[2] = {casterSet, material.textures};
                    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                    boundMaterial = mat;
                }
                const MeshHandle h = head.mesh < meshes_.size() && meshes_[head.mesh].indexCount ? head.mesh : 0;
                const GpuMesh& mesh = meshes_[h];
                const bool part = h == head.mesh && head.indexCount > 0 && uint64_t{head.firstIndex} + head.indexCount <= mesh.indexCount;
                const uint32_t indexCount = part ? head.indexCount : mesh.indexCount, firstIndex = part ? head.firstIndex : 0;
                bindMeshVertices(cmd, shadowCasters_[k], mesh);
                cmd.bindIndexBuffer(mesh.indices.buffer, 0, rhi::IndexType::Uint32);
                if (cmd.capturing()) tagDraw(cmd, h, mat, k, last, shadowCasters_.data());
                cmd.drawIndexed(indexCount, last - k, firstIndex, 0, k);
                ++stats_.shadowDrawCalls;
                stats_.shadowTriangles += uint64_t{indexCount / 3} * (last - k);
            }
            k = last;
        }
    };
    auto viewport = [&](uint32_t x, uint32_t y, uint32_t size) {
        rhi::Viewport vp{static_cast<float>(x), static_cast<float>(y), static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f};
        cmd.setViewport(vp);
        cmd.setScissor({static_cast<int32_t>(x), static_cast<int32_t>(y), size, size});
    };
    bool anyCascade = false, anyTile = false;
    for (const ShadowDraw& d : shadowDraws_) (d.layer >= 0 ? anyCascade : anyTile) = true;

    // --- main light cascades: every layer cleared and redrawn
    if (anyCascade) {
        for (const ShadowDraw& d : shadowDraws_) {
            if (d.layer < 0) continue;
            rhi::RenderingInfo ri;
            ri.width = ri.height = d.size;
            ri.hasDepth = true;
            ri.depth.view = shadowMaps_.cascadeLayers[static_cast<size_t>(d.layer)];
            ri.depth.layout = rhi::Layout::DepthStencilAttachment;
            ri.depth.load = rhi::LoadOp::Clear;
            ri.depth.store = rhi::StoreOp::Store;
            ri.depth.clearDepth = 1.0f;
            ri.depthFormat = shadowMaps_.format;
            cmd.beginLabel("Cascade", static_cast<uint32_t>(d.layer), 0u);
            cmd.beginRendering(ri);
            viewport(0, 0, d.size);
            drawCasters(d);
            if (vfx_) {
                rhi::ScopedLabel label(cmd, "VFX mesh particles");
                vfx_->drawShadows(cmd, casterSet, d.frameOffset);  // mesh particles: main light only
            }
            for (ExtensionSlot& s : extensions_) {  // terrains: main light only
                if (!s.active) continue;
                rhi::ScopedLabel label(cmd, s.id);
                ExtensionShadowDraw sd;
                sd.cmd = &cmd;
                sd.casterSet = casterSet;
                sd.frameOffset = static_cast<uint32_t>(d.frameOffset);
                sd.materialOffset = static_cast<uint32_t>(materialOffsets_.empty() ? 0 : materialOffsets_[0]);
                sd.cascade = d.layer;
                sd.depthFormat = shadowMaps_.format;
                sd.depthClamp = depthClamp_;
                s.extension->drawShadows(sd);
            }
            cmd.endRendering();
            cmd.endLabel();
        }
    }

    // --- local light atlas: only the tiles that changed; the rest keep what earlier frames drew
    if (anyTile) {
        rhi::RenderingInfo ri;
        ri.width = ri.height = shadowMaps_.atlasSize;
        ri.hasDepth = true;
        ri.depth.view = shadowMaps_.atlas.view;
        ri.depth.layout = rhi::Layout::DepthStencilAttachment;
        ri.depth.load = rhi::LoadOp::Load;
        ri.depth.store = rhi::StoreOp::Store;
        ri.depthFormat = shadowMaps_.format;
        cmd.beginLabel("Atlas tiles");
        cmd.beginRendering(ri);
        uint32_t tile = 0;
        for (const ShadowDraw& d : shadowDraws_) {
            if (d.layer >= 0) continue;
            rhi::ScopedLabel label(cmd, "Atlas tile", tile++, 0u);
            viewport(d.x, d.y, d.size);
            rhi::ClearAttachment clear;
            clear.aspect = rhi::aspect::Depth;
            clear.depth = 1.0f;
            const rhi::ClearRect rect{{static_cast<int32_t>(d.x), static_cast<int32_t>(d.y), d.size, d.size}, 0, 1};
            cmd.clearAttachments(std::span<const rhi::ClearAttachment>(&clear, 1), std::span<const rhi::ClearRect>(&rect, 1));
            drawCasters(d);
        }
        cmd.endRendering();
        cmd.endLabel();
    }
}

void SceneRenderer::shutdown() {
    async_.reset();  // the worker stops (after the file it is reading)
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    ctx_->waitIdle();
    destroyFeatures();
    if (vfx_) {  // first: it destroys shaders and materials of its own
        vfx_->shutdown();
        vfx_.reset();
    }
    if (motionPipeline_) {
        device.destroyPipeline(motionPipeline_);
        motionPipeline_ = {};
    }
    if (fog_) {
        fog_->shutdown();
        fog_.reset();
    }
    if (clouds_) {
        clouds_->shutdown();
        clouds_.reset();
    }
    if (ssgi_) {
        ssgi_->shutdown();
        ssgi_.reset();
    }
    if (effects_) {
        effects_->shutdown();
        effects_.reset();
    }
    shutdownExtensions();
    if (sky_) {
        sky_->shutdown();
        sky_.reset();
    }
    if (post_) {
        post_->shutdown();
        post_.reset();
    }
    graph_.shutdown();
    for (Target& t : targets_) {
        destroyImageLater(t.color);
        destroyImageLater(t.depth);
    }
    targets_.assign(1, Target{.used = true});
    current_ = 0;
    for (FrameRing& r : rings_) {
        destroyBufferLater(r.buffer);
        for (rhi::ResourceSetPool pool : r.pools) device.destroySetPool(pool);
        for (rhi::ResourceSetPool pool : r.inputPools) device.destroySetPool(pool);
        destroyBufferLater(r.skinned);
        for (rhi::ResourceSetPool pool : r.skinPools) device.destroySetPool(pool);
    }
    for (GpuMesh& m : meshes_) {
        destroyBufferLater(m.vertices);
        destroyBufferLater(m.indices);
        destroyBufferLater(m.skin);
    }
    if (skinPipeline_) device.destroyPipeline(skinPipeline_);
    if (skinLayout_) device.destroyPipelineLayout(skinLayout_);
    if (skinMeshPool_) device.destroySetPool(skinMeshPool_);
    if (skinPoolRef_) *skinPoolRef_ = {};
    skinPoolRef_.reset();
    if (skinFrameLayout_) device.destroySetLayout(skinFrameLayout_);
    if (skinMeshLayout_) device.destroySetLayout(skinMeshLayout_);
    skinPipeline_ = {};
    skinLayout_ = {};
    skinMeshPool_ = {};
    skinFrameLayout_ = skinMeshLayout_ = {};
    for (GpuTexture& t : textures_) destroyTexture(t);
    for (GpuShader& s : shaders_) {
        if (s.pipeline) device.destroyPipeline(s.pipeline);
        if (s.shadowPipeline) device.destroyPipeline(s.shadowPipeline);
        for (rhi::Pipeline p : s.prepassPipeline)
            if (p) device.destroyPipeline(p);
        for (const PipelineVariant& v : s.variants)
            if (v.pipeline) device.destroyPipeline(v.pipeline);
    }
    destroyShadowMaps();
    destroyImageLater(shadowMaps_.dummyArray);
    destroyImageLater(shadowMaps_.dummy);
    shadowMaps_ = ShadowMaps{};
    meshes_.clear();
    byAsset_.clear();
    textures_.clear();
    texturesByAsset_.clear();
    shaders_.clear();
    shadersByAsset_.clear();
    materials_.clear();
    materialsByAsset_.clear();
    if (gridPipeline_) device.destroyPipeline(gridPipeline_);
    for (auto& row : samplers_)
        for (rhi::Sampler& s : row) {
            if (s) device.destroySampler(s);
            s = {};
        }
    if (descriptorPool_) device.destroySetPool(descriptorPool_);  // frees every set
    if (poolRef_) *poolRef_ = {};  // pending deferred frees: nothing left to free
    poolRef_.reset();
    if (frameSetLayout_) device.destroySetLayout(frameSetLayout_);
    if (textureSetLayout_) device.destroySetLayout(textureSetLayout_);
    if (inputSetLayout_) device.destroySetLayout(inputSetLayout_);
    inputSetLayout_ = {};
    if (layout_) device.destroyPipelineLayout(layout_);
    if (shadowCompareSampler_) device.destroySampler(shadowCompareSampler_);
    if (shadowPointSampler_) device.destroySampler(shadowPointSampler_);
    if (skySampler_) device.destroySampler(skySampler_);
    shadowCompareSampler_ = shadowPointSampler_ = skySampler_ = {};
    if (timestamps_) device.destroyQueryPool(timestamps_);
    timestamps_ = {};
    gridPipeline_ = {};
    descriptorPool_ = {};
    frameSetLayout_ = textureSetLayout_ = {};
    layout_ = {};
    for (FrameRing& r : rings_) r = FrameRing{};
    ctx_ = nullptr;
}

}  // namespace me::render
