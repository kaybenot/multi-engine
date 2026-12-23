// UI triangles into RGBA8 pictures (UiTexturePass.h): shaders/uitexture.slang.
#include "UiTexturePass.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/render/AppWindow.h"

namespace me::render {

namespace {

constexpr rhi::Format kPictureFormat = rhi::Format::RGBA8Unorm;  // the bytes the UI writes on the screen too
constexpr uint32_t kSetsPerPool = 256;
constexpr uint32_t kFirstPage = 512, kFullPage = 2048;           // pixels: pages double up to the full size; a bigger layer gets a bigger page
constexpr uint64_t kForgetAfter = 300;                           // frames a picture or image may go unused

std::vector<uint32_t> readWords(const std::string& path) {
    auto f = vfs::open(path);  // loose, or in a game build's shader package
    if (!f) return {};
    const size_t size = static_cast<size_t>(f->size());
    std::vector<uint32_t> words((size + 3) / 4, 0u);
    f->read(0, words.data(), size);
    return words;
}

struct UiPush {
    float transform[4];
};
struct MaskPush {  // UiMaskParams of shaders/uimask.slang
    float region[4];
    float page[4];
    float rect[4];
    float imageUv[4];
    float shape[4];
    float flags[4];
};

// A graphics pipeline of the UI: RGBA8 pictures, no depth, no culling.
rhi::Pipeline makePipeline(rhi::Device& device, const std::string& directory, const char* file, const char* vertexEntry, const char* fragmentEntry,
                           rhi::PipelineLayout layout, bool triangles) {
    const std::string suffix = rhi::shaderFileSuffix(device.caps());
    const std::string base = directory + "/" + file + ".";
    const std::vector<uint32_t> vsCode = readWords(base + vertexEntry + suffix), psCode = readWords(base + fragmentEntry + suffix);
    if (vsCode.empty() || psCode.empty()) return {};
    const rhi::ShaderModule vs = device.createShader({vsCode, {}}, vertexEntry);
    const rhi::ShaderModule ps = device.createShader({psCode, {}}, fragmentEntry);
    rhi::Pipeline pipeline;
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pd;
        pd.vertex = vs;
        pd.vertexEntry = vertexEntry;
        pd.fragment = ps;
        pd.fragmentEntry = fragmentEntry;
        pd.layout = layout;
        const rhi::VertexBufferLayout buffer{0, sizeof(UiVertex), rhi::VertexRate::Vertex};
        const rhi::VertexAttribute attributes[3] = {{0, 0, rhi::Format::RG32Float, 0}, {1, 0, rhi::Format::RG32Float, 8}, {2, 0, rhi::Format::RGBA8Unorm, 16}};
        rhi::BlendState blend;
        if (triangles) {
            pd.vertexBuffers = std::span<const rhi::VertexBufferLayout>(&buffer, 1);
            pd.vertexAttributes = attributes;
            // straight alpha "over", like ImGui on the screen; alpha accumulates so the picture is transparent where nothing is
            blend.enable = true;
            blend.srcColor = rhi::BlendFactor::SrcAlpha;
            blend.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
            blend.srcAlpha = rhi::BlendFactor::One;
            blend.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
        }
        pd.cull = rhi::CullMode::None;
        pd.blend = std::span<const rhi::BlendState>(&blend, 1);
        const rhi::Format format = kPictureFormat;
        pd.colorFormats = std::span<const rhi::Format>(&format, 1);
        pd.name = triangles ? "UI texture" : "UI mask";
        pipeline = device.createGraphicsPipeline(pd);
    }
    if (vs) device.destroyShader(vs);
    if (ps) device.destroyShader(ps);
    return pipeline;
}

}  // namespace

