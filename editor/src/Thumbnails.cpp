#include "Thumbnails.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <imgui_impl_vulkan.h>
#include <nlohmann/json.hpp>

#include "me/assets/Material.h"
#include "me/assets/Mesh.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr int kPerFrame = 3;  // thumbnails made per frame (keeps scrolling smooth)

uint64_t mtimeOf(const fs::path& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return ec ? 0 : static_cast<uint64_t>(t.time_since_epoch().count());
}

uint64_t mix(uint64_t a, uint64_t b) { return a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2)); }

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace

struct Thumbnails::Source {
    bool texture = false;
    AssetId textureId = 0;
    AssetId mesh = 0;  // 0: the preview sphere (materials, shader graphs)
    AssetId material = 0;
    uint32_t tint = 0xFFFFFFFF;
    Vec3 scale{1, 1, 1};
};

Thumbnails::~Thumbnails() { shutdown(); }

bool Thumbnails::init(render::VulkanContext& context, const std::string& shaderDirectory, std::string* error) {
    ctx_ = &context;
    renderer_ = std::make_unique<render::SceneRenderer>();
    if (!renderer_->init(context, shaderDirectory, error, 256)) {
        renderer_.reset();
        return false;
    }
    renderer_->addMesh(makeSphereMesh(0.5f, 48, 24));  // handle 1: materials and shader graphs
    renderer_->ensureTarget(kTile, kTile);

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = render::SceneRenderer::kColorFormat;
    ii.extent = {kAtlas, kAtlas, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (vmaCreateImage(ctx_->allocator(), &ii, &ai, &atlas_, &atlasMemory_, nullptr) != VK_SUCCESS) {
        if (error) *error = "thumbnail atlas";
        return false;
    }
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = atlas_;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx_->device(), &vi, nullptr, &atlasView_) != VK_SUCCESS) {
        if (error) *error = "thumbnail atlas view";
        return false;
    }
    atlasSet_ = ImGui_ImplVulkan_AddTexture(atlasView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    tiles_.assign(kTilesPerRow * kTilesPerRow, 0);
    return true;
}

void Thumbnails::shutdown() {
    if (!ctx_) return;
    ctx_->waitIdle();
    if (atlasSet_) ImGui_ImplVulkan_RemoveTexture(atlasSet_);
    if (atlasView_) vkDestroyImageView(ctx_->device(), atlasView_, nullptr);
    if (atlas_) vmaDestroyImage(ctx_->allocator(), atlas_, atlasMemory_);
    atlasSet_ = VK_NULL_HANDLE;
    atlasView_ = VK_NULL_HANDLE;
    atlas_ = VK_NULL_HANDLE;
    if (renderer_) renderer_->shutdown();
    renderer_.reset();
    entries_.clear();
    queue_.clear();
    ctx_ = nullptr;
}

void Thumbnails::setAssets(const AssetDatabase* assets) {
    assets_ = assets;
    if (renderer_) {
        if (assets) {
            const AssetDatabase* db = assets;
            renderer_->setMeshLoader([db](uint64_t id, MeshData& out) { return readMesh(db->importedPath(id, ".mesh"), out); });
            renderer_->setAssetLoader(render::defaultAssetLoader(*assets));
        } else {
            renderer_->setMeshLoader({});
            renderer_->setAssetLoader({});
        }
    }
    invalidateAll();
}

bool Thumbnails::supports(AssetType type) {
    return type == AssetType::Model || type == AssetType::Material || type == AssetType::ShaderGraph || type == AssetType::Prefab ||
           type == AssetType::Texture;
}

void Thumbnails::invalidate(AssetId id) {
    // materials, graphs and prefabs depend on other assets: re-check them all (cheap: stamps)
    for (auto& [asset, e] : entries_)
        if (asset == id || !assets_ || !assets_->find(asset) || assets_->find(asset)->type != AssetType::Texture) {
            e.checked = 0;
            e.failed = false;
        }
    if (auto it = entries_.find(id); it != entries_.end()) it->second.stamp = 0;  // remake even if the files look the same
    if (renderer_) renderer_->invalidateAsset(id);
}

void Thumbnails::invalidateAll() {
    for (auto& [asset, e] : entries_) {
        e.ready = false;
        e.queued = false;
        e.failed = false;
    }
    entries_.clear();
    queue_.clear();
    std::fill(tiles_.begin(), tiles_.end(), 0);
    if (renderer_) renderer_->invalidateAllAssets();
}

// ------------------------------------------------------------------------------------ sources

