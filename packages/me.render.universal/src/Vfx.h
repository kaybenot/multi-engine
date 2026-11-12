#pragma once
// Visual effects of package me.vfx (VFX Graph) in the Universal Render Pipeline.
//
// Where the work happens in a frame (clustered forward):
//
//   once per frame (the first view that shows an effect)        "VFX Simulation" (compute)
//     the CPU runs the spawn programs (rates, bursts, loops, events from game code) and records,
//     batched over every effect so the barriers do not grow with their number:
//       Reset (new systems) -> Begin -> Update (indirect) -> GPU event args -> Initialize
//       (spawn batches + GPU events, indirect) -> Finalize (the outputs' indirect draw args)
//     Update writes the frame's particle lights (Output Particle Light) into one global list.
//   per view, before the opaque objects                          "VFX Lights & Sort" (compute)
//     particle lights are binned into the view's cluster grid (the same grid as the CPU's
//     lights: me_lighting.slang reads both, so every lit material - meshes, water, particles -
//     is lit by them); outputs that blend are sorted back to front (bitonic sort).
//   opaque pass       opaque / alpha-clipped outputs, after the meshes
//   "VFX Depth"       the camera depth into a texture (soft particles; next frame's depth collisions)
//   transparent pass  blended outputs, ordered with the transparent meshes by distance
//
// Particles never go through the CPU: counts, lists and draw arguments stay on the GPU
// (indirect dispatches and draws). What the CPU learns (living particles, for statistics and
// to end one-shots) comes back through a readback a few frames late.
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/render/RenderGraph.h"
#include "me/render/SceneRenderer.h"
#include "me/vfx/VfxEffect.h"

namespace me::render {

class Vfx {
public:
    static constexpr uint32_t kBinStride = 32;      // uints per cluster: count + 31 light indices (me_lighting.slang)
    static constexpr uint32_t kMaxLights = 4096;    // particle lights per frame

    struct Stats {
        uint32_t instances = 0;   // effects drawn by the last render()
        uint32_t systems = 0;
        uint32_t particles = 0;   // living (a few frames old)
        uint32_t lights = 0;      // particle lights reported (a few frames old)
        uint32_t parked = 0;      // instances kept for reuse
        uint32_t reused = 0;      // instances that reused a parked one (since start)
        float budgetScale = 1.0f; // spawn share of far effects over the quality level's particle budget
    };

    Vfx();
    ~Vfx();
    bool init(SceneRenderer& renderer, const std::string& shaderDirectory, std::string* error);
    void shutdown();
    VkPipelineLayout pipelineLayout() const { return layout_; }

    // ---- per render()
    // Instances of this view's effects, the spawn plan of those not simulated yet this frame,
    // the materials they draw with (SceneRenderer::useMaterial). Before the frame ring is written.
    void begin(const SceneView& view, uint32_t frameIndex, uint32_t target, const Mat4& viewProj);
    bool simulates() const { return !simulated_.empty(); }
    bool binsLights() const { return binLights_; }
    bool hasTransparent() const { return !transparent_.empty(); }
    bool wantsDepthCopy() const { return depthCopy_; }
    bool wantsColorCopy() const { return colorCopy_; }

    void recordSimulation(RenderGraph& graph);
    void recordViewCompute(RenderGraph& graph);
    // The camera depth for soft particles (kept per target: next frame's depth collisions).
    RGTexture recordDepthCopy(RenderGraph& graph, RGTexture depth);
    // The camera color behind the transparent objects (distortion: Scene Color in an output).
    RGTexture recordColorCopy(RenderGraph& graph, RGTexture color);

    void drawOpaque(RGContext& c);
    // Opaque mesh outputs with Cast Shadows into one shadow view (its FrameData at frameOffset of frameSet).
    void drawShadows(VkCommandBuffer cmd, VkDescriptorSet frameSet, size_t frameOffset);
    struct TransparentDraw {
        float distance2 = 0.0f;
        int32_t queue = 0;
        uint32_t instance = 0, system = 0, output = 0;
    };
    const std::vector<TransparentDraw>& transparentDraws() const { return transparent_; }
    // Inside the transparent pass; copies: what recordDepthCopy / recordColorCopy returned (may be invalid).
    void drawTransparent(RGContext& c, const TransparentDraw& draw, RGTexture depthCopy, RGTexture colorCopy);

