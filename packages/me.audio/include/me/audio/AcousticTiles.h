#pragma once
// Baked acoustics in tiles: a large AcousticProbes volume (an open world, a long level) is baked as a grid of smaller
// ones into one .acoustics file, and a client keeps only the tiles around its listener in memory.
//
// The file: the header readAcousticProbeInfo() reads ("MEAC", version 2, flags, order, probes, the whole volume), then
//   u32 tiles, and for each: 14 floats (its volume, the overlap included), u32 probes, u64 offset, u64 size
//   the tiles' data, each what Spatializer::bake() made of that volume (a version 1 file of its own)
// A version 1 file is one tile: the whole file.
//
// Neighbouring tiles overlap by `overlap` meters: paths are found inside one tile, so a sound up to that far beyond a
// tile's border is still heard around corners from inside it. Baking the paths of n probes takes time and memory of the
// order of n x n, so tiles also make large volumes possible at all.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "me/audio/Spatializer.h"

namespace me::vfs {
class File;
}

namespace me::audio {

struct AcousticTile {
    AcousticProbeVolume volume;
    int probes = 0;
    uint64_t offset = 0, size = 0;  // bytes in the file
};

struct AcousticProbeFile {
    AcousticProbeInfo info;  // of the whole volume
    std::vector<AcousticTile> tiles;
};

// The header and the table of tiles (not their data). False: not such a file, or damaged.
bool readAcousticProbeFile(vfs::File& file, AcousticProbeFile& out);

// The volumes to bake: along its two horizontal axes the volume is cut into equal pieces of at most `tileSize` meters, each
// grown by `overlap` towards its neighbours (not beyond the volume). tileSize 0, or a volume no larger: the volume itself.
std::vector<AcousticProbeVolume> splitAcousticVolume(const AcousticProbeVolume& volume, float tileSize, float overlap);

// Meters from a point to the volume (0: inside).
float distanceToVolume(const AcousticProbeVolume& volume, Vec3 point);

// Bakes one volume (AudioEngine::bakeAcoustics, Spatializer::bake).
using AcousticBaker =
    std::function<bool(const AcousticBakeInput& input, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* error)>;

// Bakes input.volume in tiles; out.data is the file (version 1 when it is one tile). Tiles without a floor are left out.
bool bakeAcousticTiles(const AcousticBaker& bake, const AcousticBakeInput& input, float tileSize, float overlap, AcousticBakeResult& out,
                       const std::function<bool(float)>& progress = {}, std::string* error = nullptr);

}  // namespace me::audio