bool UiTexturePass::init(rhi::Device& device, const std::string& shaderDirectory, std::string* error) {
    device_ = &device;
    rhi::SamplerDesc sd;
    sd.addressU = sd.addressV = sd.addressW = rhi::AddressMode::ClampToEdge;
    sd.mipmapMode = rhi::MipmapMode::Nearest;
    sd.maxLod = 0.0f;
    sampler_ = device.createSampler(sd);
    const rhi::ResourceBinding binding{0, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, sampler_};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(&binding, 1), "UI texture");
    const rhi::PushConstantRange push{rhi::shader_stage::Vertex, 0, sizeof(UiPush)};
    rhi::PipelineLayoutDesc pl;
    pl.sets = std::span<const rhi::ResourceSetLayout>(&setLayout_, 1);
    pl.pushConstants = std::span<const rhi::PushConstantRange>(&push, 1);
    pl.name = "UI texture";
    layout_ = device.createPipelineLayout(pl);

    pipeline_ = makePipeline(device, shaderDirectory, "uitexture", "vsUi", "psUi", layout_, true);
    if (!pipeline_) {
        if (error) *error = "missing shader uitexture (vsUi / psUi), or no pipeline from it";
        shutdown();
        return false;
    }
    if (!createMaskPipeline(shaderDirectory)) logError("soft and image masks of the UI are unavailable: missing shader uimask, or no pipeline from it");
    // a white texel for triangles without a texture
    rhi::TextureDesc td;
    td.format = rhi::Format::RGBA8Unorm;
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    td.name = "UI texture: white";
    white_ = device.createTexture(td);
    whiteView_ = white_ ? device.createView(white_, rhi::ViewDesc{}) : rhi::TextureView{};
    if (!whiteView_) {
        if (error) *error = "cannot create the UI texture's white texel";
        shutdown();
        return false;
    }
    device.immediate([&](rhi::CommandList& cmd) {
        const float one[4] = {1, 1, 1, 1};
        rhi::imageBarrier(cmd, white_, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::None, 0, rhi::stage::AllTransfer,
                          rhi::access::TransferWrite);
        cmd.clearColor(white_, rhi::Layout::TransferDst, one);
        rhi::imageBarrier(cmd, white_, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::AllTransfer,
                          rhi::access::TransferWrite, rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    });
    return true;
}

bool UiTexturePass::createMaskPipeline(const std::string& shaderDirectory) {
    rhi::Device& d = *device_;
    rhi::SamplerDesc sd;
    sd.addressU = sd.addressV = sd.addressW = rhi::AddressMode::ClampToEdge;
    imageSampler_ = d.createSampler(sd);
    const rhi::ResourceBinding bindings[3] = {{0, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, sampler_},
                                              {1, rhi::ResourceType::CombinedTextureSampler, 1, rhi::shader_stage::Fragment, imageSampler_},
                                              {2, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Fragment, {}}};
    maskSetLayout_ = d.createSetLayout(bindings, "UI mask");
    const rhi::PushConstantRange push{rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof(MaskPush)};
    rhi::PipelineLayoutDesc pl;
    pl.sets = std::span<const rhi::ResourceSetLayout>(&maskSetLayout_, 1);
    pl.pushConstants = std::span<const rhi::PushConstantRange>(&push, 1);
    pl.name = "UI mask";
    maskLayout_ = d.createPipelineLayout(pl);
    maskPipeline_ = makePipeline(d, shaderDirectory, "uimask", "vsUiMask", "psUiMask", maskLayout_, false);
    return static_cast<bool>(maskPipeline_);
}

void UiTexturePass::destroyPicture(Picture& p) {
    if (p.view) device_->destroyView(p.view);
    if (p.image) device_->destroyTexture(p.image);
    p = {};
}

