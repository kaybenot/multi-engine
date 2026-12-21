// UI triangles into RGBA8 pictures (UiTexturePass.h): shaders/uitexture.slang.
#include "UiTexturePass.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me::render {

namespace {

constexpr rhi::Format kPictureFormat = rhi::Format::RGBA8Unorm;  // the bytes the UI writes on the screen too
constexpr uint32_t kSetsPerFrame = 256;                          // textures per frame (each draw's own set)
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

    const std::string suffix = rhi::shaderFileSuffix(device.caps());
    const std::vector<uint32_t> vsCode = readWords(shaderDirectory + "/uitexture.vsUi" + suffix);
    const std::vector<uint32_t> psCode = readWords(shaderDirectory + "/uitexture.psUi" + suffix);
    if (vsCode.empty() || psCode.empty()) {
        if (error) *error = "missing shader uitexture (vsUi / psUi)";
        shutdown();
        return false;
    }
    const rhi::ShaderModule vs = device.createShader({vsCode, {}}, "uitexture.vsUi");
    const rhi::ShaderModule ps = device.createShader({psCode, {}}, "uitexture.psUi");
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pd;
        pd.vertex = vs;
        pd.vertexEntry = "vsUi";
        pd.fragment = ps;
        pd.fragmentEntry = "psUi";
        pd.layout = layout_;
        const rhi::VertexBufferLayout buffer{0, sizeof(UiVertex), rhi::VertexRate::Vertex};
        const rhi::VertexAttribute attributes[3] = {{0, 0, rhi::Format::RG32Float, 0}, {1, 0, rhi::Format::RG32Float, 8}, {2, 0, rhi::Format::RGBA8Unorm, 16}};
        pd.vertexBuffers = std::span<const rhi::VertexBufferLayout>(&buffer, 1);
        pd.vertexAttributes = attributes;
        pd.cull = rhi::CullMode::None;
        // straight alpha "over", like ImGui on the screen; alpha accumulates so the picture is transparent where nothing is
        rhi::BlendState blend;
        blend.enable = true;
        blend.srcColor = rhi::BlendFactor::SrcAlpha;
        blend.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
        blend.srcAlpha = rhi::BlendFactor::One;
        blend.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;
        pd.blend = std::span<const rhi::BlendState>(&blend, 1);
        const rhi::Format format = kPictureFormat;
        pd.colorFormats = std::span<const rhi::Format>(&format, 1);
        pd.name = "UI texture";
        pipeline_ = device.createGraphicsPipeline(pd);
    }
    if (vs) device.destroyShader(vs);
    if (ps) device.destroyShader(ps);
    if (!pipeline_) {
        if (error) *error = "cannot create the UI texture pipeline";
        shutdown();
        return false;
    }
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
    for (FrameData& f : frames_) {
        if (f.vertices) d.destroyBuffer(f.vertices);
        if (f.indices) d.destroyBuffer(f.indices);
        if (f.pool) d.destroySetPool(f.pool);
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
    if (sampler_) d.destroySampler(sampler_);
    pipeline_ = {};
    layout_ = {};
    setLayout_ = {};
    sampler_ = {};
    device_ = nullptr;
}

