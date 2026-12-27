#include "me/raytracing/RayTracer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>

#include "RayShaders.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"
#include "me/rhi/CommandList.h"

namespace me::raytracing {
namespace {

using namespace rhi;

constexpr uint32_t kGroup = 64;                       // numthreads of csPathTrace
constexpr uint32_t kMostGroups = 65535;               // of one dispatch, on every device
constexpr uint32_t kMostSamples = 64;                 // of a receiver in one dispatch
constexpr uint32_t kWideSamples = 32;                 // from here on csPathTraceWide: the threads of a group share a receiver's samples
constexpr uint64_t kFirstBudget = 1u << 14;           // paths of the first portion: its time says how big the next may be
constexpr uint64_t kFirstShared = 1u << 12;           // the same beside a game
constexpr uint64_t kScratch = 32ull << 20;            // for building several meshes at a time
constexpr uint64_t kTrianglesPerSubmit = 1u << 18;    // built at a time: a game goes on beside it

// Must match RtScene of shaders/lib/me_pathtrace.slang.
struct SceneBlock {
    float skyUp[4], skyHorizon[4], skyDown[4];
    uint32_t lightCount, bounces, candidates, seed;
    float rayLength;
    uint32_t emitterCount, firstEmitter, emitterCandidates;
};
static_assert(sizeof(SceneBlock) == 80);
struct Portion {
    uint32_t firstReceiver, receivers, firstSample, samples;
};
struct GpuResult {
    float light[4], alongX[4], alongY[4], alongZ[4];
};
static_assert(sizeof(GpuResult) == 64);

void setColor(float out[4], Vec3 c) {
    out[0] = c.x;
    out[1] = c.y;
    out[2] = c.z;
    out[3] = 0;
}

}  // namespace

std::vector<uint32_t> readRayShader(const std::string& path, std::string* error) {
    auto file = vfs::open(path);  // loose, or in a game build's shader package
    if (!file || file->size() == 0) {
        if (error) *error = "shader not found: " + path;
        return {};
    }
    const size_t size = static_cast<size_t>(file->size());
    std::vector<uint32_t> words((size + 3) / 4, 0u);  // SPIR-V words, or WGSL text padded to whole words
    file->read(0, words.data(), size);
    return words;
}

const char* rayMethodName(RayMethod method) { return method == RayMethod::Hardware ? "ray tracing hardware" : "scene tree"; }

// ================================================================================ PathTracer

std::unique_ptr<PathTracer> PathTracer::create(Device& device, const std::string& shaderDirectory, Choice choice, std::string* error) {
    const bool hardware = device.caps().rayQuery;
    if (choice == Choice::Hardware && !hardware) {
        if (error) *error = "the graphics card cannot trace rays in hardware: " + device.caps().rayQueryReason;
        return nullptr;
    }
    std::unique_ptr<PathTracer> tracer(new PathTracer(device));
    tracer->method_ = hardware && choice != Choice::Tree ? RayMethod::Hardware : RayMethod::Tree;
    return tracer->init(shaderDirectory, error) ? std::move(tracer) : nullptr;
}

bool PathTracer::init(const std::string& shaderDirectory, std::string* error) {
    const bool hardware = method_ == RayMethod::Hardware;
    const ShaderStages cs = shader_stage::Compute;
    std::vector<ResourceBinding> bindings = {{0, ResourceType::UniformBuffer, 1, cs, {}}};
    for (uint32_t b = hardware ? 2 : 1; b <= 8; ++b) bindings.push_back({b, ResourceType::StorageBuffer, 1, cs, {}});
    bindings.push_back({9, ResourceType::SampledTexture, 1, cs, {}});
    bindings.push_back({10, ResourceType::Sampler, 1, cs, {}});
    if (hardware) bindings.push_back({11, ResourceType::AccelerationStructure, 1, cs, {}});
    setLayout_ = device_.createSetLayout(bindings, "Path tracer");
    const PushConstantRange push{cs, 0, sizeof(Portion)};
    if (setLayout_) layout_ = device_.createPipelineLayout({{&setLayout_, 1}, {&push, 1}, "Path tracer"});
    SamplerDesc sampler;
    sampler.mipmapMode = MipmapMode::Nearest;
    sampler_ = device_.createSampler(sampler);
    const auto pipeline = [&](const char* entry, const char* label) -> Pipeline {
        const std::string name = std::string(hardware ? "pathtracehw." : "pathtrace.") + entry;
        const std::vector<uint32_t> code = readRayShader(shaderDirectory + "/" + name + shaderFileSuffix(device_.caps()), error);
        const ShaderModule shader = code.empty() || !layout_ ? ShaderModule{} : device_.createShader({code, {}}, name.c_str());
        if (!shader) return {};
        ComputePipelineDesc desc;
        desc.shader = shader;
        desc.entry = entry;
        desc.layout = layout_;
        desc.name = label;
        const Pipeline made = device_.createComputePipeline(desc);
        device_.destroyShader(shader);
        return made;
    };
    pipeline_ = pipeline("csPathTrace", hardware ? "Path tracer (ray tracing hardware)" : "Path tracer (scene tree)");
    if (pipeline_) widePipeline_ = pipeline("csPathTraceWide", hardware ? "Path tracer, few receivers (ray tracing hardware)" : "Path tracer, few receivers (scene tree)");
    if (widePipeline_) visibilityPipeline_ = pipeline("csLightVisibility", hardware ? "Light visibility (ray tracing hardware)" : "Light visibility (scene tree)");
    if (!pipeline_ || !widePipeline_ || !visibilityPipeline_ || !sampler_) {
        if (error && error->empty()) *error = "the path tracer's pipelines could not be created";
        return false;
    }
    return true;
}

PathTracer::~PathTracer() {
    if (pipeline_) device_.destroyPipeline(pipeline_);
    if (widePipeline_) device_.destroyPipeline(widePipeline_);
    if (visibilityPipeline_) device_.destroyPipeline(visibilityPipeline_);
    if (sampler_) device_.destroySampler(sampler_);
    // the layouts go at once: nothing that is still running needs them after its set was bound
    if (layout_) device_.destroyPipelineLayout(layout_);
    if (setLayout_) device_.destroySetLayout(setLayout_);
}

std::shared_ptr<RayScene> PathTracer::createScene(RaySceneData&& data, std::string* error) {
    if (needsTrees() && !data.trees) {
        if (error) *error = "the scene was built without trees (RayBuildSettings::trees), and this graphics card needs them";
        return nullptr;
    }
    std::shared_ptr<RayScene> scene(new RayScene(device_, method_));
    return scene->create(std::move(data), error) ? scene : nullptr;
}

std::unique_ptr<TraceJob> PathTracer::createJob(std::shared_ptr<RayScene> scene, const std::vector<Receiver>& receivers, const TraceSettings& settings,
                                                std::string* error) {
    if (!scene) {
        if (error) *error = "no scene";
        return nullptr;
    }
    std::unique_ptr<TraceJob> job(new TraceJob(*this, std::move(scene), settings));
    return job->create(receivers, error) ? std::move(job) : nullptr;
}

// ================================================================================ RayScene

bool RayScene::create(RaySceneData&& data, std::string* error) {
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return false;
    };
    instanceCount_ = data.instances.size();
    lightCount_ = static_cast<uint32_t>(data.lights.size());
    // The glowing triangles go after the others in one buffer: WebGPU promises a shader eight storage buffers, all in use.
    static_assert(sizeof(GpuEmitter) == sizeof(GpuTriangle));
    emitterCount_ = static_cast<uint32_t>(data.emitters.size());
    firstEmitter_ = static_cast<uint32_t>(data.triangles.size());
    if (emitterCount_) {
        data.triangles.resize(data.triangles.size() + data.emitters.size());
        std::memcpy(data.triangles.data() + firstEmitter_, data.emitters.data(), data.emitters.size() * sizeof(GpuEmitter));
    }
    sky_ = data.sky;
    const bool hardware = method_ == RayMethod::Hardware;

