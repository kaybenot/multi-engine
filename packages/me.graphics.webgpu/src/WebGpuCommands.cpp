// Translates an rhi::CommandList into a WebGPU command encoder (WebGpuDevice::translate): one walk over
// the list. Render passes become render pass encoders; dispatches go into a compute pass opened when
// the first one comes and closed by the next command that cannot be inside it. Pipelines and bind
// groups are chosen right before each draw / dispatch from what is bound (WebGpuDevice.h).
#include <algorithm>
#include <cstring>
#include <tuple>
#include <vector>

#include "WebGpuDevice.h"
#include "me/core/Log.h"

namespace me::webgpu {

namespace {

template <class T>
T* rec(uint64_t value) {
    return reinterpret_cast<T*>(static_cast<uintptr_t>(value));
}
uint64_t alignUp(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

WGPULoadOp loadOp(rhi::LoadOp op) { return op == rhi::LoadOp::Load ? WGPULoadOp_Load : WGPULoadOp_Clear; }
WGPUStoreOp storeOp(rhi::StoreOp op) { return op == rhi::StoreOp::DontCare ? WGPUStoreOp_Discard : WGPUStoreOp_Store; }

WGPUTextureAspect aspectOf(rhi::Aspect a, rhi::Format f) {
    if (a == rhi::aspect::Stencil) return WGPUTextureAspect_StencilOnly;
    if (a == rhi::aspect::Depth && rhi::hasStencil(f)) return WGPUTextureAspect_DepthOnly;
    return WGPUTextureAspect_All;
}

void warnOnce(bool& flag, const char* what) {
    if (!flag) logWarn("WebGPU: {}", what);
    flag = true;
}

}  // namespace

class Translator {
public:
    explicit Translator(WebGpuDevice& device) : d_(device) {}

    void run(const rhi::CommandList& list, WGPUCommandEncoder encoder, uint32_t segment) {
        // the state of the previous list goes (the vectors keep their memory)
        enc_ = encoder;
        seg_ = segment;
        pass_ = nullptr;
        computePass_ = nullptr;
        for (Bindings* b : {&graphics_, &compute_}) {
            b->pipeline = nullptr;
            for (BoundSet& s : b->sets) {
                s.set = nullptr;
                s.offsets.clear();
            }
            b->pushDirty = true;
            b->pushOffset = 0;
            b->resetApplied();
            b->layouts = {};
            b->promote = {};
        }
        vertexBuffers_ = {};
        labels_.clear();
        pendingEncoderPops_ = 0;
        index_ = nullptr;
        indexApplied_ = false;
        pendingBegin_ = {};
        // the commands indexed first: timestamps around a pass go into the pass itself (see timestampFor)
        commands_ = &d_.commandIndex_;
        commands_->clear();
        rhi::CommandList::Reader reader(list);
        rhi::cmd::Op op;
        const uint8_t* data = nullptr;
        while (reader.next(op, data)) commands_->push_back({op, data, false});
        for (at_ = 0; at_ < commands_->size(); ++at_) {
            const auto& c = (*commands_)[at_];
            if (!c.consumed) command(c.op, c.data);
            else if (c.op == rhi::cmd::Op::WriteTimestamp) endCompute();  // the end of the pass that wrote it
        }
        endCompute();
        if (pass_) endRenderPass();
        // debug groups left open by the list
        for (LabelIn in : labels_)
            if (in == LabelIn::Encoder) wgpuCommandEncoderPopDebugGroup(enc_);
        labels_.clear();
        for (; pendingEncoderPops_; --pendingEncoderPops_) wgpuCommandEncoderPopDebugGroup(enc_);
        // timestamps: resolved into the pool's readback buffer (read when the submit is done)
        for (QueryPoolRec* q : d_.queryPools_) {
            if (std::find(q->written.begin(), q->written.end(), true) == q->written.end()) continue;
            if (q->readbacks[seg_].mapping) {  // a browser has not answered the last read yet: these values are lost
                std::fill(q->written.begin(), q->written.end(), false);
                continue;
            }
            wgpuCommandEncoderResolveQuerySet(enc_, q->set, 0, q->count, q->resolve, 0);
            // only the queries this list wrote (the others belong to a frame still in flight)
            for (uint32_t i = 0; i < q->count;) {
                if (!q->written[i]) {
                    ++i;
                    continue;
                }
                uint32_t end = i;
                while (end < q->count && q->written[end]) ++end;
                wgpuCommandEncoderCopyBufferToBuffer(enc_, q->resolve, uint64_t{i} * 8, q->readbacks[seg_].buffer, uint64_t{i} * 8, uint64_t{end - i} * 8);
                i = end;
            }
            q->readbacks[seg_].written = q->written;
            q->readbacks[seg_].pendingSubmit = d_.submits_ + 1;
            std::fill(q->written.begin(), q->written.end(), false);
        }
        // the push constant blocks this list wrote
        if (const uint64_t used = d_.pushUsed_[seg_])
            wgpuQueueWriteBuffer(d_.queue_, d_.pushRing_, seg_ * d_.pushSegmentBytes_, d_.pushShadow_.data() + seg_ * d_.pushSegmentBytes_, used);
    }

private:
    struct BoundSet {
        SetRec* set = nullptr;
        std::vector<uint32_t> offsets;
    };
    struct Bindings {
        PipelineRec* pipeline = nullptr;
        std::array<BoundSet, 4> sets;
        std::array<uint8_t, 256> push{};
        bool pushDirty = true;
        uint64_t pushOffset = 0;
        // what the current pass encoder has
        const PipelineRec::Variant* appliedVariant = nullptr;
        std::array<WGPUBindGroup, 4> appliedGroups{};
        std::array<std::vector<uint32_t>, 4> appliedOffsets;
        // layouts chosen per group (kept while the pipeline and the set's contents stay the same)
        struct LayoutChoice {
            PipelineRec* pipeline = nullptr;
            SetRec* set = nullptr;
            uint64_t version = 0;
            uint64_t promote = 0;
            WGPUBindGroupLayout layout = nullptr;
        };
        std::array<LayoutChoice, 4> layouts;
        std::array<uint64_t, 4> promote{};
        void resetApplied() {
            appliedVariant = nullptr;
            appliedGroups = {};
            for (auto& o : appliedOffsets) o.clear();
        }
    };