bool UiTexturePass::reserve(FrameData& f, uint64_t vertexBytes, uint64_t indexBytes) {
    rhi::Device& d = *device_;
    auto grow = [&](rhi::Buffer& buffer, uint64_t& capacity, uint64_t needed, rhi::BufferUsage usage, const char* name) {
        if (needed <= capacity && buffer) return true;
        // the old buffer may still be read by this frame's earlier draws: keep its contents by copying on the CPU
        uint64_t size = std::max<uint64_t>(capacity * 2, 64 * 1024);
        while (size < needed) size *= 2;
        rhi::Buffer bigger = d.createBuffer({size, usage, rhi::Memory::Upload, name});
        if (!bigger) return false;
        if (buffer) {
            std::memcpy(d.mapped(bigger), d.mapped(buffer), static_cast<size_t>(capacity));
            d.destroyBuffer(buffer);  // deferred: draws recorded with it still run
        }
        buffer = bigger;
        capacity = size;
        return true;
    };
    return grow(f.vertices, f.vertexBytes, vertexBytes, rhi::buffer_usage::Vertex, "UI texture: vertices") &&
           grow(f.indices, f.indexBytes, indexBytes, rhi::buffer_usage::Index, "UI texture: indices");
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

rhi::Texture UiTexturePass::record(rhi::CommandList& cmd, uint32_t frameIndex, const UiTextureDraw& draw, uint32_t width, uint32_t height) {
    if (!device_ || frameIndex >= rhi::Device::kFramesInFlight || width == 0 || height == 0) return {};
    rhi::Device& d = *device_;
    FrameData& f = frames_[frameIndex];
    if (f.frame != d.frameNumber()) {  // the slot's previous frame is done: reuse its buffers and sets
        f.frame = d.frameNumber();
        f.vertexUsed = f.indexUsed = 0;
        for (rhi::Buffer b : f.staging) d.destroyBuffer(b);
        f.staging.clear();
        if (!f.pool) {
            const rhi::PoolSize size{rhi::ResourceType::CombinedTextureSampler, kSetsPerFrame};
            f.pool = d.createSetPool(kSetsPerFrame, std::span<const rhi::PoolSize>(&size, 1));
        } else {
            d.resetSetPool(f.pool);
        }
    }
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

    // geometry into this frame's buffers
    const uint64_t vBytes = draw.vertices.size() * sizeof(UiVertex), iBytes = draw.indices.size() * sizeof(uint32_t);
    const bool geometry = !draw.vertices.empty() && !draw.indices.empty() && reserve(f, f.vertexUsed + vBytes, f.indexUsed + iBytes);
    const uint64_t vOffset = f.vertexUsed, iOffset = f.indexUsed;
    if (geometry) {
        std::memcpy(static_cast<uint8_t*>(d.mapped(f.vertices)) + vOffset, draw.vertices.data(), static_cast<size_t>(vBytes));
        std::memcpy(static_cast<uint8_t*>(d.mapped(f.indices)) + iOffset, draw.indices.data(), static_cast<size_t>(iBytes));
        d.flush(f.vertices, vOffset, vBytes);
        d.flush(f.indices, iOffset, iBytes);
        f.vertexUsed += (vBytes + 255) & ~uint64_t{255};
        f.indexUsed += (iBytes + 255) & ~uint64_t{255};
    }
    // textures (CPU images are uploaded before the pass begins)
    std::vector<rhi::TextureView> views(draw.commands.size());
    for (size_t k = 0; k < draw.commands.size(); ++k) {
        const UiDrawCommand& c = draw.commands[k];
        views[k] = c.texture                                                              ? c.texture
                   : c.image >= 0 && static_cast<size_t>(c.image) < draw.images.size() ? imageView(cmd, f, draw.images[static_cast<size_t>(c.image)])
                                                                                          : whiteView_;
    }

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
    if (geometry) {
        cmd.setViewport({0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1});
        cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline_);
        cmd.bindVertexBuffer(0, f.vertices, vOffset);
        cmd.bindIndexBuffer(f.indices, iOffset, rhi::IndexType::Uint32);
        const UiPush push{{2.0f / static_cast<float>(width), 2.0f / static_cast<float>(height), -1.0f, -1.0f}};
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
            cmd.setScissor({static_cast<int32_t>(x0), static_cast<int32_t>(y0), static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)});
            if (views[k] != bound) {
                const rhi::ResourceSet set = d.allocateSet(f.pool, setLayout_);
                if (!set) break;  // more textures than a frame's sets: the rest is not drawn
                const rhi::ResourceWrite w = rhi::textureWrite(0, rhi::ResourceType::CombinedTextureSampler, views[k], rhi::Layout::ShaderReadOnly, sampler_);
                d.updateSet(set, std::span<const rhi::ResourceWrite>(&w, 1));
                cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
                bound = views[k];
            }
            cmd.drawIndexed(c.indexCount, 1, c.firstIndex, 0, 0);
        }
    }
    cmd.endRendering();
    rhi::imageBarrier(cmd, p.image, rhi::aspect::Color, rhi::Layout::ColorAttachment, rhi::Layout::TransferSrc, rhi::stage::ColorAttachmentOutput,
                      rhi::access::ColorAttachmentWrite, rhi::stage::AllTransfer, rhi::access::TransferRead);
    return p.image;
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
