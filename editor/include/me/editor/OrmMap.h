#pragma once
// Packs separate occlusion, roughness and metallic images into the one ORM map materials read (red: occlusion, green:
// roughness, blue: metallic, as in glTF; alpha: height): one texture to load and sample instead of three or four.
// docs/design/material-maps.md
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace me::editor {

// One channel of an image (PNG, JPG, TGA, BMP, HDR). Without an image the map gets white: the material's value counts.
struct OrmSource {
    std::filesystem::path file;
    std::vector<uint8_t> data;  // the image file's bytes, when it is not a file of its own
    int channel = 0;            // 0-3: red, green, blue, alpha
    bool invert = false;        // a smoothness (gloss) image used as roughness
    bool empty() const { return file.empty() && data.empty(); }
};

struct OrmSources {
    OrmSource occlusion, roughness, metallic;
    OrmSource height;  // in alpha: which parts stand out where layers of textures meet (Layered Lit). Without it alpha is 1
};

// Writes the packed image as a PNG, as large as the largest of the images (smaller ones are scaled up). False when an
// image cannot be read or the file cannot be written.
bool writeOrmMap(const OrmSources& sources, const std::filesystem::path& target, std::string* error);

}  // namespace me::editor