    void command(rhi::cmd::Op op, const uint8_t* d) {
        using rhi::cmd::Op;
        switch (op) {
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
                bindings(c.point).pipeline = rec<PipelineRec>(c.pipeline.value);
                break;
            }
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                const uint8_t* p = d + sizeof(rhi::cmd::BindSets);
                Bindings& b = bindings(c.point);
                std::vector<rhi::ResourceSet> sets(c.setCount);
                std::memcpy(sets.data(), p, c.setCount * sizeof(rhi::ResourceSet));
                const uint32_t* offsets = reinterpret_cast<const uint32_t*>(p + c.setCount * sizeof(rhi::ResourceSet));
                // the dynamic offsets belong to the sets in order: each takes as many as its layout has
                uint32_t used = 0;
                for (uint32_t i = 0; i < c.setCount && c.firstSet + i < 4; ++i) {
                    BoundSet& s = b.sets[c.firstSet + i];
                    s.set = rec<SetRec>(sets[i].value);
                    const size_t n = s.set ? s.set->layout->dynamicBindings.size() : 0;
                    s.offsets.assign(n, 0);
                    for (size_t k = 0; k < n && used < c.offsetCount; ++k) s.offsets[k] = offsets[used++];
                }
                break;
            }
            case Op::PushConstants: {
                const auto c = rhi::readCmd<rhi::cmd::PushConstants>(d);
                // one block for both bind points (the RHI's push constants belong to the layout, not the point)
                for (Bindings* b : {&graphics_, &compute_}) {
                    if (c.offset + c.size <= b->push.size()) std::memcpy(b->push.data() + c.offset, d + sizeof(rhi::cmd::PushConstants), c.size);
                    b->pushDirty = true;
                }
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                const uint8_t* p = d + sizeof(rhi::cmd::BindVertexBuffers);
                for (uint32_t i = 0; i < c.count && c.first + i < vertexBuffers_.size(); ++i) {
                    rhi::Buffer buffer;
                    uint64_t offset = 0;
                    std::memcpy(&buffer, p + i * sizeof(rhi::Buffer), sizeof buffer);
                    std::memcpy(&offset, p + c.count * sizeof(rhi::Buffer) + i * sizeof(uint64_t), sizeof offset);
                    VertexBuffer& vb = vertexBuffers_[c.first + i];
                    vb.buffer = rec<BufferRec>(buffer.value);
                    vb.offset = offset;
                    vb.applied = false;
                }
                break;
            }
            case Op::BindIndexBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::BindIndexBuffer>(d);
                index_ = rec<BufferRec>(c.buffer.value);
                indexOffset_ = c.offset;
                indexFormat_ = c.type == rhi::IndexType::Uint16 ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;
                indexApplied_ = false;
                break;
            }
            case Op::Draw: {
                const auto c = rhi::readCmd<rhi::cmd::Draw>(d);
                if (prepareDraw()) wgpuRenderPassEncoderDraw(pass_, c.vertexCount, c.instanceCount, c.firstVertex, c.firstInstance);
                break;
            }
            case Op::DrawIndexed: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndexed>(d);
                if (prepareDraw(true))
                    wgpuRenderPassEncoderDrawIndexed(pass_, c.indexCount, c.instanceCount, c.firstIndex, c.vertexOffset, c.firstInstance);
                break;
            }
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>(d);
                const bool indexed = op == Op::DrawIndexedIndirect;
                BufferRec* b = rec<BufferRec>(c.buffer.value);
                if (!b || !prepareDraw(indexed)) break;
                while (nextIndirectCopy_ < indirectCopies_.size() && indirectCopies_[nextIndirectCopy_].command < at_) ++nextIndirectCopy_;
                const bool copied = nextIndirectCopy_ < indirectCopies_.size() && indirectCopies_[nextIndirectCopy_].command == at_;
                for (uint32_t i = 0; i < c.drawCount; ++i) {
                    WGPUBuffer buffer = b->buffer;
                    uint64_t offset = c.offset + uint64_t{i} * c.stride;
                    if (copied) {
                        const IndirectCopy& copy = indirectCopies_[nextIndirectCopy_];
                        buffer = copy.buffer;
                        offset = copy.offset + uint64_t{i} * c.stride;
                    }
                    if (indexed) wgpuRenderPassEncoderDrawIndexedIndirect(pass_, buffer, offset);
                    else wgpuRenderPassEncoderDrawIndirect(pass_, buffer, offset);
                }
                break;
            }
            case Op::Dispatch: {
                const auto c = rhi::readCmd<rhi::cmd::Dispatch>(d);
                if (prepareDispatch()) wgpuComputePassEncoderDispatchWorkgroups(computePass_, c.x, c.y, c.z);
                break;
            }
            case Op::DispatchIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DispatchIndirect>(d);
                BufferRec* b = rec<BufferRec>(c.buffer.value);
                if (!b || pass_) break;
                endCompute();
                const auto [args, at] = copyArguments(b, c.offset, 12);
                if (prepareDispatch()) wgpuComputePassEncoderDispatchWorkgroupsIndirect(computePass_, args, at);
                break;
            }
            case Op::SetViewport: {
                const auto v = rhi::readCmd<rhi::Viewport>(d);
                if (pass_) wgpuRenderPassEncoderSetViewport(pass_, v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth);
                break;
            }
            case Op::SetScissor: {
                const auto r = rhi::readCmd<rhi::Rect>(d);
                if (!pass_) break;
                const uint32_t x = static_cast<uint32_t>(std::max(r.x, 0)), y = static_cast<uint32_t>(std::max(r.y, 0));
                const uint32_t w = x >= passWidth_ ? 0 : std::min(r.width, passWidth_ - x), h = y >= passHeight_ ? 0 : std::min(r.height, passHeight_ - y);
                wgpuRenderPassEncoderSetScissorRect(pass_, x, y, w, h);
                break;
            }
            case Op::BeginRendering: beginRenderPass(rhi::readCmd<rhi::RenderingInfo>(d)); break;
            case Op::EndRendering:
                if (pass_) endRenderPass();
                break;
            case Op::Barrier: break;  // WebGPU tracks usage itself
            case Op::CopyBuffer: copyBuffer(d); break;
            case Op::CopyBufferToTexture: copyBufferToTexture(d); break;
            case Op::CopyTextureToBuffer: copyTextureToBuffer(d); break;
            case Op::CopyTexture: copyTexture(d); break;
            case Op::FillBuffer: fillBuffer(rhi::readCmd<rhi::cmd::FillBuffer>(d)); break;
            case Op::UpdateBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::UpdateBuffer>(d);
                BufferRec* b = rec<BufferRec>(c.buffer.value);
                if (!b || !c.size) break;
                outsidePasses();
                const auto [staging, offset] = d_.stage(seg_, d + sizeof(rhi::cmd::UpdateBuffer), c.size);
                wgpuCommandEncoderCopyBufferToBuffer(enc_, staging, offset, b->buffer, c.offset, alignUp(c.size, 4));
                break;
            }
            case Op::ClearColor: clearColor(rhi::readCmd<rhi::cmd::ClearColor>(d)); break;
            case Op::ClearDepth: clearDepth(rhi::readCmd<rhi::cmd::ClearDepth>(d)); break;
            case Op::ClearAttachments: clearAttachments(d); break;
            case Op::ResetQueries: break;
            case Op::WriteTimestamp: {
                const auto c = rhi::readCmd<rhi::cmd::WriteTimestamp>(d);
                QueryPoolRec* q = rec<QueryPoolRec>(c.pool.value);
                if (!q || c.index >= q->count) break;
                if (pass_) {
                    static bool warned = false;
                    warnOnce(warned, "a timestamp inside a render pass is skipped");
                    break;
                }
                endCompute();
                q->written[c.index] = true;
                // before a pass: written at its beginning (timestampFor); otherwise an empty compute pass writes it
                if (passFollows()) {
                    pendingBegin_ = {q, c.index};
                    break;
                }
                WGPUPassTimestampWrites tw = WGPU_PASS_TIMESTAMP_WRITES_INIT;
                tw.querySet = q->set;
                tw.beginningOfPassWriteIndex = c.index;
                tw.endOfPassWriteIndex = WGPU_QUERY_SET_INDEX_UNDEFINED;
                completeTimestamps(tw, q);
                WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
                cd.timestampWrites = &tw;
                WGPUComputePassEncoder p = wgpuCommandEncoderBeginComputePass(enc_, &cd);
                wgpuComputePassEncoderEnd(p);
                wgpuComputePassEncoderRelease(p);
                break;
            }
            case Op::Native: {
                const auto c = rhi::readCmd<rhi::cmd::Native>(d);
                outsidePasses();
                c.fn(enc_, c.user);
                break;
            }
            // Debug groups: inside a render pass on its encoder (ended with the pass at the latest),
            // otherwise on the command encoder (an open compute pass is ended first: WebGPU allows
            // no command encoder calls while a pass is open).
            case Op::BeginLabel: {
                if (!d_.caps().debugMarkers) break;
                const auto c = rhi::readCmd<rhi::cmd::Label>(d);
                const WGPUStringView text{rhi::cmd::labelText(d), c.length};
                if (pass_) {
                    wgpuRenderPassEncoderPushDebugGroup(pass_, text);
                    labels_.push_back(LabelIn::Pass);
                } else {
                    endCompute();
                    wgpuCommandEncoderPushDebugGroup(enc_, text);
                    labels_.push_back(LabelIn::Encoder);
                }
                break;
            }
            case Op::EndLabel: {
                if (!d_.caps().debugMarkers || labels_.empty()) break;
                const LabelIn in = labels_.back();
                labels_.pop_back();
                if (in == LabelIn::Pass && pass_) {
                    wgpuRenderPassEncoderPopDebugGroup(pass_);
                } else if (in == LabelIn::Encoder) {
                    if (pass_) ++pendingEncoderPops_;  // popped once the pass ends
                    else {
                        endCompute();
                        wgpuCommandEncoderPopDebugGroup(enc_);
                    }
                }
                break;
            }
            case Op::Marker: {
                if (!d_.caps().debugMarkers) break;
                const auto c = rhi::readCmd<rhi::cmd::Label>(d);
                const WGPUStringView text{rhi::cmd::labelText(d), c.length};
                if (pass_) wgpuRenderPassEncoderInsertDebugMarker(pass_, text);
                else if (computePass_) wgpuComputePassEncoderInsertDebugMarker(computePass_, text);
                else wgpuCommandEncoderInsertDebugMarker(enc_, text);
                break;
            }
            case Op::BuildBottomLevel:
            case Op::BuildTopLevel: break;  // no ray queries (Caps::rayQuery)
            case Op::ObjectTag: break;  // for the Frame Debugger only
        }
    }

    Bindings& bindings(rhi::BindPoint point) { return point == rhi::BindPoint::Compute ? compute_ : graphics_; }

    // open debug groups: where each one was pushed
    enum class LabelIn : uint8_t { Encoder, Pass, Dropped };
    std::vector<LabelIn> labels_;
    uint32_t pendingEncoderPops_ = 0;

    // the buffer bound at an RHI binding of group g (nullptr: none)
    static const BufferRec* bound(const Bindings& b, uint32_t g, uint32_t rhiBinding) {
        const SetRec* s = b.sets[g].set;
        if (!s || rhiBinding >= s->slots.size() || !s->written[rhiBinding]) return nullptr;
        return rec<BufferRec>(s->slots[rhiBinding].buffer.value);
    }

    // Indirect arguments come from the buffer the simulation writes as storage (VFX): WebGPU refuses a
    // buffer as indirect source and writable storage in one dispatch / pass, so the arguments are copied.
    std::pair<WGPUBuffer, uint64_t> copyArguments(const BufferRec* b, uint64_t offset, uint64_t bytes) {
        const auto [scratch, at] = d_.stage(seg_, nullptr, bytes);
        wgpuCommandEncoderCopyBufferToBuffer(enc_, b->buffer, offset, scratch, at, alignUp(bytes, 4));
        return {scratch, at};
    }

    // ---- GPU timing: the render graph writes a timestamp before and after each pass. WebGPU writes
    // them as part of a pass (timestampWrites), which also measures the pass's own work; a timestamp
    // with no pass next to it goes into an empty compute pass.
    static bool stateOnly(rhi::cmd::Op op) {
        using rhi::cmd::Op;
        return op == Op::Barrier || op == Op::ResetQueries || op == Op::BindPipeline || op == Op::BindSets || op == Op::PushConstants ||
               op == Op::BindVertexBuffers || op == Op::BindIndexBuffer;
    }
    // A render pass or a dispatch comes next (only state commands between)?
    bool passFollows() const {
        for (size_t i = at_ + 1; i < commands_->size(); ++i) {
            const rhi::cmd::Op op = (*commands_)[i].op;
            if (stateOnly(op)) continue;
            return op == rhi::cmd::Op::BeginRendering || op == rhi::cmd::Op::Dispatch || op == rhi::cmd::Op::DispatchIndirect;
        }
        return false;
    }
    // The timestamps of the pass beginning at the current command: the one written just before it, and
    // the one written right after it ends (marked consumed: that command ends the pass, run()).
    const WGPUPassTimestampWrites* timestampFor(WGPUPassTimestampWrites& tw, bool render) {
        QueryPoolRec* pool = pendingBegin_.first;
        tw.beginningOfPassWriteIndex = pool ? pendingBegin_.second : WGPU_QUERY_SET_INDEX_UNDEFINED;
        tw.endOfPassWriteIndex = WGPU_QUERY_SET_INDEX_UNDEFINED;
        pendingBegin_ = {};
        using rhi::cmd::Op;
        size_t i = at_ + 1;
        if (render) {
            while (i < commands_->size() && (*commands_)[i].op != Op::EndRendering) ++i;
            ++i;
            while (i < commands_->size() && ((*commands_)[i].op == Op::Barrier || (*commands_)[i].op == Op::ResetQueries)) ++i;
        } else {
            while (i < commands_->size()) {
                const Op op = (*commands_)[i].op;
                if (op != Op::Dispatch && op != Op::DispatchIndirect && !stateOnly(op)) break;
                ++i;
            }
        }
        if (i < commands_->size() && (*commands_)[i].op == Op::WriteTimestamp && !(*commands_)[i].consumed) {
            const auto c = rhi::readCmd<rhi::cmd::WriteTimestamp>((*commands_)[i].data);
            QueryPoolRec* q = rec<QueryPoolRec>(c.pool.value);
            if (q && c.index < q->count && (!pool || q == pool)) {
                pool = q;
                tw.endOfPassWriteIndex = c.index;
                q->written[c.index] = true;
                (*commands_)[i].consumed = true;
            }
        }
        if (!pool) return nullptr;
        tw.querySet = pool->set;
        completeTimestamps(tw, pool);
        return &tw;
    }

    // A browser takes both indices of timestampWrites or neither (emdawnwebgpu passes webgpu.h's
    // "undefined" on as a number, which the browser refuses): the missing one goes to the pool's spare
    // query, which is never resolved or read.
    static void completeTimestamps(WGPUPassTimestampWrites& tw, const QueryPoolRec* pool) {
#ifdef __EMSCRIPTEN__
        if (tw.beginningOfPassWriteIndex == WGPU_QUERY_SET_INDEX_UNDEFINED) tw.beginningOfPassWriteIndex = pool->count;
        if (tw.endOfPassWriteIndex == WGPU_QUERY_SET_INDEX_UNDEFINED) tw.endOfPassWriteIndex = pool->count;
#else
        (void)tw;
        (void)pool;
#endif
    }

    // ---- draws and dispatches

    // The pipeline variant and bind groups for what is bound; false when nothing can be drawn.
    const PipelineRec::Variant* prepare(Bindings& b) {
        PipelineRec* p = b.pipeline;
        if (!p) return nullptr;
        // buffers the pipeline writes (storage read_write): read-only bindings of them are promoted
        writable_.clear();
        for (uint32_t g = 0; g < p->groupCount; ++g)
            for (const PipelineResource& pr : p->groups[g])
                if (pr.resource.kind == WgslResource::Kind::StorageBuffer)
                    if (const BufferRec* buffer = bound(b, g, pr.resource.rhiBinding)) writable_.push_back(buffer);
        std::array<WGPUBindGroupLayout, 4> layouts{};
        for (uint32_t g = 0; g < p->groupCount; ++g) {
            if (p->groups[g].empty()) continue;
            uint64_t promote = 0;
            for (size_t i = 0; i < p->groups[g].size() && i < 64; ++i) {
                const PipelineResource& pr = p->groups[g][i];
                if (pr.resource.kind != WgslResource::Kind::ReadOnlyStorageBuffer || (pr.visibility & WGPUShaderStage_Vertex)) continue;
                const BufferRec* buffer = bound(b, g, pr.resource.rhiBinding);
                if (buffer && std::find(writable_.begin(), writable_.end(), buffer) != writable_.end()) promote |= uint64_t{1} << i;
            }
            b.promote[g] = promote;
            SetRec* set = b.sets[g].set;
            auto& choice = b.layouts[g];
            if (choice.pipeline != p || choice.set != set || choice.version != (set ? set->version : 0) || choice.promote != promote ||
                !choice.layout) {
                choice = {p, set, set ? set->version : 0, promote, d_.groupLayout(*p, g, set, promote)};
            }
            layouts[g] = choice.layout;
        }
        const PipelineRec::Variant* v = d_.variant(*p, layouts, b.promote);
        if (!v || (!v->render && !v->compute)) return nullptr;
        if (p->usesPush && b.pushDirty) {
            b.pushOffset = d_.pushSlot(seg_, b.push.data(), p->pushSize);
            b.pushDirty = false;
        }
        return v;
    }

    // dynamic offsets of group g, in the order of the layout's dynamic entries
    void dynamicOffsets(Bindings& b, PipelineRec& p, uint32_t g, std::vector<uint32_t>& out) {
        out.clear();
        const BoundSet& s = b.sets[g];
        const SetLayoutRec* layout = s.set ? s.set->layout : nullptr;
        for (const PipelineResource& pr : p.groups[g]) {
            const WgslResource& r = pr.resource;
            if (r.kind == WgslResource::Kind::Push) {
                out.push_back(static_cast<uint32_t>(b.pushOffset));
                continue;
            }
            if (r.kind != WgslResource::Kind::UniformBuffer && r.kind != WgslResource::Kind::StorageBuffer &&
                r.kind != WgslResource::Kind::ReadOnlyStorageBuffer)
                continue;
            if (!layout) continue;
            const auto& dyn = layout->dynamicBindings;
            auto it = std::find(dyn.begin(), dyn.end(), r.rhiBinding);
            if (it == dyn.end()) continue;
            const size_t k = static_cast<size_t>(it - dyn.begin());
            out.push_back(k < s.offsets.size() ? s.offsets[k] : 0);
        }
    }

    template <class SetGroup>
    void applyGroups(Bindings& b, const PipelineRec::Variant& v, SetGroup setGroup) {
        PipelineRec& p = *b.pipeline;
        for (uint32_t g = 0; g < p.groupCount; ++g) {
            WGPUBindGroupLayout layout = v.layouts[g] ? v.layouts[g] : d_.internLayout({});
            WGPUBindGroup group = d_.bindGroup(p.groups[g].empty() ? nullptr : b.sets[g].set, p, g, layout, b.promote[g]);
            dynamicOffsets(b, p, g, offsets_);
            if (group == b.appliedGroups[g] && offsets_ == b.appliedOffsets[g]) continue;
            setGroup(g, group, offsets_);
            b.appliedGroups[g] = group;
            b.appliedOffsets[g] = offsets_;
        }
    }

    bool prepareDraw(bool indexed = false) {
        if (!pass_) return false;
        Bindings& b = graphics_;
        const PipelineRec::Variant* v = prepare(b);
        if (!v || !v->render) return false;
        if (v != b.appliedVariant) {
            wgpuRenderPassEncoderSetPipeline(pass_, v->render);
            b.appliedVariant = v;
        }
        applyGroups(b, *v, [&](uint32_t g, WGPUBindGroup group, const std::vector<uint32_t>& offsets) {
            wgpuRenderPassEncoderSetBindGroup(pass_, g, group, offsets.size(), offsets.data());
        });
        for (size_t i = 0; i < vertexBuffers_.size(); ++i) {
            VertexBuffer& vb = vertexBuffers_[i];
            if (vb.applied || !vb.buffer) continue;
            wgpuRenderPassEncoderSetVertexBuffer(pass_, static_cast<uint32_t>(i), vb.buffer->buffer, vb.offset, WGPU_WHOLE_SIZE);
            vb.applied = true;
        }
        if (indexed && index_ && !indexApplied_) {
            wgpuRenderPassEncoderSetIndexBuffer(pass_, index_->buffer, indexFormat_, indexOffset_, WGPU_WHOLE_SIZE);
            indexApplied_ = true;
        }
        return true;
    }

    bool prepareDispatch() {
        if (pass_) return false;
        if (!computePass_) {
            WGPUPassTimestampWrites tw = WGPU_PASS_TIMESTAMP_WRITES_INIT;
            WGPUComputePassDescriptor cd = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
            cd.timestampWrites = timestampFor(tw, false);
            computePass_ = wgpuCommandEncoderBeginComputePass(enc_, &cd);
            compute_.resetApplied();
        }
        Bindings& b = compute_;
        const PipelineRec::Variant* v = prepare(b);
        if (!v || !v->compute) return false;
        if (v != b.appliedVariant) {
            wgpuComputePassEncoderSetPipeline(computePass_, v->compute);
            b.appliedVariant = v;
        }
        applyGroups(b, *v, [&](uint32_t g, WGPUBindGroup group, const std::vector<uint32_t>& offsets) {
            wgpuComputePassEncoderSetBindGroup(computePass_, g, group, offsets.size(), offsets.data());
        });
        return true;
    }

    // ---- passes

    void endCompute() {
        if (!computePass_) return;
        wgpuComputePassEncoderEnd(computePass_);
        wgpuComputePassEncoderRelease(computePass_);
        computePass_ = nullptr;
    }
    void outsidePasses() {
        endCompute();
        if (pass_) {
            static bool warned = false;
            warnOnce(warned, "a transfer inside a render pass: the pass is ended first");
            endRenderPass();
        }
    }

    // The indirect draws of the render pass that begins: their arguments copied now (copies cannot be inside a pass).
    // Culled objects are a draw per batch, with the arguments one after another: ranges close to each other are one copy.
    void copyDrawArguments() {
        indirectCopies_.clear();
        nextIndirectCopy_ = 0;
        argumentRanges_.clear();
        for (size_t i = at_ + 1; i < commands_->size(); ++i) {
            const rhi::cmd::Op op = (*commands_)[i].op;
            if (op == rhi::cmd::Op::EndRendering) break;
            if (op != rhi::cmd::Op::DrawIndirect && op != rhi::cmd::Op::DrawIndexedIndirect) continue;
            const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>((*commands_)[i].data);
            const BufferRec* b = rec<BufferRec>(c.buffer.value);
            if (!b || !c.drawCount) continue;
            const uint64_t argBytes = op == rhi::cmd::Op::DrawIndexedIndirect ? 20 : 16;
            const uint64_t begin = c.offset, end = c.offset + uint64_t{c.drawCount - 1} * c.stride + argBytes;
            constexpr uint64_t kGap = 1024;  // copying what lies between costs less than another copy
            ArgumentRange* range = argumentRanges_.empty() ? nullptr : &argumentRanges_.back();
            if (!range || range->source != b || begin < range->begin || begin > range->end + kGap) range = &argumentRanges_.emplace_back(ArgumentRange{b, begin, end});
            range->end = std::max(range->end, end);
            indirectCopies_.push_back({i, nullptr, begin - range->begin, argumentRanges_.size() - 1});
        }
        for (ArgumentRange& r : argumentRanges_) std::tie(r.copy, r.copyOffset) = copyArguments(r.source, r.begin, r.end - r.begin);
        for (IndirectCopy& c : indirectCopies_) {
            c.buffer = argumentRanges_[c.range].copy;
            c.offset += argumentRanges_[c.range].copyOffset;
        }
    }

    void beginRenderPass(const rhi::RenderingInfo& info) {
        endCompute();
        if (pass_) endRenderPass();
        copyDrawArguments();
        WGPURenderPassColorAttachment colors[8];
        for (uint32_t i = 0; i < info.colorCount && i < 8; ++i) {
            colors[i] = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
            const rhi::ColorTarget& t = info.colors[i];
            const ViewRec* v = rec<ViewRec>(t.view.value);
            if (!v) continue;  // an empty slot
            colors[i].view = v->view;
            if (v->dimension == WGPUTextureViewDimension_3D) colors[i].depthSlice = v->baseLayer;
            colors[i].loadOp = loadOp(t.load);
            colors[i].storeOp = storeOp(t.store);
            colors[i].clearValue = {t.clear[0], t.clear[1], t.clear[2], t.clear[3]};
        }
        WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        rp.colorAttachmentCount = std::min(info.colorCount, 8u);
        rp.colorAttachments = colors;
        passDepthFormat_ = WGPUTextureFormat_Undefined;
        if (info.hasDepth) {
            const ViewRec* v = rec<ViewRec>(info.depth.view.value);
            if (v) {
                depth.view = v->view;
                depth.depthClearValue = 0.0f;  // finite even when unused: a browser rejects the NaN of webgpu.h's "undefined"
                const bool readOnly = info.depth.layout == rhi::Layout::DepthStencilReadOnly;
                const bool stencil = rhi::hasStencil(v->texture->desc.format);
                if (readOnly) {
                    depth.depthReadOnly = true;
                    if (stencil) depth.stencilReadOnly = true;
                } else {
                    depth.depthLoadOp = loadOp(info.depth.load);
                    depth.depthStoreOp = info.depth.store == rhi::StoreOp::None ? WGPUStoreOp_Store : storeOp(info.depth.store);
                    depth.depthClearValue = info.depth.clearDepth;
                    if (stencil) {
                        depth.stencilLoadOp = depth.depthLoadOp;
                        depth.stencilStoreOp = depth.depthStoreOp;
                        depth.stencilClearValue = info.depth.clearStencil;
                    }
                }
                rp.depthStencilAttachment = &depth;
                passDepthFormat_ = v->texture->format;
            }
        }
        WGPUPassTimestampWrites tw = WGPU_PASS_TIMESTAMP_WRITES_INIT;
        rp.timestampWrites = timestampFor(tw, true);
        pass_ = wgpuCommandEncoderBeginRenderPass(enc_, &rp);
        passWidth_ = info.width;
        passHeight_ = info.height;
        passSamples_ = std::max(info.samples, 1u);
        graphics_.resetApplied();
        for (VertexBuffer& vb : vertexBuffers_) vb.applied = false;
        indexApplied_ = false;
    }

    void endRenderPass() {
        // debug groups begun inside the pass end with it
        for (LabelIn& in : labels_)
            if (in == LabelIn::Pass) {
                wgpuRenderPassEncoderPopDebugGroup(pass_);
                in = LabelIn::Dropped;
            }
        wgpuRenderPassEncoderEnd(pass_);
        wgpuRenderPassEncoderRelease(pass_);
        pass_ = nullptr;
        for (; pendingEncoderPops_; --pendingEncoderPops_) wgpuCommandEncoderPopDebugGroup(enc_);
    }

    // ---- transfers

    void copyBuffer(const uint8_t* d) {
        const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
        BufferRec* src = rec<BufferRec>(c.src.value);
        BufferRec* dst = rec<BufferRec>(c.dst.value);
        if (!src || !dst || mapped(dst)) return;
        outsidePasses();
        const uint8_t* p = d + sizeof(rhi::cmd::CopyBuffer);
        for (uint32_t i = 0; i < c.count; ++i) {
            const auto r = rhi::readCmd<rhi::BufferCopy>(p + i * sizeof(rhi::BufferCopy));
            wgpuCommandEncoderCopyBufferToBuffer(enc_, src->buffer, r.srcOffset, dst->buffer, r.dstOffset, alignUp(r.size, 4));
        }
        readback(dst);
    }

    // In a browser a Readback buffer stays mapped until the browser answers (WebGpuDevice::PendingMap): a copy
    // into it then would fail the whole submit, so it is skipped (the CPU copy keeps the older values).
    static bool mapped(const BufferRec* b) {
        if (!b->mapping) return false;
        static bool warned = false;
        warnOnce(warned, "a copy into a Readback buffer whose last read the browser has not answered yet is skipped");
        return true;
    }

    void readback(BufferRec* b) {
        if (!b->mapRead) return;
        b->pendingSubmit = d_.submits_ + 1;
        if (std::find(d_.readbackPending_.begin(), d_.readbackPending_.end(), b) == d_.readbackPending_.end()) d_.readbackPending_.push_back(b);
    }

    WGPUTexelCopyTextureInfo textureInfo(TextureRec* t, const rhi::TextureRegion& r) {
        WGPUTexelCopyTextureInfo info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        info.texture = t->texture;
        info.mipLevel = r.mip;
        info.origin = {static_cast<uint32_t>(r.x), static_cast<uint32_t>(r.y),
                       t->desc.type == rhi::TextureType::Tex3D ? static_cast<uint32_t>(r.z) : r.baseLayer};
        info.aspect = aspectOf(r.aspect, t->desc.format);
        return info;
    }
    static uint32_t layersOf(const TextureRec* t, const rhi::TextureRegion& r) {
        return t->desc.type == rhi::TextureType::Tex3D ? std::max(r.depth, 1u) : std::max(r.layerCount, 1u);
    }

    // Buffers hold compressed textures as rows of 4 x 4 blocks, and WebGPU copies whole blocks: the size of a mip that ends
    // inside of a block is given rounded up. For other formats a block is one texel.
    struct CopyRows {
        uint32_t used = 0;       // bytes of one row that are copied
        uint32_t rowBytes = 0;   // from one row to the next in the buffer
        uint32_t rows = 0;       // rows copied per layer
        uint32_t imageRows = 0;  // rows from one layer to the next in the buffer
        WGPUExtent3D size{};
    };
    static WGPUExtent3D copySize(const TextureRec* t, const rhi::TextureRegion& r) {
        const uint32_t block = rhi::isCompressed(t->desc.format) ? 4 : 1;
        return {(r.width + block - 1) / block * block, (r.height + block - 1) / block * block, layersOf(t, r)};
    }
    static CopyRows copyRows(const TextureRec* t, const rhi::BufferTextureCopy& r) {
        const uint32_t block = rhi::isCompressed(t->desc.format) ? 4 : 1, bytes = rhi::bytesPerBlock(t->desc.format);
        CopyRows c;
        c.size = copySize(t, r.texture);
        c.used = c.size.width / block * bytes;
        c.rows = c.size.height / block;
        c.rowBytes = r.bufferRowLength ? (r.bufferRowLength + block - 1) / block * bytes : c.used;
        c.imageRows = r.bufferImageHeight ? (r.bufferImageHeight + block - 1) / block : c.rows;
        return c;
    }

    void copyBufferToTexture(const uint8_t* d) {
        const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
        BufferRec* b = rec<BufferRec>(c.buffer.value);
        TextureRec* t = rec<TextureRec>(c.texture.value);
        if (!b || !t) return;
        outsidePasses();
        const uint8_t* p = d + sizeof(rhi::cmd::CopyBufferTexture);
        for (uint32_t i = 0; i < c.count; ++i) {
            const auto r = rhi::readCmd<rhi::BufferTextureCopy>(p + i * sizeof(rhi::BufferTextureCopy));
            const auto [used, rowBytes, rowCount, imageRows, size] = copyRows(t, r);
            const uint32_t layers = size.depthOrArrayLayers;
            WGPUTexelCopyTextureInfo dst = textureInfo(t, r.texture);
            WGPUTexelCopyBufferInfo src = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
            if (rowBytes % 256 == 0) {
                src.buffer = b->buffer;
                src.layout.offset = r.bufferOffset;
                src.layout.bytesPerRow = rowBytes;
                src.layout.rowsPerImage = imageRows;
                wgpuCommandEncoderCopyBufferToTexture(enc_, &src, &dst, &size);
                continue;
            }
            // rows not 256-byte aligned: repacked from the buffer's CPU copy into staging rows that are
            if (!b->shadow) {
                static bool warned = false;
                warnOnce(warned, "a buffer -> texture copy with unaligned rows from GPU memory is skipped");
                continue;
            }
            const uint32_t pitch = static_cast<uint32_t>(alignUp(used, 256));
            const uint32_t rows = rowCount * layers;
            repack_.assign(uint64_t{pitch} * rows, 0);
            for (uint32_t layer = 0; layer < layers; ++layer)
                for (uint32_t y = 0; y < rowCount; ++y) {
                    const uint64_t from = r.bufferOffset + (uint64_t{layer} * imageRows + y) * rowBytes;
                    if (from + used > b->gpuSize) continue;
                    std::memcpy(repack_.data() + (uint64_t{layer} * rowCount + y) * pitch, b->shadow + from, used);
                }
            const auto [staging, offset] = d_.stage(seg_, repack_.data(), repack_.size());
            src.buffer = staging;
            src.layout.offset = offset;
            src.layout.bytesPerRow = pitch;
            src.layout.rowsPerImage = rowCount;
            wgpuCommandEncoderCopyBufferToTexture(enc_, &src, &dst, &size);
        }
    }

    void copyTextureToBuffer(const uint8_t* d) {
        const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
        BufferRec* b = rec<BufferRec>(c.buffer.value);
        TextureRec* t = rec<TextureRec>(c.texture.value);
        if (!b || !t) return;
        outsidePasses();
        const uint8_t* p = d + sizeof(rhi::cmd::CopyBufferTexture);
        for (uint32_t i = 0; i < c.count; ++i) {
            const auto r = rhi::readCmd<rhi::BufferTextureCopy>(p + i * sizeof(rhi::BufferTextureCopy));
            const auto [used, rowBytes, rowCount, imageRows, size] = copyRows(t, r);
            const uint32_t layers = size.depthOrArrayLayers;
            WGPUTexelCopyTextureInfo src = textureInfo(t, r.texture);
            WGPUTexelCopyBufferInfo dst = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
            if (rowBytes % 256 == 0) {
                if (mapped(b)) continue;
                dst.buffer = b->buffer;
                dst.layout.offset = r.bufferOffset;
                dst.layout.bytesPerRow = rowBytes;
                dst.layout.rowsPerImage = imageRows;
                wgpuCommandEncoderCopyTextureToBuffer(enc_, &src, &dst, &size);
                readback(b);
                continue;
            }
            if (!b->mapRead) {
                static bool warned = false;
                warnOnce(warned, "a texture -> GPU buffer copy with unaligned rows is skipped");
                continue;
            }
            // into a staging buffer with 256-byte rows, spread into the buffer's CPU copy when done
            WebGpuDevice::Scatter s;
            s.rowBytes = used;
            s.stagingPitch = static_cast<uint32_t>(alignUp(s.rowBytes, 256));
            s.rows = rowCount * layers;
            s.stagingSize = alignUp(uint64_t{s.stagingPitch} * s.rows, 4);
            WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
            bd.size = s.stagingSize;
            bd.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
            s.staging = wgpuDeviceCreateBuffer(d_.device_, &bd);
            s.target = b;
            s.targetOffset = r.bufferOffset;
            s.targetPitch = rowBytes;
            s.submit = d_.submits_ + 1;
            dst.buffer = s.staging;
            dst.layout.offset = 0;
            dst.layout.bytesPerRow = s.stagingPitch;
            dst.layout.rowsPerImage = rowCount;
            wgpuCommandEncoderCopyTextureToBuffer(enc_, &src, &dst, &size);
            (void)imageRows;
            d_.scatters_.push_back(s);
        }
    }

    void copyTexture(const uint8_t* d) {
        const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
        TextureRec* src = rec<TextureRec>(c.src.value);
        TextureRec* dst = rec<TextureRec>(c.dst.value);
        if (!src || !dst) return;
        outsidePasses();
        const uint8_t* p = d + sizeof(rhi::cmd::CopyTexture);
        for (uint32_t i = 0; i < c.count; ++i) {
            const auto r = rhi::readCmd<rhi::TextureCopy>(p + i * sizeof(rhi::TextureCopy));
            const WGPUTexelCopyTextureInfo s = textureInfo(src, r.src), t = textureInfo(dst, r.dst);
            const WGPUExtent3D size = copySize(src, r.src);
            wgpuCommandEncoderCopyTextureToTexture(enc_, &s, &t, &size);
        }
    }

    void fillBuffer(const rhi::cmd::FillBuffer& c) {
        BufferRec* b = rec<BufferRec>(c.buffer.value);
        if (!b) return;
        outsidePasses();
        uint64_t size = c.size == UINT64_MAX ? b->gpuSize - c.offset : c.size;
        size = std::min(alignUp(size, 4), b->gpuSize - c.offset);
        if (!size) return;
        if (c.value == 0) {
            wgpuCommandEncoderClearBuffer(enc_, b->buffer, c.offset, size);
            return;
        }
        repack_.resize(size);
        for (uint64_t i = 0; i + 4 <= size; i += 4) std::memcpy(repack_.data() + i, &c.value, 4);
        const auto [staging, offset] = d_.stage(seg_, repack_.data(), size);
        wgpuCommandEncoderCopyBufferToBuffer(enc_, staging, offset, b->buffer, c.offset, size);
    }

    // clears outside a render pass: a clear pass per mip and layer
    // (a 3D texture: layer is the depth slice)
    void clearView(TextureRec* t, uint32_t mip, uint32_t layer, const float* color, float depthValue, uint32_t stencil, rhi::Aspect aspects) {
        const bool volume = t->desc.type == rhi::TextureType::Tex3D;
        WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
        vd.dimension = volume ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
        vd.baseMipLevel = mip;
        vd.mipLevelCount = 1;
        vd.baseArrayLayer = volume ? 0 : layer;
        vd.arrayLayerCount = 1;
        WGPUTextureView view = wgpuTextureCreateView(t->texture, &vd);
        WGPURenderPassDescriptor rp = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
        WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
        WGPURenderPassDepthStencilAttachment da = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
        if (color) {
            ca.view = view;
            if (volume) ca.depthSlice = layer;
            ca.loadOp = WGPULoadOp_Clear;
            ca.storeOp = WGPUStoreOp_Store;
            ca.clearValue = {color[0], color[1], color[2], color[3]};
            rp.colorAttachmentCount = 1;
            rp.colorAttachments = &ca;
        } else {
            da.view = view;
            const bool depth = aspects & rhi::aspect::Depth;
            da.depthLoadOp = depth ? WGPULoadOp_Clear : WGPULoadOp_Load;
            da.depthStoreOp = WGPUStoreOp_Store;
            da.depthClearValue = depthValue;
            if (rhi::hasStencil(t->desc.format)) {
                da.stencilLoadOp = (aspects & rhi::aspect::Stencil) ? WGPULoadOp_Clear : WGPULoadOp_Load;
                da.stencilStoreOp = WGPUStoreOp_Store;
                da.stencilClearValue = stencil;
            }
            rp.depthStencilAttachment = &da;
        }
        WGPURenderPassEncoder p = wgpuCommandEncoderBeginRenderPass(enc_, &rp);
        wgpuRenderPassEncoderEnd(p);
        wgpuRenderPassEncoderRelease(p);
        wgpuTextureViewRelease(view);
    }

    void clearColor(const rhi::cmd::ClearColor& c) {
        TextureRec* t = rec<TextureRec>(c.texture.value);
        if (!t) return;
        outsidePasses();
        const uint32_t mips = std::max(t->desc.mips, 1u), layers = t->desc.type == rhi::TextureType::Cube ? std::max(t->desc.layers, 6u) : t->desc.layers;
        const uint32_t mipEnd = c.mipCount == UINT32_MAX ? mips : std::min(mips, c.baseMip + c.mipCount);
        const uint32_t layerEnd = c.layerCount == UINT32_MAX ? layers : std::min(layers, c.baseLayer + c.layerCount);
        for (uint32_t m = c.baseMip; m < mipEnd; ++m) {
            if (t->desc.type == rhi::TextureType::Tex3D) {  // every depth slice of the mip
                for (uint32_t z = 0; z < std::max(t->desc.depth >> m, 1u); ++z) clearView(t, m, z, c.color, 0.0f, 0, rhi::aspect::Color);
                continue;
            }
            for (uint32_t l = c.baseLayer; l < layerEnd; ++l) clearView(t, m, l, c.color, 0.0f, 0, rhi::aspect::Color);
        }
    }

    void clearDepth(const rhi::cmd::ClearDepth& c) {
        TextureRec* t = rec<TextureRec>(c.texture.value);
        if (!t) return;
        outsidePasses();
        const uint32_t layers = t->desc.type == rhi::TextureType::Cube ? std::max(t->desc.layers, 6u) : t->desc.layers;
        for (uint32_t l = 0; l < layers; ++l) clearView(t, 0, l, nullptr, c.depth, c.stencil, c.aspect);
    }

    // inside a render pass (shadow atlas tiles): a triangle at the clear depth, limited by the scissor
    void clearAttachments(const uint8_t* d) {
        const auto c = rhi::readCmd<rhi::cmd::ClearAttachments>(d);
        if (!pass_) return;
        const uint8_t* p = d + sizeof(rhi::cmd::ClearAttachments);
        for (uint32_t i = 0; i < c.attachments; ++i) {
            const auto a = rhi::readCmd<rhi::ClearAttachment>(p + i * sizeof(rhi::ClearAttachment));
            if (!(a.aspect & rhi::aspect::Depth) || passDepthFormat_ == WGPUTextureFormat_Undefined) {
                static bool warned = false;
                warnOnce(warned, "clearing color attachments inside a render pass is skipped");
                continue;
            }
            WGPURenderPipeline pipeline = d_.clearPipeline(passDepthFormat_, passSamples_);
            if (!d_.clearBindGroup_) {
                WGPUBindGroupLayoutEntry le = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
                le.binding = kPushBinding;
                le.visibility = WGPUShaderStage_Vertex;
                le.buffer.type = WGPUBufferBindingType_Uniform;
                le.buffer.hasDynamicOffset = true;
                WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
                e.binding = kPushBinding;
                e.buffer = d_.pushRing_;
                e.size = 16;
                WGPUBindGroupDescriptor bd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
                bd.layout = d_.internLayout({le});
                bd.entryCount = 1;
                bd.entries = &e;
                d_.clearBindGroup_ = wgpuDeviceCreateBindGroup(d_.device_, &bd);
            }
            const float value[4] = {a.depth, 0, 0, 0};
            const uint32_t offset = static_cast<uint32_t>(d_.pushSlot(seg_, value, sizeof value));
            wgpuRenderPassEncoderSetPipeline(pass_, pipeline);
            wgpuRenderPassEncoderSetBindGroup(pass_, 0, d_.clearBindGroup_, 1, &offset);
            wgpuRenderPassEncoderDraw(pass_, 3, 1, 0, 0);
            graphics_.resetApplied();  // the next draw sets its pipeline and groups again
        }
    }

    struct VertexBuffer {
        BufferRec* buffer = nullptr;
        uint64_t offset = 0;
        bool applied = false;
    };

    WebGpuDevice& d_;
    WGPUCommandEncoder enc_ = nullptr;
    uint32_t seg_ = 0;
    WGPURenderPassEncoder pass_ = nullptr;
    WGPUComputePassEncoder computePass_ = nullptr;
    uint32_t passWidth_ = 0, passHeight_ = 0, passSamples_ = 1;
    WGPUTextureFormat passDepthFormat_ = WGPUTextureFormat_Undefined;
    Bindings graphics_, compute_;
    std::array<VertexBuffer, 8> vertexBuffers_{};
    BufferRec* index_ = nullptr;
    uint64_t indexOffset_ = 0;
    WGPUIndexFormat indexFormat_ = WGPUIndexFormat_Uint32;
    bool indexApplied_ = false;
    std::vector<uint32_t> offsets_;
    std::vector<uint8_t> repack_;
    std::vector<WebGpuDevice::IndexedCommand>* commands_ = nullptr;
    struct IndirectCopy {
        size_t command;
        WGPUBuffer buffer;
        uint64_t offset;
        size_t range;  // of argumentRanges_
    };
    struct ArgumentRange {
        const BufferRec* source;
        uint64_t begin, end;
        WGPUBuffer copy = nullptr;
        uint64_t copyOffset = 0;
    };
    std::vector<IndirectCopy> indirectCopies_;  // in the order of the draws
    std::vector<ArgumentRange> argumentRanges_;
    size_t nextIndirectCopy_ = 0;
    std::vector<const BufferRec*> writable_;
    size_t at_ = 0;
    std::pair<QueryPoolRec*, uint32_t> pendingBegin_{};
};

void WebGpuDevice::translate(const rhi::CommandList& list, WGPUCommandEncoder encoder, uint32_t segment) {
    if (!translator_) translator_ = new Translator(*this);
    translator_->run(list, encoder, segment);
}

void WebGpuDevice::destroyTranslator() {
    delete translator_;
    translator_ = nullptr;
}

}  // namespace me::webgpu
