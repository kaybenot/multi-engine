#include "me/assets/Texture.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/assets/TextureFile.h"
#include "me/core/JobSystem.h"
#include "me/core/VirtualFiles.h"

#define BCDEC_STATIC
#define BCDEC_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#pragma warning(disable : 4505)
#endif
#include "bcdec.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace me {
namespace fs = std::filesystem;

namespace {
constexpr uint32_t kMagic = 0x5845544D;  // "MTEX"
constexpr uint32_t kVersion = 2;         // 1: RGBA8 only (width, height, sRGB, mips)
constexpr uint32_t kFlagSrgb = 1, kFlagCube = 2, kFlagLightProfile = 4, kFlagWhole = 8;
constexpr uint32_t kMaxSide = 32768, kMaxLayers = 16384;

float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float linearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

uint32_t half(uint32_t side) { return std::max(1u, side / 2); }

void unpackBlock(TextureFormat format, const uint8_t* block, uint8_t (&texels)[64]) {
    if (format == TextureFormat::BC6H) {
        float rgb[48];
        bcdec_bc6h_float(block, rgb, 12, 0);
        for (int i = 0; i < 16; ++i) {
            const uint32_t packed = packRgb9e5(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
            std::memcpy(texels + i * 4, &packed, 4);
        }
    } else if (format == TextureFormat::BC5) {
        uint8_t xy[32];
        bcdec_bc5(block, xy, 8);
        for (int i = 0; i < 16; ++i) {
            const float x = static_cast<float>(xy[i * 2]) / 127.5f - 1.0f, y = static_cast<float>(xy[i * 2 + 1]) / 127.5f - 1.0f;
            texels[i * 4] = xy[i * 2];
            texels[i * 4 + 1] = xy[i * 2 + 1];
            texels[i * 4 + 2] = static_cast<uint8_t>((std::sqrt(std::max(1.0f - x * x - y * y, 0.0f)) + 1.0f) * 127.5f + 0.5f);
            texels[i * 4 + 3] = 255;
        }
    } else if (format == TextureFormat::BC1) {
        bcdec_bc1(block, texels, 16);
    } else {
        bcdec_bc7(block, texels, 16);
    }
}

// One layer of a mip: blocks -> 4 bytes per texel.
void unpackLevel(TextureFormat format, const uint8_t* blocks, uint32_t width, uint32_t height, uint8_t* out) {
    const uint32_t across = (width + 3) / 4, down = (height + 3) / 4;
    const size_t blockBytes = format == TextureFormat::BC1 ? 8 : 16;
    JobSystem::instance().parallelFor(down, 16, [&](size_t begin, size_t end, unsigned) {
        uint8_t texels[64];
        for (size_t by = begin; by < end; ++by)
            for (uint32_t bx = 0; bx < across; ++bx) {
                unpackBlock(format, blocks + (by * across + bx) * blockBytes, texels);
                const size_t columns = std::min(4u, width - bx * 4);
                for (size_t y = by * 4; y < std::min<size_t>(by * 4 + 4, height); ++y)
                    std::memcpy(out + (y * width + bx * 4) * 4, texels + (y - by * 4) * 16, columns * 4);
            }
    });
}

std::atomic<BlockSupport> g_support{BlockSupport::Any};
}  // namespace

// ------------------------------------------------------------------------------------------------ formats

const char* textureFormatName(TextureFormat format) {
    static const char* const names[kTextureFormats] = {"RGBA8", "RGBA16F", "RGB9E5", "BC1", "BC5", "BC6H", "BC7"};
    return static_cast<uint32_t>(format) < kTextureFormats ? names[static_cast<uint32_t>(format)] : "?";
}

uint64_t textureLevelBytes(TextureFormat format, uint32_t width, uint32_t height) {
    if (isCompressed(format)) return uint64_t{(width + 3) / 4} * ((height + 3) / 4) * (format == TextureFormat::BC1 ? 8 : 16);
    return uint64_t{width} * height * (format == TextureFormat::RGBA16F ? 8 : 4);
}

uint16_t floatToHalf(float value) {
    if (std::isnan(value)) return 0;
    const uint16_t sign = std::signbit(value) ? 0x8000 : 0;
    const float a = std::min(std::abs(value), 65504.0f);
    if (a < 6.103515625e-05f) return static_cast<uint16_t>(sign | static_cast<uint16_t>(std::lrint(a * 16777216.0f)));  // subnormal: steps of 2^-24
    // the exponent moves by 112, the mantissa loses 13 bits (rounded to the nearest, ties to even)
    const uint32_t bits = std::bit_cast<uint32_t>(a) - (112u << 23);
    const uint32_t rest = bits & 0x1FFF;
    uint32_t h = bits >> 13;
    if (rest > 0x1000 || (rest == 0x1000 && (h & 1))) ++h;
    return static_cast<uint16_t>(sign | h);
}

float halfToFloat(uint16_t h) {
    const uint32_t exponent = (h >> 10) & 31, mantissa = h & 1023;
    float v;
    if (exponent == 0) v = static_cast<float>(mantissa) * 5.9604644775390625e-08f;
    else if (exponent == 31) v = std::bit_cast<float>(0x7F800000u | (mantissa << 13));
    else v = std::bit_cast<float>(((exponent + 112) << 23) | (mantissa << 13));
    return h & 0x8000 ? -v : v;
}

uint32_t packRgb9e5(float r, float g, float b) {
    constexpr float kMost = 65408.0f;  // 511 / 512 * 2^16
    auto cut = [kMost](float v) { return v > 0.0f ? std::min(v, kMost) : 0.0f; };  // (NaN: 0)
    r = cut(r), g = cut(g), b = cut(b);
    const float most = std::max({r, g, b});
    if (most == 0.0f) return 0;
    int exponent = std::max(-16, std::ilogb(most)) + 16;  // 0..31
    float scale = std::ldexp(1.0f, 24 - exponent);        // 1 / 2^(exponent - 15 - 9)
    if (std::floor(most * scale + 0.5f) >= 512.0f) {
        ++exponent;
        scale *= 0.5f;
    }
    auto bits = [&](float v) { return static_cast<uint32_t>(std::floor(v * scale + 0.5f)); };
    return bits(r) | bits(g) << 9 | bits(b) << 18 | static_cast<uint32_t>(exponent) << 27;
}

std::array<float, 3> unpackRgb9e5(uint32_t v) {
    const float scale = std::ldexp(1.0f, static_cast<int>(v >> 27) - 24);
    return {static_cast<float>(v & 511) * scale, static_cast<float>((v >> 9) & 511) * scale, static_cast<float>((v >> 18) & 511) * scale};
}

// ------------------------------------------------------------------------------------------------ files

bool writeTexture(const fs::path& path, const TextureData& texture, std::string* error) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    auto put = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    put(kMagic);
    put(kVersion);
    put(texture.width);
    put(texture.height);
    put(texture.layers);
    put((texture.srgb ? kFlagSrgb : 0) | (texture.cube ? kFlagCube : 0) | (texture.lightProfile ? kFlagLightProfile : 0) |
        (texture.whole ? kFlagWhole : 0));
    put(static_cast<uint32_t>(texture.format));
    put(static_cast<uint32_t>(texture.mips.size()));
    for (const auto& mip : texture.mips) out.write(reinterpret_cast<const char*>(mip.data()), static_cast<std::streamsize>(mip.size()));
    out.flush();
    if (!out && error) *error = "write failed: " + path.string();
    return static_cast<bool>(out);
}

