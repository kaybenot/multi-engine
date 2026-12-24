#pragma once
// The data of one terrain (a .terrain file): a square heightmap of resolution x resolution
// samples (2^k + 1, 129..8193) over size x size meters, with
//
//   generated  heights from a generator (TerrainGenerator.h, e.g. a terrain graph) or an imported
//              heightmap: the starting point, replaced as a whole when it is generated again
//   delta      what the brushes sculpted on top of it (base - generated)
//   base       generated + delta, and what was painted by hand: what the editor's brushes change
//   final      base + the Terrain Volumes over it: what the game draws and collides with
//
// The brushes work on base (they see the sum); whatever they change is the delta. A new generated
// layer (setGenerated) therefore keeps every stroke, every volume and all painting.
//
// for the heights (meters above the Transform) and the painted layers (16 weights per texel of
// a separate, usually finer, paint map: 4 RGBA8 planes of 4 layers each; whatever the weights of
// a texel leave free up to 1 goes to the material's procedural rules, TerrainMaterial.h), plus
// holes (samples without ground or collision: cave mouths, tunnels).
//
// Masks: named weights 0..1 per paint texel that a generator made along with the heights (where
// water flows, where sediment lies, ...). They are edit-time data, kept next to the .terrain file
// (<name>.terrainmasks, never read by games): the material's rules can use them (TerrainLayerRule::
// mask, baked into the final paint when composing, TerrainVolumes.h) and later tools (scattering)
// can read them by name.
//
// Derived data kept up to date by finalChanged(): a normal / curvature / hole map (RGBA8 per
// sample, what the renderer samples) and a min / max height quadtree over leaves of 32 x 32
// cells (the renderer's level of detail selection and fast ray casts).
//
// The editor reads and writes everything; game processes (load(..., runtimeOnly)) only the final
// layers. Files are little endian:
//   "METERR" + version byte + flags byte, uint32 resolution, uint32 paint resolution,
//   float size, float min height, float max height, uint32 base plane mask, uint32 final plane mask,
//   uint16 generated heights (quantized to [min, max]), float delta min, float delta max, uint16
//   delta (quantized to [delta min, delta max]; left out when they are equal), uint16 final heights,
//   hole bits, base paint planes (paint resolution^2 x 4 bytes each, planes in the mask only), final
//   paint planes. Flag 1: only the final layers are there (saveFinal: no generated heights, delta or base
//   paint planes). Version 1 files had the base heights where the generated ones are now (they load
//   as generated, with no delta).
#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Export.h"
#include "me/core/Math.h"

namespace me {

// A rectangle of samples (heights) or texels (paint): [x0, x1) x [z0, z1).
struct TerrainRect {
    int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    bool empty() const { return x1 <= x0 || z1 <= z0; }
    int width() const { return x1 - x0; }
    int height() const { return z1 - z0; }
    void merge(const TerrainRect& o) {
        if (o.empty()) return;
        if (empty()) {
            *this = o;
            return;
        }
        x0 = x0 < o.x0 ? x0 : o.x0;
        z0 = z0 < o.z0 ? z0 : o.z0;
        x1 = x1 > o.x1 ? x1 : o.x1;
        z1 = z1 > o.z1 ? z1 : o.z1;
    }
    TerrainRect clamped(int w, int h) const {
        TerrainRect r{x0 < 0 ? 0 : x0, z0 < 0 ? 0 : z0, x1 > w ? w : x1, z1 > h ? h : z1};
        if (r.empty()) return {};
        return r;
    }
    TerrainRect expanded(int n) const { return empty() ? TerrainRect{} : TerrainRect{x0 - n, z0 - n, x1 + n, z1 + n}; }
};

struct TerrainMask {
    std::string name;
    std::vector<uint8_t> values;  // paint resolution^2, row major, 0..255
};

class ME_EXPORT TerrainData {
public:
    static constexpr uint32_t kMaxLayers = 16;
    static constexpr uint32_t kPlanes = 4;      // RGBA8 paint planes (4 layers each)
    static constexpr uint32_t kLeafCells = 32;  // cells per side of a quadtree leaf
    static constexpr uint32_t kMinResolution = 129;
    static constexpr uint32_t kMaxResolution = 8193;  // GPUs take textures of up to 16384 texels a side

    // A flat terrain at `height` meters. resolution: rounded to 2^k + 1; paint resolution 0 =
    // resolution - 1.
    void create(uint32_t resolution, float size, float height = 0.0f, uint32_t paintResolution = 0);
    bool valid() const { return resolution_ >= kMinResolution; }

