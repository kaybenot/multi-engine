#pragma once
// Fog (shaders/fog.slang, fogapply.slang, lib/me_fog.slang): exponential height fog computed
// analytically along every view ray, and near the camera an optional volumetric fog - a
// frustum-aligned grid of froxels (screen tiles x depth slices) holding the fog's density and the
// light it scatters (sun with shadows, ambient, clustered lights, LocalFogVolume boxes, noise),
// blended with last frame's, then integrated from the camera. Opaque surfaces get the fog in a
// full-screen pass; transparent materials apply it themselves (frame set binding 14). The passes
// use the scene's frame set (set 0) and a set of their own (set 1).
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

struct FogVolumeGpu;  // Fog.cpp

class Fog {
public:
    Fog();
    ~Fog();
    // The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md).
    void prewarm(rhi::Format color) { applyPipeline(color); }

    // The placeholder volume is made even without post-processing (volumeView() always has
    // something to bind); the fog itself needs it (false: no fog).
    bool init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        uint32_t width = 0, height = 0;  // render resolution
        Vec3 cameraPosition;
        Vec3 cameraForward{0, 0, -1};
        bool orthographic = false;
        Mat4 viewProj;                   // without jitter (next frame's reprojection)
        float preExposure = 1.0f;
        float sunFogIntensity = 1.0f;  // the sun's own strength in the fog
        float sunLight = 0.0f;  // lux: when it jumps (day to night), the last frame's fog holds light that is gone
        float time = 0.0f;
        bool reset = false;  // a jump of the camera or the render origin: the last frame's fog is of another place
        RGTexture depth;     // of the opaque objects: light is only taken from air the camera sees (none: from everywhere)
        const std::vector<SceneFogVolume>* volumes = nullptr;
        std::span<const SceneLight* const> lights;  // in the order of the shaders' list (null: no light), their intensity as it is drawn
        // read when the passes execute (the frame set is written after the passes are declared)
        const rhi::ResourceSet* frameSet = nullptr;
        const size_t* frameOffset = nullptr;
        std::function<void(RGBuilder&)> reads;  // what the inject pass reads through the frame set (shadow maps, sky, GI volume)
    };
    // The fog's frame data (16 floats: fog0..fog3 of MEFrame) and, when volumetric, the passes that
    // fill the froxel volume. False when there is no fog (disabled, or no post-processing).
    bool record(const Inputs& in);
    const float* frameData() const { return frameData_; }

    // The fog on the camera color (after the opaque pass and the sky). `reads`: what the pass reads through the frame set.
    void recordApply(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth, const rhi::ResourceSet* frameSet,
                     const size_t* frameOffset, const std::function<void(RGBuilder&)>& reads);

    // This frame's integrated volume (frame set binding 14): the placeholder when there is none.
    rhi::TextureView volumeView(uint32_t target) const;
    RGTexture volumeTexture() const { return frameVolume_; }

private:
    struct Volume3D {
        rhi::Texture image = {};
        rhi::TextureView view = {};
    };
    struct TargetState {
        Volume3D scatter[2];   // froxels: this frame's and last frame's (rgb = in-scattering, a = extinction)
        Volume3D integrated;   // rgb = in-scattered light to the end of each slice, a = transmittance
        uint32_t gx = 0, gy = 0, slices = 0;
        uint32_t current = 0;  // scatter[current] is written this frame
        bool historyValid = false;
        bool integratedValid = false;  // SHADER_READ_ONLY from a previous frame
        bool active = false;           // this frame has a volume
        Mat4 prevViewProj;
        Vec3 prevCamera, prevForward;
        bool prevOrthographic = false;
        float prevPreExposure = 0.0f;
        float prevSunLight = 0.0f;
        uint32_t frame = 0;
        // Every light as it was in the last frame: what the history holds of it is lit by it there (Fog.cpp: FogLightBefore).
        struct Light {
            Vec3 position, direction;
            float color[3];  // without pre-exposure, times its strength in the fog
            float cosOuter;
            uint32_t frame;
            LightType type;
            bool here = false;  // (while the lights of two frames are compared)
        };
        std::unordered_map<uint64_t, Light> lights;
    };
    struct VolumeBuffer {
        PostProcess::Buffer buffer;  // FogVolumeGpu[capacity], host visible: the volumes, then a record per light when one has changed
        uint32_t capacity = 0;
    };
    struct FrameResources {
        uint64_t frame = UINT64_MAX;
        std::vector<rhi::ResourceSetPool> pools;
        size_t pool = 0;
        std::vector<VolumeBuffer> volumes;  // one per view drawn in the frame (a mirror, a render texture): the GPU reads them after all are written
        size_t volumesUsed = 0;
    };

    bool createVolume(Volume3D& v, const char* name, uint32_t x, uint32_t y, uint32_t z, rhi::TextureUsage usage);
    void destroyVolume(Volume3D& v);
    void destroyTarget(TargetState& t);
    void beginFrame(uint32_t frameIndex);
    rhi::ResourceSet allocateSet(uint32_t frameIndex);
    void writeSet(rhi::ResourceSet set, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::TextureView sampled, rhi::Layout sampledLayout,
                  rhi::Buffer volumes, rhi::TextureView depth = {});
    rhi::Pipeline applyPipeline(rhi::Format color);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    rhi::Sampler sampler_ = {};
    rhi::Pipeline inject_ = {}, integrate_ = {};
    LeanForms leanInject_;
    std::unordered_map<uint32_t, rhi::Pipeline> apply_;  // color format -> pipeline
    Volume3D dummy_;
    std::unordered_map<uint32_t, TargetState> targets_;
    FrameResources frames_[rhi::Device::kFramesInFlight];
    std::vector<TargetState::Light> lightsGone_;  // of this view: there in the last frame, not in this one
    std::vector<FogVolumeGpu> lightsBefore_;  // of this view, one per light (empty: none has changed)
    float frameData_[16] = {};
    RGTexture frameVolume_;
    uint32_t frameTarget_ = 0;
    bool ready_ = false;
};

}  // namespace me::render
