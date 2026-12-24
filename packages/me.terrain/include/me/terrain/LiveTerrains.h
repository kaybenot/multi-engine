#pragma once
// Terrains that are changed while the game runs: in-memory copies of terrains, each for one world, with an id of its own.
// The Terrain component of that world's entity names the copy, so the store, the renderer, physics and vegetation find the
// changed ground like any other, and other worlds of the process (the server's, another map's) keep theirs.
//
// A copy is what is in the file plus TerrainPatches: apply() replaces what a patch did before, and every sample under it
// is worked out from the original again. The server and the clients therefore get the same heights bit for bit, whatever
// was changed in which order.
//
// Reading from another thread than the world's: hold reading(id) meanwhile.
#include <cstdint>
#include <memory>
#include <shared_mutex>

#include "me/core/Export.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"

namespace me {

struct TerrainInfo;

class ME_EXPORT LiveTerrains {
public:
    static LiveTerrains& instance();

    // A copy of a terrain; 0: its data is not in memory. (What it stands for: originalAsset(), AssetAliases.h.)
    uint64_t make(uint64_t original, const TerrainInfo& info, const TerrainData& data);
    void remove(uint64_t id);
    bool has(uint64_t id) const;

    std::shared_ptr<TerrainData> data(uint64_t id) const;  // nullptr: no copy has this id
    std::shared_ptr<const TerrainData> lod(uint64_t id, uint32_t level);  // made when first asked for, then kept in step
    bool info(uint64_t id, TerrainInfo& out) const;
    // While one exists, the copy stays and does not change.
    struct Reading {
        std::shared_ptr<const void> keep;
        std::shared_lock<std::shared_mutex> lock;
    };
    Reading reading(uint64_t id) const;  // empty for other terrains

    // The samples under a patch, whose corner is sample (x, z) = 16 * (px, pz): as the patch says, or as they were (nullptr).
    void apply(uint64_t id, int px, int pz, const TerrainPatch* patch);
    // The height, hole and so on of a sample before any patch.
    struct Original {
        float height = 0.0f;
        bool hole = false;
    };
    Original original(uint64_t id, int x, int z) const;

    // The nearest sample of a paint texel.
    static int sampleOfTexel(int texel, uint32_t resolution, uint32_t paintResolution);

private:
    LiveTerrains();
    ~LiveTerrains();  // (in the source file: Impl is complete there)
    LiveTerrains(const LiveTerrains&) = delete;
    LiveTerrains& operator=(const LiveTerrains&) = delete;
    struct Impl;
    struct Live;
    std::shared_ptr<Live> find(uint64_t id) const;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me