namespace {
// Reads what stands before the levels. `at`: where they start. Version 1 has the size of every level before it.
bool readHeader(vfs::File& in, TextureData& texture, uint32_t& version, uint32_t& mipCount, uint64_t& at, const char*& why) {
    uint32_t head[8] = {};
    const size_t got = in.read(0, head, sizeof head);
    version = got >= 8 ? head[1] : 0;
    why = "not a texture (or of a newer engine, reimport it)";
    if (got < 24 || head[0] != kMagic || version < 1 || version > kVersion || (version >= 2 && got < 32)) return false;
    texture.width = head[2];
    texture.height = head[3];
    const uint32_t flags = version >= 2 ? head[5] : head[4], format = version >= 2 ? head[6] : 0;
    mipCount = version >= 2 ? head[7] : head[5];
    if (version >= 2) texture.layers = head[4];
    texture.srgb = (flags & kFlagSrgb) != 0;
    texture.cube = version >= 2 && (flags & kFlagCube) != 0;
    texture.lightProfile = version >= 2 && (flags & kFlagLightProfile) != 0;
    texture.whole = version >= 2 && (flags & kFlagWhole) != 0;
    at = version >= 2 ? 32 : 24;
    why = "broken texture";
    if (mipCount == 0 || mipCount > 16 || texture.width == 0 || texture.height == 0 || texture.width > kMaxSide || texture.height > kMaxSide || texture.layers == 0 ||
        texture.layers > kMaxLayers || format >= kTextureFormats || (texture.cube && texture.layers % 6 != 0))
        return false;
    texture.format = static_cast<TextureFormat>(format);
    return true;
}
}  // namespace

