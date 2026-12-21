#pragma once
// Height field collision files (.hcol): what a terrain collides with (package me.terrain writes
// one per terrain into Library/Imported/<id>.hcol; the dedicated server gets these, like the
// .col files of mesh colliders). The physics package turns entities with a Terrain component
// into static Jolt height fields made from them.
//
// Header only, so writers do not link physics.
//
//   "MEHCOL" + version byte, uint32 samples per side, float cell size (meters), then
//   samples^2 floats: heights in meters above the entity, row major (z * samples + x); a hole is
//   kHeightFieldHole (no collision around that sample). Little endian.
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "me/core/VirtualFiles.h"

namespace me {

struct HeightFieldCollision {
    uint32_t samples = 0;    // per side
    float cellSize = 1.0f;   // meters between samples
    std::vector<float> heights;
};

inline constexpr uint8_t kHeightFieldVersion = 1;
inline constexpr float kHeightFieldHole = FLT_MAX;

inline bool writeHeightFieldCollision(const std::filesystem::path& path, const HeightFieldCollision& hf, std::string* error = nullptr) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    if (hf.heights.size() != size_t{hf.samples} * hf.samples) {
        if (error) *error = "height field: wrong sample count";
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    const char magic[7] = {'M', 'E', 'H', 'C', 'O', 'L', static_cast<char>(kHeightFieldVersion)};
    out.write(magic, 7);
    out.write(reinterpret_cast<const char*>(&hf.samples), 4);
    out.write(reinterpret_cast<const char*>(&hf.cellSize), 4);
    out.write(reinterpret_cast<const char*>(hf.heights.data()), static_cast<std::streamsize>(hf.heights.size() * sizeof(float)));
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    return true;
}

inline bool readHeightFieldCollision(const std::filesystem::path& path, HeightFieldCollision& hf, std::string* error = nullptr) {
    vfs::IStream in(path);  // loose, or in a game build's content package
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    char magic[7] = {};
    in.read(magic, 7);
    in.read(reinterpret_cast<char*>(&hf.samples), 4);
    in.read(reinterpret_cast<char*>(&hf.cellSize), 4);
    if (!in || std::memcmp(magic, "MEHCOL", 6) != 0 || static_cast<uint8_t>(magic[6]) != kHeightFieldVersion || hf.samples < 2 ||
        hf.samples > 8193 || !(hf.cellSize > 0.0f)) {
        if (error) *error = path.string() + ": not a height field";
        return false;
    }
    hf.heights.resize(size_t{hf.samples} * hf.samples);
    in.read(reinterpret_cast<char*>(hf.heights.data()), static_cast<std::streamsize>(hf.heights.size() * sizeof(float)));
    if (!in) {
        if (error) *error = path.string() + ": truncated";
        return false;
    }
    return true;
}

}  // namespace me
