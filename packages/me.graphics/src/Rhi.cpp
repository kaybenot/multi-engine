// What every backend shares: names and format properties.
#include "me/rhi/Rhi.h"

#include "me/rhi/CommandList.h"

namespace me::rhi {

const char* backendName(Backend b) { return b == Backend::Vulkan ? "Vulkan" : "WebGPU"; }
const char* tierName(Tier t) { return t == Tier::Full ? "Full" : "Compat"; }

bool isDepthFormat(Format f) {
    switch (f) {
        case Format::D16Unorm:
        case Format::X8D24Unorm:
        case Format::D32Float:
        case Format::D16UnormS8Uint:
        case Format::D24UnormS8Uint:
        case Format::D32FloatS8Uint: return true;
        default: return false;
    }
}

bool hasStencil(Format f) { return f == Format::D16UnormS8Uint || f == Format::D24UnormS8Uint || f == Format::D32FloatS8Uint; }

Aspect aspectOf(Format f) {
    if (!isDepthFormat(f)) return aspect::Color;
    return hasStencil(f) ? aspect::Depth | aspect::Stencil : aspect::Depth;
}

uint32_t bytesPerPixel(Format f) {
    switch (f) {
        case Format::R8Unorm:
        case Format::R8Uint: return 1;
        case Format::RG8Unorm:
        case Format::R16Float:
        case Format::D16Unorm: return 2;
        case Format::RGBA16Float:
        case Format::RG32Float: return 8;
        case Format::RGB32Float: return 12;
        case Format::RGBA32Float: return 16;
        default: return 4;
    }
}

uint64_t textureBytes(const TextureDesc& desc) {
    uint64_t total = 0;
    for (uint32_t m = 0; m < std::max(desc.mips, 1u); ++m) {
        const uint64_t w = std::max(desc.width >> m, 1u), h = std::max(desc.height >> m, 1u);
        const uint64_t d = desc.type == TextureType::Tex3D ? std::max(desc.depth >> m, 1u) : 1u;
        total += w * h * d;
    }
    return total * std::max(desc.layers, 1u) * std::max(desc.samples, 1u) * bytesPerPixel(desc.format);
}

std::vector<uint8_t> readTexture(Device& device, Texture texture, uint32_t width, uint32_t height, Layout layout, Stages stages) {
    std::vector<uint8_t> out;
    const uint64_t bytes = uint64_t{width} * height * 4;
    const Buffer buffer = device.createBuffer({bytes, buffer_usage::TransferDst, Memory::Readback, "readTexture"});
    if (!buffer) return out;
    device.waitIdle();
    device.immediate([&](CommandList& cmd) {
        imageBarrier(cmd, texture, aspect::Color, layout, Layout::TransferSrc, stage::AllCommands, access::MemoryWrite, stage::Copy,
                     access::TransferRead);
        BufferTextureCopy copy;
        copy.texture.width = width;
        copy.texture.height = height;
        cmd.copyTextureToBuffer(texture, Layout::TransferSrc, buffer, std::span<const BufferTextureCopy>(&copy, 1));
        imageBarrier(cmd, texture, aspect::Color, Layout::TransferSrc, layout, stage::Copy, 0, stages, access::ShaderSampledRead);
    });
    device.invalidate(buffer, 0, bytes);
    const auto* p = static_cast<const uint8_t*>(device.mapped(buffer));
    if (p) out.assign(p, p + bytes);
    device.destroyBuffer(buffer);
    return out;
}

}  // namespace me::rhi