    uint32_t resolution() const { return resolution_; }
    uint32_t paintResolution() const { return paintResolution_; }
    float size() const { return size_; }
    float cellSize() const { return size_ / static_cast<float>(resolution_ - 1); }
    void setSize(float meters);  // keeps the samples (stretches the terrain)
    // Resamples heights and holes to a new resolution, the paint to a new paint resolution (0: keep).
    void resample(uint32_t resolution, uint32_t paintResolution = 0);
    static uint32_t validResolution(uint32_t wanted);

    // ---- coarser copies (a terrain far away: the renderer keeps the whole one only near the camera)
    // Copy `level` has every 2^level-th sample (exactly: the geometry's level of detail meets the finer
    // copies without cracks) and the paint averaged; only final data. Levels of a terrain: 0 (itself)
    // to lodCount(resolution) - 1, whose resolution is kMinResolution.
    static uint32_t lodCount(uint32_t resolution);
    TerrainData lod(uint32_t level) const;
    // Brings such a copy up to date after final data changed in these samples / texels of this terrain.
    void updateLod(TerrainData& copy, uint32_t level, const TerrainRect& samples, const TerrainRect& texels) const;

    // ---- heights (meters above the Transform), row major: index = z * resolution + x
    const std::vector<float>& heights() const { return final_; }
    std::vector<float>& finalHeights() { return final_; }  // writers call finalChanged() afterwards
    std::vector<float>& baseHeights() { return base_; }  // generated + delta: brushes write here
    const std::vector<float>& baseHeights() const { return base_; }
    // The generated layer. Writers keep base in step (setGenerated does): base - generated is the delta.
    std::vector<float>& generatedHeights() { return generated_; }
    const std::vector<float>& generatedHeights() const { return generated_; }
    // A new generated layer (resolution^2 heights), keeping the delta: base = heights + delta.
    void setGenerated(const std::vector<float>& heights);
    void bakeDelta();   // generated = base: the sculpting becomes part of the generated layer
    void clearDelta();  // base = generated: the sculpting is gone
    float deltaAt(size_t sample) const { return base_.empty() ? 0.0f : base_[sample] - generated_[sample]; }
    float largestDelta() const;  // meters (0: nothing sculpted)
    float heightAt(int x, int z) const;  // final, clamped to the edges
    std::vector<uint8_t>& holes() { return holes_; }
    const std::vector<uint8_t>& holes() const { return holes_; }
    bool holeAt(int x, int z) const;

    // ---- painted layers: plane p holds layers 4p..4p+3 (RGBA), row major per plane
    uint8_t* paint(bool final, uint32_t plane) { return (final ? finalPaint_ : basePaint_)[plane].data(); }
    const uint8_t* paint(bool final, uint32_t plane) const { return (final ? finalPaint_ : basePaint_)[plane].data(); }
    std::array<std::vector<uint8_t>, kPlanes>& basePaint() { return basePaint_; }
    std::array<std::vector<uint8_t>, kPlanes>& finalPaint() { return finalPaint_; }
    // Paint planes with anything in them, counted up to the last one (a terrain loaded for the game leaves
    // the others empty; one that is edited has all of them).
    uint32_t paintPlanes() const;
    // Another number of paint texels a side, for a terrain nothing was painted on (false: there is paint, resample()).
    bool setEmptyPaintResolution(uint32_t resolution);
    // Weight 0..255 of a layer at a paint texel.
    uint8_t paintAt(bool final, uint32_t layer, int x, int z) const;
    // Paint texel <-> heightmap sample (rectangles covering each other).
    TerrainRect paintRectOf(const TerrainRect& samples) const;
    TerrainRect sampleRectOf(const TerrainRect& texels) const;

    // ---- masks (edit time; empty in game processes)
    const std::vector<TerrainMask>& masks() const { return masks_; }
    // Replaces every mask; masks of another size than the paint resolution are dropped.
    void setMasks(std::vector<TerrainMask> masks);
    const TerrainMask* mask(std::string_view name) const;
    // A mask at local meters (bilinear, 0..1); -1 when there is no mask of that name.
    float maskValue(std::string_view name, float x, float z) const;
    // The masks file of a .terrain file.
    static std::filesystem::path masksFile(const std::filesystem::path& terrainFile);

    // ---- queries in local meters (x, z from the corner); final data
    bool contains(float x, float z) const { return x >= 0.0f && z >= 0.0f && x <= size_ && z <= size_; }
    float height(float x, float z) const;  // on the two triangles of the cell (as collision and rendering)
    Vec3 normal(float x, float z) const;   // smooth (bilinear over the samples' normals)
    float curvature(float x, float z) const;  // -1 (ridge) .. 1 (gully), as the material rules see it
    bool hole(float x, float z) const;
    void paintWeights(float x, float z, float out[kMaxLayers]) const;  // 0..1, bilinear
    // Local ray (origin relative to the corner); t = distance along the (normalized) direction.
    bool raycast(Vec3 origin, Vec3 direction, float maxDistance, float& t) const;