    struct Part {
        const char* name;
        const void* bytes;
        uint64_t size, stride;
    };
    const auto part = [](const char* name, const auto& v) { return Part{name, v.data(), v.size() * sizeof(v[0]), sizeof(v[0])}; };
    Part parts[BufferCount] = {part("Ray scene nodes", data.nodes),         part("Ray scene vertices", data.vertices),
                               part("Ray scene triangles", data.triangles), part("Ray scene instances", data.instances),
                               part("Ray scene materials", data.materials), part("Ray scene lights", data.lights)};
    if (hardware) parts[Nodes].size = 0;

    textureSize_ = data.textureLayers ? data.textureSize : 1;
    textureLayers_ = std::max(data.textureLayers, 1u);
    static const uint8_t white[4] = {255, 255, 255, 255};
    const uint64_t texelBytes = data.textureLayers ? data.texels.size() : sizeof white;
    uint64_t staged = 0;
    for (int i = 0; i < BufferCount; ++i) {
        stagingOffsets_[i] = staged;
        staged += (parts[i].size + 15) & ~uint64_t{15};
    }
    stagingOffsets_[BufferCount] = staged;

    staging_ = device_.createBuffer({staged + texelBytes, buffer_usage::TransferSrc, Memory::Upload, "Ray scene upload"});
    if (!staging_) return fail("no memory for uploading the scene");
    auto* mapped = static_cast<uint8_t*>(device_.mapped(staging_));
    for (int i = 0; i < BufferCount; ++i) {
        sizes_[i] = parts[i].size;
        if (parts[i].size > device_.caps().maxStorageBufferRange)
            return fail(std::format("{}: {} MB, the graphics card reads at most {} MB from one buffer", parts[i].name, parts[i].size >> 20,
                                    device_.caps().maxStorageBufferRange >> 20));
        BufferUsage usage = buffer_usage::Storage | buffer_usage::TransferDst;
        if (hardware && i == Vertices) usage |= buffer_usage::AccelerationStructureInput | buffer_usage::DeviceAddress;
        if (i == Nodes && hardware) continue;
        // (a buffer cannot be empty: room for one record nothing reads)
        buffers_[i] = device_.createBuffer({std::max(parts[i].size, parts[i].stride), usage, Memory::GpuOnly, parts[i].name});
        if (!buffers_[i]) return fail(std::format("no GPU memory for {} ({} MB)", parts[i].name, parts[i].size >> 20));
        bytes_ += std::max(parts[i].size, parts[i].stride);
        if (parts[i].size) std::memcpy(mapped + stagingOffsets_[i], parts[i].bytes, parts[i].size);
    }
    std::memcpy(mapped + staged, data.textureLayers ? data.texels.data() : white, texelBytes);
    device_.flush(staging_, 0, staged + texelBytes);

