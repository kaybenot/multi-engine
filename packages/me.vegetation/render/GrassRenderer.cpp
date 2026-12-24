#include "GrassRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/render/ScreenEffects.h"

namespace me::render {
namespace {

// Must match GrassInstance / GrassParams in shaders/grass.slang.
struct InstanceGpu {
    float position[3];
    uint8_t groundYaw[4];
    uint32_t color;
    float scale, order;
};
static_assert(sizeof(InstanceGpu) == 28);
struct ParamsGpu {
    float origin[4], blade[4], place[4], camera[4];
};

constexpr uint32_t kSetsPerPool = 32;
constexpr uint32_t kIndicesPerBlade[] = {15, 9, 3};

// The share of the places drawn at a part of the way to where it ends (grass.slang: grassShare; there with the density).
float grassShare(float part) {
    const float x = std::clamp((1.0f - part) / 0.75f, 0.0f, 1.0f);
    return x * x;
}

uint8_t unorm(float v) { return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

void writeInstance(const PlantInstance& p, uint8_t* out) {
    const Vec3 up = rotate(p.rotation, Vec3{0, 1, 0});
    const float turn = static_cast<float>((static_cast<uint32_t>(p.x) * 73856093u ^ static_cast<uint32_t>(p.z) * 19349663u) & 255) / 255.0f;
    const InstanceGpu one{{p.position.x, p.position.y, p.position.z}, {unorm(up.x * 0.5f + 0.5f), unorm(up.z * 0.5f + 0.5f), unorm(turn), 0}, p.color, p.scale, p.order};
    std::memcpy(out, &one, sizeof(one));
}

}  // namespace

GrassRenderer::GrassRenderer() : plants_("Grass", sizeof(InstanceGpu), writeInstance) {}

bool GrassRenderer::createBuffer(Buffer& out, const char* name, uint64_t bytes, rhi::BufferUsage usage) {
    out = Buffer{};
    out.buffer = device_->createBuffer({bytes, usage, rhi::Memory::Upload, name});
    if (!out.buffer) return false;
    out.mapped = static_cast<uint8_t*>(device_->mapped(out.buffer));
    out.size = bytes;
    return true;
}

bool GrassRenderer::init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error) {
    device_ = &renderer.device();
    plants_.init(*device_);
    post_ = in.post;
    if (!post_ || !in.frameSetLayout || !post_->module("grass.vsGrass") || !post_->module("grass.psGrass")) {
        if (error) *error = "grass shaders (grass.*.spv)";
        return false;
    }
    const rhi::ResourceBinding b{0, rhi::ResourceType::UniformBuffer, 1, rhi::shader_stage::Vertex | rhi::shader_stage::Fragment, {}};
    setLayout_ = device_->createSetLayout(std::span<const rhi::ResourceBinding>(&b, 1));
    const rhi::ResourceSetLayout sets[2] = {in.frameSetLayout, setLayout_};
    if (setLayout_) layout_ = device_->createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    // corners: 0..5 left and right at the foot, in the middle and higher up, 6 the tip
    static constexpr uint16_t kBlade[kDetails][15] = {{0, 1, 3, 0, 3, 2, 2, 3, 5, 2, 5, 4, 4, 5, 6}, {0, 1, 3, 0, 3, 2, 2, 3, 6}, {0, 1, 6}};
    std::vector<uint16_t> indices;
    for (uint32_t detail = 0; detail < kDetails; ++detail) {
        firstIndex_[detail] = static_cast<uint32_t>(indices.size());
        for (uint32_t blade = 0; blade < kMaxBlades; ++blade)
            for (uint32_t i = 0; i < kIndicesPerBlade[detail]; ++i) indices.push_back(static_cast<uint16_t>(blade * 8 + kBlade[detail][i]));
    }
    if (!layout_ || !createBuffer(indices_, "Grass: blades", indices.size() * sizeof(uint16_t), rhi::buffer_usage::Index)) {
        if (error) *error = "grass buffers";
        return false;
    }
    std::memcpy(indices_.mapped, indices.data(), indices.size() * sizeof(uint16_t));
    device_->flush(indices_.buffer, 0, UINT64_MAX);
    return true;
}

void GrassRenderer::shutdown() {
    if (!device_) return;
    plants_.shutdown();
    for (Frame& f : frames_) {
        for (const rhi::ResourceSetPool p : f.pools) device_->destroySetPool(p);
        f = Frame{};
    }
    if (indices_.buffer) device_->destroyBuffer(indices_.buffer);
    indices_ = Buffer{};
    for (const auto& [key, p] : pipelines_)
        if (p) device_->destroyPipeline(p);
    pipelines_.clear();
    if (layout_) device_->destroyPipelineLayout(layout_);
    if (setLayout_) device_->destroySetLayout(setLayout_);
    layout_ = {};
    setLayout_ = {};
    post_ = nullptr;
    device_ = nullptr;
}

// ================================================================================ the frame

rhi::ResourceSet GrassRenderer::allocateSet(Frame& f) {
    for (;;) {
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize size{rhi::ResourceType::UniformBuffer, kSetsPerPool};
            const rhi::ResourceSetPool pool = device_->createSetPool(kSetsPerPool, std::span<const rhi::PoolSize>(&size, 1));
            if (!pool) return {};
            f.pools.push_back(pool);
        }
        if (const rhi::ResourceSet set = device_->allocateSet(f.pools[f.pool], setLayout_)) return set;
        ++f.pool;
        if (f.pool > 4096) return {};
    }
}

