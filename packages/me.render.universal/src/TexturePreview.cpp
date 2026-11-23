// Texture preview of debugging tools (me/render/TexturePreview.h): shaders/debugview.slang.
#include "me/render/TexturePreview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

#include "me/core/Log.h"

namespace me::render {

namespace {

struct ViewPush {
    float range[4];
    float channels[4];
    uint32_t select[4];
    uint32_t flags[4];
    int32_t probe[4];
    float grid[4];
};
static_assert(sizeof(ViewPush) == 96);

enum Kind { kArray = 0, kArrayUint = 1, kVolume = 2, kMultisampled = 3, kDifference = 4 };

std::vector<uint32_t> readWords(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return {};
    const std::streamsize size = f.tellg();
    std::vector<uint32_t> words((static_cast<size_t>(size) + 3) / 4, 0u);
    f.seekg(0);
    f.read(reinterpret_cast<char*>(words.data()), size);
    return words;
}

bool isUint(rhi::Format f) { return f == rhi::Format::R8Uint || f == rhi::Format::R32Uint; }

float halfToFloat(uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1F, mant = h & 0x3FF, bits;
    if (exp == 0) {
        if (!mant) bits = sign;
        else {
            exp = 113;
            while (!(mant & 0x400)) {
                mant <<= 1;
                --exp;
            }
            bits = sign | (exp << 23) | ((mant & 0x3FF) << 13);
        }
    } else if (exp == 31) bits = sign | 0x7F800000u | (mant << 13);
    else bits = sign | ((exp + 112) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// unsigned float with `mant` mantissa bits and 5 exponent bits (R11G11B10)
float smallFloat(uint32_t v, int mant) {
    const uint32_t e = (v >> mant) & 0x1F, m = v & ((1u << mant) - 1);
    if (e == 0) return std::ldexp(static_cast<float>(m), -14 - mant);
    if (e == 31) return m ? NAN : INFINITY;
    return std::ldexp(1.0f + static_cast<float>(m) / static_cast<float>(1u << mant), static_cast<int>(e) - 15);
}

}  // namespace

bool decodeTexel(rhi::Format format, const uint8_t* p, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    using F = rhi::Format;
    switch (format) {
        case F::R8Unorm: out[0] = p[0] / 255.0f; return true;
        case F::R8Uint: out[0] = p[0]; return true;
        case F::RG8Unorm: out[0] = p[0] / 255.0f; out[1] = p[1] / 255.0f; return true;
        case F::RGBA8Unorm:
            for (int i = 0; i < 4; ++i) out[i] = p[i] / 255.0f;
            return true;
        case F::RGBA8Srgb:
            for (int i = 0; i < 3; ++i) out[i] = srgbToLinear(p[i] / 255.0f);
            out[3] = p[3] / 255.0f;
            return true;
        case F::BGRA8Unorm:
            out[0] = p[2] / 255.0f;
            out[1] = p[1] / 255.0f;
            out[2] = p[0] / 255.0f;
            out[3] = p[3] / 255.0f;
            return true;
        case F::BGRA8Srgb:
            out[0] = srgbToLinear(p[2] / 255.0f);
            out[1] = srgbToLinear(p[1] / 255.0f);
            out[2] = srgbToLinear(p[0] / 255.0f);
            out[3] = p[3] / 255.0f;
            return true;
        case F::RGB10A2Unorm: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = (v & 1023) / 1023.0f;
            out[1] = ((v >> 10) & 1023) / 1023.0f;
            out[2] = ((v >> 20) & 1023) / 1023.0f;
            out[3] = (v >> 30) / 3.0f;
            return true;
        }
        case F::RG11B10Float: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = smallFloat(v & 0x7FF, 6);
            out[1] = smallFloat((v >> 11) & 0x7FF, 6);
            out[2] = smallFloat(v >> 22, 5);
            return true;
        }
        case F::R16Float:
        case F::RG16Float:
        case F::RGBA16Float: {
            const int n = format == F::R16Float ? 1 : format == F::RG16Float ? 2 : 4;
            for (int i = 0; i < n; ++i) {
                uint16_t h;
                std::memcpy(&h, p + i * 2, 2);
                out[i] = halfToFloat(h);
            }
            return true;
        }
        case F::R32Float:
        case F::RG32Float:
        case F::RGB32Float:
        case F::RGBA32Float:
        case F::D32Float:
        case F::D32FloatS8Uint: {
            const int n = format == F::RG32Float ? 2 : format == F::RGB32Float ? 3 : format == F::RGBA32Float ? 4 : 1;
            std::memcpy(out, p, static_cast<size_t>(n) * 4);
            return true;
        }
        case F::R32Uint: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = static_cast<float>(v);
            return true;
        }
        case F::D16Unorm:
        case F::D16UnormS8Uint: {
            uint16_t v;
            std::memcpy(&v, p, 2);
            out[0] = v / 65535.0f;
            return true;
        }
        case F::X8D24Unorm:
        case F::D24UnormS8Uint: {
            uint32_t v;
            std::memcpy(&v, p, 4);
            out[0] = (v & 0xFFFFFF) / 16777215.0f;
            return true;
        }
        default: return false;
    }
}

