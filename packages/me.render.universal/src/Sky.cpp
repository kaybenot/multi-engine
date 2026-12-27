#include "Sky.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/SceneTypes.h"

namespace me::render {
namespace {

constexpr float kLightJump = 2.0f;     // the sun that many times brighter or darker than a frame ago,
constexpr float kSunTurned = 0.9998f;  // or this far from where it was (cosine: 1 degree): a jump, not a day that passes
constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;
constexpr float kPi = 3.14159265358979f;
constexpr uint32_t kTransmittanceW = 256, kTransmittanceH = 64, kMultiSize = 32, kSkyViewW = 192, kSkyViewH = 108;

// Must match SkyParams in shaders/lib/me_sky_params.slang (float4s only).
struct SkyParams {
    float invViewProj[16];
    float camera[4], cameraWorld[4], sunDir[4], sunColor[4], sky0[4];
    float gradTop[4], gradMiddle[4], gradBottom[4];
    float cubemap[4], cubeTint[4], night[4], lut[4];
    float radii[4], rayleigh[4], mie[4], ozone[4], ground[4];
    float ap[4], faces[4];
};
static_assert(sizeof(SkyParams) == 23 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

uint64_t hashBytes(const void* data, size_t n) {
    uint64_t h = 1469598103934665603ull;
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

void fillAtmosphere(const PhysicalSkySettings& a, SkyParams& p) {
    const float r = std::max(a.planetRadius, 1.0f);
    set4(p.radii, r, r + std::max(a.atmosphereHeight, 1.0f), std::max(a.rayleighHeight, 0.01f), std::max(a.mieHeight, 0.01f));
    // per megameter -> per kilometer
    set4(p.rayleigh, a.rayleighScattering[0] * 1e-3f, a.rayleighScattering[1] * 1e-3f, a.rayleighScattering[2] * 1e-3f);
    set4(p.mie, std::max(a.mieScattering, 0.0f) * 1e-3f, std::max(a.mieAbsorption, 0.0f) * 1e-3f, std::clamp(a.mieAnisotropy, 0.0f, 0.999f),
         std::clamp(a.multiScattering, 0.0f, 1.0f));
    set4(p.ozone, a.ozoneAbsorption[0] * 1e-3f, a.ozoneAbsorption[1] * 1e-3f, a.ozoneAbsorption[2] * 1e-3f, 25.0f);
    set4(p.ground, a.groundAlbedo[0], a.groundAlbedo[1], a.groundAlbedo[2], 15.0f);
}

}  // namespace

// ================================================================================== CPU transmittance

void Sky::sunTransmittance(const PhysicalSkySettings& a, float altitudeMeters, Vec3 sunDir, float sunDiskDegrees, float out[3]) {
    const double r = std::max(a.planetRadius, 1.0f), top = r + std::max(a.atmosphereHeight, 1.0f);
    const double h0 = r + std::max(altitudeMeters, 0.5f) * 1e-3;
    const double len = std::sqrt(double{sunDir.x} * sunDir.x + double{sunDir.y} * sunDir.y + double{sunDir.z} * sunDir.z);
    const double dy = len > 0 ? sunDir.y / len : 1.0;
    // the horizon (the ground in the way): the sun's disk sets smoothly
    const double horizon = -std::acos(std::clamp(r / h0, -1.0, 1.0));
    const double elevation = std::asin(std::clamp(dy, -1.0, 1.0));
    const double radius = std::max(sunDiskDegrees, 0.1f) * 0.5 * 3.14159265358979 / 180.0;
    const double visible = std::clamp((elevation - horizon + radius) / (2.0 * radius), 0.0, 1.0);
    if (visible <= 0.0) {
        out[0] = out[1] = out[2] = 0.0f;
        return;
    }
    // march to the top of the atmosphere (a ray grazing the ground: along the horizon)
    const double d = std::max(dy, std::sin(horizon) + 1e-4);
    const double dz = std::sqrt(std::max(1.0 - d * d, 0.0));
    const double b = h0 * d, c = h0 * h0 - top * top;
    const double t = -b + std::sqrt(std::max(b * b - c, 0.0));
    constexpr int kSteps = 64;
    double depth[3] = {0, 0, 0};
    const double dt = t / kSteps;
    for (int i = 0; i < kSteps; ++i) {
        const double s = (i + 0.5) * dt;
        const double y = h0 + d * s, z = dz * s;
        const double h = std::sqrt(y * y + z * z) - r;
        const double rho = std::exp(-h / std::max(a.rayleighHeight, 0.01f));
        const double mie = std::exp(-h / std::max(a.mieHeight, 0.01f));
        const double ozone = std::max(0.0, 1.0 - std::abs(h - 25.0) / 15.0);
        for (int k = 0; k < 3; ++k)
            depth[k] += (a.rayleighScattering[static_cast<size_t>(k)] * 1e-3 * rho + (a.mieScattering + a.mieAbsorption) * 1e-3 * mie +
                         a.ozoneAbsorption[static_cast<size_t>(k)] * 1e-3 * ozone) *
                        dt;
    }
    for (int k = 0; k < 3; ++k) out[k] = static_cast<float>(std::exp(-depth[k]) * visible);
}

// ================================================================================== resources

bool Sky::init(rhi::Device& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    // placeholders bound when there is no sky: a black cube and a black array (transmittance 1)
    auto make = [&](rhi::Texture& image, rhi::TextureView& view, bool cube) {
        rhi::TextureDesc ici;
        ici.name = cube ? "Sky: placeholder cube" : "Sky: placeholder array";
        ici.type = cube ? rhi::TextureType::Cube : rhi::TextureType::Tex2D;
        ici.format = kHdr;
        ici.layers = cube ? 6 : 1;
        ici.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
        image = ctx_->createTexture(ici);
        if (!image) return false;
        rhi::ViewDesc vci;
        vci.type = cube ? rhi::ViewType::Cube : rhi::ViewType::Tex2DArray;
        vci.aspect = rhi::aspect::Color;
        vci.mipCount = 1;
        vci.layerCount = cube ? 6u : 1u;
        return static_cast<bool>(view = ctx_->createView(image, vci));
    };
    auto makeBuffer = [&](PostProcess::Buffer& b) {
        b.size = 9 * 16;
        b.buffer = ctx_->createBuffer({9 * 16, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst, rhi::Memory::GpuOnly, "Sky: placeholder harmonics"});
        return static_cast<bool>(b.buffer);
    };
    if (!make(dummyCube_, dummyCubeView_, true) || !make(dummyArray_, dummyArrayView_, false) || !makeBuffer(dummyHarmonics_)) {
        if (error) *error = "sky placeholders";
        return false;
    }
    ctx_->immediate([&](rhi::CommandList& cmd) {
        for (int i = 0; i < 2; ++i) {
            const rhi::Texture image = i == 0 ? dummyCube_ : dummyArray_;
            const uint32_t layers = i == 0 ? 6u : 1u;
            rhi::TextureBarrier b;
            b.srcStages = rhi::stage::None;
            b.dstStages = rhi::stage::Clear;
            b.dstAccess = rhi::access::TransferWrite;
            b.oldLayout = rhi::Layout::Undefined;
            b.newLayout = rhi::Layout::TransferDst;
            b.texture = image;
            b.aspect = rhi::aspect::Color;
            b.mipCount = 1;
            b.layerCount = layers;
            cmd.barrier(b);
            const float value[4] = {0, 0, 0, 1};  // aerial perspective: transmittance 1
            cmd.clearColor(image, rhi::Layout::TransferDst, value, 0, 1, 0, layers);
            b.srcStages = rhi::stage::Clear;
            b.srcAccess = rhi::access::TransferWrite;
            b.dstStages = rhi::stage::AllCommands;
            b.dstAccess = rhi::access::ShaderSampledRead;
            b.oldLayout = rhi::Layout::TransferDst;
            b.newLayout = rhi::Layout::ShaderReadOnly;
            cmd.barrier(b);
        }
        cmd.fillBuffer(dummyHarmonics_.buffer, 0, UINT64_MAX, 0);
    });
    // the passes need post-processing's descriptor layout and the shaders
    if (!post_) {
        if (error) *error = "no post-processing";
        return false;
    }
    if (!post_->computePipeline("sky.csTransmittance") || !post_->computePipeline("skycube.csSkyFaces")) {
        if (error) *error = "sky shaders (sky.*.spv, skycube.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

void Sky::destroyTarget(TargetState& t) {
    post_->destroyImage(t.transmittance);
    post_->destroyImage(t.multiScattering);
    post_->destroyBuffer(t.harmonics);
    ctx_->destroyView(t.cubeView);
    ctx_->destroyView(t.cubeSourceView);
    for (rhi::TextureView v : t.cubeMipViews) ctx_->destroyView(v);
    ctx_->destroyView(t.aerialStorage);
    ctx_->destroyTexture(t.cube);
    post_->destroyImage(t.aerial);
    t = TargetState{};
}

void Sky::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end() || !post_) return;
    destroyTarget(it->second);
    targets_.erase(it);
}

void Sky::shutdown() {
    if (!ctx_) return;
    if (post_)
        for (auto& [id, t] : targets_) destroyTarget(t);
    targets_.clear();
    rhi::Device& device = *ctx_;
    for (auto& [k, p] : pipelines_)
        if (p) device.destroyPipeline(p);
    pipelines_.clear();
    if (dummyCubeView_) device.destroyView(dummyCubeView_);
    if (dummyArrayView_) device.destroyView(dummyArrayView_);
    device.destroyTexture(dummyCube_);
    device.destroyTexture(dummyArray_);
    dummyCube_ = dummyArray_ = {};
    dummyCubeView_ = dummyArrayView_ = {};
    device.destroyBuffer(dummyHarmonics_.buffer);
    dummyHarmonics_ = {};
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

bool Sky::createCube(TargetState& t) {
    rhi::TextureDesc ici;
    ici.type = rhi::TextureType::Cube;
    ici.format = kHdr;
    ici.width = kCubeSize;
    ici.height = kCubeSize;
    ici.mips = kCubeMips;
    ici.layers = 6;
    ici.usage = rhi::texture_usage::Sampled | rhi::texture_usage::Storage;
    ici.name = "Sky Cubemap";
    ici.visualize = rhi::VisualizeHint::HdrColor;
    t.cube = ctx_->createTexture(ici);
    if (!t.cube) return false;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Cube;
    vci.aspect = rhi::aspect::Color;
    vci.mipCount = kCubeMips;
    vci.layerCount = 6;
    if (!(t.cubeView = ctx_->createView(t.cube, vci))) return false;
    vci.mipCount = 1;
    if (!(t.cubeSourceView = ctx_->createView(t.cube, vci))) return false;
    for (uint32_t m = 0; m < kCubeMips; ++m) {
        vci.type = rhi::ViewType::Tex2DArray;
        vci.baseMip = m;
        vci.mipCount = 1;
        if (!(t.cubeMipViews[m] = ctx_->createView(t.cube, vci))) return false;
    }
    // aerial perspective: kAerialSize slices of kAerialSize^2 cells
    ici.type = rhi::TextureType::Tex2D;
    ici.width = ici.height = kAerialSize;
    ici.mips = 1;
    ici.layers = kAerialSize;
    ici.name = "Aerial Perspective";
    t.aerial.image = ctx_->createTexture(ici);
    if (!t.aerial.image) return false;
    rhi::ViewDesc avd;
    avd.type = rhi::ViewType::Tex2DArray;
    avd.aspect = rhi::aspect::Color;
    avd.mipCount = 1;
    avd.layerCount = kAerialSize;
    if (!(t.aerial.view = ctx_->createView(t.aerial.image, avd))) return false;
    return post_->createBuffer(t.harmonics, "Sky: harmonics", 9 * 16, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc, false);
}

Sky::Bindings Sky::bindings(uint32_t target) const {
    Bindings b;
    b.cube = dummyCubeView_;
    b.aerial = dummyArrayView_;
    b.harmonics = dummyHarmonics_.buffer;
    auto it = targets_.find(target);
    if (it == targets_.end() || !it->second.active) return b;
    const TargetState& t = it->second;
    if (t.cubeValid && t.harmonicsWritten) {
        b.cube = t.cubeView;
        b.harmonics = t.harmonics.buffer;
        b.skyLighting = true;
    }
    if (t.aerialActive && t.aerialWritten) {
        b.aerial = t.aerial.view;
        b.aerialPerspective = true;
    }
    return b;
}

// ================================================================================== the frame

bool Sky::record(const Inputs& in) {
    frameCube_ = {};
    frameAerial_ = {};
    frameHarmonics_ = {};
    frameActive_ = frameAerialActive_ = false;
    frameTarget_ = in.target;
    framePanorama_ = in.panorama;
    if (!ready_ || !in.graph || !in.env) return false;
    const EnvironmentSettings& env = *in.env;
    const auto type = static_cast<SkyType>(env.sky.type);
    TargetState& t = targets_[in.target];
    t.active = false;
    t.aerialActive = false;
    if (type == SkyType::None) return false;
    ME_PROFILE_SCOPE("Render: sky");
    if (!t.cube && !createCube(t)) {
        logError("sky: cannot create its cubemap");
        destroyTarget(t);
        return false;
    }
    RenderGraph& g = *in.graph;
    RGGroup group(g, "Sky");  // LUTs, cubemap, harmonics, aerial perspective (the Frame Debugger, the GPU track)
    PostProcess& post = *post_;
    post.beginFrame(in.frameIndex);
    const bool physical = type == SkyType::Physical;
    const PhysicalSkySettings& atm = env.physicalSky;

    // ---- parameters shared by every pass
    SkyParams p{};
    std::memcpy(p.invViewProj, &in.invViewProj.m[0][0], sizeof(p.invViewProj));
    const float r = std::max(atm.planetRadius, 1.0f);
    const float altitude = std::max(in.cameraPosition.y, 0.5f) * 1e-3f;
    set4(p.camera, 0.0f, r + altitude, 0.0f, altitude);
    set4(p.cameraWorld, in.cameraPosition.x, in.cameraPosition.y, in.cameraPosition.z);
    const Vec3 sun = normalize(in.sunDirection);
    set4(p.sunDir, sun.x, sun.y, sun.z, in.sunIlluminance);
    set4(p.sunColor, in.sunColor[0], in.sunColor[1], in.sunColor[2], std::cos(std::max(atm.sunDiskSize, 0.01f) * 0.5f * kPi / 180.0f));
    const float skyMultiplier = std::exp2(env.sky.exposure);
    set4(p.sky0, static_cast<float>(type), skyMultiplier * in.preExposure, skyMultiplier * kCubeScale, std::max(atm.sunDiskIntensity, 0.0f));
    const auto& gs = env.gradientSky;
    set4(p.gradTop, gs.top[0], gs.top[1], gs.top[2], std::max(gs.diffusion, 0.01f));
    set4(p.gradMiddle, gs.middle[0], gs.middle[1], gs.middle[2], std::max(gs.intensity, 0.0f));
    set4(p.gradBottom, gs.bottom[0], gs.bottom[1], gs.bottom[2]);
    const auto& cs = env.cubemapSky;
    set4(p.cubemap, cs.rotation / 360.0f, std::max(cs.intensity, 0.0f), in.panorama ? 1.0f : 0.0f, static_cast<float>(std::max(in.panoramaWidth, 1u)));
    set4(p.cubeTint, cs.tint[0], cs.tint[1], cs.tint[2]);
    const float night = physical ? std::max(atm.nightSkyIntensity, 0.0f) : 0.0f;
    set4(p.night, atm.nightSky[0] * night, atm.nightSky[1] * night, atm.nightSky[2] * night);
    fillAtmosphere(atm, p);
    set4(p.ap, static_cast<float>(kAerialSize), kAerialDistance, std::max(atm.aerialPerspective, 0.0f));
    auto upload = [&](const SkyParams& params, rhi::Buffer& buffer, uint64_t& offset) {
        return post.uploadParams(in.frameIndex, &params, sizeof(params), buffer, offset);
    };
    rhi::Buffer baseBuffer = {};
    uint64_t baseOffset = 0;
    if (!upload(p, baseBuffer, baseOffset)) return false;
    frameUniform_ = baseBuffer;
    frameUniformOffset_ = baseOffset;
    const uint32_t frameIndex = in.frameIndex;
    PostProcess* kit = &post;
    // a compute pass: pipeline, the set's bindings (uniform filled in), dispatch size
    auto dispatch = [frameIndex, kit](RGContext& c, rhi::Pipeline pipeline, PostProcess::SetBindings sb, rhi::Buffer buffer, uint64_t offset, uint32_t x,
                                      uint32_t y, uint32_t z, const float* push = nullptr) {
        rhi::ResourceSet set = kit->allocateSet(frameIndex);
        if (!set || !pipeline) return;
        sb.uniform = buffer;
        sb.uniformOffset = offset;
        sb.uniformSize = sizeof(SkyParams);
        kit->writeSet(set, sb);
        c.cmd.bindPipeline( rhi::BindPoint::Compute, pipeline);
        c.cmd.bindSets(rhi::BindPoint::Compute, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
        if (push) c.cmd.pushConstants(kit->layout_, rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex, 0, 32, push);
        c.cmd.dispatch(x, y, z);
    };

    // ---- physical: transmittance + multiple scattering (when the atmosphere changed), the sky view
    RGTexture transmittance, multi, skyView;
    if (physical) {
        const uint64_t hash = hashBytes(p.radii, sizeof(float) * 20);
        const bool bake = !t.lutsValid || t.atmosphereHash != hash;
        if (!t.transmittance.image) {
            if (!post.createImage(t.transmittance, "Sky: transmittance", kHdr, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, kTransmittanceW, kTransmittanceH) ||
                !post.createImage(t.multiScattering, "Sky: multiple scattering", kHdr, rhi::texture_usage::Storage | rhi::texture_usage::Sampled, kMultiSize, kMultiSize))
                return false;
        }
        RGImportedTexture state;
        state.layout = t.lutsValid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
        state.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        state.finalLayout = rhi::Layout::ShaderReadOnly;
        state.finalStages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
        state.image = t.transmittance.image;
        state.view = t.transmittance.view;
        transmittance = g.importTexture("Sky Transmittance", {kTransmittanceW, kTransmittanceH, kHdr}, state);
        state.image = t.multiScattering.image;
        state.view = t.multiScattering.view;
        multi = g.importTexture("Sky Multiple Scattering", {kMultiSize, kMultiSize, kHdr}, state);
        g.setTexture("SkyTransmittance", transmittance);
        if (bake) {
            SkyParams tp = p;
            set4(tp.lut, static_cast<float>(kTransmittanceW), static_cast<float>(kTransmittanceH), 1.0f / kTransmittanceW, 1.0f / kTransmittanceH);
            rhi::Buffer tb;
            uint64_t to;
            if (!upload(tp, tb, to)) return false;
            const rhi::Pipeline tpipe = post.computePipeline("sky.csTransmittance");
            g.addPass("Sky Transmittance", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(transmittance, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    PostProcess::SetBindings sb;
                    sb.storage = c.view(transmittance);
                    dispatch(c, tpipe, sb, tb, to, (kTransmittanceW + 7) / 8, (kTransmittanceH + 7) / 8, 1);
                };
            });
            set4(tp.lut, static_cast<float>(kMultiSize), static_cast<float>(kMultiSize), 1.0f / kMultiSize, 1.0f / kMultiSize);
            rhi::Buffer mb;
            uint64_t mo;
            if (!upload(tp, mb, mo)) return false;
            const rhi::Pipeline mpipe = post.computePipeline("sky.csMultiScattering");
            g.addPass("Sky Multiple Scattering", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(transmittance);
                b.write(multi, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    PostProcess::SetBindings sb;
                    sb.textures[0] = c.view(transmittance);
                    sb.storage = c.view(multi);
                    dispatch(c, mpipe, sb, mb, mo, (kMultiSize + 7) / 8, (kMultiSize + 7) / 8, 1);
                };
            });
            t.atmosphereHash = hash;
            t.lutsValid = true;
        }
        skyView = g.createTexture("Sky View", {kSkyViewW, kSkyViewH, kHdr});
        SkyParams vp = p;
        set4(vp.lut, static_cast<float>(kSkyViewW), static_cast<float>(kSkyViewH), 1.0f / kSkyViewW, 1.0f / kSkyViewH);
        rhi::Buffer vb;
        uint64_t vo;
        if (!upload(vp, vb, vo)) return false;
        const rhi::Pipeline vpipe = post.computePipeline("sky.csSkyView");
        g.addPass("Sky View", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(transmittance);
            b.read(multi);
            b.write(skyView, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                PostProcess::SetBindings sb;
                sb.textures[0] = c.view(transmittance);
                sb.textures[1] = c.view(multi);
                sb.storage = c.view(skyView);
                dispatch(c, vpipe, sb, vb, vo, (kSkyViewW + 7) / 8, (kSkyViewH + 7) / 8, 1);
            };
        });
        g.setTexture("SkyView", skyView);
    }

    // ---- the cubemap: a few faces per frame (all when it is new), prefiltered, then the harmonics
    RGImportedTexture cubeState;
    cubeState.image = t.cube;
    cubeState.view = t.cubeView;
    cubeState.layout = t.cubeValid ? rhi::Layout::ShaderReadOnly : rhi::Layout::Undefined;
    cubeState.stages = rhi::stage::ComputeShader | rhi::stage::FragmentShader;
    cubeState.finalLayout = rhi::Layout::ShaderReadOnly;
    cubeState.finalStages = rhi::stage::FragmentShader | rhi::stage::ComputeShader;
    const RGTexture cube = g.importTexture("Sky Cubemap", {kCubeSize, kCubeSize, kHdr, 6, kCubeMips}, cubeState);
    const uint32_t frames = in.quality ? std::max<uint32_t>(in.quality->skyUpdateFrames, 1) : 4;
    uint32_t firstFace = t.nextFace, faceCount = std::max<uint32_t>(1, (6 + frames - 1) / frames);
    // Another light from one frame to the next (noon turned into night by a menu): all faces now. The old sky in some of them would be
    // the light in the shade for some frames, a thousand times too bright, and what gathers light over many frames would keep it.
    const float lux = in.sunIlluminance * (in.sunColor[0] + in.sunColor[1] + in.sunColor[2]) * skyMultiplier;
    const bool otherLight = t.skyType != type || dot(sun, t.sun) < kSunTurned || std::max(lux, t.sunLux) > kLightJump * std::max(std::min(lux, t.sunLux), 1e-3f);
    t.skyType = type;
    t.sun = sun;
    t.sunLux = lux;
    if (!t.cubeValid || otherLight) firstFace = 0, faceCount = 6;
    faceCount = std::min(faceCount, 6 - firstFace);
    t.nextFace = (firstFace + faceCount) % 6;
    SkyParams fp = p;
    set4(fp.faces, static_cast<float>(firstFace), static_cast<float>(faceCount), static_cast<float>(kCubeSize), 0.0f);  // no sun disk (sub-texel, beyond half floats)
    rhi::Buffer fb;
    uint64_t fo;
    if (!upload(fp, fb, fo)) return false;
    const rhi::Pipeline facesPipe = post.computePipeline("skycube.csSkyFaces");
    const rhi::Pipeline prefilterPipe = post.computePipeline("skycube.csSkyPrefilter");
    const rhi::Pipeline harmonicsPipe = post.computePipeline("skycube.csSkyHarmonics");
    rhi::TextureView mipViews[kCubeMips];
    std::memcpy(mipViews, t.cubeMipViews, sizeof(mipViews));
    const rhi::TextureView cubeView = t.cubeView;
    const rhi::TextureView cubeSource = t.cubeSourceView;  // mip 0 (WebGPU: no sampled view over the mips written)
    const rhi::TextureView panorama = in.panorama;
    g.addPass("Sky Cubemap", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (transmittance) b.read(transmittance);
        if (skyView) b.read(skyView);
        b.readWrite(cube, RGUsage::StorageReadWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = transmittance ? c.view(transmittance) : rhi::TextureView{};
            sb.textures[1] = skyView ? c.view(skyView) : rhi::TextureView{};
            sb.textures[2] = panorama;
            sb.storage = mipViews[0];
            dispatch(c, facesPipe, sb, fb, fo, (kCubeSize + 7) / 8, (kCubeSize + 7) / 8, faceCount);
            // prefilter: mip m from the cube (mip 0 rendered above) at roughness m / (reflection mips - 1)
            rhi::MemoryBarrier mb;
            mb.srcStages = rhi::stage::ComputeShader;
            mb.srcAccess = rhi::access::ShaderStorageWrite;
            mb.dstStages = rhi::stage::ComputeShader;
            mb.dstAccess = rhi::access::ShaderSampledRead | rhi::access::ShaderStorageRead;
                        c.cmd.barrier({}, {}, std::span<const rhi::MemoryBarrier>(&mb, 1));
            for (uint32_t m = 1; m < kReflectionMips + 2 && m < kCubeMips; ++m) {
                const uint32_t size = kCubeSize >> m;
                const float roughness = std::min(1.0f, static_cast<float>(m) / static_cast<float>(kReflectionMips - 1));
                const float push[8] = {roughness, static_cast<float>(size), 1.0f, 0, 0, 0, 0, 0};
                PostProcess::SetBindings ps;
                ps.textures[2] = panorama;
                ps.textures[3] = cubeSource;
                ps.layouts[3] = rhi::Layout::General;
                ps.storage = mipViews[m];
                dispatch(c, prefilterPipe, ps, fb, fo, (size + 7) / 8, (size + 7) / 8, faceCount, push);
            }
        };
    });
    // (the prefilter samples mip 0 only: the source mip count in push.a.z is 1, so the passes of
    // one frame never read a mip they write)
    RGImportedBuffer shState;
    shState.buffer = t.harmonics.buffer;
    shState.size = 9 * 16;
    shState.stages = rhi::stage::AllCommands;
    shState.access = rhi::access::MemoryWrite;
    const RGBuffer harmonics = g.importBuffer("Sky Harmonics", shState);
    g.addPass("Sky Harmonics", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(cube, RGUsage::Sampled);
        b.write(harmonics, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            const float push[8] = {static_cast<float>(kCubeSize / 2), 0, 0, 0, 0, 0, 0, 0};
            PostProcess::SetBindings sb;
            sb.textures[3] = cubeView;
            sb.histogram = c.buffer(harmonics);
            dispatch(c, harmonicsPipe, sb, fb, fo, 1, 1, 1, push);
        };
    });
    t.cubeValid = true;
    t.harmonicsWritten = true;
    t.active = true;
    frameCube_ = cube;
    frameHarmonics_ = harmonics;
    frameActive_ = true;

