// What every backend shares: names and format properties.
#include "me/rhi/Rhi.h"

#include "me/rhi/CommandList.h"

#include <atomic>
#include <mutex>

#include "me/core/Log.h"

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
        case Format::RGBA16Uint:
        case Format::RGBA16Float:
        case Format::RG32Float: return 8;
        case Format::RGB32Float: return 12;
        case Format::RGBA32Float: return 16;
        default: return 4;
    }
}

bool isSrgb(Format f) { return f == Format::RGBA8Srgb || f == Format::BGRA8Srgb || f == Format::BC1Srgb || f == Format::BC7Srgb; }

uint32_t bytesPerBlock(Format f) {
    if (!isCompressed(f)) return bytesPerPixel(f);
    return f == Format::BC1Unorm || f == Format::BC1Srgb ? 8 : 16;
}

uint64_t levelBytes(Format f, uint32_t width, uint32_t height) {
    if (isCompressed(f)) return uint64_t{(width + 3) / 4} * ((height + 3) / 4) * bytesPerBlock(f);
    return uint64_t{width} * height * bytesPerPixel(f);
}

uint64_t textureBytes(const TextureDesc& desc) {
    uint64_t total = 0;
    for (uint32_t m = 0; m < std::max(desc.mips, 1u); ++m) {
        const uint64_t d = desc.type == TextureType::Tex3D ? std::max(desc.depth >> m, 1u) : 1u;
        total += levelBytes(desc.format, std::max(desc.width >> m, 1u), std::max(desc.height >> m, 1u)) * d;
    }
    return total * std::max(desc.layers, 1u) * std::max(desc.samples, 1u);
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

// ============================================================================== diagnostics

namespace diagnostics {
namespace {
std::mutex& diagMutex() {
    static std::mutex m;
    return m;
}
std::string& actionText() {
    static std::string s;
    return s;
}
std::function<void(const std::string&, const std::string&)>& lostHandler() {
    static std::function<void(const std::string&, const std::string&)> h;
    return h;
}
std::atomic<bool> g_lost{false};
}  // namespace

void setToolAction(std::string_view action) {
    std::lock_guard lock(diagMutex());
    actionText().assign(action);
}

std::string toolAction() {
    std::lock_guard lock(diagMutex());
    return actionText();
}

void deviceLost(std::string_view backendDetails) {
    if (g_lost.exchange(true)) return;  // once
    std::string action, details(backendDetails);
    std::function<void(const std::string&, const std::string&)> handler;
    {
        std::lock_guard lock(diagMutex());
        action = actionText();
        handler = lostHandler();
    }
    logError("GPU device lost{}{}{}", action.empty() ? std::string() : " while " + action, details.empty() ? "" : ": ", details);
    if (handler) handler(action, details);
}

bool deviceWasLost() { return g_lost.load(); }

void setDeviceLostHandler(std::function<void(const std::string&, const std::string&)> handler) {
    std::lock_guard lock(diagMutex());
    lostHandler() = std::move(handler);
}
}  // namespace diagnostics

}  // namespace me::rhi