bool TexturePreview::init(rhi::Device& device, const std::string& shaderDirectory, std::string* error) {
    device_ = &device;
    const rhi::ResourceBinding bindings[7] = {
        {0, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}}, {1, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}},
        {2, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}}, {3, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}},
        {4, rhi::ResourceType::StorageTexture, 1, rhi::shader_stage::Compute, {}}, {5, rhi::ResourceType::StorageBuffer, 1, rhi::shader_stage::Compute, {}},
        {6, rhi::ResourceType::SampledTexture, 1, rhi::shader_stage::Compute, {}},
    };
    setLayout_ = device.createSetLayout(bindings, "Texture preview");
    const rhi::PushConstantRange push{rhi::shader_stage::Compute, 0, sizeof(ViewPush)};
    rhi::PipelineLayoutDesc pl;
    pl.sets = std::span<const rhi::ResourceSetLayout>(&setLayout_, 1);
    pl.pushConstants = std::span<const rhi::PushConstantRange>(&push, 1);
    pl.name = "Texture preview";
    layout_ = device.createPipelineLayout(pl);
    const char* entries[5] = {"csViewArray", "csViewArrayUint", "csView3D", "csViewMS", "csDiffArray"};
    for (int i = 0; i < 5; ++i) {
        const std::string file = std::string("debugview.") + entries[i];
        const std::vector<uint32_t> words = readWords(shaderDirectory + "/" + file + rhi::shaderFileSuffix(device.caps()));
        if (words.empty()) {
            if (error) *error = "missing shader " + file;
            shutdown();
            return false;
        }
        const rhi::ShaderModule m = device.createShader({words, {}}, file.c_str());
        rhi::ComputePipelineDesc cd;
        cd.shader = m;
        cd.entry = entries[i];
        cd.layout = layout_;
        cd.name = entries[i];
        pipelines_[i] = m ? device.createComputePipeline(cd) : rhi::Pipeline{};
        device.destroyShader(m);
        if (!pipelines_[i]) {
            if (error) *error = "cannot create the pipeline of " + file;
            shutdown();
            return false;
        }
    }
    probe_ = device.createBuffer({16, rhi::buffer_usage::Storage | rhi::buffer_usage::TransferSrc | rhi::buffer_usage::TransferDst, rhi::Memory::GpuOnly,
                                  "Texture preview: probe"});
    for (rhi::Buffer& b : readback_) b = device.createBuffer({16, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Texture preview: probe readback"});
    return probe_ && readback_[0] && readback_[1];
}

void TexturePreview::shutdown() {
    if (!device_) return;
    rhi::Device& d = *device_;
    forgetAll();
    for (rhi::Pipeline& p : pipelines_)
        if (p) d.destroyPipeline(p), p = {};
    for (rhi::ResourceSetPool& p : pools_)
        if (p) d.destroySetPool(p), p = {};
    if (outView_) d.destroyView(outView_);
    if (out_) d.destroyTexture(out_);
    outView_ = {};
    out_ = {};
    outWidth_ = outHeight_ = 0;
    if (probe_) d.destroyBuffer(probe_);
    for (rhi::Buffer& b : readback_)
        if (b) d.destroyBuffer(b), b = {};
    probe_ = {};
    if (layout_) d.destroyPipelineLayout(layout_);
    if (setLayout_) d.destroySetLayout(setLayout_);
    layout_ = {};
    setLayout_ = {};
    device_ = nullptr;
}

rhi::TextureView TexturePreview::sourceView(rhi::Texture texture, const rhi::TextureDesc& desc, int kind) {
    const ViewKey key{texture.value, kind};
    if (auto it = views_.find(key); it != views_.end()) return it->second;
    rhi::ViewDesc vd;
    vd.type = kind == kVolume ? rhi::ViewType::Tex3D : kind == kMultisampled ? rhi::ViewType::Tex2D : rhi::ViewType::Tex2DArray;
    vd.aspect = rhi::isDepthFormat(desc.format) ? rhi::aspect::Depth : rhi::aspect::Color;
    if (kind == kMultisampled) vd.layerCount = 1;
    const rhi::TextureView v = device_->createView(texture, vd);
    views_[key] = v;
    return v;
}

void TexturePreview::forget(rhi::Texture texture) {
    for (auto it = views_.begin(); it != views_.end();) {
        if (it->first.texture == texture.value) {
            if (it->second) device_->destroyView(it->second);
            it = views_.erase(it);
        } else {
            ++it;
        }
    }
}

void TexturePreview::forgetAll() {
    if (device_)
        for (auto& [_, v] : views_)
            if (v) device_->destroyView(v);
    views_.clear();
}

bool TexturePreview::probe(float out[4]) const {
    if (!probeValid_) return false;
    std::memcpy(out, probeValue_, sizeof probeValue_);
    return true;
}

rhi::TextureView TexturePreview::record(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture texture, const rhi::TextureDesc& desc, const Params& p) {
    return recordImpl(cmd, frameIndex, texture, desc, {}, p);
}

rhi::TextureView TexturePreview::recordDifference(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture a, const rhi::TextureDesc& descA, rhi::Texture b,
                                                  const rhi::TextureDesc& descB, const Params& p) {
    // only plain 2D (array) textures of the same size and format
    if (descA.width != descB.width || descA.height != descB.height || descA.format != descB.format || descA.samples > 1 || descB.samples > 1 ||
        descA.type == rhi::TextureType::Tex3D || isUint(descA.format))
        return {};
    return recordImpl(cmd, frameIndex, a, descA, b, p);
}

rhi::TextureView TexturePreview::recordImpl(rhi::CommandList& cmd, uint32_t frameIndex, rhi::Texture texture, const rhi::TextureDesc& desc, rhi::Texture other,
                                            const Params& p) {
    if (!device_ || !texture || frameIndex >= rhi::Device::kFramesInFlight) return {};
    rhi::Device& d = *device_;
    // this frame slot's previous probe is complete: keep its value
    if (probeFrame_[frameIndex] && probeFrame_[frameIndex] <= d.frameNumber()) {
        d.invalidate(readback_[frameIndex], 0, 16);
        if (const void* m = d.mapped(readback_[frameIndex])) {
            std::memcpy(probeValue_, m, 16);
            probeValid_ = true;
        }
        probeFrame_[frameIndex] = 0;
    }
    // the slot's sets: reset once per frame
    if (!pools_[frameIndex]) {
        const rhi::PoolSize sizes[3] = {{rhi::ResourceType::SampledTexture, 64 * 5}, {rhi::ResourceType::StorageTexture, 64}, {rhi::ResourceType::StorageBuffer, 64}};
        pools_[frameIndex] = d.createSetPool(64, sizes);
    }
    if (poolFrame_[frameIndex] != d.frameNumber() + 1) {
        d.resetSetPool(pools_[frameIndex]);
        poolFrame_[frameIndex] = d.frameNumber() + 1;
    }
    const uint32_t mips = std::max(desc.mips, 1u);
    const uint32_t mip = std::min(p.mip, mips - 1);
    const uint32_t srcW = std::max(1u, desc.width >> mip), srcH = std::max(1u, desc.height >> mip);
    uint32_t w = p.width ? p.width : srcW, h = p.height ? p.height : srcH;
    const float fit = std::min(1.0f, 2048.0f / static_cast<float>(std::max(w, h)));
    w = std::max(1u, static_cast<uint32_t>(static_cast<float>(w) * fit));
    h = std::max(1u, static_cast<uint32_t>(static_cast<float>(h) * fit));
    if (!out_ || w != outWidth_ || h != outHeight_) {
        if (outView_) d.destroyView(outView_);
        if (out_) d.destroyTexture(out_);
        rhi::TextureDesc td;
        td.format = rhi::Format::RGBA8Unorm;
        td.width = w;
        td.height = h;
        td.usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc;
        td.name = "Texture preview";
        out_ = d.createTexture(td);
        outView_ = out_ ? d.createView(out_, rhi::ViewDesc{}) : rhi::TextureView{};
        outWidth_ = w;
        outHeight_ = h;
        if (!outView_) return {};
    }
    const int kind = other                                 ? kDifference
                     : desc.type == rhi::TextureType::Tex3D ? kVolume
                     : desc.samples > 1                     ? kMultisampled
                     : isUint(desc.format)                  ? kArrayUint
                                                            : kArray;
    const rhi::TextureView src = sourceView(texture, desc, kind == kDifference ? kArray : kind);
    const rhi::TextureView src2 = other ? sourceView(other, desc, kArray) : rhi::TextureView{};
    const rhi::ResourceSet set = d.allocateSet(pools_[frameIndex], setLayout_);
    if (!src || !set || (other && !src2)) return {};
    const rhi::ResourceWrite writes[4] = {
        rhi::textureWrite(static_cast<uint32_t>(kind == kDifference ? kArray : kind), rhi::ResourceType::SampledTexture, src),
        rhi::textureWrite(4, rhi::ResourceType::StorageTexture, outView_, rhi::Layout::General),
        rhi::bufferWrite(5, rhi::ResourceType::StorageBuffer, probe_),
        rhi::textureWrite(6, rhi::ResourceType::SampledTexture, src2),
    };
    d.updateSet(set, std::span<const rhi::ResourceWrite>(writes, other ? 4 : 3));

    ViewPush push{};
    push.range[0] = p.min;
    push.range[1] = p.max;
    push.range[2] = p.exposure;
    push.range[3] = p.motionScale;
    for (int i = 0; i < 4; ++i) push.channels[i] = p.channels[i] ? 1.0f : 0.0f;
    const uint32_t layers = desc.type == rhi::TextureType::Tex3D ? std::max(1u, desc.depth >> mip) : std::max(desc.layers, 1u);
    push.select[0] = mip;
    push.select[1] = std::min(p.layer, layers - 1);
    push.select[2] = p.sample == UINT32_MAX ? 0xFFFFu : p.sample;
    push.select[3] = static_cast<uint32_t>(p.mode);
    push.flags[0] = w;
    push.flags[1] = h;
    push.flags[2] = (p.srgb ? 1u : 0u) | (rhi::isDepthFormat(desc.format) ? 2u : 0u);
    push.flags[3] = std::max(desc.samples, 1u);
    const bool probing = p.probeX >= 0 && p.probeY >= 0;
    push.probe[0] = p.probeX;
    push.probe[1] = p.probeY;
    push.probe[2] = probing ? 1 : 0;
    push.grid[0] = static_cast<float>(p.tileSize);
    push.grid[1] = 0.6f;

    rhi::TextureBarrier toGeneral;
    toGeneral.texture = out_;
    toGeneral.oldLayout = rhi::Layout::Undefined;
    toGeneral.newLayout = rhi::Layout::General;
    toGeneral.srcStages = rhi::stage::FragmentShader;
    toGeneral.dstStages = rhi::stage::ComputeShader;
    toGeneral.dstAccess = rhi::access::ShaderStorageWrite;
    cmd.barrier(toGeneral);
    cmd.bindPipeline(rhi::BindPoint::Compute, pipelines_[kind]);
    cmd.bindSets(rhi::BindPoint::Compute, layout_, 0, std::span<const rhi::ResourceSet>(&set, 1));
    cmd.pushConstants(layout_, rhi::shader_stage::Compute, 0, sizeof push, &push);
    cmd.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    rhi::TextureBarrier toRead = toGeneral;
    toRead.oldLayout = rhi::Layout::General;
    toRead.newLayout = rhi::Layout::ShaderReadOnly;
    toRead.srcStages = rhi::stage::ComputeShader;
    toRead.srcAccess = rhi::access::ShaderStorageWrite;
    toRead.dstStages = rhi::stage::FragmentShader;
    toRead.dstAccess = rhi::access::ShaderSampledRead;
    cmd.barrier(toRead);
    if (probing) {
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::ComputeShader, rhi::access::ShaderStorageWrite, rhi::stage::Copy, rhi::access::TransferRead});
        cmd.copyBuffer(probe_, readback_[frameIndex], rhi::BufferCopy{0, 0, 16});
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
        probeFrame_[frameIndex] = d.frameNumber() + 1;
    }
    return outView_;
}

}  // namespace me::render
