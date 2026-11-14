#pragma once
// Heightmap files (editor only: library me_terrain_heightmap, linked by the terrain editor and
// terrain generators, never by games):
//
//   .raw / .r16  16-bit little endian samples, row major, square (as World Machine, Gaea, ...
//                write them); no header, so the side comes from the file size
//   .png         16-bit grayscale (8-bit and color PNGs are read too: their brightness)
//
// Rows run along z: row 0 is z = 0, the first sample of a row is x = 0 (flipX / flipZ turn
// files made the other way around). Value 0 is `minHeight` meters, 65535 is `maxHeight`.
// Importing resamples (bilinear) to the terrain's resolution, exporting writes one value per sample.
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
// The heightmap at a point: u, v in 0..1 across x and z (settings' flips applied), meters.
float sampleHeightmap(const Heightmap& map, float u, float v, const HeightmapSettings& settings);
// Heights (resolution x resolution) as a heightmap of the same size. autoRange: settings' min / max
// become the heights' own range (exact use of the 16 bits), otherwise they are used as they are.
Heightmap heightsToHeightmap(const std::vector<float>& heights, uint32_t resolution, HeightmapSettings& settings, bool autoRange);

}  // namespace me