bool GrassRenderer::prepare(const ExtensionFrame& in, const std::vector<VegetationTile>& tiles) {
    sets_.clear();
    camera_.clear();
    cascades_.assign(in.cascades ? in.cascades->size() : 0, {});
    drawCalls_ = shadowDrawCalls_ = 0;
    triangles_ = shadowTriangles_ = 0;
    if (!layout_ || !in.graph) return false;
    ME_PROFILE_SCOPE("Render: grass");
    Frame& f = frames_[in.frameIndex];
    const uint64_t frameNumber = device_->frameNumber();
    if (f.frame != frameNumber) {
        f.frame = frameNumber;
        for (const rhi::ResourceSetPool p : f.pools) device_->resetSetPool(p);
        f.pool = 0;
    }
    post_->beginFrame(in.frameIndex);
    plants_.begin(in.frameIndex);
    VegetationStore& store = VegetationStore::instance();
    const VegetationSettings settings = store.settings();
    const Frustum frustum = Frustum::fromViewProj(in.viewProj, true);
    const float zoom = std::max(in.lodScale, 0.1f);

    for (const VegetationTile& tile : tiles) {
        const Vec3 origin = tile.terrain.origin - in.origin;  // render space
        const Vec3 eye = in.camera - origin;
        const float size = tile.terrain.info.size;
        const float scale = tile.vegetation.distance * settings.distance;
        for (uint32_t i = 0; i < tile.set->plants.size(); ++i) {
            const Plant& plant = tile.set->plants[i];
            if (!plant.enabled || plant.kind != PlantKind::Grass) continue;
            float reach = plant.drawDistance > 0.0f ? plant.drawDistance * scale : in.farPlane;
            reach = std::min(reach, in.farPlane);
            if (!(reach > 0.0f) || !(settings.density > 0.0f)) continue;
            if (std::max({-eye.x, eye.x - size, -eye.z, eye.z - size}) > reach) continue;
            const float shadows = plant.shadowDistance < 0.0f ? 0.0f : plant.shadowDistance == 0.0f ? reach : std::min(plant.shadowDistance, reach);
            const uint32_t blades = std::clamp(plant.blades, 1u, kMaxBlades);
            const uint32_t side = VegetationStore::cellsPerSide(size, plant);
            const float cell = size / static_cast<float>(side);
            const float around = 0.5f * plant.spacing + plant.bladeHeight * plant.scaleMax * 1.4f;  // how far blades get from their place
            uint32_t set = UINT32_MAX;
            const auto index = [&](float at) { return static_cast<uint32_t>(std::clamp(std::floor(at / cell), 0.0f, static_cast<float>(side - 1))); };
            for (uint32_t z = index(eye.z - reach); z <= index(eye.z + reach); ++z)
                for (uint32_t x = index(eye.x - reach); x <= index(eye.x + reach); ++x) {
                    const float x0 = static_cast<float>(x) * cell, z0 = static_cast<float>(z) * cell;
                    const float dx = std::max({x0 - eye.x, eye.x - x0 - cell, 0.0f}), dz = std::max({z0 - eye.z, eye.z - z0 - cell, 0.0f});
                    const float flat = std::sqrt(dx * dx + dz * dz);
                    if (flat >= reach) continue;
                    // (asked for also behind the camera: it is there when the camera turns)
                    const std::shared_ptr<const PlantCell> plants = store.cell(tile, i, x, z);
                    if (!plants || plants->plants.empty()) continue;
                    const float dy = std::max({plants->minHeight - eye.y, eye.y - plants->maxHeight, 0.0f});
                    const float distance = std::sqrt(flat * flat + dy * dy);
                    if (distance >= reach) continue;
                    const Vec3 mn = origin + Vec3{x0 - around, plants->minHeight - around, z0 - around};
                    const Vec3 mx = origin + Vec3{x0 + cell + around, plants->maxHeight + around, z0 + cell + around};
                    const bool seen = frustum.intersectsBox(mn, mx, false);
                    uint32_t casts = 0;
                    if (distance < shadows)
                        for (size_t c = 0; c < cascades_.size(); ++c)
                            if ((*in.cascades)[c].render && (*in.cascades)[c].frustum.intersectsBox(mn, mx, true)) casts |= 1u << c;
                    if (!seen && !casts) continue;
                    const PlantBuffers::Cell* gpu = plants_.cell(*plants);
                    if (!gpu) continue;
                    const float most = grassShare(distance / reach) * std::min(settings.density, 1.0f) * 1.15f;
                    const uint32_t count = gpu->count(most);
                    if (count == 0) continue;
                    if (set == UINT32_MAX) {
                        const ParamsGpu p{{origin.x, origin.y, origin.z, reach},
                                          {plant.bladeHeight, plant.bladeWidth, plant.bend, plant.wind},
                                          {static_cast<float>(blades), 0.5f * plant.spacing, std::min(settings.density, 1.0f), 0.0f},
                                          {in.camera.x, in.camera.y, in.camera.z, 0.0f}};
                        rhi::Buffer buffer;
                        uint64_t offset = 0;
                        const rhi::ResourceSet made = allocateSet(f);
                        if (!made || !post_->uploadParams(in.frameIndex, &p, sizeof(p), buffer, offset)) return false;
                        const rhi::ResourceWrite w = rhi::bufferWrite(0, rhi::ResourceType::UniformBuffer, buffer, offset, sizeof(p));
                        device_->updateSet(made, std::span<const rhi::ResourceWrite>(&w, 1));
                        set = static_cast<uint32_t>(sets_.size());
                        sets_.push_back(made);
                    }
                    const float looks = distance / zoom;
                    const uint32_t detail = looks < 10.0f ? 0 : looks < 28.0f ? 1 : 2;
                    const Draw d{set, gpu->buffer, count, detail, blades};
                    if (seen) camera_.push_back(d);
                    for (size_t c = 0; c < cascades_.size(); ++c)
                        if (casts >> c & 1u) {
                            cascades_[c].push_back(d);
                            cascades_[c].back().detail = std::min(detail + 1, kDetails - 1);
                        }
                }
        }
    }

    plants_.record(*in.graph);
    bool any = !camera_.empty();
    for (const auto& c : cascades_) any |= !c.empty();
    return any;
}

