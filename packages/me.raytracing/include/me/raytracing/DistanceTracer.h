#pragma once
// How far places in the air see (docs/design/light-probes.md): for light probes, which must not light what is behind a wall.
// Every place gets a small map of what is around it over all directions (the sphere unfolded into a square, an octahedral map), and
// a bit for each of its 26 neighbours in a grid: is the way there free? Runs on the scene of a PathTracer:
//
//   auto tracer = DistanceTracer::create(device, shaderDirectory, pathTracer->method(), &error);
//   auto job = tracer->createJob(scene, places, settings, &error);
//   ... every frame: if (job->update()) use(job->results());  // never waits for the GPU
//
// Like TraceJob, a job keeps one portion of work on the GPU, as big as fits into DistanceSettings::portionMs.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/raytracing/RayPace.h"
#include "me/raytracing/RayTracer.h"

namespace me::raytracing {

struct DistancePlace {
    Vec3 position;
    float step = 1.0f;  // m to its neighbours in the grid; distances are measured up to DistanceSettings::reach times this
};
static_assert(sizeof(DistancePlace) == 16);

struct DistanceSettings {
    Vec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // the grid's, unit length: directions and neighbours are along them
    float reach = 2.0f;
    uint32_t raysPerSide = 4;  // raysPerSide x raysPerSide rays between four texels of the map
    float portionMs = 8.0f;
    std::shared_ptr<RayPace> pace;  // as TraceSettings::pace
};

struct DistanceResult {
    static constexpr uint32_t kSide = 13;  // texels a side of the octahedral map; the outer ones lie on its edges
    /// Per texel, row by row: how near what stands that way is, as 1 / (|x| + |y| + |z|) of the place a ray meets, in steps from
    /// here along the grid's axes. In this measure a wall is linear over each face of the octahedron, so bilinear filtering
    /// keeps it where it is, and the texels lie on the planes between the faces, where walls along the grid bend in it. They are
    /// those that, filtered, come closest to all rays. (Nothing within the reach: as if
    /// it ended there.)
    float nearness[kSide * kSide];
    /// Bit (x + 1) + 3 * (y + 1) + 9 * (z + 1): nothing is between this place and its neighbour at (x, y, z) steps.
    uint32_t free = 0;
    /// Share of the rays that met a surface from behind, 65535 = all.
    uint32_t back = 0;
};
static_assert(sizeof(DistanceResult) == 171 * 4);

/// Turns the sums a DistanceJob read back into results: work for another thread when there are many.
void fitDistances(std::vector<DistanceResult>& sums, uint32_t raysPerSide = 4);

/// The direction of a point of the octahedral map (0..1 both ways), in the grid's axes; the shaders' meOctaDirection.
Vec3 octaDirection(float u, float v);

class DistanceTracer;

class DistanceJob {
public:
    ~DistanceJob();
    DistanceJob(const DistanceJob&) = delete;
    DistanceJob& operator=(const DistanceJob&) = delete;
    /// Goes on with the work; true once results() can be read. Never waits.
    bool update();
    void finish();
    bool done() const { return done_; }
    float progress() const { return count_ == 0 || done_ ? 1.0f : static_cast<float>(next_) / static_cast<float>(count_); }
    std::vector<DistanceResult> results() const;  // in the order of the places; empty before done()
    /// What the GPU wrote, quick to take: fitDistances() makes the results of it, on any thread.
    std::vector<DistanceResult> sums() const;

private:
    friend class DistanceTracer;
    DistanceJob(DistanceTracer& tracer, std::shared_ptr<RayScene> scene, const DistanceSettings& settings)
        : tracer_(tracer), scene_(std::move(scene)), settings_(settings) {}
    bool create(const std::vector<DistancePlace>& places, std::string* error);
    void submitPortion();

    DistanceTracer& tracer_;
    std::shared_ptr<RayScene> scene_;
    DistanceSettings settings_;
    uint32_t count_ = 0, next_ = 0, portion_ = 256;
    uint32_t handedIn_ = 0;  // the one on the GPU
    uint64_t ticket_ = 0;
    bool running_ = false, done_ = false;
    rhi::Buffer settingsBuffer_, places_, results_, readback_, staging_;
    rhi::ResourceSetPool pool_;
    rhi::ResourceSet set_;
    rhi::QueryPool queries_;
};

/// The pipeline. It must outlive its jobs.
class DistanceTracer {
public:
    /// `method`: the PathTracer's whose scenes it gets.
    static std::unique_ptr<DistanceTracer> create(rhi::Device& device, const std::string& shaderDirectory, RayMethod method, std::string* error = nullptr);
    ~DistanceTracer();
    DistanceTracer(const DistanceTracer&) = delete;
    DistanceTracer& operator=(const DistanceTracer&) = delete;
    bool ready() const { return rhi::pipelineReady(pipeline_); }  // as PathTracer::ready()
    bool failed() const { return rhi::pipelineFailed(pipeline_); }
    std::unique_ptr<DistanceJob> createJob(std::shared_ptr<RayScene> scene, const std::vector<DistancePlace>& places, const DistanceSettings& settings,
                                           std::string* error = nullptr);

private:
    friend class DistanceJob;
    DistanceTracer(rhi::Device& device, RayMethod method) : device_(device), method_(method) {}
    bool init(const std::string& shaderDirectory, std::string* error);

    rhi::Device& device_;
    RayMethod method_;
    rhi::ResourceSetLayout setLayout_;
    rhi::PipelineLayout layout_;
    rhi::Pipeline pipeline_;
    rhi::Sampler sampler_;
};

}  // namespace me::raytracing
