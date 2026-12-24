#pragma once
// Heightmaps and their files. Reading and writing files is for the editor only (library me_terrain_heightmap, linked by the
// terrain editor and the editor part of terrain generators, never by games):
//
//   .raw / .r16  16-bit little endian samples, row major, square (as World Machine, Gaea, ...
//                write them); no header, so the side comes from the file size
//   .png         16-bit grayscale (8-bit and color PNGs are read too: their brightness)
//
// Rows run along z: row 0 is z = 0, the first sample of a row is x = 0 (flipX / flipZ turn
// files made the other way around). Value 0 is `minHeight` meters, 65535 is `maxHeight`.
// Importing resamples (bilinear) to the terrain's resolution, exporting writes one value per sample.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace me {

struct Heightmap {
    uint32_t width = 0, height = 0;
    std::vector<uint16_t> values;  // row major
};

struct HeightmapSettings {
    float minHeight = 0.0f;    // meters for value 0
    float maxHeight = 600.0f;  // meters for value 65535
    bool flipX = false;
    bool flipZ = false;
};

bool readHeightmap(const std::filesystem::path& file, Heightmap& out, std::string* error = nullptr);
// .png: 16-bit grayscale (stored without compression), anything else: 16-bit RAW.
bool writeHeightmap(const std::filesystem::path& file, const Heightmap& map, std::string* error = nullptr);

// Heights in meters, resolution x resolution, bilinear from the heightmap.
std::vector<float> heightmapToHeights(const Heightmap& map, uint32_t resolution, const HeightmapSettings& settings);
// The heightmap at a point: u, v in 0..1 across x and z (settings' flips applied), meters. (Inline: terrain graphs in games use it.)
inline float sampleHeightmap(const Heightmap& m, float u, float v, const HeightmapSettings& s) {
    if (m.width == 0 || m.height == 0) return s.minHeight;
    if (s.flipX) u = 1.0f - u;
    if (s.flipZ) v = 1.0f - v;
    const float x = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(m.width - 1), y = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(m.height - 1);
    const int x0 = static_cast<int>(x), y0 = static_cast<int>(y);
    const float tx = x - static_cast<float>(x0), ty = y - static_cast<float>(y0);
    const auto value = [&m](int px, int py) {
        px = std::clamp(px, 0, static_cast<int>(m.width) - 1);
        py = std::clamp(py, 0, static_cast<int>(m.height) - 1);
        return static_cast<float>(m.values[static_cast<size_t>(py) * m.width + static_cast<size_t>(px)]);
    };
    const float top = value(x0, y0) + (value(x0 + 1, y0) - value(x0, y0)) * tx;
    const float bottom = value(x0, y0 + 1) + (value(x0 + 1, y0 + 1) - value(x0, y0 + 1)) * tx;
    return s.minHeight + (top + (bottom - top) * ty) / 65535.0f * (s.maxHeight - s.minHeight);
}
// Heights (resolution x resolution) as a heightmap of the same size. autoRange: settings' min / max
// become the heights' own range (exact use of the 16 bits), otherwise they are used as they are.
Heightmap heightsToHeightmap(const std::vector<float>& heights, uint32_t resolution, HeightmapSettings& settings, bool autoRange);

}  // namespace me
