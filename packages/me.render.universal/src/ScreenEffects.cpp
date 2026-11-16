#include "ScreenEffects.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr VkFormat kHdr = VK_FORMAT_R16G16B16A16_SFLOAT;

// Must match FxParams in shaders/screenfx.slang.
struct FxParams {
    float invViewProj[16], viewProj[16], prevViewProj[16], view[16];
    float camera[4], target[4], source[4], params0[4], params1[4], params2[4];
};
static_assert(sizeof(FxParams) == 16 * 16 + 6 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

FxParams paramsFor(const ScreenEffects::Camera& cam, uint32_t w, uint32_t h, uint32_t sw, uint32_t sh) {
    FxParams p{};
    std::memcpy(p.invViewProj, &cam.invViewProj.m[0][0], 64);
    std::memcpy(p.viewProj, &cam.viewProj.m[0][0], 64);
    std::memcpy(p.prevViewProj, &cam.prevViewProj.m[0][0], 64);
    std::memcpy(p.view, &cam.view.m[0][0], 64);
    set4(p.camera, cam.position.x, cam.position.y, cam.position.z, cam.focalPixels);
    set4(p.target, static_cast<float>(w), static_cast<float>(h), 1.0f / static_cast<float>(std::max(w, 1u)), 1.0f / static_cast<float>(std::max(h, 1u)));
    set4(p.source, static_cast<float>(sw), static_cast<float>(sh), 1.0f / static_cast<float>(std::max(sw, 1u)),
         1.0f / static_cast<float>(std::max(sh, 1u)));
    return p;
}

}  // namespace

bool ScreenEffects::createPlaceholder(Image& image, float value) {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kHdr;
    ici.extent = {1, 1, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &image.image, &image.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = image.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kHdr;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &image.view) != VK_SUCCESS) return false;
    const VkImage handle = image.image;
    ctx_->immediate([&](VkCommandBuffer cmd) {
        VulkanContext::imageBarrier(cmd, handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearColorValue c{};
        c.float32[0] = c.float32[1] = c.float32[2] = c.float32[3] = value;
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &range);
        VulkanContext::imageBarrier(cmd, handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    return true;
}

bool ScreenEffects::init(VulkanContext& context, PostProcess* post, std::string* error) {
    ctx_ = &context;
    post_ = post;
    bindVulkan(context);
    if (!createPlaceholder(white_, 1.0f) || !createPlaceholder(black_, 0.0f)) {
        if (error) *error = "screen effect placeholders";
        return false;
    }
    if (!post_) {
        if (error) *error = "no post-processing";
        return false;
    }
    if (!post_->computePipeline("screenfx.csGTAO") || !post_->computePipeline("screenfx.csSSR")) {
        if (error) *error = "screen effect shaders (screenfx.*.spv)";
        return false;
    }
    ready_ = true;
    return true;
}

void ScreenEffects::destroy(Image& image) {
    if (!image.image) return;
    const Image old = image;
    image = Image{};
    VkDevice device = ctx_->device();
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([device, allocator, old] {
        if (old.view) vkDestroyImageView(device, old.view, nullptr);
        vmaDestroyImage(allocator, old.image, old.allocation);
    });
}

void ScreenEffects::dropTarget(uint32_t target) {
    auto it = targets_.find(target);
    if (it == targets_.end()) return;
    destroy(it->second.ao);
    destroy(it->second.ssr);
    destroy(it->second.history);
    targets_.erase(it);
}

void ScreenEffects::shutdown() {
    if (!ctx_) return;
    for (auto& [id, t] : targets_) {
        destroy(t.ao);
        destroy(t.ssr);
        destroy(t.history);
    }
    targets_.clear();
    VkDevice device = ctx_->device();
    for (Image* i : {&white_, &black_}) {
        if (i->view) vkDestroyImageView(device, i->view, nullptr);
        if (i->image) vmaDestroyImage(ctx_->allocator(), i->image, i->allocation);
        *i = Image{};
    }
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

bool ScreenEffects::ensure(Image& image, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
    if (image.image && image.width == width && image.height == height) return true;
    destroy(image);
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = kHdr;
    ici.extent = {width, height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.usage = usage;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ici, &aci, &image.image, &image.allocation, nullptr) != VK_SUCCESS) return false;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = image.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = kHdr;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &image.view) != VK_SUCCESS) return false;
    image.width = width;
    image.height = height;
    image.valid = false;
    return true;
}