bool readTexture(const fs::path& path, TextureData& texture, std::string* error) {
    texture = TextureData{};
    auto fail = [&](const std::string& why) {
        if (error) *error = why + ": " + path.string();
        texture = TextureData{};
        return false;
    };
    auto in = vfs::open(path);  // loose, or in a game build's content package
    if (!in) return fail("cannot open");
    const uint64_t size = in->size();
    uint32_t version = 0, mipCount = 0;
    uint64_t at = 0;
    const char* why = "";
    if (!readHeader(*in, texture, version, mipCount, at, why)) return fail(why);
    texture.mips.resize(mipCount);
    uint32_t w = texture.width, h = texture.height;
    for (auto& mip : texture.mips) {
        const uint64_t bytes = textureLevelBytes(texture.format, w, h) * texture.layers;
        if (version == 1) {
            uint32_t said = 0;
            if (in->read(at, &said, 4) != 4 || said != bytes) return fail("truncated texture");
            at += 4;
        }
        if (bytes > size || at > size - bytes) return fail("truncated texture");
        mip.resize(static_cast<size_t>(bytes));
        if (in->read(at, mip.data(), mip.size()) != mip.size()) return fail("truncated texture");
        at += bytes;
        w = half(w);
        h = half(h);
    }
    return true;
}

bool textureFileIsCurrent(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    uint32_t head[2] = {};
    in.read(reinterpret_cast<char*>(head), sizeof head);
    return in && head[0] == kMagic && head[1] == kVersion;
}

// ------------------------------------------------------------------------------------------------ mipmaps

void generateMips(TextureData& texture) {
    if (texture.mips.empty() || (texture.format != TextureFormat::RGBA8 && texture.format != TextureFormat::RGBA16F)) return;
    texture.mips.resize(1);
    const bool hdr = texture.format == TextureFormat::RGBA16F;
    const size_t texel = hdr ? 8 : 4;
    uint32_t w = texture.width, h = texture.height;
    // sRGB -> linear lookup for averaging colors correctly
    float toLinear[256];
    for (int i = 0; i < 256; ++i) toLinear[i] = texture.srgb ? srgbToLinear(static_cast<float>(i) / 255.0f) : static_cast<float>(i) / 255.0f;
    auto encode = [&](float v) {
        v = std::clamp(texture.srgb ? linearToSrgb(v) : v, 0.0f, 1.0f);
        return static_cast<uint8_t>(v * 255.0f + 0.5f);
    };
    while (w > 1 || h > 1) {
        const std::vector<uint8_t>& from = texture.mips.back();
        const uint32_t nw = half(w), nh = half(h);
        std::vector<uint8_t> dst(size_t{nw} * nh * texel * texture.layers);
        for (uint32_t layer = 0; layer < texture.layers; ++layer) {
            const uint8_t* src = from.data() + size_t{layer} * w * h * texel;
            uint8_t* to = dst.data() + size_t{layer} * nw * nh * texel;
            JobSystem::instance().parallelFor(nh, 64, [&](size_t begin, size_t end, unsigned) {
                for (size_t y = begin; y < end; ++y)
                    for (uint32_t x = 0; x < nw; ++x) {
                        const size_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
                        const size_t y0 = std::min<size_t>(y * 2, h - 1), y1 = std::min<size_t>(y * 2 + 1, h - 1);
                        const uint8_t* p[4] = {src + (y0 * w + x0) * texel, src + (y0 * w + x1) * texel, src + (y1 * w + x0) * texel,
                                               src + (y1 * w + x1) * texel};
                        uint8_t* o = to + (y * nw + x) * texel;
                        if (hdr) {
                            for (size_t c = 0; c < 4; ++c) {
                                float sum = 0.0f;
                                for (const uint8_t* q : p) {
                                    uint16_t v;
                                    std::memcpy(&v, q + c * 2, 2);
                                    sum += halfToFloat(v);
                                }
                                const uint16_t v = floatToHalf(sum * 0.25f);
                                std::memcpy(o + c * 2, &v, 2);
                            }
                            continue;
                        }
                        for (int c = 0; c < 3; ++c) o[c] = encode((toLinear[p[0][c]] + toLinear[p[1][c]] + toLinear[p[2][c]] + toLinear[p[3][c]]) * 0.25f);
                        o[3] = static_cast<uint8_t>((p[0][3] + p[1][3] + p[2][3] + p[3][3] + 2) / 4);
                    }
            });
        }
        texture.mips.push_back(std::move(dst));
        w = nw;
        h = nh;
    }
}

