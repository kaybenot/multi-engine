#pragma once
// A bake as the game reads it (.lightmap, docs/design/lightmaps.md): a table of what it holds, then its pages, each a
// texture of its own that is read when the camera comes near.
//
// A page holds the light of objects near each other, every object in a rectangle of its own. An object is known by its mesh
// and where it stands, not by its entity: one that was moved after the bake simply has no light in here. Small versions of all
// pages (kLowScale times smaller each way), 16 to a texture, are always loaded: what is far away or still loading shows them.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "me/assets/Texture.h"
#include "me/core/Types.h"
#include "me/core/VirtualFiles.h"

namespace me::lightmaps {

inline constexpr uint32_t kLowScale = 4;                         // the small version of a page: this much smaller each way ...
inline constexpr uint32_t kLowsPerLayer = kLowScale * kLowScale; // ... so that this many fill a texture of a page's size

/// The rectangle of an object in a page, in texels. The mesh's second uv goes from the middle of its first texel to the middle
/// of its last, so that filtering never reads a neighbour. Everything is a multiple of 4: blocks belong to one object.
struct LightmapRect {
    uint32_t page = 0;
    uint16_t x = 0, y = 0, width = 4, height = 4;
};
/// uv in a texture = lightUv x scale + offset. low: in the texture of small versions the page is part of.
struct LightmapTransform {
    float scale[2], offset[2];
};
LightmapTransform lightmapTransform(const LightmapRect& rect, uint32_t pageSize, bool low);

struct LightmapObject {
    uint64_t mesh = 0;
    WorldPosition position;
    float axes[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // the mesh's x, y and z axis in the world, with the scale
    LightmapRect rect;
};

struct LightmapPage {
    WorldPosition min, max;  // of the objects in it
};

/// A Mixed light whose shadows are in the masks; its channel is its place in LightmapHeader::lights. Known by where it is, like
/// objects: a light that moved (the sun at another hour) no longer uses them.
struct LightmapLight {
    uint32_t type = 0;  // LightType
    WorldPosition position;
    Vec3 direction{0, -1, 0};
    uint32_t channel = 0;  // 0-3
};

enum class LightmapLayer : uint8_t {
    Light,      // BC6H: irradiance / pi x 0.25 (nits); not in a bake of occlusion alone
    Direction,  // BC7: how the light changes with the normal x 0.25 + 0.5 (occlusion alone: the open direction), a = openness
    Mask,       // BC7: how much of up to four lights comes past what stands still
};
inline constexpr uint32_t kLightmapLayers = 3;

struct LightmapHeader {
    uint32_t pageSize = 1024;
    bool has[kLightmapLayers] = {true, true, false};
    std::string name;  // of the bake: "Day"
    std::vector<LightmapPage> pages;
    std::vector<LightmapObject> objects;
    std::vector<LightmapLight> lights;
    struct Blob {
        uint64_t offset = 0, bytes = 0;
    };
    std::vector<Blob> blobs;  // per texture (pages, then low textures), per layer

    uint32_t lowTextures() const { return (static_cast<uint32_t>(pages.size()) + kLowsPerLayer - 1) / kLowsPerLayer; }
    uint32_t textures() const { return static_cast<uint32_t>(pages.size()) + lowTextures(); }
    uint64_t textureFileBytes() const;  // of one page, all its layers
};

/// The format of a layer in files.
TextureFormat lightmapFormat(LightmapLayer layer);

/// Writes a bake a texture at a time: a big map's does not have to fit into memory. The file replaces the old one at finish();
/// without it nothing changes.
class LightmapWriter {
public:
    LightmapWriter() = default;
    ~LightmapWriter();
    LightmapWriter(const LightmapWriter&) = delete;
    LightmapWriter& operator=(const LightmapWriter&) = delete;
    bool begin(const std::filesystem::path& file, LightmapHeader header, std::string* error = nullptr);
    /// Textures in any order, every layer the header has; `blocks` as textureLevelBytes(lightmapFormat(layer), pageSize, pageSize).
    bool add(uint32_t texture, LightmapLayer layer, const std::vector<uint8_t>& blocks, std::string* error = nullptr);
    bool finish(std::string* error = nullptr);

private:
    std::filesystem::path file_, temporary_;
    std::unique_ptr<struct LightmapWriterStream> stream_;
    LightmapHeader header_;
    size_t missing_ = 0;
};

bool readLightmapHeader(vfs::File& file, LightmapHeader& out, std::string* error = nullptr);
/// One layer of a texture, as stored.
bool readLightmapTexture(vfs::File& file, const LightmapHeader& header, uint32_t texture, LightmapLayer layer, TextureData& out);

}  // namespace me::lightmaps
