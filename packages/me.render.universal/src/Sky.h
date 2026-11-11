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
    static constexpr uint32_t kCubeSize = 128;
    static constexpr uint32_t kCubeMips = 8;      // 128 .. 1
    static constexpr uint32_t kReflectionMips = 6; // roughness 0 .. 1 over mips 0 .. 5
    static constexpr float kCubeScale = 0.001f;    // cube and harmonics hold nits x this
    static constexpr uint32_t kAerialSize = 32;    // 32 x 32 cells x 32 slices
    static constexpr float kAerialDistance = 32.0f;  // km covered by the aerial perspective volume

    // Placeholders are made even without post-processing (bindings() always has something to
    // bind); the sky itself needs it (false: no sky).
    bool init(VulkanContext& context, PostProcess* post, std::string* error);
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
        VkImageView panorama = VK_NULL_HANDLE;  // cubemap sky texture (SHADER_READ_ONLY)
    };
    // This frame's sky resources (LUTs, cube faces, harmonics, aerial perspective): passes added to
    // the graph before the opaque pass. Returns false when there is no sky (type None).
    bool record(const Inputs& in);

    // What materials read (frame data / frame set): valid after record() for this target, else
    // placeholders. The images are left SHADER_READ_ONLY every frame.
    struct Bindings {
        VkImageView cube = VK_NULL_HANDLE;        // prefiltered sky (cube, all mips)
        VkImageView aerial = VK_NULL_HANDLE;      // aerial perspective (2D array: slices)
        VkBuffer harmonics = VK_NULL_HANDLE;      // 9 x float4
        bool skyLighting = false;                 // ambient + reflections come from the sky
        bool aerialPerspective = false;
    };
    Bindings bindings(uint32_t target) const;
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
        VkImage cube = VK_NULL_HANDLE;
        VmaAllocation cubeAllocation = VK_NULL_HANDLE;
        VkImageView cubeView = VK_NULL_HANDLE;              // cube, all mips
        VkImageView cubeMipViews[kCubeMips] = {};           // 2D array (6 layers) per mip
        bool cubeValid = false;
        uint32_t nextFace = 0;
        PostProcess::Image aerial;                          // 2D array, kAerialSize layers
        VkImageView aerialStorage = VK_NULL_HANDLE;
        PostProcess::Buffer harmonics;
        bool harmonicsWritten = false;
        bool aerialWritten = false;
        bool active = false;
        bool aerialActive = false;
    };
    bool createCube(TargetState& t);
    void destroyTarget(TargetState& t);
    VkPipeline backgroundPipeline(VkFormat color, VkFormat depth);
    VkPipeline compositePipeline(VkFormat color);

    VulkanContext* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    std::unordered_map<uint32_t, TargetState> targets_;
    std::unordered_map<uint64_t, VkPipeline> pipelines_;
    VkImage dummyCube_ = VK_NULL_HANDLE, dummyArray_ = VK_NULL_HANDLE;
    VmaAllocation dummyCubeAllocation_ = VK_NULL_HANDLE, dummyArrayAllocation_ = VK_NULL_HANDLE;
    VkImageView dummyCubeView_ = VK_NULL_HANDLE, dummyArrayView_ = VK_NULL_HANDLE;
    PostProcess::Buffer dummyHarmonics_;
    // this frame's
    RGTexture frameCube_, frameAerial_;
    RGBuffer frameHarmonics_;
    VkImageView framePanorama_ = VK_NULL_HANDLE;
    VkBuffer frameUniform_ = VK_NULL_HANDLE;
    VkDeviceSize frameUniformOffset_ = 0;
    uint32_t frameTarget_ = 0;
    bool frameActive_ = false;
    bool frameAerialActive_ = false;
    bool ready_ = false;
};

}  // namespace me::render
