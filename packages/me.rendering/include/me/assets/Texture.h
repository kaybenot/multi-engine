#pragma once
// Textures as the game loads them (.tex, docs/design/texture-compression.md): texels in blocks the GPU samples without
// unpacking them (BC1, BC5, BC6H, BC7), or plain texels, with a mip chain. The same data holds flat pictures, layers
// (lightmap atlases) and cubes (reflection probes).
//
// The editor makes them at import; the compressors are in its me_texture_compression library (editor/TextureCompression.h).
// Games only read them, and unpack blocks the graphics device cannot sample (phones' browsers).
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace me {

// Stored in .tex files: never renumber.
enum class TextureFormat : uint8_t {
    RGBA8 = 0,    // 32 bits per texel
    RGBA16F = 1,  // 64: linear HDR with alpha (half floats), what HDR pictures are worked on in
    RGB9E5 = 2,   // 32: linear HDR, one exponent for the three channels
    BC1 = 3,      //  4: opaque color
    BC5 = 4,      //  8: two channels (the x and y of a normal map; shaders calculate z)
    BC6H = 5,     //  8: linear HDR (unsigned half floats, no alpha)
    BC7 = 6,      //  8: color with alpha
};
inline constexpr uint32_t kTextureFormats = 7;
const char* textureFormatName(TextureFormat format);

/// Stored as 4 x 4 blocks of texels.
constexpr bool isCompressed(TextureFormat f) { return f >= TextureFormat::BC1; }
/// Linear values that may exceed 1.
constexpr bool isHdr(TextureFormat f) { return f == TextureFormat::RGBA16F || f == TextureFormat::RGB9E5 || f == TextureFormat::BC6H; }
/// Bytes of one layer of a mip (sizes that are no multiple of 4 end in a partly used block).
uint64_t textureLevelBytes(TextureFormat format, uint32_t width, uint32_t height);

struct TextureData {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t layers = 1;  // cube: 6 (+X, -X, +Y, -Y, +Z, -Z)
    bool cube = false;
    TextureFormat format = TextureFormat::RGBA8;
    bool srgb = true;  // color data (false for normal maps, masks, data and HDR)
    bool lightProfile = false;  // of an IES file: how bright a lamp is in each direction, a panorama whose lower edge is its axis
    bool whole = false;         // never streamed: loaded with all its levels (the import setting "Always sharp")
    std::vector<std::vector<uint8_t>> mips;  // mips[0] = the full size, every layer after the other; then halves

    /// A picture materials and the UI can show (no layers, no cube).
    bool flat() const { return layers == 1 && !cube; }
    uint64_t bytes() const {
        uint64_t total = 0;
        for (const auto& mip : mips) total += mip.size();
        return total;
    }
};

bool writeTexture(const std::filesystem::path& path, const TextureData& texture, std::string* error = nullptr);
/// Reads files of earlier versions too.
bool readTexture(const std::filesystem::path& path, TextureData& texture, std::string* error = nullptr);
/// The file is a texture of the version writeTexture makes (one of an earlier version was imported without compression).
bool textureFileIsCurrent(const std::filesystem::path& path);

/// Box-filters mips[0] down to 1x1 (keeps mips[0]): RGBA8 (sRGB data is averaged in linear space) and RGBA16F.
void generateMips(TextureData& texture);
/// RGBA16F -> RGB9E5 (alpha is dropped).
bool packHdr(TextureData& texture);
/// Blocks -> plain texels: RGBA8, or RGB9E5 for HDR. BC5 gets the z of its normal in blue. Does nothing to plain texels.
bool decompressTexture(TextureData& texture);
/// One mip's first layer as RGBA8 whatever the format, for code that looks at texels on the CPU (sRGB-encoded for color
/// and HDR data; HDR values above 1 are cut). Empty when the data is broken.
std::vector<uint8_t> texturePixels(const TextureData& texture, size_t mip);

/// What the graphics device can sample. A renderer sets it when it starts; loading textures for it
/// (readTextureForDevice, AssetManager) then unpacks the others on the loading thread.
enum class BlockSupport : uint8_t {
    Any,        // every size
    Multiples,  // only pictures whose sides are multiples of 4 (WebGPU)
    None,
};
void setBlockSupport(BlockSupport support);
BlockSupport blockSupport();
bool blocksUsable(const TextureData& texture, BlockSupport support);
bool readTextureForDevice(const std::filesystem::path& path, TextureData& texture, std::string* error = nullptr);

// ---- numbers
/// The nearest half float; values outside of a half's range are cut to its largest, NaN gives 0.
uint16_t floatToHalf(float value);
float halfToFloat(uint16_t half);
/// Three linear values in 32 bits (9 bits each, a shared exponent); negative ones give 0.
uint32_t packRgb9e5(float r, float g, float b);
std::array<float, 3> unpackRgb9e5(uint32_t packed);

}  // namespace me