RGTexture ScreenEffects::import(RenderGraph& g, const char* name, Image& image, bool keep) {
    RGImportedTexture s;
    s.image = image.image;
    s.view = image.view;
    s.layout = keep && image.valid ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    s.stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    s.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    s.finalStages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    image.valid = true;
    return g.importTexture(name, {image.width, image.height, kHdr}, s);
}

bool ScreenEffects::wantsAO(const EnvironmentSettings& env, const QualityLevel& q) const {
    return ready_ && q.ambientOcclusion && env.ambientOcclusion.intensity > 0.0f;
}

bool ScreenEffects::wantsSSR(const EnvironmentSettings& env, const QualityLevel& q) const {
    return ready_ && q.screenSpaceReflections && env.ssr.enabled && env.ssr.intensity > 0.0f;
}

VkImageView ScreenEffects::occlusionView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.aoActive ? it->second.ao.view : white_.view;
}

VkImageView ScreenEffects::reflectionsView(uint32_t target) const {
    auto it = targets_.find(target);
    return it != targets_.end() && it->second.ssrActive ? it->second.ssr.view : black_.view;
}

// ================================================================================== AO, SSR

void ScreenEffects::recordOcclusion(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam,
                                    RGTexture depth, RGTexture normals, bool temporal) {
    frameAO_ = {};
    TargetState& t = targets_[target];
    t.aoActive = false;
    if (!ready_ || !depth || !normals) return;
    ME_PROFILE_SCOPE("Render: ambient occlusion");
    const RGTextureDesc full = g.desc(depth);
    const uint32_t w = std::max(1u, full.width / 2), h = std::max(1u, full.height / 2);
    if (!ensure(t.ao, w, h, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, w, h, full.width, full.height);
    const AmbientOcclusionSettings& ao = env.ambientOcclusion;
    // w: the frame (noise turns, TAA averages it), or -1 without TAA (a fixed 4 x 4 noise tile for the blur)
    set4(p.params0, std::max(ao.radius, 0.05f), std::max(ao.intensity, 0.0f), std::clamp(ao.thickness, 0.0f, 1.0f),
         temporal ? static_cast<float>(t.frame++ % 64) : -1.0f);
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture raw = g.createTexture("AO (raw)", {w, h, kHdr});
    const RGTexture out = import(g, "Ambient Occlusion", t.ao, false);
    PostProcess* kit = post_;
    const VkPipeline gtao = post_->computePipeline("screenfx.csGTAO"), blur = post_->computePipeline("screenfx.csAOBlur");
    auto dispatch = [kit, frameIndex, ub, uo, w, h](RGContext& c, VkPipeline pipeline, PostProcess::SetBindings sb) {
        VkDescriptorSet set = kit->allocateSet(frameIndex);
        if (!set || !pipeline) return;
        sb.uniform = ub;
        sb.uniformOffset = uo;
        sb.uniformSize = sizeof(FxParams);
        kit->writeSet(set, sb);
        vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, kit->layout_, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(c.cmd, (w + 7) / 8, (h + 7) / 8, 1);
    };
    g.addPass("GTAO", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(normals);
        b.write(raw, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(normals);
            sb.storage = c.view(raw);
            dispatch(c, gtao, sb);
        };
    });
    g.addPass("GTAO Blur", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(raw);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            PostProcess::SetBindings sb;
            sb.textures[0] = c.view(depth);
            sb.textures[2] = c.view(raw);
            sb.storage = c.view(out);
            dispatch(c, blur, sb);
        };
    });
    frameAO_ = out;
    t.aoActive = true;
}

