#pragma once
// Where terrains live in a process: one TerrainData / TerrainMaterial per asset, loaded on first
// use from the project's assets (me::activeAssets()) and shared by everything that reads them -
// the renderer, physics queries, C#, the editor's brushes. The editor edits these objects in
// place (the renderer picks the changes up through TerrainData::changesSince) and saves them.
//
// The objects are assets of the AssetManager (me/assets/AssetManager.h): it reads the files, counts
// their memory and preloads them with a map. Their files are not watched: what is edited in memory is
// never replaced behind the editor's back (fileChanged() says when a file is to be read again), and
// while the store is editing it holds on to everything it handed out, so nothing is dropped either.
//
// A terrain far away is drawn from a coarser copy (TerrainData::lod): the store writes one file per level
// next to the collision file (Library/Imported/<id>.<level>.tlod) and hands them out like terrains, loaded in
// the background. What a world has where, without loading any of it: TerrainTiles.h.
//
// Game processes load terrains read only (final data only, TerrainData::load runtimeOnly); the
// editor switches the store to editing first (setEditing) and gets the base data too.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/AssetManager.h"
#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"

namespace me {

class World;

struct ProjectSettings;

// Project Settings > Terrain (ProjectSettings/Terrain.json): defaults a game may set to whatever it needs.
struct TerrainSettings {
    static constexpr const char* kSection = "Terrain";
    // m from the camera within which a terrain is drawn from its full data; the next copies (half the samples
    // a side each) reach twice as far each. Terrain::detail multiplies it. 0: always the full data.
    float fullDetailDistance = 1000.0f;
    // Terrain data kept in memory that nothing uses now (MB); 0: no limit.
    uint32_t memoryMegabytes = 512;
    // Copied to the GPU per frame while terrains come closer (MB): less is smoother, more is there sooner.
    uint32_t uploadMegabytes = 8;
    // Files of generated terrains kept on disk (MB), those made longest ago go first; 0: no limit.
    uint32_t cacheMegabytes = 4096;
    // m within which players are sent the changes of the ground (TerrainChanges.h): digging farther away is not seen
    // until they come closer. 0: the view distance of the network settings.
    float changesDistance = 500.0f;

    void read(const nlohmann::json& j);
    nlohmann::json write() const;
};

// What is known of a terrain without loading it (its file's header).
struct TerrainInfo {
    uint32_t resolution = 0;  // 0: no such terrain
    float size = 0.0f;        // m per side
    float minHeight = 0.0f, maxHeight = 0.0f;  // at least the range of its heights
    uint32_t lods = 1;        // levels there are files for (1: only the terrain itself)
    bool valid() const { return resolution != 0; }
};

enum class TerrainDebugView : int { None = 0, Slope = 1, Lod = 2, Layers = 3, Wireframe = 4 };

class ME_EXPORT TerrainStore {
public:
    static TerrainStore& instance();

    void setEditing(bool editing);
    bool editing() const { return editing_; }

    // nullptr when the asset is missing or not a terrain.
    std::shared_ptr<TerrainData> data(uint64_t asset);
    // The same without waiting: starts loading it in the background, nullptr until it is there.
    std::shared_ptr<TerrainData> request(uint64_t asset);
    // Only if it is in memory now.
    std::shared_ptr<const TerrainData> loaded(uint64_t asset) const;
    // A coarser copy (level 1 .. info().lods - 1), loading in the background: nullptr until it is there.
    // wait: read before this returns.
    std::shared_ptr<const TerrainData> lod(uint64_t asset, uint32_t level, bool wait = false);
    TerrainInfo info(uint64_t asset);
    // asset 0 (or a missing one): the default material.
    std::shared_ptr<TerrainMaterial> material(uint64_t asset);
    void put(uint64_t asset, std::shared_ptr<TerrainData> data);
    void putMaterial(uint64_t asset, std::shared_ptr<TerrainMaterial> material);
    void materialChanged(uint64_t asset);  // after editing it in place: bumps its version, marks it unsaved

    // Writes the .terrain file and what is made from it (Library/Imported): the collision file (<id>.hcol) and
    // the coarser copies (<id>.<level>.tlod).
    bool save(uint64_t asset, std::string* error = nullptr);
    // The files of Library/Imported that belong to a terrain. False: no such asset.
    struct DerivedFiles {
        std::filesystem::path terrain, collision;
        std::vector<std::filesystem::path> lods;  // level 1, 2, ... (empty: too small for copies)
    };
    static bool derivedFiles(const AssetDatabase& assets, uint64_t asset, DerivedFiles& out);
    // Makes those again that are missing or older than the terrain's file (a project fresh from version control,
    // a pull). Reads and writes files only: any thread. False: nothing was to do, or it failed (error).
    static bool updateDerivedFiles(const DerivedFiles& files, std::string* error = nullptr);
    static bool writeLods(const AssetDatabase& assets, uint64_t asset, const TerrainData& data, std::string* error = nullptr);
    static std::filesystem::path lodFile(const AssetDatabase& assets, uint64_t asset, uint32_t level);
    // Editing keeps every terrain that was looked at; this lets go of those without changes that nobody asked
    // for in the last `seconds`, and of the ones used longest ago while they take more than the memory limit
    // (they are read again when needed).
    void releaseUnused(double seconds);

