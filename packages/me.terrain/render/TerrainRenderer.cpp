#include "TerrainRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "me/render/ScreenEffects.h"
#include "me/assets/AssetAliases.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/core/Profiler.h"
#include "me/terrain/TerrainStore.h"

namespace me::render {
namespace {

constexpr uint32_t kSetsPerPool = 32;
constexpr uint32_t kMaxLevels = 16;
constexpr uint64_t kRingUploadBytes = 4u << 20;  // bigger uploads go at once (immediate)
constexpr rhi::Format kHeightFormat = rhi::Format::R32Float;
constexpr rhi::Format kRgba = rhi::Format::RGBA8Unorm;
constexpr rhi::Format kRgbaSrgb = rhi::Format::RGBA8Srgb;

// Must match TerrainParams / TerrainLayerGpu in shaders/terrain.slang.
struct ParamsGpu {
    float origin[4], grid[4], camera[4], material0[4], material1[4];
    float morph[kMaxLevels][4];
};
struct LayerGpu {
    float color[4], surface[4], flags[4], rule0[4], rule1[4], rule2[4], rule3[4];
};
struct LayersGpu {
    LayerGpu layer[TerrainMaterial::kMaxLayers];
};
static_assert(sizeof(ParamsGpu) == (5 + kMaxLevels) * 16);
static_assert(sizeof(LayersGpu) == TerrainMaterial::kMaxLayers * 7 * 16);

void set4(float out[4], float x, float y = 0, float z = 0, float w = 0) {
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

float srgbChannel(uint32_t rgba, int i) { return srgbToLinear(static_cast<float>((rgba >> (i * 8)) & 255) / 255.0f); }

bool boxInFrustum(const float planes[6][4], Vec3 mn, Vec3 mx, bool skipNear) {
    for (int i = 0; i < 6; ++i) {
        if (skipNear && i == Frustum::Near) continue;
        const float* p = planes[i];
        const float x = p[0] >= 0 ? mx.x : mn.x, y = p[1] >= 0 ? mx.y : mn.y, z = p[2] >= 0 ? mx.z : mn.z;
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < 0.0f) return false;
    }
    return true;
}

float boxDistanceSq(Vec3 mn, Vec3 mx, Vec3 p) {
    const float dx = std::max({mn.x - p.x, 0.0f, p.x - mx.x});
    const float dy = std::max({mn.y - p.y, 0.0f, p.y - mx.y});
    const float dz = std::max({mn.z - p.z, 0.0f, p.z - mx.z});
    return dx * dx + dy * dy + dz * dz;
}

// How far the vertices on a terrain's edge are moved outward against gaps between neighbors (vsTerrain in shaders/terrain.slang:
// 0.005 m + 0.0005 of the distance), at most, for a patch with these bounds.
float edgeReach(Vec3 mn, Vec3 mx, Vec3 eye) {
    const Vec3 far{std::max(std::abs(mn.x - eye.x), std::abs(mx.x - eye.x)), std::max(std::abs(mn.y - eye.y), std::abs(mx.y - eye.y)),
                   std::max(std::abs(mn.z - eye.z), std::abs(mx.z - eye.z))};
    return 0.01f + 0.0006f * std::sqrt(lengthSq(far));
}

// Bilinear resample of a texture to RGBA8 (from the source mip closest above the target size).
std::vector<uint8_t> resample(const TextureData& t, uint32_t size) {
    std::vector<uint8_t> out(size_t{size} * size * 4, 255);
    if (t.mips.empty() || t.width == 0 || t.height == 0) return out;
    uint32_t level = 0, w = t.width, h = t.height;
    while (level + 1 < t.mips.size() && w / 2 >= size && h / 2 >= size) {
        ++level;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    const std::vector<uint8_t> src = texturePixels(t, level);
    if (src.size() < size_t{w} * h * 4) return out;
    for (uint32_t y = 0; y < size; ++y)
        for (uint32_t x = 0; x < size; ++x) {
            const float sx = (static_cast<float>(x) + 0.5f) * static_cast<float>(w) / static_cast<float>(size) - 0.5f;
            const float sy = (static_cast<float>(y) + 0.5f) * static_cast<float>(h) / static_cast<float>(size) - 0.5f;
            // wrap: layer textures tile
            const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
            const float tx = sx - static_cast<float>(x0), ty = sy - static_cast<float>(y0);
            auto at = [&](int px, int py, int c) {
                px = ((px % static_cast<int>(w)) + static_cast<int>(w)) % static_cast<int>(w);
                py = ((py % static_cast<int>(h)) + static_cast<int>(h)) % static_cast<int>(h);
                return static_cast<float>(src[(static_cast<size_t>(py) * w + static_cast<size_t>(px)) * 4 + static_cast<size_t>(c)]);
            };
            for (int c = 0; c < 4; ++c) {
                const float top = at(x0, y0, c) + (at(x0 + 1, y0, c) - at(x0, y0, c)) * tx;
                const float bottom = at(x0, y0 + 1, c) + (at(x0 + 1, y0 + 1, c) - at(x0, y0 + 1, c)) * tx;
                out[(size_t{y} * size + x) * 4 + static_cast<size_t>(c)] = static_cast<uint8_t>(std::lround(std::clamp(top + (bottom - top) * ty, 0.0f, 255.0f)));
            }
        }
    return out;
}

rhi::TextureBarrier imageBarrier(rhi::Texture image, rhi::Layout from, rhi::Layout to, uint32_t mips, uint32_t layers, bool toTransfer) {
    rhi::TextureBarrier b;
    if (toTransfer) {
        b.srcStages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
        b.srcAccess = rhi::access::ShaderSampledRead;
        b.dstStages = rhi::stage::AllTransfer;
        b.dstAccess = rhi::access::TransferWrite;
    } else {
        b.srcStages = rhi::stage::AllTransfer;
        b.srcAccess = rhi::access::TransferWrite;
        b.dstStages = rhi::stage::VertexShader | rhi::stage::FragmentShader;
        b.dstAccess = rhi::access::ShaderSampledRead;
    }
    b.oldLayout = from;
    b.newLayout = to;
    b.texture = image;
    b.aspect = rhi::aspect::Color;
        b.baseMip = 0;
        b.mipCount = mips;
        b.baseLayer = 0;
        b.layerCount = layers;
    return b;
}

}  // namespace

// ================================================================================ resources

bool TerrainRenderer::createImage(Image& out, const char* name, rhi::Format format, uint32_t width, uint32_t height, uint32_t layers, uint32_t mips, bool array) {
    rhi::TextureDesc ici;
    ici.name = name;
    ici.format = format;
    ici.width = width;
    ici.height = height;
    ici.mips = mips;
    ici.layers = layers;
    ici.usage = rhi::texture_usage::Sampled | rhi::texture_usage::TransferDst;
    out.image = ctx_->createTexture(ici);
    if (!out.image) {
        out = Image{};
        return false;
    }
    const rhi::Texture vciTexture = out.image;
    rhi::ViewDesc vci;
    vci.type = array ? rhi::ViewType::Tex2DArray : rhi::ViewType::Tex2D;
    vci.format = format;
    vci.aspect = rhi::aspect::Color;
    vci.baseMip = 0;
    vci.mipCount = mips;
    vci.baseLayer = 0;
    vci.layerCount = layers;
    if (!(out.view = ctx_->createView(vciTexture, vci))) {
        destroyImage(out);
        return false;
    }
    return true;
}

void TerrainRenderer::destroyImage(Image& image) {
    if (!image.image) return;
    const Image old = image;
    image = Image{};
    ctx_->destroyView(old.view);
    ctx_->destroyTexture(old.image);
}

bool TerrainRenderer::createBuffer(Buffer& out, const char* name, uint64_t bytes, rhi::BufferUsage usage, bool hostVisible) {
    const uint64_t size = std::max<uint64_t>(bytes, 16);
    out.buffer = ctx_->createBuffer({size, usage, hostVisible ? rhi::Memory::Upload : rhi::Memory::GpuOnly, name});
    if (!out.buffer) {
        out = Buffer{};
        return false;
    }
    out.mapped = ctx_->mapped(out.buffer);
    out.size = size;
    return true;
}

void TerrainRenderer::destroyBuffer(Buffer& b) {
    if (!b.buffer) return;
    ctx_->destroyBuffer(b.buffer);
    b = Buffer{};
}

bool TerrainRenderer::init(SceneRenderer& renderer, PostProcess* post, rhi::ResourceSetLayout frameSetLayout, std::string* error) {
    renderer_ = &renderer;
    ctx_ = &renderer.device();
    post_ = post;
    if (!post_ || !frameSetLayout) {
        if (error) *error = "no post-processing";
        return false;
    }
    rhi::Device& device = *ctx_;
    rhi::SamplerDesc si;
    si.magFilter = si.minFilter = rhi::Filter::Linear;
    si.mipmapMode = rhi::MipmapMode::Nearest;
    si.addressU = si.addressV = si.addressW = rhi::AddressMode::ClampToEdge;
    rhi::SamplerDesc ri = si;
    ri.mipmapMode = rhi::MipmapMode::Linear;
    ri.addressU = ri.addressV = ri.addressW = rhi::AddressMode::Repeat;
    ri.maxLod = 1000.0f;
    if (!(clamp_ = device.createSampler(si)) || !(repeat_ = device.createSampler(ri))) {
        if (error) *error = "terrain samplers";
        return false;
    }
    const rhi::ShaderStages stages = rhi::shader_stage::Vertex | rhi::shader_stage::Fragment;
    rhi::ResourceBinding b[7]{};
    b[0] = {0, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    b[1] = {1, rhi::ResourceType::SampledTexture, 1, stages, {}};
    b[2] = {2, rhi::ResourceType::CombinedTextureSampler, 1, stages, clamp_};
    b[3] = {3, rhi::ResourceType::CombinedTextureSampler, 1, stages, clamp_};
    b[4] = {4, rhi::ResourceType::CombinedTextureSampler, 1, stages, repeat_};
    b[5] = {5, rhi::ResourceType::CombinedTextureSampler, 1, stages, repeat_};
    b[6] = {6, rhi::ResourceType::UniformBuffer, 1, stages, {}};
    setLayout_ = device.createSetLayout(std::span<const rhi::ResourceBinding>(b, 7));
    if (!setLayout_) {
        if (error) *error = "terrain descriptor set layout";
        return false;
    }
    rhi::ResourceSetLayout sets[2] = {frameSetLayout, setLayout_};
    layout_ = device.createPipelineLayout({std::span<const rhi::ResourceSetLayout>(sets, 2)});
    if (!layout_) {
        if (error) *error = "terrain pipeline layout";
        return false;
    }
    if (!post_->module("terrain.vsTerrain") || !post_->module("terrain.psTerrain")) {
        if (error) *error = "terrain shaders (terrain.*.spv)";
        return false;
    }
    // the patch grid: (Q + 1)^2 vertices in grid coordinates, indices of its four quarters one after another
    constexpr uint32_t q = kGridQuads, side = q + 1;
    std::vector<float> vertices;
    vertices.reserve(size_t{side} * side * 2);
    for (uint32_t z = 0; z < side; ++z)
        for (uint32_t x = 0; x < side; ++x) {
            vertices.push_back(static_cast<float>(x));
            vertices.push_back(static_cast<float>(z));
        }
    std::vector<uint16_t> indices;
    for (uint32_t quarter = 0; quarter < 4; ++quarter) {
        const uint32_t x0 = (quarter & 1) ? q / 2 : 0, z0 = (quarter & 2) ? q / 2 : 0;
        for (uint32_t z = z0; z < z0 + q / 2; ++z)
            for (uint32_t x = x0; x < x0 + q / 2; ++x) {
                const auto i00 = static_cast<uint16_t>(z * side + x), i10 = static_cast<uint16_t>(z * side + x + 1);
                const auto i01 = static_cast<uint16_t>((z + 1) * side + x), i11 = static_cast<uint16_t>((z + 1) * side + x + 1);
                // split along (0,0)-(1,1) like the heightfield collision
                indices.insert(indices.end(), {i00, i10, i11, i00, i11, i01});
            }
    }
    quarterIndices_ = static_cast<uint32_t>(indices.size() / 4);
    if (!createBuffer(gridVertices_, "Terrain: grid vertices", vertices.size() * sizeof(float), rhi::buffer_usage::Vertex, true) ||
        !createBuffer(gridIndices_, "Terrain: grid indices", indices.size() * sizeof(uint16_t), rhi::buffer_usage::Index, true)) {
        if (error) *error = "terrain grid";
        return false;
    }
    std::memcpy(gridVertices_.mapped, vertices.data(), vertices.size() * sizeof(float));
    std::memcpy(gridIndices_.mapped, indices.data(), indices.size() * sizeof(uint16_t));
    ctx_->flush(gridVertices_.buffer, 0, UINT64_MAX);
    ctx_->flush(gridIndices_.buffer, 0, UINT64_MAX);
    // 1x1 x 4 layers of zeros: what an array binding gets when there is nothing
    if (!createImage(whiteArray_, "Terrain: white array", kRgba, 1, 1, 4, 1, true)) {
        if (error) *error = "terrain placeholder";
        return false;
    }
    {
        Buffer staging;
        createBuffer(staging, "Terrain: staging", 16, rhi::buffer_usage::TransferSrc, true);
        std::memset(staging.mapped, 0, 16);
        ctx_->flush(staging.buffer, 0, UINT64_MAX);
        const rhi::Texture image = whiteArray_.image;
        const rhi::Buffer src = staging.buffer;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            rhi::TextureBarrier b = imageBarrier(image, rhi::Layout::Undefined, rhi::Layout::TransferDst, 1, 4, true);
                        cmd.barrier(std::span<const rhi::TextureBarrier>(&b, 1), {}, {});
            std::vector<rhi::BufferTextureCopy> copies(4);
            for (uint32_t l = 0; l < 4; ++l) {
                copies[l] = rhi::BufferTextureCopy{};
                copies[l].bufferOffset = l * 4;
                copies[l].texture.aspect = rhi::aspect::Color;
                copies[l].texture.mip = 0;
                copies[l].texture.baseLayer = l;
                copies[l].texture.layerCount = 1;
                copies[l].texture.width = 1;
                copies[l].texture.height = 1;
                copies[l].texture.depth = 1;
            }
            cmd.copyBufferToTexture(src, image, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(copies.data(), 4));
            b = imageBarrier(image, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, 1, 4, false);
            cmd.barrier(b);
        });
        ctx_->destroyBuffer(staging.buffer);
    }
    ready_ = true;
    return true;
}

void TerrainRenderer::shutdown() {
    if (!ctx_) return;
    rhi::Device& device = *ctx_;
    for (auto& [id, tile] : data_)
        for (std::unique_ptr<GpuData>& g : tile.copies)
            if (g) destroyImages(*g);
    data_.clear();
    for (auto& [id, m] : materials_) {
        destroyImage(m->albedo);
        destroyImage(m->normal);
    }
    materials_.clear();
    destroyImage(whiteArray_);
    for (Frame& f : frames_) {
        for (rhi::ResourceSetPool p : f.pools) device.destroySetPool(p);
        destroyBuffer(f.instances);
        destroyBuffer(f.staging);
        destroyBuffer(f.slices);
        f = Frame{};
    }
    destroyBuffer(gridVertices_);
    destroyBuffer(gridIndices_);
    for (auto& [k, p] : pipelines_)
        if (p) device.destroyPipeline(p);
    pipelines_.clear();
    lean_.destroy(*ctx_);
    if (layout_) device.destroyPipelineLayout(layout_);
    if (setLayout_) device.destroySetLayout(setLayout_);
    if (clamp_) device.destroySampler(clamp_);
    if (repeat_) device.destroySampler(repeat_);
    layout_ = {};
    setLayout_ = {};
    clamp_ = repeat_ = {};
    ready_ = false;
    post_ = nullptr;
    renderer_ = nullptr;
    ctx_ = nullptr;
}

void TerrainRenderer::invalidateTexture(uint64_t asset) {
    (void)asset;  // cheap enough to check every material on the next frame
    for (auto& [id, m] : materials_) m->dirty = true;
}

// ================================================================================ data -> GPU

void TerrainRenderer::destroyImages(GpuData& g) {
    destroyImage(g.heights);
    destroyImage(g.derived);
    destroyImage(g.paint);
    g.resolution = g.paintResolution = g.planes = 0;
    g.complete = false;
    g.version = 0;
    g.part = g.row = 0;
    for (bool& w : g.written) w = false;
}

// The images of g.data's size (kept when they fit).
bool TerrainRenderer::createImages(GpuData& g) {
    const TerrainData& d = *g.data;
    const uint32_t n = d.resolution(), pn = d.paintResolution(), planes = d.paintPlanes();
    if (g.heights.image && g.resolution == n && g.paintResolution == pn && g.planes == planes) return true;
    destroyImages(g);
    if (!createImage(g.heights, "Terrain: heights", kHeightFormat, n, n, 1, 1, false) || !createImage(g.derived, "Terrain: derived", kRgba, n, n, 1, 1, false) ||
        (planes && !createImage(g.paint, "Terrain: paint", kRgba, pn, pn, planes, 1, true))) {
        logError("terrain: out of GPU memory ({}x{} heightmap)", n, n);
        destroyImages(g);
        return false;
    }
    g.resolution = n;
    g.paintResolution = pn;
    g.planes = planes;
    return true;
}

// A terrain that is dug up for the first time (LiveTerrains.h) is another asset from then on: it goes on with the images of
// the terrain it was, and only what differs is copied.
void TerrainRenderer::takeOver(uint64_t asset) {
    const uint64_t original = originalAsset(asset);
    if (original == asset || data_.count(asset)) return;
    const auto it = data_.find(original);
    if (it == data_.end()) return;
    GpuTile tile = std::move(it->second);
    data_.erase(it);
    TerrainStore& store = TerrainStore::instance();
    for (uint32_t level = 0; level < kMaxCopies; ++level) {
        if (!tile.copies[level] || !tile.copies[level]->complete) continue;
        GpuData& g = *tile.copies[level];
        g.data = level == 0 ? std::shared_ptr<const TerrainData>(store.request(asset)) : store.lod(asset, level);
        g.copied = g.data;
        if (level > 0) g.version = 0;  // (small: copied whole; the changed terrain itself counts on from the original's version)
    }
    data_.emplace(asset, std::move(tile));
}

TerrainRenderer::GpuData* TerrainRenderer::copyFor(uint64_t asset, uint32_t level, const std::shared_ptr<const TerrainData>& data, bool slices) {
    auto& slot = data_[asset].copies[level];
    if (!slot) slot = std::make_unique<GpuData>();
    GpuData& g = *slot;
    if (g.data != data) {
        // The data was let go of while nobody saw the terrain, and is back: what was copied is still right if it is
        // the same object, or (in a game, where nothing edits it) was read again from the same file.
        const TerrainStore& store = TerrainStore::instance();
        const bool same = !g.data && (g.copied.lock() == data || (!store.editing() && g.complete && g.generation == store.generation() && g.version == data->version() &&
                                                                  g.resolution == data->resolution()));
        g.data = data;
        g.copied = data;
        g.generation = store.generation();
        if (!same) {  // replaced (reloaded, recreated): everything again
            g.version = 0;
            g.complete = false;
            g.part = g.row = 0;
        }
    }
    g.lastUsed = ctx_->frameNumber();
    const bool shown = g.complete;
    if (!createImages(g)) return nullptr;
    if (slices && !g.complete && !shown) uploadSlices(g);  // (one that is on screen and got paint: in one go)
    else if (!upload(g)) return nullptr;
    return &g;
}

TerrainRenderer::GpuData* TerrainRenderer::residentCopy(const SceneTerrain& t, const TerrainInfo& info, float distance, float lodScale) {
    TerrainStore& store = TerrainStore::instance();
    const uint64_t asset = t.terrain.data;
    takeOver(asset);
    auto whole = [&]() -> GpuData* {
        // (no coarser copies, as in a project whose copies are still being made: a view full of such terrains comes over some frames)
        const std::shared_ptr<TerrainData> data = std::chrono::steady_clock::now() > waitUntil_ ? store.request(asset) : store.data(asset);
        if (!data) ++stats_.waiting;
        GpuData* g = data && data->valid() && data->treeLevels() ? copyFor(asset, 0, data, false) : nullptr;
        return g && g->complete ? g : nullptr;
    };
    const uint32_t count = std::min(info.lods, kMaxCopies);
    const float detail = std::clamp(t.terrain.detail, 0.25f, 8.0f);
    if (count <= 1 || settings_.fullDetailDistance <= 0.0f) return whole();
    // Copy l is good from first * 2^(l - 1) m on. Never where the geometry still needs finer samples: there the
    // patches of copy l would be coarser than those of a neighbor with all its samples (a crack between them).
    const float cell = info.size / static_cast<float>(info.resolution - 1);
    const float finest = static_cast<float>(TerrainData::kLeafCells) * cell * 2.4f * std::max(1.0f, detail * lodScale);
    const float first = std::max(settings_.fullDetailDistance * detail, finest * 1.1f);
    uint32_t level = 0;
    while (level + 1 < count && distance >= first * static_cast<float>(1u << level)) ++level;
    GpuTile& tile = data_[asset];
    auto ready = [&](uint32_t l) { return tile.copies[l] && tile.copies[l]->complete && tile.copies[l]->data; };
    // a little farther with the finer copy that is there, so that walking back and forth does not load again
    if (level > 0 && ready(level - 1) && distance < first * static_cast<float>(1u << (level - 1)) * 1.15f) --level;

    const std::shared_ptr<const TerrainData> data = level == 0 ? std::shared_ptr<const TerrainData>(store.request(asset)) : store.lod(asset, level);
    bool any = false;
    for (uint32_t l = 0; l < count; ++l) any |= ready(l);
    // (the coarsest one, and nothing to show meanwhile: at once, below)
    if (data && data->valid() && (any || level + 1 < count)) copyFor(asset, level, data, true);
    if (ready(level)) return tile.copies[level].get();
    ++stats_.waiting;
    for (uint32_t d = 1; d < count; ++d) {  // the nearest copy that is there, finer ones first
        for (const uint32_t l : {level - d, level + d})
            if (l < count && ready(l)) {
                tile.copies[l]->lastUsed = ctx_->frameNumber();
                return tile.copies[l].get();
            }
    }
    // Nothing yet: the coarsest one now (a small file, a fraction of a millisecond): a hole in the world is worse
    // than a long frame. Only when there are hundreds at once (a map that starts) the farthest come in the next frames.
    if (std::chrono::steady_clock::now() > waitUntil_ && distance > first) {
        store.lod(asset, count - 1);
        return nullptr;
    }
    const std::shared_ptr<const TerrainData> coarsest = store.lod(asset, count - 1, true);
    if (!coarsest || !coarsest->valid()) return whole();
    GpuData* g = copyFor(asset, count - 1, coarsest, false);
    return g && g->complete ? g : nullptr;
}

// The next rows of a copy, as many as this frame may still copy.
void TerrainRenderer::uploadSlices(GpuData& g) {
    const TerrainData& d = *g.data;
    Frame& f = frames_[frameIndex_];
    const uint64_t budget = uint64_t{settings_.uploadMegabytes} << 20;
    if (g.part == 0 && g.row == 0) g.version = d.version();
    g.slicedFrame = ctx_->frameNumber();
    while (g.part < 2 + g.planes) {
        const bool paint = g.part >= 2;
        const uint32_t side = paint ? g.paintResolution : g.resolution, layer = paint ? g.part - 2 : 0;
        const uint8_t* src = g.part == 0 ? reinterpret_cast<const uint8_t*>(d.heights().data()) : g.part == 1 ? d.derived().data() : d.paint(true, layer);
        const uint64_t rowBytes = uint64_t{side} * 4;
        const uint64_t base = (f.slicesUsed + 15) & ~uint64_t{15};
        const uint64_t room = base < budget ? (budget - base) / rowBytes : 0;
        if (room == 0) return;
        if (!f.slices.buffer || f.slices.size < budget) {
            destroyBuffer(f.slices);  // (nothing in it yet this frame, or the setting changed)
            if (!createBuffer(f.slices, "Terrain: slices", budget, rhi::buffer_usage::TransferSrc, true)) return;
        }
        const uint32_t rows = static_cast<uint32_t>(std::min<uint64_t>(room, side - g.row));
        if (src) {
            std::memcpy(static_cast<uint8_t*>(f.slices.mapped) + base, src + g.row * rowBytes, rows * rowBytes);
            ctx_->flush(f.slices.buffer, base, rows * rowBytes);
        } else {  // a plane between painted ones
            std::memset(static_cast<uint8_t*>(f.slices.mapped) + base, 0, rows * rowBytes);
            ctx_->flush(f.slices.buffer, base, rows * rowBytes);
        }
        f.slicesUsed = base + rows * rowBytes;
        rhi::BufferTextureCopy c{};
        c.bufferOffset = base;
        c.texture.aspect = rhi::aspect::Color;
        c.texture.baseLayer = layer;
        c.texture.layerCount = 1;
        c.texture.y = static_cast<int32_t>(g.row);
        c.texture.width = side;
        c.texture.height = rows;
        c.texture.depth = 1;
        const uint32_t which = std::min(g.part, 2u);
        const rhi::Texture image = which == 0 ? g.heights.image : which == 1 ? g.derived.image : g.paint.image;
        auto it = std::find_if(uploads_.begin(), uploads_.end(), [&](const Upload& u) { return u.image == image && u.from == f.slices.buffer; });
        if (it == uploads_.end()) {
            uploads_.push_back({image, f.slices.buffer, {}, which == 2 ? g.planes : 1u, !g.written[which]});
            it = uploads_.end() - 1;
        }
        it->copies.push_back(c);
        g.written[which] = true;
        g.row += rows;
        if (g.row >= side) {
            g.row = 0;
            ++g.part;
        }
    }
    g.complete = true;
}

// All of it, or what a brush changed.
bool TerrainRenderer::upload(GpuData& g) {
    const TerrainData& d = *g.data;
    const uint32_t n = g.resolution, pn = g.paintResolution;
    if (!g.complete) {
        if (g.slicedFrame == ctx_->frameNumber()) return true;  // (part of it is on its way in this frame's commands: the next frame)
        g.version = 0;
    }
    if (g.version == d.version()) return true;
    TerrainRect h, p;
    const bool full = g.version == 0 || !d.changesSince(g.version, h, p);
    if (full) {
        h = {0, 0, static_cast<int>(n), static_cast<int>(n)};
        p = {0, 0, static_cast<int>(pn), static_cast<int>(pn)};
    }
    const uint64_t newVersion = d.version();
    if (h.empty() && p.empty()) {
        g.version = newVersion;
        return true;
    }
    const uint64_t heightBytes = h.empty() ? 0 : uint64_t(h.width()) * h.height() * 4;
    const uint64_t paintBytes = p.empty() ? 0 : uint64_t(p.width()) * p.height() * 4;
    const uint64_t total = heightBytes * 2 + paintBytes * g.planes + 64;
    const bool immediate = full || total > kRingUploadBytes;
    Frame& f = frames_[frameIndex_];
    Buffer temp;
    Buffer* staging = &f.staging;
    uint64_t base = 0;
    if (immediate) {
        if (!createBuffer(temp, "Terrain: temp", total, rhi::buffer_usage::TransferSrc, true)) return false;
        staging = &temp;
    } else {
        base = (f.stagingUsed + 15) & ~uint64_t{15};
        if (base + total > f.staging.size) {
            // grow (the old buffer stays alive for what this frame already copied from it)
            if (f.stagingUsed > 0) return true;  // try again next frame: g.version stays stale below
            destroyBuffer(f.staging);
            if (!createBuffer(f.staging, "Terrain: staging", std::max<uint64_t>(total * 2, 1u << 20), rhi::buffer_usage::TransferSrc, true)) return false;
            base = 0;
        }
        f.stagingUsed = base + total;
    }
    auto* bytes = static_cast<uint8_t*>(staging->mapped) + base;
    uint64_t offset = 0;
    std::vector<Upload> local;
    std::vector<uint8_t> zeros;
    auto rows = [&](const void* src, size_t stride, size_t texel, const TerrainRect& r, rhi::Texture image, uint32_t layer) {
        rhi::BufferTextureCopy c{};
        c.bufferOffset = base + offset;
        c.texture.aspect = rhi::aspect::Color;
        c.texture.mip = 0;
        c.texture.baseLayer = layer;
        c.texture.layerCount = 1;
        c.texture.x = r.x0;
        c.texture.y = r.z0;
        c.texture.z = 0;
        c.texture.width = static_cast<uint32_t>(r.width());
        c.texture.height = static_cast<uint32_t>(r.height());
        c.texture.depth = 1;
        const auto* s = static_cast<const uint8_t*>(src);
        for (int z = r.z0; z < r.z1; ++z) {
            std::memcpy(bytes + offset, s + (static_cast<size_t>(z) * stride + static_cast<size_t>(r.x0)) * texel, static_cast<size_t>(r.width()) * texel);
            offset += static_cast<uint64_t>(r.width()) * texel;
        }
        for (Upload& u : local)
            if (u.image == image) {
                u.copies.push_back(c);
                return;
            }
        bool& written = g.written[image == g.heights.image ? 0 : image == g.derived.image ? 1 : 2];
        local.push_back({image, staging->buffer, {c}, image == g.paint.image ? g.planes : 1u, !written});
        written = true;
    };
    if (!h.empty()) {
        rows(d.heights().data(), n, 4, h, g.heights.image, 0);
        rows(d.derived().data(), n, 4, h, g.derived.image, 0);
    }
    if (!p.empty())
        for (uint32_t plane = 0; plane < g.planes; ++plane) {
            const uint8_t* src = d.paint(true, plane);
            if (!src) zeros.resize(size_t{pn} * pn * 4);  // a plane between painted ones
            rows(src ? src : zeros.data(), pn, 4, p, g.paint.image, plane);
        }
    ctx_->flush(staging->buffer, 0, UINT64_MAX);
    if (immediate) {
        const rhi::Buffer src = temp.buffer;
        ctx_->immediate([&](rhi::CommandList& cmd) {
            std::vector<rhi::TextureBarrier> barriers;
            for (const Upload& u : local)
                barriers.push_back(imageBarrier(u.image, u.fresh ? rhi::Layout::Undefined : rhi::Layout::ShaderReadOnly,
                                                rhi::Layout::TransferDst, 1, u.layers, true));
                        cmd.barrier(std::span<const rhi::TextureBarrier>(barriers.data(), static_cast<uint32_t>(barriers.size())), {}, {});
            for (const Upload& u : local)
                cmd.copyBufferToTexture(src, u.image, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(u.copies.data(), u.copies.size()));
            barriers.clear();
            for (const Upload& u : local)
                barriers.push_back(imageBarrier(u.image, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, 1, u.layers, false));
            cmd.barrier(barriers);
        });
        ctx_->destroyBuffer(temp.buffer);
    } else {
        for (Upload& u : local) uploads_.push_back(std::move(u));
    }
    g.version = newVersion;
    g.complete = true;
    return true;
}

TerrainRenderer::GpuMaterial* TerrainRenderer::materialFor(uint64_t asset, const TerrainMaterial& m) {
    auto& slot = materials_[asset];
    if (!slot) slot = std::make_unique<GpuMaterial>();
    GpuMaterial& g = *slot;
    g.lastUsed = ctx_->frameNumber();
    uint64_t key = hashCombine(fnv1a64("terrain-arrays"), m.textureSize);
    key = hashCombine(key, m.layers.size());
    for (const TerrainLayer& l : m.layers) key = hashCombine(hashCombine(hashCombine(key, l.albedo), l.normal), l.mask);
    if (key != g.textureKey || g.dirty || !g.albedo.image) {
        g.textureKey = key;
        g.dirty = false;
        if (!buildArrays(g, m)) return nullptr;
    }
    return &g;
}

bool TerrainRenderer::buildArrays(GpuMaterial& g, const TerrainMaterial& m) {
    ME_PROFILE_SCOPE("Render: terrain layer arrays");
    const uint32_t layers = std::clamp(static_cast<uint32_t>(m.layers.size()), 1u, TerrainMaterial::kMaxLayers);
    bool textured = false;
    for (const TerrainLayer& l : m.layers) textured |= l.albedo || l.normal || l.mask;
    uint32_t size = 4;
    if (textured) {
        size = 64;
        while (size * 2 <= std::clamp(m.textureSize, 64u, 2048u)) size *= 2;
    }
    uint32_t mips = 1;
    for (uint32_t s = size; s > 1; s /= 2) ++mips;
    auto& loader = renderer_->assetLoader_.texture;
    auto load = [&](uint64_t id, TextureData& out) { return id && loader && loader(id, out) && !out.mips.empty(); };
    std::vector<TextureData> albedo(layers), normal(layers);
    for (uint32_t i = 0; i < layers; ++i) {
        const TerrainLayer l = i < m.layers.size() ? m.layers[i] : TerrainLayer{};
        TextureData a, nm, mask;
        const bool hasAlbedo = load(l.albedo, a), hasNormal = load(l.normal, nm), hasMask = load(l.mask, mask);
        std::vector<uint8_t> ra = hasAlbedo ? resample(a, size) : std::vector<uint8_t>(size_t{size} * size * 4, 255);
        std::vector<uint8_t> rm = hasMask ? resample(mask, size) : std::vector<uint8_t>{};
        std::vector<uint8_t> rn = hasNormal ? resample(nm, size) : std::vector<uint8_t>{};
        // height: the mask's blue channel, else the albedo's brightness stretched to 0..1
        if (hasMask) {
            for (size_t t = 0; t < size_t{size} * size; ++t) ra[t * 4 + 3] = rm[t * 4 + 2];
        } else if (hasAlbedo) {
            float lo = 255.0f, hi = 0.0f;
            std::vector<float> lum(size_t{size} * size);
            for (size_t t = 0; t < lum.size(); ++t) {
                lum[t] = ra[t * 4] * 0.299f + ra[t * 4 + 1] * 0.587f + ra[t * 4 + 2] * 0.114f;
                lo = std::min(lo, lum[t]);
                hi = std::max(hi, lum[t]);
            }
            const float range = std::max(hi - lo, 1.0f);
            for (size_t t = 0; t < lum.size(); ++t) ra[t * 4 + 3] = static_cast<uint8_t>(std::lround((lum[t] - lo) / range * 255.0f));
        } else {
            for (size_t t = 0; t < size_t{size} * size; ++t) ra[t * 4 + 3] = 128;
        }
        std::vector<uint8_t> out(size_t{size} * size * 4);
        for (size_t t = 0; t < size_t{size} * size; ++t) {
            out[t * 4 + 0] = hasNormal ? rn[t * 4 + 0] : 128;
            out[t * 4 + 1] = hasNormal ? rn[t * 4 + 1] : 128;
            out[t * 4 + 2] = hasMask ? rm[t * 4 + 1] : 255;  // occlusion
            out[t * 4 + 3] = hasMask ? rm[t * 4 + 3] : 255;  // smoothness
        }
        albedo[i].width = albedo[i].height = size;
        albedo[i].srgb = true;
        albedo[i].mips = {std::move(ra)};
        generateMips(albedo[i]);
        normal[i].width = normal[i].height = size;
        normal[i].srgb = false;
        normal[i].mips = {std::move(out)};
        generateMips(normal[i]);
    }
    destroyImage(g.albedo);
    destroyImage(g.normal);
    if (!createImage(g.albedo, "Terrain: albedo", kRgbaSrgb, size, size, layers, mips, true) || !createImage(g.normal, "Terrain: normal", kRgba, size, size, layers, mips, true)) {
        logError("terrain: out of GPU memory ({} layers of {}x{})", layers, size, size);
        destroyImage(g.albedo);
        destroyImage(g.normal);
        return false;
    }
    g.layers = layers;
    uint64_t total = 0;
    for (uint32_t i = 0; i < layers; ++i)
        for (uint32_t mip = 0; mip < mips; ++mip) total += albedo[i].mips[mip].size() + normal[i].mips[mip].size();
    Buffer staging;
    if (!createBuffer(staging, "Terrain: staging", total, rhi::buffer_usage::TransferSrc, true)) return false;
    std::vector<rhi::BufferTextureCopy> ca, cn;
    uint64_t offset = 0;
    auto* bytes = static_cast<uint8_t*>(staging.mapped);
    for (uint32_t i = 0; i < layers; ++i)
        for (uint32_t mip = 0; mip < mips; ++mip) {
            const uint32_t s = std::max(1u, size >> mip);
            for (int which = 0; which < 2; ++which) {
                const std::vector<uint8_t>& src = (which == 0 ? albedo : normal)[i].mips[mip];
                std::memcpy(bytes + offset, src.data(), src.size());
                rhi::BufferTextureCopy c{};
                c.bufferOffset = offset;
                c.texture.aspect = rhi::aspect::Color;
                c.texture.mip = mip;
                c.texture.baseLayer = i;
                c.texture.layerCount = 1;
                c.texture.width = s;
                c.texture.height = s;
                c.texture.depth = 1;
                (which == 0 ? ca : cn).push_back(c);
                offset += src.size();
            }
        }
    ctx_->flush(staging.buffer, 0, UINT64_MAX);
    const rhi::Texture ai = g.albedo.image, ni = g.normal.image;
    const rhi::Buffer src = staging.buffer;
    ctx_->immediate([&](rhi::CommandList& cmd) {
        rhi::TextureBarrier b[2] = {imageBarrier(ai, rhi::Layout::Undefined, rhi::Layout::TransferDst, mips, layers, true),
                                      imageBarrier(ni, rhi::Layout::Undefined, rhi::Layout::TransferDst, mips, layers, true)};
                cmd.barrier(std::span<const rhi::TextureBarrier>(b, 2), {}, {});
        cmd.copyBufferToTexture(src, ai, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(ca.data(), ca.size()));
        cmd.copyBufferToTexture(src, ni, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(cn.data(), cn.size()));
        b[0] = imageBarrier(ai, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, mips, layers, false);
        b[1] = imageBarrier(ni, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, mips, layers, false);
        cmd.barrier(std::span<const rhi::TextureBarrier>(b, 2));
    });
    ctx_->destroyBuffer(staging.buffer);
    return true;
}

// ================================================================================ level of detail

void TerrainRenderer::select(const TerrainData& data, Vec3 origin, const float* ranges, uint32_t levels, const float planes[6][4], bool skipNear,
                             std::vector<Patch> (&out)[5], std::vector<PatchBounds> (*bounds)[5]) const {
    const float cell = data.cellSize();
    const Vec3 eye = frameCamera_;
    struct Ctx {
        const TerrainData& data;
        Vec3 origin, eye;
        float cell;
        const float* ranges;
        uint32_t top;
        const float (*planes)[4];
        bool skipNear;
        std::vector<Patch> (&out)[5];
        std::vector<PatchBounds> (*bounds)[5];
    } c{data, origin, eye, cell, ranges, levels - 1, planes, skipNear, out, bounds};
    struct Walk {
        static void box(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz, Vec3& mn, Vec3& mx) {
            const float size = static_cast<float>(TerrainData::kLeafCells << level) * c.cell;
            float lo, hi;
            c.data.nodeRange(level, nx, nz, lo, hi);
            mn = c.origin + Vec3{static_cast<float>(nx) * size, lo - 0.5f, static_cast<float>(nz) * size};
            mx = c.origin + Vec3{static_cast<float>(nx + 1) * size, hi + 0.5f, static_cast<float>(nz + 1) * size};
        }
        static void add(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz, int quarter, Vec3 mn, Vec3 mx) {
            const float size = static_cast<float>(TerrainData::kLeafCells << level) * c.cell;
            c.out[quarter + 1].push_back({static_cast<float>(nx) * size, static_cast<float>(nz) * size, size, static_cast<float>(level)});
            if (c.bounds) (*c.bounds)[quarter + 1].push_back({mn, mx});
        }
        static bool visit(const Ctx& c, uint32_t level, uint32_t nx, uint32_t nz) {
            Vec3 mn, mx;
            box(c, level, nx, nz, mn, mx);
            const float d2 = boxDistanceSq(mn, mx, c.eye);
            if (level != c.top && d2 > c.ranges[level] * c.ranges[level]) return false;  // the parent draws it
            if (!boxInFrustum(c.planes, mn, mx, c.skipNear)) return true;
            if (level == 0 || d2 > c.ranges[level - 1] * c.ranges[level - 1]) {
                add(c, level, nx, nz, -1, mn, mx);
                return true;
            }
            for (int q = 0; q < 4; ++q) {
                const uint32_t cx = nx * 2 + static_cast<uint32_t>(q & 1), cz = nz * 2 + static_cast<uint32_t>(q >> 1);
                if (visit(c, level - 1, cx, cz)) continue;
                Vec3 cmn, cmx;
                box(c, level - 1, cx, cz, cmn, cmx);
                if (boxInFrustum(c.planes, cmn, cmx, c.skipNear)) add(c, level, nx, nz, q, cmn, cmx);
            }
            return true;
        }
    };
    if (levels == 0) return;
    Walk::visit(c, levels - 1, 0, 0);
}

TerrainRenderer::ViewDraw TerrainRenderer::emit(std::vector<Patch> (&lists)[5]) {
    ViewDraw v;
    for (int k = 0; k < 5; ++k) {
        v.first[k] = static_cast<uint32_t>(instances_.size());
        v.count[k] = static_cast<uint32_t>(lists[k].size());
        instances_.insert(instances_.end(), lists[k].begin(), lists[k].end());
        lists[k].clear();
    }
    return v;
}

// ================================================================================ the frame

bool TerrainRenderer::prepare(const Inputs& in) {
    draws_.clear();
    instances_.clear();
    uploads_.clear();
    stats_ = Stats{};
    if (!ready_ || !in.graph || !in.terrains || in.terrains->empty()) return false;
    ME_PROFILE_SCOPE("Render: terrain");
    frameIndex_ = in.frameIndex;
    frameCamera_ = in.camera;
    Frame& f = frames_[in.frameIndex];
    const uint64_t frameNumber = ctx_->frameNumber();
    if (f.frame != frameNumber) {
        f.frame = frameNumber;
        for (rhi::ResourceSetPool p : f.pools) ctx_->resetSetPool(p);
        f.pool = 0;
        f.stagingUsed = 0;
        f.slicesUsed = 0;
        f.instancesUsed = 0;
        settings_ = TerrainStore::instance().settings();
        waitUntil_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    }
    post_->beginFrame(in.frameIndex);
    TerrainStore& store = TerrainStore::instance();
    const TerrainDebugView debug = store.debugView();
    const Frustum cameraFrustum = Frustum::fromViewProj(in.viewProj, true);
    std::vector<Patch> lists[5];
    std::vector<PatchBounds> bounds[5];
    batches_.clear();
    parts_.clear();
    partInstances_.clear();
    culling_ = in.culling;
    culled_ = ExtensionCulling::kNone;

    // Nearest first: they get what this frame may load. Terrains nobody sees are left out, but those around the
    // camera are kept ready for when it turns.
    struct Tile {
        const SceneTerrain* terrain;
        TerrainInfo info;
        float distance;
    };
    std::vector<Tile> tiles;
    for (const SceneTerrain& st : *in.terrains) {
        const TerrainInfo info = store.info(st.terrain.data);
        if (!info.valid()) continue;
        const Vec3 mn = st.position + Vec3{0.0f, info.minHeight - 0.5f, 0.0f}, mx = st.position + Vec3{info.size, info.maxHeight + 0.5f, info.size};
        const float distance = std::sqrt(boxDistanceSq(mn, mx, in.camera));
        bool seen = boxInFrustum(cameraFrustum.planes, mn, mx, false);
        if (!seen && st.terrain.castShadows && in.cascades)
            for (const ShadowCascade& cascade : *in.cascades) seen |= boxInFrustum(cascade.frustum.planes, mn, mx, true);
        if (!seen && distance > std::min(in.farPlane, settings_.fullDetailDistance)) {
            if (distance < in.farPlane && info.lods > 1) store.lod(st.terrain.data, info.lods - 1);  // (in memory when the camera turns)
            continue;
        }
        tiles.push_back({&st, info, distance});
    }
    std::stable_sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) { return a.distance < b.distance; });

    for (const Tile& tile : tiles) {
        const SceneTerrain& st = *tile.terrain;
        GpuData* g = residentCopy(st, tile.info, tile.distance, in.lodScale);
        if (!g) {
            ++stats_.skipped;
            continue;
        }
        const std::shared_ptr<TerrainMaterial> material = store.material(st.terrain.material);
        GpuMaterial* gm = material ? materialFor(st.terrain.material, *material) : nullptr;
        if (!gm) continue;
        const std::shared_ptr<const TerrainData>& data = g->data;
        const TerrainData& d = *data;
        const uint32_t levels = std::min(d.treeLevels(), kMaxLevels);
        // ranges double per level; at least 2.4 leaves wide (the morph needs that much room)
        const float leaf = static_cast<float>(TerrainData::kLeafCells) * d.cellSize();
        float ranges[kMaxLevels];
        ranges[0] = leaf * 2.4f * std::max(1.0f, std::clamp(st.terrain.detail, 0.25f, 8.0f) * in.lodScale);
        for (uint32_t l = 1; l < levels; ++l) ranges[l] = ranges[l - 1] * 2.0f;
        Draw draw;
        for (std::vector<PatchBounds>& b : bounds) b.clear();
        draw.data = g;
        draw.material = gm;
        draw.castShadows = st.terrain.castShadows != 0;
        select(d, st.position, ranges, levels, cameraFrustum.planes, false, lists, &bounds);
        draw.camera = emit(lists);
        if (draw.castShadows && in.cascades)
            for (const ShadowCascade& cascade : *in.cascades) {
                select(d, st.position, ranges, levels, cascade.frustum.planes, true, lists);
                draw.cascades.push_back(emit(lists));
            }
        uint32_t cameraPatches = 0;
        for (uint32_t k = 0; k < 5; ++k) cameraPatches += draw.camera.count[k];
        bool anyCascade = false;
        for (const ViewDraw& v : draw.cascades)
            for (uint32_t k = 0; k < 5; ++k) anyCascade |= v.count[k] > 0;
        if (cameraPatches == 0 && !anyCascade) continue;

        // ---- uniforms
        ParamsGpu p{};
        set4(p.origin, st.position.x, st.position.y, st.position.z, d.size());
        set4(p.grid, static_cast<float>(d.resolution()), d.cellSize(), static_cast<float>(kGridQuads), static_cast<float>(g->planes));
        set4(p.camera, in.camera.x, in.camera.y, in.camera.z, static_cast<float>(static_cast<int>(debug)));
        set4(p.material0, std::clamp(material->heightBlend, 0.0f, 1.0f), material->triplanarSlope, std::clamp(material->distanceTiling, 0.0f, 1.0f),
             std::max(material->distanceStart, 1.0f));
        set4(p.material1, std::clamp(material->macroVariation, 0.0f, 1.0f), 1.0f / std::max(material->macroScale, 1.0f),
             static_cast<float>(std::min<size_t>(material->layers.size(), TerrainMaterial::kMaxLayers)), 0.0f);
        for (uint32_t l = 0; l < kMaxLevels; ++l) {
            if (l + 1 >= levels) {
                set4(p.morph[l], 1e30f, 0.0f);  // the top level never morphs
                continue;
            }
            const float prev = l == 0 ? 0.0f : ranges[l - 1];
            const float start = prev + (ranges[l] - prev) * 0.75f, end = ranges[l] * 0.98f;
            set4(p.morph[l], start, 1.0f / std::max(end - start, 1e-3f));
        }
        // (the level view: levels of the whole terrain, whichever copy is drawn)
        p.morph[0][2] = std::round(std::log2(static_cast<float>(tile.info.resolution - 1) / static_cast<float>(d.resolution() - 1)));
        LayersGpu lg{};
        for (size_t i = 0; i < material->layers.size() && i < TerrainMaterial::kMaxLayers; ++i) {
            const TerrainLayer& l = material->layers[i];
            const TerrainLayerRule& r = l.rule;
            LayerGpu& o = lg.layer[i];
            set4(o.color, srgbChannel(l.color, 0), srgbChannel(l.color, 1), srgbChannel(l.color, 2), 1.0f / std::max(l.tiling, 0.05f));
            set4(o.surface, std::clamp(l.metallic, 0.0f, 1.0f), std::clamp(l.smoothness, 0.0f, 1.0f), std::max(l.normalStrength, 0.0f),
                 std::clamp(l.heightOffset, -1.0f, 1.0f));
            set4(o.flags, l.albedo ? 1.0f : 0.0f, l.normal ? 1.0f : 0.0f, l.mask ? 1.0f : 0.0f, l.triplanar ? 1.0f : 0.0f);
            // layers with a mask rule are baked into the paint (the renderer has no masks)
            set4(o.rule0, r.enabled && !r.usesMask() ? std::clamp(r.opacity, 0.0f, 1.0f) : 0.0f, r.heightMin, r.heightMax, r.heightFalloff);
            set4(o.rule1, std::max(r.heightJitter, 0.0f), r.slopeMin, r.slopeMax, r.slopeFalloff);
            set4(o.rule2, r.curvatureMin, r.curvatureMax, r.curvatureFalloff, 1.0f / std::max(r.noiseScale, 0.1f));
            set4(o.rule3, std::clamp(r.noiseAmount, 0.0f, 1.0f), r.noiseThreshold, static_cast<float>(static_cast<uint32_t>(i) * 7919u + 1u));
        }
        rhi::Buffer pb, lb;
        uint64_t po, lo;
        if (!post_->uploadParams(in.frameIndex, &p, sizeof(p), pb, po) || !post_->uploadParams(in.frameIndex, &lg, sizeof(lg), lb, lo)) continue;

        // ---- set 1
        rhi::ResourceSet set = {};
        while (!set) {
            if (f.pool == f.pools.size()) {
                const rhi::PoolSize sizes[] = {{rhi::ResourceType::UniformBuffer, kSetsPerPool * 2},
                                               {rhi::ResourceType::SampledTexture, kSetsPerPool},
                                               {rhi::ResourceType::CombinedTextureSampler, kSetsPerPool * 4}};
                const rhi::ResourceSetPool pool = ctx_->createSetPool(kSetsPerPool, sizes);
                if (!pool) break;
                f.pools.push_back(pool);
                if (!(set = ctx_->allocateSet(pool, setLayout_))) break;
            } else if (!(set = ctx_->allocateSet(f.pools[f.pool], setLayout_))) {
                ++f.pool;
            }
        }
        if (!set) continue;
        using rhi::ResourceType;
        const rhi::ResourceWrite w[7] = {
            rhi::bufferWrite(0, ResourceType::UniformBuffer, pb, po, sizeof(ParamsGpu)),
            rhi::textureWrite(1, ResourceType::SampledTexture, g->heights.view),
            rhi::textureWrite(2, ResourceType::CombinedTextureSampler, g->derived.view),
            rhi::textureWrite(3, ResourceType::CombinedTextureSampler, g->paint.view ? g->paint.view : whiteArray_.view),
            rhi::textureWrite(4, ResourceType::CombinedTextureSampler, gm->albedo.view ? gm->albedo.view : whiteArray_.view),
            rhi::textureWrite(5, ResourceType::CombinedTextureSampler, gm->normal.view ? gm->normal.view : whiteArray_.view),
            rhi::bufferWrite(6, ResourceType::UniformBuffer, lb, lo, sizeof(LayersGpu)),
        };
        ctx_->updateSet(set, w);
        draw.set = set;
        draw.firstBatch = static_cast<uint32_t>(batches_.size());
        for (uint32_t k = 0; k < 5; ++k) {
            const uint32_t count = draw.camera.count[k];
            if (count == 0) continue;
            const auto batch = static_cast<uint32_t>(batches_.size());
            batches_.push_back({static_cast<uint32_t>(parts_.size()), count, k == 0 ? quarterIndices_ * 4 : quarterIndices_, k == 0 ? 0 : (k - 1) * quarterIndices_, 0});
            for (const PatchBounds& b : bounds[k]) {
                const Vec3 edge = Vec3{1.0f, 0.0f, 1.0f} * edgeReach(b.min, b.max, in.camera);
                parts_.push_back({b.min - edge, b.max + edge, batch});
            }
            const auto first = instances_.begin() + draw.camera.first[k];
            partInstances_.insert(partInstances_.end(), first, first + count);
        }
        draws_.push_back(std::move(draw));
        ++stats_.terrains;
        stats_.patches += cameraPatches;
    }

    // ---- instances of every view this frame
    if (!instances_.empty()) {
        const uint64_t bytes = instances_.size() * sizeof(Patch);
        uint64_t base = (f.instancesUsed + 15) & ~uint64_t{15};
        if (base + bytes > f.instances.size) {
            // a new buffer: what earlier renders of this frame recorded keeps the old one until the GPU is done
            const uint64_t size = std::max<uint64_t>((base + bytes) * 2, 64u << 10);
            destroyBuffer(f.instances);
            if (!createBuffer(f.instances, "Terrain: instances", size, rhi::buffer_usage::Vertex, true)) {
                draws_.clear();
                return false;
            }
            base = 0;
        }
        std::memcpy(static_cast<uint8_t*>(f.instances.mapped) + base, instances_.data(), bytes);
        ctx_->flush(f.instances.buffer, base, bytes);
        f.instancesUsed = base + bytes;
        instanceBase_ = base;
    }

    if (culling_ && !parts_.empty()) culled_ = culling_->add(batches_, parts_, partInstances_.data(), sizeof(Patch));

    // ---- what brushes changed and what comes closer, before anything draws terrains
    if (!uploads_.empty()) {
        RGGroup group(*in.graph, "Terrain");
        in.graph->addPass("Terrain Upload", RGPassType::Custom, [&](RGBuilder& b) -> RGExecute {
            b.sideEffects();  // writes images the graph does not track
            std::vector<Upload> uploads = uploads_;
            return [uploads](RGContext& c) {
                std::vector<rhi::TextureBarrier> barriers;
                for (const Upload& u : uploads)
                    barriers.push_back(imageBarrier(u.image, u.fresh ? rhi::Layout::Undefined : rhi::Layout::ShaderReadOnly, rhi::Layout::TransferDst, 1, u.layers, true));
                                c.cmd.barrier(std::span<const rhi::TextureBarrier>(barriers.data(), static_cast<uint32_t>(barriers.size())), {}, {});
                uint32_t index = 0;
                for (const Upload& u : uploads) {
                    rhi::ScopedLabel label(c.cmd, "Terrain change", index++, 0u);
                    c.cmd.copyBufferToTexture(u.from, u.image, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(u.copies.data(), u.copies.size()));
                }
                barriers.clear();
                for (const Upload& u : uploads)
                    barriers.push_back(imageBarrier(u.image, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, 1, u.layers, false));
                c.cmd.barrier(barriers);
            };
        });
    }

    // ---- forget what was not seen for a while
    for (auto it = data_.begin(); it != data_.end();) {
        bool any = false;
        for (std::unique_ptr<GpuData>& g : it->second.copies) {
            if (!g) continue;
            if (frameNumber > g->lastUsed + 600) {
                destroyImages(*g);
                g.reset();
                continue;
            }
            // the images stay for when the camera turns back; how long the data stays is up to the memory limit
            if (frameNumber > g->lastUsed + 2) g->data.reset();
            any = true;
            ++stats_.copies;
            stats_.gpuBytes += g->bytes();
        }
        it = any ? std::next(it) : data_.erase(it);
    }
    for (auto it = materials_.begin(); it != materials_.end();) {
        if (frameNumber > it->second->lastUsed + 600) {
            destroyImage(it->second->albedo);
            destroyImage(it->second->normal);
            it = materials_.erase(it);
        } else {
            ++it;
        }
    }
    return !draws_.empty();
}