void ScreenEffects::recordReflections(RenderGraph& g, uint32_t target, uint32_t frameIndex, const EnvironmentSettings& env, const Camera& cam,
                                      RGTexture depth, RGTexture normals, float preExposure) {
    frameSSR_ = {};
    frameHistory_ = {};
    TargetState& t = targets_[target];
    t.ssrActive = false;
    // no image of last frame yet: nothing to reflect (next frame will have one)
    if (!ready_ || !depth || !normals || !t.history.valid || t.historyExposure <= 0.0f) return;
    ME_PROFILE_SCOPE("Render: screen-space reflections");
    const RGTextureDesc full = g.desc(depth);
    const uint32_t w = std::max(1u, full.width / 2), h = std::max(1u, full.height / 2);
    if (!ensure(t.ssr, w, h, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)) return;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, w, h, full.width, full.height);
    const ScreenSpaceReflectionsSettings& s = env.ssr;
    set4(p.params0, std::max(s.maxDistance, 1.0f), std::max(s.thickness, 0.01f), std::clamp(s.intensity, 0.0f, 1.0f), preExposure / t.historyExposure);
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    const RGTexture history = import(g, "SSR History", t.history, true);
    frameHistory_ = history;  // imported once per frame: recordHistory() writes the same texture
    const RGTexture out = import(g, "Screen-Space Reflections", t.ssr, false);
    PostProcess* kit = post_;
    const VkPipeline pipeline = post_->computePipeline("screenfx.csSSR");
    g.addPass("SSR", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
        b.read(depth);
        b.read(normals);
        b.read(history);
        b.write(out, RGUsage::StorageWrite);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set || !pipeline) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(FxParams);
            sb.textures[0] = c.view(depth);
            sb.textures[1] = c.view(normals);
            sb.textures[2] = c.view(history);
            sb.storage = c.view(out);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(c.cmd, (w + 7) / 8, (h + 7) / 8, 1);
        };
    });
    frameSSR_ = out;
    t.ssrActive = true;
}