    TextureDesc texture;
    texture.format = Format::RGBA8Srgb;
    texture.width = texture.height = textureSize_;
    texture.layers = textureLayers_;
    texture.usage = texture_usage::Sampled | texture_usage::TransferDst;
    texture.name = "Ray scene textures";
    texture_ = device_.createTexture(texture);
    if (texture_) textureView_ = device_.createView(texture_, {ViewType::Tex2DArray});
    if (!textureView_) return fail(std::format("the graphics card cannot hold {} textures of {} x {} pixels", textureLayers_, textureSize_, textureSize_));
    bytes_ += textureBytes(texture);
    return !hardware || createStructures(data, error);
}

bool RayScene::createStructures(const RaySceneData& data, std::string* error) {
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    const BufferUsage input = buffer_usage::AccelerationStructureInput | buffer_usage::DeviceAddress;
    // the builds read plain lists of indices, counted from the mesh's first vertex
    if (!data.triangles.empty()) {
        indices_ = device_.createBuffer({data.triangles.size() * 12, input, Memory::Upload, "Ray scene build indices"});
        if (!indices_) return fail("no memory for the indices of the acceleration structures");
        auto* out = static_cast<uint32_t*>(device_.mapped(indices_));
        for (const RaySceneData::Mesh& m : data.meshes)
            for (uint32_t t = m.firstTriangle; t < m.firstTriangle + m.triangleCount; ++t)
                for (const uint32_t v : data.triangles[t].vertices) *out++ = v - m.firstVertex;
        device_.flush(indices_, 0, UINT64_MAX);
    }
    const uint64_t align = device_.caps().accelerationScratchAlignment;
    uint64_t biggest = 0, all = 0;
    for (const RaySceneData::Mesh& m : data.meshes) {
        Mesh out;
        if (m.triangleCount) {
            out.geometry.vertices = buffers_[Vertices];
            out.geometry.vertexOffset = uint64_t{m.firstVertex} * sizeof(GpuVertex);
            out.geometry.vertexStride = sizeof(GpuVertex);
            out.geometry.vertexCount = m.vertexCount;
            out.geometry.indices = indices_;
            out.geometry.indexOffset = uint64_t{m.firstTriangle} * 12;
            out.geometry.indexCount = m.triangleCount * 3;
            AccelerationStructureDesc desc;
            desc.geometries = {&out.geometry, 1};
            desc.name = "Ray scene mesh";
            out.structure = device_.createAccelerationStructure(desc);
            if (!out.structure) {
                meshes_.push_back(out);
                return fail("no GPU memory for an acceleration structure");
            }
            out.scratch = (device_.accelerationScratchSize(out.structure) + align - 1) / align * align;
            bytes_ += device_.accelerationStructureSize(out.structure);
            biggest = std::max(biggest, out.scratch);
            all += out.scratch;
        }
        meshes_.push_back(out);
    }

    std::vector<AccelerationInstance> records(data.instances.size());
    for (uint32_t i = 0; i < records.size(); ++i) {
        const GpuInstance& in = data.instances[i];
        std::memcpy(records[i].transform, in.objectToWorld, sizeof records[i].transform);
        if (i >= 1u << 24) return fail("more than 16.7 million instances");  // what the hardware's records can count
        records[i].customIndex = i;
        records[i].flags = acceleration_instance::DisableCulling | ((in.flags & 1u) ? acceleration_instance::ForceNonOpaque : acceleration_instance::ForceOpaque);
        records[i].mask = (in.flags & 2u) ? 1u : 3u;  // (ME_RT_CASTERS)
        records[i].structure = device_.accelerationStructureAddress(meshes_[data.instanceMesh[i]].structure);
    }
    const uint64_t recordBytes = std::max<uint64_t>(records.size(), 1) * sizeof(AccelerationInstance);
    instanceRecords_ = device_.createBuffer({recordBytes, input, Memory::Upload, "Ray scene build instances"});
    AccelerationStructureDesc desc;
    desc.topLevel = true;
    desc.maxInstances = static_cast<uint32_t>(records.size());
    desc.name = "Ray scene";
    top_ = device_.createAccelerationStructure(desc);
    if (!instanceRecords_ || !top_) return fail("no GPU memory for the scene's acceleration structure");
    std::memcpy(device_.mapped(instanceRecords_), records.data(), records.size() * sizeof(AccelerationInstance));
    device_.flush(instanceRecords_, 0, UINT64_MAX);
    bytes_ += device_.accelerationStructureSize(top_);

    scratchSize_ = std::max({biggest, std::min(all, kScratch), device_.accelerationScratchSize(top_)});
    scratch_ = device_.createBuffer({scratchSize_ + align, buffer_usage::Storage | buffer_usage::DeviceAddress, Memory::GpuOnly, "Ray scene build scratch"});
    if (!scratch_) return fail("no GPU memory for building the acceleration structures");
    const uint64_t address = device_.bufferAddress(scratch_);
    scratchStart_ = (address + align - 1) / align * align - address;
    return true;
}

