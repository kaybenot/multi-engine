#pragma once
// Visual effects (VFX Graph) in the Universal Render Pipeline: the GPU particles of this package, simulated
// and drawn through its renderer extension (VfxExtension.cpp, me/render/RendererExtension.h). The renderer
// knows nothing of them: this class uses its public functions (meshes and materials by handle, the frame's
// sets and items) and is called at the extension's hooks.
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
#include "me/rendering/VfxEffect.h"

namespace me::render {

class Vfx {
public:
    static constexpr uint32_t kBinStride = 32;      // uints per cluster: count + 31 light indices (VFX_BIN_STRIDE in shaders/vfx.slang; ExtensionLights)
    static constexpr uint32_t kLightBytes = 96;     // a particle light in the buffer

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
    bool init(SceneRenderer& renderer, const ExtensionInit& in, std::string* error);
    void shutdown();
    rhi::PipelineLayout pipelineLayout() const { return layout_; }

    // ---- per render()
    // Instances of this view's effects, the spawn plan of those not simulated yet this frame,
    // the materials they draw with (SceneRenderer::useMaterial). Before the frame ring is written.
    void begin(const ExtensionFrame& frame);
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

    // stats (here and below): the frame's counters the draw calls are added to (may be null)
    void drawOpaque(RGContext& c, RenderStats* stats);
    // Opaque mesh outputs with Cast Shadows into one shadow view (its FrameData at frameOffset of frameSet).
    void drawShadows(rhi::CommandList& cmd, rhi::ResourceSet frameSet, size_t frameOffset, RenderStats* stats);
    struct TransparentDraw {
        float distance2 = 0.0f;
        int32_t queue = 0;
        uint32_t instance = 0, system = 0, output = 0;
    };
    const std::vector<TransparentDraw>& transparentDraws() const { return transparent_; }
    // Inside the transparent pass; copies: what recordDepthCopy / recordColorCopy returned (may be invalid).
    void drawTransparent(RGContext& c, const TransparentDraw& draw, RGTexture depthCopy, RGTexture colorCopy, RenderStats* stats);

    // The frame set's particle lights (bindings 18, 19: ExtensionLights).
    rhi::Buffer lightBuffer() const { return lights_.buffer; }
    rhi::Buffer binBuffer() const { return bins_.buffer; }

    void invalidate(uint64_t asset);  // a compiled effect changed on disk
    void invalidateAll();
    void destroyTarget(uint32_t target);
    const Stats& stats() const { return stats_; }
    // Why an effect asset cannot be shown ("" if it can).
    std::string effectError(uint64_t asset) const;