    // ---- aerial perspective (physical sky)
    if (physical && atm.aerialPerspective > 0.0f) {
        RGImportedTexture apState;
        apState.image = t.aerial.image;
        apState.view = t.aerial.view;
        apState.layout = rhi::Layout::Undefined;  // rewritten every frame
        apState.finalLayout = rhi::Layout::ShaderReadOnly;
        apState.finalStages = rhi::stage::FragmentShader;
        const RGTexture aerial = g.importTexture("Aerial Perspective", {kAerialSize, kAerialSize, kHdr, kAerialSize}, apState);
        SkyParams ap = p;
        set4(ap.lut, static_cast<float>(kAerialSize), static_cast<float>(kAerialSize), 1.0f / kAerialSize, 1.0f / kAerialSize);
        rhi::Buffer ab;
        uint64_t ao;
        if (!upload(ap, ab, ao)) return false;
        const rhi::Pipeline apPipe = post.computePipeline("skycube.csAerialPerspective");
        g.addPass("Aerial Perspective", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
            b.read(transmittance);
            b.read(multi);
            b.write(aerial, RGUsage::StorageWrite);
            return [=](RGContext& c) {
                PostProcess::SetBindings sb;
                sb.textures[0] = c.view(transmittance);
                sb.textures[1] = c.view(multi);
                sb.storage = c.view(aerial);
                dispatch(c, apPipe, sb, ab, ao, (kAerialSize + 7) / 8, (kAerialSize + 7) / 8, 1);
            };
        });
        t.aerialActive = true;
        t.aerialWritten = true;
        frameAerial_ = aerial;
        frameAerialActive_ = true;
        g.setTexture("AerialPerspective", aerial);
    }
    g.setTexture("SkyCubemap", cube);
    return true;
}

