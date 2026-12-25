#pragma once
// Light probes on the GPU (docs/design/light-probes.md, shaders/lib/me_probes.slang): the bricks of every grid a view uses in
// shared textures, and a table that leads a place to its volumes and bricks. Bindings 26-28 of the frame set.
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/ProbeGrid.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

namespace me::render {

class ProbeLights {
public:
    static constexpr uint32_t kRow = 1024;  // texels of a line of the table (ME_PROBE_ROW)

    bool init(rhi::Device& device, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    // This view's volumes: uploads what is new (into `cmd`, before anything reads it). `origin`: the render space's place in
    // the world, `camera` and `range`: volumes farther from it than this are left out.
    void prepare(rhi::CommandList& cmd, uint32_t target, const std::vector<ProbeVolume>& volumes, Vec3 origin, Vec3 camera, float range);
    // MEFrame.probes (16 floats; zeros: no probes) of the last prepare().
    const float* frameData() const { return frameData_; }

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
    // Lines of the table in runs.
    struct Lines {
        std::vector<bool> used;
        uint32_t take(uint32_t count);  // the first of them
        void give(uint32_t first, uint32_t count);
    };
    struct Resident {  // a grid whose bricks are in the textures
        std::shared_ptr<const ProbeGrid> grid;
        std::vector<uint32_t> bricks, maps;  // slots
        uint32_t line = 0, lines = 0;        // its index of bricks and their probes in the table
        uint64_t lastUsed = 0;
        bool uploaded = false;
    };
    struct TargetTable {  // what a view's pixels start from
        std::vector<ProbeVolume> volumes;
        Vec3 anchor;       // the table's own origin in the world: positions in it stay small far from the world's center
        Vec3 corner;       // of the coarse grid, from the anchor
        float cell = 1.0f;
        uint32_t dims[3] = {};
        Vec3 camera;
        uint32_t line = 0, lines = 0;
        std::vector<float> rows;
        bool valid = false;
    };
    struct Upload {
        rhi::Texture texture;
        rhi::BufferTextureCopy copy;
    };

    bool createImage(Image& out, const char* name, rhi::TextureType type, rhi::Format format, uint32_t x, uint32_t y, uint32_t z, uint32_t layers);
    void destroyImage(Image& image);
    Resident* resident(const std::shared_ptr<const ProbeGrid>& grid);
    void dropUnused();
    bool ensureTextures();  // large enough for every slot and line in use; made anew: everything is uploaded again
    void buildTable(TargetTable& t, Vec3 origin, Vec3 camera, float range);
    void stage(Image& image, const void* data, uint64_t bytes, rhi::BufferTextureCopy copy);
    void stageResident(const Resident& r);
    void flush(rhi::CommandList& cmd);

    rhi::Device* device_ = nullptr;
    Image table_, light_, visibility_;
    uint32_t side_ = 8;  // bricks a side of a layer
    Slots brickSlots_, mapSlots_;
    Lines lines_;
    std::unordered_map<const ProbeGrid*, Resident> residents_;
    std::unordered_map<uint32_t, TargetTable> targets_;
    std::vector<uint8_t> staging_;
    std::vector<Upload> uploads_;
    float frameData_[16] = {};
    bool saidFull_ = false;
};

}  // namespace me::render
