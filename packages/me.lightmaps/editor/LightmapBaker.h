#pragma once
// Bakes the light of a map into a .lightmap (docs/design/lightmaps.md). The scene comes from me.lightbaking, the light from the
// path tracer of me.raytracing; here is what makes textures of it: places in pages, a receiver per texel, noise and seams
// taken out, compression.
//
//   auto bake = LightmapBake::start(tracer, std::move(scene), std::move(meshes), settings, file);
//   every frame, on the device's thread:  if (bake->update()) ... bake->error() is empty when the file is there
//
// The GPU works in portions beside whatever else is drawn, everything on the processor in background jobs. Page after page:
// the memory it takes does not grow with the map.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "LightmapLayout.h"
#include "me/core/JobSystem.h"
#include "me/lightbaking/BakeScene.h"
#include "me/lightmaps/LightmapFile.h"
#include "me/raytracing/RayTracer.h"

namespace me::lightmaps {

struct LightmapBakeSettings {
    std::string name = "Day";
    float texelsPerMeter = 10.0f;
    uint32_t pageSize = 1024;
    uint32_t samples = 256;      // paths per texel
    uint32_t bounces = 8;
    uint32_t supersampling = 2;  // points looked at per texel and axis (the samples are shared among them)
    bool directional = true;     // normal maps stay visible in the light
    bool shadowMasks = true;     // of Mixed lights
    uint32_t shadowSamples = 64;
    bool occlusionOnly = false;  // no light, only how open every place is
    float occlusionDistance = 10.0f;  // m: how far away something still counts for that
    bool denoise = true;
    float maxBackfaces = 0.5f;   // texels that see more of the insides of walls than this take the light next to them
    float portionMs = 8.0f;      // GPU time a frame may lose to the bake

    /// What cannot be used is brought to the nearest value that can.
    LightmapBakeSettings usable() const;
};

/// Meshes by their asset, as BakeScene::meshes names them.
using BakeMeshes = std::unordered_map<uint64_t, std::shared_ptr<const MeshData>>;

/// Channels (0-3, or RayLight::kNoChannel) for the lights whose shadows go into masks: two that reach the same place never
/// share one. `left`: how many got none.
void assignMaskChannels(std::vector<raytracing::RayLight>& lights, uint32_t& left);

/// How the light of a texel changes with the normal, from its direction (TraceResult: along / light, by luminance): what is
/// stored, so that light(n) = light x (1 + dot(n - normal, bend)).
Vec3 lightmapBend(Vec3 direction, Vec3 normal);

class LightmapBake {
public:
    ~LightmapBake();
    LightmapBake(const LightmapBake&) = delete;
    LightmapBake& operator=(const LightmapBake&) = delete;

    static std::unique_ptr<LightmapBake> start(raytracing::PathTracer& tracer, lightbaking::BakeScene&& scene, BakeMeshes meshes,
                                               const LightmapBakeSettings& settings, std::filesystem::path file);
    /// True once it has ended. Never waits.
    bool update();
    /// Waits until it has ended (tests, tools without a window).
    void finish();
    bool done() const { return stage_ == Stage::Done; }
    const std::string& error() const { return error_; }
    float progress() const;  // 0..1

    struct Report {
        uint32_t objects = 0, pages = 0, masked = 0;  // masked: lights with a place in the shadow masks
        uint64_t texels = 0;      // that show a surface
        double seconds = 0.0, gpuSeconds = 0.0;
        uint64_t fileBytes = 0;
        std::vector<std::string> notes;
    };
    /// Once it has ended.
    const Report& report() const { return report_; }

private:
    struct Object;
    struct Chunk;
    struct Page;
    struct Images;
    enum class Stage : uint8_t { Prepare, Trace, Done };
    LightmapBake(raytracing::PathTracer& tracer, const LightmapBakeSettings& settings, std::filesystem::path file);

    void prepare();                  // job: layout, channels, the ray scene
    void nextChunk();                // job: receivers
    void finishPage(Page& page);     // job: a page's textures
    void denoisePage(std::vector<Object>& objects);
    void write(uint32_t texture, Images& images);
    void take(Chunk& chunk);
    void end(std::string error);

    raytracing::PathTracer& tracer_;
    LightmapBakeSettings settings_;
    std::filesystem::path file_;
    lightbaking::BakeScene scene_;
    BakeMeshes meshes_;
    std::chrono::steady_clock::time_point started_;
    Stage stage_ = Stage::Prepare;
    std::string error_;
    Report report_;

    // made by prepare()
    std::vector<BakeObject> objects_;
    std::vector<std::vector<uint32_t>> pageObjects_;
    LightmapHeader header_;
    raytracing::RaySceneData data_;
    LightmapWriter writer_;
    uint64_t work_ = 0;                // texels x points looked at, of everything
    std::atomic<uint64_t> texels_{0};

    std::shared_ptr<raytracing::RayScene> rays_;
    JobSystem::Handle prepareJob_, chunkJob_, pageJob_;
    // the walk over all receivers
    uint32_t atPage_ = 0, atObject_ = 0, atPoint_ = 0;
    size_t atTexel_ = 0;
    std::vector<Texel> walked_;
    std::unique_ptr<Chunk> coming_, tracing_;
    std::unique_ptr<raytracing::TraceJob> light_, visibility_;
    std::unique_ptr<Page> page_, finishing_;
    std::unique_ptr<Images> low_;
    uint64_t workDone_ = 0;
    double gpuMs_ = 0.0;

    std::atomic<bool> cancel_{false};
    std::mutex failMutex_;
    std::string failure_;              // of a job
    void fail(std::string why);
    std::string failure();
};

}  // namespace me::lightmaps
