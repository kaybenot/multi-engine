#include "SceneRendererInternal.h"

namespace me::render {

// ================================================================================== target

bool GpuResources::createImage(Image& out, const char* name, rhi::Format format, rhi::TextureUsage usage, rhi::Aspect aspect, uint32_t width,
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

void SceneRenderer::setQuality(const QualityLevel& quality) {
    quality_ = tierLimits(quality, ctx_ ? ctx_->caps().tier : rhi::Tier::Full);
    if (useSilhouettes(quality_.reliefSilhouettes && quality_.reliefSteps > 0)) clearShadowCaches();  // (they show the outlines too)
}

void SceneRenderer::setTextureMipBias(float bias) {
    if (!ctx_ || ctx_->caps().backend != rhi::Backend::Vulkan) return;  // (WebGPU's samplers have none)
    bias = std::isfinite(bias) ? std::clamp(std::round(bias * 8.0f) / 8.0f, -3.0f, 0.0f) : 0.0f;  // (steps: few samplers)
    if (bias == mipBias_ || !createSamplers(bias)) return;
    for (GpuMaterial& m : materials_)
        if (m.alive) m.dirty = true;
}

void SceneRenderer::dropUpscaler(Target& target) {
    if (target.upscaler.empty()) return;
    if (Upscaler* old = Upscalers::instance().find(target.upscaler)) old->dropView(*ctx_, target.view);
    target.upscaler.clear();
}

QualityLevel SceneRenderer::tierLimits(const QualityLevel& quality, rhi::Tier tier) {
    QualityLevel q = quality;
    if (tier != rhi::Tier::Compat) return q;
    q.cloudsQuality = std::min(q.cloudsQuality, 1u);
    q.fogTileSize = std::max(q.fogTileSize, 16u);
    q.fogSlices = std::min(q.fogSlices, 32u);
    q.ambientOcclusion = false;
    q.screenSpaceReflections = false;
    q.ssgiQuality = std::min(q.ssgiQuality, 3u);  // High at most (docs/design/ssgi.md §10)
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

void GpuResources::destroyImageLater(Image& image) {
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
    destroyHiddenCounts(targets_[target]);
    dropUpscaler(targets_[target]);
    targets_[target] = Target{};
    if (post_) post_->dropTarget(target);
    if (sky_) sky_->dropTarget(target);
    if (fog_) fog_->dropTarget(target);
    if (clouds_) clouds_->dropTarget(target);
    if (probes_) {
        probes_->dropTarget(target);
        probes_->screen().dropTarget(target);
    }
    if (effects_) effects_->dropTarget(target);
    if (ssgi_) ssgi_->dropTarget(target);
    if (shadowPlanner_) shadowPlanner_->dropTarget(target);
    for (ExtensionSlot& s : extensions_) s.extension->dropTarget(target);
    if (lightingPath_) lightingPath_->dropTarget(target);
    if (restingPath_) restingPath_->dropTarget(target);
    if (current_ == target) current_ = 0;
}

void SceneRenderer::setTarget(TargetHandle target) { current_ = target < targets_.size() && targets_[target].used ? target : 0; }

void SceneRenderer::setHdr(const HdrState& state) {
    HdrState& mine = targets_[current_].hdr;
    if (state.active) mine = state;
    else if (mine.active) mine = {};
}

bool SceneRenderer::ensureTarget(uint32_t width, uint32_t height) {
    width = width ? width : 1;
    height = height ? height : 1;
    Target& t = targets_[current_];
    if (width == t.width && height == t.height && t.color.image && t.hdrPicture == t.hdr.active) return false;
    destroyImageLater(t.color);
    // render() makes the depth: only it knows the resolution the scene is drawn at (render scale)
    destroyImageLater(t.depth);
    t.depthWidth = t.depthHeight = 0;
    t.depthState = {};
    t.width = width;
    t.height = height;
    t.hdrPicture = t.hdr.active;
    // TRANSFER_SRC: the image may be copied (thumbnails atlas, tests reading pixels back, render textures, a camera's
    // part of the screen); TRANSFER_DST: other cameras' pictures are copied into it (split screen), or it is cleared
    if (!createImage(t.color, "View Color", t.hdrPicture ? kHdrOutputFormat : kColorFormat,
                     rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc | rhi::texture_usage::TransferDst,
                     rhi::aspect::Color, t.width, t.height)) {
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

// ================================================================================== pictures of several cameras

namespace {

// A picture render() left readable (SHADER_READ_ONLY, written by the graph's last pass) <-> a transfer.
// What sampled it before (the UI, a material) only needs to finish: no memory to make visible.
constexpr rhi::Stages kPictureStages = rhi::stage::FragmentShader | rhi::stage::VertexShader | rhi::stage::ComputeShader | rhi::stage::ColorAttachmentOutput;

void toTransfer(rhi::CommandList& cmd, rhi::Texture image, rhi::Layout to) {
    rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, to, kPictureStages, 0, rhi::stage::AllTransfer,
                      to == rhi::Layout::TransferSrc ? rhi::access::TransferRead : rhi::access::TransferWrite);
}

void toReadable(rhi::CommandList& cmd, rhi::Texture image, rhi::Layout from) {
    rhi::imageBarrier(cmd, image, rhi::aspect::Color, from, rhi::Layout::ShaderReadOnly, rhi::stage::AllTransfer,
                      from == rhi::Layout::TransferDst ? rhi::access::TransferWrite : rhi::access::None,
                      rhi::stage::VertexShader | rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
}

}  // namespace

bool SceneRenderer::copyIntoRenderTexture(rhi::CommandList& cmd, uint64_t assetId, rhi::Texture picture, uint32_t pictureWidth, uint32_t pictureHeight) {
    uint32_t width = 0, height = 0;
    if (!ctx_ || !picture || !renderTextureSize(assetId, width, height)) return false;
    TextureHandle handle = textureFor(assetId);
    if (handle < 4 || handle >= textures_.size()) return false;
    if (textures_[handle].width != width || textures_[handle].height != height || !textures_[handle].image.image) {
        // the asset's size changed: a new image in the same slot, and every texture set that pointed at the old one
        // is written again (materials; extensions such as terrain keep their own)
        handle = createRenderTexture(assetId, width, height, handle);
        if (handle < 4) {
            texturesByAsset_.erase(assetId);
            return false;
        }
        for (GpuMaterial& m : materials_)
            if (m.alive) m.dirty = true;
        for (ExtensionSlot& s : extensions_) s.extension->invalidateTexture(assetId);
    }
    const GpuTexture& to = textures_[handle];
    rhi::TextureCopy region;
    region.src.width = region.dst.width = std::min(pictureWidth, to.width);
    region.src.height = region.dst.height = std::min(pictureHeight, to.height);
    toTransfer(cmd, to.image.image, rhi::Layout::TransferDst);
    // RGBA8 -> RGBA8 sRGB: the same bytes (the picture is sRGB-encoded already), sampled as sRGB
    cmd.copyTexture(picture, rhi::Layout::TransferSrc, to.image.image, rhi::Layout::TransferDst, std::span<const rhi::TextureCopy>(&region, 1));
    toReadable(cmd, to.image.image, rhi::Layout::TransferDst);
    return true;
}

bool SceneRenderer::copyToRenderTexture(rhi::CommandList& cmd, uint64_t assetId) {
    if (!ctx_) return false;
    const Target& from = targets_[current_];
    if (!from.color.image || from.hdrPicture) return false;  // (render textures are ordinary pictures)
    toTransfer(cmd, from.color.image, rhi::Layout::TransferSrc);
    const bool copied = copyIntoRenderTexture(cmd, assetId, from.color.image, from.width, from.height);
    toReadable(cmd, from.color.image, rhi::Layout::TransferSrc);
    return copied;
}

void SceneRenderer::queueUiTexture(UiTextureDraw draw) {
    if (!ctx_ || !draw.renderTexture) return;
    const uint64_t frame = ctx_->frameNumber();
    if (frame != uiQueueFrame_) {  // what an earlier frame queued and nobody drew is stale
        uiQueue_.clear();
        uiQueueFrame_ = frame;
    }
    for (UiTextureDraw& queued : uiQueue_)
        if (queued.renderTexture == draw.renderTexture) {
            queued = std::move(draw);
            return;
        }
    uiQueue_.push_back(std::move(draw));
}

UiTexturePass* SceneRenderer::uiPass() {
    if (!uiPass_ && !uiPassFailed_ && ctx_) {
        uiPass_ = std::make_unique<UiTexturePass>();
        std::string error;
        if (!uiPass_->init(*ctx_, shaderDirectory_, &error)) {
            logError("UI in render textures and soft masks: {}", error);
            uiPass_.reset();
            uiPassFailed_ = true;  // said once
        }
    }
    return uiPass_.get();
}

bool SceneRenderer::queueUiLayer(UiLayerDraw draw, uint64_t uiFrame, UiLayer& out) {
    UiTexturePass* pass = uiPass();
    if (!pass || draw.width == 0 || draw.height == 0) return false;
    rhi::TextureView image;
    bool srgb = false;
    if (draw.mask.kind == UiMaskKind::Image) {
        image = textureView(draw.mask.image);
        if (!image) return false;
        const rhi::Texture texture = textureImage(draw.mask.image);
        srgb = texture && rhi::isSrgb(ctx_->textureDesc(texture).format);
    }
    return pass->queueLayer(std::move(draw), image, srgb, uiFrame, out);
}

rhi::TextureView SceneRenderer::uiLayerView(uint64_t texture) const { return uiPass_ ? uiPass_->layerView(texture) : rhi::TextureView{}; }

void SceneRenderer::drawUiTextures(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (!ctx_) return;
    if (uiQueueFrame_ != ctx_->frameNumber()) uiQueue_.clear();
    ++uiTexturesDrawn_;
    if (uiPass_) uiPass_->drawLayers(cmd, frameIndex);  // first: the documents below show them
    if (!uiQueue_.empty() && uiPass()) {
        rhi::ScopedLabel label(cmd, "UI in textures");
        for (const UiTextureDraw& draw : uiQueue_) {
            uint32_t width = 0, height = 0;
            if (!renderTextureSize(draw.renderTexture, width, height)) continue;
            if (const rhi::Texture picture = uiPass_->record(cmd, frameIndex, draw, width, height))
                copyIntoRenderTexture(cmd, draw.renderTexture, picture, width, height);
        }
    }
    if (uiPass_) uiPass_->endFrame();
    uiQueue_.clear();
}

void SceneRenderer::copyToTarget(rhi::CommandList& cmd, TargetHandle target, uint32_t x, uint32_t y) {
    if (!ctx_ || target >= targets_.size() || !targets_[target].used || target == current_) return;
    const Target& from = targets_[current_];
    const Target& to = targets_[target];
    if (!from.color.image || !to.color.image || from.hdrPicture != to.hdrPicture || x >= to.width || y >= to.height) return;
    rhi::TextureCopy region;
    region.dst.x = static_cast<int32_t>(x);
    region.dst.y = static_cast<int32_t>(y);
    region.src.width = region.dst.width = std::min(from.width, to.width - x);
    region.src.height = region.dst.height = std::min(from.height, to.height - y);
    toTransfer(cmd, from.color.image, rhi::Layout::TransferSrc);
    toTransfer(cmd, to.color.image, rhi::Layout::TransferDst);
    cmd.copyTexture(from.color.image, rhi::Layout::TransferSrc, to.color.image, rhi::Layout::TransferDst, std::span<const rhi::TextureCopy>(&region, 1));
    toReadable(cmd, to.color.image, rhi::Layout::TransferDst);
    toReadable(cmd, from.color.image, rhi::Layout::TransferSrc);
}

void SceneRenderer::clearPicture(rhi::CommandList& cmd, const float color[4]) {
    const Target& t = targets_[current_];
    if (!ctx_ || !t.color.image) return;
    toTransfer(cmd, t.color.image, rhi::Layout::TransferDst);
    cmd.clearColor(t.color.image, rhi::Layout::TransferDst, color);
    toReadable(cmd, t.color.image, rhi::Layout::TransferDst);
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
    for (rhi::ResourceSetPool pool : ring.drivenPools) ctx_->resetSetPool(pool);
    ring.drivenPool = 0;
    ring.drivenUsed = 0;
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
                          rhi::buffer_usage::Uniform | rhi::buffer_usage::Storage | rhi::buffer_usage::Vertex | rhi::buffer_usage::Indirect | rhi::buffer_usage::TransferSrc, true)) {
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
                {rhi::ResourceType::StorageBuffer, kSetsPerPool * 8},
                {rhi::ResourceType::SampledTexture, kSetsPerPool * 30},
                {rhi::ResourceType::Sampler, kSetsPerPool * 4},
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

}  // namespace me::render
