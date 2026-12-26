#include "me/raytracing/DistanceTracer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "RayShaders.h"
#include "me/rhi/CommandList.h"

namespace me::raytracing {
namespace {

using namespace rhi;

constexpr uint32_t kLeast = 8;  // places of a portion (each is a group of csProbeDistance)
constexpr uint32_t kFirstShared = 32;  // places of the first portion beside a game

// Must match DistanceSettings of shaders/lib/me_probedistance.slang.
struct SettingsBlock {
    float axes[3][4];
};
struct Portion {
    uint32_t first, count;
};

constexpr uint32_t kTexels = DistanceResult::kSide * DistanceResult::kSide;
// Where a texel keeps its sum: on the map's edges two (at its corners four) stand for one direction. (texelAt of the shader)
uint32_t texelAt(uint32_t x, uint32_t y) {
    constexpr uint32_t last = DistanceResult::kSide - 1;
    if (x == 0 || x == last) y = std::min(y, last - y);
    if (y == 0 || y == last) x = std::min(x, last - x);
    return y * DistanceResult::kSide + x;
}

using Solution = std::array<float, size_t{kTexels} * kTexels>;

// What turns the shader's sums into texels: the inverse of how much the texels share rays (least squares; the rays go the
// same ways from every place, so it is one matrix).
Solution solve(uint32_t raysPerSide) {
    constexpr size_t n = kTexels;
    std::vector<double> a(n * n * 2, 0.0);  // the matrix and beside it, first, the identity
    const uint32_t across = raysPerSide * (DistanceResult::kSide - 1);
    for (uint32_t i = 0; i < across * across; ++i) {
        const float x = (static_cast<float>(i % across) + 0.5f) / static_cast<float>(raysPerSide);
        const float y = (static_cast<float>(i / across) + 0.5f) / static_cast<float>(raysPerSide);
        const float x0 = std::floor(x), y0 = std::floor(y), fx = x - x0, fy = y - y0;
        uint32_t texel[4];
        double weight[4];
        for (uint32_t c = 0; c < 4; ++c) {
            texel[c] = texelAt(static_cast<uint32_t>(x0) + (c & 1), static_cast<uint32_t>(y0) + (c >> 1));
            weight[c] = static_cast<double>(c & 1 ? fx : 1 - fx) * static_cast<double>(c >> 1 ? fy : 1 - fy);
        }
        for (int p = 0; p < 4; ++p)
            for (int q = 0; q < 4; ++q) a[texel[p] * n * 2 + texel[q]] += weight[p] * weight[q];
    }
    for (size_t i = 0; i < n; ++i) {
        a[i * n * 2 + n + i] = 1.0;
        if (a[i * n * 2 + i] == 0.0) a[i * n * 2 + i] = 1.0;  // (another texel stands for it)
    }
    for (size_t c = 0; c < n; ++c) {  // Gauss-Jordan; it is symmetric and positive: no pivoting needed
        const double over = 1.0 / a[c * n * 2 + c];
        for (size_t k = 0; k < n * 2; ++k) a[c * n * 2 + k] *= over;
        for (size_t r = 0; r < n; ++r) {
            const double f = a[r * n * 2 + c];
            if (r == c || f == 0.0) continue;
            for (size_t k = 0; k < n * 2; ++k) a[r * n * 2 + k] -= f * a[c * n * 2 + k];
        }
    }
    Solution out;
    for (size_t r = 0; r < n; ++r)
        for (size_t c = 0; c < n; ++c) out[r * n + c] = static_cast<float>(a[r * n * 2 + n + c]);
    return out;
}

}  // namespace

Vec3 octaDirection(float u, float v) {
    const float x = u * 2.0f - 1.0f, y = v * 2.0f - 1.0f;
    Vec3 d{x, y, 1.0f - std::abs(x) - std::abs(y)};
    const float t = std::clamp(-d.z, 0.0f, 1.0f);
    d.x += d.x >= 0.0f ? -t : t;
    d.y += d.y >= 0.0f ? -t : t;
    return normalize(d);
}

// ================================================================================ DistanceTracer

std::unique_ptr<DistanceTracer> DistanceTracer::create(Device& device, const std::string& shaderDirectory, RayMethod method, std::string* error) {
    std::unique_ptr<DistanceTracer> tracer(new DistanceTracer(device, method));
    return tracer->init(shaderDirectory, error) ? std::move(tracer) : nullptr;
}

bool DistanceTracer::init(const std::string& shaderDirectory, std::string* error) {
    const bool hardware = method_ == RayMethod::Hardware;
    const std::string name = hardware ? "probedistancehw.csProbeDistance" : "probedistance.csProbeDistance";
    const std::vector<uint32_t> code = readRayShader(shaderDirectory + "/" + name + shaderFileSuffix(device_.caps()), error);
    if (code.empty()) return false;
    const ShaderStages cs = shader_stage::Compute;
    std::vector<ResourceBinding> bindings = {{0, ResourceType::UniformBuffer, 1, cs, {}}};
    for (uint32_t b = hardware ? 2 : 1; b <= 7; ++b) bindings.push_back({b, ResourceType::StorageBuffer, 1, cs, {}});
    bindings.push_back({9, ResourceType::SampledTexture, 1, cs, {}});
    bindings.push_back({10, ResourceType::Sampler, 1, cs, {}});
    if (hardware) bindings.push_back({11, ResourceType::AccelerationStructure, 1, cs, {}});
    setLayout_ = device_.createSetLayout(bindings, "Probe distances");
    const PushConstantRange push{cs, 0, sizeof(Portion)};
    if (setLayout_) layout_ = device_.createPipelineLayout({{&setLayout_, 1}, {&push, 1}, "Probe distances"});
    SamplerDesc sampler;
    sampler.mipmapMode = MipmapMode::Nearest;
    sampler_ = device_.createSampler(sampler);
    const ShaderModule shader = device_.createShader({code, {}}, name.c_str());
    if (shader && layout_) {
        ComputePipelineDesc desc;
        desc.shader = shader;
        desc.entry = "csProbeDistance";
        desc.layout = layout_;
        desc.name = "Probe distances";
        pipeline_ = device_.createComputePipeline(desc);
    }
    if (shader) device_.destroyShader(shader);
    if (!pipeline_ || !sampler_) {
        if (error) *error = "the pipeline for the distances around probes could not be created";
        return false;
    }
    return true;
}

DistanceTracer::~DistanceTracer() {
    if (pipeline_) device_.destroyPipeline(pipeline_);
    if (sampler_) device_.destroySampler(sampler_);
    if (layout_) device_.destroyPipelineLayout(layout_);
    if (setLayout_) device_.destroySetLayout(setLayout_);
}

std::unique_ptr<DistanceJob> DistanceTracer::createJob(std::shared_ptr<RayScene> scene, const std::vector<DistancePlace>& places, const DistanceSettings& settings,
                                                       std::string* error) {
    if (!scene || scene->method() != method_) {
        if (error) *error = scene ? "the scene was made for the other way of tracing rays" : "no scene";
        return nullptr;
    }
    std::unique_ptr<DistanceJob> job(new DistanceJob(*this, std::move(scene), settings));
    return job->create(places, error) ? std::move(job) : nullptr;
}

// ================================================================================ DistanceJob

bool DistanceJob::create(const std::vector<DistancePlace>& places, std::string* error) {
    Device& device = tracer_.device_;
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    if (places.size() * sizeof(DistanceResult) > device.caps().maxStorageBufferRange)
        return fail("more places than the graphics card can work on at once: split them into several jobs");
    count_ = static_cast<uint32_t>(places.size());
    if (count_ == 0) {
        done_ = true;
        return true;
    }
    const uint64_t placeBytes = places.size() * sizeof(DistancePlace), resultBytes = places.size() * sizeof(DistanceResult);
    staging_ = device.createBuffer({placeBytes, buffer_usage::TransferSrc, Memory::Upload, "Probe distances places upload"});
    places_ = device.createBuffer({placeBytes, buffer_usage::Storage | buffer_usage::TransferDst, Memory::GpuOnly, "Probe distances places"});
    results_ = device.createBuffer({resultBytes, buffer_usage::Storage | buffer_usage::TransferSrc, Memory::GpuOnly, "Probe distances results"});
    readback_ = device.createBuffer({resultBytes, buffer_usage::TransferDst, Memory::Readback, "Probe distances readback"});
    settingsBuffer_ = device.createBuffer({sizeof(SettingsBlock), buffer_usage::Uniform, Memory::Upload, "Probe distances settings"});
    if (!staging_ || !places_ || !results_ || !readback_ || !settingsBuffer_) return fail("no memory for the distances around probes");
    std::memcpy(device.mapped(staging_), places.data(), placeBytes);
    device.flush(staging_, 0, placeBytes);
    SettingsBlock block{};
    for (int i = 0; i < 3; ++i) {
        block.axes[i][0] = settings_.axes[i].x;
        block.axes[i][1] = settings_.axes[i].y;
        block.axes[i][2] = settings_.axes[i].z;
    }
    block.axes[0][3] = settings_.reach;
    block.axes[1][3] = static_cast<float>(std::max(settings_.raysPerSide, 1u));
    std::memcpy(device.mapped(settingsBuffer_), &block, sizeof block);
    device.flush(settingsBuffer_, 0, sizeof block);

    const bool hardware = tracer_.method_ == RayMethod::Hardware;
    std::vector<PoolSize> sizes = {{ResourceType::UniformBuffer, 1}, {ResourceType::StorageBuffer, 7}, {ResourceType::SampledTexture, 1}, {ResourceType::Sampler, 1}};
    if (hardware) sizes.push_back({ResourceType::AccelerationStructure, 1});
    pool_ = device.createSetPool(1, sizes);
    if (pool_) set_ = device.allocateSet(pool_, tracer_.setLayout_);
    if (!set_) return fail("no resource set for the distances around probes");
    std::vector<ResourceWrite> writes = {bufferWrite(0, ResourceType::UniformBuffer, settingsBuffer_)};
    for (int i = hardware ? 1 : 0; i < RayScene::Lights; ++i) writes.push_back(bufferWrite(1 + i, ResourceType::StorageBuffer, scene_->buffers_[i]));
    writes.push_back(bufferWrite(6, ResourceType::StorageBuffer, places_));
    writes.push_back(bufferWrite(7, ResourceType::StorageBuffer, results_));
    writes.push_back(textureWrite(9, ResourceType::SampledTexture, scene_->textureView_));
    writes.push_back(textureWrite(10, ResourceType::Sampler, {}, Layout::Undefined, tracer_.sampler_));
    if (hardware) writes.push_back(accelerationStructureWrite(11, scene_->top_));
    device.updateSet(set_, writes);
    if (device.caps().timestamps) queries_ = device.createTimestampPool(2);
    return true;
}

void DistanceJob::submitPortion() {
    Device& device = tracer_.device_;
    if (settings_.pace) {
        const uint64_t may = settings_.pace->portion(RayPace::Work::Distances, settings_.portionMs, queries_ ? kFirstShared : 256);
        if (may == 0) return;
        portion_ = static_cast<uint32_t>(std::clamp<uint64_t>(may, kLeast, 1000000));
    }
    const Portion p{next_, std::min({count_ - next_, portion_, 65535u})};
    const bool first = next_ == 0;
    next_ += p.count;
    handedIn_ = p.count;
    if (settings_.pace) settings_.pace->handedIn(RayPace::Work::Distances, p.count);
    const bool last = next_ == count_;
    ticket_ = device.submitAsync([&](CommandList& cmd) {
        if (first) cmd.copyBuffer(staging_, places_, BufferCopy{0, 0, uint64_t{count_} * sizeof(DistancePlace)});
        cmd.barrier(MemoryBarrier{stage::Copy | stage::ComputeShader, access::TransferWrite | access::ShaderWrite, stage::ComputeShader,
                                  access::ShaderRead | access::ShaderWrite});
        if (queries_) {
            cmd.resetQueries(queries_, 0, 2);
            // (after what others gave the queue before: their time is not this one's)
            cmd.barrier(MemoryBarrier{stage::AllCommands, 0, stage::ComputeShader, 0});
            cmd.writeTimestamp(stage::AllCommands, queries_, 0);
        }
        cmd.bindPipeline(BindPoint::Compute, tracer_.pipeline_);
        cmd.bindSets(BindPoint::Compute, tracer_.layout_, 0, {set_});
        cmd.pushConstants(tracer_.layout_, shader_stage::Compute, 0, sizeof p, &p);
        cmd.dispatch(p.count, 1, 1);
        if (queries_) cmd.writeTimestamp(stage::ComputeShader, queries_, 1);
        if (last) {
            cmd.barrier(MemoryBarrier{stage::ComputeShader, access::ShaderWrite, stage::Copy, access::TransferRead});
            cmd.copyBuffer(results_, readback_, BufferCopy{0, 0, uint64_t{count_} * sizeof(DistanceResult)});
            cmd.barrier(MemoryBarrier{stage::Copy, access::TransferWrite, stage::Host, access::HostRead});
        }
    });
    running_ = true;
}

bool DistanceJob::update() {
    if (done_) return true;
    if (!scene_->update()) return false;
    Device& device = tracer_.device_;
    if (running_) {
        if (!device.finished(ticket_)) return false;
        running_ = false;
        if (staging_) device.destroyBuffer(staging_);
        staging_ = {};
        uint64_t ticks[2] = {};
        if (queries_ && device.timestamps(queries_, 0, 2, ticks) && ticks[1] > ticks[0]) {
            const double ms = static_cast<double>(ticks[1] - ticks[0]) * device.caps().timestampPeriodNs * 1e-6;
            const double scale = std::clamp(static_cast<double>(settings_.portionMs) / std::max(ms, 1e-3), 0.125, 4.0);
            portion_ = std::max(static_cast<uint32_t>(std::min(portion_ * scale, 1e6)), kLeast);
            if (settings_.pace) settings_.pace->took(RayPace::Work::Distances, handedIn_, ms);
        }
        if (next_ == count_) {
            device.invalidate(readback_, 0, UINT64_MAX);
            done_ = true;
            return true;
        }
    }
    submitPortion();
    return false;
}

void DistanceJob::finish() {
    settings_.pace.reset();  // (no frame gives it more while it is waited for)
    if (!done_) scene_->finish();
    while (!update()) tracer_.device_.wait(ticket_);
}

std::vector<DistanceResult> DistanceJob::sums() const {
    std::vector<DistanceResult> out;
    if (!done_ || count_ == 0) return out;
    if (const auto* in = static_cast<const DistanceResult*>(tracer_.device_.mapped(readback_))) out.assign(in, in + count_);
    return out;
}

std::vector<DistanceResult> DistanceJob::results() const {
    std::vector<DistanceResult> out = sums();
    fitDistances(out, settings_.raysPerSide);
    return out;
}

void fitDistances(std::vector<DistanceResult>& results, uint32_t raysPerSide) {
    static const Solution usual = solve(DistanceSettings{}.raysPerSide);
    raysPerSide = std::max(raysPerSide, 1u);
    std::unique_ptr<Solution> other;
    if (raysPerSide != DistanceSettings{}.raysPerSide) other = std::make_unique<Solution>(solve(raysPerSide));
    const Solution& solution = other ? *other : usual;
    for (DistanceResult& r : results) {
        float sums[kTexels];
        std::copy(std::begin(r.nearness), std::end(r.nearness), sums);
        for (uint32_t t = 0; t < kTexels; ++t) {
            float v = 0.0f;
            const float* row = &solution[size_t{texelAt(t % DistanceResult::kSide, t / DistanceResult::kSide)} * kTexels];
            for (uint32_t k = 0; k < kTexels; ++k) v += row[k] * sums[k];
            r.nearness[t] = std::max(v, 0.0f);
        }
    }
}

DistanceJob::~DistanceJob() {
    Device& device = tracer_.device_;
    if (running_) device.wait(ticket_);
    if (queries_) device.destroyQueryPool(queries_);
    if (pool_) device.destroySetPool(pool_);
    for (const Buffer b : {staging_, places_, results_, readback_, settingsBuffer_})
        if (b) device.destroyBuffer(b);
}

}  // namespace me::raytracing
