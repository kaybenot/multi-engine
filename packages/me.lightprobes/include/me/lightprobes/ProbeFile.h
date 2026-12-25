#pragma once
// .lightprobes files: the baked light of one LightProbeVolume (docs/design/light-probes.md, "The file"). Positions are from
// the volume's entity, in its axes, so the light goes wherever the entity goes, and every copy of a prefab shares one file.
// The light is stored tile by tile (render::ProbeTile): of a large file only the tiles around the camera are read.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "me/core/Types.h"
#include "me/render/ProbeGrid.h"

namespace me::lightprobes {

struct BakedProbes {
    std::shared_ptr<const render::ProbeGrid> grid;
    Vec3 corner;             // the first probe, from the entity
    // what it was baked from, for the editor: the volume's own settings (a change of them asks for a new bake)
    Vec3 size, center;
    float spacing = 1.0f, widest = 0.0f;
    uint32_t placement = 0;
    uint32_t followDay = 0;  // 1: it follows the sky and the sun (ProbeTile::response)
    uint32_t samples = 0;    // paths per probe
    uint32_t probes = 0;     // measured (bricks side by side store those between them more than once)
    uint32_t inWalls = 0;    // probes inside of walls

    uint64_t tileBytes = 0;  // of all tiles, in memory or not
    size_t bytes() const { return sizeof(*this) + (grid ? static_cast<size_t>(grid->bytes()) : 0); }  // in memory
};

bool saveProbes(const BakedProbes& probes, const std::filesystem::path& file, std::string* error = nullptr);
/// With all of its tiles. None (and `error`) for a file that is no .lightprobes file, is damaged or comes from a newer engine.
std::shared_ptr<BakedProbes> loadProbes(const std::filesystem::path& file, std::string* error = nullptr);
/// The same, but of a file with more than `whole` bytes the tiles are read when they are asked for (ProbeGrid::source).
std::shared_ptr<BakedProbes> openProbes(const std::filesystem::path& file, std::string* error = nullptr, uint64_t whole = uint64_t{8} << 20);
/// Both from and to memory (only the tiles that are in it).
std::string writeProbes(const BakedProbes& probes);
std::shared_ptr<BakedProbes> readProbes(const std::string& bytes, std::string* error = nullptr);

/// The baked light of an asset: none while it is read in the background (`wait`: read at once).
std::shared_ptr<const BakedProbes> probesOf(uint64_t asset, bool wait = false);
/// The editor baked it anew, or its file changed.
void putProbes(uint64_t asset, std::shared_ptr<BakedProbes> probes);
void probesChanged(uint64_t asset);
void unregisterProbeLoader();

}  // namespace me::lightprobes