    // ---- derived data (after finalChanged)
    // RGBA8 per sample: normal x, normal z (* 0.5 + 0.5), curvature (* 0.5 + 0.5), 255 = hole.
    const std::vector<uint8_t>& derived() const { return derived_; }
    uint32_t leafCount() const { return leaves_; }  // leaves per side
    uint32_t treeLevels() const { return static_cast<uint32_t>(tree_.size()); }
    // Height range of quadtree node (level 0 = leaves of 32 cells, nodes per side = leafCount >> level).
    void nodeRange(uint32_t level, uint32_t x, uint32_t z, float& minHeight, float& maxHeight) const;
    float minHeight() const { return tree_.empty() ? 0.0f : tree_.back()[0]; }
    float maxHeight() const { return tree_.empty() ? 0.0f : tree_.back()[1]; }

    // ---- changes
    // After changing final heights / holes (`heights`, samples) or final paint (`paint`, texels):
    // updates the derived map and the quadtree and remembers the change for consumers (GPU).
    void finalChanged(const TerrainRect& heights, const TerrainRect& paint);
    void finalChangedAll();
    // Final = base (no volumes) in a rectangle of samples (and the paint under it).
    void copyBaseToFinal(const TerrainRect& samples);
    uint64_t version() const { return version_; }
    // What changed after `version` (union of rectangles). False: too long ago, take everything.
    bool changesSince(uint64_t version, TerrainRect& heights, TerrainRect& paint) const;
    bool dirty() const { return dirty_; }  // changed since loaded / saved
    void setDirty(bool d) { dirty_ = d; }

    // ---- files
    bool save(const std::filesystem::path& file, std::string* error = nullptr);
    // Writes the masks file too (and removes it when there are no masks).
    // runtimeOnly: only the final data (game processes); base data stays empty, the terrain is read only.
    bool load(const std::filesystem::path& file, std::string* error = nullptr, bool runtimeOnly = false);
    bool runtimeOnly() const { return runtimeOnly_; }
    // Writes only the final layers (a coarser copy for games: load() reads it as runtimeOnly). The heights
    // are rounded within [minHeight, maxHeight]: copies of one terrain written with the same range have the
    // same heights bit for bit.
    bool saveFinal(const std::filesystem::path& file, float minHeight, float maxHeight, std::string* error = nullptr) const;
    // The heights a file was rounded within (save, load); saveFinal of its copies uses them.
    float fileMinHeight() const { return fileMin_; }
    float fileMaxHeight() const { return fileMax_; }
    // What the header of a .terrain file says, without reading the rest.
    struct FileInfo {
        uint32_t resolution = 0, paintResolution = 0;
        float size = 0.0f;
        float minHeight = 0.0f, maxHeight = 0.0f;  // at least the range of the final heights
    };
    static bool readInfo(const std::filesystem::path& file, FileInfo& info, std::string* error = nullptr);
    // The collision file (Library/Imported/<id>.hcol, me/physics/HeightFieldCollision.h).
    bool writeCollision(const std::filesystem::path& file, std::string* error = nullptr) const;
    // Heightmap files (RAW, PNG) are read and written by the editor: TerrainHeightmap.h.

private:
    uint32_t lodBlock(uint32_t level) const;
    void copyToLod(TerrainData& out, uint32_t level, const TerrainRect& samples, const TerrainRect& texels) const;
    void updateDerived(const TerrainRect& samples);
    void updateTree(const TerrainRect& samples);
    void buildTree();
    float cellHeight(int x, int z, float fx, float fz) const;

    uint32_t resolution_ = 0;
    uint32_t paintResolution_ = 0;
    float size_ = 0.0f;
    uint32_t leaves_ = 0;
    std::vector<float> generated_, base_, final_;
    std::vector<uint8_t> holes_;
    std::array<std::vector<uint8_t>, kPlanes> basePaint_, finalPaint_;
    std::vector<TerrainMask> masks_;
    std::vector<uint8_t> derived_;
    std::vector<std::vector<float>> tree_;  // per level: (min, max) per node, row major
    struct Change {
        uint64_t version;
        TerrainRect heights, paint;
    };
    std::deque<Change> changes_;
    uint64_t version_ = 1;
    uint64_t oldestKnown_ = 1;  // changes before this one were forgotten
    bool dirty_ = false;
    bool runtimeOnly_ = false;
    float fileMin_ = 0.0f, fileMax_ = 0.0f;
};

}  // namespace me