    // The effect did not compile or load (the renderer shows the error mesh where it plays).
    bool failed(uint64_t asset) { return effectFor(asset) == nullptr; }

private:
    struct Buffer {
        rhi::Buffer buffer = {};
        void* mapped = nullptr;
        uint64_t size = 0;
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
        std::vector<rhi::Pipeline> init, update;                  // per system
        bool ready = false;  // every pipeline compiled (effects compile in the background: SkipUntilReady)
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
        uint64_t particles = 0, alive0 = 0, alive1 = 0, dead = 0, events = 0, sort = 0;  // offsets into the instance's buffer
        uint64_t particlesSize = 0, listSize = 0, eventsSize = 0, sortSize = 0;
        uint32_t sortCount = 0;          // power of two (0: no sorted output)
        rhi::ResourceSet set = {};
        rhi::ResourceSetPool setPool = {};  // the pool it came from
        // Compat tier, Position: Mesh: the simulation's copies of set, one per frame in flight, with the
        // sampled mesh's buffers at bindings 16 / 17 (written every frame: no device addresses there)
        rhi::ResourceSet meshSets[rhi::Device::kFramesInFlight] = {};
        rhi::ResourceSetPool meshPools[rhi::Device::kFramesInFlight] = {};
        std::vector<MaterialHandle> materials;  // per output
        std::vector<Batch> batches;      // this frame's spawns
        uint32_t spawnIndex = 0;         // particles spawned so far (spawn index of the next one)
        uint32_t alive = 0;              // last readback
        // trails (Output Particle Strip): the points, the slot written last, time since the last point
        uint64_t trail = 0, trailSize = 0;
        uint64_t meshInfo = 0;       // Position: Mesh: MeshInfo, written every frame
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
        float transform[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // rows of local -> world (from the anchor)
        // Its positions on the GPU count from here (me_vfx.slang: vfxAnchor), so particles are as exact
        // hundreds of kilometers from the origin as next to it. Zero for effects near the origin.
        Vec3 anchor;
        Vec3 gpuAnchor;                  // what the particles in the buffers count from
        bool anchored = false;           // false: the next simulation picks an anchor
        WorldPosition position;
        bool hasPosition = false;
        float time = 0.0f;               // effect time (s)
        double clock = -1.0;             // last simulation (steady clock)
        uint64_t lastSeen = 0, lastSim = 0;
        uint32_t restart = 0;
        bool stopped = false;
        bool started = false;
        uint32_t seed = 1;
        uint32_t frames = 0;             // simulated since it started (with the seed: the same random numbers every time)
        uint32_t frameSeed = 0;
        bool visible = false;
        float simDt = 0.0f;              // this frame's step (s)
        std::vector<vfx::EffectEvent> pending;  // events that reached a view which did not simulate
    };
    struct Readback {
        Buffer buffer;
        uint64_t frame = UINT64_MAX;
        struct Entry {
            uint64_t id;
            uint64_t offset;
            uint32_t systems;
            bool finishedSpawning;
        };
        std::vector<Entry> entries;
        bool hasLights = false;
    };

    Effect* effectFor(uint64_t asset);
    // Whether every pipeline of the effect is compiled: an effect is not simulated or drawn before
    // (MissingPipelinePolicy::SkipUntilReady, docs/design/pipeline-cache.md). Cached once true.
    bool effectReady(Effect& effect);
public:
    // The shader warm-up: loads an effect (its pipelines compile on the pipeline threads). False when it cannot be loaded.
    bool prewarm(uint64_t asset);
private:
    void destroyEffect(Effect& e);
    bool createInstance(Instance& inst, const SceneEffect& se);
    void destroyInstance(Instance& inst);
    void applyOverrides(Instance& inst, const vfx::PropertyOverrides& overrides);
    bool createBuffer(Buffer& out, const char* name, uint64_t size, rhi::BufferUsage usage, bool hostVisible);
    void destroyBuffer(Buffer& b);
    rhi::Pipeline computePipeline(const std::vector<uint32_t>& spirv, const char* entry);
    rhi::ResourceSet allocateSet(rhi::ResourceSetPool* pool = nullptr);  // pool: where it came from (to free it)
    // set: sys.set by default; vertices / indices: the sampled mesh (Compat tier, bindings 16 / 17)
    void writeSystemSet(Instance& inst, size_t system, rhi::ResourceSet set = {}, rhi::Buffer vertices = {}, rhi::Buffer indices = {});
    rhi::ResourceSet simulationSet(const System& sys, uint32_t frameIndex) const {
        return sys.meshSets[frameIndex] ? sys.meshSets[frameIndex] : sys.set;
    }
    void bindCommon(rhi::CommandList& cmd, rhi::BindPoint point, MaterialHandle material, rhi::ResourceSet inputs, rhi::ResourceSet systemSet,
                    rhi::ResourceSet frameSet = {}, size_t frameOffset = 0);
    void pushOutput(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t output);
    void drawOutputArgs(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t output);
    // moved: what brings the particles to the effect's new anchor (Update)
    void push(rhi::CommandList& cmd, const Instance& inst, uint32_t system, uint32_t list, Vec3 moved = {});
    void startInstance(Instance& inst, const SceneEffect& se);
    // Position: Mesh (vfxMeshInfo in me_vfx.slang): model -> world rows, triangles, device addresses
    // (Full) or where the mesh starts in its bound buffers: vertices[0] in floats, indices[0] (Compat).
    struct MeshInfo {
        float rows[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        uint32_t triangles = 0, pad[3] = {};
        uint32_t vertices[2] = {}, indices[2] = {};
    };
    uint64_t deviceAddress(rhi::Buffer buffer) const;
    // vertices / indices: the buffers sampled (bound on the Compat tier)
    MeshInfo meshInfo(const Instance& inst, const vfx::EffectSystem& s, rhi::Buffer* vertices, rhi::Buffer* indices) const;
    void dispatchBuiltin(rhi::CommandList& cmd, rhi::Pipeline pipeline, const Instance& inst, uint32_t system, uint32_t groups);
    rhi::ResourceSet inputSet(uint32_t frameIndex, rhi::TextureView color, rhi::TextureView depth);
    // The mesh an Output Particle Mesh draws (the cube while it is not there).
    SceneRenderer::MeshBuffers outputMesh(uint64_t asset);
    void drawOutput(RGContext& c, Instance& inst, uint32_t system, uint32_t output, rhi::ResourceSet inputs, RenderStats* stats);
    void readStats(uint32_t frameIndex);
    void simulate(rhi::CommandList& cmd);
    void viewCompute(rhi::CommandList& cmd);

