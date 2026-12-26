#pragma once
// Reflection probes of the renderer (docs/design/reflection-probes.md): the prefiltered cubes of the probes near the camera
// in one cube array, what is uploaded or drawn into them this frame, and their records for the shaders
// (shaders/lib/me_reflectionprobes.slang). Drawing a side of a cube is SceneRenderer's (a small render() of its own:
// SceneRenderer::updateReflectionProbes); this class says which one and filters the result (shaders/reflectionprobe.slang).
// Built on PostProcess's descriptor layout and per-frame resources, like Sky.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "ClusteredForward.h"
#include "PostProcess.h"
#include "me/assets/AssetManager.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/ReflectionProbe.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class ReflectionProbes {
public:
    // The placeholder is made even without post-processing (cubes() always has something to bind); the probes need it.
    bool init(rhi::Device& context, PostProcess* post, std::string* error);
    void shutdown();

    /// A view's probes, before it is drawn: which are shown, baked files into the array. positions in render space.
    void beginView(rhi::CommandList& cmd, const SceneView& view, const QualityLevel& quality);
    /// Their records for ClusteredLights::build, the ones that cover others first.
    const std::vector<GpuLight>& records() const { return records_; }
    /// MEFrame::reflectionProbes.
    void frameData(float preExposure, float out[4]) const;
    rhi::TextureView cubes() const { return arrayView_ ? arrayView_ : placeholderView_; }

    /// The next side to draw for the view of beginView(), while this frame has any left (QualityLevel::reflectionProbeFaces).
    struct Side {
        Vec3 position;             // render space
        Vec3 forward, up;          // of a camera with a square 90 degree view
        uint32_t size = 0;         // its picture's
        bool still = true;         // only what does not move by itself (no effects, no animated meshes)
        bool first = false;        // of its cube
    };
    std::optional<Side> nextSide(rhi::CommandList& cmd, bool loading);
    /// The side drawn: its picture into the cube, and after the last one the whole cube filtered into the array.
    void recordSide(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth, float preExposure);

    /// New pictures of every probe whose picture was not read from a file.
    void refresh() {
        for (auto& [id, e] : entries_)
            if (!e.fromFile) e.again = 2;
    }
    bool ready() const { return ready_; }
    /// What SceneRenderer keeps between the sides it draws (its ProbeSides, a type of its own).
    std::shared_ptr<void> sides;
    /// The items whose bounds it worked out for the sides of this frame: the view after them does not do that again.
    const DrawItem* boundsOf = nullptr;
    bool baking() const { return baking_; }
    /// For the editor: takes a picture of one probe alone, now. Every nextSide() until it is empty, then readBack().
    void beginBake(const SceneReflectionProbe& probe, const Vec3& renderOrigin, uint32_t resolution);
    bool readBack(ReflectionProbeAsset& out);

    struct Stats {
        uint32_t shown = 0, waiting = 0, slots = 0;
        uint64_t captures = 0;  // finished pictures since the start
    };
    Stats stats() const;

private:
    static constexpr uint32_t kSupersampling = 2;     // the pictures are this much larger than the cube's sides
    static constexpr uint64_t kKeepFrames = 120;      // a probe not seen for this long may lose its place in the array
    static constexpr uint32_t kWaitForAssets = 120;   // frames a first picture waits for what is still loading
    struct Place {  // where and how a picture was taken, in the world
        Vec3 position, right{1, 0, 0}, up{0, 1, 0};
    };
    struct Entry {
        int32_t slot = -1;
        bool valid = false;            // the slot holds a picture
        bool fromFile = false;
        uint32_t again = 0;            // pictures to take right after this one (reflections in reflections)
        uint32_t request = 0;
        uint32_t waited = 0;
        uint64_t asset = 0;
        AssetRef<ReflectionProbeAsset> file;
        uint64_t fileVersion = 0;
        uint64_t generation = 0;       // of the asset type when `file` was asked for
        Place taken;
        uint64_t seen = 0;             // the frame it was last shown in
        uint64_t captured = 0;         // the frame of the last picture
    };
    struct Job {
        bool active = false;
        uint64_t id = 0;
        Place place;
        uint32_t side = 0, request = 0;
        bool still = true, baked = false;
    };
    struct Slot {
        uint64_t owner = 0;
        bool used = false;
        std::vector<rhi::TextureView> mips;  // storage views, made when first drawn into
    };
    struct Visible {
        const SceneReflectionProbe* probe = nullptr;
        Place place;
        float distance = 0, fade = 1, volume = 0;
    };
    static bool moved(const Place& a, const Place& b);
    bool ensureArray(rhi::CommandList* cmd, uint32_t slots);
    void destroyArray();
    bool ensureWork(uint32_t resolution);
    void destroyWork();
    int32_t takeSlot(rhi::CommandList& cmd, uint64_t id);
    void upload(rhi::CommandList& cmd, Entry& e, const ReflectionProbeAsset& asset);
    void filter(RGContext& c, uint32_t frameIndex, Slot& slot, int32_t index, rhi::Texture array, uint32_t resolution);
    void dispatch(rhi::CommandList& cmd, uint32_t frameIndex, const char* kernel, const PostProcess::SetBindings& bindings, const float push[8], uint32_t size,
                  uint32_t sides);
    rhi::TextureView slotMip(Slot& slot, int32_t index, rhi::Texture array, uint32_t mip);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    bool ready_ = false;
    uint32_t resolution_ = 0, faces_ = 1;
    rhi::Texture array_ = {}, placeholder_ = {};
    rhi::TextureView arrayView_ = {}, placeholderView_ = {};
    uint32_t maxSlots_ = 341;
    std::vector<Slot> slots_;
    std::unordered_map<uint64_t, Entry> entries_;
    std::vector<Visible> visible_;
    std::vector<GpuLight> records_;
    Vec3 origin_;
    uint64_t frame_ = UINT64_MAX;
    uint32_t sidesThisFrame_ = 0;
    uint64_t captures_ = 0;
    Job job_;
    // the cube being drawn: its sides, then all its mips, half floats
    rhi::Texture work_ = {};
    rhi::TextureView workView_ = {};
    std::vector<rhi::TextureView> workMips_, workSources_;  // per mip: storage (2D array), sampled (cube)
    uint32_t workResolution_ = 0;
    bool workWritten_ = false;
    // a bake: one probe into an array of its own
    bool baking_ = false;
    uint32_t bakeResolution_ = 0;
    rhi::Texture baked_ = {};
    Slot bakedSlot_;
};

}  // namespace me::render