    void configure(const TerrainSettings& settings);
    TerrainSettings settings() const;
    bool saveMaterial(uint64_t asset, std::string* error = nullptr);
    std::vector<uint64_t> unsavedData();
    std::vector<uint64_t> unsavedMaterials();
    // A file changed on disk (git, another program): read again on next use - unless edited here.
    void fileChanged(uint64_t asset);
    void clear();

    // What the renderer shows on terrains (editor: Gizmos menu).
    void setDebugView(TerrainDebugView view) { debugView_ = view; }
    TerrainDebugView debugView() const { return debugView_; }
    // Bumped whenever an object is replaced (renderers drop what they built from the old one).
    uint64_t generation() const { return generation_; }
    // A number for the version of a material that is loaded now (versions must not repeat across reloads).
    uint64_t materialVersionBase() const { return generation_ << 32; }

    // The loaders: the package registers them when it starts, the store when nobody did (tests, tools).
    static void registerLoaders();
    static void unregisterLoaders();

private:
    mutable std::mutex mutex_;
    // while editing: everything handed out (it stays in memory; unsavedData() looks through it)
    std::unordered_map<uint64_t, AssetRef<TerrainData>> data_;
    std::unordered_map<uint64_t, std::chrono::steady_clock::time_point> used_;  // ... and when it was last asked for
    std::unordered_map<uint64_t, AssetRef<TerrainMaterial>> materials_;
    struct KnownInfo {
        TerrainInfo info;
        std::chrono::steady_clock::time_point checked;
        FileStamp stamp = 0;
    };
    std::unordered_map<uint64_t, KnownInfo> infos_;
    TerrainSettings settings_;
    std::unordered_set<uint64_t> unsavedMaterials_;
    std::shared_ptr<TerrainMaterial> default_;
    std::atomic<bool> editing_{false};
    TerrainDebugView debugView_ = TerrainDebugView::None;
    std::atomic<uint64_t> generation_{1};
};

// A terrain of a world: its entity, where its corner is, its component and data.
struct TerrainInstance {
    uint32_t entity = 0;
    WorldPosition origin;
    Terrain terrain;
    std::shared_ptr<TerrainData> data;
};
// Loads every terrain of the world: for a part of a large world see terrainsNear.
ME_EXPORT std::vector<TerrainInstance> terrainsIn(const World& world);
// Only those whose square comes within `reach` m of a point on the ground plane.
ME_EXPORT std::vector<TerrainInstance> terrainsNear(const World& world, const WorldPosition& position, float reach);

// The terrain under (or over) a world position (the terrain's data is loaded if it is not in memory): the first terrain whose square contains x / z.
struct TerrainSample {
    bool found = false;
    bool hole = false;
    float height = 0.0f;       // world y of the ground
    Vec3 normal{0, 1, 0};
    float slope = 0.0f;        // degrees
    uint32_t entity = 0;
    uint32_t layer = 0;        // the strongest layer (footsteps, effects)
    float weights[TerrainData::kMaxLayers] = {};
    uint64_t material = 0;     // the terrain's material asset (layer names)
};
// layers: also the layer weights (slower).
ME_EXPORT TerrainSample sampleTerrain(const World& world, const WorldPosition& position, bool layers = true);
// The height of the ground (world y) from what is in memory: the terrain's data, or else its coarsest copy (which
// is read in the background). Never waits and keeps nothing loaded: for what is only drawn. False: not known (yet).
ME_EXPORT bool terrainHeightInMemory(const World& world, double x, double z, float& height);
// Starts loading the terrains within `reach` m of a point in the background, several at a time. True when all are
// there: queries about them do not wait. (They stay as long as the memory limit allows: call it until it is true.)
ME_EXPORT bool loadTerrains(const World& world, const WorldPosition& position, float reach);
// The first terrain hit by a world ray (distance along the normalized direction).
ME_EXPORT bool raycastTerrain(const World& world, const WorldPosition& origin, Vec3 direction, float maxDistance, float& distance, uint32_t& entity);

}  // namespace me