bool Thumbnails::sourceOf(const AssetInfo& asset, Source& out) const {
    out = Source{};
    switch (asset.type) {
        case AssetType::Model: out.mesh = asset.id; return true;
        case AssetType::Material:
        case AssetType::ShaderGraph: out.material = asset.id; return true;
        case AssetType::Texture:
            out.texture = true;
            out.textureId = asset.id;
            return true;
        case AssetType::Prefab: {
            // the prefab's Model: its mesh, material, tint and scale
            json data;
            if (!scene::readJson(asset.path, data)) return false;
            const json& entity = data.contains("entities") && data["entities"].is_array() && !data["entities"].empty() ? data["entities"][0] : data;
            if (!entity.contains("components") || !entity["components"].is_object()) return false;
            const json& components = entity["components"];
            auto model = components.find(kModelName);
            if (model == components.end() || !model->is_object()) return false;
            auto id = [&](const char* key) -> AssetId {
                auto it = model->find(key);
                return it != model->end() && it->is_string() ? AssetDatabase::idFromString(it->get<std::string>()) : 0;
            };
            out.mesh = id("mesh");
            out.material = id("material");
            if (auto t = model->find("tint"); t != model->end() && t->is_number_unsigned()) out.tint = t->get<uint32_t>();
            if (auto tr = components.find(kTransformName); tr != components.end() && tr->is_object())
                if (auto s = tr->find("scale"); s != tr->end() && s->is_array() && s->size() == 3)
                    out.scale = {(*s)[0].get<float>(), (*s)[1].get<float>(), (*s)[2].get<float>()};
            return true;
        }
        default: return false;
    }
}

// Changes when anything the picture is made from changes on disk.
uint64_t Thumbnails::stampOf(const AssetInfo& asset) const {
    uint64_t s = mtimeOf(asset.path);
    switch (asset.type) {
        case AssetType::Model: s = mix(s, mtimeOf(assets_->importedPath(asset.id, ".mesh"))); break;
        case AssetType::Texture: s = mix(s, mtimeOf(assets_->importedPath(asset.id, ".tex"))); break;
        case AssetType::ShaderGraph: s = mix(s, mtimeOf(assets_->importedPath(asset.id, ".shader"))); break;
        case AssetType::Material:
        case AssetType::Prefab: {
            Source src;
            if (!sourceOf(asset, src)) break;
            if (src.mesh) s = mix(s, mtimeOf(assets_->importedPath(src.mesh, ".mesh")));
            AssetId material = asset.type == AssetType::Material ? asset.id : src.material;
            if (material && material != asset.id) s = mix(s, mtimeOf(assets_->find(material) ? assets_->find(material)->path : fs::path()));
            MaterialFile m;
            if (const AssetInfo* info = material ? assets_->find(material) : nullptr) {
                if (info->type == AssetType::ShaderGraph) m.shader = info->id;
                else readMaterialFile(info->path, m);
            }
            if (m.shader) s = mix(s, mtimeOf(assets_->importedPath(m.shader, ".shader")));
            for (const auto& [name, texture] : m.textures)
                if (texture) s = mix(s, mtimeOf(assets_->importedPath(texture, ".tex")));
            break;
        }
        default: break;
    }
    return s;
}

// ------------------------------------------------------------------------------------ get

bool Thumbnails::get(const AssetInfo& asset, ImTextureRef& texture, ImVec2& uv0, ImVec2& uv1) {
    if (!renderer_ || !assets_ || !supports(asset.type)) return false;
    Entry& e = entries_[asset.id];
    e.lastUsed = frame_;
    const double t = now();
    if ((e.ready || e.failed) && t - e.checked > 1.0) {  // still up to date?
        e.checked = t + static_cast<double>(asset.id % 7) * 0.05;  // spread the checks over frames
        if (stampOf(asset) != e.stamp) e.ready = e.failed = false;
    }
    if (!e.ready && !e.queued && !e.failed) {
        e.queued = true;
        queue_.push_back(asset.id);
    }
    if (e.tile < 0 || (!e.ready && e.stamp == 0)) return false;  // never made yet
    // (an outdated picture stays visible until the new one is made)
    const float u = static_cast<float>(e.tile % static_cast<int>(kTilesPerRow)) / kTilesPerRow;
    const float v = static_cast<float>(e.tile / static_cast<int>(kTilesPerRow)) / kTilesPerRow;
    texture = ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uint64_t>(atlasSet_)));
    uv0 = ImVec2(u, v);
    uv1 = ImVec2(u + 1.0f / kTilesPerRow, v + 1.0f / kTilesPerRow);
    return true;
}

