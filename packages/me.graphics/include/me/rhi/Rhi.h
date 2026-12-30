#pragma once
// RHI: the renderer's interface to the GPU, independent of the graphics API (docs/design/rhi.md).
//
// The semantics are Vulkan's: explicit barriers (the render graph computes them), pipelines made up
// front, resource sets (descriptor sets) with dynamic offsets, command lists, explicit load / store
// of render targets. The Vulkan backend maps every call 1:1 (enum values below ARE Vulkan's values);
// other backends (WebGPU) ignore or emulate what their API does not have.
//
//   rhi::Device& device = ...;                       // created once at start-up (backend + tier)
//   rhi::Buffer ubo = device.createBuffer({256, rhi::BufferUsage::Uniform, rhi::Memory::Upload});
//   rhi::CommandList& cmd = ...;                     // recorded, then translated by the backend
//   cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
//   cmd.bindSets(rhi::BindPoint::Graphics, layout, 0, {frameSet, materialSet}, {frameOffset, materialOffset});
//   cmd.drawIndexed(indexCount, instances, firstIndex, 0, firstInstance);
//
// No virtual call and no backend branch per command: CommandList (CommandList.h) only appends
// plain commands to a reused buffer; the backend translates a whole list in one call.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace me::rhi {

// ============================================================================== choice

enum class Backend : uint8_t { Vulkan, WebGPU };
// Full: everything the renderer has (Vulkan only). Compat: per-material / per-pass binding without
// buffer device addresses, simpler expensive effects (Vulkan 1.1+, WebGPU).
enum class Tier : uint8_t { Full, Compat };
// What the application asks for: the best the device can do, or one tier (Full fails without it).
enum class TierChoice : uint8_t { Auto, Full, Compat };
// Which API a window uses (ContextSettings::backend). Auto: Vulkan.
enum class BackendChoice : uint8_t { Auto, Vulkan, WebGPU };

const char* backendName(Backend b);
const char* tierName(Tier t);

// ============================================================================== handles
// Plain 64-bit values (0 = none), cheap to copy and compare. What the value is belongs to the
// backend (Vulkan: the Vk handle itself for views, samplers, pipelines, sets...; a pointer to its
// own record for buffers and textures).

template <class Tag>
struct Handle {
    uint64_t value = 0;
    explicit operator bool() const { return value != 0; }
    bool operator==(const Handle&) const = default;
};
using Buffer = Handle<struct BufferTag>;
using Texture = Handle<struct TextureTag>;
using TextureView = Handle<struct TextureViewTag>;
using Sampler = Handle<struct SamplerTag>;
using ShaderModule = Handle<struct ShaderModuleTag>;
using ResourceSetLayout = Handle<struct ResourceSetLayoutTag>;
using PipelineLayout = Handle<struct PipelineLayoutTag>;
using Pipeline = Handle<struct PipelineTag>;  // graphics or compute
using ResourceSet = Handle<struct ResourceSetTag>;
using ResourceSetPool = Handle<struct ResourceSetPoolTag>;
using QueryPool = Handle<struct QueryPoolTag>;
using AccelerationStructure = Handle<struct AccelerationStructureTag>;  // what rays are traced through (Caps::rayQuery)

// ============================================================================== enums
// Values are Vulkan's (the Vulkan backend casts; others translate with tables).

enum class Format : uint32_t {
    Undefined = 0,
    R8Unorm = 9,
    R8Uint = 13,
    RG8Unorm = 16,
    RGBA8Unorm = 37,
    RGBA8Snorm = 38,
    RGBA8Srgb = 43,
    BGRA8Unorm = 44,
    BGRA8Srgb = 50,
    RGB10A2Unorm = 64,
    R16Float = 76,
    RG16Unorm = 77,  // vertices only (no texture format in WebGPU)
    RG16Float = 83,
    RGBA16Uint = 95,
    RGBA16Float = 97,
    R32Uint = 98,
    R32Float = 100,
    RG32Uint = 101,
    RG32Float = 103,
    RGB32Float = 106,
    RGBA32Float = 109,
    RG11B10Float = 122,
    RGB9E5Float = 123,   // sampled only: linear HDR, one exponent for the three channels
    D16Unorm = 124,
    X8D24Unorm = 125,
    D32Float = 126,
    D16UnormS8Uint = 128,
    D24UnormS8Uint = 129,
    D32FloatS8Uint = 130,
    // Blocks of 4 x 4 texels, sampled only (Caps::textureCompressionBC)
    BC1Unorm = 133,
    BC1Srgb = 134,
    BC5Unorm = 141,
    BC6HUfloat = 143,
    BC7Unorm = 145,
    BC7Srgb = 146,
};
/// Stored as blocks of 4 x 4 texels. Copies cover whole blocks: x and y are multiples of 4, width and height too unless
/// they reach the edge of the mip (its size is given in texels, not rounded up).
constexpr bool isCompressed(Format f) { return f >= Format::BC1Unorm && f <= Format::BC7Srgb; }
bool isSrgb(Format f);
bool isDepthFormat(Format f);
bool hasStencil(Format f);
uint32_t bytesPerPixel(Format f);  // uncompressed formats (4 for unknown ones)
uint32_t bytesPerBlock(Format f);  // of a compressed format; one texel of the others
/// Bytes of a picture of this size with nothing between its rows.
uint64_t levelBytes(Format f, uint32_t width, uint32_t height);
struct TextureDesc;
/// About how much memory a texture takes: every mip, layer, slice and sample (no alignment or padding).
uint64_t textureBytes(const TextureDesc& desc);

// Image layouts (what a texture is ready for).
enum class Layout : uint32_t {
    Undefined = 0,
    General = 1,
    ColorAttachment = 2,
    DepthStencilAttachment = 3,
    DepthStencilReadOnly = 4,
    ShaderReadOnly = 5,
    TransferSrc = 6,
    TransferDst = 7,
    Present = 1000001002,
};