// ================================================================================ drawing

void TerrainRenderer::prewarm(const ExtensionPrewarm& p) {
    if (p.color != rhi::Format::Undefined) pipeline(0, p.color, p.depth, p.samples, false);
    if (p.prepass) pipeline(1, ScreenEffects::kNormalFormat, p.depth, p.samples, false);
    if (p.shadowFormat != rhi::Format::Undefined) pipeline(2, rhi::Format::Undefined, p.shadowFormat, 1, p.depthClamp);
}

rhi::Pipeline TerrainRenderer::drawPipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples) {
    const rhi::Pipeline full = pipeline(kind, color, depth, samples, false);
    if (kind != 0) return full;
    return post_->lean(lean_, full, "terrain.psTerrain",
                       [&](uint32_t without, rhi::PipelineMode mode) { return pipeline(kind, color, depth, samples, false, without, mode); });
}

rhi::Pipeline TerrainRenderer::pipeline(int kind, rhi::Format color, rhi::Format depth, uint32_t samples, bool depthClamp, uint32_t without, rhi::PipelineMode mode) {
    const uint64_t key = (uint64_t(kind) << 60) | (uint64_t(depthClamp) << 59) | (uint64_t(samples & 15) << 52) | (uint64_t(static_cast<uint32_t>(color)) << 24) |
                         static_cast<uint32_t>(depth);
    if (auto it = pipelines_.find(key); without == 0 && it != pipelines_.end()) return it->second;
    const char* psName = kind == 0 ? "psTerrain" : kind == 1 ? "psTerrainPrepass" : "psTerrainShadow";
    rhi::ShaderModule vs = post_->module("terrain.vsTerrain");
    rhi::ShaderModule ps = post_->module(std::string("terrain.") + psName, without);
    rhi::Pipeline pipeline = {};
    if (vs && ps) {
        rhi::GraphicsPipelineDesc pci;
        pci.vertex = vs;
        pci.vertexEntry = "vsTerrain";
        pci.fragment = ps;
        pci.fragmentEntry = psName;
        const rhi::VertexBufferLayout bindings[2] = {{0, 8, rhi::VertexRate::Vertex}, {1, sizeof(Patch), rhi::VertexRate::Instance}};
        const rhi::VertexAttribute attributes[2] = {{0, 0, rhi::Format::RG32Float, 0}, {1, 1, rhi::Format::RGBA32Float, 0}};
        pci.vertexBuffers = std::span<const rhi::VertexBufferLayout>(bindings, 2);
        pci.vertexAttributes = std::span<const rhi::VertexAttribute>(attributes, 2);
        pci.topology = rhi::Topology::TriangleList;
        pci.cull = rhi::CullMode::None;  // seen from below through holes and caves too
        pci.depthClamp = depthClamp;
        pci.samples = std::max(1u, samples);
        pci.depthTest = true;
        pci.depthWrite = true;
        pci.depthCompare = kind == 2 ? rhi::CompareOp::LessOrEqual : rhi::CompareOp::GreaterOrEqual;  // (the camera's depth is reversed, shadow maps are not)
        rhi::BlendState blend;
        blend.writeMask = 0xF;
        pci.blend = std::span<const rhi::BlendState>(&blend, color != rhi::Format::Undefined ? 1 : 0);
        pci.colorFormats = std::span<const rhi::Format>(color != rhi::Format::Undefined ? &color : nullptr, color != rhi::Format::Undefined ? 1 : 0);
        pci.depthFormat = depth;
        pci.layout = layout_;
        pci.mode = mode;
        if (!(pipeline = ctx_->createGraphicsPipeline(pci))) pipeline = {};
        if (!pipeline) logError("terrain: pipeline {} could not be created", psName);
    }
    if (without == 0) pipelines_[key] = pipeline;  // (a lean one: LeanForms keeps it)
    return pipeline;
}

