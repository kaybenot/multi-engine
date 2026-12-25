#include "TextureCompression.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include "basisu_bc7e_scalar.h"
#include "me/core/JobSystem.h"
#include "rgbcx.h"

namespace me {
namespace {

void initEncoders() {
    static std::once_flag once;
    std::call_once(once, [] {
        rgbcx::init();
        bc7e_scalar::bc7e_compress_block_init();
    });
}

// The 16 texels of a block; the picture's last row and column repeat beyond its edge.
void fetchBlock(const uint8_t* level, uint32_t width, uint32_t height, size_t texel, uint32_t bx, uint32_t by, uint8_t* out) {
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x) {
            const size_t sx = std::min(bx * 4 + x, width - 1), sy = std::min(by * 4 + y, height - 1);
            std::memcpy(out + (y * 4 + x) * texel, level + (sy * width + sx) * texel, texel);
        }
}

}  // namespace

bool compressTexture(TextureData& texture, TextureFormat format, TextureQuality quality, std::string* error) {
    const TextureFormat from = texture.format;
    if (!isCompressed(format) || from != (format == TextureFormat::BC6H ? TextureFormat::RGBA16F : TextureFormat::RGBA8)) {
        if (error) *error = std::string("cannot compress ") + textureFormatName(from) + " into " + textureFormatName(format);
        return false;
    }
    initEncoders();
    bc7e_scalar::bc7e_compress_block_params bc7;
    // not "perceptual": that trades the channels' errors for brightness, and data textures keep something else in each
    if (quality == TextureQuality::High) bc7e_scalar::bc7e_compress_block_params_init_basic(&bc7, false);
    else bc7e_scalar::bc7e_compress_block_params_init_veryfast(&bc7, false);
    const size_t texel = from == TextureFormat::RGBA16F ? 8 : 4;
    const size_t blockBytes = format == TextureFormat::BC1 ? 8 : 16;
    uint32_t w = texture.width, h = texture.height;
    for (auto& mip : texture.mips) {
        const size_t layerBytes = static_cast<size_t>(textureLevelBytes(from, w, h));
        if (mip.size() != layerBytes * texture.layers) {
            if (error) *error = "the texture's data does not match its size";
            return false;
        }
        const uint32_t across = (w + 3) / 4, down = (h + 3) / 4;
        std::vector<uint8_t> blocks(size_t{across} * down * blockBytes * texture.layers);
        JobSystem::instance().parallelFor(size_t{down} * texture.layers, 4, [&](size_t begin, size_t end, unsigned) {
            for (size_t row = begin; row < end; ++row) {
                const uint8_t* level = mip.data() + row / down * layerBytes;
                uint8_t* out = blocks.data() + row * across * blockBytes;
                for (uint32_t bx = 0; bx < across; ++bx, out += blockBytes) {
                    alignas(8) uint8_t texels[128];
                    alignas(8) uint8_t block[16];
                    fetchBlock(level, w, h, texel, bx, static_cast<uint32_t>(row % down), texels);
                    switch (format) {
                        case TextureFormat::BC1: rgbcx::encode_bc1(quality == TextureQuality::High ? 13 : 10, block, texels, true, false); break;
                        case TextureFormat::BC5: rgbcx::encode_bc5_hq(block, texels); break;
                        case TextureFormat::BC6H: {
                            uint16_t half[16][4], rgb[16][3];
                            std::memcpy(half, texels, sizeof half);
                            for (int i = 0; i < 16; ++i)
                                for (int c = 0; c < 3; ++c) rgb[i][c] = half[i][c] & 0x8000 ? uint16_t{0} : half[i][c];
                            encodeBc6h(rgb, block, quality);
                            break;
                        }
                        default: {
                            uint32_t pixels[16];
                            uint64_t bits[2];
                            std::memcpy(pixels, texels, sizeof pixels);
                            bc7e_scalar::bc7e_compress_blocks(1, bits, pixels, &bc7);
                            std::memcpy(block, bits, sizeof bits);
                        }
                    }
                    std::memcpy(out, block, blockBytes);
                }
            }
        });
        mip = std::move(blocks);
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    texture.format = format;
    return true;
}

}  // namespace me
