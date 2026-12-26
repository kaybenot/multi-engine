#pragma once
// A texture whose levels of detail are read one by one (docs/design/texture-streaming.md): what its file says about it, and
// the small levels ("tail"), which are in memory while the texture is used. The big ones are read when something near or
// large on the screen shows them.
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "me/assets/Texture.h"

namespace me {

struct TextureFile {
    static constexpr uint32_t kMaxLevels = 16;
    /// Levels whose longer side is at most this are the tail...
    static constexpr uint32_t kTailSide = 128;
    /// ... and textures of at most this many bytes are nothing but tail.
    static constexpr uint64_t kSmallBytes = 128 * 1024;

    std::filesystem::path path;
    uint32_t width = 0, height = 0;    // of level 0
    TextureFormat stored = TextureFormat::RGBA8;  // in the file
    TextureFormat format = TextureFormat::RGBA8;  // as the device gets it (blocks it cannot sample are unpacked: setBlockSupport)
    bool srgb = true;
    bool lightProfile = false;
    uint32_t levels = 0;
    std::array<uint64_t, kMaxLevels> offsets{};  // of each level in the file
    uint32_t tailLevel = 0;            // the first level of `tail`
    TextureData tail;                  // levels tailLevel.. as the device gets them; its width and height are tailLevel's

    uint32_t levelWidth(uint32_t level) const { return width >> level ? width >> level : 1; }
    uint32_t levelHeight(uint32_t level) const { return height >> level ? height >> level : 1; }
    /// Bytes of a level as the device gets it, and of a texture that starts with it.
    uint64_t levelBytes(uint32_t level) const { return textureLevelBytes(format, levelWidth(level), levelHeight(level)); }
    uint64_t bytesFrom(uint32_t level) const;
    /// Rows of a level as they are stored and read: of blocks, or of texels.
    uint32_t levelRows(uint32_t level) const { return isCompressed(stored) ? (levelHeight(level) + 3) / 4 : levelHeight(level); }
    /// The device can have a texture whose largest level is this one (WebGPU: blocks only in sides that are multiples of 4).
    bool canStart(uint32_t level) const;
};

/// Reads what the file says and its tail. Layers and cube maps are not read level by level: `levels` is 0 then (readTexture
/// reads them). False when the file is missing or broken.
bool readTextureFile(const std::filesystem::path& path, TextureFile& out, std::string* error = nullptr);
/// Reads one level into `dst` (levelBytes(level) bytes), unpacked when the device needs that. Any thread.
bool readTextureLevel(const TextureFile& file, uint32_t level, void* dst, std::string* error = nullptr);
/// Some rows of a level (TextureFile::levelRows) into `dst`, which is where the whole level goes.
bool readTextureRows(const TextureFile& file, uint32_t level, uint32_t firstRow, uint32_t rows, void* dst, std::string* error = nullptr);
/// All of it, as readTextureForDevice gives it.
bool readTextureLevels(const TextureFile& file, TextureData& out, std::string* error = nullptr);

}  // namespace me
