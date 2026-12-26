#include "WaterRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/core/Log.h"
#include "me/core/Profiler.h"

namespace me::render {
namespace {

constexpr rhi::Format kHdr = rhi::Format::RGBA16Float;
constexpr uint32_t kN = WaterSimulation::kSize;
constexpr uint32_t kBands = WaterSimulation::kBands;
constexpr uint32_t kSetsPerPool = 16;
constexpr size_t kModes = size_t{kBands} * kN * kN;

// Must match WaterParams in shaders/water.slang.
struct WaterParams {
    float transform[4], extent[4], waves[4], bands[4], color[4], looks[4], misc[4], camera[4], size[4];
};
static_assert(sizeof(WaterParams) == 9 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

float srgbChannel(uint32_t rgba, int i) {
    const float c = static_cast<float>((rgba >> (i * 8)) & 255) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

}  // namespace

bool Water::createBuffer(Buffer& out, const char* name, size_t bytes, rhi::BufferUsage usage, bool hostVisible) {
    out.buffer = ctx_->createBuffer({bytes, usage, hostVisible ? rhi::Memory::Upload : rhi::Memory::GpuOnly, name});
    if (!out.buffer) return false;
    out.mapped = ctx_->mapped(out.buffer);
    return true;
}

void Water::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    ctx_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool Water::createArray(ImageArray& out, const char* name, uint32_t layers) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.format = kHdr;
    ici.width = kN;
    ici.height = kN;
    ici.mips = 1;
    ici.layers = layers;
    ici.usage = rhi::texture_usage::Storage | rhi::texture_usage::Sampled;
    out.image = ctx_->createTexture(ici);
    if (!out.image) return false;
    const rhi::Texture vciTexture = out.image;
    rhi::ViewDesc vci;
    vci.type = rhi::ViewType::Tex2DArray;
    vci.format = kHdr;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = 1;
    vci.baseLayer = 0;
    vci.layerCount = layers;
    return static_cast<bool>(out.view = ctx_->createView(vciTexture, vci));
}

void Water::destroyArray(ImageArray& a) {
    if (!a.image) return;
    const ImageArray old = a;
    a = ImageArray{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

bool Water::createGrid(Grid& grid, uint32_t resolution) {
    const uint32_t side = resolution + 1;
    std::vector<float> vertices;
    vertices.reserve(size_t{side} * side * 2);
    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t x = 0; x < side; ++x) {
            vertices.push_back(static_cast<float>(x) / resolution * 2.0f - 1.0f);
            vertices.push_back(static_cast<float>(z) / resolution * 2.0f - 1.0f);
        }
    std::vector<uint32_t> indices;
    indices.reserve(size_t{resolution} * resolution * 6);
    for (uint32_t z = 0; z < resolution; ++z)
        for (uint32_t x = 0; x < resolution; ++x) {
            const uint32_t i = z * side + x;
            indices.insert(indices.end(), {i, i + side, i + 1, i + 1, i + side, i + side + 1});
        }
    if (!createBuffer(grid.vertices, "Water: grid vertices", vertices.size() * sizeof(float), rhi::buffer_usage::Vertex, true) ||
        !createBuffer(grid.indices, "Water: grid indices", indices.size() * sizeof(uint32_t), rhi::buffer_usage::Index, true))
        return false;
    std::memcpy(grid.vertices.mapped, vertices.data(), vertices.size() * sizeof(float));
    std::memcpy(grid.indices.mapped, indices.data(), indices.size() * sizeof(uint32_t));
    ctx_->flush(grid.vertices.buffer, 0, UINT64_MAX);
    ctx_->flush(grid.indices.buffer, 0, UINT64_MAX);
    grid.indexCount = static_cast<uint32_t>(indices.size());
    grid.resolution = resolution;
    return true;
}

bool Water::init(rhi::Device& context, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    ctx_ = &context;
    post_ = post;
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    rhi::Device& device = *ctx_;
    rhi::SamplerDesc si;
    si.magFilter = si.minFilter = rhi::Filter::Linear;
    si.mipmapMode = rhi::MipmapMode::Nearest;
    si.addressU = si.addressV = si.addressW = rhi::AddressMode::Repeat;
    rhi::SamplerDesc ci = si;
    ci.addressU = ci.addressV = ci.addressW = rhi::AddressMode::ClampToEdge;
    if (!(repeat_ = device.createSampler(si)) || !(clamp_ = device.createSampler(ci))) {
        if (error) *error = "water samplers";
        return false;
    }
    const rhi::ShaderStages stages = rhi::shader_stage::Compute | rhi::shader_stage::Fragment | rhi::shader_stage::Vertex;
    rhi::ResourceBinding b[9]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    b[1] = {1, rhi::ResourceType::StorageTexture, 1, stages, {}};
    b[2] = {2, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    b[3] = {3, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    b[4] = {4, rhi::ResourceType::CombinedTextureSampler, 1, stages, repeat_};
    b[5] = {5, rhi::ResourceType::CombinedTextureSampler, 1, stages, repeat_};
    b[6] = {6, rhi::ResourceType::CombinedTextureSampler, 1, stages, clamp_};
    b[7] = {7, rhi::ResourceType::CombinedTextureSampler, 1, stages, clamp_};
    b[8] = {8, rhi::ResourceType::StorageBuffer, 1, stages, {}};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 9));
    if (!setLayout_) {
        if (error) *error = "water descriptor set layout";
        return false;
    }
    rhi::ResourceSetLayout sets[2] = {frameSetLayout, setLayout_};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    if (!layout_) {
        if (error) *error = "water pipeline layout";
        return false;
    }
    auto compute = [&](const char* entry, const char* name) {
        rhi::ShaderModule module = post_->module(entry);
        if (!module) return rhi::Pipeline{{}};
        const rhi::ComputePipelineDesc cpi{module, name, layout_};
        rhi::Pipeline p = {};
        if (!(p = device.createComputePipeline(cpi))) return rhi::Pipeline{{}};
        return p;
    };
    rows_ = compute("waterfft.csWaterRows", "csWaterRows");
    columns_ = compute("waterfft.csWaterColumns", "csWaterColumns");
    derivatives_ = compute("waterfft.csWaterNormals", "csWaterNormals");
    if (!rows_ || !columns_ || !derivatives_) {
        if (error) *error = "water shaders (waterfft.*.spv)";
        return false;
    }
    if (!createGrid(oceanGrid_[0], 128) || !createGrid(oceanGrid_[1], 256) || !createGrid(localGrid_, 128)) {
        if (error) *error = "water grids";
        return false;
    }
    ready_ = true;
    return true;
}

void Water::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (auto& s : spectra_) {
        destroyBuffer(s->amplitudes);
        destroyBuffer(s->rows);
        destroyArray(s->displacement);
        destroyArray(s->derivatives);
    }
    spectra_.clear();
    for (FramePools& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        for (Buffer& b : f.phases) destroyBuffer(b);
        f = FramePools{};
    }
    for (Grid* g : {&oceanGrid_[0], &oceanGrid_[1], &localGrid_}) {
        destroyBuffer(g->vertices);
        destroyBuffer(g->indices);
        *g = Grid{};
    }
    for (auto& [k, p] : graphics_)
        if (p) device.destroyPipeline(p);
    graphics_.clear();
    leanSurface_.destroy(device);
    for (rhi::Pipeline* p : {&rows_, &columns_, &derivatives_}) {
        if (*p) device.destroyPipeline(*p);
        *p = {};
    }
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    if (repeat_) device.destroySampler(repeat_);
    if (clamp_) device.destroySampler(clamp_);
    layout_ = {};
    setLayout_ = {};
    repeat_ = clamp_ = {};
    ready_ = false;
    post_ = nullptr;
    ctx_ = nullptr;
}

void Water::beginFrame(uint32_t frameIndex) {
    FramePools& f = frames_[frameIndex];
    const uint64_t frame = ctx_->frameNumber();
    if (f.frame == frame) return;
    f.frame = frame;
    for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
    f.pool = 0;
    f.phase = 0;
}

rhi::ResourceSet Water::writeSet(uint32_t frameIndex, rhi::Buffer uniform, uint64_t offset, rhi::TextureView storage, rhi::Buffer amplitudes, rhi::Buffer rows,
                                rhi::TextureView displacement, rhi::TextureView derivatives, rhi::TextureView color, rhi::TextureView depth, rhi::Buffer phases) {
    FramePools& f = frames_[frameIndex];
    rhi::ResourceSet set = {};
    for (;;) {
        bool fresh = false;
        if (f.pool == f.pools.size()) {
            const rhi::PoolSize sizes[4] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool},
                                            {rhi::ResourceType::StorageTexture, kSetsPerPool},
                                            {rhi::ResourceType::StorageBuffer, kSetsPerPool * 3},
                                            {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 4}};
            const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
            if (!pool) return {};
            f.pools.push_back(pool);
            fresh = true;
        }
        if ((set = ctx_->allocateSet(f.pools[f.pool], setLayout_))) break;
        if (fresh) return {};
        ++f.pool;
    }
    const rhi::Buffer dummyBuffer = post_->dummyBuffer_.buffer;
    const rhi::TextureView dummyImage = post_->dummySampled_.view;
    using rhi::ResourceType;
    const rhi::ResourceWrite w[9] = {
        rhi::bufferWrite(0, ResourceType::UniformBuffer, uniform, offset, sizeof(WaterParams)),
        rhi::textureWrite(1, ResourceType::StorageTexture, storage ? storage : post_->dummyStorage_.view, rhi::Layout::General),
        rhi::bufferWrite(2, ResourceType::StorageBuffer, amplitudes ? amplitudes : dummyBuffer),
        rhi::bufferWrite(3, ResourceType::StorageBuffer, rows ? rows : dummyBuffer),
        rhi::textureWrite(4, ResourceType::CombinedTextureSampler, displacement ? displacement : dummyImage),
        rhi::textureWrite(5, ResourceType::CombinedTextureSampler, derivatives ? derivatives : dummyImage),
        rhi::textureWrite(6, ResourceType::CombinedTextureSampler, color ? color : dummyImage),
        rhi::textureWrite(7, ResourceType::CombinedTextureSampler, depth ? depth : dummyImage),
        rhi::bufferWrite(8, ResourceType::StorageBuffer, phases ? phases : dummyBuffer),
    };
    ctx_->updateSet(set, w);
    return set;
}