// ================================================================================ drawing

rhi::Pipeline GrassRenderer::pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp) {
    const uint64_t key = (uint64_t(kind) << 60) | (uint64_t(depthClamp) << 59) | (uint64_t(samples & 15) << 52) | (uint64_t(static_cast<uint32_t>(color)) << 24) |
                         static_cast<uint32_t>(depth);
    if (const auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
    const char* psName = kind == 0 ? "psGrass" : "psGrassPrepass";
    const rhi::ShaderModule vs = post_->module("grass.vsGrass");
    const rhi::ShaderModule ps = kind == 2 ? rhi::ShaderModule{} : post_->module(std::string("grass.") + psName);
    rhi::Pipeline pipeline = {};
    if (vs && (ps || kind == 2)) {
        rhi::GraphicsPipelineDesc d;
        d.vertex = vs;
        d.vertexEntry = "vsGrass";
        d.fragment = ps;
        d.fragmentEntry = kind == 2 ? nullptr : psName;
        const rhi::VertexBufferLayout binding{0, sizeof(InstanceGpu), rhi::VertexRate::Instance};
        const rhi::VertexAttribute attributes[4] = {{0, 0, rhi::Format::RGB32Float, offsetof(InstanceGpu, position)},
                                                    {1, 0, rhi::Format::RGBA8Unorm, offsetof(InstanceGpu, groundYaw)},
                                                    {2, 0, rhi::Format::RGBA8Unorm, offsetof(InstanceGpu, color)},
                                                    {3, 0, rhi::Format::RG32Float, offsetof(InstanceGpu, scale)}};
        d.vertexBuffers = std::span<const rhi::VertexBufferLayout>(&binding, 1);
        d.vertexAttributes = std::span<const rhi::VertexAttribute>(attributes, 4);
        d.topology = rhi::Topology::TriangleList;
        d.cull = rhi::CullMode::None;  // both sides of a blade
        d.depthClamp = depthClamp;
        d.samples = std::max(1u, samples);
        d.depthTest = true;
        d.depthWrite = true;
        d.depthCompare = kind == 2 ? rhi::CompareOp::LessOrEqual : rhi::CompareOp::GreaterOrEqual;  // (the camera's depth is reversed)
        rhi::BlendState blend;
        blend.writeMask = 0xF;
        const uint32_t colors = color != rhi::Format::Undefined ? 1 : 0;
        d.blend = std::span<const rhi::BlendState>(&blend, colors);
        d.colorFormats = std::span<const rhi::Format>(&color, colors);
        d.depthFormat = depth;
        d.layout = layout_;
        pipeline = device_->createGraphicsPipeline(d);
        if (!pipeline) logError("grass: pipeline {} could not be created", kind);
    }
    pipelines_[key] = pipeline;
    return pipeline;
}

void GrassRenderer::prewarm(const ExtensionPrewarm& p) {
    if (!layout_) return;
    if (p.color != rhi::Format::Undefined) pipeline(0, p.color, p.depth, p.samples, false);
    if (p.prepass) pipeline(1, ScreenEffects::kNormalFormat, p.depth, p.samples, false);
    if (p.shadowFormat != rhi::Format::Undefined) pipeline(2, rhi::Format::Undefined, p.shadowFormat, 1, p.depthClamp);
}

uint64_t GrassRenderer::draw(rhi::CommandList& cmd, const std::vector<Draw>& draws, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (cmd.capturing()) cmd.objectTag(0, 0, {}, "grass");
    cmd.bindIndexBuffer(indices_.buffer, 0, rhi::IndexType::Uint16);
    uint32_t bound = UINT32_MAX;
    uint64_t triangles = 0;
    for (const Draw& d : draws) {
        if (d.plant != bound) {
            bound = d.plant;
            const uint32_t offsets[2] = {frameOffset, materialOffset};
            const rhi::ResourceSet sets[2] = {frameSet, sets_[d.plant]};
            cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(offsets, 2));
        }
        cmd.bindVertexBuffer(0, d.instances);
        const uint32_t indices = kIndicesPerBlade[d.detail] * d.blades;
        cmd.drawIndexed(indices, d.count, firstIndex_[d.detail], 0, 0);
        triangles += uint64_t{indices / 3} * d.count;
    }
    return triangles;
}