    // The frame set's particle lights (bindings 18, 19).
    VkBuffer lightBuffer() const { return lights_.buffer; }
    VkBuffer binBuffer() const { return bins_.buffer; }

    void invalidate(uint64_t asset);  // a compiled effect changed on disk
    void invalidateAll();
    void destroyTarget(uint32_t target);
    const Stats& stats() const { return stats_; }
    // Why an effect asset cannot be shown ("" if it can).
    std::string effectError(uint64_t asset) const;

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    struct Image {
        SceneRenderer::Image image;
        uint32_t width = 0, height = 0;
        bool valid = false;  // holds something (SHADER_READ_ONLY_OPTIMAL)
    };
    // A compiled effect, loaded once for every instance.
    struct Effect {
        uint64_t asset = 0;
        std::shared_ptr<vfx::CompiledEffect> data;
        ShaderHandle propertyShader = 0;
        std::vector<std::vector<ShaderHandle>> outputShaders;  // [system][output]
        std::vector<VkPipeline> init, update;                  // per system
        uint64_t version = 0;
        bool ok = false;
        std::string error;
    };
    struct Batch {  // one Initialize dispatch
        uint32_t count = 0;
        uint32_t seed = 0;
        uint32_t firstIndex = 0;
        bool event = false;
        float eventPos[4] = {0, 0, 0, 0};
        float eventData[4] = {0, 0, 0, 0};
    };
    struct System {
        std::vector<vfx::Spawner> spawners;
        uint32_t readList = 0;           // the list Update reads next; the drawn list after a simulation
        uint32_t simRead = 0;            // this frame's read list (recorded)
        bool reset = true;
        VkDeviceSize particles = 0, alive0 = 0, alive1 = 0, dead = 0, events = 0, sort = 0;  // offsets into the instance's buffer
        VkDeviceSize particlesSize = 0, listSize = 0, eventsSize = 0, sortSize = 0;
        uint32_t sortCount = 0;          // power of two (0: no sorted output)
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::vector<MaterialHandle> materials;  // per output
        std::vector<Batch> batches;      // this frame's spawns
        uint32_t spawnIndex = 0;         // particles spawned so far (spawn index of the next one)
        uint32_t alive = 0;              // last readback
        // trails (Output Particle Strip): the points, the slot written last, time since the last point
        VkDeviceSize trail = 0, trailSize = 0;
        VkDeviceSize meshInfo = 0;       // Position: Mesh: MeshInfo, written every frame
        uint32_t trailSlot = 0;
        float trailClock = 0.0f;
        float spawnCarry = 0.0f;         // fraction of a particle (spawn scaling)
    };
    struct Instance {
        uint64_t id = 0;
        uint64_t asset = 0;
        uint32_t entity = 0;             // SceneEffect::entity
        Effect* effect = nullptr;
        uint64_t effectVersion = 0;
        Buffer buffer;
        std::vector<System> systems;
        MaterialHandle propertyMaterial = 0;
        std::string overridesKey;
        float transform[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // rows of local -> world
        Vec3 position;
        bool hasPosition = false;
        float time = 0.0f;               // effect time (s)
        double clock = -1.0;             // last simulation (steady clock)
        uint64_t lastSeen = 0, lastSim = 0;
        uint32_t restart = 0;
        bool stopped = false;
        bool started = false;
        uint32_t seed = 1;
        uint32_t frameSeed = 0;
        bool visible = false;
        float simDt = 0.0f;              // this frame's step (s)
        std::vector<vfx::EffectEvent> pending;  // events that reached a view which did not simulate
        Vec3 boundsMin, boundsMax;       // world space (this view)
    };
    struct Readback {
        Buffer buffer;
        uint64_t frame = UINT64_MAX;
        struct Entry {
            uint64_t id;
            VkDeviceSize offset;
            uint32_t systems;
            bool finishedSpawning;
        };
        std::vector<Entry> entries;
        bool hasLights = false;
    };