    SceneRenderer* renderer_ = nullptr;
    rhi::Device* ctx_ = nullptr;
    rhi::ResourceSetLayout setLayout_ = {};
    rhi::PipelineLayout layout_ = {};
    std::vector<rhi::ResourceSetPool> pools_;
    std::shared_ptr<std::vector<rhi::ResourceSetPool>> poolsRef_;
    rhi::Pipeline reset_ = {}, begin_ = {}, eventArgs_ = {}, finalize_ = {};
    rhi::Pipeline sortKeys_ = {}, bitonic_ = {}, lightBin_ = {};
    bool createGlobalSet();
    void setLightCapacity(uint32_t lights);

    Buffer lights_, globals_, bins_, dummy_;
    uint32_t lightCapacity_ = 4096;  // particle lights per frame (QualityLevel::vfxMaxLights, a multiple of 64)
    uint32_t refusedLights_ = 0;     // a number of lights there was no memory for
    rhi::ResourceSet globalSet_ = {};
    rhi::ResourceSetPool globalSetPool_ = {};
    Image dummyColor_, dummyDepth_;
    std::unordered_map<uint32_t, Image> depthHistory_;  // per render target
    std::vector<std::unique_ptr<Effect>> effects_;
    uint64_t effectVersion_ = 0;
    std::vector<std::unique_ptr<Instance>> instances_;
    std::vector<std::unique_ptr<Instance>> parked_;  // unused, kept for the next instance of their effect
    float budgetScale_ = 1.0f;                        // spawn share over the particle budget
    uint64_t budgetFrame_ = UINT64_MAX;
    Readback readbacks_[rhi::Device::kFramesInFlight];
    size_t alignment_ = 256;
    // this render()
    const SceneView* view_ = nullptr;
    const rhi::ResourceSet* frameSet_ = nullptr;  // the camera's frame set and frame data offset (ExtensionFrame:
    const size_t* frameOffset_ = nullptr;         // filled when the frame's buffers are written, read in passes)
    uint32_t frameIndex_ = 0;
    bool compat_ = false;        // the Compat tier: no device addresses (Position: Mesh binds the buffers)
    uint32_t setBindings_ = 16;  // set 3: 16 (Full), 18 (Compat: + the sampled mesh)
    uint32_t target_ = 0;
    std::vector<Instance*> simulated_;  // simulated by this render()
    std::vector<Instance*> visible_;
    std::vector<std::pair<Instance*, uint32_t>> sorted_;  // systems sorted this view
    std::vector<std::array<uint32_t, 3>> opaque_;          // instance (index into visible_), system, output
    std::vector<TransparentDraw> transparent_;
    bool binLights_ = false;
    uint64_t lightsFrame_ = UINT64_MAX;  // the last frame whose simulation wrote particle lights
    Vec3 lightsOrigin_;                  // the render origin their positions count from (another view's: csLightBin moves them)
    bool depthCopy_ = false, colorCopy_ = false;
    rhi::ResourceSet viewInputs_ = {};  // set 2 of this view's transparent draws
    Stats stats_;
};

}  // namespace me::render
