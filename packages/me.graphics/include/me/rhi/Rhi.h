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

// ============================================================================== enums
// Values are Vulkan's (the Vulkan backend casts; others translate with tables).

enum class Format : uint32_t {
    Undefined = 0,
    R8Unorm = 9,
    R8Uint = 13,
    RG8Unorm = 16,
    RGBA8Unorm = 37,
    RGBA8Srgb = 43,
    BGRA8Unorm = 44,
    BGRA8Srgb = 50,
    RGB10A2Unorm = 64,
    R16Float = 76,
    RG16Float = 83,
    RGBA16Float = 97,
    R32Uint = 98,
    R32Float = 100,
    RG32Float = 103,
    RGB32Float = 106,
    RGBA32Float = 109,
    RG11B10Float = 122,
    D16Unorm = 124,
    X8D24Unorm = 125,
    D32Float = 126,
    D16UnormS8Uint = 128,
    D24UnormS8Uint = 129,
    D32FloatS8Uint = 130,
};
bool isDepthFormat(Format f);
bool hasStencil(Format f);
uint32_t bytesPerPixel(Format f);  // uncompressed formats (4 for unknown ones)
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
};

struct ComputePipelineDesc {
    ShaderModule shader;
    const char* entry = "main";
    PipelineLayout layout;
    const char* name = nullptr;
    uint64_t asset = 0;  // the asset it was made from (VFX Graph), 0 = engine shaders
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

struct PoolSize {
    ResourceType type = ResourceType::UniformBuffer;
    uint32_t count = 0;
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
    bool bufferDeviceAddress = false;  // Full only
    bool timestamps = false;           // GPU timing of passes
    float timestampPeriodNs = 1.0f;
    uint32_t uniformOffsetAlignment = 256;  // dynamic / bound uniform buffer offsets
    uint32_t storageOffsetAlignment = 256;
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

    // ---- resource sets
    // freeable: sets can be freed one by one (freeSet), else only all at once (resetSetPool).
    ResourceSetPool createSetPool(uint32_t maxSets, std::span<const PoolSize> sizes, bool freeable = false);
    void destroySetPool(ResourceSetPool pool);  // deferred
    void resetSetPool(ResourceSetPool pool);    // the GPU must be done with its sets
    // A set from the pool; none when the pool is full (allocate from another one).
    ResourceSet allocateSet(ResourceSetPool pool, ResourceSetLayout layout);
    void freeSet(ResourceSetPool pool, ResourceSet set);
    void updateSet(ResourceSet set, std::span<const ResourceWrite> writes);

    // ---- GPU timing
    virtual QueryPool createTimestampPool(uint32_t count) = 0;
    virtual void destroyQueryPool(QueryPool pool) = 0;  // deferred
    // Timestamps in ticks (Caps::timestampPeriodNs); false when not available yet.
    virtual bool timestamps(QueryPool pool, uint32_t first, uint32_t count, uint64_t* out) = 0;

    // ---- work
    // Runs `fn` once the GPU is done with everything submitted so far (deferred destruction).
    virtual void defer(std::function<void()> fn) = 0;
    // Waits for the GPU and runs every deferred destruction now.
    virtual void flushDeferred() = 0;
    // Records commands into a one-off list, submits it and waits for it (uploads, setup).
    virtual void immediate(const std::function<void(CommandList&)>& record) = 0;
    // Records commands into a one-off list and submits it without waiting: a ticket to ask about with
    // finished() (debugging tools that must not freeze the editor: Frame Debugger replays, pixel
    // history, readbacks). Not for frame work. Objects the list uses stay alive until it finished
    // (deferred destruction after it is safe: a later frame's fence covers it). Backends without it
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
    // Gives a new object its name in the native API (graphics debuggers). Called only when
    // Caps::debugMarkers is on and the object has a name.
    virtual void nameObject(ObjectType type, uint64_t handle, const char* name) {
        (void)type;
        (void)handle;
        (void)name;
    }

    Caps caps_;
    FrameTimes frameTimes_;
    int64_t submitTimes_[kFramesInFlight] = {};  // set by the backends at submit

private:
    std::unique_ptr<DebugRegistry> debug_;
    ResourceSet lastSet_;           // the latest allocateSet: whether it is recorded (updateSet right after skips the registry)
    bool lastSetRecorded_ = false;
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
