#pragma once
// A command list: what a frame (or a one-off upload) asks the GPU to do, recorded as plain commands
// into a buffer that is reused from frame to frame (no allocation once it has grown), and
// translated by the backend in one call per list (Vulkan: one vkCmd* per command, the same calls the
// renderer made before the RHI existed).
//
// Methods are inline and not virtual: recording a draw costs a bounds check and a small copy, never
// a virtual call or a branch on the backend (docs/design/rhi.md, "Lista polece?? i brak narzutu na draw").
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <vector>

#include "me/rhi/Rhi.h"

namespace me::rhi {

// ------------------------------------------------------------------------------ the commands
// What backends read (CommandList::Reader). Every command starts with a Header; arrays follow the
// fixed part. Sizes are multiples of 8 bytes.
namespace cmd {

enum class Op : uint16_t {
    BindPipeline,
    BindSets,
    PushConstants,
    BindVertexBuffers,
    BindIndexBuffer,
    Draw,
    DrawIndexed,
    DrawIndirect,
    DrawIndexedIndirect,
    Dispatch,
    DispatchIndirect,
    SetViewport,
    SetScissor,
    BeginRendering,
    EndRendering,
    Barrier,
    CopyBuffer,
    CopyBufferToTexture,
    CopyTextureToBuffer,
    CopyTexture,
    FillBuffer,
    UpdateBuffer,
    ClearColor,
    ClearDepth,
    ClearAttachments,
    ResetQueries,
    WriteTimestamp,
    Native,
};

struct Header {
    Op op;
    uint16_t pad = 0;
    uint32_t bytes;  // the whole command, header included
};

struct BindPipeline {
    BindPoint point;
    uint32_t pad;
    Pipeline pipeline;
};
struct BindSets {  // + ResourceSet[setCount] + uint32_t[offsetCount]
    BindPoint point;
    uint32_t firstSet;
    PipelineLayout layout;
    uint32_t setCount;
    uint32_t offsetCount;
};
struct PushConstants {  // + bytes[size]
    PipelineLayout layout;
    ShaderStages stages;
    uint32_t offset;
    uint32_t size;
    uint32_t pad;
};
struct BindVertexBuffers {  // + Buffer[count] + uint64_t[count]
    uint32_t first;
    uint32_t count;
};
struct BindIndexBuffer {
    Buffer buffer;
    uint64_t offset;
    IndexType type;
    uint32_t pad;
};
struct Draw {
    uint32_t vertexCount, instanceCount, firstVertex, firstInstance;
};
struct DrawIndexed {
    uint32_t indexCount, instanceCount, firstIndex;
    int32_t vertexOffset;
    uint32_t firstInstance;
    uint32_t pad;
};
struct DrawIndirect {
    Buffer buffer;
    uint64_t offset;
    uint32_t drawCount, stride;
};
struct Dispatch {
    uint32_t x, y, z, pad;
};
struct DispatchIndirect {
    Buffer buffer;
    uint64_t offset;
};
struct BarrierCmd {  // + TextureBarrier[textures] + BufferBarrier[buffers] + MemoryBarrier[memory]
    uint32_t textures, buffers, memory, pad;
};
struct CopyBuffer {  // + BufferCopy[count]
    Buffer src, dst;
    uint32_t count, pad;
};
struct CopyBufferTexture {  // + BufferTextureCopy[count]
    Buffer buffer;
    Texture texture;
    Layout layout;
    uint32_t count;
};
struct CopyTexture {  // + TextureCopy[count]
    Texture src, dst;
    Layout srcLayout, dstLayout;
    uint32_t count, pad;
};
struct FillBuffer {
    Buffer buffer;
    uint64_t offset, size;
    uint32_t value, pad;
};
struct UpdateBuffer {  // + bytes[size]
    Buffer buffer;
    uint64_t offset;
    uint32_t size, pad;
};
struct ClearColor {
    Texture texture;
    Layout layout;
    float color[4];
    uint32_t baseMip, mipCount, baseLayer, layerCount;
};
struct ClearDepth {
    Texture texture;
    Layout layout;
    float depth;
    uint32_t stencil;
    Aspect aspect;
};
struct ClearAttachments {  // + ClearAttachment[attachments] + ClearRect[rects]
    uint32_t attachments, rects;
};
struct ResetQueries {
    QueryPool pool;
    uint32_t first, count;
};
struct WriteTimestamp {
    QueryPool pool;
    Stages stages;
    uint32_t index, pad;
};
// A call with the backend's own command buffer, in order (Vulkan-only places, the UI renderer).
using NativeFn = void (*)(void* nativeCommands, void* user);
struct Native {
    NativeFn fn;
    void* user;
};

}  // namespace cmd

class CommandList {
public:
    CommandList() { words_.resize(4096); }