void ScreenEffects::recordHistory(RenderGraph& g, uint32_t target, RGTexture color, float preExposure) {
    if (!ready_ || !color) return;
    TargetState& t = targets_[target];
    const RGTextureDesc d = g.desc(color);
    if (t.history.image && (t.history.width != d.width || t.history.height != d.height)) frameHistory_ = {};
    if (!ensure(t.history, d.width, d.height, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return;
    const RGTexture history = frameHistory_ ? frameHistory_ : import(g, "SSR History", t.history, false);
    frameHistory_ = {};
    g.addPass("SSR History", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(color, RGUsage::TransferSrc);
        b.write(history, RGUsage::TransferDst);
        return [=](RGContext& c) {
            VkImageCopy copy{};
            copy.extent = {d.width, d.height, 1};
            copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            vkCmdCopyImage(c.cmd, c.image(color), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.image(history), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        };
    });
    t.historyExposure = preExposure;
}

// ================================================================================== lens effects

RGTexture ScreenEffects::recordDepthOfField(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                            RGTexture color, RGTexture depth) {
    const DepthOfFieldSettings& dof = env.depthOfField;
    if (!ready_ || !q.depthOfField || dof.mode == static_cast<int32_t>(DepthOfFieldMode::Off) || !color || !depth) return color;
    const RGTextureDesc d = g.desc(color), dd = g.desc(depth);
    const VkPipeline pipeline = post_->graphicsPipeline("screenfx.psDepthOfField", d.format);
    if (!pipeline) return color;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, d.width, d.height, dd.width, dd.height);
    set4(p.params0, static_cast<float>(dof.mode), std::max(dof.focusDistance, 0.1f), std::max(dof.aperture, 0.5f), std::max(dof.focalLength, 1.0f));
    set4(p.params1, dof.nearStart, std::max(dof.nearEnd, dof.nearStart + 0.01f), dof.farStart, std::max(dof.farEnd, dof.farStart + 0.01f));
    set4(p.params2, std::clamp(dof.maxRadius, 1.0f, 64.0f) * static_cast<float>(dd.height) / 1080.0f, cam.nearPlane, cam.farPlane);
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return color;
    const RGTexture out = g.createTexture("Depth Of Field", d);
    PostProcess* kit = post_;
    g.addPass("Depth Of Field", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(depth);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(FxParams);
            sb.textures[0] = c.view(depth);
            sb.textures[2] = c.view(color);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
    return out;
}

RGTexture ScreenEffects::recordMotionBlur(RenderGraph& g, uint32_t frameIndex, const EnvironmentSettings& env, const QualityLevel& q, const Camera& cam,
                                          RGTexture color, RGTexture motion) {
    const MotionBlurSettings& mb = env.motionBlur;
    if (!ready_ || !q.motionBlur || mb.intensity <= 0.0f || !color || !motion) return color;
    const RGTextureDesc d = g.desc(color);
    const VkPipeline pipeline = post_->graphicsPipeline("screenfx.psMotionBlur", d.format);
    if (!pipeline) return color;
    post_->beginFrame(frameIndex);
    FxParams p = paramsFor(cam, d.width, d.height, d.width, d.height);
    set4(p.params0, std::clamp(mb.intensity, 0.0f, 1.0f), std::max(mb.maxVelocity, 1.0f) * static_cast<float>(d.height) / 1080.0f);
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return color;
    const RGTexture out = g.createTexture("Motion Blur", d);
    PostProcess* kit = post_;
    g.addPass("Motion Blur", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(color);
        b.read(motion);
        b.setColor(0, out, RGLoad::DontCare);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(FxParams);
            sb.textures[2] = c.view(color);
            sb.textures[3] = c.view(motion);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
    return out;
}

// ======================================================================================== MSAA

bool ScreenEffects::msaaReady() {
    if (msaaReady_ < 0) {
        msaaReady_ = ready_ && post_->module("msaa.psResolvePrepass") && post_->module("msaa.psFarDepth") && post_->module("msaa.psResolve") ? 1 : 0;
        if (!msaaReady_) logWarn("MSAA: resolve shaders (msaa.*.spv) missing, drawing without it");
    }
    return msaaReady_ == 1;
}

namespace {
// The resolve shaders read only textures, but the set's uniform binding must hold something.
struct MsaaParams {
    float unused[4] = {};
};

}  // namespace

void ScreenEffects::recordMsaaPrepassResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture msNormals, RGTexture depth,
                                             RGTexture normals) {
    if (!msaaReady()) return;
    const VkPipeline pipeline = post_->graphicsPipeline("msaa.psResolvePrepass", g.desc(normals).format, g.desc(depth).format);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Resolve (prepass)", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msDepth);
        b.read(msNormals);
        b.setColor(0, normals, RGLoad::DontCare);
        b.setDepth(depth, RGLoad::DontCare, 1.0f, true);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[0] = c.view(msNormals);
            sb.textures[1] = c.view(msDepth);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

void ScreenEffects::recordMsaaFarDepth(RenderGraph& g, uint32_t frameIndex, RGTexture msDepth, RGTexture background, RGTexture depth,
                                       const std::array<float, 4>& clear) {
    if (!msaaReady()) return;
    const VkPipeline pipeline = post_->graphicsPipeline("msaa.psFarDepth", g.desc(background).format, g.desc(depth).format, false);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Far Depth", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msDepth);
        b.setColor(0, background, RGLoad::Clear, clear);
        b.setDepth(depth, RGLoad::DontCare, 1.0f, true);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[1] = c.view(msDepth);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

void ScreenEffects::recordMsaaResolve(RenderGraph& g, uint32_t frameIndex, RGTexture msColor, RGTexture msDepth, RGTexture background,
                                      RGTexture color, RGTexture depth) {
    if (!msaaReady()) return;
    const VkPipeline pipeline = post_->graphicsPipeline("msaa.psResolve", g.desc(color).format, g.desc(depth).format);
    if (!pipeline) return;
    post_->beginFrame(frameIndex);
    const MsaaParams p;
    VkBuffer ub;
    VkDeviceSize uo;
    if (!post_->uploadParams(frameIndex, &p, sizeof(p), ub, uo)) return;
    PostProcess* kit = post_;
    g.addPass("MSAA Resolve", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        b.read(msColor);
        b.read(msDepth);
        b.read(background);
        b.setColor(0, color, RGLoad::DontCare);
        b.setDepth(depth, RGLoad::DontCare, 1.0f, true);
        return [=](RGContext& c) {
            VkDescriptorSet set = kit->allocateSet(frameIndex);
            if (!set) return;
            PostProcess::SetBindings sb;
            sb.uniform = ub;
            sb.uniformOffset = uo;
            sb.uniformSize = sizeof(MsaaParams);
            sb.textures[0] = c.view(msColor);
            sb.textures[1] = c.view(msDepth);
            sb.textures[2] = c.view(background);
            kit->writeSet(set, sb);
            vkCmdBindPipeline(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(c.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, kit->layout_, 0, 1, &set, 0, nullptr);
            vkCmdDraw(c.cmd, 3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
