// Replay of a captured pass up to one of its commands, and pixel history (me/render/FrameCapture.h,
// docs/design/profiler-frame-debugger.md §5.5, §5.6).
//
// The pass runs again from its own recorded commands on copies of everything it uses that the
// frame changes: the graph's textures and buffers (filled from the snapshots taken before the pass),
// Upload memory (the bytes the captured frame wrote), resource sets (made again from their recorded
// contents, pointing at the copies). Objects the frame does not change (materials' textures, meshes,
// pipelines, samplers) are used as they are, if they still exist. The live renderer is never touched.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <unordered_map>

#include "me/render/FrameCapture.h"

namespace me::render {

namespace {

template <class F>
void forEachCommand(std::span<const uint8_t> bytes, F&& f) {
    size_t pos = 0;
    while (pos + sizeof(rhi::cmd::Header) <= bytes.size()) {
        rhi::cmd::Header h;
        std::memcpy(&h, bytes.data() + pos, sizeof h);
        if (h.bytes < sizeof h || pos + h.bytes > bytes.size()) break;
        f(h.op, bytes.data() + pos + sizeof h);
        pos += h.bytes;
    }
}

uint32_t mipSize(uint32_t size, uint32_t mip) { return std::max(1u, size >> mip); }

template <class T>
void addUnique(std::vector<T>& v, T x) {
    if (x && std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
}

}  // namespace

void FrameCapture::releaseReplay(int slot) {
    ReplayObjects& o = replayObjects_[slot & 1];
    for (rhi::TextureView v : o.views) device_.destroyView(v);
    for (rhi::Texture t : o.textures) device_.destroyTexture(t);
    for (rhi::Buffer b : o.buffers) device_.destroyBuffer(b);
    if (o.pool) device_.destroySetPool(o.pool);
    o = {};
    replays_[slot & 1] = {};
}

const CaptureReplay& FrameCapture::replay(uint32_t gi, uint32_t pi, uint32_t event, int slot) {
    slot &= 1;
    releaseReplay(slot);
    CaptureReplay& out = replays_[slot];
    ReplayObjects& obj = replayObjects_[slot];
    out.graph = gi;
    out.pass = pi;
    out.event = event;
    auto fail = [&](std::string why) -> const CaptureReplay& {
        out.error = std::move(why);
        return out;
    };
    if (!device_.caps().frameCaptureReplay) return fail("this device cannot replay captured passes (snapshots only)");
    if (gi >= graphs.size() || pi >= graphs[gi].passes.size()) return fail("no such pass");
    const CaptureGraph& g = graphs[gi];
    const CapturePass& p = g.passes[pi];
    if (p.culled || p.events.empty()) return fail("the pass did not run");
    event = std::min<uint32_t>(event, static_cast<uint32_t>(p.events.size() - 1));
    out.event = event;
    const auto start = std::chrono::steady_clock::now();
    const rhi::DebugRegistry& reg = device_.debug();

    // ---- what the commands up to the event use
    std::vector<rhi::Texture> usedTextures;
    std::vector<rhi::Buffer> usedBuffers;
    std::vector<rhi::TextureView> usedViews;
    std::vector<rhi::ResourceSet> usedSets;
    std::vector<rhi::Pipeline> usedPipelines;
    auto addView = [&](rhi::TextureView v) {
        if (!v) return;
        addUnique(usedViews, v);
        if (auto it = views.find(v.value); it != views.end()) addUnique(usedTextures, it->second.texture);
    };
    std::string problem;
    for (uint32_t i = 0; i <= event; ++i) {
        const uint8_t* d = commandData(p, p.events[i]);
        using rhi::cmd::Op;
        switch (p.events[i].op) {
            case Op::Native: problem = "the pass has native (Vulkan) commands, which cannot be replayed"; break;
            case Op::BindPipeline: addUnique(usedPipelines, rhi::readCmd<rhi::cmd::BindPipeline>(d).pipeline); break;
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                for (uint32_t k = 0; k < c.setCount; ++k) {
                    const auto set = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                    addUnique(usedSets, set);
                    if (auto it = sets.find(set.value); it != sets.end())
                        for (const rhi::ResourceWrite& w : it->second.writes) {
                            addUnique(usedBuffers, w.buffer);
                            addView(w.view);
                        }
                }
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                for (uint32_t k = 0; k < c.count; ++k)
                    addUnique(usedBuffers, rhi::readCmd<rhi::Buffer>(d + sizeof(rhi::cmd::BindVertexBuffers) + k * sizeof(rhi::Buffer)));
                break;
            }
            case Op::BindIndexBuffer: addUnique(usedBuffers, rhi::readCmd<rhi::cmd::BindIndexBuffer>(d).buffer); break;
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect: addUnique(usedBuffers, rhi::readCmd<rhi::cmd::DrawIndirect>(d).buffer); break;
            case Op::DispatchIndirect: addUnique(usedBuffers, rhi::readCmd<rhi::cmd::DispatchIndirect>(d).buffer); break;
            case Op::BeginRendering: {
                const auto ri = rhi::readCmd<rhi::RenderingInfo>(d);
                for (uint32_t k = 0; k < ri.colorCount; ++k) addView(ri.colors[k].view);
                if (ri.hasDepth) addView(ri.depth.view);
                break;
            }
            case Op::Barrier: {
                const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                const uint8_t* q = d + sizeof(rhi::cmd::BarrierCmd);
                for (uint32_t k = 0; k < c.textures; ++k) addUnique(usedTextures, rhi::readCmd<rhi::TextureBarrier>(q + k * sizeof(rhi::TextureBarrier)).texture);
                q += c.textures * sizeof(rhi::TextureBarrier);
                for (uint32_t k = 0; k < c.buffers; ++k) addUnique(usedBuffers, rhi::readCmd<rhi::BufferBarrier>(q + k * sizeof(rhi::BufferBarrier)).buffer);
                break;
            }
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
                addUnique(usedBuffers, c.src);
                addUnique(usedBuffers, c.dst);
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                addUnique(usedBuffers, c.buffer);
                addUnique(usedTextures, c.texture);
                break;
            }
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
                addUnique(usedTextures, c.src);
                addUnique(usedTextures, c.dst);
                break;
            }
            case Op::ClearColor: addUnique(usedTextures, rhi::readCmd<rhi::cmd::ClearColor>(d).texture); break;
            case Op::ClearDepth: addUnique(usedTextures, rhi::readCmd<rhi::cmd::ClearDepth>(d).texture); break;
            case Op::FillBuffer: addUnique(usedBuffers, rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer); break;
            case Op::UpdateBuffer: addUnique(usedBuffers, rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer); break;
            default: break;
        }
    }
    if (!problem.empty()) return fail(problem);
    for (rhi::Pipeline pipe : usedPipelines)
        if (!reg.alive(rhi::ObjectType::Pipeline, pipe.value)) {
            auto it = pipelines.find(pipe.value);
            return fail(std::format("pipeline '{}' was destroyed since the capture (a shader or material changed)", it != pipelines.end() ? it->second.name : "?"));
        }

    rhi::CommandList list;
    // ---- textures the frame changes: copies, filled from the snapshot before the pass
    std::unordered_map<uint64_t, rhi::Texture> texMap;  // original -> copy
    std::unordered_map<uint64_t, rhi::Layout> layout;   // copy -> its layout now
    std::unordered_map<uint64_t, rhi::TextureDesc> copyDesc;
    // the layout the pass expects a texture in when it starts: the graph's tracking, else its first use in the commands
    auto firstLayout = [&](rhi::Texture t) {
        rhi::Layout found = rhi::Layout::ShaderReadOnly;
        bool done = false;
        forEachCommand(p.commands, [&](rhi::cmd::Op op, const uint8_t* d) {
            if (done) return;
            if (op == rhi::cmd::Op::Barrier) {
                const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                for (uint32_t k = 0; k < c.textures && !done; ++k) {
                    const auto b = rhi::readCmd<rhi::TextureBarrier>(d + sizeof(rhi::cmd::BarrierCmd) + k * sizeof(rhi::TextureBarrier));
                    if (b.texture == t) {
                        found = b.oldLayout;
                        done = true;
                    }
                }
            }
        });
        return found;
    };
    for (rhi::Texture t : usedTextures) {
        const uint32_t r = findTexture(g, t);
        if (r == UINT32_MAX) {  // not changed by the frame (materials, fonts): as it is
            if (!reg.alive(rhi::ObjectType::Texture, t.value)) return fail(std::format("texture '{}' was destroyed since the capture", textureName(t)));
            continue;
        }
        const CaptureResource& res = g.resources[r];
        rhi::TextureDesc d = res.desc;
        if (auto it = textures.find(t.value); it != textures.end()) d = it->second.desc;
        d.usage |= rhi::texture_usage::TransferDst | rhi::texture_usage::TransferSrc | rhi::texture_usage::Sampled;
        const std::string name = "Replay: " + res.name;
        d.name = name.c_str();
        const rhi::Texture copy = device_.createTexture(d);
        if (!copy) return fail("out of GPU memory (replay copies)");
        obj.textures.push_back(copy);
        texMap[t.value] = copy;
        copyDesc[copy.value] = d;
        rhi::Layout before = rhi::Layout::Undefined;
        bool declared = false;
        for (const auto& [id, l] : p.layoutsBefore)
            if (id == r) {
                before = l;
                declared = true;
            }
        if (!declared) before = firstLayout(t);
        const rhi::Aspect aspect = rhi::aspectOf(d.format);
        rhi::TextureBarrier toDst;
        toDst.texture = copy;
        toDst.aspect = aspect;
        toDst.oldLayout = rhi::Layout::Undefined;
        toDst.newLayout = rhi::Layout::TransferDst;
        toDst.dstStages = rhi::stage::Copy;
        toDst.dstAccess = rhi::access::TransferWrite;
        list.barrier(toDst);
        const uint32_t snap = snapshotBefore(g, r, pi);
        const uint32_t layers = d.type == rhi::TextureType::Tex3D ? 1u : std::max(d.layers, 1u);
        const bool full = snap < snapshots.size() && snapshots[snap].texture && snapshots[snap].mip == 0 && snapshots[snap].layer == 0 &&
                          snapshots[snap].mipCount == std::max(d.mips, 1u) && snapshots[snap].layerCount == layers;
        if (full) {
            const CaptureSnapshot& s = snapshots[snap];
            rhi::TextureBarrier src;
            src.texture = s.texture;
            src.aspect = aspect;
            src.oldLayout = rhi::Layout::ShaderReadOnly;
            src.newLayout = rhi::Layout::TransferSrc;
            src.srcStages = rhi::stage::AllCommands;
            src.dstStages = rhi::stage::Copy;
            src.dstAccess = rhi::access::TransferRead;
            list.barrier(src);
            std::vector<rhi::TextureCopy> regions;
            for (uint32_t m = 0; m < s.mipCount; ++m) {
                rhi::TextureCopy c;
                c.src.aspect = c.dst.aspect = aspect;
                c.src.mip = c.dst.mip = m;
                c.src.layerCount = c.dst.layerCount = s.layerCount;
                c.src.width = c.dst.width = mipSize(s.width, m);
                c.src.height = c.dst.height = mipSize(s.height, m);
                c.src.depth = c.dst.depth = mipSize(s.depth, m);
                regions.push_back(c);
            }
            list.copyTexture(s.texture, rhi::Layout::TransferSrc, copy, rhi::Layout::TransferDst, regions);
            std::swap(src.oldLayout, src.newLayout);
            src.srcStages = rhi::stage::Copy;
            src.srcAccess = 0;
            src.dstStages = rhi::stage::AllCommands;
            src.dstAccess = rhi::access::ShaderSampledRead;
            list.barrier(src);
        } else if (before != rhi::Layout::Undefined) {
            out.notes.push_back(std::format("{}: its content before the pass is not known (no snapshot)", res.name));
        }
        rhi::Layout now = rhi::Layout::TransferDst;
        if (before != rhi::Layout::Undefined && before != rhi::Layout::TransferDst) {
            rhi::TextureBarrier ready = toDst;
            ready.oldLayout = rhi::Layout::TransferDst;
            ready.newLayout = before;
            ready.srcStages = rhi::stage::Copy;
            ready.srcAccess = rhi::access::TransferWrite;
            ready.dstStages = rhi::stage::AllCommands;
            ready.dstAccess = rhi::access::MemoryRead | rhi::access::MemoryWrite;
            list.barrier(ready);
            now = before;
        }
        layout[copy.value] = now;
    }

    // ---- buffers: Upload memory with the frame's bytes; the graph's buffers from their snapshots
    std::unordered_map<uint64_t, rhi::Buffer> bufMap;
    for (rhi::Buffer b : usedBuffers) {
        rhi::BufferDesc d;
        if (auto it = buffers.find(b.value); it != buffers.end()) d = it->second.desc;
        else if (auto info = reg.buffer(b)) d = info->desc;
        const std::string name = "Replay: " + bufferName(b);
        if (auto up = uploads.find(b.value); up != uploads.end()) {
            d.size = std::max<uint64_t>(d.size, up->second.size());
            d.name = name.c_str();
            const rhi::Buffer copy = device_.createBuffer(d);
            if (!copy) return fail("out of memory (replay copies)");
            obj.buffers.push_back(copy);
            if (void* m = device_.mapped(copy)) {
                std::memcpy(m, up->second.data(), up->second.size());
                device_.flush(copy, 0, up->second.size());
            }
            bufMap[b.value] = copy;
            continue;
        }
        const uint32_t r = findBuffer(g, b);
        if (r == UINT32_MAX) {
            if (!reg.alive(rhi::ObjectType::Buffer, b.value)) return fail(std::format("buffer '{}' was destroyed since the capture", bufferName(b)));
            continue;
        }
        if (d.memory != rhi::Memory::GpuOnly) continue;  // read back by the CPU: not changed by replaying
        d.usage |= rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc;
        d.name = name.c_str();
        if (!d.size) d.size = g.resources[r].size;
        const rhi::Buffer copy = device_.createBuffer(d);
        if (!copy) return fail("out of GPU memory (replay copies)");
        obj.buffers.push_back(copy);
        bufMap[b.value] = copy;
        const uint32_t snap = snapshotBefore(g, r, pi);
        if (snap < snapshots.size() && snapshots[snap].buffer) {
            const CaptureSnapshot& s = snapshots[snap];
            list.copyBuffer(s.buffer, copy, rhi::BufferCopy{0, s.offset, s.bytes});
        } else {
            out.notes.push_back(std::format("{}: its content before the pass is not known (no snapshot)", g.resources[r].name));
        }
    }
    list.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::AllCommands, rhi::access::MemoryRead | rhi::access::MemoryWrite});

    // ---- views of the copies
    std::unordered_map<uint64_t, rhi::TextureView> viewMap;
    for (rhi::TextureView v : usedViews) {
        auto vi = views.find(v.value);
        if (vi == views.end()) return fail("a texture view of the pass was not recorded");
        auto t = texMap.find(vi->second.texture.value);
        if (t == texMap.end()) {
            if (!reg.alive(rhi::ObjectType::TextureView, v.value)) return fail("a texture view was destroyed since the capture");
            continue;
        }
        const rhi::TextureView nv = device_.createView(t->second, vi->second.desc);
        if (!nv) return fail("cannot make a view of a replay copy");
        obj.views.push_back(nv);
        viewMap[v.value] = nv;
    }
    auto mapTexture = [&](rhi::Texture t) {
        auto it = texMap.find(t.value);
        return it != texMap.end() ? it->second : t;
    };
    auto mapBuffer = [&](rhi::Buffer b) {
        auto it = bufMap.find(b.value);
        return it != bufMap.end() ? it->second : b;
    };
    auto mapView = [&](rhi::TextureView v) {
        auto it = viewMap.find(v.value);
        return it != viewMap.end() ? it->second : v;
    };

    // ---- resource sets made again (per-frame ones always; persistent ones that point at copies)
    std::unordered_map<uint64_t, rhi::ResourceSet> setMap;
    {
        std::vector<rhi::PoolSize> sizes;
        auto addSize = [&](rhi::ResourceType type, uint32_t n) {
            for (rhi::PoolSize& s : sizes)
                if (s.type == type) {
                    s.count += n;
                    return;
                }
            sizes.push_back({type, n});
        };
        uint32_t count = 0;
        for (rhi::ResourceSet s : usedSets) {
            auto si = sets.find(s.value);
            if (si == sets.end()) return fail("the contents of a resource set of the pass were not recorded");
            auto li = setLayouts.find(si->second.layout.value);
            if (li == setLayouts.end()) return fail("a resource set layout of the pass was not recorded");
            for (const rhi::ResourceBinding& b : li->second.bindings) addSize(b.type, std::max(b.count, 1u));
            ++count;
        }
        if (count) {
            obj.pool = device_.createSetPool(count, sizes);
            if (!obj.pool) return fail("cannot make a resource set pool for the replay");
        }
        for (rhi::ResourceSet s : usedSets) {
            const rhi::SetInfo& info = sets.at(s.value);
            bool rebuild = !info.persistent || !reg.alive(rhi::ObjectType::ResourceSet, s.value);
            for (const rhi::ResourceWrite& w : info.writes) rebuild |= bufMap.contains(w.buffer.value) || viewMap.contains(w.view.value);
            if (!rebuild) continue;
            if (!reg.alive(rhi::ObjectType::SetLayout, info.layout.value)) return fail("a resource set layout was destroyed since the capture");
            const rhi::ResourceSet ns = device_.allocateSet(obj.pool, info.layout);
            if (!ns) return fail("cannot make a resource set for the replay");
            std::vector<rhi::ResourceWrite> writes = info.writes;
            for (rhi::ResourceWrite& w : writes) {
                if (w.buffer) w.buffer = mapBuffer(w.buffer);
                if (w.view) w.view = mapView(w.view);
            }
            device_.updateSet(ns, writes);
            setMap[s.value] = ns;
        }
    }

    // ---- the pass's commands up to the event, pointing at the copies
    int labels = 0;
    bool inRenderPass = false;
    rhi::RenderingInfo rendering;
    std::vector<rhi::ResourceSet> setScratch;
    std::vector<rhi::Buffer> bufferScratch;
    std::vector<rhi::TextureBarrier> textureBarriers;
    std::vector<rhi::BufferBarrier> bufferBarriers;
    for (uint32_t i = 0; i <= event; ++i) {
        const uint8_t* d = commandData(p, p.events[i]);
        using rhi::cmd::Op;
        switch (p.events[i].op) {
            case Op::WriteTimestamp:
            case Op::ResetQueries:
            case Op::ObjectTag: break;  // the graph's queries are not ours; tags are for the debugger
            case Op::BeginLabel:
                ++labels;
                list.appendCommand(d);
                break;
            case Op::EndLabel:
                --labels;
                list.appendCommand(d);
                break;
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                setScratch.resize(c.setCount);
                for (uint32_t k = 0; k < c.setCount; ++k) {
                    const auto s = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                    auto it = setMap.find(s.value);
                    setScratch[k] = it != setMap.end() ? it->second : s;
                }
                const auto* offsets = reinterpret_cast<const uint32_t*>(d + sizeof(rhi::cmd::BindSets) + c.setCount * sizeof(rhi::ResourceSet));
                list.bindSets(c.point, c.layout, c.firstSet, setScratch, std::span<const uint32_t>(offsets, c.offsetCount));
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                bufferScratch.resize(c.count);
                for (uint32_t k = 0; k < c.count; ++k)
                    bufferScratch[k] = mapBuffer(rhi::readCmd<rhi::Buffer>(d + sizeof(rhi::cmd::BindVertexBuffers) + k * sizeof(rhi::Buffer)));
                const auto* offsets = reinterpret_cast<const uint64_t*>(d + sizeof(rhi::cmd::BindVertexBuffers) + c.count * sizeof(rhi::Buffer));
                list.bindVertexBuffers(c.first, bufferScratch, std::span<const uint64_t>(offsets, c.count));
                break;
            }
            case Op::BindIndexBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::BindIndexBuffer>(d);
                list.bindIndexBuffer(mapBuffer(c.buffer), c.offset, c.type);
                break;
            }
            case Op::DrawIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>(d);
                list.drawIndirect(mapBuffer(c.buffer), c.offset, c.drawCount, c.stride);
                break;
            }
            case Op::DrawIndexedIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>(d);
                list.drawIndexedIndirect(mapBuffer(c.buffer), c.offset, c.drawCount, c.stride);
                break;
            }
            case Op::DispatchIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DispatchIndirect>(d);
                list.dispatchIndirect(mapBuffer(c.buffer), c.offset);
                break;
            }
            case Op::BeginRendering: {
                rendering = rhi::readCmd<rhi::RenderingInfo>(d);
                for (uint32_t k = 0; k < rendering.colorCount; ++k) {
                    rendering.colors[k].view = mapView(rendering.colors[k].view);
                    if (auto vi = views.find(rhi::readCmd<rhi::RenderingInfo>(d).colors[k].view.value); vi != views.end())
                        layout[mapTexture(vi->second.texture).value] = rendering.colors[k].layout;
                }
                if (rendering.hasDepth) {
                    const rhi::TextureView original = rendering.depth.view;
                    rendering.depth.view = mapView(original);
                    if (auto vi = views.find(original.value); vi != views.end()) layout[mapTexture(vi->second.texture).value] = rendering.depth.layout;
                }
                list.beginRendering(rendering);
                inRenderPass = true;
                break;
            }
            case Op::EndRendering:
                list.endRendering();
                inRenderPass = false;
                break;
            case Op::Barrier: {
                const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                const uint8_t* q = d + sizeof(rhi::cmd::BarrierCmd);
                textureBarriers.resize(c.textures);
                for (uint32_t k = 0; k < c.textures; ++k) {
                    textureBarriers[k] = rhi::readCmd<rhi::TextureBarrier>(q + k * sizeof(rhi::TextureBarrier));
                    textureBarriers[k].texture = mapTexture(textureBarriers[k].texture);
                    layout[textureBarriers[k].texture.value] = textureBarriers[k].newLayout;
                }
                q += c.textures * sizeof(rhi::TextureBarrier);
                bufferBarriers.resize(c.buffers);
                for (uint32_t k = 0; k < c.buffers; ++k) {
                    bufferBarriers[k] = rhi::readCmd<rhi::BufferBarrier>(q + k * sizeof(rhi::BufferBarrier));
                    bufferBarriers[k].buffer = mapBuffer(bufferBarriers[k].buffer);
                }
                q += c.buffers * sizeof(rhi::BufferBarrier);
                list.barrier(textureBarriers, bufferBarriers,
                             std::span<const rhi::MemoryBarrier>(reinterpret_cast<const rhi::MemoryBarrier*>(q), c.memory));
                break;
            }
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
                list.copyBuffer(mapBuffer(c.src), mapBuffer(c.dst),
                                std::span<const rhi::BufferCopy>(reinterpret_cast<const rhi::BufferCopy*>(d + sizeof(rhi::cmd::CopyBuffer)), c.count));
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                const std::span<const rhi::BufferTextureCopy> regions(reinterpret_cast<const rhi::BufferTextureCopy*>(d + sizeof(rhi::cmd::CopyBufferTexture)),
                                                                      c.count);
                if (p.events[i].op == Op::CopyBufferToTexture) list.copyBufferToTexture(mapBuffer(c.buffer), mapTexture(c.texture), c.layout, regions);
                else list.copyTextureToBuffer(mapTexture(c.texture), c.layout, mapBuffer(c.buffer), regions);
                break;
            }
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
                list.copyTexture(mapTexture(c.src), c.srcLayout, mapTexture(c.dst), c.dstLayout,
                                 std::span<const rhi::TextureCopy>(reinterpret_cast<const rhi::TextureCopy*>(d + sizeof(rhi::cmd::CopyTexture)), c.count));
                break;
            }
            case Op::ClearColor: {
                auto c = rhi::readCmd<rhi::cmd::ClearColor>(d);
                list.clearColor(mapTexture(c.texture), c.layout, c.color, c.baseMip, c.mipCount, c.baseLayer, c.layerCount);
                break;
            }
            case Op::ClearDepth: {
                const auto c = rhi::readCmd<rhi::cmd::ClearDepth>(d);
                list.clearDepth(mapTexture(c.texture), c.layout, c.depth, c.stencil, c.aspect);
                break;
            }
            case Op::FillBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::FillBuffer>(d);
                list.fillBuffer(mapBuffer(c.buffer), c.offset, c.size, c.value);
                break;
            }
            case Op::UpdateBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::UpdateBuffer>(d);
                list.updateBuffer(mapBuffer(c.buffer), c.offset, c.size, d + sizeof(rhi::cmd::UpdateBuffer));
                break;
            }
            default: list.appendCommand(d); break;  // pipelines, push constants, viewport, draws, dispatches
        }
    }
    if (inRenderPass) list.endRendering();
    for (; labels > 0; --labels) list.endLabel();

    // ---- what the pass wrote: readable in shaders (the preview, pixel reads)
    for (uint32_t r : p.written) {
        if (g.resources[r].buffer) continue;
        auto it = texMap.find(g.resources[r].texture.value);
        if (it == texMap.end()) continue;  // not used up to this event
        const rhi::Texture copy = it->second;
        rhi::TextureBarrier b;
        b.texture = copy;
        b.aspect = rhi::aspectOf(copyDesc[copy.value].format);
        b.oldLayout = layout[copy.value];
        b.newLayout = rhi::Layout::ShaderReadOnly;
        b.srcStages = rhi::stage::AllCommands;
        b.srcAccess = rhi::access::MemoryWrite;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead | rhi::access::TransferRead;
        if (b.oldLayout != rhi::Layout::ShaderReadOnly) list.barrier(b);
        out.textures.emplace_back(r, copy);
    }
    device_.immediate([&](rhi::CommandList& cmd) { cmd.append(list); });
    out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return out;
}