// Pipeline stages and memory access (synchronization2 bits).
using Stages = uint64_t;
using Access = uint64_t;
namespace stage {
inline constexpr Stages None = 0;
inline constexpr Stages TopOfPipe = 0x1;
inline constexpr Stages DrawIndirect = 0x2;
inline constexpr Stages VertexInput = 0x4;
inline constexpr Stages VertexShader = 0x8;
inline constexpr Stages FragmentShader = 0x80;
inline constexpr Stages EarlyFragmentTests = 0x100;
inline constexpr Stages LateFragmentTests = 0x200;
inline constexpr Stages ColorAttachmentOutput = 0x400;
inline constexpr Stages ComputeShader = 0x800;
inline constexpr Stages AllTransfer = 0x1000;
inline constexpr Stages BottomOfPipe = 0x2000;
inline constexpr Stages Host = 0x4000;
inline constexpr Stages AllGraphics = 0x8000;
inline constexpr Stages AllCommands = 0x10000;
inline constexpr Stages AccelerationStructureBuild = 0x2000000;  // Caps::rayQuery only
inline constexpr Stages Copy = 0x100000000ull;
inline constexpr Stages Resolve = 0x200000000ull;
inline constexpr Stages Blit = 0x400000000ull;
inline constexpr Stages Clear = 0x800000000ull;
inline constexpr Stages IndexInput = 0x1000000000ull;
inline constexpr Stages VertexAttributeInput = 0x2000000000ull;
}  // namespace stage
namespace access {
inline constexpr Access None = 0;
inline constexpr Access IndirectCommandRead = 0x1;
inline constexpr Access IndexRead = 0x2;
inline constexpr Access VertexAttributeRead = 0x4;
inline constexpr Access UniformRead = 0x8;
inline constexpr Access InputAttachmentRead = 0x10;
inline constexpr Access ShaderRead = 0x20;
inline constexpr Access ShaderWrite = 0x40;
inline constexpr Access ColorAttachmentRead = 0x80;
inline constexpr Access ColorAttachmentWrite = 0x100;
inline constexpr Access DepthStencilAttachmentRead = 0x200;
inline constexpr Access DepthStencilAttachmentWrite = 0x400;
inline constexpr Access TransferRead = 0x800;
inline constexpr Access TransferWrite = 0x1000;
inline constexpr Access HostRead = 0x2000;
inline constexpr Access HostWrite = 0x4000;
inline constexpr Access MemoryRead = 0x8000;
inline constexpr Access MemoryWrite = 0x10000;
inline constexpr Access AccelerationStructureRead = 0x200000;   // Caps::rayQuery only: builds that read one, shaders that trace
inline constexpr Access AccelerationStructureWrite = 0x400000;
inline constexpr Access ShaderSampledRead = 0x100000000ull;
inline constexpr Access ShaderStorageRead = 0x200000000ull;
inline constexpr Access ShaderStorageWrite = 0x400000000ull;
}  // namespace access

using Aspect = uint32_t;
namespace aspect {
inline constexpr Aspect Color = 0x1;
inline constexpr Aspect Depth = 0x2;
inline constexpr Aspect Stencil = 0x4;
}  // namespace aspect
Aspect aspectOf(Format f);  // color, depth or depth + stencil

using TextureUsage = uint32_t;
namespace texture_usage {
inline constexpr TextureUsage TransferSrc = 0x1;
inline constexpr TextureUsage TransferDst = 0x2;
inline constexpr TextureUsage Sampled = 0x4;
inline constexpr TextureUsage Storage = 0x8;
inline constexpr TextureUsage ColorAttachment = 0x10;
inline constexpr TextureUsage DepthStencilAttachment = 0x20;
}  // namespace texture_usage

using BufferUsage = uint32_t;
namespace buffer_usage {
inline constexpr BufferUsage TransferSrc = 0x1;
inline constexpr BufferUsage TransferDst = 0x2;
inline constexpr BufferUsage Uniform = 0x10;
inline constexpr BufferUsage Storage = 0x20;
inline constexpr BufferUsage Index = 0x40;
inline constexpr BufferUsage Vertex = 0x80;
inline constexpr BufferUsage Indirect = 0x100;
inline constexpr BufferUsage DeviceAddress = 0x20000;  // Full tier only (Device::bufferAddress)
// What acceleration structures are built from (vertices, indices, instances); with DeviceAddress. Caps::rayQuery only.
inline constexpr BufferUsage AccelerationStructureInput = 0x80000;
}  // namespace buffer_usage

using ShaderStages = uint32_t;
namespace shader_stage {
inline constexpr ShaderStages Vertex = 0x1;
inline constexpr ShaderStages Fragment = 0x10;
inline constexpr ShaderStages Compute = 0x20;
inline constexpr ShaderStages AllGraphics = 0x1F;
inline constexpr ShaderStages All = 0x7FFFFFFF;
}  // namespace shader_stage

enum class Memory : uint8_t {
    GpuOnly,   // device local
    Upload,    // CPU writes, GPU reads: mapped for the buffer's whole life (Device::mapped)
    Readback,  // GPU writes, CPU reads (cached; mapped)
};

enum class TextureType : uint8_t { Tex2D, Tex3D, Cube };  // Tex2D with layers > 1: a 2D array

/// How debugging tools (the Frame Debugger) best show a texture's content, declared by whoever
/// creates it (TextureDesc::visualize, RGTextureDesc::visualize). Tools work without it; it only
/// picks the default view mode.
enum class VisualizeHint : uint8_t {
    None,           ///< plain values
    HdrColor,       ///< linear HDR color: exposure + tone mapping
    Depth,          ///< depth, 0 = near
    DepthReversed,  ///< depth, 1 = near
    NormalsView,    ///< normals in view space (xyz in -1..1)
    NormalsWorld,   ///< normals in world space
    MotionVectors,  ///< screen-space motion (direction as hue, length as brightness)
    ShYCoCg,        ///< L1 spherical harmonics with YCoCg color (screen-space GI)
    TileAtlas,      ///< an atlas of tiles (shadow maps): a grid over the image
    Mask,           ///< 0..1 mask (AO, shadows): grayscale
    Integer,        ///< integer ids / counters: values as distinct colors
};
const char* visualizeHintName(VisualizeHint hint);
enum class ViewType : uint32_t { Tex2D = 1, Tex3D = 2, Cube = 3, Tex2DArray = 5, CubeArray = 6 };

enum class ResourceType : uint32_t {
    Sampler = 0,
    CombinedTextureSampler = 1,
    SampledTexture = 2,
    StorageTexture = 3,
    UniformBuffer = 6,
    StorageBuffer = 7,
    UniformBufferDynamic = 8,
    StorageBufferDynamic = 9,
    AccelerationStructure = 1000150000,  // a top level one, for ray queries (Caps::rayQuery)
};

enum class Filter : uint32_t { Nearest = 0, Linear = 1 };
enum class MipmapMode : uint32_t { Nearest = 0, Linear = 1 };
enum class AddressMode : uint32_t { Repeat = 0, MirroredRepeat = 1, ClampToEdge = 2, ClampToBorder = 3 };
enum class BorderColor : uint32_t { TransparentBlack = 0, OpaqueBlack = 2, OpaqueWhite = 4 };  // float colors
enum class CompareOp : uint32_t { Never = 0, Less = 1, Equal = 2, LessOrEqual = 3, Greater = 4, NotEqual = 5, GreaterOrEqual = 6, Always = 7 };
enum class BlendFactor : uint32_t {
    Zero = 0,
    One = 1,
    SrcColor = 2,
    OneMinusSrcColor = 3,
    DstColor = 4,
    OneMinusDstColor = 5,
    SrcAlpha = 6,
    OneMinusSrcAlpha = 7,
    DstAlpha = 8,
    OneMinusDstAlpha = 9,
};
enum class BlendOp : uint32_t { Add = 0, Subtract = 1, ReverseSubtract = 2, Min = 3, Max = 4 };
enum class CullMode : uint32_t { None = 0, Front = 1, Back = 2 };
enum class FrontFace : uint32_t { CounterClockwise = 0, Clockwise = 1 };
enum class Topology : uint32_t { PointList = 0, LineList = 1, LineStrip = 2, TriangleList = 3, TriangleStrip = 4 };
enum class PolygonMode : uint32_t { Fill = 0, Line = 1 };
enum class IndexType : uint32_t { Uint16 = 0, Uint32 = 1 };
enum class LoadOp : uint32_t { Load = 0, Clear = 1, DontCare = 2 };
enum class StoreOp : uint32_t { Store = 0, DontCare = 1, None = 1000301000 };
enum class BindPoint : uint32_t { Graphics = 0, Compute = 1 };
enum class VertexRate : uint32_t { Vertex = 0, Instance = 1 };