void UiTexturePass::shutdown() {
    if (!device_) return;
    rhi::Device& d = *device_;
    for (auto& [id, p] : pictures_) destroyPicture(p);
    pictures_.clear();
    for (auto& [key, i] : images_) {
        if (i.view) d.destroyView(i.view);
        if (i.image) d.destroyTexture(i.image);
    }
    images_.clear();
    for (Page& p : pages_) destroyPage(p);
    pages_.clear();
    layerFrame_ = UINT64_MAX;
    for (FrameData& f : frames_) {
        if (f.vertices) d.destroyBuffer(f.vertices);
        if (f.indices) d.destroyBuffer(f.indices);
        if (f.points) d.destroyBuffer(f.points);
        for (rhi::ResourceSetPool pool : f.sets.pools) d.destroySetPool(pool);
        for (rhi::Buffer b : f.staging) d.destroyBuffer(b);
        f = {};
    }
    if (whiteView_) d.destroyView(whiteView_);
    if (white_) d.destroyTexture(white_);
    whiteView_ = {};
    white_ = {};
    if (pipeline_) d.destroyPipeline(pipeline_);
    if (layout_) d.destroyPipelineLayout(layout_);
    if (setLayout_) d.destroySetLayout(setLayout_);
    if (maskPipeline_) d.destroyPipeline(maskPipeline_);
    if (maskLayout_) d.destroyPipelineLayout(maskLayout_);
    if (maskSetLayout_) d.destroySetLayout(maskSetLayout_);
    if (imageSampler_) d.destroySampler(imageSampler_);
    if (sampler_) d.destroySampler(sampler_);
    maskPipeline_ = {};
    maskLayout_ = {};
    maskSetLayout_ = {};
    imageSampler_ = {};
    pipeline_ = {};
    layout_ = {};
    setLayout_ = {};
    sampler_ = {};
    device_ = nullptr;
}

bool UiTexturePass::grow(rhi::Buffer& buffer, uint64_t& capacity, uint64_t needed, rhi::BufferUsage usage, const char* name) {
    if (needed <= capacity && buffer) return true;
    // the old buffer may still be read by this frame's earlier draws: keep its contents by copying on the CPU
    rhi::Device& d = *device_;
    uint64_t size = std::max<uint64_t>(capacity * 2, 64 * 1024);
    while (size < needed) size *= 2;
    rhi::Buffer bigger = d.createBuffer({size, usage, rhi::Memory::Upload, name});
    if (!bigger) return false;
    if (buffer) {
        std::memcpy(d.mapped(bigger), d.mapped(buffer), static_cast<size_t>(capacity));
        d.flush(bigger, 0, capacity);
        d.destroyBuffer(buffer);  // deferred: draws recorded with it still run
    }
    buffer = bigger;
    capacity = size;
    return true;
}

UiTexturePass::FrameData& UiTexturePass::frameData(uint32_t frameIndex) {
    rhi::Device& d = *device_;
    FrameData& f = frames_[frameIndex];
    if (f.frame == d.frameNumber()) return f;
    // the slot's previous frame is done: reuse its buffers and sets
    f.frame = d.frameNumber();
    f.vertexUsed = f.indexUsed = f.pointUsed = 0;
    for (rhi::Buffer b : f.staging) d.destroyBuffer(b);
    f.staging.clear();
    for (rhi::ResourceSetPool pool : f.sets.pools) d.resetSetPool(pool);
    f.sets.used = 0;
    return f;
}

rhi::ResourceSet UiTexturePass::allocateSet(FrameData& f, rhi::ResourceSetLayout layout) {
    const size_t pool = f.sets.used / kSetsPerPool;
    if (pool >= f.sets.pools.size()) {
        const rhi::PoolSize sizes[2] = {{rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 2}, {rhi::ResourceType::StorageBuffer, kSetsPerPool}};
        const rhi::ResourceSetPool made = device_->createSetPool(kSetsPerPool, sizes);
        if (!made) return {};
        f.sets.pools.push_back(made);
    }
    ++f.sets.used;
    return device_->allocateSet(f.sets.pools[pool], layout);
}

