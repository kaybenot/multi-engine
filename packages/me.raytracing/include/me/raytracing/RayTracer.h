#pragma once
// Rays on the GPU (docs/design/ray-tracing.md). Three objects, all used from the thread that owns the device:
//
//   PathTracer   the compute pipelines, one per device; it picks the way rays are traced
//   RayScene     a scene on the GPU: uploaded and built a part at a time
//   TraceJob     receivers (lightmap texels, probes, pixels) and the light that arrives at them, a portion at a time
//
//   auto tracer = PathTracer::create(device, shaderDirectory, {}, &error);
//   RaySceneData data;
//   buildRayScene(desc, {.trees = tracer->needsTrees()}, data, &error);  // slow in a big scene: on any thread
//   auto scene = tracer->createScene(std::move(data), &error);
//   auto job = tracer->createJob(scene, receivers, {.samples = 256}, &error);
//   ... every frame: if (job->update()) use(job->results());              // never waits for the GPU
//
// update() keeps one portion of work on the GPU and starts the next when it is done, as big as fits into
// TraceSettings::portionMs: an editor or a game goes on drawing beside it.
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "me/raytracing/RayPace.h"
#include "me/raytracing/RaySceneData.h"
#include "me/rhi/Rhi.h"

namespace me::raytracing {

/// How rays find what they hit.
enum class RayMethod : uint8_t {
    Hardware,  ///< the GPU's ray tracing units (rhi::Caps::rayQuery)
    Tree,      ///< the scene's own tree, walked in the shader: every GPU
};
const char* rayMethodName(RayMethod method);

/// Where light is wanted.
struct Receiver {
    enum class Kind : uint32_t {
        Surface,  ///< a point of a surface and its normal: what its half sphere receives
        Probe,    ///< a point in the air: from everywhere
        Ray,      ///< a point and a direction: what is seen that way
    };
    Vec3 position;
    Kind kind = Kind::Surface;
    Vec3 direction{0, 1, 0};  // of length 1; not used by probes
    /// Which random numbers it gets. Neighbours need different ones, or noise turns into patterns.
    uint32_t seed = 0;
};
static_assert(sizeof(Receiver) == 32);

/// The light at a receiver, averaged over its samples. In the renderer's units: `light` of a surface is what its color is
/// multiplied by (the received light divided by pi), as meAmbient() gives it.
struct TraceResult {
    Vec3 light;
    /// Where it comes from: the average of light times the direction's x, y and z. For a probe, a surface with normal n
    /// receives light + 2 * (along[0] * n.x + along[1] * n.y + along[2] * n.z) (spherical harmonics up to L1).
    Vec3 along[3];
    float samples = 0.0f;
    float back = 0.0f;   ///< share of the directions that meet a surface from behind: near 1, the receiver is inside a wall
    float sky = 0.0f;    ///< share of the directions that see the sky
    float noise = 0.0f;  ///< how far off the luminance of `light` may be (its standard error)
};

struct TraceSettings {
    uint32_t samples = 256;      // paths per receiver; powers of two spread best
    uint32_t bounces = 8;        // surfaces a path visits at most
    uint32_t lightCandidates = 16;  // lights compared at every place, one of which is sampled; a scene with fewer: all
    uint32_t glowCandidates = 4;    // glowing triangles compared the same way; 0: they give light only where a path meets them
    float portionMs = 8.0f;      // GPU time of one portion of work
    std::shared_ptr<RayPace> pace;  // shared with other jobs beside a game; none: this one goes at its own
    float rayLength = 1e30f;     // m; nothing farther is seen
    uint32_t seed = 0;
    /// Not the light that arrives, but how much of every light with a RayLight::channel is visible: TraceJob::visibility().
    /// Receivers are surfaces.
    bool visibility = false;
    // The same scene in another light, for this job alone:
    std::optional<RaySky> sky;                    // in place of the scene's
    std::optional<std::vector<RayLight>> lights;  // in place of the scene's (empty: none)
    bool glow = true;                             // false: its glowing surfaces give no light
};

class PathTracer;

/// A scene on the GPU.
class RayScene {
public:
    ~RayScene();
    RayScene(const RayScene&) = delete;
    RayScene& operator=(const RayScene&) = delete;

    /// Goes on with building it; true once rays can be traced. Never waits. TraceJob::update() calls it.
    bool update();
    /// Waits until it is ready.
    void finish();
    bool ready() const { return stage_ == Stage::Ready; }
    RayMethod method() const { return method_; }
    uint64_t gpuBytes() const { return bytes_; }
    size_t instances() const { return instanceCount_; }

private:
    friend class PathTracer;
    friend class TraceJob;
    friend class DistanceJob;  // DistanceTracer.h
    enum class Stage : uint8_t { Upload, Meshes, Instances, Ready };
    RayScene(rhi::Device& device, RayMethod method) : device_(device), method_(method) {}
    bool create(RaySceneData&& data, std::string* error);
    bool createStructures(const RaySceneData& data, std::string* error);
    void submitNext();
    void dropBuildInputs();