// The next part of the work; stage_ says what the GPU got last.
void RayScene::submitNext() {
    // (the scratch memory is used again by the builds after it: it counts as read and written by them)
    const auto structuresBuilt = [](CommandList& cmd, Stages stages) {
        const bool build = stages == stage::AccelerationStructureBuild;
        cmd.barrier(MemoryBarrier{stage::AccelerationStructureBuild, access::AccelerationStructureWrite | access::AccelerationStructureRead, stages,
                                  build ? access::AccelerationStructureRead | access::AccelerationStructureWrite : access::AccelerationStructureRead});
    };
    switch (stage_) {
        case Stage::Upload:
            ticket_ = device_.submitAsync([&](CommandList& cmd) {
                for (int i = 0; i < BufferCount; ++i)
                    if (sizes_[i] && buffers_[i]) cmd.copyBuffer(staging_, buffers_[i], BufferCopy{stagingOffsets_[i], 0, sizes_[i]});
                imageBarrier(cmd, texture_, aspect::Color, Layout::Undefined, Layout::TransferDst, stage::TopOfPipe, 0, stage::Copy, access::TransferWrite);
                std::vector<BufferTextureCopy> copies(textureLayers_);
                for (uint32_t l = 0; l < textureLayers_; ++l) {
                    copies[l].bufferOffset = stagingOffsets_[BufferCount] + uint64_t{l} * textureSize_ * textureSize_ * 4;
                    copies[l].texture.baseLayer = l;
                    copies[l].texture.width = copies[l].texture.height = textureSize_;
                }
                cmd.copyBufferToTexture(staging_, texture_, Layout::TransferDst, copies);
                imageBarrier(cmd, texture_, aspect::Color, Layout::TransferDst, Layout::ShaderReadOnly, stage::Copy, access::TransferWrite, stage::ComputeShader,
                             access::ShaderSampledRead);
                cmd.barrier(MemoryBarrier{stage::Copy, access::TransferWrite, stage::ComputeShader, access::ShaderRead});
                if (method_ == RayMethod::Hardware) cmd.barrier(MemoryBarrier{stage::Copy, access::TransferWrite, stage::AccelerationStructureBuild, access::ShaderRead});
            });
            break;
        case Stage::Meshes:
            ticket_ = device_.submitAsync([&](CommandList& cmd) {
                uint64_t triangles = 0, used = 0;
                for (; nextMesh_ < meshes_.size() && triangles < kTrianglesPerSubmit; ++nextMesh_) {
                    const Mesh& m = meshes_[nextMesh_];
                    if (!m.structure) continue;
                    if (used + m.scratch > scratchSize_) {  // the scratch memory is full: wait for those before
                        structuresBuilt(cmd, stage::AccelerationStructureBuild);
                        used = 0;
                    }
                    cmd.buildBottomLevel(m.structure, {&m.geometry, 1}, scratch_, scratchStart_ + used);
                    used += m.scratch;
                    triangles += m.geometry.indexCount / 3;
                }
                structuresBuilt(cmd, stage::AccelerationStructureBuild);
            });
            break;
        case Stage::Instances:
            ticket_ = device_.submitAsync([&](CommandList& cmd) {
                cmd.buildTopLevel(top_, instanceRecords_, 0, static_cast<uint32_t>(instanceCount_), scratch_, scratchStart_);
                structuresBuilt(cmd, stage::ComputeShader);
            });
            break;
        case Stage::Ready: break;
    }
}

