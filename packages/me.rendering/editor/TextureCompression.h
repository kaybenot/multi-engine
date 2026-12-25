#pragma once
// Compresses textures into the blocks graphics cards sample (docs/design/texture-compression.md): an import step, also for
// what the editor bakes (lightmaps, reflection probes: BC6H). Runs on all threads of the JobSystem.
#include <cstdint>
#include <string>

#include "me/assets/Texture.h"

namespace me {

enum class TextureQuality : uint8_t {
    Normal,
    High,  // about four times slower, for pictures where a gradient shows blocks
};

/// RGBA8 -> BC1, BC5 or BC7; RGBA16F -> BC6H (negative values become 0, alpha is dropped). Every mip and layer, in place.
/// False when the format does not fit the texture's.
bool compressTexture(TextureData& texture, TextureFormat format, TextureQuality quality = TextureQuality::Normal, std::string* error = nullptr);

/// One BC6H block (unsigned) of 16 texels, row by row: half floats without a sign (0..0x7BFF), r g b.
void encodeBc6h(const uint16_t (&texels)[16][3], uint8_t (&block)[16], TextureQuality quality = TextureQuality::Normal);

}  // namespace me