    rhi::Device& device_;
    RayMethod method_;
    Stage stage_ = Stage::Upload;
    bool started_ = false;
    uint64_t ticket_ = 0;
    uint64_t bytes_ = 0;
    size_t instanceCount_ = 0;
    uint32_t lightCount_ = 0;
    uint32_t emitterCount_ = 0, firstEmitter_ = 0;  // glowing triangles, in the triangles' buffer
    RaySky sky_;

    enum { Nodes, Vertices, Triangles, Instances, Materials, Lights, BufferCount };
    rhi::Buffer buffers_[BufferCount];
    uint64_t sizes_[BufferCount] = {};
    rhi::Texture texture_;
    rhi::TextureView textureView_;
    uint32_t textureSize_ = 1, textureLayers_ = 1;
    rhi::Buffer staging_;
    uint64_t stagingOffsets_[BufferCount + 1] = {};

    // ray tracing hardware
    struct Mesh {
        rhi::AccelerationStructure structure;
        rhi::AccelerationGeometry geometry;
        uint64_t scratch = 0;
    };
    std::vector<Mesh> meshes_;
    size_t nextMesh_ = 0;
    rhi::AccelerationStructure top_;
    rhi::Buffer indices_, instanceRecords_, scratch_;
    uint64_t scratchStart_ = 0, scratchSize_ = 0;
};

/// Receivers and the light that arrives at them.
class TraceJob {
public:
    ~TraceJob();
    TraceJob(const TraceJob&) = delete;
    TraceJob& operator=(const TraceJob&) = delete;

    /// Takes what the GPU finished and gives it the next portion; true once every receiver has its samples and results()
    /// can be read. Never waits.
    bool update();
    /// Waits until it is done.
    void finish();
    bool done() const { return done_; }
    float progress() const;  // 0..1
    /// The results, in the order of the receivers (empty before done()).
    std::vector<TraceResult> results() const;
    /// With TraceSettings::visibility: the share of the light of each channel that nothing is in the way of (1 where no light
    /// of the channel reaches).
    std::vector<std::array<float, 4>> visibility() const;

    struct Stats {
        uint32_t portions = 0;
        double gpuMs = 0.0;      // of all portions (0: the device has no timestamps)
        double longestMs = 0.0;  // the longest portion
        uint64_t paths = 0;
    };
    const Stats& stats() const { return stats_; }

private:
    friend class PathTracer;
    TraceJob(PathTracer& tracer, std::shared_ptr<RayScene> scene, const TraceSettings& settings);
    bool create(const std::vector<Receiver>& receivers, std::string* error);
    void collect();
    void submitPortion();  // (or not: the pace has nothing left for this frame)

    PathTracer& tracer_;
    std::shared_ptr<RayScene> scene_;
    TraceSettings settings_;
    uint32_t receiverCount_ = 0;
    uint32_t nextReceiver_ = 0;  // of the pass that is running
    uint32_t samplesDone_ = 0, passSamples_ = 0;
    bool wide_ = false;  // this pass: a group of threads per receiver
    uint64_t budget_;            // paths of the next portion
    uint64_t portionPaths_ = 0;  // of the one on the GPU
    uint64_t ticket_ = 0;
    bool running_ = false, copied_ = false, done_ = false;
    Stats stats_;
    rhi::Buffer settingsBuffer_, receivers_, results_, readback_, staging_, lights_;
    uint64_t lightBytes_ = 0;
    rhi::ResourceSetPool pool_;
    rhi::ResourceSet set_;
    rhi::QueryPool queries_;
};

/// The pipelines. It must outlive its scenes and jobs.
class PathTracer {
public:
    enum class Choice : uint8_t { Auto, Hardware, Tree };  // Auto: hardware where there is some
    /// None (and `error`) without the shaders, or when Hardware is asked for and the device has none.
    static std::unique_ptr<PathTracer> create(rhi::Device& device, const std::string& shaderDirectory, Choice choice = Choice::Auto,
                                              std::string* error = nullptr);
    ~PathTracer();
    PathTracer(const PathTracer&) = delete;
    PathTracer& operator=(const PathTracer&) = delete;

    RayMethod method() const { return method_; }
    /// Its shaders are compiled: at once, or some time after a create() inside rhi::AsyncPipelines. A job handed in before waits for it.
    bool ready() const { return rhi::pipelineReady(pipeline_) && rhi::pipelineReady(widePipeline_); }
    bool failed() const { return rhi::pipelineFailed(pipeline_) || rhi::pipelineFailed(widePipeline_); }
    /// RayBuildSettings::trees for scenes of this tracer.
    bool needsTrees() const { return method_ == RayMethod::Tree; }
    /// Starts uploading a scene. None (and `error`) when it does not fit the device.
    std::shared_ptr<RayScene> createScene(RaySceneData&& data, std::string* error = nullptr);
    std::unique_ptr<TraceJob> createJob(std::shared_ptr<RayScene> scene, const std::vector<Receiver>& receivers, const TraceSettings& settings,
                                        std::string* error = nullptr);

private:
    friend class TraceJob;
    explicit PathTracer(rhi::Device& device) : device_(device) {}
    bool init(const std::string& shaderDirectory, std::string* error);

    rhi::Device& device_;
    RayMethod method_ = RayMethod::Tree;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    rhi::Pipeline pipeline_, widePipeline_, visibilityPipeline_;
    rhi::Sampler sampler_;
};

}  // namespace me::raytracing