void GrassRenderer::drawCamera(RGContext& c, const ExtensionDraw& d, int kind) {
    if (camera_.empty() || !d.frameSet) return;
    const rhi::Pipeline p = pipeline(kind, c.colorFormats[0], c.depthFormat, c.samples, false);
    if (!p) return;
    c.cmd.bindPipeline(rhi::BindPoint::Graphics, p);
    const uint64_t triangles = draw(c.cmd, camera_, d.frameSet, d.frameOffset, d.materialOffset);
    if (kind != 0) return;
    drawCalls_ += static_cast<uint32_t>(camera_.size());
    triangles_ += triangles;
}

void GrassRenderer::drawShadows(const ExtensionShadowDraw& d) {
    if (d.cascade < 0 || static_cast<size_t>(d.cascade) >= cascades_.size() || cascades_[static_cast<size_t>(d.cascade)].empty() || !d.casterSet) return;
    const rhi::Pipeline p = pipeline(2, rhi::Format::Undefined, d.depthFormat, 1, d.depthClamp);
    if (!p) return;
    const std::vector<Draw>& draws = cascades_[static_cast<size_t>(d.cascade)];
    d.cmd->bindPipeline(rhi::BindPoint::Graphics, p);
    shadowTriangles_ += draw(*d.cmd, draws, d.casterSet, d.frameOffset, d.materialOffset);
    shadowDrawCalls_ += static_cast<uint32_t>(draws.size());
}

void GrassRenderer::addStats(RenderStats& stats) const {
    stats.drawCalls += drawCalls_;
    stats.triangles += triangles_;
    stats.shadowDrawCalls += shadowDrawCalls_;
    stats.shadowTriangles += shadowTriangles_;
}

}  // namespace me::render