rhi::TextureView UiTexturePass::imageView(rhi::CommandList& cmd, FrameData& f, const UiImage& image) {
    if (!image.pixels || image.width == 0 || image.height == 0 || (image.bytesPerPixel != 1 && image.bytesPerPixel != 4)) return whiteView_;
    rhi::Device& d = *device_;
    CpuImage& c = images_[image.key];
    c.lastUse = d.frameNumber();
    const bool remake = !c.image || c.width != image.width || c.height != image.height;
    if (!remake && !image.changed) return c.view;
    if (remake) {
        if (c.view) d.destroyView(c.view);
        if (c.image) d.destroyTexture(c.image);
        rhi::TextureDesc td;
        td.format = rhi::Format::RGBA8Unorm;
        td.width = image.width;
        td.height = image.height;
        td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
        td.name = "UI texture: font atlas";
        c.image = d.createTexture(td);
        c.view = c.image ? d.createView(c.image, rhi::ViewDesc{}) : rhi::TextureView{};
        c.width = image.width;
        c.height = image.height;
        if (!c.view) {
            images_.erase(image.key);
            return whiteView_;
        }
    }
    // the whole image (it changes rarely: new glyphs), RGBA8 (an alpha-only atlas becomes white with that alpha)
    const uint64_t bytes = uint64_t{image.width} * image.height * 4;
    rhi::Buffer staging = d.createBuffer({bytes, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "UI texture: upload"});
    if (!staging) return c.view;
    auto* out = static_cast<uint8_t*>(d.mapped(staging));
    const size_t texels = static_cast<size_t>(image.width) * image.height;
    if (image.bytesPerPixel == 4) {
        std::memcpy(out, image.pixels, texels * 4);
    } else {
        for (size_t i = 0; i < texels; ++i) {
            out[i * 4 + 0] = out[i * 4 + 1] = out[i * 4 + 2] = 255;
            out[i * 4 + 3] = image.pixels[i];
        }
    }
    d.flush(staging, 0, bytes);
    f.staging.push_back(staging);
    rhi::imageBarrier(cmd, c.image, rhi::aspect::Color, remake ? rhi::Layout::Undefined : rhi::Layout::ShaderReadOnly, rhi::Layout::TransferDst,
                      rhi::stage::FragmentShader, 0, rhi::stage::AllTransfer, rhi::access::TransferWrite);
    rhi::BufferTextureCopy region;
    region.texture.width = image.width;
    region.texture.height = image.height;
    cmd.copyBufferToTexture(staging, c.image, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(&region, 1));
    rhi::imageBarrier(cmd, c.image, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::AllTransfer, rhi::access::TransferWrite,
                      rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    return c.view;
}

UiTexturePass::Prepared UiTexturePass::prepare(rhi::CommandList& cmd, FrameData& f, const UiTextureDraw& draw) {
    rhi::Device& d = *device_;
    Prepared p;
    const uint64_t vBytes = draw.vertices.size() * sizeof(UiVertex), iBytes = draw.indices.size() * sizeof(uint32_t);
    p.geometry = !draw.vertices.empty() && !draw.indices.empty() &&
                 grow(f.vertices, f.vertexBytes, f.vertexUsed + vBytes, rhi::buffer_usage::Vertex, "UI texture: vertices") &&
                 grow(f.indices, f.indexBytes, f.indexUsed + iBytes, rhi::buffer_usage::Index, "UI texture: indices");
    p.vertexOffset = f.vertexUsed;
    p.indexOffset = f.indexUsed;
    if (p.geometry) {
        std::memcpy(static_cast<uint8_t*>(d.mapped(f.vertices)) + p.vertexOffset, draw.vertices.data(), static_cast<size_t>(vBytes));
        std::memcpy(static_cast<uint8_t*>(d.mapped(f.indices)) + p.indexOffset, draw.indices.data(), static_cast<size_t>(iBytes));
        d.flush(f.vertices, p.vertexOffset, vBytes);
        d.flush(f.indices, p.indexOffset, iBytes);
        f.vertexUsed += (vBytes + 255) & ~uint64_t{255};
        f.indexUsed += (iBytes + 255) & ~uint64_t{255};
    }
    // textures (CPU images are uploaded before the pass begins)
    p.views.resize(draw.commands.size());
    for (size_t k = 0; k < draw.commands.size(); ++k) {
        const UiDrawCommand& c = draw.commands[k];
        p.views[k] = c.texture                                                              ? c.texture
                     : c.image >= 0 && static_cast<size_t>(c.image) < draw.images.size() ? imageView(cmd, f, draw.images[static_cast<size_t>(c.image)])
                                                                                            : whiteView_;
    }
    return p;
}

void UiTexturePass::drawTriangles(rhi::CommandList& cmd, FrameData& f, const UiTextureDraw& draw, const Prepared& p, uint32_t x, uint32_t y, uint32_t width,
                                  uint32_t height, uint32_t targetWidth, uint32_t targetHeight) {
    if (!p.geometry) return;
    rhi::Device& d = *device_;
    cmd.setViewport({0, 0, static_cast<float>(targetWidth), static_cast<float>(targetHeight), 0, 1});
    cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline_);
    cmd.bindVertexBuffer(0, f.vertices, p.vertexOffset);
    cmd.bindIndexBuffer(f.indices, p.indexOffset, rhi::IndexType::Uint32);
    const float sx = 2.0f / static_cast<float>(targetWidth), sy = 2.0f / static_cast<float>(targetHeight);
    const UiPush push{{sx, sy, static_cast<float>(x) * sx - 1.0f, static_cast<float>(y) * sy - 1.0f}};
    cmd.pushConstants(layout_, rhi::shader_stage::Vertex, 0, sizeof push, &push);
    rhi::TextureView bound;
    for (size_t k = 0; k < draw.commands.size(); ++k) {
        const UiDrawCommand& c = draw.commands[k];
        if (c.indexCount == 0 || static_cast<uint64_t>(c.firstIndex) + c.indexCount > draw.indices.size()) continue;
        const float x0 = std::clamp(std::floor(c.clip[0]), 0.0f, static_cast<float>(width));
        const float y0 = std::clamp(std::floor(c.clip[1]), 0.0f, static_cast<float>(height));
        const float x1 = std::clamp(std::ceil(c.clip[2]), 0.0f, static_cast<float>(width));
        const float y1 = std::clamp(std::ceil(c.clip[3]), 0.0f, static_cast<float>(height));
        if (x1 <= x0 || y1 <= y0) continue;
        cmd.setScissor({static_cast<int32_t>(x + static_cast<uint32_t>(x0)), static_cast<int32_t>(y + static_cast<uint32_t>(y0)), static_cast<uint32_t>(x1 - x0),
                        static_cast<uint32_t>(y1 - y0)});
        if (p.views[k] != bound) {
            const rhi::ResourceSet set = allocateSet(f, setLayout_);
            if (!set) break;
            const rhi::ResourceWrite w = rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, p.views[k], rhi::Layout::ShaderReadOnly, sampler_);
            d.updateSet(set, std::span<const rhi::ResourceWrite>(&w, 1));
            cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
            bound = p.views[k];
        }
        cmd.drawIndexed(c.indexCount, 1, c.firstIndex, 0, 0);
    }
}