using ColorMask = uint32_t;  // r 1, g 2, b 4, a 8
inline constexpr ColorMask kColorAll = 0xF;

// ============================================================================== descriptions

struct BufferDesc {
    uint64_t size = 0;
    BufferUsage usage = 0;
    Memory memory = Memory::GpuOnly;
    const char* name = nullptr;  // debug name (optional)
};

struct TextureDesc {
    TextureType type = TextureType::Tex2D;
    Format format = Format::RGBA8Unorm;
    uint32_t width = 1, height = 1, depth = 1;
    uint32_t layers = 1;  // Cube: 6
    uint32_t mips = 1;
    uint32_t samples = 1;
    TextureUsage usage = 0;
    bool dedicated = false;  // its own allocation (large render targets)
    const char* name = nullptr;  // shown by debugging tools, passed to the driver (copied)
    VisualizeHint visualize = VisualizeHint::None;  // how the Frame Debugger shows it
};

struct ViewDesc {
    ViewType type = ViewType::Tex2D;
    Format format = Format::Undefined;  // Undefined: the texture's
    Aspect aspect = 0;                  // 0: color, or depth for depth formats
    uint32_t baseMip = 0, mipCount = UINT32_MAX;  // UINT32_MAX: to the last
    uint32_t baseLayer = 0, layerCount = UINT32_MAX;
};

struct SamplerDesc {
    Filter magFilter = Filter::Linear;
    Filter minFilter = Filter::Linear;
    MipmapMode mipmapMode = MipmapMode::Linear;
    AddressMode addressU = AddressMode::Repeat;
    AddressMode addressV = AddressMode::Repeat;
    AddressMode addressW = AddressMode::Repeat;
    float mipLodBias = 0.0f;
    float maxAnisotropy = 0.0f;  // > 1: anisotropic filtering (clamped to the device's limit)
    bool compare = false;
    CompareOp compareOp = CompareOp::Never;
    float minLod = 0.0f;
    float maxLod = 1000.0f;
    BorderColor border = BorderColor::TransparentBlack;
};

// Compiled shader code: SPIR-V words (Vulkan) or WGSL text (WebGPU). WGSL may also come in spirv:
// the UTF-8 text in 32-bit words, padded with zeros (how engine files and compiled assets keep it).
struct ShaderCode {
    std::span<const uint32_t> spirv;
    std::string_view wgsl;
};

struct ResourceBinding {
    uint32_t binding = 0;
    ResourceType type = ResourceType::UniformBuffer;
    uint32_t count = 1;
    ShaderStages stages = shader_stage::All;
    Sampler immutableSampler;  // CombinedTextureSampler / Sampler: fixed sampler (count 1)
    // A resource table (Caps::resourceTables): an array the shader indexes freely (bindless), the only binding of its
    // layout, `count` the most elements a table of this layout can have. Its sets come from Device::createTable;
    // elements nothing reads may be unset, and written while the GPU still reads others.
    bool table = false;
};

struct PushConstantRange {
    ShaderStages stages = shader_stage::All;
    uint32_t offset = 0;
    uint32_t size = 0;
};

struct PipelineLayoutDesc {
    std::span<const ResourceSetLayout> sets;
    std::span<const PushConstantRange> pushConstants;
    const char* name = nullptr;
};

struct VertexBufferLayout {
    uint32_t binding = 0;
    uint32_t stride = 0;
    VertexRate rate = VertexRate::Vertex;
};
struct VertexAttribute {
    uint32_t location = 0;
    uint32_t binding = 0;
    Format format = Format::RGB32Float;
    uint32_t offset = 0;
};

struct BlendState {
    bool enable = false;
    BlendFactor srcColor = BlendFactor::One, dstColor = BlendFactor::Zero;
    BlendOp colorOp = BlendOp::Add;
    BlendFactor srcAlpha = BlendFactor::One, dstAlpha = BlendFactor::Zero;
    BlendOp alphaOp = BlendOp::Add;
    ColorMask writeMask = kColorAll;
};

/// How a pipeline is made (GraphicsPipelineDesc::mode, ComputePipelineDesc::mode; docs/design/pipeline-cache.md).
/// Compiling a pipeline (the driver turns SPIR-V into GPU code) can take tens of milliseconds on a
/// cold cache; Background moves that off the calling thread.
enum class PipelineMode : uint8_t {
    Default,     ///< Immediate, or Background inside an AsyncPipelines scope
    Immediate,   ///< compiled in the create call
    Background,  ///< compiled on the pipeline threads: the handle is valid at once, pipelineReady() says
                 ///< when it is compiled; a frame that binds it earlier waits for it when it is submitted
};

/// What a pipeline handle points at on every backend (the first member of the backend's record):
/// whether it can be used. Read with pipelineReady() (one atomic load: fine per draw batch).
struct PipelineRecordBase {
    enum Status : uint8_t { Ready = 0, Pending = 1, Failed = 2 };
    std::atomic<uint8_t> status{Ready};
};
/// The pipeline is compiled (always true for Immediate pipelines; false for none and failed ones).
inline bool pipelineReady(Pipeline p) {
    return p && reinterpret_cast<const PipelineRecordBase*>(p.value)->status.load(std::memory_order_acquire) == PipelineRecordBase::Ready;
}
/// Compiling the pipeline failed (a Background pipeline whose compile failed: draws with it are skipped).
inline bool pipelineFailed(Pipeline p) {
    return p && reinterpret_cast<const PipelineRecordBase*>(p.value)->status.load(std::memory_order_acquire) == PipelineRecordBase::Failed;
}

// Viewport and scissor are always dynamic (set by the render graph for raster passes).
struct GraphicsPipelineDesc {
    ShaderModule vertex;
    const char* vertexEntry = "main";
    ShaderModule fragment;  // none: depth only
    const char* fragmentEntry = "main";
    PipelineLayout layout;
    std::span<const VertexBufferLayout> vertexBuffers;
    std::span<const VertexAttribute> vertexAttributes;
    Topology topology = Topology::TriangleList;
    PolygonMode polygonMode = PolygonMode::Fill;
    CullMode cull = CullMode::None;
    FrontFace frontFace = FrontFace::CounterClockwise;
    bool depthClamp = false;  // only when Device::caps().depthClamp
    bool depthBias = false;
    float depthBiasConstant = 0.0f, depthBiasSlope = 0.0f, depthBiasClamp = 0.0f;
    bool depthTest = false;
    bool depthWrite = false;
    CompareOp depthCompare = CompareOp::LessOrEqual;
    uint32_t samples = 1;
    std::span<const Format> colorFormats;
    std::span<const BlendState> blend;  // one per color format (empty: no blending, all channels)
    Format depthFormat = Format::Undefined;
    const char* name = nullptr;
    uint64_t asset = 0;  // the asset it was made from (Shader Graph, VFX Graph), 0 = engine shaders
    PipelineMode mode = PipelineMode::Default;
};