// ================================================================================== background and aerial perspective

rhi::Pipeline Sky::backgroundPipeline(rhi::Format color, rhi::Format depth) {
    const uint64_t key = (uint64_t{1} << 48) | (uint64_t{static_cast<uint32_t>(color)} << 16) | static_cast<uint32_t>(depth);
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("sky.vsSky"), ps = post_->module("sky.psSky");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsSky";
        pci.fragment = ps;
        pci.fragmentEntry = "psSky";
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;
        pci.samples = 1;
        pci.depthTest = true;
        pci.depthWrite = false;
        pci.depthCompare = rhi::CompareOp::GreaterOrEqual;  // (reversed depth) only where the depth is still the far plane
        rhi::BlendState blend;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&color, 1);
        pci.depthFormat = depth;
        pci.layout = post_->layout_;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

rhi::Pipeline Sky::compositePipeline(rhi::Format color) {
    const uint64_t key = (uint64_t{2} << 48) | static_cast<uint32_t>(color);
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("sky.vsSky"), ps = post_->module("sky.psAerialPerspective");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsSky";
        pci.fragment = ps;
        pci.fragmentEntry = "psAerialPerspective";
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;
        pci.samples = 1;
        // color = in-scattering + color x transmittance
        rhi::BlendState blend;
        blend.enable = true;
        blend.srcColor = rhi::BlendFactor::One;
        blend.dstColor = rhi::BlendFactor::SrcAlpha;
        blend.colorOp = rhi::BlendOp::Add;
        blend.srcAlpha = rhi::BlendFactor::Zero;
        blend.dstAlpha = rhi::BlendFactor::One;
        blend.alphaOp = rhi::BlendOp::Add;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&color, 1);
        pci.layout = post_->layout_;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