void TerrainRenderer::bindCommon(rhi::CommandList& cmd, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, const Draw& d) {
    const uint32_t offsets[2] = {frameOffset, materialOffset};
    rhi::ResourceSet sets[2] = {frameSet, d.set};
    cmd.bindSets(rhi::BindPoint::Graphics, layout_, 0, std::span<const rhi::ResourceSet>(sets, 2), std::span<const uint32_t>(offsets, 2));
}

void TerrainRenderer::drawView(rhi::CommandList& cmd, const Draw& d, const ViewDraw& v, bool shadow) {
    (void)d;
    if (cmd.capturing()) cmd.objectTag(0, 0, {}, "terrain");
    for (uint32_t k = 0; k < 5; ++k) {
        if (!v.count[k]) continue;
        const uint32_t count = k == 0 ? quarterIndices_ * 4 : quarterIndices_;
        const uint32_t first = k == 0 ? 0 : (k - 1) * quarterIndices_;
        cmd.drawIndexed(count, v.count[k], first, 0, v.first[k]);
        if (shadow) {
            ++stats_.shadowDrawCalls;
            stats_.shadowTriangles += uint64_t{count / 3} * v.count[k];
        } else {
            ++stats_.drawCalls;
            stats_.triangles += uint64_t{count / 3} * v.count[k];
        }
    }
}

