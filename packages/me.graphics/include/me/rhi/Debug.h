#pragma once
// What the RHI knows about its objects for debugging tools (Frame Debugger, profiler, external
// graphics debuggers): names, descriptions, shader reflection, the contents of resource sets.
//
// Every backend gets this for free: rhi::Device's create / destroy calls are non-virtual wrappers
// that record the object here and then call the backend (docs/design/profiler-frame-debugger.md,
// §5.3). Nothing here runs per draw. Names come from the descriptions (TextureDesc::name, ...):
//
//   rhi::TextureDesc d;
//   d.name = "Shadow Atlas";                       // shown in the Frame Debugger, passed to the driver
//   d.visualize = rhi::VisualizeHint::TileAtlas;   // how the Frame Debugger shows it
//   rhi::Texture atlas = device.createTexture(d);
//   device.debug().name(atlas);                    // "Shadow Atlas"
//
// Resource sets: the writes of sets from persistent (freeable) pools are always kept; the writes of
// sets from per-frame pools only while set tracking is on (a frame capture), so that frames
// without a capture pay nothing for it.
//
// Identity: a handle's value may come back for a new object once the old one is destroyed (Vulkan
// handles and backend records are reused by drivers and allocators). Every record therefore has a
// serial number (64-bit, increasing, never reused): tools that keep handles across frames (frame
// captures, texture previews) keep the serial too and check alive(type, handle, serial), which is
// false for a newer object that got the same handle. Serials cost one increment when an object is
// created, nothing per frame.
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::rhi {

// ============================================================================== shader reflection

enum class ScalarType : uint8_t { Unknown, Float, Half, Int, Uint, Bool };

/// A member of a uniform / storage / push constant block (or the block itself): name, place and
/// type, read from SPIR-V (OpName, OpMemberName, Offset, ArrayStride, MatrixStride).
struct ReflectedField {
    std::string name;
    uint32_t offset = 0;      ///< bytes from the start of the block
    uint32_t size = 0;        ///< bytes (arrays: the whole array)
    ScalarType scalar = ScalarType::Unknown;  ///< Unknown for structs
    uint8_t components = 1;   ///< vector size (1 = scalar)
    uint8_t columns = 1;      ///< matrices: column count (components = rows)
    uint32_t matrixStride = 0;
    uint32_t arrayCount = 0;  ///< 0 = not an array; UINT32_MAX = runtime array (storage buffers)
    uint32_t arrayStride = 0;
    std::vector<ReflectedField> members;  ///< structs
};

enum class BindingKind : uint8_t { Unknown, UniformBuffer, StorageBuffer, SampledTexture, StorageTexture, Sampler, CombinedTextureSampler, AccelerationStructure };
const char* bindingKindName(BindingKind kind);

struct ReflectedBinding {
    uint32_t set = 0, binding = 0;
    uint32_t count = 1;
    BindingKind kind = BindingKind::Unknown;
    std::string name;
    ReflectedField block;  ///< buffers: the layout of their contents
    bool readOnly = false;  ///< storage buffers / images the shader never writes (NonWritable)
};

struct ShaderReflection {
    std::vector<ReflectedBinding> bindings;
    bool hasPushConstants = false;
    ReflectedField pushConstants;
    std::vector<std::string> entryPoints;
    bool valid = false;  ///< false: not SPIR-V / WGSL that could be read
};

/// Reads bindings, block layouts and names from SPIR-V words (any version). False on malformed code.
bool reflectSpirv(std::span<const uint32_t> words, ShaderReflection& out);
/// Reads the bindings (@group / @binding, names, kinds) of WGSL text. Block layouts are not read.
bool reflectWgsl(std::string_view wgsl, ShaderReflection& out);
/// The value of a field in `data` (the block's bytes) as text: "1.5", "(1, 2, 3)", "[4 x float4]".
std::string formatField(const ReflectedField& field, std::span<const uint8_t> data);

// ============================================================================== object records

enum class ObjectType : uint8_t { Buffer, Texture, TextureView, Sampler, Shader, SetLayout, PipelineLayout, Pipeline, SetPool, ResourceSet, QueryPool, AccelerationStructure };
const char* objectTypeName(ObjectType type);

/// A graphics pipeline's fixed state (GraphicsPipelineDesc without the spans).
struct GraphicsState {
    Topology topology = Topology::TriangleList;
    PolygonMode polygonMode = PolygonMode::Fill;
    CullMode cull = CullMode::None;
    FrontFace frontFace = FrontFace::CounterClockwise;
    bool depthClamp = false, depthBias = false;
    float depthBiasConstant = 0.0f, depthBiasSlope = 0.0f, depthBiasClamp = 0.0f;
    bool depthTest = false, depthWrite = false;
    CompareOp depthCompare = CompareOp::LessOrEqual;
    uint32_t samples = 1;
    std::vector<Format> colorFormats;
    std::vector<BlendState> blend;
    Format depthFormat = Format::Undefined;
    std::vector<VertexBufferLayout> vertexBuffers;
    std::vector<VertexAttribute> vertexAttributes;
};

struct TextureInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    TextureDesc desc;  ///< desc.name is not kept (see `name`)
    std::string createdAt;  ///< file:line of the call that created it
};
struct BufferInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    BufferDesc desc;
    std::string createdAt;
};
struct ViewInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    Texture texture;
    ViewDesc desc;
};
struct ShaderInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    ShaderReflection reflection;
};
struct SetLayoutInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    std::vector<ResourceBinding> bindings;
};
struct PipelineLayoutInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    std::vector<ResourceSetLayout> sets;
    std::vector<PushConstantRange> pushConstants;
};
struct PipelineInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    std::string name;
    BindPoint point = BindPoint::Graphics;
    PipelineLayout layout;
    ShaderModule vertex, fragment, compute;
    std::string vertexEntry, fragmentEntry, computeEntry;
    GraphicsState graphics;  ///< graphics pipelines
    uint64_t asset = 0;      ///< Shader Graph / VFX Graph asset, 0 = engine shaders
    /// The shaders as they were when the pipeline was made (modules are destroyed right after).
    ShaderInfo vertexShader, fragmentShader, computeShader;
    std::string createdAt;
    /// How it was made (docs/design/pipeline-cache.md): its key, the device frame, the compile time on the
    /// frame's thread (< 0: compiled in the background), the device's phase then.
    uint64_t key = 0;
    uint64_t createdFrame = 0;
    double compileMs = -1.0;
    PipelinePhase phase = PipelinePhase::Loading;
};
struct SetInfo {
    uint64_t serial = 0;  ///< the object's identity (DebugRegistry: never reused)
    ResourceSetLayout layout;
    ResourceSetPool pool;
    bool persistent = false;  ///< from a freeable pool (kept until freed), else per frame
    uint32_t tableSize = 0;   ///< > 0: a resource table (Device::createTable); elements without a view were never written
    std::vector<ResourceWrite> writes;  ///< the latest write of each (binding, element)
};