void Sky::recordBackground(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!frameActive_ || !color || !depth) return;
    const rhi::Pipeline pipeline = backgroundPipeline(g.desc(color).format, g.desc(depth).format);
    if (!pipeline) return;
    const RGTexture transmittance = g.texture("SkyTransmittance"), skyView = g.texture("SkyView");
    const rhi::Buffer uniform = frameUniform_;
    const uint64_t offset = frameUniformOffset_;
    PostProcess* kit = post_;
    const rhi::TextureView panorama = framePanorama_;
    g.addPass("Sky", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (transmittance) b.read(transmittance);
        if (skyView) b.read(skyView);
        b.setColor(0, color, RGLoad::Load);
        b.setDepth(depth, RGLoad::Load, kFarDepth, false);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = offset;
            sb.uniformSize = sizeof(SkyParams);
            sb.textures[0] = transmittance ? c.view(transmittance) : rhi::TextureView{};
            sb.textures[1] = skyView ? c.view(skyView) : rhi::TextureView{};
            sb.textures[2] = panorama;
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

void Sky::recordAerialPerspective(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!frameAerialActive_ || !frameAerial_ || !color || !depth) return;
    const rhi::Pipeline pipeline = compositePipeline(g.desc(color).format);
    if (!pipeline) return;
    const RGTexture aerial = frameAerial_;
    const rhi::Buffer uniform = frameUniform_;
    const uint64_t offset = frameUniformOffset_;
    PostProcess* kit = post_;
    g.addPass("Aerial Perspective (apply)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(aerial);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=](RGContext& c) {
            rhi::ResourceSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = offset;
            sb.uniformSize = sizeof(SkyParams);
            sb.textures[0] = c.view(depth);
            sb.textures[3] = c.view(aerial);
            kit->writeSet(set, sb);
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, kit->layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