rhi::Texture UiTexturePass::record(rhi::CommandList& cmd, uint32_t frameIndex, const UiTextureDraw& draw, uint32_t width, uint32_t height) {
    if (!device_ || frameIndex >= rhi::Device::kFramesInFlight || width == 0 || height == 0) return {};
    rhi::Device& d = *device_;
    FrameData& f = frameData(frameIndex);
    // the picture: a target of the texture's size, kept while the size stays
    Picture& p = pictures_[draw.renderTexture];
    if (!p.image || p.width != width || p.height != height) {
        destroyPicture(p);
        rhi::TextureDesc td;
        td.format = kPictureFormat;
        td.width = width;
        td.height = height;
        td.usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::TransferSrc | rhi::texture_usage::Sampled;
        td.dedicated = true;
        td.name = "UI texture: picture";
        p.image = d.createTexture(td);
        p.view = p.image ? d.createView(p.image, rhi::ViewDesc{}) : rhi::TextureView{};
        p.width = width;
        p.height = height;
        if (!p.view) {
            destroyPicture(p);
            pictures_.erase(draw.renderTexture);
            return {};
        }
    }
    p.lastUse = d.frameNumber();
    const Prepared prepared = prepare(cmd, f, draw);

    rhi::ScopedLabel label(cmd, draw.label);
    rhi::imageBarrier(cmd, p.image, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::ColorAttachment, rhi::stage::AllTransfer, 0,
                      rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite);
    rhi::RenderingInfo ri;
    ri.width = width;
    ri.height = height;
    ri.colorCount = 1;
    ri.colors[0].view = p.view;
    ri.colors[0].load = rhi::LoadOp::Clear;
    ri.colors[0].store = rhi::StoreOp::Store;
    for (int c = 0; c < 4; ++c) ri.colors[0].clear[c] = draw.clear[c];
    ri.colorFormats[0] = kPictureFormat;
    cmd.beginRendering(ri);
    drawTriangles(cmd, f, draw, prepared, 0, 0, width, height, width, height);
    cmd.endRendering();
    rhi::imageBarrier(cmd, p.image, rhi::aspect::Color, rhi::Layout::ColorAttachment, rhi::Layout::TransferSrc, rhi::stage::ColorAttachmentOutput,
                      rhi::access::ColorAttachmentWrite, rhi::stage::AllTransfer, rhi::access::TransferRead);
    return p.image;
}

