#pragma once
// Light probes on the GPU (docs/design/light-probes.md, shaders/lib/me_probes.slang): the bricks of the tiles around the cameras in
// shared textures, and a table that leads a place to its volumes, tiles and bricks. Bindings 26-28 of the frame set. Tiles that
// keep what they get of the sky and the sun (ProbeTile::response) are lit anew here as those change, on the job system.
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ProbeScreen.h"
#include "me/render/ProbeGrid.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class ProbeLights {
public:
    static constexpr uint32_t kRow = 1024;   // texels of a line of the table (ME_PROBE_ROW)
    static constexpr uint32_t kBlock = 64;   // rows (texels) are handed out in blocks of

    bool init(rhi::Device& device, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    // This view's volumes: uploads what is new (into `cmd`, before anything reads it). `origin`: the render space's place in
    // the world, `camera` and `range`: what is farther from it than this is left out. `day`: the sky and the sun of now, in the
    // world's axes (null: not known yet).
    void prepare(rhi::CommandList& cmd, uint32_t target, const std::vector<ProbeVolume>& volumes, Vec3 origin, Vec3 camera, float range, const DistantLight* day);
    // Some of the last prepare()'s probes follow the sky and the sun.
    bool followsDay() const { return followsDay_; }
    // Of all views: tiles on the graphics card, those that are on their way (loading, being lit).
    struct Stats {
        uint32_t tiles = 0, waiting = 0;
    };
    Stats stats() const;
    // MEFrame.probes (16 floats; zeros: no probes) of the last prepare().
    const float* frameData() const { return frameData_; }
    ProbeScreen& screen() { return screen_; }  // what they say about the surfaces in view

    rhi::TextureView table() const { return table_.view; }
    rhi::TextureView light() const { return light_.view; }
    rhi::TextureView visibility() const { return visibility_.view; }
    uint64_t gpuBytes() const;

private:
    struct Image {
        rhi::Texture image;
        rhi::TextureView view;
        rhi::TextureDesc desc;
        bool ready = false;  // written once (its layout is ShaderReadOnly)
    };
    // Numbers handed out one by one, taken back, and handed out again.
    struct Slots {
        uint32_t next = 0;
        std::vector<uint32_t> free;
        uint32_t take();
        void give(uint32_t slot) { free.push_back(slot); }
    };
    // Rows of the table in runs, handed out in blocks of kBlock.
    struct Rows {
        std::vector<bool> used;  // per block
        size_t from = 0;         // no free block before this one
        uint32_t take(uint32_t rows);  // the first of them
        void give(uint32_t first, uint32_t rows);
    };
    struct Lighting {  // a tile that is lit on another thread
        std::atomic<bool> done = false;
        RelitTile out;
    };
    struct TileKey {
        const ProbeTile* tile;
        uint64_t of;  // whose light it has: ProbeVolume::id for a tile that follows the day, else 0
        bool operator==(const TileKey&) const = default;
    };
    struct TileHash {
        size_t operator()(const TileKey& k) const { return std::hash<const void*>()(k.tile) ^ (std::hash<uint64_t>()(k.of) * 31); }
    };
    struct Tile {  // whose bricks are in the textures
        std::shared_ptr<const ProbeTile> tile;
        std::vector<uint32_t> bricks, maps;  // slots
        uint32_t tileBricks = 8;             // of its grid
        uint32_t fine = 0;                   // the index' cells are 2^fine of the smallest bricks
        uint32_t index = 0, indexRows = 0, corners = 0, cornerRows = 0;  // in the table
        uint64_t lastUsed = 0;
        bool uploaded = false;
        bool lightStaged = false;            // its light waits for flush()
        bool lit = false;                    // may be shown (one that follows the day: has light of now)
        bool relit = false;                  // `light` counts, not the tile's
        RelitTile light;
        DistantLight of;                     // what it is lit by, along its grid's axes
        std::shared_ptr<Lighting> lighting;
        DistantLight next;
        uint64_t since = 0;                  // the frame its light was last asked for
        float scale() const { return relit ? light.scale : tile->scale; }
    };
    struct Grid {  // a volume's grid: its directory of tiles in the table
        std::shared_ptr<const ProbeGrid> grid;
        uint64_t id = 0;
        WorldPosition corner;
        std::vector<Tile*> tiles;            // none: not here
        std::vector<Tile*> before;           // what was there in the grid this one took the place of, shown until the new tile is lit
        std::vector<uint8_t> late;           // the grid before did not know the tile: its neighbours were whole beside nothing, and stay so
        std::vector<float> there;            // per tile, 0..1: comes in softly
        uint32_t row = 0, rows = 0;
        uint64_t lastUsed = 0, lastStep = 0;
        bool fresh = true, changed = true, arriving = false;
        uint32_t waiting = 0;
        const Tile* shown(size_t i) const { return tiles[i] && tiles[i]->lit ? tiles[i] : before[i]; }
    };
    struct GridKey {
        const ProbeGrid* grid;
        uint64_t id;
        bool operator==(const GridKey&) const = default;
    };
    struct GridHash {
        size_t operator()(const GridKey& k) const { return std::hash<const void*>()(k.grid) ^ (std::hash<uint64_t>()(k.id) * 31); }
    };
    struct TargetTable {  // what a view's pixels start from
        std::vector<ProbeVolume> volumes;
        Vec3 anchor;       // the table's own origin in the world: positions in it stay small far from the world's center
        Vec3 corner;       // of the coarse grid, from the anchor
        float cell = 1.0f;
        uint32_t dims[3] = {};
        Vec3 camera;
        uint32_t row = 0, rowCount = 0;
        std::vector<float> rows;
        bool valid = false;
    };
    struct Upload {
        rhi::Texture texture;
        rhi::BufferTextureCopy copy;
    };

    bool createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, uint32_t layers);
    void destroyImage(Image& image);
    static GridKey keyOf(const ProbeVolume& v) { return {v.grid.get(), v.id}; }
    Grid* gridOf(const ProbeVolume& volume);
    Tile* tileOf(const std::shared_ptr<const ProbeTile>& tile, const ProbeGrid& grid, uint64_t id);
    void gather(Grid& g, const ProbeVolume& volume, Vec3 camera, float range, const DistantLight* day);
    bool follow(const std::shared_ptr<const ProbeGrid>& grid, Tile& t, const DistantLight& day);
    void lightNext();
    void takeLight(Tile& t);
    void arrive(Grid& g);
    void dropUnused();
    bool ensureTextures();  // large enough for every slot and row in use; what is in smaller ones is copied on the card (flush)
    void copyGrown(rhi::CommandList& cmd);
    void dropGrown();
    void buildTable(TargetTable& t, Vec3 origin, Vec3 camera, float range);
    void stage(Image& image, const void* data, uint64_t bytes, rhi::BufferTextureCopy copy);
    void stageRows(uint32_t first, const float* rows, uint32_t count);
    void stageLight(Tile& t);
    void stageTile(Tile& t, uint32_t tileBricks);
    void stageGrid(const Grid& g);
    void flush(rhi::CommandList& cmd);

    rhi::Device* device_ = nullptr;
    Image table_, light_, visibility_;
    uint32_t side_ = 8;  // bricks a side of a layer
    struct Grown {  // a texture a larger one took the place of
        Image old;
        uint32_t side = 0;
    };
    Grown grownTable_, grownLight_, grownVisibility_;
    Slots brickSlots_, mapSlots_;
    Rows rows_;
    std::unordered_map<TileKey, Tile, TileHash> tiles_;
    std::unordered_map<GridKey, Grid, GridHash> grids_;
    std::unordered_map<uint32_t, TargetTable> targets_;
    std::vector<uint8_t> staging_;
    std::vector<Upload> uploads_;
    float frameData_[16] = {};
    ProbeScreen screen_;
    bool saidFull_ = false, followsDay_ = false;
    uint32_t lighting_ = 0;    // tiles that are being lit
    struct Wanted {
        Tile* tile;
        std::shared_ptr<const ProbeGrid> grid;
        DistantLight day;
    };
    std::vector<Wanted> wanted_;  // that want new light, while a frame is prepared
};

}  // namespace me::render