bool RayScene::update() {
    while (stage_ != Stage::Ready) {
        if (started_) {
            if (!device_.finished(ticket_)) return false;
            if (stage_ == Stage::Upload) {
                device_.destroyBuffer(staging_);
                staging_ = {};
                stage_ = method_ == RayMethod::Hardware ? Stage::Meshes : Stage::Ready;
            } else if (stage_ == Stage::Meshes) {
                if (nextMesh_ == meshes_.size()) stage_ = Stage::Instances;
            } else {
                stage_ = Stage::Ready;
                dropBuildInputs();
            }
        }
        started_ = true;
        submitNext();
    }
    return true;
}

void RayScene::finish() {
    while (!update()) device_.wait(ticket_);
}

void RayScene::dropBuildInputs() {
    for (Buffer* b : {&staging_, &indices_, &instanceRecords_, &scratch_}) {
        if (*b) device_.destroyBuffer(*b);
        *b = {};
    }
}

RayScene::~RayScene() {
    if (started_ && stage_ != Stage::Ready) device_.wait(ticket_);
    dropBuildInputs();
    if (top_) device_.destroyAccelerationStructure(top_);
    for (const Mesh& m : meshes_)
        if (m.structure) device_.destroyAccelerationStructure(m.structure);
    if (textureView_) device_.destroyView(textureView_);
    if (texture_) device_.destroyTexture(texture_);
    for (const Buffer b : buffers_)
        if (b) device_.destroyBuffer(b);
}

// ================================================================================ TraceJob

TraceJob::TraceJob(PathTracer& tracer, std::shared_ptr<RayScene> scene, const TraceSettings& settings)
    : tracer_(tracer), scene_(std::move(scene)), settings_(settings), budget_(kFirstBudget) {
    settings_.samples = std::max(settings_.samples, 1u);
    settings_.bounces = std::max(settings_.bounces, 1u);
    settings_.lightCandidates = std::max(settings_.lightCandidates, 1u);
}