// ================================================================================== layers (soft and image masks)

bool UiTexturePass::createPage(Page& p, uint32_t size) {
    rhi::Device& d = *device_;
    rhi::TextureDesc td;
    td.format = kPictureFormat;
    td.width = td.height = size;
    td.usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled;
    td.dedicated = true;
    td.name = "UI layers: content";
    p.content = d.createTexture(td);
    td.name = "UI layers: masked";
    p.result = d.createTexture(td);
    p.contentView = p.content ? d.createView(p.content, rhi::ViewDesc{}) : rhi::TextureView{};
    p.resultView = p.result ? d.createView(p.result, rhi::ViewDesc{}) : rhi::TextureView{};
    p.uiTexture = p.resultView ? uiAddTexture(p.resultView) : 0;
    p.size = size;
    if (!p.contentView || !p.uiTexture) {
        destroyPage(p);
        return false;
    }
    // readable from the start: the UI may be drawn in a frame that did not draw the layers
    d.immediate([&](rhi::CommandList& cmd) {
        for (rhi::Texture t : {p.content, p.result})
            rhi::imageBarrier(cmd, t, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::ShaderReadOnly, rhi::stage::None, 0, rhi::stage::FragmentShader,
                              rhi::access::ShaderSampledRead);
    });
    return true;
}

void UiTexturePass::destroyPage(Page& p) {
    if (p.uiTexture) uiRemoveTexture(p.uiTexture);
    if (p.contentView) device_->destroyView(p.contentView);
    if (p.resultView) device_->destroyView(p.resultView);
    if (p.content) device_->destroyTexture(p.content);
    if (p.result) device_->destroyTexture(p.result);
    p = {};
}

rhi::TextureView UiTexturePass::layerView(uint64_t uiTexture) const {
    for (const Page& p : pages_)
        if (p.uiTexture == uiTexture && uiTexture) return p.resultView;
    return {};
}

