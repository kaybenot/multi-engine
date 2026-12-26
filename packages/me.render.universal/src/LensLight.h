#pragma once
// What a bright light does on its way through the air and the lens (docs/design/lens-flares.md): light shafts found in the
// picture alone, and lens flares. Both are effects of volumes (EnvironmentSettings::lightShafts, lensFlare), work on the
// linear camera image before exposure and bloom, and keep nothing from frame to frame, so every view, render texture and
// part of a split screen has its own.
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "me/core/Math.h"
#include "me/render/PostProcess.h"
#include "me/render/RenderGraph.h"
#include "me/render/SceneTypes.h"
#include "me/rendering/Environment.h"
#include "me/rendering/LensFlare.h"
#include "me/rhi/Rhi.h"

namespace me::render {

/// The light that reaches the lens from a lamp, in lux without its color: from its lumens, its shape and where it points.
/// `position` relative to the camera.
float lampIlluminance(const SceneLight& light, const Vec3& toCamera);
/// The part of the light that plain fog lets through (Fog's height fog), from `from` along `direction` over `distance` meters.
float fogTransmittance(const FogSettings& fog, const Vec3& from, const Vec3& direction, float distance);

class LensLight {
public:
    bool init(rhi::Device& context, PostProcess* post);
    void shutdown();
    /// The shader warm-up (inside rhi::AsyncPipelines, docs/design/pipeline-cache.md).
    void prewarm(rhi::Format color);

    struct Frame {
        RenderGraph* graph = nullptr;
        uint32_t frameIndex = 0;
        const EnvironmentSettings* env = nullptr;
        const SceneLighting* lighting = nullptr;  // as it came: intensities in lux and lumens, in render space
        Vec3 cameraPosition;
        Mat4 viewProj;             // jittered: what drew the depth
        Mat4 viewProjNoJitter;
        float focal = 1.0f;        // heights of the picture per tangent of an angle (half of the projection's [1][1])
        float preExposure = 1.0f;
        Vec3 sunTransmittance{1, 1, 1};  // of the air (physical sky)
        RGTexture depth, clouds;         // clouds (invalid: none): alpha is what they let through
        /// The view of a texture asset, null when it is not loaded (yet).
        std::function<rhi::TextureView(uint64_t asset, uint32_t* width, uint32_t* height)> texture;
    };
    /// Adds the sun's shafts to `color` (render resolution, before temporal anti-aliasing).
    void recordShafts(const Frame& f, RGTexture color);
    /// The picture with the flares (a new texture), or `color` when no light shows one.
    RGTexture recordFlares(const Frame& f, RGTexture color);

private:
    struct FrameBuffers {
        uint64_t frame = UINT64_MAX;
        std::vector<PostProcess::Buffer> buffers;
        size_t used = 0;
    };
    struct Source {
        float u = 0, v = 0;      // where it is in the picture
        float covered = 0;       // raw depth in front of which something covers it
        float radius = 0;        // of its disk, in heights of the picture
        float strength = 1;
        bool sky = false;        // clouds cover it
        Vec3 light;              // what reaches the lens (lux), times the effect's settings
        float score = 0;         // the brightest element's luminance on the screen
        std::shared_ptr<const LensFlareLook> look;
    };
    void collectSources(const Frame& f);
    rhi::Pipeline additive(const char* vertexFile, const char* vertex, const char* fragment, rhi::Format format);
    const PostProcess::Buffer* upload(uint32_t frameIndex, const std::vector<float>& data);

    rhi::Device* ctx_ = nullptr;
    PostProcess* post_ = nullptr;
    std::map<std::string, rhi::Pipeline> pipelines_;
    FrameBuffers frames_[rhi::Device::kFramesInFlight];
    std::vector<Source> sources_;
    std::vector<float> records_;
};

}  // namespace me::render
