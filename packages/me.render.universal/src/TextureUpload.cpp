#include "me/render/TextureUpload.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "me/core/Log.h"
#include "me/rhi/CommandList.h"

namespace me::render {

rhi::Format gpuTextureFormat(TextureFormat format, bool srgb) {
    switch (format) {
        case TextureFormat::RGBA8: return srgb ? rhi::Format::RGBA8Srgb : rhi::Format::RGBA8Unorm;
        case TextureFormat::RGBA16F: return rhi::Format::RGBA16Float;
        case TextureFormat::RGB9E5: return rhi::Format::RGB9E5Float;
        case TextureFormat::BC1: return srgb ? rhi::Format::BC1Srgb : rhi::Format::BC1Unorm;
        case TextureFormat::BC5: return rhi::Format::BC5Unorm;
        case TextureFormat::BC6H: return rhi::Format::BC6HUfloat;
        case TextureFormat::BC7: return srgb ? rhi::Format::BC7Srgb : rhi::Format::BC7Unorm;
    }
    return rhi::Format::Undefined;
}

BlockSupport deviceBlockSupport(const rhi::Caps& caps) {
    if (!caps.textureCompressionBC) return BlockSupport::None;
    return caps.compressedSizesInBlocks ? BlockSupport::Multiples : BlockSupport::Any;
}

rhi::Texture createTexture(rhi::Device& device, const TextureData& data, const char* name, rhi::TextureUsage usage) {
    if (!blocksUsable(data, deviceBlockSupport(device.caps()))) {
        TextureData plain = data;
        return decompressTexture(plain) ? createTexture(device, plain, name, usage) : rhi::Texture{};
    }
    auto fail = [&](const char* why) {
        logError("{}: {} ({}x{}, {} layers, {})", name, why, data.width, data.height, data.layers, textureFormatName(data.format));
        return rhi::Texture{};
    };
    rhi::TextureDesc td;
    td.type = data.cube ? rhi::TextureType::Cube : rhi::TextureType::Tex2D;
    td.format = gpuTextureFormat(data.format, data.srgb);
    td.width = data.width;
    td.height = data.height;
    td.layers = data.layers;
    td.mips = static_cast<uint32_t>(data.mips.size());
    td.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst | usage;
    td.name = name;
    if (!td.mips || !td.width || !td.height || !td.layers || td.format == rhi::Format::Undefined) return fail("no texture data");

    std::vector<rhi::BufferTextureCopy> copies;
    uint64_t total = 0;
    for (uint32_t i = 0; i < td.mips; ++i) {
        rhi::BufferTextureCopy c;
        c.bufferOffset = total;
        c.texture.mip = i;
        c.texture.layerCount = td.layers;
        c.texture.width = std::max(1u, td.width >> i);
        c.texture.height = std::max(1u, td.height >> i);
        if (data.mips[i].size() != textureLevelBytes(data.format, c.texture.width, c.texture.height) * td.layers)
            return fail("the texture's data does not match its size");
        copies.push_back(c);
        total += data.mips[i].size();
    }
    const rhi::Buffer staging = device.createBuffer({total, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "Upload staging"});
    auto* mapped = staging ? static_cast<uint8_t*>(device.mapped(staging)) : nullptr;
    const rhi::Texture texture = mapped ? device.createTexture(td) : rhi::Texture{};
    if (!texture) {
        if (staging) device.destroyBuffer(staging);
        return fail("texture upload failed");
    }
    for (uint32_t i = 0; i < td.mips; ++i) std::memcpy(mapped + copies[i].bufferOffset, data.mips[i].data(), data.mips[i].size());
    device.flush(staging, 0, total);
    device.submitAsync([&](rhi::CommandList& cmd) {  // (what reads the texture is submitted after it)
        rhi::TextureBarrier b;
        b.texture = texture;
        b.srcStages = rhi::stage::None;
        b.dstStages = rhi::stage::AllTransfer;
        b.dstAccess = rhi::access::TransferWrite;
        b.oldLayout = rhi::Layout::Undefined;
        b.newLayout = rhi::Layout::TransferDst;
        b.mipCount = td.mips;
        b.layerCount = td.layers;
        cmd.barrier(b);
        cmd.copyBufferToTexture(staging, texture, rhi::Layout::TransferDst, copies);
        b.srcStages = rhi::stage::AllTransfer;
        b.srcAccess = rhi::access::TransferWrite;
        b.dstStages = rhi::stage::FragmentShader | rhi::stage::VertexShader | rhi::stage::ComputeShader;
        b.dstAccess = rhi::access::ShaderSampledRead;
        b.oldLayout = rhi::Layout::TransferDst;
        b.newLayout = rhi::Layout::ShaderReadOnly;
        cmd.barrier(b);
    });
    device.destroyBuffer(staging);
    return texture;
}

}  // namespace me::render