bool UiTexturePass::queueLayer(UiLayerDraw draw, rhi::TextureView image, bool srgbImage, uint64_t uiFrame, UiLayer& out) {
    if (!device_ || !maskPipeline_ || draw.width == 0 || draw.height == 0) return false;
    if (uiFrame != layerFrame_) {  // a new UI: what the last one queued is drawn, or never will be
        layerFrame_ = uiFrame;
        for (Page& p : pages_) {
            p.layers.clear();
            p.x = p.y = p.row = p.depth = 0;
        }
    }
    // after every layer it shows
    uint32_t depth = 0;
    for (const UiDrawCommand& c : draw.content.commands)
        for (const Page& p : pages_)
            if (c.texture && c.texture == p.resultView) depth = std::max(depth, p.depth + 1);
    // a free place: rows of layers, one transparent pixel between them (a scaled UI samples between pixels)
    const uint32_t w = draw.width + 1, h = draw.height + 1;
    auto fits = [&](Page& p) {
        if (!p.layers.empty() && p.depth != depth) return false;
        if (p.x + w > p.size && w <= p.size) {
            if (p.y + p.row + h > p.size) return false;
            p.y += p.row;
            p.x = p.row = 0;
        }
        return p.x + w <= p.size && p.y + h <= p.size;
    };
    Page* page = nullptr;
    for (Page& p : pages_)
        if (fits(p)) {
            page = &p;
            break;
        }
    if (!page) {
        uint32_t size = kFirstPage;
        for (const Page& p : pages_) size = std::max(size, std::min(p.size * 2, kFullPage));
        while (size < std::max(w, h)) size *= 2;
        Page made;
        if (!createPage(made, size)) return false;
        pages_.push_back(std::move(made));
        page = &pages_.back();
    }
    page->depth = depth;
    page->lastUse = device_->frameNumber();
    Layer layer;
    layer.x = page->x;
    layer.y = page->y;
    page->x += w;
    page->row = std::max(page->row, h);
    const float size = static_cast<float>(page->size);
    out.texture = page->uiTexture;
    out.uv[0] = static_cast<float>(layer.x) / size;
    out.uv[1] = static_cast<float>(layer.y) / size;
    out.uv[2] = static_cast<float>(layer.x + draw.width) / size;
    out.uv[3] = static_cast<float>(layer.y + draw.height) / size;
    layer.image = image;
    layer.srgbImage = srgbImage;
    layer.draw = std::move(draw);
    page->layers.push_back(std::move(layer));
    return true;
}