Water::Spectrum* Water::spectrumFor(const WaterSpectrum& key) {
    for (auto& s : spectra_)
        if (s->key == key) return s.get();
    // 4 are kept: the least recently used goes, but none of this frame (its draws point to them), however many it has
    while (spectra_.size() >= 4) {
        auto oldest = std::min_element(spectra_.begin(), spectra_.end(), [](const auto& a, const auto& b) { return a->lastUsed < b->lastUsed; });
        Spectrum& s = **oldest;
        if (s.lastUsed == ctx_->frameNumber()) break;
        destroyBuffer(s.amplitudes);
        destroyBuffer(s.rows);
        destroyArray(s.displacement);
        destroyArray(s.derivatives);
        spectra_.erase(oldest);
    }
    auto s = std::make_unique<Spectrum>();
    s->key = key;
    s->simulation = WaterSimulation::get(key);
    if (!createBuffer(s->amplitudes, "Water: amplitudes", kModes * 16, rhi::buffer_usage::Storage, true) ||
        !createBuffer(s->rows, "Water: rows", kModes * 3 * 8, rhi::buffer_usage::Storage, false) || !createArray(s->displacement, "Water: displacement", kBands) ||
        !createArray(s->derivatives, "Water: derivatives", kBands)) {
        logError("water: cannot create the wave maps");
        destroyBuffer(s->amplitudes);
        destroyBuffer(s->rows);
        destroyArray(s->displacement);
        destroyArray(s->derivatives);
        return nullptr;
    }
    // h0(k) and h0(-k): the CPU simulation's own amplitudes
    auto* out = static_cast<float*>(s->amplitudes.mapped);
    for (uint32_t b = 0; b < kBands; ++b) {
        const auto& h0 = s->simulation->amplitudes(b);
        for (uint32_t m = 0; m < kN; ++m)
            for (uint32_t n = 0; n < kN; ++n) {
                const std::complex<float> a = h0[size_t{m} * kN + n], minus = h0[size_t{(kN - m) % kN} * kN + (kN - n) % kN];
                float* v = out + ((size_t{b} * kN + m) * kN + n) * 4;
                v[0] = a.real();
                v[1] = a.imag();
                v[2] = minus.real();
                v[3] = minus.imag();
            }
    }
    ctx_->flush(s->amplitudes.buffer, 0, UINT64_MAX);
    spectra_.push_back(std::move(s));
    return spectra_.back().get();
}