int Thumbnails::allocateTile(AssetId forAsset) {
    // a free tile, else the least recently shown one
    int best = -1;
    uint64_t oldest = UINT64_MAX;
    for (size_t i = 0; i < tiles_.size(); ++i) {
        if (!tiles_[i]) {
            best = static_cast<int>(i);
            break;
        }
        auto it = entries_.find(tiles_[i]);
        const uint64_t used = it != entries_.end() ? it->second.lastUsed : 0;
        if (used < oldest && used + 2 < frame_) {  // never one shown right now
            oldest = used;
            best = static_cast<int>(i);
        }
    }
    if (best < 0) return -1;
    if (AssetId previous = tiles_[static_cast<size_t>(best)]; previous && previous != forAsset) {
        auto it = entries_.find(previous);
        if (it != entries_.end()) {
            it->second.tile = -1;
            it->second.ready = false;
            it->second.stamp = 0;
        }
    }
    tiles_[static_cast<size_t>(best)] = forAsset;
    return best;
}

// ------------------------------------------------------------------------------------ render

void Thumbnails::prepareAtlas(VkCommandBuffer cmd) {
    if (atlasReady_) return;
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkClearColorValue clear{};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, atlas_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    atlasReady_ = true;
}

void Thumbnails::render(VkCommandBuffer cmd, uint32_t frameIndex) {
    ++frame_;
    if (!renderer_ || !assets_ || queue_.empty()) return;
    prepareAtlas(cmd);
    int made = 0;
    while (!queue_.empty() && made < kPerFrame) {
        const AssetId id = queue_.front();
        queue_.erase(queue_.begin());
        auto it = entries_.find(id);
        if (it == entries_.end()) continue;
        Entry& e = it->second;
        e.queued = false;
        const AssetInfo* info = assets_->find(id);
        Source source;
        if (!info || e.lastUsed + 2 < frame_ || !sourceOf(*info, source)) {  // gone, scrolled away, or nothing to draw
            if (info && e.lastUsed + 2 >= frame_) e.failed = true;
            continue;
        }
        const uint64_t stamp = stampOf(*info);
        if (e.stamp != 0 && e.stamp != stamp) {  // the files changed since the last picture: reload them
            renderer_->invalidateAsset(id);
            if (source.mesh) renderer_->invalidateAsset(source.mesh);
            if (source.material) renderer_->invalidateAsset(source.material);
        }
        if (e.tile < 0) e.tile = allocateTile(id);
        if (e.tile < 0) {  // every tile is on screen: try again later
            e.queued = true;
            queue_.push_back(id);
            break;
        }
        const bool ok = source.texture ? renderTexture(cmd, source.textureId, e.tile) : renderModel(cmd, frameIndex, source, e.tile);
        e.ready = ok;
        e.failed = !ok;
        e.stamp = stamp;
        e.checked = now();
        ++made;
    }
}

