#include "Sky.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr VkFormat kHdr = VK_FORMAT_R16G16B16A16_SFLOAT;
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

bool Sky::init(VulkanContext& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    bindVulkan(context);
    // placeholders bound when there is no sky: a black cube and a black array (transmittance 1)
    auto make = [&](VkImage& image, VmaAllocation& alloc, VkImageView& view, bool cube) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = kHdr;
        ici.extent = {1, 1, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = cube ? 6 : 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &image, &alloc, nullptr) != VK_SUCCESS) return false;
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = image;
        vci.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vci.format = kHdr;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6u : 1u};
        return vkCreateImageView(ctx_->device(), &vci, nullptr, &view) == VK_SUCCESS;
    };
    auto makeBuffer = [&](PostProcess::Buffer& b) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = 9 * 16;
        bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo aci{};
        aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        b.size = 9 * 16;
        return vmaCreateBuffer(ctx_->allocator(), &bci, &aci, &b.buffer, &b.allocation, nullptr) == VK_SUCCESS;
    };
    if (!make(dummyCube_, dummyCubeAllocation_, dummyCubeView_, true) || !make(dummyArray_, dummyArrayAllocation_, dummyArrayView_, false) ||
        !makeBuffer(dummyHarmonics_)) {
        if (error) *error = "sky placeholders";
        return false;
    }
    ctx_->immediate([&](VkCommandBuffer cmd) {
        for (int i = 0; i < 2; ++i) {
            const VkImage image = i == 0 ? dummyCube_ : dummyArray_;
            const uint32_t layers = i == 0 ? 6u : 1u;
            VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
            b.dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
            b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.image = image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.imageMemoryBarrierCount = 1;
            dep.pImageMemoryBarriers = &b;
            vkCmdPipelineBarrier2(cmd, &dep);
            VkClearColorValue value{};
            value.float32[3] = 1.0f;  // aerial perspective: transmittance 1
            vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &value, 1, &b.subresourceRange);
            b.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
            b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier2(cmd, &dep);
        }
        vkCmdFillBuffer(cmd, dummyHarmonics_.buffer, 0, VK_WHOLE_SIZE, 0);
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
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    std::vector<VkImageView> views;
    if (t.cubeView) views.push_back(t.cubeView);
    for (VkImageView v : t.cubeMipViews)
        if (v) views.push_back(v);
    if (t.aerialStorage) views.push_back(t.aerialStorage);
    const VkImage cube = t.cube;
    const VmaAllocation cubeAlloc = t.cubeAllocation;
    ctx_->defer([device, allocator, views, cube, cubeAlloc] {
        for (VkImageView v : views) vkDestroyImageView(device, v, nullptr);
        if (cube) vmaDestroyImage(allocator, cube, cubeAlloc);
    });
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
    VkDevice device = ctx_->device();
    for (auto& [k, p] : pipelines_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    pipelines_.clear();
    if (dummyCubeView_) vkDestroyImageView(device, dummyCubeView_, nullptr);
    if (dummyArrayView_) vkDestroyImageView(device, dummyArrayView_, nullptr);
    if (dummyCube_) vmaDestroyImage(ctx_->allocator(), dummyCube_, dummyCubeAllocation_);
    if (dummyArray_) vmaDestroyImage(ctx_->allocator(), dummyArray_, dummyArrayAllocation_);
    dummyCube_ = dummyArray_ = VK_NULL_HANDLE;
    dummyCubeView_ = dummyArrayView_ = VK_NULL_HANDLE;
    if (dummyHarmonics_.buffer) vmaDestroyBuffer(ctx_->allocator(), dummyHarmonics_.buffer, dummyHarmonics_.allocation);
    dummyHarmonics_ = {};
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

bool Sky::createCube(TargetState& t) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kHdr;
    ici.extent = {kCubeSize, kCubeSize, 1};
    ici.mipLevels = kCubeMips;
    ici.arrayLayers = 6;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &t.cube, &t.cubeAllocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = t.cube;
    vci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
    vci.format = kHdr;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kCubeMips, 0, 6};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &t.cubeView) != VK_SUCCESS) return false;
    for (uint32_t m = 0; m < kCubeMips; ++m) {
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, m, 1, 0, 6};
        if (vkCreateImageView(ctx_->device(), &vci, nullptr, &t.cubeMipViews[m]) != VK_SUCCESS) return false;
    }
    // aerial perspective: kAerialSize slices of kAerialSize^2 cells
    ici.flags = 0;
    ici.extent = {kAerialSize, kAerialSize, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = kAerialSize;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &t.aerial.image, &t.aerial.allocation, nullptr) != VK_SUCCESS) return false;
    vci.image = t.aerial.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, kAerialSize};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &t.aerial.view) != VK_SUCCESS) return false;
    return post_->createBuffer(t.harmonics, 9 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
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
    set4(p.cubemap, cs.rotation / 360.0f, std::max(cs.intensity, 0.0f), in.panorama ? 1.0f : 0.0f);
    set4(p.cubeTint, cs.tint[0], cs.tint[1], cs.tint[2]);
    const float night = physical ? std::max(atm.nightSkyIntensity, 0.0f) : 0.0f;
    set4(p.night, atm.nightSky[0] * night, atm.nightSky[1] * night, atm.nightSky[2] * night);
    fillAtmosphere(atm, p);
    set4(p.ap, static_cast<float>(kAerialSize), kAerialDistance, std::max(atm.aerialPerspective, 0.0f));
    auto upload = [&](const SkyParams& params, VkBuffer& buffer, VkDeviceSize& offset) {
        return post.uploadParams(in.frameIndex, &params, sizeof(params), buffer, offset);
    };
    VkBuffer baseBuffer = VK_NULL_HANDLE;
    VkDeviceSize baseOffset = 0;
    if (!upload(p, baseBuffer, baseOffset)) return false;
    frameUniform_ = baseBuffer;
    frameUniformOffset_ = baseOffset;
    const uint32_t frameIndex = in.frameIndex;
    PostProcess* kit = &post;
    // a compute pass: pipeline, the set's bindings (uniform filled in), dispatch size
    auto dispatch = [frameIndex, kit](RGContext& c, VkPipeline pipeline, PostProcess::SetBindings sb, VkBuffer buffer, VkDeviceSize offset, uint32_t x,
                                      uint32_t y, uint32_t z, const float* push = nullptr) {
        VkDescriptorSet set = kit->allocateSet(frameIndex);
        if (!set || !pipeline) return;
        sb.uniform = buffer;
        sb.uniformOffset = offset;
        sb.uniformSize = sizeof(SkyParams);
        kit->writeSet(set, sb);
        vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, kit->layout_, 0, 1, &set, 0, nullptr);
        if (push) vkCmdPushConstants(c.cmd, kit->layout_, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_VERTEX_BIT, 0, 32, push);
        vkCmdDispatch(c.cmd, x, y, z);
    };

    // ---- physical: transmittance + multiple scattering (when the atmosphere changed), the sky view
    RGTexture transmittance, multi, skyView;
    if (physical) {
        const uint64_t hash = hashBytes(p.radii, sizeof(float) * 20);
        const bool bake = !t.lutsValid || t.atmosphereHash != hash;
        if (!t.transmittance.image) {
            if (!post.createImage(t.transmittance, kHdr, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, kTransmittanceW, kTransmittanceH) ||
                !post.createImage(t.multiScattering, kHdr, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, kMultiSize, kMultiSize))
                return false;
        }
        RGImportedTexture state;
        state.layout = t.lutsValid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        state.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        state.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        state.finalStages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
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
            VkBuffer tb;
            VkDeviceSize to;
            if (!upload(tp, tb, to)) return false;
            const VkPipeline tpipe = post.computePipeline("sky.csTransmittance");
            g.addPass("Sky Transmittance", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(transmittance, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    PostProcess::SetBindings sb;
                    sb.storage = c.view(transmittance);
                    dispatch(c, tpipe, sb, tb, to, (kTransmittanceW + 7) / 8, (kTransmittanceH + 7) / 8, 1);
                };
            });
            set4(tp.lut, static_cast<float>(kMultiSize), static_cast<float>(kMultiSize), 1.0f / kMultiSize, 1.0f / kMultiSize);
            VkBuffer mb;
            VkDeviceSize mo;
            if (!upload(tp, mb, mo)) return false;
            const VkPipeline mpipe = post.computePipeline("sky.csMultiScattering");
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
        VkBuffer vb;
        VkDeviceSize vo;
        if (!upload(vp, vb, vo)) return false;
        const VkPipeline vpipe = post.computePipeline("sky.csSkyView");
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
    cubeState.layout = t.cubeValid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    cubeState.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    cubeState.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    cubeState.finalStages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    const RGTexture cube = g.importTexture("Sky Cubemap", {kCubeSize, kCubeSize, kHdr, 6, kCubeMips}, cubeState);
    const uint32_t frames = in.quality ? std::clamp<uint32_t>(in.quality->skyUpdateFrames, 1, 16) : 4;
    uint32_t firstFace = t.nextFace, faceCount = std::max<uint32_t>(1, (6 + frames - 1) / frames);
    if (!t.cubeValid) firstFace = 0, faceCount = 6;
    faceCount = std::min(faceCount, 6 - firstFace);
    t.nextFace = (firstFace + faceCount) % 6;
    SkyParams fp = p;
    set4(fp.faces, static_cast<float>(firstFace), static_cast<float>(faceCount), static_cast<float>(kCubeSize), 0.0f);  // no sun disk (sub-texel, beyond half floats)
    VkBuffer fb;
    VkDeviceSize fo;
    if (!upload(fp, fb, fo)) return false;
    const VkPipeline facesPipe = post.computePipeline("skycube.csSkyFaces");
    const VkPipeline prefilterPipe = post.computePipeline("skycube.csSkyPrefilter");
    const VkPipeline harmonicsPipe = post.computePipeline("skycube.csSkyHarmonics");
    VkImageView mipViews[kCubeMips];
    std::memcpy(mipViews, t.cubeMipViews, sizeof(mipViews));
    const VkImageView cubeView = t.cubeView;
    const VkImageView panorama = in.panorama;
    g.addPass("Sky Cubemap", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        if (transmittance) b.read(transmittance);
        if (skyView) b.read(skyView);
        b.readWrite(cube, RGUsage::StorageReadWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = transmittance ? c.view(transmittance) : VK_NULL_HANDLE;
            sb.textures[1] = skyView ? c.view(skyView) : VK_NULL_HANDLE;
            sb.textures[2] = panorama;
            sb.storage = mipViews[0];
            dispatch(c, facesPipe, sb, fb, fo, (kCubeSize + 7) / 8, (kCubeSize + 7) / 8, faceCount);
            // prefilter: mip m from the cube (mip 0 rendered above) at roughness m / (reflection mips - 1)
            VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            mb.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mb.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            mb.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            mb.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &mb;
            vkCmdPipelineBarrier2(c.cmd, &dep);
            for (uint32_t m = 1; m < kReflectionMips + 2 && m < kCubeMips; ++m) {
                const uint32_t size = kCubeSize >> m;
                const float roughness = std::min(1.0f, static_cast<float>(m) / static_cast<float>(kReflectionMips - 1));
                const float push[8] = {roughness, static_cast<float>(size), 1.0f, 0, 0, 0, 0, 0};
                PostProcess::SetBindings ps;
                ps.textures[3] = cubeView;
                ps.layouts[3] = VK_IMAGE_LAYOUT_GENERAL;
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
    shState.stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    shState.access = VK_ACCESS_2_MEMORY_WRITE_BIT;
    const RGBuffer harmonics = g.importBuffer("Sky Harmonics", shState);
    g.addPass("Sky Harmonics", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(cube, RGUsage::Sampled);
        b.write(harmonics, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            const float push[8] = {3.0f, 0, 0, 0, 0, 0, 0, 0};  // mip 3: 16 x 16 per face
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
        apState.layout = VK_IMAGE_LAYOUT_UNDEFINED;  // rewritten every frame
        apState.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        apState.finalStages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        const RGTexture aerial = g.importTexture("Aerial Perspective", {kAerialSize, kAerialSize, kHdr, kAerialSize}, apState);
        SkyParams ap = p;
        set4(ap.lut, static_cast<float>(kAerialSize), static_cast<float>(kAerialSize), 1.0f / kAerialSize, 1.0f / kAerialSize);
        VkBuffer ab;
        VkDeviceSize ao;
        if (!upload(ap, ab, ao)) return false;
        const VkPipeline apPipe = post.computePipeline("skycube.csAerialPerspective");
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

VkPipeline Sky::backgroundPipeline(VkFormat color, VkFormat depth) {
    const uint64_t key = (uint64_t{1} << 48) | (uint64_t{static_cast<uint32_t>(color)} << 16) | static_cast<uint32_t>(depth);
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    VkShaderModule vs = post_->module("sky.vsSky"), ps = post_->module("sky.psSky");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsSky";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psSky";
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = VK_TRUE;
        ds.depthWriteEnable = VK_FALSE;
        ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;  // only where the depth is still the far plane
        VkPipelineColorBlendAttachmentState blend{};
        blend.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &color;
        rendering.depthAttachmentFormat = depth;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.pNext = &rendering;
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vertexInput;
        pci.pInputAssemblyState = &assembly;
        pci.pViewportState = &viewport;
        pci.pRasterizationState = &raster;
        pci.pMultisampleState = &msaa;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dynamic;
        pci.layout = post_->layout_;
        if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

VkPipeline Sky::compositePipeline(VkFormat color) {
    const uint64_t key = (uint64_t{2} << 48) | static_cast<uint32_t>(color);
    if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    VkShaderModule vs = post_->module("sky.vsSky"), ps = post_->module("sky.psAerialPerspective");
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vs && ps) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vs;
        stages[0].pName = "vsSky";
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = ps;
        stages[1].pName = "psAerialPerspective";
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        // color = in-scattering + color x transmittance
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &color;
        VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pci.pNext = &rendering;
        pci.stageCount = 2;
        pci.pStages = stages;
        pci.pVertexInputState = &vertexInput;
        pci.pInputAssemblyState = &assembly;
        pci.pViewportState = &viewport;
        pci.pRasterizationState = &raster;
        pci.pMultisampleState = &msaa;
        pci.pDepthStencilState = &ds;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dynamic;
        pci.layout = post_->layout_;
        if (vkCreateGraphicsPipelines(ctx_->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline) != VK_SUCCESS) pipeline = VK_NULL_HANDLE;
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

void Sky::recordBackground(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!frameActive_ || !color || !depth) return;
    const VkPipeline pipeline = backgroundPipeline(g.desc(color).format, g.desc(depth).format);
    if (!pipeline) return;
    const RGTexture transmittance = g.texture("SkyTransmittance"), skyView = g.texture("SkyView");
    const VkBuffer uniform = frameUniform_;
    const VkDeviceSize offset = frameUniformOffset_;
    PostProcess* kit = post_;
    const VkImageView panorama = framePanorama_;
    g.addPass("Sky", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (transmittance) b.read(transmittance);
        if (skyView) b.read(skyView);
        b.setColor(0, color, RGLoad::Load);
        b.setDepth(depth, RGLoad::Load, 1.0f, false);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = offset;
            sb.uniformSize = sizeof(SkyParams);
            sb.textures[0] = transmittance ? c.view(transmittance) : VK_NULL_HANDLE;
            sb.textures[1] = skyView ? c.view(skyView) : VK_NULL_HANDLE;
            sb.textures[2] = panorama;
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

void Sky::recordAerialPerspective(RenderGraph& g, uint32_t frameIndex, RGTexture color, RGTexture depth) {
    if (!frameAerialActive_ || !frameAerial_ || !color || !depth) return;
    const VkPipeline pipeline = compositePipeline(g.desc(color).format);
    if (!pipeline) return;
    const RGTexture aerial = frameAerial_;
    const VkBuffer uniform = frameUniform_;
    const VkDeviceSize offset = frameUniformOffset_;
    PostProcess* kit = post_;
    g.addPass("Aerial Perspective (apply)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(aerial);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = uniform;
            sb.uniformOffset = offset;
            sb.uniformSize = sizeof(SkyParams);
            sb.textures[0] = c.view(depth);
            sb.textures[3] = c.view(aerial);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