struct ComputePipelineDesc {
    ShaderModule shader;
    const char* entry = "main";
    PipelineLayout layout;
    const char* name = nullptr;
    uint64_t asset = 0;  // the asset it was made from (VFX Graph), 0 = engine shaders
    PipelineMode mode = PipelineMode::Default;
};

/// When pipelines are being made (Device::setPipelinePhase): pipelines compiled while the game is
/// played are counted, logged and recorded (docs/design/pipeline-cache.md).
enum class PipelinePhase : uint8_t {
    Loading,   ///< start-up, loading screens, warm-up: making pipelines is expected
    Gameplay,  ///< the game is played: a pipeline made now may stutter (warning, statistics)
    Editing,   ///< the editor outside Play: counted, not warned about
};
const char* pipelinePhaseName(PipelinePhase phase);

/// Pipelines made by a device (Device::pipelineStats). Counts since the device was created.
struct PipelineStats {
    uint64_t created = 0;            ///< every pipeline made (immediate + background)
    uint64_t background = 0;         ///< of them compiled on the pipeline threads
    uint64_t duringGameplay = 0;     ///< compiled on the calling thread (or waited for) in PipelinePhase::Gameplay
    uint64_t cacheHits = 0;          ///< the driver found it in the pipeline cache (Vulkan 1.3 creation feedback)
    uint64_t cacheMisses = 0;        ///< compiled from scratch (known only with creation feedback)
    uint64_t waits = 0;              ///< a frame waited at submit for a background pipeline
    double compileMs = 0;            ///< total time spent compiling (all threads)
    uint32_t pending = 0;            ///< background pipelines not compiled yet
    uint32_t createdLastFrame = 0;   ///< made on the calling thread during the last frame
    double createdLastFrameMs = 0;   ///< what that cost the frame (ms)
};

/// One pipeline made (Device::recentPipelines): debugging tools, the "created during gameplay" log.
struct PipelineEvent {
    std::string name;
    uint64_t key = 0;        ///< what determines it (pipelineKey of the description)
    double ms = 0;           ///< compile time
    uint64_t frame = 0;      ///< Device::frameNumber() when it was made
    PipelinePhase phase = PipelinePhase::Loading;
    bool background = false; ///< compiled on the pipeline threads (else on the calling thread)
    bool waited = false;     ///< a frame waited for it at submit
    int8_t cacheHit = -1;    ///< 1 hit, 0 miss, -1 unknown
    std::string createdAt;   ///< the code that asked for it (file:line)
};

/// The persistent pipeline cache of a device (Vulkan: VkPipelineCache in a file; docs/design/pipeline-cache.md).
struct PipelineCacheInfo {
    bool enabled = false;      ///< a directory was given (ContextSettings::pipelineCache)
    bool loaded = false;       ///< a valid file was read at start
    bool firstLaunch = true;   ///< no usable file: new GPU, driver, game version, or never run
    std::string path;          ///< the file of this GPU
    std::string status;        ///< e.g. "loaded (12.3 MB)", "no file", "other driver", "damaged"
    uint64_t loadedBytes = 0;  ///< size of the data read at start
    uint64_t savedBytes = 0;   ///< size of the data last written
    uint64_t saves = 0;        ///< writes so far
};

// One write into a resource set (a descriptor update).
struct ResourceWrite {
    uint32_t binding = 0;
    uint32_t arrayElement = 0;
    ResourceType type = ResourceType::UniformBuffer;
    Buffer buffer;
    uint64_t offset = 0;
    uint64_t range = UINT64_MAX;  // UINT64_MAX: to the end
    TextureView view;
    Layout layout = Layout::ShaderReadOnly;
    Sampler sampler;
    AccelerationStructure accelerationStructure;
};

// Shorthands for the common writes.
inline ResourceWrite bufferWrite(uint32_t binding, ResourceType type, Buffer buffer, uint64_t offset = 0, uint64_t range = UINT64_MAX) {
    ResourceWrite w;
    w.binding = binding;
    w.type = type;
    w.buffer = buffer;
    w.offset = offset;
    w.range = range;
    return w;
}
inline ResourceWrite textureWrite(uint32_t binding, ResourceType type, TextureView view, Layout layout = Layout::ShaderReadOnly,
                                  Sampler sampler = {}) {
    ResourceWrite w;
    w.binding = binding;
    w.type = type;
    w.view = view;
    w.layout = layout;
    w.sampler = sampler;
    return w;
}

inline ResourceWrite accelerationStructureWrite(uint32_t binding, AccelerationStructure structure) {
    ResourceWrite w;
    w.binding = binding;
    w.type = ResourceType::AccelerationStructure;
    w.accelerationStructure = structure;
    return w;
}

struct PoolSize {
    ResourceType type = ResourceType::UniformBuffer;
    uint32_t count = 0;
};

// ============================================================================== ray tracing
// Hardware ray tracing (Caps::rayQuery, docs/design/ray-tracing.md): triangles go into bottom level structures, instances
// of those into a top level one, and a shader of any stage asks it what a ray hits (ray queries: no ray tracing pipelines).
// Without rayQuery a shader walks a tree of its own: package me.raytracing has both behind one interface.

/// Triangles of a bottom level structure: positions (three floats at the start of every vertex) and 32-bit indices.
/// Buffers need BufferUsage::AccelerationStructureInput | DeviceAddress; they may go once the build is done.
struct AccelerationGeometry {
    Buffer vertices;
    uint64_t vertexOffset = 0;  // bytes
    uint32_t vertexStride = 12;
    uint32_t vertexCount = 0;
    Buffer indices;
    uint64_t indexOffset = 0;  // bytes
    uint32_t indexCount = 0;
    bool opaque = true;  // false: a ray query stops at its triangles and lets the shader decide (alpha clip)
    Buffer transforms;   // none: the vertices as they are. Else three rows of four floats at transformOffset (a multiple of 16) move them
    uint64_t transformOffset = 0;  // bytes
};

