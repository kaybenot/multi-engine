#pragma once
// Screen-space global illumination (shaders/ssgi.slang, docs/design/ssgi.md): diffuse light bounced off
// what is on screen, traced with a visibility bitmask at a low resolution, accumulated over frames,
// filtered, stored as spherical harmonics (luminance L1 + chroma L0) that materials evaluate for their
// own normal (me_lighting.slang: meIndirectDiffuse, frame set bindings 21-23). Off unless a map turns
// it on: no passes and placeholders in the frame set. Built on ScreenEffects (depth pyramid, color
// history, the screen pass layout as set 1 next to the frame set).
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>

#include "ScreenEffects.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class ScreenSpaceGI {
public:
    bool init(rhi::Device& context, ScreenEffects* effects, rhi::ResourceSetLayout frameSetLayout, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    // What a quality level (QualityLevel::ssgiQuality 1..4) does.
    struct Quality {
        uint32_t divisor = 2;      // low resolution = render resolution / divisor (each axis)
        uint32_t slices = 1;       // directions per pixel
        uint32_t steps = 8;        // samples per side of a direction
        uint32_t filterPasses = 1; // a-trous iterations
        uint32_t maxHistory = 16;  // frames the accumulation averages at most
    };
    static Quality qualityFor(uint32_t level);
    static constexpr uint32_t kMaxFilterPasses = 5;

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        uint32_t quality = 0;      // QualityLevel::ssgiQuality (after the tier's limits)
        RGTexture pyramid;         // ScreenEffects::recordDepthPyramid
        RGTexture normals;         // the prepass normals (full resolution)
        RGTexture motion;          // motion vectors (full resolution)
        RGTexture surfaceLights;   // the objects' light records (full resolution); none: noSurfaceLights is bound
        rhi::TextureView noSurfaceLights = {};
        Mat4 invProj;              // the (jittered) projection the depth was drawn with, inverted
        float preExposure = 1.0f;
        uint32_t pyramidMips = 1;
        bool reset = false;        // camera cut: no history
        Vec3 origin, camera;       // the render origin (world space), the camera (render space): the memory of light stays in the world
        const SceneLighting* lighting = nullptr;
        uint32_t debug = 0;        // debug views: 1 no filter, 2 neither accumulation nor filter
        const rhi::ResourceSet* frameSet = nullptr;  // filled before the passes run (Fog does the same)
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;      // what the frame set reads (the sky's harmonics)
        // Rays through the scene instead of the screen (RendererExtension::recordTracedLight): on whatever the map says about
        // screen-space GI. The function records the trace into the two images; false: the screen is traced.
        const ExtensionTracing* traced = nullptr;
        std::function<bool(RGTexture lightA, RGTexture lightB)> trace;
        std::function<ExtensionHome(uint32_t was)> findHome;  // what the camera rides in (RendererExtension::tracedHome)
        bool memoryReady = false;  // these rays know all that stands there
        std::function<bool(RGTexture probes, RGTexture distances, bool all)> traceMemory;  // rays for the memory of light (RendererExtension::recordTracedMemory)
    };
    // Adds the passes when the map and the quality level want it. False: off (placeholders bound).
    bool record(const Inputs& in);
    // The light in the air in front of the camera, for the fog and transparent surfaces (shaders/ssgivolume.slang): passes
    // after record() and the opaque objects, for views that have some. False: not made (they take the light they take without GI).
    struct VolumeInputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        RGTexture picture;         // this frame's opaque scene with mips (ScreenEffects::recordColorHistory)
        uint32_t pictureMips = 1;
        Mat4 invProj;              // as in Inputs
        const rhi::ResourceSet* frameSet = nullptr;
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;
    };
    bool recordVolume(const VolumeInputs& in);
    // Starts a view: forgets the graph handles of the last one.
    void beginView();

    // Frame set bindings 21-23 (placeholders when off) and the graph handles of this frame's results.
    rhi::TextureView lightView(uint32_t target) const;
    rhi::TextureView chromaView(uint32_t target) const;
    rhi::TextureView normalView(uint32_t target) const;
    rhi::TextureView ledgeView(uint32_t target) const;   // binding 41
    rhi::TextureView volumeView(uint32_t target) const;  // binding 38
    RGTexture volumeTexture() const { return frameVolume_; }
    // The probes of the memory of light, which leaves are lit from (binding 39), and where they are (MEFrame::lightMemory, lightMemoryCorner).
    rhi::TextureView memoryView(uint32_t target) const;
    rhi::TextureView memoryDistancesView(uint32_t target) const;  // binding 40
    RGTexture memoryTexture() const { return frameMemory_; }
    RGTexture memoryDistances() const { return frameDistances_; }
    const float* memoryData() const { return memoryData_; }
    RGTexture lightTexture() const { return frameLight_; }
    RGTexture chromaTexture() const { return frameChroma_; }
    RGTexture normalTexture() const { return frameNormal_; }
    RGTexture ledgeTexture() const { return frameLedges_; }  // (none on the Compat tier)
    // MEFrame::ssgi of this frame: on (2: with the light in the air), intensity, low-resolution size.
    const float* frameData() const { return frameData_; }

