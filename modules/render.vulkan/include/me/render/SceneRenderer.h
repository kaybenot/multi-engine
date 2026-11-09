#pragma once
// Draws a world into an offscreen color+depth target (the editor shows it as a texture; the
// game client will present it).
//
// Input is a flat list of DrawItems (mesh + per-instance data) extracted from a World each
// frame. Items are sorted by mesh and drawn with one instanced draw call per mesh. Meshes are
// loaded on first use through a loader callback (the editor reads imported .mesh files).
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/render/Math.h"
#include "me/render/VulkanContext.h"

namespace me::render {

struct SceneInstance {
    float position[3];
    float yaw;
    float scale[3];
    float pitch;
    float color[4];  // multiplied with vertex colors
    float roll;
    float highlight;  // 0..1, selection glow
    float pad[2];
};
static_assert(sizeof(SceneInstance) == 64);

using MeshHandle = uint32_t;  // 0 = built-in cube

struct DrawItem {
    MeshHandle mesh = 0;
    SceneInstance instance{};
};

// One draw call of the last frame (frame debugger).
struct DrawCallInfo {
    MeshHandle mesh = 0;
    uint64_t asset = 0;          // asset id of the mesh (0 = built-in cube)
    uint32_t instances = 0;
    uint32_t indices = 0;        // per instance
    uint32_t firstInstance = 0;  // into the sorted instance list
    bool grid = false;           // the editor grid, not a mesh
};

// What the last render() did. Always collected (cheap); used by the profiler and the frame
// debugger.
struct RenderStats {
    uint32_t drawCalls = 0;
    uint32_t instances = 0;
    uint64_t triangles = 0;
    float gpuMs = -1.0f;         // GPU time of the scene pass, a few frames old (-1 = unknown)
    std::vector<DrawCallInfo> calls;
};

struct SceneView {
    Mat4 viewProj;
    Vec3 cameraPosition;
    float gridExtent = 400.0f;
    bool drawGrid = true;
    float clearColor[4] = {0.11f, 0.12f, 0.14f, 1.0f};
};

class SceneRenderer {
public:
    static constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
    static constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;

    // Loads mesh data for an asset id (e.g. from Library/Imported/<id>.mesh). Return false if missing.
    using MeshLoader = std::function<bool(uint64_t assetId, MeshData& out)>;

    bool init(VulkanContext& context, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    void setMeshLoader(MeshLoader loader) { loader_ = std::move(loader); }

    // GPU mesh for an asset (loaded on first use; the cube if the asset has no mesh).
    MeshHandle meshFor(uint64_t assetId);
    // Drop a cached mesh (after re-import) so the next meshFor() loads it again.
    void invalidateMesh(uint64_t assetId);
    void invalidateAllMeshes();
    // Local-space bounds of a mesh (for picking / framing).
    void meshBounds(MeshHandle mesh, Vec3& min, Vec3& max) const;

    // (Re)creates the target if the size changed. Returns true when it was recreated — the
    // previous image view stays valid until the GPU is done with it (deferred destruction).
    bool ensureTarget(uint32_t width, uint32_t height);

    // Records drawing into `cmd`. Afterwards the color image is in SHADER_READ_ONLY_OPTIMAL.
    void render(VkCommandBuffer cmd, uint32_t frameIndex, const SceneView& view, std::span<const DrawItem> items);

    // Frame debugger: draw only the first `limit` draw calls (-1 = all).
    void setDrawLimit(int limit) { drawLimit_ = limit; }
    int drawLimit() const { return drawLimit_; }
    const RenderStats& stats() const { return stats_; }

    VkImageView colorView() const { return color_.view; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }

private:
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
    };
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        size_t capacity = 0;  // bytes
    };
    struct GpuMesh {
        Buffer vertices;
        Buffer indices;
        uint32_t indexCount = 0;
        uint64_t asset = 0;
        Vec3 boundsMin, boundsMax;
    };

    bool createImage(Image& out, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    void destroyImageLater(Image& image);
    void destroyBufferLater(Buffer& buffer);
    bool createBuffer(Buffer& out, size_t bytes, VkBufferUsageFlags usage, bool hostVisible);
    MeshHandle upload(const MeshData& mesh);
    VkPipeline createPipeline(VkShaderModule vs, VkShaderModule ps, bool meshes, bool blend, bool depthWrite);
    void ensureInstanceCapacity(uint32_t frameIndex, size_t count);

    VulkanContext* ctx_ = nullptr;
    MeshLoader loader_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline meshPipeline_ = VK_NULL_HANDLE;
    VkPipeline gridPipeline_ = VK_NULL_HANDLE;
    Image color_;
    Image depth_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    Buffer instances_[VulkanContext::kFramesInFlight];
    std::vector<GpuMesh> meshes_;                        // index = MeshHandle (0 = cube)
    std::unordered_map<uint64_t, MeshHandle> byAsset_;   // asset id -> handle (0 when missing)
    std::vector<DrawItem> sorted_;
    std::vector<SceneInstance> packed_;
    RenderStats stats_;
    int drawLimit_ = -1;
    // GPU timing: two timestamps per frame in flight
    VkQueryPool timestamps_ = VK_NULL_HANDLE;
    bool timestampsWritten_[VulkanContext::kFramesInFlight] = {};
    float timestampPeriodNs_ = 0.0f;
};

}  // namespace me::render