bool FrameCapture::readTexel(rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t x, uint32_t y, uint32_t layer, uint32_t mip, float out[4]) {
    if (!texture || desc.samples > 1) return false;
    uint32_t bpp = rhi::bytesPerPixel(desc.format);
    rhi::Format decodeAs = desc.format;
    if (desc.format == rhi::Format::D32FloatS8Uint) decodeAs = rhi::Format::D32Float, bpp = 4;
    if (desc.format == rhi::Format::D24UnormS8Uint) decodeAs = rhi::Format::X8D24Unorm, bpp = 4;
    if (desc.format == rhi::Format::D16UnormS8Uint) decodeAs = rhi::Format::D16Unorm, bpp = 2;
    const rhi::Buffer buffer = device_.createBuffer({16, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame capture: texel readback"});
    if (!buffer) return false;
    const bool depth = rhi::isDepthFormat(desc.format);
    device_.immediate([&](rhi::CommandList& cmd) {
        rhi::TextureBarrier b;
        b.texture = texture;
        b.aspect = rhi::aspectOf(desc.format);
        b.oldLayout = rhi::Layout::ShaderReadOnly;
        b.newLayout = rhi::Layout::TransferSrc;
        b.srcStages = rhi::stage::AllCommands;
        b.dstStages = rhi::stage::Copy;
        b.dstAccess = rhi::access::TransferRead;
        cmd.barrier(b);
        rhi::BufferTextureCopy copy;
        copy.texture.aspect = depth ? rhi::aspect::Depth : rhi::aspect::Color;
        copy.texture.mip = mip;
        copy.texture.baseLayer = desc.type == rhi::TextureType::Tex3D ? 0 : layer;
        copy.texture.z = desc.type == rhi::TextureType::Tex3D ? static_cast<int32_t>(layer) : 0;
        copy.texture.x = static_cast<int32_t>(std::min(x, mipSize(desc.width, mip) - 1));
        copy.texture.y = static_cast<int32_t>(std::min(y, mipSize(desc.height, mip) - 1));
        copy.texture.width = copy.texture.height = 1;
        cmd.copyTextureToBuffer(texture, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        std::swap(b.oldLayout, b.newLayout);
        b.srcStages = rhi::stage::Copy;
        b.srcAccess = 0;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead;
        cmd.barrier(b);
    });
    device_.invalidate(buffer, 0, 16);
    const auto* m = static_cast<const uint8_t*>(device_.mapped(buffer));
    const bool ok = m && rhi::decodeTexel(decodeAs, m, out);
    (void)bpp;
    device_.destroyBuffer(buffer);
    return ok;
}

std::vector<PixelHistoryEntry> FrameCapture::pixelHistory(uint32_t gi, uint32_t resource, uint32_t x, uint32_t y, uint32_t layer, size_t maxEvents) {
    std::vector<PixelHistoryEntry> out;
    if (gi >= graphs.size() || resource >= graphs[gi].resources.size()) return out;
    const CaptureGraph& g = graphs[gi];
    const CaptureResource& res = g.resources[resource];
    if (res.buffer) return out;
    float prev[4] = {};
    bool havePrev = false;
    // the value at the start of the frame (imported textures)
    for (const auto& [pass, snap] : res.history)
        if (pass == UINT32_MAX && snap < snapshots.size() && snapshots[snap].texture) {
            PixelHistoryEntry e;
            e.pass = 0;
            e.event = UINT32_MAX;
            if (auto info = device_.debug().texture(snapshots[snap].texture); info && readTexel(snapshots[snap].texture, info->desc, x, y, layer, 0, e.value)) {
                std::memcpy(prev, e.value, sizeof prev);
                havePrev = true;
                e.note = "start of the frame";
                out.push_back(e);
            }
        }
    size_t replays = 0;
    for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
        const CapturePass& p = g.passes[pi];
        if (p.culled || std::find(p.written.begin(), p.written.end(), resource) == p.written.end()) continue;
        for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
            const CaptureEvent& e = p.events[ei];
            const bool candidate = e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch || e.kind == CaptureEventKind::Clear ||
                                   e.kind == CaptureEventKind::Copy || (e.op == rhi::cmd::Op::BeginRendering);
            if (!candidate) continue;
            // draws: only those rendering into this texture
            if (e.kind == CaptureEventKind::Draw || e.op == rhi::cmd::Op::BeginRendering) {
                const CaptureState s = stateAt(p, ei);
                bool target = false;
                auto check = [&](rhi::TextureView v) {
                    if (auto vi = views.find(v.value); vi != views.end()) target |= vi->second.texture == res.texture;
                };
                for (uint32_t k = 0; k < s.rendering.colorCount; ++k) check(s.rendering.colors[k].view);
                if (s.rendering.hasDepth) check(s.rendering.depth.view);
                if (!target) continue;
            }
            if (replays++ >= maxEvents) {
                PixelHistoryEntry stop;
                stop.pass = pi;
                stop.event = ei;
                stop.note = std::format("stopped after {} commands", maxEvents);
                out.push_back(stop);
                return out;
            }
            const CaptureReplay& r = replay(gi, pi, ei, 1);
            PixelHistoryEntry h;
            h.pass = pi;
            h.event = ei;
            const rhi::Texture t = r.texture(resource);
            if (!r.valid() || !t) {
                h.note = r.error.empty() ? "not written up to this command" : r.error;
                out.push_back(h);
                continue;
            }
            rhi::TextureDesc d = res.desc;
            if (auto info = device_.debug().texture(t)) d = info->desc;
            if (!readTexel(t, d, x, y, layer, 0, h.value)) {
                h.note = "cannot be read back (multisampled?)";
                out.push_back(h);
                continue;
            }
            h.changed = !havePrev || std::memcmp(prev, h.value, sizeof prev) != 0;
            if (!h.changed && e.kind == CaptureEventKind::Draw) {
                const CaptureState s = stateAt(p, ei);
                auto pit = pipelines.find(s.graphicsPipeline.value);
                if (pit != pipelines.end()) {
                    const rhi::GraphicsState& gs = pit->second.graphics;
                    if (gs.depthTest) h.note = "unchanged: outside the triangles, rejected by the depth test, or blended to the same value";
                    else if (!gs.blend.empty() && gs.blend[0].writeMask == 0) h.note = "unchanged: color writes are masked off";
                    else h.note = "unchanged: outside the triangles, or blended to the same value";
                }
            }
            std::memcpy(prev, h.value, sizeof prev);
            havePrev = true;
            out.push_back(h);
        }
    }
    releaseReplay(1);
    return out;
}

}  // namespace me::render