bool Thumbnails::renderModel(VkCommandBuffer cmd, uint32_t frameIndex, const Source& source, int tile) {
    render::DrawItem item;
    item.mesh = source.mesh ? renderer_->meshFor(source.mesh) : 1;  // 1: sphere
    if (source.mesh && item.mesh == 0) return false;                  // not imported (yet)
    item.material = source.material ? renderer_->materialFor(source.material) : 0;
    render::SceneInstance& in = item.instance;
    for (int i = 0; i < 4; ++i) in.color[i] = static_cast<float>((source.tint >> (i * 8)) & 255) / 255.0f;
    in.scale[0] = source.scale.x;
    in.scale[1] = source.scale.y;
    in.scale[2] = source.scale.z;

    // frame the (scaled) bounds: a camera from the front-right, slightly above
    Vec3 mn, mx;
    renderer_->meshBounds(item.mesh, mn, mx);
    mn = {mn.x * source.scale.x, mn.y * source.scale.y, mn.z * source.scale.z};
    mx = {mx.x * source.scale.x, mx.y * source.scale.y, mx.z * source.scale.z};
    const Vec3 center = (mn + mx) * 0.5f;
    // a sphere fills its tile; other meshes are framed by their bounding box's diagonal
    const float radius = source.mesh ? std::max(0.01f, std::sqrt(lengthSq(mx - mn)) * 0.5f) : 0.53f;
    const float fov = 0.6f;
    const float distance = radius / std::sin(fov * 0.5f) * 1.02f;
    const float yaw = 0.65f, pitch = 0.42f;
    const Vec3 dir{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const Vec3 eye = center + dir * distance;
    render::SceneView view;
    view.view = render::lookAt(eye, center, {0, 1, 0});
    view.nearPlane = std::max(0.001f, distance - radius * 1.5f);
    view.farPlane = distance + radius * 2.0f;
    view.projection = render::perspective(fov, 1.0f, view.nearPlane, view.farPlane);
    view.cameraPosition = eye;
    view.fovY = fov;
    view.drawGrid = false;
    view.clearColor[0] = 0.17f;
    view.clearColor[1] = 0.18f;
    view.clearColor[2] = 0.2f;
    view.clearColor[3] = 1.0f;
    view.lighting.sunDirection = render::normalize(Vec3{0.5f, 0.9f, 0.6f});
    std::vector<render::DrawItem> items;  // the model's parts with their imported materials (unless one is given)
    const std::vector<SubMesh>& parts = renderer_->submeshes(item.mesh);
    if (parts.empty() || source.material) {
        items.push_back(item);
    } else {
        for (const SubMesh& part : parts) {
            render::DrawItem p = item;
            p.firstIndex = part.firstIndex;
            p.indexCount = part.indexCount;
            p.material = part.material ? renderer_->materialFor(part.material) : 0;
            items.push_back(p);
        }
    }
    renderer_->render(cmd, frameIndex, view, items);
    copyTargetToTile(cmd, tile);
    return true;
}

void Thumbnails::copyTargetToTile(VkCommandBuffer cmd, int tile) {
    VkImage target = renderer_->colorImage();
    render::VulkanContext::imageBarrier(cmd, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstOffset = {static_cast<int32_t>((tile % kTilesPerRow) * kTile), static_cast<int32_t>((tile / kTilesPerRow) * kTile), 0};
    copy.extent = {kTile, kTile, 1};
    vkCmdCopyImage(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, atlas_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    // back to what the renderer expects after render() (its next render() starts from UNDEFINED)
    render::VulkanContext::imageBarrier(cmd, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0,
                                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0);
}

// Textures: the mip closest to the tile size, fitted into the tile on the CPU, then uploaded.
bool Thumbnails::renderTexture(VkCommandBuffer cmd, AssetId texture, int tile) {
    TextureData data;
    if (!readTexture(assets_->importedPath(texture, ".tex"), data) || data.mips.empty() || !data.width || !data.height) return false;
    size_t level = 0;
    uint32_t w = data.width, h = data.height;
    while (level + 1 < data.mips.size() && std::max(w, h) / 2 >= kTile) {
        ++level;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    const std::vector<uint8_t>& src = data.mips[level];
    if (src.size() < static_cast<size_t>(w) * h * 4) return false;
    // fit (keep the aspect ratio) on a checkerboard, so transparency is visible
    std::vector<uint8_t> pixels(kTile * kTile * 4);
    const float scale = static_cast<float>(kTile) / static_cast<float>(std::max(w, h));
    const float dw = static_cast<float>(w) * scale, dh = static_cast<float>(h) * scale;
    const float ox = (kTile - dw) * 0.5f, oy = (kTile - dh) * 0.5f;
    for (uint32_t y = 0; y < kTile; ++y)
        for (uint32_t x = 0; x < kTile; ++x) {
            uint8_t* out = &pixels[(y * kTile + x) * 4];
            const uint8_t checker = ((x / 8) + (y / 8)) % 2 ? 70 : 50;
            const float fx = (static_cast<float>(x) + 0.5f - ox) / scale, fy = (static_cast<float>(y) + 0.5f - oy) / scale;
            if (fx < 0 || fy < 0 || fx >= static_cast<float>(w) || fy >= static_cast<float>(h)) {
                out[0] = out[1] = out[2] = 43;
                out[3] = 255;
                continue;
            }
            const uint8_t* p = &src[(static_cast<size_t>(fy) * w + static_cast<size_t>(fx)) * 4];
            const float a = p[3] / 255.0f;
            for (int c = 0; c < 3; ++c) out[c] = static_cast<uint8_t>(p[c] * a + checker * (1.0f - a) + 0.5f);
            out[3] = 255;
        }

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = pixels.size();
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = VK_NULL_HANDLE;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx_->allocator(), &bi, &ai, &buffer, &memory, &info) != VK_SUCCESS) return false;
    std::memcpy(info.pMappedData, pixels.data(), pixels.size());
    vmaFlushAllocation(ctx_->allocator(), memory, 0, pixels.size());
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {static_cast<int32_t>((tile % kTilesPerRow) * kTile), static_cast<int32_t>((tile / kTilesPerRow) * kTile), 0};
    copy.imageExtent = {kTile, kTile, 1};
    vkCmdCopyBufferToImage(cmd, buffer, atlas_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    render::VulkanContext::imageBarrier(cmd, atlas_, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    VmaAllocator allocator = ctx_->allocator();
    ctx_->defer([allocator, buffer, memory] { vmaDestroyBuffer(allocator, buffer, memory); });  // after this frame's commands ran
    return true;
}

}  // namespace me::editor