// ================================================================================== the frame

bool Water::record(const Inputs& in) {
    draws_.clear();
    underwater_ = -1;
    if (!ready_ || !in.graph || !in.waters || in.waters->empty()) return false;
    ME_PROFILE_SCOPE("Render: water");
    RenderGraph& g = *in.graph;
    RGGroup group(g, "Water");
    post_->beginFrame(in.frameIndex);
    beginFrame(in.frameIndex);
    frameIndex_ = in.frameIndex;
    frameSet_ = in.frameSet;
    frameOffset_ = in.frameOffset;
    reads_ = in.reads;
    const QualityLevel quality = in.quality ? *in.quality : QualityLevel{};
    const uint32_t bandCount = quality.waterQuality == 0 ? 2u : kBands;
    gridLevel_ = quality.waterQuality >= 2 ? 1u : 0u;
    const uint64_t frame = ctx_->frameNumber();
    FramePools& fp = frames_[in.frameIndex];
    float bestUnderwater = 1e30f;
    for (auto& sp : spectra_) sp->frameDisplacement = sp->frameDerivatives = RGTexture{};  // handles of another graph

    for (const SceneWater& w : *in.waters) {
        const WaterSurface& s = w.surface;
        const bool ocean = s.type == static_cast<uint32_t>(WaterType::Ocean);
        // the camera in the water's own directions, from its middle (the ocean: its place in the world, as the shader and the server have it)
        const Vec3 toCamera = in.cameraPosition - w.position;
        const Vec3 right{std::cos(w.yaw), 0.0f, -std::sin(w.yaw)}, back{std::sin(w.yaw), 0.0f, std::cos(w.yaw)};
        const float lx = ocean ? in.cameraPosition.x + in.origin.x : toCamera.x * right.x + toCamera.z * right.z;
        const float lz = ocean ? in.cameraPosition.z + in.origin.z : toCamera.x * back.x + toCamera.z * back.z;
        if (!ocean) {  // a lake or river past the far plane: no waves to compute
            const float dx = std::max(std::abs(lx) - std::abs(s.size.x) * 0.5f, 0.0f), dz = std::max(std::abs(lz) - std::abs(s.size.z) * 0.5f, 0.0f);
            if (dx * dx + dz * dz > in.farPlane * in.farPlane) continue;
        }
        const WaterSpectrum key = WaterSpectrum::of(s);
        Spectrum* spectrum = spectrumFor(key);
        if (!spectrum) continue;
        spectrum->lastUsed = frame;
        // ---- the waves of this spectrum at this time (once per view and spectrum)
        if (!spectrum->frameDisplacement) {
            if (fp.phase == fp.phases.size()) {
                fp.phases.emplace_back();
                if (!createBuffer(fp.phases.back(), "Water: phases", kModes * 8, rhi::buffer_usage::Storage, true)) {
                    fp.phases.pop_back();
                    continue;
                }
            }
            Buffer& phases = fp.phases[fp.phase++];
            auto* e = static_cast<float*>(phases.mapped);
            for (uint32_t b = 0; b < kBands; ++b) {
                const std::vector<double>& omega = spectrum->simulation->frequencies(b);
                float* v = e + size_t{b} * kN * kN * 2;
                for (size_t i = 0; i < size_t{kN} * kN; ++i) {
                    const double phase = omega[i] * in.time;  // double: the time grows large
                    v[2 * i] = static_cast<float>(std::cos(phase));
                    v[2 * i + 1] = static_cast<float>(std::sin(phase));
                }
            }
            ctx_->flush(phases.buffer, 0, UINT64_MAX);
            const float fftParams[4] = {static_cast<float>(kBands), spectrum->simulation->patchSize(0), spectrum->simulation->patchSize(1),
                                        spectrum->simulation->patchSize(2)};
            rhi::Buffer fb;
            uint64_t fo;
            if (!post_->uploadParams(in.frameIndex, fftParams, sizeof(fftParams), fb, fo)) continue;
            auto import = [&](const char* name, const ImageArray& a) {
                RGImportedTexture t;
                t.image = a.image;
                t.view = a.view;
                t.layout = rhi::Layout::Undefined;  // rewritten
                t.finalLayout = rhi::Layout::ShaderReadOnly;
                t.finalStages = rhi::stage::VertexShader | rhi::stage::FragmentShader | rhi::stage::ComputeShader;
                return g.importTexture(name, {kN, kN, kHdr, kBands}, t);
            };
            const RGTexture displacement = import("Water Displacement", spectrum->displacement);
            const RGTexture derivatives = import("Water Derivatives", spectrum->derivatives);
            RGImportedBuffer rb;
            rb.buffer = spectrum->rows.buffer;
            rb.size = kModes * 3 * 8;
            const RGBuffer rowsBuffer = g.importBuffer("Water Rows", rb);
            const rhi::Buffer amplitudes = spectrum->amplitudes.buffer, phaseBuffer = phases.buffer;
            const rhi::PipelineLayout layout = layout_;
            const rhi::Pipeline rowsPipe = rows_, columnsPipe = columns_, derivativesPipe = derivatives_;
            const uint32_t frameIndex = in.frameIndex;
            Water* self = this;
            auto bindCompute = [layout](rhi::CommandList& cmd, rhi::ResourceSet set) {
                cmd.bindSets(rhi::BindPoint::Compute, layout, 1, std::span<const rhi::ResourceSet>(&set, 1));
            };
            g.addPass("Water Spectrum", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.write(rowsBuffer, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    rhi::ResourceSet set = self->writeSet(frameIndex, fb, fo, {}, amplitudes, c.buffer(rowsBuffer), {},
                                                         {}, {}, {}, phaseBuffer);
                    if (!set) return;
                    c.cmd.bindPipeline( rhi::BindPoint::Compute, rowsPipe);
                    bindCompute(c.cmd, set);
                    c.cmd.dispatch(kN / 8, kN / 8, kBands);
                };
            });
            g.addPass("Water Waves", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(rowsBuffer, RGUsage::StorageRead);
                b.write(displacement, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    rhi::ResourceSet set = self->writeSet(frameIndex, fb, fo, c.view(displacement), amplitudes, c.buffer(rowsBuffer), {},
                                                         {}, {}, {}, phaseBuffer);
                    if (!set) return;
                    c.cmd.bindPipeline( rhi::BindPoint::Compute, columnsPipe);
                    bindCompute(c.cmd, set);
                    c.cmd.dispatch(kN / 8, kN / 8, kBands);
                };
            });
            g.addPass("Water Slopes", RGPassType::Compute, [&](RGBuilder& b) -> RGExecute {
                b.read(displacement);
                b.write(derivatives, RGUsage::StorageWrite);
                return [=](RGContext& c) {
                    rhi::ResourceSet set = self->writeSet(frameIndex, fb, fo, c.view(derivatives), amplitudes, c.buffer(rowsBuffer), c.view(displacement),
                                                         {}, {}, {}, phaseBuffer);
                    if (!set) return;
                    c.cmd.bindPipeline( rhi::BindPoint::Compute, derivativesPipe);
                    bindCompute(c.cmd, set);
                    c.cmd.dispatch(kN / 8, kN / 8, kBands);
                };
            });
            spectrum->frameDisplacement = displacement;
            spectrum->frameDerivatives = derivatives;
            spectrum->valid = true;
        }

        // ---- the surface's parameters
        WaterParams p{};
        set4(p.transform, w.position.x, w.position.y, w.position.z, w.yaw);
        set4(p.extent, std::abs(s.size.x) * 0.5f, std::abs(s.size.y), std::abs(s.size.z) * 0.5f, ocean ? 0.0f : 1.0f);
        set4(p.waves, std::max(s.amplitude, 0.0f), std::max(s.choppiness, 0.0f), static_cast<float>(std::fmod(s.currentSpeed * in.time, 1.0e5)), 3.0f);
        set4(p.bands, spectrum->simulation->patchSize(0), spectrum->simulation->patchSize(1), spectrum->simulation->patchSize(2),
             static_cast<float>(bandCount));
        set4(p.color, srgbChannel(s.scatteringColor, 0), srgbChannel(s.scatteringColor, 1), srgbChannel(s.scatteringColor, 2),
             std::max(s.absorptionDistance, 0.05f));
        set4(p.looks, std::clamp(s.smoothness, 0.0f, 1.0f), std::clamp(s.refraction, 0.0f, 1.0f), std::clamp(s.foam, 0.0f, 1.0f),
             std::max(s.shoreFoam, 0.0f));
        // under this water? (the CPU simulation: the same waves)
        bool under = false;
        {
            const bool inside = ocean || (std::abs(lx) < std::abs(s.size.x) * 0.5f && std::abs(lz) < std::abs(s.size.z) * 0.5f &&
                                          in.cameraPosition.y > w.position.y - std::abs(s.size.y));
            const float amplitude = std::max(s.amplitude, 0.0f) * waterEdgeFade(s, lx, lz);
            // above the highest crest these waves can have: certainly not under them (no query)
            const float highest = std::min(spectrum->simulation->heightBound() * amplitude, 50.0f);
            if (inside && in.cameraPosition.y < w.position.y + highest) {
                const float flow = ocean ? 0.0f : static_cast<float>(s.currentSpeed * in.time);
                const float h = w.position.y + spectrum->simulation->height(lx, lz + flow, in.time, std::max(s.choppiness, 0.0f), amplitude);
                // lakes and rivers win over the ocean (smaller first)
                const float size = ocean ? 1e20f : std::abs(s.size.x * s.size.z);
                if (in.cameraPosition.y < h && size < bestUnderwater) {
                    under = true;
                    bestUnderwater = size;
                }
            }
        }
        set4(p.misc, quality.waterQuality >= 2 ? std::clamp(s.caustics, 0.0f, 1.0f) : 0.0f, std::min(in.farPlane * 0.9f, 6000.0f), 0.0f,
             in.reflections ? 1.0f : 0.0f);
        set4(p.camera, in.cameraPosition.x, 0.0f, in.cameraPosition.z);
        set4(p.size, static_cast<float>(in.width), static_cast<float>(in.height), 1.0f / std::max(in.width, 1u), 1.0f / std::max(in.height, 1u));
        Draw draw;
        draw.spectrum = spectrum;
        draw.ocean = ocean;
        if (under) p.misc[2] = 1.0f;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), draw.uniform, draw.offset)) continue;
        if (under) underwater_ = static_cast<int>(draws_.size());  // the smallest water the camera is in
        draws_.push_back(draw);
    }
    return !draws_.empty();
}