    Effect* effectFor(uint64_t asset);
    void destroyEffect(Effect& e);
    bool createInstance(Instance& inst, const SceneEffect& se);
    void destroyInstance(Instance& inst);
    void applyOverrides(Instance& inst, const vfx::PropertyOverrides& overrides);
    bool createBuffer(Buffer& out, VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    VkPipeline computePipeline(const std::vector<uint32_t>& spirv, const char* entry);
    VkDescriptorSet allocateSet();
    void writeSystemSet(Instance& inst, size_t system);
    void bindCommon(VkCommandBuffer cmd, VkPipelineBindPoint point, MaterialHandle material, VkDescriptorSet inputs, VkDescriptorSet systemSet,
                    VkDescriptorSet frameSet = VK_NULL_HANDLE, size_t frameOffset = 0);
    void pushOutput(VkCommandBuffer cmd, const Instance& inst, uint32_t system, uint32_t output);
    void drawOutputArgs(VkCommandBuffer cmd, const Instance& inst, uint32_t system, uint32_t output);
    void push(VkCommandBuffer cmd, const Instance& inst, uint32_t system, uint32_t list);
    void startInstance(Instance& inst, const SceneEffect& se);
    // Position: Mesh (vfxMeshInfo in me_vfx.slang): model -> world rows, triangles, device addresses.
    struct MeshInfo {
        float rows[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        uint32_t triangles = 0, pad[3] = {};
        uint32_t vertices[2] = {}, indices[2] = {};
    };
    uint64_t deviceAddress(VkBuffer buffer) const;
    MeshInfo meshInfo(const Instance& inst, const vfx::EffectSystem& s) const;
    void dispatchBuiltin(VkCommandBuffer cmd, VkPipeline pipeline, const Instance& inst, uint32_t system, uint32_t groups);
    VkDescriptorSet inputSet(uint32_t frameIndex, VkImageView color, VkImageView depth);
    void drawOutput(RGContext& c, Instance& inst, uint32_t system, uint32_t output, VkDescriptorSet inputs);
    void readStats(uint32_t frameIndex);
    void simulate(VkCommandBuffer cmd);
    void viewCompute(VkCommandBuffer cmd);

    SceneRenderer* renderer_ = nullptr;
    VulkanContext* ctx_ = nullptr;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> pools_;
    std::shared_ptr<std::vector<VkDescriptorPool>> poolsRef_;
    VkPipeline reset_ = VK_NULL_HANDLE, begin_ = VK_NULL_HANDLE, eventArgs_ = VK_NULL_HANDLE, finalize_ = VK_NULL_HANDLE;
    VkPipeline sortKeys_ = VK_NULL_HANDLE, bitonic_ = VK_NULL_HANDLE, lightBin_ = VK_NULL_HANDLE;
    Buffer lights_, globals_, bins_, dummy_;
    VkDescriptorSet globalSet_ = VK_NULL_HANDLE;
    Image dummyColor_, dummyDepth_;
    std::unordered_map<uint32_t, Image> depthHistory_;  // per render target
    std::vector<std::unique_ptr<Effect>> effects_;
    uint64_t effectVersion_ = 0;
    std::vector<std::unique_ptr<Instance>> instances_;
    std::vector<std::unique_ptr<Instance>> parked_;  // unused, kept for the next instance of their effect
    float budgetScale_ = 1.0f;                        // spawn share over the particle budget
    uint64_t budgetFrame_ = UINT64_MAX;
    Readback readbacks_[VulkanContext::kFramesInFlight];
    size_t alignment_ = 256;
    // this render()
    const SceneView* view_ = nullptr;
    uint32_t frameIndex_ = 0;
    uint32_t target_ = 0;
    std::vector<Instance*> simulated_;  // simulated by this render()
    std::vector<Instance*> visible_;
    std::vector<std::pair<Instance*, uint32_t>> sorted_;  // systems sorted this view
    std::vector<std::array<uint32_t, 3>> opaque_;          // instance (index into visible_), system, output
    std::vector<TransparentDraw> transparent_;
    bool binLights_ = false;
    uint64_t lightsFrame_ = UINT64_MAX;  // the last frame whose simulation wrote particle lights
    bool depthCopy_ = false, colorCopy_ = false;
    VkDescriptorSet viewInputs_ = VK_NULL_HANDLE;  // set 2 of this view's transparent draws
    Stats stats_;
};

}  // namespace me::render
