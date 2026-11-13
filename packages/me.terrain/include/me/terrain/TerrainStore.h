#pragma once
// Where terrains live in a process: one TerrainData / TerrainMaterial per asset, loaded on first
// use from the project's assets (me::activeAssets()) and shared by everything that reads them -
// the renderer, physics queries, C#, the editor's brushes. The editor edits these objects in
// place (the renderer picks the changes up through TerrainData::changesSince) and saves them.
//
// Game processes load terrains read only (final data only, TerrainData::load runtimeOnly); the
// editor switches the store to editing first (setEditing) and gets the base data too.
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainComponents.h"
#include "me/terrain/TerrainData.h"
#include "me/terrain/TerrainMaterial.h"

namespace me {

class World;

enum class TerrainDebugView : int { None = 0, Slope = 1, Lod = 2, Layers = 3, Wireframe = 4 };

class ME_EXPORT TerrainStore {
public:
    static TerrainStore& instance();

    void setEditing(bool editing);
    bool editing() const { return editing_; }

    // nullptr when the asset is missing or not a terrain.
    std::shared_ptr<TerrainData> data(uint64_t asset);
    // asset 0 (or a missing one): the default material.
    std::shared_ptr<TerrainMaterial> material(uint64_t asset);
    void put(uint64_t asset, std::shared_ptr<TerrainData> data);
    void putMaterial(uint64_t asset, std::shared_ptr<TerrainMaterial> material);
    void materialChanged(uint64_t asset);  // after editing it in place: bumps its version, marks it unsaved

    // Writes the .terrain file and its collision file (Library/Imported/<id>.hcol).
    bool save(uint64_t asset, std::string* error = nullptr);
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

private:
    std::mutex mutex_;
    std::unordered_map<uint64_t, std::shared_ptr<TerrainData>> data_;
    std::unordered_map<uint64_t, std::shared_ptr<TerrainMaterial>> materials_;
    std::unordered_set<uint64_t> missing_;  // tried and failed (not retried until fileChanged)
    std::unordered_set<uint64_t> unsavedMaterials_;
    std::shared_ptr<TerrainMaterial> default_;
    bool editing_ = false;
    TerrainDebugView debugView_ = TerrainDebugView::None;
    uint64_t generation_ = 1;
};

// A terrain of a world: its entity, where its corner is, its component and data.
struct TerrainInstance {
    uint32_t entity = 0;
    Vec3 origin;
    Terrain terrain;
    std::shared_ptr<TerrainData> data;
};
ME_EXPORT std::vector<TerrainInstance> terrainsIn(const World& world);

// The terrain under (or over) a world position: the first terrain whose square contains x / z.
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
ME_EXPORT TerrainSample sampleTerrain(const World& world, Vec3 position, bool layers = true);
// The first terrain hit by a world ray (distance along the normalized direction).
ME_EXPORT bool raycastTerrain(const World& world, Vec3 origin, Vec3 direction, float maxDistance, float& distance, uint32_t& entity);

}  // namespace me