// ================================================================================== drawing

rhi::Pipeline Water::surfacePipeline(rhi::Format color, rhi::Format depth, uint32_t without, rhi::PipelineMode mode) {
    const uint64_t key = (uint64_t{1} << 48) | (uint64_t{static_cast<uint32_t>(color)} << 16) | static_cast<uint32_t>(depth);
    if (auto it = graphics_.find(key); without == 0 && it != graphics_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("water.vsWater"), ps = post_->module("water.psWater", without);
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsWater";
        pci.fragment = ps;
        pci.fragmentEntry = "psWater";
        rhi::VertexBufferLayout binding{0, 8, rhi::VertexRate::Vertex};
        rhi::VertexAttribute attribute{0, 0, rhi::Format::RG32Float, 0};
        pci.vertexBuffers = std::span<const rhi::VertexBufferLayout>(&binding, 1);
        pci.vertexAttributes = std::span<const rhi::VertexAttribute>(&attribute, 1);
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;  // seen from below too
        pci.samples = 1;
        pci.depthTest = true;
        pci.depthWrite = true;
        pci.depthCompare = rhi::CompareOp::GreaterOrEqual;  // (reversed depth)
        rhi::BlendState blend;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&color, 1);
        pci.depthFormat = depth;
        pci.layout = layout_;
        pci.mode = mode;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
    }
    if (without == 0) graphics_[key] = pipeline;  // (a lean one: LeanForms keeps it)
    return pipeline;
}

