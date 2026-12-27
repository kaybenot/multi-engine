#pragma once
// The sky (shaders/sky.slang, skycube.slang, lib/me_atmosphere.slang): gradient, cubemap
// (equirectangular panorama) or physically based atmosphere (Hillaire 2020: transmittance and
// multiple scattering LUTs baked when the atmosphere changes, a sky-view LUT every frame, an
// aerial perspective volume), drawn behind everything and turned into the ambient light
// (spherical harmonics) and reflections (a prefiltered cubemap, a few faces per frame) that
// materials read through the frame data (me_lighting.slang). Built on PostProcess's descriptor
// layout and per-frame resources.
#include <cstdint>
#include <string>
#include <unordered_map>

#include "PostProcess.h"
#include "me/core/Math.h"
#include "me/render/RenderGraph.h"
#include "me/rendering/Environment.h"
#include "me/rendering/RenderingSettings.h"

namespace me::render {

class Sky {
public:
    // The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md).
    void prewarm(rhi::Format color, rhi::Format depth) {
        backgroundPipeline(color, depth);
        compositePipeline(color);
    }
    static constexpr uint32_t kCubeSize = 128;
    static constexpr uint32_t kCubeMips = 8;      // 128 .. 1
    static constexpr uint32_t kReflectionMips = 6; // roughness 0 .. 1 over mips 0 .. 5
    static constexpr float kCubeScale = 0.001f;    // cube and harmonics hold nits x this
    static constexpr uint32_t kAerialSize = 32;    // 32 x 32 cells x 32 slices
    static constexpr float kAerialDistance = 32.0f;  // km covered by the aerial perspective volume

    // Placeholders are made even without post-processing (bindings() always has something to
    // bind); the sky itself needs it (false: no sky).
    bool init(rhi::Device& context, PostProcess* post, std::string* error);
    void shutdown();
    void dropTarget(uint32_t target);

    struct Inputs {
        RenderGraph* graph = nullptr;
        uint32_t target = 0;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        const QualityLevel* quality = nullptr;
        Mat4 invViewProj;               // the camera (jittered)
        Vec3 cameraPosition;            // meters
        Vec3 sunDirection{0, 1, 0};     // towards the sun
        float sunIlluminance = 0.0f;    // lux (DirectionalLight, above the atmosphere)
        float sunColor[3] = {1, 1, 1};  // linear
        float preExposure = 1.0f;
        rhi::TextureView panorama = {};  // cubemap sky texture (SHADER_READ_ONLY)
        uint32_t panoramaWidth = 0;
    };
    // This frame's sky resources (LUTs, cube faces, harmonics, aerial perspective): passes added to
    // the graph before the opaque pass. Returns false when there is no sky (type None).
    bool record(const Inputs& in);

    // What materials read (frame data / frame set): valid after record() for this target, else
    // placeholders. The images are left SHADER_READ_ONLY every frame.
    struct Bindings {
        rhi::TextureView cube = {};        // prefiltered sky (cube, all mips)
        rhi::TextureView aerial = {};      // aerial perspective (2D array: slices)
        rhi::Buffer harmonics = {};      // 9 x float4
        bool skyLighting = false;                 // ambient + reflections come from the sky
        bool aerialPerspective = false;
    };
    Bindings bindings(uint32_t target) const;
    // A 1x1 texture array: what stands in for array textures a view does not have.
    rhi::TextureView noArray() const { return dummyArrayView_; }
    // Graph handles of this frame's resources (invalid when unused): passes that sample them
    // (opaque, transparent) declare reads so the graph orders them after the sky's passes.
    RGTexture cubeTexture() const { return frameCube_; }
    RGTexture aerialTexture() const { return frameAerial_; }
    RGBuffer harmonicsBuffer() const { return frameHarmonics_; }

    // The sky behind everything (depth = far), into the HDR color. After the opaque pass.
    void recordBackground(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth);
    // Aerial perspective on what the opaque pass drew (blended into the HDR color).
    void recordAerialPerspective(RenderGraph& graph, uint32_t frameIndex, RGTexture color, RGTexture depth);

    // How much of the sun reaches an altitude through the atmosphere (CPU, for the sun's light).
    static void sunTransmittance(const PhysicalSkySettings& atmosphere, float altitudeMeters, Vec3 sunDirection, float sunDiskDegrees,
                                 float out[3]);

private:
    struct TargetState {
        PostProcess::Image transmittance, multiScattering;
        uint64_t atmosphereHash = 0;
        bool lutsValid = false;
        rhi::Texture cube = {};
        rhi::TextureView cubeView = {};              // cube, all mips
        rhi::TextureView cubeMipViews[kCubeMips] = {};           // 2D array (6 layers) per mip
        rhi::TextureView cubeSourceView;                          // cube, mip 0 only: what the prefilter reads while it writes the other mips
        bool cubeValid = false;
        uint32_t nextFace = 0;
        SkyType skyType = SkyType::None;  // what the cubemap shows: a jump of any of these renews it whole
        Vec3 sun{0, 1, 0};
        float sunLux = 0.0f;
        PostProcess::Image aerial;                          // 2D array, kAerialSize layers
        rhi::TextureView aerialStorage = {};
        PostProcess::Buffer harmonics;
        bool harmonicsWritten = false;
        bool aerialWritten = false;
        bool active = false;
        bool aerialActive = false;
    };
    bool createCube(TargetState& t);
    void destroyTarget(TargetState& t);
    rhi::Pipeline backgroundPipeline(rhi::Format color, rhi::Format depth);
    rhi::Pipeline compositePipeline(rhi::Format color);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    std::unordered_map<uint32_t, TargetState> targets_;
    std::unordered_map<uint64_t, rhi::Pipeline> pipelines_;
    rhi::Texture dummyCube_ = {}, dummyArray_ = {};
    rhi::TextureView dummyCubeView_ = {}, dummyArrayView_ = {};
    PostProcess::Buffer dummyHarmonics_;
    // this frame's
    RGTexture frameCube_, frameAerial_;
    RGBuffer frameHarmonics_;
    rhi::TextureView framePanorama_ = {};
    rhi::Buffer frameUniform_ = {};
    uint64_t frameUniformOffset_ = 0;
    uint32_t frameTarget_ = 0;
    bool frameActive_ = false;
    bool frameAerialActive_ = false;
    bool ready_ = false;
};

}  // namespace me::render
