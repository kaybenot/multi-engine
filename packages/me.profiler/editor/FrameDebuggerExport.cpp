// Frame Debugger: reading snapshot texels back to the CPU (automatic value range, histogram) and
// exporting what the preview shows (PNG) or the snapshot's values (EXR, 32-bit float).
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>

#include "FrameDebuggerView.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"
#include "me/rhi/Debug.h"

namespace me::editor {

namespace {

// One mip / layer of a texture (in ShaderReadOnly) as RGBA floats. Multisampled textures cannot be
// copied to buffers: false.
bool readTexels(rhi::Device& device, rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t mip, uint32_t layer, std::vector<float>& rgba,
                uint32_t& width, uint32_t& height) {
    if (desc.samples > 1) return false;
    width = std::max(1u, desc.width >> mip);
    height = std::max(1u, desc.height >> mip);
    const bool depth = rhi::isDepthFormat(desc.format);
    // depth + stencil formats: only the depth aspect (4 bytes per texel when copied, 2 for D16)
    uint32_t bpp = rhi::bytesPerPixel(desc.format);
    if (desc.format == rhi::Format::D32FloatS8Uint || desc.format == rhi::Format::D24UnormS8Uint) bpp = 4;
    if (desc.format == rhi::Format::D16UnormS8Uint) bpp = 2;
    const uint64_t bytes = uint64_t{width} * height * bpp;
    const rhi::Buffer buffer = device.createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame Debugger: texel readback"});
    if (!buffer) return false;
    device.waitIdle();
    const rhi::Aspect aspect = depth ? rhi::aspect::Depth : rhi::aspect::Color;
    device.immediate([&](rhi::CommandList& cmd) {
        rhi::TextureBarrier b;
        b.texture = texture;
        b.aspect = rhi::aspectOf(desc.format);
        b.oldLayout = rhi::Layout::ShaderReadOnly;
        b.newLayout = rhi::Layout::TransferSrc;
        b.srcStages = rhi::stage::AllCommands;
        b.dstStages = rhi::stage::Copy;
        b.dstAccess = rhi::access::TransferRead;
        b.baseMip = mip;
        b.mipCount = 1;
        b.baseLayer = layer;
        b.layerCount = 1;
        cmd.barrier(b);
        rhi::BufferTextureCopy copy;
        copy.texture.aspect = aspect;
        copy.texture.mip = mip;
        copy.texture.baseLayer = desc.type == rhi::TextureType::Tex3D ? 0 : layer;
        copy.texture.z = desc.type == rhi::TextureType::Tex3D ? static_cast<int32_t>(layer) : 0;
        copy.texture.width = width;
        copy.texture.height = height;
        cmd.copyTextureToBuffer(texture, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        std::swap(b.oldLayout, b.newLayout);
        b.srcStages = rhi::stage::Copy;
        b.srcAccess = 0;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead;
        cmd.barrier(b);
    });
    device.invalidate(buffer, 0, bytes);
    const auto* p = static_cast<const uint8_t*>(device.mapped(buffer));
    bool ok = p != nullptr;
    if (ok) {
        rgba.resize(size_t{width} * height * 4);
        rhi::Format decodeAs = desc.format;
        if (desc.format == rhi::Format::D32FloatS8Uint) decodeAs = rhi::Format::D32Float;
        if (desc.format == rhi::Format::D24UnormS8Uint) decodeAs = rhi::Format::X8D24Unorm;
        if (desc.format == rhi::Format::D16UnormS8Uint) decodeAs = rhi::Format::D16Unorm;
        for (size_t i = 0; i < size_t{width} * height && ok; ++i) ok = rhi::decodeTexel(decodeAs, p + i * bpp, &rgba[i * 4]);
    }
    device.destroyBuffer(buffer);
    return ok;
}

std::filesystem::path exportPath(EditorContext& context, const std::string& name, const char* extension) {
    std::string clean;
    for (char c : name) clean += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : '_';
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    const std::filesystem::path dir = context.project().root / "Library" / "FrameDebugger";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir / (clean + "_" + stamp + extension);
}

void putBE(std::vector<uint8_t>& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
}
uint32_t crc32(const uint8_t* data, size_t size) {
    static uint32_t table[256];
    static bool made = false;
    if (!made) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        made = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
void pngChunk(std::vector<uint8_t>& png, const char* type, const std::vector<uint8_t>& data) {
    putBE(png, static_cast<uint32_t>(data.size()));
    const size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    putBE(png, crc32(png.data() + start, png.size() - start));
}
// RGBA8 -> PNG (stored deflate blocks: no compression, no dependency)
std::vector<uint8_t> encodePng(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t{w} * 4 + 1) * h);
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba.begin() + static_cast<std::ptrdiff_t>(size_t{y} * w * 4), rgba.begin() + static_cast<std::ptrdiff_t>(size_t{y + 1} * w * 4));
    }
    std::vector<uint8_t> z{0x78, 0x01};
    for (size_t at = 0; at < raw.size();) {
        const size_t n = std::min<size_t>(65535, raw.size() - at);
        const bool last = at + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n & 0xFF));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n & 0xFF));
        z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(at), raw.begin() + static_cast<std::ptrdiff_t>(at + n));
        at += n;
    }
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) {
        a = (a + c) % 65521u;
        b = (b + a) % 65521u;
    }
    putBE(z, (b << 16) | a);
    std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> header;
    putBE(header, w);
    putBE(header, h);
    header.insert(header.end(), {8, 6, 0, 0, 0});  // 8 bits, RGBA
    pngChunk(png, "IHDR", header);
    pngChunk(png, "IDAT", z);
    pngChunk(png, "IEND", {});
    return png;
}