bool TraceJob::create(const std::vector<Receiver>& receivers, std::string* error) {
    Device& device = tracer_.device_;
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return false;
    };
    if (receivers.size() > UINT32_MAX || receivers.size() * sizeof(GpuResult) > device.caps().maxStorageBufferRange)
        return fail(std::format("{} receivers are more than the graphics card can work on at once: split them into several jobs", receivers.size()));
    receiverCount_ = static_cast<uint32_t>(receivers.size());
    if (receiverCount_ == 0) {
        done_ = true;
        return true;
    }
    const uint64_t receiverBytes = receivers.size() * sizeof(Receiver), resultBytes = receivers.size() * sizeof(GpuResult);
    std::vector<GpuLight> lights;  // of this job alone
    if (settings_.lights)
        for (const RayLight& l : *settings_.lights) lights.push_back(packLight(l));
    lightBytes_ = lights.size() * sizeof(GpuLight);
    staging_ = device.createBuffer({receiverBytes + lightBytes_, buffer_usage::TransferSrc, Memory::Upload, "Path tracer receivers upload"});
    if (lightBytes_) {
        lights_ = device.createBuffer({lightBytes_, buffer_usage::Storage | buffer_usage::TransferDst, Memory::GpuOnly, "Path tracer lights"});
        if (!lights_) return fail("no memory for the path tracer's lights");
    }
    receivers_ = device.createBuffer({receiverBytes, buffer_usage::Storage | buffer_usage::TransferDst, Memory::GpuOnly, "Path tracer receivers"});
    results_ = device.createBuffer({resultBytes, buffer_usage::Storage | buffer_usage::TransferSrc, Memory::GpuOnly, "Path tracer results"});
    readback_ = device.createBuffer({resultBytes, buffer_usage::TransferDst, Memory::Readback, "Path tracer results readback"});
    settingsBuffer_ = device.createBuffer({sizeof(SceneBlock), buffer_usage::Uniform, Memory::Upload, "Path tracer settings"});
    if (!staging_ || !receivers_ || !results_ || !readback_ || !settingsBuffer_) return fail("no memory for the path tracer's receivers and results");
    auto* staged = static_cast<uint8_t*>(device.mapped(staging_));
    std::memcpy(staged, receivers.data(), receiverBytes);
    if (lightBytes_) std::memcpy(staged + receiverBytes, lights.data(), lightBytes_);
    device.flush(staging_, 0, receiverBytes + lightBytes_);
    SceneBlock block{};
    const RaySky& sky = settings_.sky ? *settings_.sky : scene_->sky_;
    setColor(block.skyUp, sky.up);
    setColor(block.skyHorizon, sky.horizon);
    setColor(block.skyDown, sky.down);
    block.skyDown[3] = settings_.glow ? 1.0f : 0.0f;
    block.lightCount = settings_.lights ? static_cast<uint32_t>(lights.size()) : scene_->lightCount_;
    block.bounces = settings_.bounces;
    block.candidates = settings_.lightCandidates;
    block.seed = settings_.seed;
    block.rayLength = settings_.rayLength;
    block.emitterCount = settings_.glow && settings_.glowCandidates ? scene_->emitterCount_ : 0;
    block.firstEmitter = scene_->firstEmitter_;
    block.emitterCandidates = settings_.glowCandidates;
    std::memcpy(device.mapped(settingsBuffer_), &block, sizeof block);
    device.flush(settingsBuffer_, 0, sizeof block);

    const bool hardware = tracer_.method_ == RayMethod::Hardware;
    std::vector<PoolSize> sizes = {{ResourceType::UniformBuffer, 1}, {ResourceType::StorageBuffer, 8}, {ResourceType::SampledTexture, 1}, {ResourceType::Sampler, 1}};
    if (hardware) sizes.push_back({ResourceType::AccelerationStructure, 1});
    pool_ = device.createSetPool(1, sizes);
    if (pool_) set_ = device.allocateSet(pool_, tracer_.setLayout_);
    if (!set_) return fail("no resource set for the path tracer");
    std::vector<ResourceWrite> writes = {bufferWrite(0, ResourceType::UniformBuffer, settingsBuffer_)};
    for (int i = hardware ? 1 : 0; i < RayScene::BufferCount; ++i) writes.push_back(bufferWrite(1 + i, ResourceType::StorageBuffer, i == RayScene::Lights && lights_ ? lights_ : scene_->buffers_[i]));
    writes.push_back(bufferWrite(7, ResourceType::StorageBuffer, receivers_));
    writes.push_back(bufferWrite(8, ResourceType::StorageBuffer, results_));
    writes.push_back(textureWrite(9, ResourceType::SampledTexture, scene_->textureView_));
    writes.push_back(textureWrite(10, ResourceType::Sampler, {}, Layout::Undefined, tracer_.sampler_));
    if (hardware) writes.push_back(accelerationStructureWrite(11, scene_->top_));
    device.updateSet(set_, writes);
    if (device.caps().timestamps) queries_ = device.createTimestampPool(2);
    return true;
}

