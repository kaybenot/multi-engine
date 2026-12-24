#pragma once
// Terrain generators: where the generated layer of a terrain's heights (TerrainData.h)
// and its masks come from. A generator lives in an optional package (me.terrain.graph: node
// graphs) and registers itself here while that package is on; the Terrain component only keeps a
// generic reference (Terrain::generator, generatorAsset, generatorSeed). Without the package the
// terrain keeps working on the heights and masks it was last generated with, and the inspector
// says that the generator's package is not enabled.
//
// The terrain editor is the host: it generates terrains (one undo step: the generated layer and
// the masks change, the sculpting, painting, holes and volumes stay), shows live previews and
// regenerates terrains whose generator's source was saved (when they ask for it).
//
// Everything is in world space: a generator gets where the terrain is and how large, so terrains
// side by side that use the same source and seed join without seams.
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"
#include "me/terrain/TerrainData.h"

namespace me {

struct TerrainGeneratorRequest {
    uint64_t asset = 0;          // the generator's source (Terrain::generatorAsset)
    uint32_t seed = 1;
    Vec3 origin;                 // world position of the terrain's corner (heights are above its y)
    float size = 0.0f;           // meters per side
    uint32_t resolution = 0;     // height samples per side
    uint32_t maskResolution = 0; // mask texels per side (the paint resolution; 0: no masks wanted)
    bool preview = false;        // a live preview: lower quality is fine
    // The terrain's generated layer as it is (resolution^2; nullptr: none). A generator may build
    // on it (refine an imported heightmap). Valid until the terrain changes.
    const std::vector<float>* current = nullptr;
};

struct TerrainGeneratorResult {
    std::vector<float> heights;      // resolution^2, row major, meters above the terrain's corner
    std::vector<TerrainMask> masks;  // maskResolution^2 each
    std::string error;               // empty: it worked
};

class TerrainGenerator {
public:
    virtual ~TerrainGenerator() = default;
    virtual const char* type() const = 0;         // stored in Terrain::generator, e.g. "me.terrain.graph"
    virtual const char* displayName() const = 0;  // English (the editor translates it)
    virtual const char* assetExtension() const = 0;  // files it generates from, e.g. ".terraingraph"
    // Grows when the same source gives other heights than before: what games generated earlier is made again.
    virtual uint32_t version() const { return 1; }
    // Fills `out`; false (with out.error) when it cannot. In games on any thread, several at a time.
    virtual bool generate(const TerrainGeneratorRequest& request, TerrainGeneratorResult& out) = 0;
};

// A terrain that a generator's window may show results on (TerrainGeneratorHost::terrains).
struct GeneratedTerrain {
    uint32_t entity = 0;
    std::string name;
    TerrainGeneratorRequest request;  // what generating it asks for (full quality)
};

// What the terrain editor offers to generator packages.
class TerrainGeneratorHost {
public:
    virtual ~TerrainGeneratorHost() = default;
    // Terrains of the edited scene that use a source (0: every terrain). Without their heights
    // (request.current): a world may have thousands of terrains that are not loaded.
    virtual std::vector<GeneratedTerrain> terrains(uint64_t asset) = 0;
    // The generated layer of one of them (loads it; nullptr: none). Valid until the terrain changes.
    virtual const std::vector<float>* generatedLayer(uint32_t entity) = 0;
    // The terrain selected in the scene (0: none).
    virtual uint32_t selectedTerrain() = 0;
    // Generates a terrain from its own generator settings: one undo step. False: see the log.
    virtual bool generate(uint32_t entity) = 0;
    // A live preview on a terrain (its heights are shown, not kept): a result of any resolution,
    // stretched over the terrain. endPreview puts back what it had.
    virtual void preview(uint32_t entity, const TerrainGeneratorResult& result, uint32_t resolution) = 0;
    virtual void endPreview(uint32_t entity) = 0;
    // A source was saved: terrains using it that regenerate on save do so.
    virtual void sourceSaved(uint64_t asset) = 0;
};

// The generators of the packages that are on, and the host (the terrain editor).
class ME_EXPORT TerrainGenerators {
public:
    static TerrainGenerators& instance();
    void add(TerrainGenerator* generator);
    void remove(TerrainGenerator* generator);
    TerrainGenerator* find(std::string_view type) const;
    const std::vector<TerrainGenerator*>& all() const { return generators_; }
    void setHost(TerrainGeneratorHost* host) { host_ = host; }
    TerrainGeneratorHost* host() const { return host_; }

private:
    std::vector<TerrainGenerator*> generators_;
    TerrainGeneratorHost* host_ = nullptr;
};

}  // namespace me