rhi::Pipeline Water::underwaterPipeline(rhi::Format color) {
    const uint64_t key = (uint64_t{2} << 48) | static_cast<uint32_t>(color);
    if (auto it = graphics_.find(key); it != graphics_.end()) return it->second;
    rhi::ShaderModule vs = post_->module("water.vsUnderwater"), ps = post_->module("water.psUnderwater");
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsUnderwater";
        pci.fragment = ps;
        pci.fragmentEntry = "psUnderwater";
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;
        pci.samples = 1;
        rhi::BlendState blend;
        blend.enable = true;
        blend.srcColor = rhi::BlendFactor::One;
        blend.dstColor = rhi::BlendFactor::SrcAlpha;
        blend.colorOp = rhi::BlendOp::Add;
        blend.srcAlpha = rhi::BlendFactor::Zero;
        blend.dstAlpha = rhi::BlendFactor::One;
        blend.alphaOp = rhi::BlendOp::Add;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, 1);
        pci.colorFormats = std::span<const rhi::Format>(&color, 1);
        pci.layout = layout_;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
    }
    graphics_[key] = pipeline;
    return pipeline;
}

void Water::recordSurfaces(RenderGraph& g, RGTexture color, RGTexture depth) {
    if (draws_.empty() || !color || !depth || !frameSet_ || !frameOffset_) return;
    const rhi::Format format = g.desc(color).format, depthFormat = g.desc(depth).format;
    const rhi::Pipeline pipeline = post_->lean(leanSurface_, surfacePipeline(format, depthFormat), "water.psWater", [&](uint32_t without, rhi::PipelineMode mode) {
        return surfacePipeline(format, depthFormat, without, mode);
    });
    if (!pipeline) return;
    RGGroup group(g, "Water");
    // what is behind the water: a copy of the camera color and depth
    const RGTextureDesc colorDesc = g.desc(color), depthDesc = g.desc(depth);
    const RGTexture colorCopy = g.createTexture("Water Background", colorDesc);
    const RGTexture depthCopy = g.createTexture("Water Background Depth", depthDesc);
    g.addPass("Water Background", RGPassType::Transfer, [&](RGBuilder& b) -> RGExecute {
        b.read(color, RGUsage::TransferSrc);
        b.read(depth, RGUsage::TransferSrc);
        b.write(colorCopy, RGUsage::TransferDst);
        b.write(depthCopy, RGUsage::TransferDst);
        return [=](RGContext& c) {
            rhi::TextureCopy copy;
            copy.src.width = copy.dst.width = colorDesc.width;
            copy.src.height = copy.dst.height = colorDesc.height;
            c.cmd.copyTexture(c.image(color), rhi::Layout::TransferSrc, c.image(colorCopy), rhi::Layout::TransferDst,
                              std::span<const rhi::TextureCopy>(&copy, 1));
            copy.src.width = copy.dst.width = depthDesc.width;
            copy.src.height = copy.dst.height = depthDesc.height;
            copy.src.aspect = copy.dst.aspect = rhi::aspect::Depth;
            c.cmd.copyTexture(c.image(depth), rhi::Layout::TransferSrc, c.image(depthCopy), rhi::Layout::TransferDst,
                              std::span<const rhi::TextureCopy>(&copy, 1));
        };
    });
    const std::vector<Draw> draws = draws_;
    const uint32_t frameIndex = frameIndex_;
    const rhi::ResourceSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const rhi::PipelineLayout layout = layout_;
    const Grid& oceanGrid = oceanGrid_[gridLevel_];
    const Grid& localGrid = localGrid_;
    const auto reads = reads_;
    Water* self = this;
    g.addPass("Water", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(colorCopy);
        b.read(depthCopy);
        for (const Draw& d : draws) {
            b.read(d.spectrum->frameDisplacement);
            b.read(d.spectrum->frameDerivatives);
        }
        b.setColor(0, color, RGLoad::Load);
        b.setDepth(depth, RGLoad::Load, kFarDepth, true);
        std::vector<std::pair<RGTexture, RGTexture>> maps;
        for (const Draw& d : draws) maps.emplace_back(d.spectrum->frameDisplacement, d.spectrum->frameDerivatives);
        return [=](RGContext& c) {
            if (!*frameSet) return;
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            for (size_t i = 0; i < draws.size(); ++i) {
                const Draw& d = draws[i];
                rhi::ResourceSet set = self->writeSet(frameIndex, d.uniform, d.offset, {}, {}, {},
                                                     c.view(maps[i].first), c.view(maps[i].second), c.view(colorCopy), c.view(depthCopy), {});
                if (!set) continue;
                const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
                rhi::ResourceSet sets[2] = {*frameSet, set};
                c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
                const Grid& grid = d.ocean ? oceanGrid : localGrid;
                const uint64_t zero = 0;
                c.cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(&grid.vertices.buffer, 1), std::span<const uint64_t>(&zero, 1));
                c.cmd.bindIndexBuffer(grid.indices.buffer, 0, rhi::IndexType::Uint32);
                if (c.cmd.capturing()) c.cmd.objectTag(0, 0, {}, d.ocean ? "ocean" : "water");
                c.cmd.drawIndexed(grid.indexCount, 1, 0, 0, 0);
            }
        };
    });
}