// The portion the GPU was given is done: how long it took says how big the next one may be.
void TraceJob::collect() {
    Device& device = tracer_.device_;
    running_ = false;
    if (staging_) device.destroyBuffer(staging_);
    staging_ = {};
    ++stats_.portions;
    stats_.paths += portionPaths_;
    uint64_t ticks[2] = {};
    if (queries_ && device.timestamps(queries_, 0, 2, ticks) && ticks[1] > ticks[0]) {
        const double ms = static_cast<double>(ticks[1] - ticks[0]) * device.caps().timestampPeriodNs * 1e-6;
        stats_.gpuMs += ms;
        stats_.longestMs = std::max(stats_.longestMs, ms);
        const double scale = std::clamp(static_cast<double>(settings_.portionMs) / std::max(ms, 1e-3), 0.125, 4.0);
        // (a small last portion says little about a big one: only ever grown from what was really done)
        const double next = static_cast<double>(portionPaths_) * scale;
        budget_ = static_cast<uint64_t>(std::max(next, scale >= 1.0 ? static_cast<double>(budget_) : 64.0));
        if (settings_.pace) settings_.pace->took(RayPace::Work::Paths, portionPaths_, ms);
    }
}

void TraceJob::submitPortion() {
    Device& device = tracer_.device_;
    if (settings_.pace) {
        budget_ = settings_.pace->portion(RayPace::Work::Paths, settings_.portionMs, queries_ ? kFirstShared : kFirstBudget);
        if (budget_ == 0) return;
    }
    // Pass after pass over all receivers, a few samples each. Few receivers: many samples in one dispatch.
    if (nextReceiver_ == 0) {
        passSamples_ = static_cast<uint32_t>(std::clamp<uint64_t>(budget_ / receiverCount_, 1, kMostSamples));
        passSamples_ = std::min(passSamples_, settings_.samples - samplesDone_);
        wide_ = !settings_.visibility && passSamples_ >= kWideSamples;
    }
    // (a budget that shrank in the middle of a pass: fewer receivers, never fewer than a group)
    const uint64_t most = std::max<uint64_t>(budget_ / passSamples_, kGroup);
    Portion p;
    p.firstReceiver = nextReceiver_;
    p.receivers = static_cast<uint32_t>(std::min<uint64_t>({receiverCount_ - nextReceiver_, most, uint64_t{wide_ ? 1 : kGroup} * kMostGroups}));
    p.firstSample = samplesDone_;
    p.samples = passSamples_;
    nextReceiver_ += p.receivers;
    if (nextReceiver_ == receiverCount_) {
        nextReceiver_ = 0;
        samplesDone_ += passSamples_;
    }
    const bool last = samplesDone_ == settings_.samples;
    portionPaths_ = uint64_t{p.receivers} * p.samples;
    if (settings_.pace) settings_.pace->handedIn(RayPace::Work::Paths, portionPaths_);
    ticket_ = device.submitAsync([&](CommandList& cmd) {
        const uint64_t receiverBytes = uint64_t{receiverCount_} * sizeof(Receiver);
        if (staging_) cmd.copyBuffer(staging_, receivers_, BufferCopy{0, 0, receiverBytes});
        if (staging_ && lightBytes_) cmd.copyBuffer(staging_, lights_, BufferCopy{receiverBytes, 0, lightBytes_});
        cmd.barrier(MemoryBarrier{stage::Copy | stage::ComputeShader, access::TransferWrite | access::ShaderWrite, stage::ComputeShader,
                                  access::ShaderRead | access::ShaderWrite});
        if (queries_) {
            cmd.resetQueries(queries_, 0, 2);
            // (after what others gave the queue before: their time is not this one's)
            cmd.barrier(MemoryBarrier{stage::AllCommands, 0, stage::ComputeShader, 0});
            cmd.writeTimestamp(stage::AllCommands, queries_, 0);
        }
        cmd.bindPipeline(BindPoint::Compute, settings_.visibility ? tracer_.visibilityPipeline_ : wide_ ? tracer_.widePipeline_ : tracer_.pipeline_);
        cmd.bindSets(BindPoint::Compute, tracer_.layout_, 0, {set_});
        cmd.pushConstants(tracer_.layout_, shader_stage::Compute, 0, sizeof p, &p);
        cmd.dispatch(wide_ ? p.receivers : (p.receivers + kGroup - 1) / kGroup, 1, 1);
        if (queries_) cmd.writeTimestamp(stage::ComputeShader, queries_, 1);
        if (last) {
            cmd.barrier(MemoryBarrier{stage::ComputeShader, access::ShaderWrite, stage::Copy, access::TransferRead});
            cmd.copyBuffer(results_, readback_, BufferCopy{0, 0, uint64_t{receiverCount_} * sizeof(GpuResult)});
            cmd.barrier(MemoryBarrier{stage::Copy, access::TransferWrite, stage::Host, access::HostRead});
        }
    });
    running_ = true;
    copied_ = last;
}