// RGBA float -> OpenEXR (scanline, no compression, 32-bit float channels A, B, G, R)
std::vector<uint8_t> encodeExr(const std::vector<float>& rgba, uint32_t w, uint32_t h) {
    std::vector<uint8_t> out;
    auto u32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
    };
    auto u64 = [&](uint64_t v) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>(v >> (i * 8)));
    };
    auto f32 = [&](float f) {
        uint32_t v;
        std::memcpy(&v, &f, 4);
        u32(v);
    };
    auto str = [&](const char* s) { out.insert(out.end(), s, s + std::strlen(s) + 1); };
    auto attr = [&](const char* name, const char* type, uint32_t size) {
        str(name);
        str(type);
        u32(size);
    };
    u32(20000630u);  // magic
    u32(2);          // version 2, scanline
    attr("channels", "chlist", 4 * (2 + 16) + 1);
    for (const char* c : {"A", "B", "G", "R"}) {
        str(c);
        u32(2);  // FLOAT
        out.push_back(0);
        out.insert(out.end(), {0, 0, 0});
        u32(1);
        u32(1);
    }
    out.push_back(0);
    attr("compression", "compression", 1);
    out.push_back(0);  // NO_COMPRESSION
    attr("dataWindow", "box2i", 16);
    u32(0), u32(0), u32(w - 1), u32(h - 1);
    attr("displayWindow", "box2i", 16);
    u32(0), u32(0), u32(w - 1), u32(h - 1);
    attr("lineOrder", "lineOrder", 1);
    out.push_back(0);
    attr("pixelAspectRatio", "float", 4);
    f32(1.0f);
    attr("screenWindowCenter", "v2f", 8);
    f32(0), f32(0);
    attr("screenWindowWidth", "float", 4);
    f32(1.0f);
    out.push_back(0);  // end of header
    const uint64_t lineBytes = uint64_t{w} * 4 * 4;
    uint64_t offset = out.size() + uint64_t{h} * 8;
    for (uint32_t y = 0; y < h; ++y, offset += 8 + lineBytes) u64(offset);
    for (uint32_t y = 0; y < h; ++y) {
        u32(y);
        u32(static_cast<uint32_t>(lineBytes));
        for (int c : {3, 2, 1, 0})  // A, B, G, R: channels are stored alphabetically
            for (uint32_t x = 0; x < w; ++x) f32(rgba[(size_t{y} * w + x) * 4 + static_cast<size_t>(c)]);
    }
    return out;
}