void Water::recordUnderwater(RenderGraph& g, RGTexture color, RGTexture depth) {
    if (underwater_ < 0 || underwater_ >= static_cast<int>(draws_.size()) || !color || !depth || !frameSet_ || !frameOffset_) return;
    const rhi::Pipeline pipeline = underwaterPipeline(g.desc(color).format);
    if (!pipeline) return;
    const Draw d = draws_[static_cast<size_t>(underwater_)];
    const uint32_t frameIndex = frameIndex_;
    const rhi::ResourceSet* frameSet = frameSet_;
    const size_t* frameOffset = frameOffset_;
    const rhi::PipelineLayout layout = layout_;
    const auto reads = reads_;
    Water* self = this;
    g.addPass("Underwater", RGPassType::Raster, [&](RGBuilder& b) -> RGExecute {
        if (reads) reads(b);
        b.read(depth);
        b.setColor(0, color, RGLoad::Load);
        return [=](RGContext& c) {
            if (!*frameSet) return;
            rhi::ResourceSet set = self->writeSet(frameIndex, d.uniform, d.offset, {}, {}, {}, {},
                                                 {}, {}, c.view(depth), {});
            if (!set) return;
            const uint32_t dynamicOffsets[2] = {static_cast<uint32_t>(*frameOffset), 0};
            rhi::ResourceSet sets[2] = {*frameSet, set};
            c.cmd.bindPipeline( rhi::BindPoint::Graphics, pipeline);
            c.cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(dynamicOffsets, 2));
            c.cmd.draw(3, 1, 0, 0);
        };
    });
}

}  // namespace me::render