// The camera's patches: without the hidden ones when the occlusion culling took them.
void TerrainRenderer::drawCamera(RGContext& c, rhi::Pipeline p, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, bool count,
                                 bool disoccluded) {
    Frame& f = frames_[frameIndex_];
    c.cmd.bindPipeline(rhi::BindPoint::Graphics, p);
    const rhi::Buffer vb[2] = {gridVertices_.buffer, f.instances.buffer};
    const uint64_t vo[2] = {0, instanceBase_};
    c.cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(vb, 2), std::span<const uint64_t>(vo, 2));
    c.cmd.bindIndexBuffer(gridIndices_.buffer, 0, rhi::IndexType::Uint16);
    for (const Draw& d : draws_) {
        bindCommon(c.cmd, frameSet, frameOffset, materialOffset, d);
        if (c.cmd.capturing()) c.cmd.objectTag(0, 0, {}, "terrain");
        uint32_t batch = d.firstBatch;
        for (uint32_t k = 0; k < 5; ++k) {
            if (!d.camera.count[k]) continue;
            const uint32_t indices = k == 0 ? quarterIndices_ * 4 : quarterIndices_, first = k == 0 ? 0 : (k - 1) * quarterIndices_;
            if (culled_ != ExtensionCulling::kNone) culling_->draw(c.cmd, culled_, batch++, disoccluded);
            else c.cmd.drawIndexed(indices, d.camera.count[k], first, 0, d.camera.first[k]);
            if (!count) continue;
            ++stats_.drawCalls;  // (the triangles before the test: what the GPU left out is RenderStats::occludedParts)
            stats_.triangles += uint64_t{indices / 3} * d.camera.count[k];
        }
    }
}