// ------------------------------------------------------------------------------------------------ conversions

bool packHdr(TextureData& texture) {
    if (texture.format != TextureFormat::RGBA16F) return false;
    for (auto& mip : texture.mips) {
        std::vector<uint8_t> packed(mip.size() / 2);
        for (size_t i = 0; i < packed.size() / 4; ++i) {
            uint16_t v[4];
            std::memcpy(v, mip.data() + i * 8, 8);
            const uint32_t p = packRgb9e5(halfToFloat(v[0]), halfToFloat(v[1]), halfToFloat(v[2]));
            std::memcpy(packed.data() + i * 4, &p, 4);
        }
        mip = std::move(packed);
    }
    texture.format = TextureFormat::RGB9E5;
    return true;
}

bool decompressTexture(TextureData& texture) {
    if (!isCompressed(texture.format)) return true;
    uint32_t w = texture.width, h = texture.height;
    for (auto& mip : texture.mips) {
        const uint64_t bytes = textureLevelBytes(texture.format, w, h);
        if (mip.size() != bytes * texture.layers) return false;
        std::vector<uint8_t> plain(size_t{w} * h * 4 * texture.layers);
        for (uint32_t layer = 0; layer < texture.layers; ++layer)
            unpackLevel(texture.format, mip.data() + bytes * layer, w, h, plain.data() + size_t{layer} * w * h * 4);
        mip = std::move(plain);
        w = half(w);
        h = half(h);
    }
    texture.format = texture.format == TextureFormat::BC6H ? TextureFormat::RGB9E5 : TextureFormat::RGBA8;
    return true;
}

std::vector<uint8_t> texturePixels(const TextureData& texture, size_t mip) {
    if (mip >= texture.mips.size()) return {};
    uint32_t w = texture.width, h = texture.height;
    for (size_t i = 0; i < mip; ++i) w = half(w), h = half(h);
    const std::vector<uint8_t>& from = texture.mips[mip];
    const uint64_t bytes = textureLevelBytes(texture.format, w, h);
    if (from.size() < bytes) return {};
    std::vector<uint8_t> out(size_t{w} * h * 4);
    if (isCompressed(texture.format)) unpackLevel(texture.format, from.data(), w, h, out.data());
    else if (texture.format != TextureFormat::RGBA16F) std::memcpy(out.data(), from.data(), out.size());
    if (!isHdr(texture.format)) return out;
    auto encode = [](float v) { return static_cast<uint8_t>(std::clamp(linearToSrgb(std::max(v, 0.0f)), 0.0f, 1.0f) * 255.0f + 0.5f); };
    for (size_t i = 0; i < size_t{w} * h; ++i) {
        std::array<float, 3> c{};
        uint8_t alpha = 255;
        if (texture.format == TextureFormat::RGBA16F) {
            uint16_t v[4];
            std::memcpy(v, from.data() + i * 8, 8);
            for (size_t k = 0; k < 3; ++k) c[k] = halfToFloat(v[k]);
            alpha = static_cast<uint8_t>(std::clamp(halfToFloat(v[3]), 0.0f, 1.0f) * 255.0f + 0.5f);
        } else {
            uint32_t v;
            std::memcpy(&v, out.data() + i * 4, 4);
            c = unpackRgb9e5(v);
        }
        for (size_t k = 0; k < 3; ++k) out[i * 4 + k] = encode(c[k]);
        out[i * 4 + 3] = alpha;
    }
    return out;
}

// ------------------------------------------------------------------------------------------------ devices

void setBlockSupport(BlockSupport support) { g_support.store(support, std::memory_order_relaxed); }
BlockSupport blockSupport() { return g_support.load(std::memory_order_relaxed); }

bool blocksUsable(const TextureData& texture, BlockSupport support) {
    if (!isCompressed(texture.format) || support == BlockSupport::Any) return true;
    return support == BlockSupport::Multiples && texture.width % 4 == 0 && texture.height % 4 == 0;
}

bool readTextureForDevice(const fs::path& path, TextureData& texture, std::string* error) {
    if (!readTexture(path, texture, error)) return false;
    return blocksUsable(texture, blockSupport()) || decompressTexture(texture);
}

// ------------------------------------------------------------------------------------------------ level by level

uint64_t TextureFile::bytesFrom(uint32_t level) const {
    uint64_t total = 0;
    for (; level < levels; ++level) total += levelBytes(level);
    return total;
}