/// The debugging records of one device. Thread-safe (objects may be created on loader threads).
class DebugRegistry {
public:
    // ---- recording (rhi::Device's wrappers)
    void addBuffer(Buffer b, const BufferDesc& desc, const std::source_location& where);
    void addTexture(Texture t, const TextureDesc& desc, const std::source_location& where);
    void addView(TextureView v, Texture t, const ViewDesc& desc);
    void addShader(ShaderModule m, const ShaderCode& code, const char* name);
    void addSetLayout(ResourceSetLayout l, std::span<const ResourceBinding> bindings, const char* name);
    void addPipelineLayout(PipelineLayout l, const PipelineLayoutDesc& desc);
    void addGraphicsPipeline(Pipeline p, const GraphicsPipelineDesc& desc, const std::source_location& where);
    void addComputePipeline(Pipeline p, const ComputePipelineDesc& desc, const std::source_location& where);
    /// How a pipeline just added was made (Device's wrappers).
    void notePipelineCreation(Pipeline p, uint64_t key, uint64_t frame, double compileMs, PipelinePhase phase);
    void addSetPool(ResourceSetPool pool, bool freeable);
    void addSet(ResourceSet set, ResourceSetPool pool, ResourceSetLayout layout);
    void addTable(ResourceSet set, ResourceSetLayout layout, uint32_t size);
    void writeSet(ResourceSet set, std::span<const ResourceWrite> writes);
    void resetPool(ResourceSetPool pool);
    void remove(ObjectType type, uint64_t handle);