void TerrainRenderer::drawOpaque(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (draws_.empty() || !frameSet) return;
    const rhi::Pipeline p = drawPipeline(0, c.colorFormats[0], c.depthFormat, c.samples);
    if (p) drawCamera(c, p, frameSet, frameOffset, materialOffset, true, false);
}

void TerrainRenderer::drawPrepass(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset) {
    if (draws_.empty() || !frameSet) return;
    const rhi::Pipeline p = pipeline(1, c.colorFormats[0], c.depthFormat, c.samples, false);
    if (p) drawCamera(c, p, frameSet, frameOffset, materialOffset, false, false);
}

void TerrainRenderer::drawDisoccluded(RGContext& c, rhi::ResourceSet frameSet, uint32_t frameOffset, uint32_t materialOffset, bool prepass) {
    if (draws_.empty() || !frameSet || culled_ == ExtensionCulling::kNone) return;
    const rhi::Pipeline p = drawPipeline(prepass ? 1 : 0, c.colorFormats[0], c.depthFormat, c.samples);
    if (p) drawCamera(c, p, frameSet, frameOffset, materialOffset, false, true);
}

void TerrainRenderer::drawShadows(rhi::CommandList& cmd, rhi::ResourceSet casterSet, uint32_t frameOffset, uint32_t materialOffset, int cascade,
                                  rhi::Format depth, bool depthClamp) {
    if (draws_.empty() || !casterSet || cascade < 0) return;
    const rhi::Pipeline p = pipeline(2, rhi::Format::Undefined, depth, 1, depthClamp);
    if (!p) return;
    Frame& f = frames_[frameIndex_];
    cmd.bindPipeline(rhi::BindPoint::Graphics, p);
    const rhi::Buffer vb[2] = {gridVertices_.buffer, f.instances.buffer};
    const uint64_t vo[2] = {0, instanceBase_};
    cmd.bindVertexBuffers(0, std::span<const rhi::Buffer>(vb, 2), std::span<const uint64_t>(vo, 2));
    cmd.bindIndexBuffer(gridIndices_.buffer, 0, rhi::IndexType::Uint16);
    for (const Draw& d : draws_) {
        if (!d.castShadows || static_cast<size_t>(cascade) >= d.cascades.size()) continue;
        bindCommon(cmd, casterSet, frameOffset, materialOffset, d);
        drawView(cmd, d, d.cascades[static_cast<size_t>(cascade)], true);
    }
}

}  // namespace me::render