    // Forgets the commands, keeps the memory.
    void reset() { size_ = 0; }
    bool empty() const { return size_ == 0; }

    // ---- state
    void bindPipeline(BindPoint point, Pipeline pipeline) { put(cmd::Op::BindPipeline, cmd::BindPipeline{point, 0, pipeline}); }
    void bindSets(BindPoint point, PipelineLayout layout, uint32_t firstSet, std::span<const ResourceSet> sets,
                  std::span<const uint32_t> dynamicOffsets = {}) {
        uint8_t* p = begin(cmd::Op::BindSets, sizeof(cmd::BindSets) + sets.size_bytes() + dynamicOffsets.size_bytes());
        const cmd::BindSets c{point, firstSet, layout, static_cast<uint32_t>(sets.size()), static_cast<uint32_t>(dynamicOffsets.size())};
        p = write(p, &c, sizeof c);
        p = write(p, sets.data(), sets.size_bytes());
        write(p, dynamicOffsets.data(), dynamicOffsets.size_bytes());
    }
    void bindSets(BindPoint point, PipelineLayout layout, uint32_t firstSet, std::initializer_list<ResourceSet> sets,
                  std::initializer_list<uint32_t> dynamicOffsets = {}) {
        bindSets(point, layout, firstSet, std::span<const ResourceSet>(sets.begin(), sets.size()),
                 std::span<const uint32_t>(dynamicOffsets.begin(), dynamicOffsets.size()));
    }
    void pushConstants(PipelineLayout layout, ShaderStages stages, uint32_t offset, uint32_t size, const void* data) {
        uint8_t* p = begin(cmd::Op::PushConstants, sizeof(cmd::PushConstants) + size);
        const cmd::PushConstants c{layout, stages, offset, size, 0};
        p = write(p, &c, sizeof c);
        write(p, data, size);
    }
    void bindVertexBuffers(uint32_t first, std::span<const Buffer> buffers, std::span<const uint64_t> offsets) {
        uint8_t* p = begin(cmd::Op::BindVertexBuffers, sizeof(cmd::BindVertexBuffers) + buffers.size_bytes() + buffers.size() * sizeof(uint64_t));
        const cmd::BindVertexBuffers c{first, static_cast<uint32_t>(buffers.size())};
        p = write(p, &c, sizeof c);
        p = write(p, buffers.data(), buffers.size_bytes());
        write(p, offsets.data(), buffers.size() * sizeof(uint64_t));
    }
    void bindVertexBuffer(uint32_t binding, Buffer buffer, uint64_t offset = 0) {
        bindVertexBuffers(binding, std::span<const Buffer>(&buffer, 1), std::span<const uint64_t>(&offset, 1));
    }
    void bindIndexBuffer(Buffer buffer, uint64_t offset, IndexType type) { put(cmd::Op::BindIndexBuffer, cmd::BindIndexBuffer{buffer, offset, type, 0}); }
    void setViewport(const Viewport& v) { put(cmd::Op::SetViewport, v); }
    void setScissor(const Rect& r) { put(cmd::Op::SetScissor, r); }