void UiTexturePass::drawLayers(rhi::CommandList& cmd, uint32_t frameIndex) {
    if (!device_ || frameIndex >= rhi::Device::kFramesInFlight) return;
    std::vector<Page*> order;
    for (Page& p : pages_)
        if (!p.layers.empty()) order.push_back(&p);
    if (order.empty()) return;
    std::stable_sort(order.begin(), order.end(), [](const Page* a, const Page* b) { return a->depth < b->depth; });
    rhi::Device& d = *device_;
    FrameData& f = frameData(frameIndex);
    rhi::ScopedLabel label(cmd, "UI masks");
    for (Page* page : order) {
        page->lastUse = d.frameNumber();
        std::vector<Prepared> prepared;
        std::vector<uint32_t> firstPoint;
        for (const Layer& l : page->layers) {
            prepared.push_back(prepare(cmd, f, l.draw.content));
            // the corners of polygons, in the layer's pixels (the buffer is there also without any)
            static_assert(sizeof(std::array<float, 2>) == 8);
            const uint64_t bytes = l.draw.mask.points.size() * 8;
            firstPoint.push_back(static_cast<uint32_t>(f.pointUsed / 8));
            if (!grow(f.points, f.pointBytes, f.pointUsed + bytes, rhi::buffer_usage::Storage, "UI masks: points")) return;
            if (bytes) {
                std::memcpy(static_cast<uint8_t*>(d.mapped(f.points)) + f.pointUsed, l.draw.mask.points.data(), static_cast<size_t>(bytes));
                d.flush(f.points, f.pointUsed, bytes);
                f.pointUsed += bytes;
            }
        }
        auto pass = [&](rhi::Texture texture, rhi::TextureView view, const auto& draws) {
            rhi::imageBarrier(cmd, texture, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::ColorAttachment, rhi::stage::FragmentShader, 0,
                              rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite);
            rhi::RenderingInfo ri;
            ri.width = ri.height = page->size;
            ri.colorCount = 1;
            ri.colors[0].view = view;
            ri.colors[0].load = rhi::LoadOp::Clear;
            ri.colors[0].store = rhi::StoreOp::Store;
            ri.colorFormats[0] = kPictureFormat;
            cmd.beginRendering(ri);
            draws();
            cmd.endRendering();
            rhi::imageBarrier(cmd, texture, rhi::aspect::Color, rhi::Layout::ColorAttachment, rhi::Layout::ShaderReadOnly, rhi::stage::ColorAttachmentOutput,
                              rhi::access::ColorAttachmentWrite, rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
        };
        pass(page->content, page->contentView, [&] {
            for (size_t k = 0; k < page->layers.size(); ++k) {
                const Layer& l = page->layers[k];
                drawTriangles(cmd, f, l.draw.content, prepared[k], l.x, l.y, l.draw.width, l.draw.height, page->size, page->size);
            }
        });
        pass(page->result, page->resultView, [&] {
            const float size = static_cast<float>(page->size);
            cmd.setViewport({0, 0, size, size, 0, 1});
            cmd.setScissor({0, 0, page->size, page->size});
            cmd.bindPipeline(rhi::BindPoint::Graphics, maskPipeline_);
            for (size_t k = 0; k < page->layers.size(); ++k) {
                const Layer& l = page->layers[k];
                const UiMask& m = l.draw.mask;
                const rhi::ResourceSet set = allocateSet(f, maskSetLayout_);
                if (!set) break;
                const rhi::ResourceWrite writes[3] = {
                    rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, page->contentView, rhi::Layout::ShaderReadOnly, sampler_),
                    rhi::textureWrite(1, rhi::ResourceType::CombinedTextureSampler, l.image ? l.image : whiteView_, rhi::Layout::ShaderReadOnly, imageSampler_),
                    rhi::bufferWrite(2, rhi::ResourceType::StorageBuffer, f.points)};
                d.updateSet(set, writes);
                cmd.bindSets(rhi::BindPoint::Graphics, maskLayout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
                const float x = static_cast<float>(l.x), y = static_cast<float>(l.y);
                MaskPush push{};
                push.region[0] = x / size * 2.0f - 1.0f;
                push.region[1] = y / size * 2.0f - 1.0f;
                push.region[2] = (x + static_cast<float>(l.draw.width)) / size * 2.0f - 1.0f;
                push.region[3] = (y + static_cast<float>(l.draw.height)) / size * 2.0f - 1.0f;
                push.page[0] = x;
                push.page[1] = y;
                push.page[2] = push.page[3] = 1.0f / size;
                for (int c = 0; c < 4; ++c) push.rect[c] = m.rect[c];
                for (int c = 0; c < 4; ++c) push.imageUv[c] = m.imageUv[c];
                push.shape[0] = static_cast<float>(m.kind);
                push.shape[1] = m.radius;
                push.shape[2] = m.feather;
                push.shape[3] = static_cast<float>(firstPoint[k]);
                push.flags[0] = static_cast<float>(m.points.size());
                push.flags[1] = m.luminance ? 1.0f : 0.0f;
                push.flags[2] = m.invert ? 1.0f : 0.0f;
                push.flags[3] = l.srgbImage ? 1.0f : 0.0f;
                cmd.pushConstants(maskLayout_, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, 0, sizeof push, &push);
                cmd.draw(6, 1, 0, 0);
            }
        });
        page->layers.clear();  // drawn (its places stay taken until the next UI frame)
    }
}

void UiTexturePass::endFrame() {
    if (!device_) return;
    const uint64_t now = device_->frameNumber();
    for (auto it = pictures_.begin(); it != pictures_.end();) {
        if (now > it->second.lastUse + kForgetAfter) {
            destroyPicture(it->second);
            it = pictures_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = pages_.begin(); it != pages_.end();) {
        if (now > it->lastUse + kForgetAfter) {
            destroyPage(*it);
            it = pages_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = images_.begin(); it != images_.end();) {
        if (now > it->second.lastUse + kForgetAfter) {
            if (it->second.view) device_->destroyView(it->second.view);
            if (it->second.image) device_->destroyTexture(it->second.image);
            it = images_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace me::render