bool writeFile(const std::filesystem::path& file, const std::vector<uint8_t>& bytes) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}

}  // namespace

// The value range of the shown channels (min..max) and a histogram over it.
void FrameDebuggerView::autoRange(Preview& p, rhi::Texture texture, const rhi::TextureDesc& desc) {
    p.rangeDone = true;
    std::vector<float> rgba;
    uint32_t w = 0, h = 0;
    if (!readTexels(context_.renderer().device(), texture, desc, p.params.mip, p.params.layer, rgba, w, h)) return;
    float lo = FLT_MAX, hi = -FLT_MAX;
    const bool depth = rhi::isDepthFormat(desc.format);
    for (size_t i = 0; i < rgba.size(); i += 4)
        for (int c = 0; c < 4; ++c) {
            if (!p.params.channels[c] && !(depth && c == 0)) continue;
            const float v = rgba[i + static_cast<size_t>(c)];
            if (!std::isfinite(v)) continue;
            if (depth && v >= 1.0f) continue;  // the far plane (sky) would flatten the rest
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    if (lo > hi) return;
    if (hi - lo < 1e-6f) hi = lo + 1e-6f;
    p.params.min = lo;
    p.params.max = hi;
    p.histogram.assign(64, 0.0f);
    p.histogramMin = lo;
    p.histogramMax = hi;
    for (size_t i = 0; i < rgba.size(); i += 4)
        for (int c = 0; c < 4; ++c) {
            if (!p.params.channels[c] && !(depth && c == 0)) continue;
            const float v = rgba[i + static_cast<size_t>(c)];
            if (!std::isfinite(v)) continue;
            const int bin = std::clamp(static_cast<int>((v - lo) / (hi - lo) * 64.0f), 0, 63);
            p.histogram[static_cast<size_t>(bin)] += 1.0f;
        }
}

void FrameDebuggerView::exportPng(const Preview& p) {
    if (!p.preview.output()) return;
    rhi::Device& device = context_.renderer().device();
    rhi::Texture out;
    if (auto v = device.debug().view(p.preview.output())) out = v->texture;
    if (!out) return;
    const std::vector<uint8_t> rgba = rhi::readTexture(device, out, p.preview.outputWidth(), p.preview.outputHeight());
    const std::string name = p.resource != UINT32_MAX ? graph()->resources[p.resource].name : std::string("texture");
    const std::filesystem::path file = exportPath(context_, name, ".png");
    status_ = writeFile(file, encodePng(rgba, p.preview.outputWidth(), p.preview.outputHeight())) ? trf("Saved {}", pathToUtf8(file))
                                                                                                      : trf("Cannot write {}", pathToUtf8(file));
}

void FrameDebuggerView::exportExr(const Preview& p) {
    rhi::Device& device = context_.renderer().device();
    rhi::Texture texture = p.live;
    if (!texture && p.snapshot < capture_->snapshots.size()) texture = capture_->snapshots[p.snapshot].texture;
    const auto info = device.debug().texture(texture);
    if (!info) return;
    std::vector<float> rgba;
    uint32_t w = 0, h = 0;
    if (!readTexels(device, texture, info->desc, p.params.mip, p.params.layer, rgba, w, h)) {
        status_ = tr("This texture cannot be read back (multisampled or an unknown format).");
        return;
    }
    const std::string name = p.resource != UINT32_MAX ? graph()->resources[p.resource].name : std::string("texture");
    const std::filesystem::path file = exportPath(context_, name, ".exr");
    status_ = writeFile(file, encodeExr(rgba, w, h)) ? trf("Saved {}", pathToUtf8(file)) : trf("Cannot write {}", pathToUtf8(file));
}

}  // namespace me::editor