    // ---- work
    void draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        put(cmd::Op::Draw, cmd::Draw{vertexCount, instanceCount, firstVertex, firstInstance});
    }
    void drawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
        put(cmd::Op::DrawIndexed, cmd::DrawIndexed{indexCount, instanceCount, firstIndex, vertexOffset, firstInstance, 0});
    }
    void drawIndirect(Buffer buffer, uint64_t offset, uint32_t drawCount, uint32_t stride) {
        put(cmd::Op::DrawIndirect, cmd::DrawIndirect{buffer, offset, drawCount, stride});
    }
    void drawIndexedIndirect(Buffer buffer, uint64_t offset, uint32_t drawCount, uint32_t stride) {
        put(cmd::Op::DrawIndexedIndirect, cmd::DrawIndirect{buffer, offset, drawCount, stride});
    }
    void dispatch(uint32_t x, uint32_t y, uint32_t z) { put(cmd::Op::Dispatch, cmd::Dispatch{x, y, z, 0}); }
    void dispatchIndirect(Buffer buffer, uint64_t offset) { put(cmd::Op::DispatchIndirect, cmd::DispatchIndirect{buffer, offset}); }

    // ---- render passes (the render graph begins and ends them for raster passes)
    void beginRendering(const RenderingInfo& info) { put(cmd::Op::BeginRendering, info); }
    void endRendering() { begin(cmd::Op::EndRendering, 0); }

    // ---- synchronization
    void barrier(std::span<const TextureBarrier> textures, std::span<const BufferBarrier> buffers = {},
                 std::span<const MemoryBarrier> memory = {}) {
        if (textures.empty() && buffers.empty() && memory.empty()) return;
        uint8_t* p = begin(cmd::Op::Barrier, sizeof(cmd::BarrierCmd) + textures.size_bytes() + buffers.size_bytes() + memory.size_bytes());
        const cmd::BarrierCmd c{static_cast<uint32_t>(textures.size()), static_cast<uint32_t>(buffers.size()), static_cast<uint32_t>(memory.size()), 0};
        p = write(p, &c, sizeof c);
        p = write(p, textures.data(), textures.size_bytes());
        p = write(p, buffers.data(), buffers.size_bytes());
        write(p, memory.data(), memory.size_bytes());
    }
    void barrier(const TextureBarrier& t) { barrier(std::span<const TextureBarrier>(&t, 1)); }
    void barrier(const BufferBarrier& b) { barrier({}, std::span<const BufferBarrier>(&b, 1)); }
    void barrier(const MemoryBarrier& m) { barrier({}, {}, std::span<const MemoryBarrier>(&m, 1)); }

    // ---- transfers
    void copyBuffer(Buffer src, Buffer dst, std::span<const BufferCopy> regions) {
        uint8_t* p = begin(cmd::Op::CopyBuffer, sizeof(cmd::CopyBuffer) + regions.size_bytes());
        const cmd::CopyBuffer c{src, dst, static_cast<uint32_t>(regions.size()), 0};
        p = write(p, &c, sizeof c);
        write(p, regions.data(), regions.size_bytes());
    }
    void copyBuffer(Buffer src, Buffer dst, const BufferCopy& region) { copyBuffer(src, dst, std::span<const BufferCopy>(&region, 1)); }
    void copyBufferToTexture(Buffer src, Texture dst, Layout layout, std::span<const BufferTextureCopy> regions) {
        copyBT(cmd::Op::CopyBufferToTexture, src, dst, layout, regions);
    }
    void copyTextureToBuffer(Texture src, Layout layout, Buffer dst, std::span<const BufferTextureCopy> regions) {
        copyBT(cmd::Op::CopyTextureToBuffer, dst, src, layout, regions);
    }
    void copyTexture(Texture src, Layout srcLayout, Texture dst, Layout dstLayout, std::span<const TextureCopy> regions) {
        uint8_t* p = begin(cmd::Op::CopyTexture, sizeof(cmd::CopyTexture) + regions.size_bytes());
        const cmd::CopyTexture c{src, dst, srcLayout, dstLayout, static_cast<uint32_t>(regions.size()), 0};
        p = write(p, &c, sizeof c);
        write(p, regions.data(), regions.size_bytes());
    }
    void fillBuffer(Buffer buffer, uint64_t offset, uint64_t size, uint32_t value) {
        put(cmd::Op::FillBuffer, cmd::FillBuffer{buffer, offset, size, value, 0});
    }
    // Small updates (at most 65536 bytes, a multiple of 4): the data is copied into the list.
    void updateBuffer(Buffer buffer, uint64_t offset, uint32_t size, const void* data) {
        uint8_t* p = begin(cmd::Op::UpdateBuffer, sizeof(cmd::UpdateBuffer) + size);
        const cmd::UpdateBuffer c{buffer, offset, size, 0};
        p = write(p, &c, sizeof c);
        write(p, data, size);
    }
    void clearColor(Texture texture, Layout layout, const float color[4], uint32_t baseMip = 0, uint32_t mipCount = UINT32_MAX,
                    uint32_t baseLayer = 0, uint32_t layerCount = UINT32_MAX) {
        cmd::ClearColor c{texture, layout, {color[0], color[1], color[2], color[3]}, baseMip, mipCount, baseLayer, layerCount};
        put(cmd::Op::ClearColor, c);
    }
    void clearDepth(Texture texture, Layout layout, float depth, uint32_t stencil = 0, Aspect aspects = aspect::Depth) {
        put(cmd::Op::ClearDepth, cmd::ClearDepth{texture, layout, depth, stencil, aspects});
    }
    // Inside a render pass: clears parts of the bound targets.
    void clearAttachments(std::span<const ClearAttachment> attachments, std::span<const ClearRect> rects) {
        uint8_t* p = begin(cmd::Op::ClearAttachments, sizeof(cmd::ClearAttachments) + attachments.size_bytes() + rects.size_bytes());
        const cmd::ClearAttachments c{static_cast<uint32_t>(attachments.size()), static_cast<uint32_t>(rects.size())};
        p = write(p, &c, sizeof c);
        p = write(p, attachments.data(), attachments.size_bytes());
        write(p, rects.data(), rects.size_bytes());
    }

    // ---- GPU timing
    void resetQueries(QueryPool pool, uint32_t first, uint32_t count) { put(cmd::Op::ResetQueries, cmd::ResetQueries{pool, first, count}); }
    void writeTimestamp(Stages stages, QueryPool pool, uint32_t index) { put(cmd::Op::WriteTimestamp, cmd::WriteTimestamp{pool, stages, index, 0}); }

    // ---- escape hatch: `fn` gets the backend's own command buffer (Vulkan: VkCommandBuffer) at
    // this point of the list. Only for code marked Vulkan-only, and the UI renderer.
    void native(cmd::NativeFn fn, void* user) { put(cmd::Op::Native, cmd::Native{fn, user}); }

    // ---- reading (backends)
    class Reader {
    public:
        explicit Reader(const CommandList& list) : p_(list.bytes()), end_(list.bytes() + list.size_ * 8) {}
        bool next(cmd::Op& op, const uint8_t*& data) {
            if (p_ >= end_) return false;
            cmd::Header h;
            std::memcpy(&h, p_, sizeof h);
            op = h.op;
            data = p_ + sizeof(cmd::Header);
            p_ += h.bytes;
            return true;
        }

    private:
        const uint8_t* p_;
        const uint8_t* end_;
    };
    size_t sizeBytes() const { return size_ * 8; }