bool TraceJob::update() {
    if (done_) return true;
    if (!scene_->update()) return false;
    Device& device = tracer_.device_;
    if (running_) {
        if (!device.finished(ticket_)) return false;
        collect();
        if (copied_) {
            device.invalidate(readback_, 0, UINT64_MAX);
            done_ = true;
            return true;
        }
    }
    submitPortion();
    return false;
}

void TraceJob::finish() {
    settings_.pace.reset();  // (no frame gives it more while it is waited for)
    if (!done_) scene_->finish();
    while (!update()) tracer_.device_.wait(ticket_);
}

float TraceJob::progress() const {
    if (done_) return 1.0f;
    const double total = static_cast<double>(settings_.samples) * receiverCount_;
    return static_cast<float>(static_cast<double>(stats_.paths) / total);
}

std::vector<TraceResult> TraceJob::results() const {
    std::vector<TraceResult> out;
    if (!done_ || receiverCount_ == 0) return out;
    const auto* in = static_cast<const GpuResult*>(tracer_.device_.mapped(readback_));
    if (!in) return out;
    out.resize(receiverCount_);
    for (uint32_t i = 0; i < receiverCount_; ++i) {
        const GpuResult& r = in[i];
        TraceResult& o = out[i];
        const float n = std::max(r.light[3], 1.0f), k = 1.0f / n;
        o.samples = r.light[3];
        o.light = Vec3{r.light[0], r.light[1], r.light[2]} * k;
        o.along[0] = Vec3{r.alongX[0], r.alongX[1], r.alongX[2]} * k;
        o.along[1] = Vec3{r.alongY[0], r.alongY[1], r.alongY[2]} * k;
        o.along[2] = Vec3{r.alongZ[0], r.alongZ[1], r.alongZ[2]} * k;
        o.back = r.alongX[3] * k;
        o.sky = r.alongZ[3] * k;
        const float mean = o.light.x * 0.2126f + o.light.y * 0.7152f + o.light.z * 0.0722f;
        o.noise = std::sqrt(std::max(r.alongY[3] * k - mean * mean, 0.0f) / n);
    }
    return out;
}

TraceJob::~TraceJob() {
    Device& device = tracer_.device_;
    if (running_) device.wait(ticket_);
    if (queries_) device.destroyQueryPool(queries_);
    if (pool_) device.destroySetPool(pool_);
    for (const Buffer b : {staging_, receivers_, results_, readback_, settingsBuffer_, lights_})
        if (b) device.destroyBuffer(b);
}

std::vector<std::array<float, 4>> TraceJob::visibility() const {
    std::vector<std::array<float, 4>> out;
    const auto* in = done_ && receiverCount_ && settings_.visibility ? static_cast<const GpuResult*>(tracer_.device_.mapped(readback_)) : nullptr;
    if (!in) return out;
    out.resize(receiverCount_);
    for (uint32_t i = 0; i < receiverCount_; ++i)  // (light: rays that arrived, alongX: rays)
        for (int c = 0; c < 4; ++c) out[i][static_cast<size_t>(c)] = in[i].alongX[c] > 0.0f ? in[i].light[c] / in[i].alongX[c] : 1.0f;
    return out;
}

}  // namespace me::raytracing