bool TextureFile::canStart(uint32_t level) const {
    return !isCompressed(format) || blockSupport() != BlockSupport::Multiples || (levelWidth(level) % 4 == 0 && levelHeight(level) % 4 == 0);
}

bool readTextureFile(const fs::path& path, TextureFile& out, std::string* error) {
    out = TextureFile{};
    auto fail = [&](const std::string& why) {
        if (error) *error = why + ": " + path.string();
        out = TextureFile{};
        return false;
    };
    auto in = vfs::open(path);
    if (!in) return fail("cannot open");
    TextureData head;
    uint32_t version = 0, mipCount = 0;
    uint64_t at = 0;
    const char* why = "";
    if (!readHeader(*in, head, version, mipCount, at, why)) return fail(why);
    if (!head.flat()) return true;  // (levels = 0)
    out.path = path;
    out.width = head.width;
    out.height = head.height;
    out.stored = head.format;
    out.srgb = head.srgb;
    out.lightProfile = head.lightProfile;
    out.levels = mipCount;
    out.format = blocksUsable(head, blockSupport()) ? head.format : head.format == TextureFormat::BC6H ? TextureFormat::RGB9E5 : TextureFormat::RGBA8;
    for (uint32_t i = 0; i < mipCount; ++i) {
        if (version == 1) at += 4;
        out.offsets[i] = at;
        at += textureLevelBytes(out.stored, out.levelWidth(i), out.levelHeight(i));
    }
    if (at > in->size()) return fail("truncated texture");

    if (!head.whole && out.bytesFrom(0) > TextureFile::kSmallBytes)
        for (uint32_t i = 0; i < mipCount; ++i)
            if (out.canStart(i)) {
                out.tailLevel = i;
                if (std::max(out.levelWidth(i), out.levelHeight(i)) <= TextureFile::kTailSide) break;
            }
    out.tail.width = out.levelWidth(out.tailLevel);
    out.tail.height = out.levelHeight(out.tailLevel);
    out.tail.format = out.format;
    out.tail.srgb = out.srgb;
    out.tail.lightProfile = out.lightProfile;
    for (uint32_t i = out.tailLevel; i < mipCount; ++i) {
        std::vector<uint8_t>& level = out.tail.mips.emplace_back(static_cast<size_t>(out.levelBytes(i)));
        if (!readTextureLevel(out, i, level.data(), error)) {
            out = TextureFile{};
            return false;
        }
    }
    return true;
}

bool readTextureLevel(const TextureFile& file, uint32_t level, void* dst, std::string* error) {
    return level < file.levels && readTextureRows(file, level, 0, file.levelRows(level), dst, error);
}

bool readTextureRows(const TextureFile& file, uint32_t level, uint32_t firstRow, uint32_t rows, void* dst, std::string* error) {
    if (level >= file.levels || rows == 0 || firstRow >= file.levelRows(level) || rows > file.levelRows(level) - firstRow) return false;
    const uint32_t w = file.levelWidth(level), h = file.levelHeight(level), texels = isCompressed(file.stored) ? 4 : 1;
    const uint64_t rowBytes = textureLevelBytes(file.stored, w, 1);
    const size_t bytes = static_cast<size_t>(rowBytes * rows);
    auto in = vfs::open(file.path, error);
    if (!in) return false;
    const bool plain = file.stored == file.format;
    std::vector<uint8_t> blocks(plain ? 0 : bytes);
    if (in->read(file.offsets[level] + rowBytes * firstRow, plain ? static_cast<uint8_t*>(dst) + rowBytes * firstRow : blocks.data(), bytes) != bytes) {
        if (error) *error = "truncated texture: " + file.path.string();
        return false;
    }
    if (!plain)
        unpackLevel(file.stored, blocks.data(), w, std::min(rows * texels, h - firstRow * texels), static_cast<uint8_t*>(dst) + size_t{firstRow} * texels * w * 4);
    return true;
}

bool readTextureLevels(const TextureFile& file, TextureData& out, std::string* error) {
    out = TextureData{};
    out.width = file.width;
    out.height = file.height;
    out.format = file.format;
    out.srgb = file.srgb;
    out.lightProfile = file.lightProfile;
    for (uint32_t i = 0; i < file.levels; ++i) {
        if (i >= file.tailLevel) {
            out.mips.push_back(file.tail.mips[i - file.tailLevel]);
            continue;
        }
        out.mips.emplace_back(static_cast<size_t>(file.levelBytes(i)));
        if (!readTextureLevel(file, i, out.mips.back().data(), error)) return false;
    }
    return true;
}

}  // namespace me