private:
    const uint8_t* bytes() const { return reinterpret_cast<const uint8_t*>(words_.data()); }

    // Room for a command with `payload` bytes after the header; returns where the payload goes.
    uint8_t* begin(cmd::Op op, size_t payload) {
        const size_t bytes = (sizeof(cmd::Header) + payload + 7) & ~size_t{7};
        const size_t words = bytes / 8;
        if (size_ + words > words_.size()) words_.resize(std::max(words_.size() * 2, size_ + words));
        uint8_t* p = reinterpret_cast<uint8_t*>(words_.data() + size_);
        const cmd::Header h{op, 0, static_cast<uint32_t>(bytes)};
        std::memcpy(p, &h, sizeof h);
        size_ += words;
        return p + sizeof(cmd::Header);
    }
    template <class T>
    void put(cmd::Op op, const T& value) {
        std::memcpy(begin(op, sizeof(T)), &value, sizeof(T));
    }
    static uint8_t* write(uint8_t* p, const void* data, size_t bytes) {
        if (bytes) std::memcpy(p, data, bytes);
        return p + bytes;
    }
    void copyBT(cmd::Op op, Buffer buffer, Texture texture, Layout layout, std::span<const BufferTextureCopy> regions) {
        uint8_t* p = begin(op, sizeof(cmd::CopyBufferTexture) + regions.size_bytes());
        const cmd::CopyBufferTexture c{buffer, texture, layout, static_cast<uint32_t>(regions.size())};
        p = write(p, &c, sizeof c);
        write(p, regions.data(), regions.size_bytes());
    }

    std::vector<uint64_t> words_;
    size_t size_ = 0;  // in words
};

// One texture barrier over every mip and layer (setup code, uploads).
inline void imageBarrier(CommandList& cmd, Texture texture, Aspect aspects, Layout from, Layout to, Stages srcStages, Access srcAccess,
                         Stages dstStages, Access dstAccess) {
    TextureBarrier b;
    b.texture = texture;
    b.aspect = aspects;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcStages = srcStages;
    b.srcAccess = srcAccess;
    b.dstStages = dstStages;
    b.dstAccess = dstAccess;
    cmd.barrier(b);
}

// Copies a 2D RGBA8 texture (mip 0, layer 0) to the CPU and waits for it (tests, screenshots).
// `layout` / `stages`: what the texture is in and used by before and after the copy.
std::vector<uint8_t> readTexture(Device& device, Texture texture, uint32_t width, uint32_t height, Layout layout = Layout::ShaderReadOnly,
                                 Stages stages = stage::FragmentShader);

// Typed access to a command's data (backends).
template <class T>
inline T readCmd(const uint8_t* data) {
    T value;
    std::memcpy(&value, data, sizeof(T));
    return value;
}

}  // namespace me::rhi