/// One instance of a top level structure, as the GPU reads it (VkAccelerationStructureInstanceKHR).
struct AccelerationInstance {
    float transform[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // object to world, three rows of four
    uint32_t customIndex : 24 = 0;                               // what the shader gets (CommittedInstanceID)
    uint32_t mask : 8 = 0xFF;                                    // a ray sees it when (mask & the ray's mask) != 0
    uint32_t reserved : 24 = 0;
    uint32_t flags : 8 = 0;     // acceleration_instance::*
    uint64_t structure = 0;     // Device::accelerationStructureAddress of a bottom level one
};
static_assert(sizeof(AccelerationInstance) == 64);
namespace acceleration_instance {
inline constexpr uint32_t DisableCulling = 0x1;  // both sides of the triangles are hit whatever the ray asks for
inline constexpr uint32_t ForceOpaque = 0x4;     // whatever the geometry says
inline constexpr uint32_t ForceNonOpaque = 0x8;
}  // namespace acceleration_instance

struct AccelerationStructureDesc {
    bool topLevel = false;
    std::span<const AccelerationGeometry> geometries;  // bottom level: only the counts and strides matter here
    uint32_t maxInstances = 0;                         // top level
    bool fastBuild = false;  // built often (moving things): a quicker build, slower rays
    const char* name = nullptr;
};

// ============================================================================== commands' data

struct Viewport {
    float x = 0, y = 0, width = 0, height = 0, minDepth = 0, maxDepth = 1;
};
struct Rect {
    int32_t x = 0, y = 0;
    uint32_t width = 0, height = 0;
};
struct Extent {
    uint32_t width = 0, height = 0;
};

struct ColorTarget {
    TextureView view;
    Layout layout = Layout::ColorAttachment;
    LoadOp load = LoadOp::Load;
    StoreOp store = StoreOp::Store;
    float clear[4] = {0, 0, 0, 0};
};
struct DepthTarget {
    TextureView view;
    Layout layout = Layout::DepthStencilAttachment;
    LoadOp load = LoadOp::Load;
    StoreOp store = StoreOp::Store;
    float clearDepth = 1.0f;
    uint32_t clearStencil = 0;
    bool stencil = false;  // the format has stencil: the same view is the stencil target too
};
// A render pass (dynamic rendering). Formats and samples let backends without dynamic rendering
// build a matching render pass.
struct RenderingInfo {
    uint32_t width = 0, height = 0;
    uint32_t colorCount = 0;
    ColorTarget colors[8];
    Format colorFormats[8] = {};
    bool hasDepth = false;
    DepthTarget depth;
    Format depthFormat = Format::Undefined;
    uint32_t samples = 1;
};

struct TextureBarrier {
    Texture texture;
    Stages srcStages = stage::None;
    Access srcAccess = access::None;
    Stages dstStages = stage::None;
    Access dstAccess = access::None;
    Layout oldLayout = Layout::Undefined;
    Layout newLayout = Layout::Undefined;
    Aspect aspect = aspect::Color;
    uint32_t baseMip = 0, mipCount = UINT32_MAX;
    uint32_t baseLayer = 0, layerCount = UINT32_MAX;
};
struct BufferBarrier {
    Buffer buffer;
    Stages srcStages = stage::None;
    Access srcAccess = access::None;
    Stages dstStages = stage::None;
    Access dstAccess = access::None;
    uint64_t offset = 0;
    uint64_t size = UINT64_MAX;
};
struct MemoryBarrier {
    Stages srcStages = stage::None;
    Access srcAccess = access::None;
    Stages dstStages = stage::None;
    Access dstAccess = access::None;
};

struct BufferCopy {
    uint64_t srcOffset = 0, dstOffset = 0, size = 0;
};
struct TextureRegion {
    Aspect aspect = aspect::Color;
    uint32_t mip = 0;
    uint32_t baseLayer = 0, layerCount = 1;
    int32_t x = 0, y = 0, z = 0;
    uint32_t width = 0, height = 0, depth = 1;
};
struct BufferTextureCopy {
    uint64_t bufferOffset = 0;
    uint32_t bufferRowLength = 0;    // texels (0: tightly packed)
    uint32_t bufferImageHeight = 0;  // rows (0: tightly packed)
    TextureRegion texture;
};
struct TextureCopy {
    TextureRegion src, dst;  // dst size = src size
};
struct ClearRect {
    Rect rect;
    uint32_t baseLayer = 0, layerCount = 1;
};
struct ClearAttachment {
    Aspect aspect = aspect::Color;
    uint32_t colorIndex = 0;
    float color[4] = {0, 0, 0, 0};
    float depth = 1.0f;
    uint32_t stencil = 0;
};

// ============================================================================== device

struct Caps {
    Backend backend = Backend::Vulkan;
    Tier tier = Tier::Full;
    std::string tierReason;          // why this tier (e.g. "forced by --tier=compat", "no VK_KHR_dynamic_rendering")
    bool nativeRenderPasses = false;  // Vulkan without dynamic rendering: render passes made by the backend
    bool legacyBarriers = false;      // Vulkan without synchronization2: classic pipeline barriers
    std::string adapterName;
    std::string apiVersion;          // e.g. "Vulkan 1.3.0"
    std::string driver;              // e.g. "NVIDIA 616.92"
    std::string adapterReason;       // WebGPU: why this native API (the ones tried before it); empty when the first one worked
    bool depthClamp = false;
    bool shaderInt64 = false;
    // Indirect draws (drawIndexedIndirect) may start at an instance other than 0 (firstInstance in the
    // arguments): GPU culling then covers several batches with one call; without it every batch is a call
    // with its instances bound where they start. Vulkan: drawIndirectFirstInstance; WebGPU: the
    // "indirect-first-instance" feature (not requested, as it has no multi-draw to go with it: false).
    bool indirectFirstInstance = false;
    // One indirect call draws several argument records (drawCount > 1). Without it the backend
    // records one call per record (same result, more calls). Vulkan: multiDrawIndirect.
    bool multiDrawIndirect = false;
    // The GPU can say how many records of an indirect call are drawn (drawIndexedIndirectCount). Vulkan:
    // drawIndirectCount of Vulkan 1.2; WebGPU: no.
    bool drawIndirectCount = false;
    uint32_t maxIndirectDraws = 1;     // the most records of one drawIndexedIndirectCount
    // Tables of textures that shaders index per pixel (ResourceBinding::table): the most elements one can have, 0 = none.
    // Vulkan: descriptor indexing of Vulkan 1.2, Full tier only; WebGPU: no.
    uint32_t resourceTables = 0;
    bool bufferDeviceAddress = false;  // Full only
    // Shaders can trace rays with the GPU's ray tracing units (createAccelerationStructure, ray queries). Vulkan:
    // VK_KHR_ray_query and VK_KHR_acceleration_structure, Full tier only; WebGPU: no.
    bool rayQuery = false;
    std::string rayQueryReason;  // why (not), e.g. "no VK_KHR_ray_query"
    uint32_t accelerationScratchAlignment = 256;  // offsets into the scratch buffer of builds
    bool timestamps = false;           // GPU timing of passes
    float timestampPeriodNs = 1.0f;
    // The most queries one timestamp pool (createTimestampPool) can have. WebGPU: 4095 (a query set
    // has at most 4096, one of them the backend's spare); Vulkan: no limit.
    uint32_t maxTimestampQueries = UINT32_MAX;
    uint32_t uniformOffsetAlignment = 256;  // dynamic / bound uniform buffer offsets
    uint32_t storageOffsetAlignment = 256;
    // The BC formats can be sampled: every desktop GPU; phones mostly cannot.
    bool textureCompressionBC = false;
    // Textures of compressed formats have sides that are multiples of 4 (their smaller mips may not). WebGPU's rule.
    bool compressedSizesInBlocks = false;
    uint64_t maxStorageBufferRange = 128ull << 20;  // the most bytes one storage buffer binding covers
    float maxAnisotropy = 1.0f;
    // MSAA sample counts (bit n: 2^n samples) usable for color and depth targets that are sampled later
    uint32_t msaaSampleCounts = 1;
    // Debug labels and object names reach the native API (graphics debuggers, validation messages);
    // otherwise label commands are skipped while translating (ContextSettings::debugMarkers).
    bool debugMarkers = false;
    // Frame captures (Frame Debugger) can copy any texture: every texture gets TransferSrc
    // (ContextSettings::frameCapture). Without it only textures created with TransferSrc are copied.
    bool frameCapture = false;
    // A captured pass can be replayed up to one of its commands (Frame Debugger, pixel history).
    bool frameCaptureReplay = false;
    // Pipelines can be compiled on other threads (PipelineMode::Background). Vulkan: yes; WebGPU: no
    // (the native pipelines are made when first drawn, docs/design/pipeline-cache.md).
    bool backgroundPipelines = false;
    // The driver tells whether a pipeline came from its cache (Vulkan 1.3 / VK_EXT_pipeline_creation_feedback).
    bool pipelineFeedback = false;
};

/// The file suffix of the engine's compiled shaders for a device: ".spv" (Vulkan, Full tier),
/// ".compat.spv" (Vulkan, Compat tier: SPIR-V 1.3 compiled with ME_TIER_COMPAT=1) or ".wgsl" (WebGPU:
/// WGSL compiled with ME_TIER_COMPAT=1 and ME_BACKEND_WEBGPU=1). A shader is loaded as
/// <directory>/<file>.<entry><suffix>.
inline const char* shaderFileSuffix(const Caps& caps) {
    if (caps.backend == Backend::WebGPU) return ".wgsl";
    return caps.tier == Tier::Compat ? ".compat.spv" : ".spv";
}

class CommandList;
class DebugRegistry;
enum class ObjectType : uint8_t;

// What a backend implements. Calls on it create and destroy objects and submit work: they are not
// made per draw (draws go into a CommandList), so they may be virtual.
//
// Creating and destroying objects goes through non-virtual wrappers that keep the debugging records
// (names, descriptions, shader reflection: me/rhi/Debug.h, debug()) and call the backend's *Impl.
// Debug builds log objects created without a name, with the place that created them.
class Device {
public:
    static constexpr uint32_t kFramesInFlight = 2;