    /// Records the writes of per-frame sets too (frame captures). Persistent sets are always recorded.
    void setTrackFrameSets(bool on);
    bool trackFrameSets() const { return trackFrameSets_.load(std::memory_order_relaxed); }
    /// Whether sets from this pool are recorded now (lock-free: rhi::Device asks before every
    /// allocation, so frames without a capture skip the registry for per-frame pools).
    bool recordsPool(ResourceSetPool pool) const {
        if (trackFrameSets()) return true;
        for (const std::atomic<uint64_t>& p : freeableFast_)
            if (p.load(std::memory_order_relaxed) == pool.value) return true;
        return false;
    }
    /// Missing names are logged as warnings (debug builds: on by default).
    void setWarnUnnamed(bool on) { warnUnnamed_ = on; }

    // ---- queries (copies; empty / nullopt when unknown)
    std::string name(Buffer b) const;
    std::string name(Texture t) const;
    std::string name(Pipeline p) const;
    std::string name(ShaderModule m) const;
    std::string name(ResourceSetLayout l) const;
    std::string name(PipelineLayout l) const;
    std::optional<BufferInfo> buffer(Buffer b) const;
    std::optional<TextureInfo> texture(Texture t) const;
    std::optional<ViewInfo> view(TextureView v) const;
    std::optional<PipelineInfo> pipeline(Pipeline p) const;
    std::optional<ShaderInfo> shader(ShaderModule m) const;
    std::optional<SetLayoutInfo> setLayout(ResourceSetLayout l) const;
    std::optional<PipelineLayoutInfo> pipelineLayout(PipelineLayout l) const;
    std::optional<SetInfo> set(ResourceSet s) const;
    bool alive(ObjectType type, uint64_t handle) const;
    /// The object `handle` is now, and still the one with this serial (not a newer object that got
    /// the same handle). serial 0: any object with the handle.
    bool alive(ObjectType type, uint64_t handle, uint64_t serial) const;
    /// The serial of the object with this handle now (0: none / not recorded).
    uint64_t serial(ObjectType type, uint64_t handle) const;
    uint64_t serial(Texture t) const { return serial(ObjectType::Texture, t.value); }
    uint64_t serial(Buffer b) const { return serial(ObjectType::Buffer, b.value); }
    /// Every live buffer / texture (coverage checks, memory views).
    std::vector<std::pair<Buffer, BufferInfo>> buffers() const;
    std::vector<std::pair<Texture, TextureInfo>> textures() const;
    size_t count(ObjectType type) const;

private:
    template <class T>
    using Map = std::unordered_map<uint64_t, T>;
    mutable std::mutex mutex_;
    Map<BufferInfo> buffers_;
    Map<TextureInfo> textures_;
    Map<ViewInfo> views_;
    Map<ShaderInfo> shaders_;
    Map<SetLayoutInfo> setLayouts_;
    Map<PipelineLayoutInfo> pipelineLayouts_;
    Map<PipelineInfo> pipelines_;
    Map<SetInfo> sets_;
    std::vector<uint64_t> freeablePools_;      // few: material, VFX, skin mesh pools
    std::array<std::atomic<uint64_t>, 32> freeableFast_{};  // the same, read without the lock (0 = free slot)
    Map<std::vector<uint64_t>> poolSets_;      // pool -> its recorded sets
    size_t others_[16] = {};                   // samplers, pools, query pools: counted only
    uint64_t serial_ = 0;                      // the last serial given (under mutex_)
    std::atomic<bool> trackFrameSets_{false};
#ifdef NDEBUG
    bool warnUnnamed_ = false;
#else
    bool warnUnnamed_ = true;
#endif
};

/// Decodes one texel of a format into floats (CPU readbacks of exact values): RGBA8 / sRGB / BGRA8,
/// R8, RG8, RGB10A2, R11G11B10, half and float formats, 32-bit integers, depth (the depth aspect of
/// depth-stencil formats). False when the format is unknown.
bool decodeTexel(Format format, const uint8_t* bytes, float out[4]);

/// "file.cpp:123" of a source location (paths shortened to the file name).
std::string whereText(const std::source_location& where);

}  // namespace me::rhi