private:
    static constexpr uint32_t kVolumeLevels = 4;  // (= LEVELS in shaders/ssgivolume.slang)
    struct Image {
        rhi::Texture image = {};
        rhi::TextureView view = {};
        uint32_t width = 0, height = 0;
        rhi::Format format = rhi::Format::Undefined;
        bool valid = false;  // written by an earlier frame
        uint32_t mipCount = 1;
        rhi::TextureView mips[4] = {};  // one view per mip, for images with several
    };
    struct MemoryState {
        bool placed = false;
        Vec3 origin;                  // world space of its grid's zero
        int32_t corner[4][4] = {};    // each level's first probe
        uint32_t home = 0;            // what the last level rides along with (ExtensionHome::id), for how many frames, and how much it counts
        uint32_t homeFrames = 0;
        float homeShare = 0.0f;
        float light[7] = {};          // sun and sky of the last frame: what was found in other light is forgotten
        uint32_t frames = 0;          // since it began
        bool ready = false;           // the rays have known the whole scene
    };
    struct TargetState {
        Image historyA[2], historyB[2], historyC[2];  // accumulation, written in turn
        Image finalA[2], finalB[2];                    // what materials read, and last frame's
        Image ledges;                                  // light for what is narrower than a texel (csSsgiLedges), made every frame
        Image surfaces;                                // what the trace asks about its samples (csSsgiSurfaces), made every frame
        uint32_t current = 0;                          // the history set written last
        uint32_t frame = 0;
        float sun = -1.0f;                             // last frame's sunlight (-1: none yet)
        float exposure = 0.0f;                         // the pre-exposure the history was made with (0: none)
        bool active = false;
        bool traced = false, changed = false;          // rays found last frame's light (not the screen); that was new in it
        Image volume;                                  // the light in the air (recordVolume)
        Image volumeTiles[kVolumeLevels];              // the picture summed up in tiles for it, the smallest first
        Image probes, distances;                       // the memory of light (recordMemory)
        MemoryState memory;
    };
    bool ensure(Image& image, const char* name, uint32_t width, uint32_t height, rhi::Format format, rhi::VisualizeHint visualize, uint32_t mips = 1,
                uint32_t depth = 1);
    // The light around the camera, found with rays, for light that is not in the picture (shaders/lib/me_lightmemory.slang). False: there is none.
    bool placeMemory(const Inputs& in, TargetState& t, bool reset, void* out);
    void recordMemory(const Inputs& in, TargetState& t, const void* placed);
    void destroy(Image& image);
    void destroyTarget(TargetState& t);
    RGTexture import(RenderGraph& g, const char* name, Image& image, bool keep);
    rhi::Pipeline pipeline(const char* entry, const char* file = "ssgi");

    rhi::Device* ctx_ = nullptr;
    ScreenEffects* effects_ = nullptr;
    rhi::PipelineLayout layout_ = {};  // set 0: frame set, set 1: the screen pass layout
    rhi::Pipeline surfaces_ = {}, trace_ = {}, temporal_ = {}, filter_ = {}, stabilize_ = {}, ledges_ = {}, volumeTiles_ = {}, volumeReduce_ = {}, volume_ = {}, forget_ = {};
    LeanForms leanTrace_;
    Image black_, white_, noVolume_;
    std::unordered_map<uint32_t, TargetState> targets_;
    RGTexture frameLight_, frameChroma_, frameNormal_, frameLedges_, frameVolume_, frameMemory_, frameDistances_;
    float frameData_[4] = {}, memoryData_[40] = {};
    bool ready_ = false;
};

}  // namespace me::render
