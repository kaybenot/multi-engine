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
#include "me/assets/Texture.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"
#include "me/rhi/Debug.h"

namespace me::editor {

namespace {

// Bytes of one texel of a format as the copy to a buffer writes them (depth + stencil: the depth aspect).
uint32_t copiedBytesPerTexel(rhi::Format f) {
    if (f == rhi::Format::D32FloatS8Uint || f == rhi::Format::D24UnormS8Uint) return 4;
    if (f == rhi::Format::D16UnormS8Uint) return 2;
    return rhi::bytesPerPixel(f);
}

rhi::Format decodeFormat(rhi::Format f) {
    if (f == rhi::Format::D32FloatS8Uint) return rhi::Format::D32Float;
    if (f == rhi::Format::D24UnormS8Uint) return rhi::Format::X8D24Unorm;
    if (f == rhi::Format::D16UnormS8Uint) return rhi::Format::D16Unorm;
    return f;
}

// Blocks of 4 x 4 texels as RGBA floats (decodeTexel reads single texels).
std::vector<float> decodeBlocks(rhi::Format format, const uint8_t* blocks, uint32_t width, uint32_t height) {
    TextureData t;
    t.width = width;
    t.height = height;
    t.srgb = false;  // (the values stay encoded here, decodeTexel makes them linear)
    switch (format) {
        case rhi::Format::BC1Unorm:
        case rhi::Format::BC1Srgb: t.format = TextureFormat::BC1; break;
        case rhi::Format::BC5Unorm: t.format = TextureFormat::BC5; break;
        case rhi::Format::BC6HUfloat: t.format = TextureFormat::BC6H; break;
        case rhi::Format::BC7Unorm:
        case rhi::Format::BC7Srgb: t.format = TextureFormat::BC7; break;
        default: return {};
    }
    t.mips.emplace_back(blocks, blocks + rhi::levelBytes(format, width, height));
    if (!decompressTexture(t)) return {};
    const rhi::Format plain = t.format == TextureFormat::RGB9E5 ? rhi::Format::RGB9E5Float : rhi::isSrgb(format) ? rhi::Format::RGBA8Srgb : rhi::Format::RGBA8Unorm;
    std::vector<float> rgba(size_t{width} * height * 4);
    for (size_t i = 0; i < size_t{width} * height; ++i) {
        rhi::decodeTexel(plain, t.mips[0].data() + i * 4, &rgba[i * 4]);
        if (format == rhi::Format::BC5Unorm) rgba[i * 4 + 2] = 0.0f;  // (what shaders read: two channels)
    }
    return rgba;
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

// ============================================================================== readbacks

// One mip / layer of a texture of the capture (in ShaderReadOnly: snapshots, replay copies) as RGBA
// floats, read back without waiting: `done` runs a frame or two later (updateReadbacks). Multisampled
// textures cannot be copied to buffers: false.
bool FrameDebuggerView::readTextureAsync(rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t mip, uint32_t layer,
                                         std::function<void(const std::vector<float>&, uint32_t, uint32_t)> done) {
    if (desc.samples > 1 || !texture) return false;
    rhi::Device& device = context_.renderer().device();
    const uint32_t width = std::max(1u, desc.width >> mip), height = std::max(1u, desc.height >> mip);
    const uint32_t bpp = copiedBytesPerTexel(desc.format);
    const uint64_t bytes = rhi::isCompressed(desc.format) ? rhi::levelBytes(desc.format, width, height) : uint64_t{width} * height * bpp;
    Readback r;
    r.bytes = bytes;
    r.buffer = device.createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame Debugger: texel readback"});
    if (!r.buffer) return false;
    const bool depth = rhi::isDepthFormat(desc.format);
    r.ticket = device.submitAsync([&](rhi::CommandList& cmd) {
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
        b.baseLayer = desc.type == rhi::TextureType::Tex3D ? 0 : layer;
        b.layerCount = 1;
        cmd.barrier(b);
        rhi::BufferTextureCopy copy;
        copy.texture.aspect = depth ? rhi::aspect::Depth : rhi::aspect::Color;
        copy.texture.mip = mip;
        copy.texture.baseLayer = desc.type == rhi::TextureType::Tex3D ? 0 : layer;
        copy.texture.z = desc.type == rhi::TextureType::Tex3D ? static_cast<int32_t>(layer) : 0;
        copy.texture.width = width;
        copy.texture.height = height;
        cmd.copyTextureToBuffer(texture, rhi::Layout::TransferSrc, r.buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        std::swap(b.oldLayout, b.newLayout);
        b.srcStages = rhi::stage::Copy;
        b.srcAccess = 0;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead;
        cmd.barrier(b);
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
    });
    const rhi::Format format = decodeFormat(desc.format);
    r.done = [done = std::move(done), width, height, bpp, format](const uint8_t* p, uint64_t) {
        std::vector<float> rgba;
        if (p && rhi::isCompressed(format)) {
            rgba = decodeBlocks(format, p, width, height);
        } else if (p) {
            rgba.resize(size_t{width} * height * 4);
            for (size_t i = 0; i < size_t{width} * height; ++i)
                if (!rhi::decodeTexel(format, p + i * bpp, &rgba[i * 4])) {
                    rgba.clear();
                    break;
                }
        }
        done(rgba, width, height);
    };
    readbacks_.push_back(std::move(r));
    return true;
}

bool FrameDebuggerView::readBufferAsync(rhi::Buffer buffer, uint64_t offset, uint64_t bytes, std::function<void(const uint8_t*, uint64_t)> done) {
    if (!buffer || !bytes) return false;
    rhi::Device& device = context_.renderer().device();
    Readback r;
    r.bytes = bytes;
    r.buffer = device.createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame Debugger: buffer readback"});
    if (!r.buffer) return false;
    r.ticket = device.submitAsync([&](rhi::CommandList& cmd) {
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead});
        cmd.copyBuffer(buffer, r.buffer, rhi::BufferCopy{offset, 0, bytes});
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
    });
    r.done = std::move(done);
    readbacks_.push_back(std::move(r));
    return true;
}

void FrameDebuggerView::updateReadbacks() {
    rhi::Device& device = context_.renderer().device();
    for (size_t i = 0; i < readbacks_.size();) {
        if (!device.finished(readbacks_[i].ticket)) {
            ++i;
            continue;
        }
        Readback r = std::move(readbacks_[i]);
        readbacks_.erase(readbacks_.begin() + static_cast<std::ptrdiff_t>(i));
        device.invalidate(r.buffer, 0, r.bytes);
        const auto* m = static_cast<const uint8_t*>(device.mapped(r.buffer));
        if (r.done) r.done(m, r.bytes);
        device.destroyBuffer(r.buffer);
    }
}

// The value range of the shown channels (min..max) and a histogram over it (read back in the background).
void FrameDebuggerView::autoRange(Preview& p, rhi::Texture texture, const rhi::TextureDesc& desc) {
    p.rangeDone = true;
    if (p.live) return;  // a texture outside the capture: its layout is not known, it is not read back
    const uint32_t mip = p.params.mip, layer = p.params.layer;
    const bool depth = rhi::isDepthFormat(desc.format);
    bool channels[4];
    std::memcpy(channels, p.params.channels, sizeof channels);
    Preview* target = &p;
    const uint64_t request = texture.value ^ (uint64_t{mip} << 48) ^ (uint64_t{layer} << 40);
    p.rangeFor = static_cast<uint32_t>(request);
    p.rangePending = readTextureAsync(texture, desc, mip, layer, [this, target, request, depth, channels](const std::vector<float>& rgba, uint32_t, uint32_t) {
        Preview& pv = *target;
        pv.rangePending = false;
        if (pv.rangeFor != static_cast<uint32_t>(request) || rgba.empty()) return;  // another texture by now
        float lo = FLT_MAX, hi = -FLT_MAX;
        for (size_t i = 0; i < rgba.size(); i += 4)
            for (int c = 0; c < 4; ++c) {
                if (!channels[c] && !(depth && c == 0)) continue;
                const float v = rgba[i + static_cast<size_t>(c)];
                if (!std::isfinite(v)) continue;
                if (depth && v >= 1.0f) continue;  // the far plane (sky) would flatten the rest
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        if (lo > hi) return;
        if (hi - lo < 1e-6f) hi = lo + 1e-6f;
        if (pv.autoRange) {
            pv.params.min = lo;
            pv.params.max = hi;
        }
        pv.histogram.assign(64, 0.0f);
        pv.histogramMin = lo;
        pv.histogramMax = hi;
        for (size_t i = 0; i < rgba.size(); i += 4)
            for (int c = 0; c < 4; ++c) {
                if (!channels[c] && !(depth && c == 0)) continue;
                const float v = rgba[i + static_cast<size_t>(c)];
                if (!std::isfinite(v)) continue;
                const int bin = std::clamp(static_cast<int>((v - lo) / (hi - lo) * 64.0f), 0, 63);
                pv.histogram[static_cast<size_t>(bin)] += 1.0f;
            }
    });
}

void FrameDebuggerView::exportPng(const Preview& p) {
    if (!p.preview.output()) return;
    rhi::Device& device = context_.renderer().device();
    rhi::Texture out;
    if (auto v = device.debug().view(p.preview.output())) out = v->texture;
    const auto info = device.debug().texture(out);
    if (!info) return;
    const std::string name = p.resource != UINT32_MAX && graph() && p.resource < graph()->resources.size() ? graph()->resources[p.resource].name : std::string("texture");
    const std::filesystem::path file = exportPath(context_, name, ".png");
    // the preview's output (RGBA8, as shown), read back in the background
    if (!readTextureAsync(out, info->desc, 0, 0, [this, file](const std::vector<float>& rgba, uint32_t w, uint32_t h) {
            if (rgba.empty()) {
                status_ = trf("Cannot write {}", pathToUtf8(file));
                return;
            }
            std::vector<uint8_t> bytes(rgba.size());
            for (size_t i = 0; i < rgba.size(); ++i) bytes[i] = static_cast<uint8_t>(std::clamp(rgba[i], 0.0f, 1.0f) * 255.0f + 0.5f);
            status_ = writeFile(file, encodePng(bytes, w, h)) ? trf("Saved {}", pathToUtf8(file)) : trf("Cannot write {}", pathToUtf8(file));
        }))
        status_ = tr("This texture cannot be read back (multisampled or an unknown format).");
}

void FrameDebuggerView::exportExr(const Preview& p) {
    rhi::Device& device = context_.renderer().device();
    rhi::Texture texture;
    if (p.live) {
        status_ = tr("Textures outside the captured frame are not exported (their state is not known).");
        return;
    }
    // what is shown: the replay of the command, else the snapshot
    if (replaying())
        if (const rhi::Texture t = capture_->lastReplay(&p == &other_ && event_ > 0 ? 1 : 0).texture(p.resource)) texture = t;
    if (!texture && p.snapshot < capture_->snapshots.size()) texture = capture_->snapshots[p.snapshot].texture;
    const auto info = device.debug().texture(texture);
    if (!info) return;
    const std::string name = p.resource != UINT32_MAX && graph() && p.resource < graph()->resources.size() ? graph()->resources[p.resource].name : std::string("texture");
    const std::filesystem::path file = exportPath(context_, name, ".exr");
    if (!readTextureAsync(texture, info->desc, p.params.mip, p.params.layer, [this, file](const std::vector<float>& rgba, uint32_t w, uint32_t h) {
            if (rgba.empty()) {
                status_ = tr("This texture cannot be read back (multisampled or an unknown format).");
                return;
            }
            status_ = writeFile(file, encodeExr(rgba, w, h)) ? trf("Saved {}", pathToUtf8(file)) : trf("Cannot write {}", pathToUtf8(file));
        }))
        status_ = tr("This texture cannot be read back (multisampled or an unknown format).");
}

}  // namespace me::editor