    Device();
    virtual ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    const Caps& caps() const { return caps_; }
    /// Names, descriptions, reflection and resource set contents of this device's objects.
    DebugRegistry& debug() const { return *debug_; }

    // ---- buffers
    Buffer createBuffer(const BufferDesc& desc, std::source_location where = std::source_location::current());
    void destroyBuffer(Buffer buffer);  // deferred until the GPU is done with it
    virtual void* mapped(Buffer buffer) const = 0;  // Upload / Readback memory (nullptr otherwise)
    // Upload memory written by the CPU: makes the range visible to the GPU (no-op on coherent memory).
    // Whoever flushes a buffer once does it for every write: in a browser only the flushed ranges are sent then.
    virtual void flush(Buffer buffer, uint64_t offset, uint64_t size) = 0;
    // Readback memory: makes what the GPU wrote visible to the CPU.
    virtual void invalidate(Buffer buffer, uint64_t offset, uint64_t size) = 0;
    virtual uint64_t bufferSize(Buffer buffer) const = 0;
    virtual uint64_t bufferAddress(Buffer buffer) const = 0;  // Full tier, BufferUsage::DeviceAddress

    // ---- textures
    Texture createTexture(const TextureDesc& desc, std::source_location where = std::source_location::current());
    void destroyTexture(Texture texture);  // deferred; destroy its views first
    virtual const TextureDesc& textureDesc(Texture texture) const = 0;
    TextureView createView(Texture texture, const ViewDesc& desc);
    void destroyView(TextureView view);  // deferred
    virtual Sampler createSampler(const SamplerDesc& desc) = 0;
    virtual void destroySampler(Sampler sampler) = 0;  // deferred
    // Linear filtering of a format is supported (sampled textures).
    virtual bool linearFilter(Format format) const = 0;

    // ---- shaders and pipelines
    ShaderModule createShader(const ShaderCode& code, const char* name = nullptr);
    void destroyShader(ShaderModule module);  // immediate: pipelines keep what they need
    ResourceSetLayout createSetLayout(std::span<const ResourceBinding> bindings, const char* name = nullptr);
    void destroySetLayout(ResourceSetLayout layout);
    PipelineLayout createPipelineLayout(const PipelineLayoutDesc& desc);
    void destroyPipelineLayout(PipelineLayout layout);
    Pipeline createGraphicsPipeline(const GraphicsPipelineDesc& desc, std::source_location where = std::source_location::current());
    Pipeline createComputePipeline(const ComputePipelineDesc& desc, std::source_location where = std::source_location::current());
    void destroyPipeline(Pipeline pipeline);  // deferred

    // ---- pipeline compilation, cache and statistics (docs/design/pipeline-cache.md)
    /// What determines a pipeline: its shaders' code, entry points, layout and state (a 64-bit
    /// hash, stable between runs). Shown in logs and debugging tools.
    uint64_t pipelineKey(const GraphicsPipelineDesc& desc) const;
    uint64_t pipelineKey(const ComputePipelineDesc& desc) const;
    /// Background pipelines this device can compile (false: every pipeline is made in the create call).
    bool backgroundPipelines() const { return caps_.backgroundPipelines; }
    /// Background pipelines not compiled yet.
    uint32_t pendingPipelines() const;
    /// Waits until every background pipeline is compiled (or `timeoutMs`; < 0 = no limit). True when none is left.
    bool waitPipelines(double timeoutMs = -1.0);
    /// Threads compiling background pipelines (0 = automatic: the CPU's threads less two, 1..8).
    void setPipelineThreads(unsigned count);
    unsigned pipelineThreads() const;
    void setPipelinePhase(PipelinePhase phase);
    /// Log a warning for every pipeline compiled during gameplay ("add it to the warm-up"). On by
    /// default; game builds keep it for development builds only (the client turns it off).
    void setPipelineWarnings(bool on);
    PipelinePhase pipelinePhase() const { return phase_.load(std::memory_order_relaxed); }
    PipelineStats pipelineStats() const;
    /// The latest pipelines made (newest last; at most 64), only those made in Gameplay when asked.
    std::vector<PipelineEvent> recentPipelines(bool gameplayOnly = false) const;
    /// Writes the persistent cache now (after a warm-up). False when there is none or writing failed.
    virtual bool savePipelineCache() { return false; }
    /// Forgets the persistent cache: deletes the file; the next start is a first launch.
    virtual void clearPipelineCache() {}
    virtual PipelineCacheInfo pipelineCacheInfo() const { return {}; }
    /// Moves the persistent cache to another folder (the editor opened another project: its
    /// Library/ShaderCache): what was compiled so far is written to the old folder, the new folder's
    /// file is read and merged in. Empty: no persistent cache from now on.
    virtual void setPipelineCacheDirectory(const std::string& directory, const std::string& contentVersion) {
        (void)directory;
        (void)contentVersion;
    }
    /// Backends: once per frame (after presenting) — rolls the per-frame pipeline counters.
    void beginPipelineFrame();

