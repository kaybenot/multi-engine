#pragma once
// What was painted onto the vegetation of one terrain (a .vegmap file): for each plant that was painted, a value per
// texel. 128 leaves the plant's rules alone, less removes some (0: nothing grows), more adds some whatever the rules
// say (255: every place is taken). Plants nobody painted take no space.
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/core/Export.h"
#include "me/terrain/TerrainData.h"

namespace me {

class ME_EXPORT VegetationMap {
public:
    static constexpr uint8_t kNeutral = 128;
    static constexpr uint32_t kMinResolution = 16;
    static constexpr uint32_t kMaxResolution = 16384;

    void create(uint32_t resolution);
    uint32_t resolution() const { return resolution_; }
    bool valid() const { return resolution_ >= kMinResolution; }

    // The values of a plant (resolution^2, row major), nullptr: not painted.
    const std::vector<uint8_t>* values(uint32_t plant) const;
    std::vector<uint8_t>& paint(uint32_t plant);  // writers call changed() afterwards
    void remove(uint32_t plant);                  // everything back to its rules
    std::vector<uint32_t> plants() const;
    // At a place of the terrain, u and v from 0 to 1: -1 (nothing) .. 0 (as the rules say) .. 1 (every place), bilinear.
    float value(uint32_t plant, float u, float v) const;

    // `texels` changed. Consumers ask changesSince() with the version they made something from: false when that is
    // too long ago (take everything).
    void changed(const TerrainRect& texels);
    uint64_t version() const { return version_; }
    bool changesSince(uint64_t version, TerrainRect& texels) const;

    bool save(const std::filesystem::path& file, std::string* error = nullptr) const;
    bool load(const std::filesystem::path& file, std::string* error = nullptr);
    size_t bytes() const;

private:
    uint32_t resolution_ = 0;
    std::unordered_map<uint32_t, std::vector<uint8_t>> values_;
    struct Change {
        uint64_t version;
        TerrainRect texels;
    };
    std::deque<Change> changes_;
    uint64_t version_ = 1, oldestKnown_ = 1;
};

}  // namespace me