    // ---- resource sets
    // freeable: sets can be freed one by one (freeSet), else only all at once (resetSetPool).
    ResourceSetPool createSetPool(uint32_t maxSets, std::span<const PoolSize> sizes, bool freeable = false);
    void destroySetPool(ResourceSetPool pool);  // deferred
    void resetSetPool(ResourceSetPool pool);    // the GPU must be done with its sets
    // A set from the pool; none when the pool is full (allocate from another one).
    ResourceSet allocateSet(ResourceSetPool pool, ResourceSetLayout layout);
    void freeSet(ResourceSetPool pool, ResourceSet set);
    void updateSet(ResourceSet set, std::span<const ResourceWrite> writes);
    /// A set of a layout with a resource table (ResourceBinding::table), with room for `size` elements (none without
    /// Caps::resourceTables). updateSet fills it; an element a submitted frame may read must not be written.
    ResourceSet createTable(ResourceSetLayout layout, uint32_t size);
    void destroyTable(ResourceSet table);  // deferred

    // ---- ray tracing (Caps::rayQuery; without it: none, 0)
    /// Room for an acceleration structure like `desc`; CommandList::build* fills it.
    AccelerationStructure createAccelerationStructure(const AccelerationStructureDesc& desc);
    void destroyAccelerationStructure(AccelerationStructure structure);  // deferred
    /// What AccelerationInstance::structure is.
    virtual uint64_t accelerationStructureAddress(AccelerationStructure structure) const {
        (void)structure;
        return 0;
    }
    /// Bytes of scratch memory a build needs (a GpuOnly buffer with Storage | DeviceAddress).
    virtual uint64_t accelerationScratchSize(AccelerationStructure structure) const {
        (void)structure;
        return 0;
    }
    /// Bytes the structure takes on the GPU.
    virtual uint64_t accelerationStructureSize(AccelerationStructure structure) const {
        (void)structure;
        return 0;
    }

    // ---- GPU timing
    virtual QueryPool createTimestampPool(uint32_t count) = 0;
    virtual void destroyQueryPool(QueryPool pool) = 0;  // deferred
    // Timestamps in ticks (Caps::timestampPeriodNs); false when not available yet.
    virtual bool timestamps(QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) = 0;

    // ---- work
    // Runs `fn` once the GPU is done with everything submitted so far and with the frame that is being built:
    // what the UI already drew this frame stays valid (deferred destruction).
    virtual void defer(std::function<void()> fn) = 0;
    // Waits for the GPU and runs every deferred destruction now.
    virtual void flushDeferred() = 0;
    // Records commands into a one-off list, submits it and waits for it (uploads, setup).
    virtual void immediate(const std::function<void(CommandList&)>& record) = 0;
    // Records commands into a one-off list and submits it without waiting: a ticket to ask about with
    // finished() (debugging tools that must not freeze the editor: Frame Debugger replays, pixel
    // history, readbacks). Not for frame work. Objects the list uses stay alive until it finished
    // (deferred destruction after it is safe: a later frame's fence covers it). A window that holds its
    // frames back (AppWindow::holdSubmits) sends it with the next frame, or once wait() is called. Backends without it
    // run the list right away and return 0 (always finished).
    virtual uint64_t submitAsync(const std::function<void(CommandList&)>& record) {
        immediate(record);
        return 0;
    }
    // Whether the GPU is done with a ticket's work (0, unknown or retired tickets: true).
    virtual bool finished(uint64_t ticket) {
        (void)ticket;
        return true;
    }
    // Waits until a ticket's work is done.
    virtual void wait(uint64_t ticket) { (void)ticket; }
    virtual void waitIdle() = 0;
    // Frames presented so far (a frame slot's resources are reused kFramesInFlight frames later).
    virtual uint64_t frameNumber() const = 0;
    // CPU time (ms) the backend spent translating the last frame's command list into native commands
    // (part of what recording a frame costs, measured apart because it runs at submit).
    virtual double lastTranslateMs() const = 0;
    /// Where the CPU spent the last frame inside the backend (ms): waiting for the GPU to finish the
    /// frame that used this slot, waiting for a swapchain image, translating the commands, submitting,
    /// presenting (with vsync on, the wait for the display). The performance statistics read it.
    struct FrameTimes {
        double waitGpuMs = 0, acquireMs = 0, translateMs = 0, submitMs = 0, presentMs = 0;
        // What the GPU did for an earlier frame, from timestamps around everything that frame sent; read when this frame began
        // (Vulkan).
        uint64_t gpuFrame = UINT64_MAX;  // that frame's number (frameNumber() while it was recorded); UINT64_MAX: nothing new
        double gpuMs = 0;                // its work, without what the GPU waited for in the middle of it (the window's image)
        double gpuTargetMs = 0;          // of it the pass on the window's image: the UI
        double gpuIntervalMs = 0;        // from the end of the frame before to its end (0: unknown); the rest of it the GPU was idle
        double gpuQueueMs = -1;          // from its submit to its first work: what stood before it in the queue (-1: unknown)
    };
    const FrameTimes& frameTimes() const { return frameTimes_; }
    /// GPU memory of the process (bytes): in use, and what the driver lets it use (0 = unknown). On
    /// Vulkan from the allocator's heap budgets (exact with VK_EXT_memory_budget), on WebGPU the sum of
    /// the buffers and textures the device made (the API has no budget).
    struct MemoryInfo {
        uint64_t used = 0, budget = 0;
    };
    virtual MemoryInfo memoryInfo() const { return {}; }
    /// The same per memory heap (Vulkan: the heaps the driver reports; WebGPU: one).
    struct HeapInfo {
        uint64_t used = 0, budget = 0, size = 0;
        bool deviceLocal = true;
    };
    virtual std::vector<HeapInfo> memoryHeaps() const {
        const MemoryInfo m = memoryInfo();
        return {HeapInfo{m.used, m.budget, m.budget, true}};
    }
    /// The GPU's timestamp clock against the CPU's: a GPU time (ns, with timestampPeriodNs applied) and
    /// the std::chrono::steady_clock time (ns since its epoch) read at the same moment. False when the
    /// device cannot (Vulkan without VK_KHR / EXT_calibrated_timestamps, WebGPU): the profiler's GPU
    /// track then estimates from submitTime().
    virtual bool calibrateTimestamps(uint64_t& gpuNs, int64_t& cpuNs) {
        (void)gpuNs;
        (void)cpuNs;
        return false;
    }
    /// When the CPU submitted the frame last recorded into slot `frameIndex` (steady_clock ns since its epoch).
    int64_t submitTime(uint32_t frameIndex) const { return submitTimes_[frameIndex % kFramesInFlight]; }

protected:
    virtual Buffer createBufferImpl(const BufferDesc& desc) = 0;
    virtual void destroyBufferImpl(Buffer buffer) = 0;
    virtual Texture createTextureImpl(const TextureDesc& desc) = 0;
    virtual void destroyTextureImpl(Texture texture) = 0;
    virtual TextureView createViewImpl(Texture texture, const ViewDesc& desc) = 0;
    virtual void destroyViewImpl(TextureView view) = 0;
    virtual ShaderModule createShaderImpl(const ShaderCode& code, const char* name) = 0;
    virtual void destroyShaderImpl(ShaderModule module) = 0;
    virtual ResourceSetLayout createSetLayoutImpl(std::span<const ResourceBinding> bindings) = 0;
    virtual void destroySetLayoutImpl(ResourceSetLayout layout) = 0;
    virtual PipelineLayout createPipelineLayoutImpl(const PipelineLayoutDesc& desc) = 0;
    virtual void destroyPipelineLayoutImpl(PipelineLayout layout) = 0;
    virtual Pipeline createGraphicsPipelineImpl(const GraphicsPipelineDesc& desc) = 0;
    virtual Pipeline createComputePipelineImpl(const ComputePipelineDesc& desc) = 0;
    virtual void destroyPipelineImpl(Pipeline pipeline) = 0;
    virtual ResourceSetPool createSetPoolImpl(uint32_t maxSets, std::span<const PoolSize> sizes, bool freeable) = 0;
    virtual void destroySetPoolImpl(ResourceSetPool pool) = 0;
    virtual void resetSetPoolImpl(ResourceSetPool pool) = 0;
    virtual ResourceSet allocateSetImpl(ResourceSetPool pool, ResourceSetLayout layout) = 0;
    virtual void freeSetImpl(ResourceSetPool pool, ResourceSet set) = 0;
    virtual void updateSetImpl(ResourceSet set, std::span<const ResourceWrite> writes) = 0;
    virtual ResourceSet createTableImpl(ResourceSetLayout layout, uint32_t size) {
        (void)layout;
        (void)size;
        return {};
    }
    virtual void destroyTableImpl(ResourceSet table) { (void)table; }
    virtual AccelerationStructure createAccelerationStructureImpl(const AccelerationStructureDesc& desc) {
        (void)desc;
        return {};
    }
    virtual void destroyAccelerationStructureImpl(AccelerationStructure structure) { (void)structure; }
    // Background compilation (Caps::backgroundPipelines): a record in the Pending state whose
    // compile job the backend gives to runPipelineJob(). Backends without it never get these calls.
    virtual Pipeline createGraphicsPipelineAsyncImpl(const GraphicsPipelineDesc& desc) { return createGraphicsPipelineImpl(desc); }
    virtual Pipeline createComputePipelineAsyncImpl(const ComputePipelineDesc& desc) { return createComputePipelineImpl(desc); }
    /// Backends: queue a compile job on the pipeline threads. `job` returns the compile time (ms) and
    /// whether the driver's cache had it (1 / 0 / -1 unknown). The job id lets waitPipelineJob() run
    /// it on the calling thread when it has not started yet (a frame that needs it now).
    struct PipelineJobResult {
        double ms = 0;
        int8_t cacheHit = -1;
        bool ok = true;
    };
    uint64_t queuePipelineJob(std::function<PipelineJobResult()> job);
    /// Waits for (or runs now) a queued job. Called while translating a command list that binds a
    /// pipeline still being compiled.
    void waitPipelineJob(uint64_t job);
    /// Backends: the persistent cache writes itself in the background (a job on the pipeline threads).
    void queuePipelineTask(std::function<void()> task);
    /// Backends: before destroying the device — finishes every job.
    void stopPipelineThreads();
    /// Pipelines are being made inside an rhi::AsyncPipelines scope (a warm-up, a warm-up frame).
    bool inAsyncScope() const { return asyncScopes_ > 0; }
    /// Backends that make native pipelines when they are first drawn (WebGPU): one was compiled now.
    /// cacheHit: whether it came from the persistent cache (1 / 0 / -1 unknown).
    void noteLatePipeline(const char* name, double ms, int8_t cacheHit = -1, std::source_location where = std::source_location::current());
    /// Pipelines made since the cache was last written (the backend writes it when there are new ones).
    uint64_t pipelinesSinceSave() const;
    void markPipelineCacheSaved();

    // Gives a new object its name in the native API (graphics debuggers). Called only when
    // Caps::debugMarkers is on and the object has a name.
    virtual void nameObject(ObjectType type, uint64_t handle, const char* name) {
        (void)type;
        (void)handle;
        (void)name;
    }

    Caps caps_;
    FrameTimes frameTimes_;
    int8_t lastCacheHit_ = -1;  // backends: what the last immediate creation reported (1 / 0 / -1 unknown)
    int64_t submitTimes_[kFramesInFlight] = {};  // set by the backends at submit

private:
    friend class AsyncPipelines;
    struct PipelineLibrary;  // PipelineLibrary.cpp: keys, statistics, the pipeline threads
    std::unique_ptr<PipelineLibrary> pipelines_;
    std::atomic<PipelinePhase> phase_{PipelinePhase::Loading};
    int asyncScopes_ = 0;  // AsyncPipelines scopes open (the thread that creates pipelines)
    void notePipeline(Pipeline p, uint64_t key, const char* name, bool background, double ms, int8_t cacheHit, const std::source_location& where);
    std::unique_ptr<DebugRegistry> debug_;
    ResourceSet lastSet_;           // the latest allocateSet: whether it is recorded (updateSet right after skips the registry)
    bool lastSetRecorded_ = false;
};

/// Pipelines made inside this scope (with PipelineMode::Default) are compiled on the pipeline
/// threads: a warm-up asks every module for its pipelines inside one, and they compile side by side.
///
///   { rhi::AsyncPipelines async(device); renderer.prewarm(...); }  // returns at once
///   while (device.pendingPipelines()) drawLoadingScreen(...);
class AsyncPipelines {
public:
    explicit AsyncPipelines(Device& device) : device_(device) { ++device_.asyncScopes_; }
    ~AsyncPipelines() { --device_.asyncScopes_; }
    AsyncPipelines(const AsyncPipelines&) = delete;
    AsyncPipelines& operator=(const AsyncPipelines&) = delete;

private:
    Device& device_;
};

// What happened when the GPU was lost (VK_ERROR_DEVICE_LOST, a removed device): the last action of
// a debugging tool that put work on the GPU (the Frame Debugger's replays, pixel history) and what
// the backend could find out (VK_EXT_device_fault). Nothing here runs per frame.
namespace diagnostics {
/// What a tool is doing on the GPU now, e.g. "Frame Debugger: replay of 'Bloom Down #3' up to
/// command 12" ("" = nothing). Logged when the device is lost.
void setToolAction(std::string_view action);
std::string toolAction();
/// Backends: the device was lost (logged once with the tool action; the handler runs once).
void deviceLost(std::string_view backendDetails);
bool deviceWasLost();
/// Runs once when the device is lost (the editor keeps a note for its next start).
void setDeviceLostHandler(std::function<void(const std::string& toolAction, const std::string& details)> handler);
}  // namespace diagnostics

}  // namespace me::rhi
