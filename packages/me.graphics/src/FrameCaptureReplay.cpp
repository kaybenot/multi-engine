// Replay of a captured pass up to one of its commands, and pixel history (me/render/FrameCapture.h,
// docs/design/profiler-frame-debugger.md §5.5, §5.6, 7b).
//
// The pass runs again from its own recorded commands on copies of everything it uses that the
// frame changes: the graph's textures and buffers (filled from the snapshots taken before the pass),
// Upload memory (the bytes the captured frame wrote), resource sets (made again from their recorded
// contents, pointing at the copies). Objects the frame does not change (materials' textures, meshes,
// pipelines, samplers) are used as they are, if they still exist - checked by identity (handle and
// serial), never by the handle alone. The live renderer is never touched.
//
// Safety rules (a debugging tool must never take the editor down):
//   - every copy has defined content: from a snapshot, from the frame's Upload bytes, from the live
//     buffer (outside the graph) or zero - never uninitialized memory,
//   - buffers used as indices, vertices or indirect arguments whose content is not known block the
//     replay (the reason is shown); others only with ReplayOptions::allowUnknownContent,
//   - indirect arguments the CPU can read (Upload memory, snapshots, live buffers) are checked
//     against sane limits and the buffer's size before the replay is submitted,
//   - work is submitted without waiting when the window asks (replayAsync), one pass at a time.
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

// What a pass's commands do with a buffer (decides whether unknown content is dangerous).
enum BufferUse : uint8_t { kUseData = 1, kUseIndex = 2, kUseVertex = 4, kUseIndirect = 8 };

// Sane limits of one draw / dispatch read from memory: far beyond what the renderer does, far below
// what makes a GPU spin for seconds.
constexpr uint64_t kMaxVertices = 1ull << 28;       // per draw (vertices x instances)
constexpr uint32_t kMaxGroups = 65535;             // per dimension (Vulkan's guaranteed minimum)
constexpr uint64_t kMaxGroupsTotal = 1ull << 24;  // per dispatch

}  // namespace

void FrameCapture::releaseReplay(int slot) {
    releaseObjects(slot);
    replays_[slot & 1] = {};
}

void FrameCapture::releaseObjects(int slot) {
    ReplayObjects& o = replayObjects_[slot & 1];
    if (onRelease)
        for (rhi::Texture t : o.textures) onRelease(t);
    for (rhi::TextureView v : o.views) device_.destroyView(v);
    for (rhi::Texture t : o.textures) device_.destroyTexture(t);
    for (rhi::Buffer b : o.buffers) device_.destroyBuffer(b);
    if (o.probe) device_.destroyBuffer(o.probe);
    if (o.pool) device_.destroySetPool(o.pool);
    for (rhi::ResourceSet t : o.tables) device_.destroyTable(t);
    o = {};
}

// Reads bytes of a buffer the CPU cannot map (waits for the GPU; small ranges: indirect arguments).
bool FrameCapture::readBufferRange(rhi::Buffer source, uint64_t offset, uint64_t size, std::vector<uint8_t>& out) {
    out.clear();
    if (!source || !size) return false;
    const rhi::Buffer rb = device_.createBuffer({size, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame capture: argument readback"});
    if (!rb) return false;
    device_.immediate([&](rhi::CommandList& cmd) {
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead});
        cmd.copyBuffer(source, rb, rhi::BufferCopy{offset, 0, size});
        cmd.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
    });
    device_.invalidate(rb, 0, size);
    if (const auto* m = static_cast<const uint8_t*>(device_.mapped(rb))) out.assign(m, m + size);
    device_.destroyBuffer(rb);
    return !out.empty();
}

// The copies of everything pass `pi` uses (all its commands, so that every event of the pass can
// replay on them), made once per slot and pass; describes how each is filled before a replay.
bool FrameCapture::prepareCopies(int slot, uint32_t gi, uint32_t pi, CaptureReplay& out, const ReplayOptions& options) {
    ReplayObjects& obj = replayObjects_[slot];
    if (obj.graph == gi && obj.pass == pi) return true;  // made for this pass already
    releaseObjects(slot);
    obj.graph = gi;
    obj.pass = pi;
    auto fail = [&](std::string why, bool overridable = false) {
        out.error = std::move(why);
        out.overridable = overridable;
        releaseObjects(slot);
        return false;
    };
    const CaptureGraph& g = graphs[gi];
    const CapturePass& p = g.passes[pi];
    const rhi::DebugRegistry& reg = device_.debug();

    // ---- what the commands use
    std::vector<rhi::Texture> usedTextures;
    std::vector<rhi::Buffer> usedBuffers;
    std::unordered_map<uint64_t, uint8_t> bufferUse;
    std::vector<rhi::TextureView> usedViews;
    std::vector<rhi::ResourceSet> usedSets;
    std::vector<rhi::Pipeline> usedPipelines;
    std::vector<rhi::PipelineLayout> usedLayouts;
    auto addBuffer = [&](rhi::Buffer b, uint8_t use) {
        if (!b) return;
        addUnique(usedBuffers, b);
        bufferUse[b.value] |= use;
    };
    auto addView = [&](rhi::TextureView v) {
        if (!v) return;
        addUnique(usedViews, v);
        if (auto it = views.find(v.value); it != views.end()) addUnique(usedTextures, it->second.texture);
    };
    for (uint32_t i = 0; i < p.events.size(); ++i) {
        const uint8_t* d = commandData(p, p.events[i]);
        using rhi::cmd::Op;
        switch (p.events[i].op) {
            case Op::Native: return fail("the pass has native (Vulkan) commands, which cannot be replayed");
            case Op::BuildBottomLevel:
            case Op::BuildTopLevel: return fail("the pass builds acceleration structures, which cannot be replayed");
            case Op::BindPipeline: addUnique(usedPipelines, rhi::readCmd<rhi::cmd::BindPipeline>(d).pipeline); break;
            case Op::PushConstants: addUnique(usedLayouts, rhi::readCmd<rhi::cmd::PushConstants>(d).layout); break;
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                addUnique(usedLayouts, c.layout);
                for (uint32_t k = 0; k < c.setCount; ++k) {
                    const auto set = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                    if (std::find(usedSets.begin(), usedSets.end(), set) != usedSets.end()) continue;
                    usedSets.push_back(set);
                    if (auto it = sets.find(set.value); it != sets.end())
                        for (const rhi::ResourceWrite& w : it->second.writes) {
                            addBuffer(w.buffer, kUseData);
                            addView(w.view);
                        }
                }
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                for (uint32_t k = 0; k < c.count; ++k)
                    addBuffer(rhi::readCmd<rhi::Buffer>(d + sizeof(rhi::cmd::BindVertexBuffers) + k * sizeof(rhi::Buffer)), kUseVertex);
                break;
            }
            case Op::BindIndexBuffer: addBuffer(rhi::readCmd<rhi::cmd::BindIndexBuffer>(d).buffer, kUseIndex); break;
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect: addBuffer(rhi::readCmd<rhi::cmd::DrawIndirect>(d).buffer, kUseIndirect); break;
            case Op::DrawIndexedIndirectCount: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirectCount>(d);
                addBuffer(c.buffer, kUseIndirect);
                addBuffer(c.countBuffer, kUseIndirect);
                break;
            }
            case Op::DispatchIndirect: addBuffer(rhi::readCmd<rhi::cmd::DispatchIndirect>(d).buffer, kUseIndirect); break;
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
                for (uint32_t k = 0; k < c.buffers; ++k) addBuffer(rhi::readCmd<rhi::BufferBarrier>(q + k * sizeof(rhi::BufferBarrier)).buffer, 0);
                break;
            }
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
                addBuffer(c.src, kUseData);
                addBuffer(c.dst, kUseData);
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                addBuffer(c.buffer, kUseData);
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
            case Op::FillBuffer: addBuffer(rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer, kUseData); break;
            case Op::UpdateBuffer: addBuffer(rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer, kUseData); break;
            default: break;
        }
    }

    // ---- objects used as they are: still the same objects?
    for (rhi::Pipeline pipe : usedPipelines) {
        auto it = pipelines.find(pipe.value);
        if (it == pipelines.end()) return fail("a pipeline of the pass was not recorded");
        if (!reg.alive(rhi::ObjectType::Pipeline, pipe.value, it->second.serial))
            return fail(std::format("pipeline '{}' was destroyed since the capture (a shader or material changed)", it->second.name));
    }
    for (rhi::PipelineLayout l : usedLayouts) {
        auto it = pipelineLayouts.find(l.value);
        if (it == pipelineLayouts.end() || !reg.alive(rhi::ObjectType::PipelineLayout, l.value, it->second.serial))
            return fail("a pipeline layout of the pass was destroyed since the capture");
    }

    // ---- textures the frame changes: copies (filled from the snapshot before the pass, else zero)
    // the layout the pass expects a texture in when it starts: the graph's tracking, else its first barrier
    auto firstLayout = [&](rhi::Texture t) {
        rhi::Layout found = rhi::Layout::ShaderReadOnly;
        bool done = false;
        forEachCommand(p.commands, [&](rhi::cmd::Op op, const uint8_t* d) {
            if (done || op != rhi::cmd::Op::Barrier) return;
            const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
            for (uint32_t k = 0; k < c.textures && !done; ++k) {
                const auto b = rhi::readCmd<rhi::TextureBarrier>(d + sizeof(rhi::cmd::BarrierCmd) + k * sizeof(rhi::TextureBarrier));
                if (b.texture == t) {
                    found = b.oldLayout;
                    done = true;
                }
            }
        });
        return found;
    };
    for (rhi::Texture t : usedTextures) {
        const uint32_t r = findTexture(g, t);
        if (r == UINT32_MAX) {  // not changed by the frame (materials, fonts): as it is, if it is still the same texture
            if (!textureAlive(t)) return fail(std::format("texture '{}' was destroyed since the capture", textureName(t)));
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
        d.name = nullptr;
        obj.textures.push_back(copy);
        obj.texMap[t.value] = copy;
        obj.copyDesc[copy.value] = d;
        ReplayObjects::TextureFill fill;
        fill.copy = copy;
        fill.resource = r;
        bool declared = false;
        for (const auto& [id, l] : p.layoutsBefore)
            if (id == r) {
                fill.before = l;
                declared = true;
            }
        if (!declared) fill.before = firstLayout(t);
        const uint32_t snap = snapshotBefore(g, r, pi);
        const uint32_t layers = d.type == rhi::TextureType::Tex3D ? 1u : std::max(d.layers, 1u);
        const bool full = snap < snapshots.size() && snapshots[snap].texture && snapshots[snap].mip == 0 && snapshots[snap].layer == 0 &&
                          snapshots[snap].mipCount == std::max(d.mips, 1u) && snapshots[snap].layerCount == layers;
        if (full) fill.snapshot = snap;
        else if (fill.before != rhi::Layout::Undefined && (!res.declared || res.imported || res.firstPass < pi))
            obj.notes.push_back(std::format("{}: its content before the pass is not known (no snapshot): starts as zero", res.name));
        obj.textureFills.push_back(fill);
    }

    // ---- buffers: Upload memory with the frame's bytes; the graph's buffers from their snapshots
    for (rhi::Buffer b : usedBuffers) {
        rhi::BufferDesc d;
        if (auto it = buffers.find(b.value); it != buffers.end()) d = it->second.desc;
        else if (auto info = reg.buffer(b)) d = info->desc;
        const std::string name = "Replay: " + bufferName(b);
        ReplayObjects::BufferFill fill;
        if (auto up = uploads.find(b.value); up != uploads.end()) {
            d.size = std::max<uint64_t>(d.size, up->second.size());
            d.name = name.c_str();
            fill.upload = &up->second;
        } else {
            const uint32_t r = findBuffer(g, b);
            if (r == UINT32_MAX) {  // meshes, persistent data the frame does not change
                if (!bufferAlive(b)) return fail(std::format("buffer '{}' was destroyed since the capture", bufferName(b)));
                continue;
            }
            const CaptureResource& res = g.resources[r];
            if (d.memory != rhi::Memory::GpuOnly) {
                // read back by the CPU (exposure, depth range): the replay writes a copy of its own, the
                // renderer's buffer keeps what the live frames put there
                d.usage |= rhi::buffer_usage::TransferDst;
                d.name = name.c_str();
                if (!d.size) d.size = res.size;
                const rhi::Buffer copy = device_.createBuffer(d);
                if (!copy) return fail("out of memory (replay copies)");
                obj.buffers.push_back(copy);
                obj.bufMap[b.value] = copy;
                fill.copy = copy;
                fill.size = d.size;
                obj.bufferFills.push_back(fill);
                continue;
            }
            d.usage |= rhi::buffer_usage::TransferDst | rhi::buffer_usage::TransferSrc;
            d.name = name.c_str();
            if (!d.size) d.size = res.size;
            const uint32_t snap = snapshotBefore(g, r, pi);
            const uint8_t use = bufferUse[b.value];
            if (snap < snapshots.size() && snapshots[snap].buffer) {
                fill.snapshot = snap;
            } else if (res.declared && !res.imported && res.firstPass >= pi) {
                // a transient buffer first used here: the frame had no content in it either (the pass
                // writes before it reads); zero instead of a pooled buffer's leftovers
            } else if (!res.declared && device_.debug().alive(rhi::ObjectType::Buffer, b.value, res.serial)) {
                // outside the graph (e.g. particles kept between frames): its content now, not the frame's
                fill.live = b;
                obj.notes.push_back(std::format("{}: outside the render graph, replayed with its current content (not the captured frame's)", res.name));
            } else {
                const bool dangerous = use & (kUseIndex | kUseVertex | kUseIndirect);
                const std::string as = (use & kUseIndirect) ? "indirect arguments" : (use & kUseIndex) ? "indices" : "vertices";
                if (dangerous)
                    return fail(std::format("buffer '{}' has no snapshot before the pass and is used as {}: a replay could hang the GPU. "
                                            "Raise the capture memory limit, or declare the buffer in the render graph.",
                                            res.name, as));
                if (!options.allowUnknownContent)
                    return fail(std::format("buffer '{}' has no snapshot before the pass (memory limit, buffer limit, or outside the graph): "
                                            "replaying would read zeros instead of its content.",
                                            res.name),
                                true);
                obj.notes.push_back(std::format("{}: its content before the pass is not known: replayed as zeros", res.name));
            }
        }
        const rhi::Buffer copy = device_.createBuffer(d);
        if (!copy) return fail("out of GPU memory (replay copies)");
        obj.buffers.push_back(copy);
        obj.bufMap[b.value] = copy;
        fill.copy = copy;
        fill.size = d.size;
        obj.bufferFills.push_back(fill);
    }

    // ---- views of the copies
    for (rhi::TextureView v : usedViews) {
        auto vi = views.find(v.value);
        if (vi == views.end()) return fail("a texture view of the pass was not recorded");
        auto t = obj.texMap.find(vi->second.texture.value);
        if (t == obj.texMap.end()) {
            if (!reg.alive(rhi::ObjectType::TextureView, v.value, vi->second.serial)) return fail("a texture view was destroyed since the capture");
            continue;
        }
        const rhi::TextureView nv = device_.createView(t->second, vi->second.desc);
        if (!nv) return fail("cannot make a view of a replay copy");
        obj.views.push_back(nv);
        obj.viewMap[v.value] = nv;
    }

    // ---- resource sets made again (per-frame ones always; persistent ones that point at copies)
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
        if (si->second.tableSize) continue;  // (made by createTable)
        for (const rhi::ResourceBinding& b : li->second.bindings) addSize(b.type, std::max(b.count, 1u));
        ++count;
    }
    if (count) {
        obj.pool = device_.createSetPool(count, sizes);
        if (!obj.pool) return fail("cannot make a resource set pool for the replay");
    }
    for (rhi::ResourceSet s : usedSets) {
        const rhi::SetInfo& info = sets.at(s.value);
        bool rebuild = !info.persistent || !reg.alive(rhi::ObjectType::ResourceSet, s.value, info.serial);
        for (const rhi::ResourceWrite& w : info.writes) rebuild |= obj.bufMap.contains(w.buffer.value) || obj.viewMap.contains(w.view.value);
        if (!rebuild) continue;
        const auto li = setLayouts.find(info.layout.value);
        if (!reg.alive(rhi::ObjectType::SetLayout, info.layout.value, li->second.serial)) return fail("a resource set layout was destroyed since the capture");
        // what the set points at that is not copied must still be the same object
        for (const rhi::ResourceWrite& w : info.writes) {
            if (w.buffer && !obj.bufMap.contains(w.buffer.value) && !bufferAlive(w.buffer))
                return fail(std::format("buffer '{}' was destroyed since the capture", bufferName(w.buffer)));
            if (w.view && !obj.viewMap.contains(w.view.value)) {
                auto vi = views.find(w.view.value);
                if (vi == views.end() || !reg.alive(rhi::ObjectType::TextureView, w.view.value, vi->second.serial))
                    return fail("a texture of a resource set was destroyed since the capture");
            }
        }
        const rhi::ResourceSet ns = info.tableSize ? device_.createTable(info.layout, info.tableSize) : device_.allocateSet(obj.pool, info.layout);
        if (!ns) return fail("cannot make a resource set for the replay");
        if (info.tableSize) obj.tables.push_back(ns);
        std::vector<rhi::ResourceWrite> writes = info.writes;
        if (info.tableSize) std::erase_if(writes, [](const rhi::ResourceWrite& w) { return !w.view; });  // elements never written
        for (rhi::ResourceWrite& w : writes) {
            if (w.buffer)
                if (auto it = obj.bufMap.find(w.buffer.value); it != obj.bufMap.end()) w.buffer = it->second;
            if (w.view)
                if (auto it = obj.viewMap.find(w.view.value); it != obj.viewMap.end()) w.view = it->second;
        }
        device_.updateSet(ns, writes);
        obj.setMap[s.value] = ns;
    }
    return true;
}

const CaptureReplay& FrameCapture::replay(uint32_t gi, uint32_t pi, uint32_t event, int slot, const ReplayOptions& options) {
    return startReplay(gi, pi, event, slot, options, true);
}

const CaptureReplay& FrameCapture::replayAsync(uint32_t gi, uint32_t pi, uint32_t event, int slot, const ReplayOptions& options) {
    return startReplay(gi, pi, event, slot, options, false);
}

bool FrameCapture::poll(int slot) {
    CaptureReplay& r = replays_[slot & 1];
    if (!r.pending) return true;
    if (!device_.finished(r.ticket)) return false;
    r.pending = false;
    const ReplayObjects& obj = replayObjects_[slot & 1];
    if (obj.probe && replayOptions_[slot & 1].probeResource != UINT32_MAX) {
        device_.invalidate(obj.probe, 0, 16);
        const auto* m = static_cast<const uint8_t*>(device_.mapped(obj.probe));
        rhi::Format format = rhi::Format::RGBA32Float;
        for (const auto& [res, tex] : r.textures)
            if (res == replayOptions_[slot & 1].probeResource)
                if (auto it = obj.copyDesc.find(tex.value); it != obj.copyDesc.end()) format = it->second.format;
        if (format == rhi::Format::D32FloatS8Uint) format = rhi::Format::D32Float;
        if (format == rhi::Format::D24UnormS8Uint) format = rhi::Format::X8D24Unorm;
        if (format == rhi::Format::D16UnormS8Uint) format = rhi::Format::D16Unorm;
        r.probeValid = m && rhi::decodeTexel(format, m, r.probe);
    }
    return true;
}

const CaptureReplay& FrameCapture::startReplay(uint32_t gi, uint32_t pi, uint32_t event, int slot, const ReplayOptions& options, bool wait) {
    slot &= 1;
    CaptureReplay& out = replays_[slot];
    // the slot's previous replay: the copies are refreshed in queue order, but its probe is read first
    if (out.pending) {
        device_.wait(out.ticket);
        poll(slot);
    }
    out = {};
    out.graph = gi;
    out.pass = pi;
    out.event = event;
    replayOptions_[slot] = options;
    auto fail = [&](std::string why, bool overridable = false) -> const CaptureReplay& {
        out.error = std::move(why);
        out.overridable = overridable;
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

    if (!prepareCopies(slot, gi, pi, out, options)) return out;
    ReplayObjects& obj = replayObjects_[slot];
    out.notes = obj.notes;
    auto mapTexture = [&](rhi::Texture t) {
        auto it = obj.texMap.find(t.value);
        return it != obj.texMap.end() ? it->second : t;
    };
    auto mapBuffer = [&](rhi::Buffer b) {
        auto it = obj.bufMap.find(b.value);
        return it != obj.bufMap.end() ? it->second : b;
    };
    auto mapView = [&](rhi::TextureView v) {
        auto it = obj.viewMap.find(v.value);
        return it != obj.viewMap.end() ? it->second : v;
    };

    // ---- indirect arguments and index ranges up to the event, checked on the CPU where they can be read
    {
        CaptureState state;
        uint32_t stateAtEvent = UINT32_MAX;
        // the bytes [offset, offset + size) the copy of `b` starts with (read back once per range)
        auto bytesOf = [&](rhi::Buffer b, uint64_t offset, uint64_t size) -> const std::vector<uint8_t>* {
            const uint64_t key = b.value ^ (offset * 0x9E3779B97F4A7C15ull) ^ (size << 1);
            if (auto it = obj.indirectBytes.find(key); it != obj.indirectBytes.end()) return &it->second;
            for (const ReplayObjects::BufferFill& f : obj.bufferFills) {
                if (f.copy != mapBuffer(b)) continue;
                std::vector<uint8_t>& bytes = obj.indirectBytes[key];
                if (f.upload) {
                    if (offset + size <= f.upload->size()) bytes.assign(f.upload->begin() + static_cast<std::ptrdiff_t>(offset), f.upload->begin() + static_cast<std::ptrdiff_t>(offset + size));
                } else if (f.snapshot != UINT32_MAX) {
                    const CaptureSnapshot& sn = snapshots[f.snapshot];
                    if (offset >= sn.offset && offset + size <= sn.offset + sn.bytes) readBufferRange(sn.buffer, offset - sn.offset, size, bytes);
                    else bytes.assign(static_cast<size_t>(size), 0);  // outside the snapshot: zero in the copy
                } else if (f.live) {
                    if (offset + size <= device_.bufferSize(f.live)) readBufferRange(f.live, offset, size, bytes);
                } else {
                    bytes.assign(static_cast<size_t>(size), 0);  // zero: harmless (nothing is drawn)
                }
                return &bytes;
            }
            return nullptr;
        };
        // a buffer written earlier in this pass holds what the GPU computed: not known to the CPU
        std::vector<uint64_t> writtenHere;
        for (uint32_t i = 0; i <= event; ++i) {
            const CaptureEvent& e = p.events[i];
            const uint8_t* d = commandData(p, e);
            using rhi::cmd::Op;
            switch (e.op) {
                case Op::CopyBuffer: writtenHere.push_back(rhi::readCmd<rhi::cmd::CopyBuffer>(d).dst.value); break;
                case Op::FillBuffer: writtenHere.push_back(rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer.value); break;
                case Op::UpdateBuffer: writtenHere.push_back(rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer.value); break;
                case Op::CopyTextureToBuffer: writtenHere.push_back(rhi::readCmd<rhi::cmd::CopyBufferTexture>(d).buffer.value); break;
                case Op::Dispatch:
                case Op::DispatchIndirect:
                case Op::Draw:
                case Op::DrawIndexed:
                case Op::DrawIndirect:
                case Op::DrawIndexedIndirect:
                case Op::DrawIndexedIndirectCount: {
                    // storage buffers bound now may be written by this command (conservative: every bound one)
                    state = stateAt(p, i, state, stateAtEvent);
                    stateAtEvent = i;
                    const CaptureState::BoundSet* bound = e.kind == CaptureEventKind::Dispatch ? state.computeSets : state.graphicsSets;
                    if (e.op == Op::DrawIndexed) {
                        const auto c = rhi::readCmd<rhi::cmd::DrawIndexed>(d);
                        const uint64_t indexSize = state.indexType == rhi::IndexType::Uint16 ? 2 : 4;
                        if (state.indexBuffer) {
                            uint64_t size = 0;
                            if (auto it = buffers.find(state.indexBuffer.value); it != buffers.end()) size = it->second.desc.size;
                            if (size && state.indexOffset + (uint64_t{c.firstIndex} + c.indexCount) * indexSize > size)
                                return fail(std::format("command {}: draws indices {}..{} past the end of the index buffer ({} B)", i, c.firstIndex,
                                                        uint64_t{c.firstIndex} + c.indexCount, size));
                        }
                        if (uint64_t{c.indexCount} * std::max(c.instanceCount, 1u) > kMaxVertices)
                            return fail(std::format("command {}: {} indices x {} instances is too much to replay", i, c.indexCount, c.instanceCount));
                    }
                    if (e.op == Op::Draw) {
                        const auto c = rhi::readCmd<rhi::cmd::Draw>(d);
                        if (uint64_t{c.vertexCount} * std::max(c.instanceCount, 1u) > kMaxVertices)
                            return fail(std::format("command {}: {} vertices x {} instances is too much to replay", i, c.vertexCount, c.instanceCount));
                    }
                    if (e.op == Op::DrawIndirect || e.op == Op::DrawIndexedIndirect || e.op == Op::DrawIndexedIndirectCount || e.op == Op::DispatchIndirect) {
                        rhi::Buffer argBuffer;
                        uint64_t offset = 0, stride = 0;
                        uint32_t drawCount = 1;
                        if (e.op == Op::DispatchIndirect) {
                            const auto c = rhi::readCmd<rhi::cmd::DispatchIndirect>(d);
                            argBuffer = c.buffer;
                            offset = c.offset;
                        } else if (e.op == Op::DrawIndexedIndirectCount) {
                            // (every record it may draw is checked, whatever the count says)
                            const auto c = rhi::readCmd<rhi::cmd::DrawIndirectCount>(d);
                            argBuffer = c.buffer;
                            offset = c.offset;
                            stride = c.stride;
                            drawCount = c.maxDraws;
                        } else {
                            const auto c = rhi::readCmd<rhi::cmd::DrawIndirect>(d);
                            argBuffer = c.buffer;
                            offset = c.offset;
                            stride = c.stride;
                            drawCount = c.drawCount;
                        }
                        const uint64_t argSize = e.op == Op::DispatchIndirect ? 12 : e.op == Op::DrawIndirect ? 16 : 20;
                        if (!stride) stride = argSize;
                        uint64_t bufferSize = 0;
                        if (auto it = buffers.find(argBuffer.value); it != buffers.end()) bufferSize = it->second.desc.size;
                        const uint64_t end = offset + stride * (drawCount ? drawCount - 1 : 0) + argSize;
                        if (bufferSize && end > bufferSize)
                            return fail(std::format("command {}: indirect arguments at {}..{} lie past the end of '{}' ({} B)", i, offset, end, bufferName(argBuffer),
                                                    bufferSize));
                        if (std::find(writtenHere.begin(), writtenHere.end(), argBuffer.value) != writtenHere.end()) {
                            out.notes.push_back(std::format("command {}: indirect arguments computed earlier in the pass (not checked on the CPU)", i));
                        } else {
                            const std::vector<uint8_t>* bytes = bytesOf(argBuffer, offset, end - offset);
                            for (uint32_t k = 0; bytes && k < std::max(drawCount, 1u); ++k) {
                                const uint64_t at = stride * k;
                                if (at + argSize > bytes->size()) break;
                                uint32_t a[5] = {};
                                std::memcpy(a, bytes->data() + at, argSize);
                                if (e.op == Op::DispatchIndirect) {
                                    if (a[0] > kMaxGroups || a[1] > kMaxGroups || a[2] > kMaxGroups || uint64_t{a[0]} * a[1] * a[2] > kMaxGroupsTotal)
                                        return fail(std::format("command {}: the indirect dispatch reads {} x {} x {} groups from '{}': not replayed", i, a[0], a[1],
                                                                a[2], bufferName(argBuffer)));
                                } else {
                                    // (vertex | index count, instance count, ...)
                                    if (uint64_t{a[0]} * std::max(a[1], 1u) > kMaxVertices)
                                        return fail(std::format("command {}: the indirect draw reads {} x {} from '{}': not replayed", i, a[0], a[1], bufferName(argBuffer)));
                                }
                            }
                        }
                    }
                    for (uint32_t set = 0; set < 8; ++set) {
                        auto si = sets.find(bound[set].set.value);
                        if (si == sets.end()) continue;
                        for (const rhi::ResourceWrite& w : si->second.writes)
                            if (w.buffer && (w.type == rhi::ResourceType::StorageBuffer || w.type == rhi::ResourceType::StorageBufferDynamic))
                                writtenHere.push_back(w.buffer.value);
                    }
                    break;
                }
                default: break;
            }
        }
    }

    rhi::CommandList list;
    // ---- fill the copies: snapshots before the pass, the frame's Upload bytes, live content, or zero
    for (const ReplayObjects::TextureFill& f : obj.textureFills) {
        const rhi::TextureDesc& d = obj.copyDesc[f.copy.value];
        const rhi::Aspect aspect = rhi::aspectOf(d.format);
        rhi::TextureBarrier toDst;
        toDst.texture = f.copy;
        toDst.aspect = aspect;
        toDst.oldLayout = rhi::Layout::Undefined;
        toDst.newLayout = rhi::Layout::TransferDst;
        toDst.srcStages = rhi::stage::AllCommands;  // an earlier replay of this pass may still read it
        toDst.srcAccess = rhi::access::MemoryRead | rhi::access::MemoryWrite;
        toDst.dstStages = rhi::stage::AllTransfer;  // copies and clears
        toDst.dstAccess = rhi::access::TransferWrite;
        list.barrier(toDst);
        if (f.snapshot != UINT32_MAX) {
            const CaptureSnapshot& s = snapshots[f.snapshot];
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
            list.copyTexture(s.texture, rhi::Layout::TransferSrc, f.copy, rhi::Layout::TransferDst, regions);
            std::swap(src.oldLayout, src.newLayout);
            src.srcStages = rhi::stage::Copy;
            src.srcAccess = 0;
            src.dstStages = rhi::stage::AllCommands;
            src.dstAccess = rhi::access::ShaderSampledRead;
            list.barrier(src);
        } else if (f.before == rhi::Layout::Undefined) {
            // the pass discards the content itself (its first barrier starts from Undefined)
        } else if (rhi::isDepthFormat(d.format)) {
            list.clearDepth(f.copy, rhi::Layout::TransferDst, 0.0f, 0, aspect);  // never garbage
        } else {
            const float zero[4] = {0, 0, 0, 0};
            list.clearColor(f.copy, rhi::Layout::TransferDst, zero);
        }
        if (f.before != rhi::Layout::Undefined && f.before != rhi::Layout::TransferDst) {
            rhi::TextureBarrier ready = toDst;
            ready.oldLayout = rhi::Layout::TransferDst;
            ready.newLayout = f.before;
            ready.srcStages = rhi::stage::AllTransfer;
            ready.srcAccess = rhi::access::TransferWrite;
            ready.dstStages = rhi::stage::AllCommands;
            ready.dstAccess = rhi::access::MemoryRead | rhi::access::MemoryWrite;
            list.barrier(ready);
        }
    }
    std::unordered_map<uint64_t, rhi::Layout> layout;  // copy -> its layout now
    for (const ReplayObjects::TextureFill& f : obj.textureFills)
        layout[f.copy.value] = f.before != rhi::Layout::Undefined ? f.before : rhi::Layout::TransferDst;
    list.barrier(rhi::MemoryBarrier{rhi::stage::AllCommands, rhi::access::MemoryRead | rhi::access::MemoryWrite, rhi::stage::AllTransfer, rhi::access::TransferWrite});
    for (const ReplayObjects::BufferFill& f : obj.bufferFills) {
        if (f.upload) {
            // Upload memory: written by the CPU (an earlier replay of this pass finished before: the
            // slot waits for it above)
            if (void* m = device_.mapped(f.copy)) {
                std::memcpy(m, f.upload->data(), f.upload->size());
                device_.flush(f.copy, 0, f.upload->size());
            }
        } else if (f.snapshot != UINT32_MAX) {
            const CaptureSnapshot& s = snapshots[f.snapshot];
            const uint64_t bytes = std::min(s.bytes, f.size > s.offset ? f.size - s.offset : 0);
            if (bytes < f.size && (f.size & ~3ull)) {  // what the snapshot does not cover
                list.fillBuffer(f.copy, 0, f.size & ~3ull, 0);
                list.barrier(rhi::MemoryBarrier{rhi::stage::AllTransfer, rhi::access::TransferWrite, rhi::stage::AllTransfer, rhi::access::TransferWrite});
            }
            if (bytes) list.copyBuffer(s.buffer, f.copy, rhi::BufferCopy{0, s.offset, bytes});
        } else if (f.live) {
            if (const uint64_t bytes = std::min(f.size, device_.bufferSize(f.live))) list.copyBuffer(f.live, f.copy, rhi::BufferCopy{0, 0, bytes});
        } else if (f.size & ~3ull) {
            list.fillBuffer(f.copy, 0, f.size & ~3ull, 0);
        }
    }
    list.barrier(rhi::MemoryBarrier{rhi::stage::AllTransfer | rhi::stage::Host, rhi::access::TransferWrite | rhi::access::HostWrite, rhi::stage::AllCommands,
                                    rhi::access::MemoryRead | rhi::access::MemoryWrite});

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
                if (labels > 0) {
                    --labels;
                    list.appendCommand(d);
                }
                break;
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                setScratch.resize(c.setCount);
                for (uint32_t k = 0; k < c.setCount; ++k) {
                    const auto s = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + k * sizeof(rhi::ResourceSet));
                    auto it = obj.setMap.find(s.value);
                    setScratch[k] = it != obj.setMap.end() ? it->second : s;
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
            case Op::DrawIndexedIndirectCount: {
                const auto c = rhi::readCmd<rhi::cmd::DrawIndirectCount>(d);
                list.drawIndexedIndirectCount(mapBuffer(c.buffer), c.offset, mapBuffer(c.countBuffer), c.countOffset, c.maxDraws, c.stride);
                break;
            }
            case Op::DispatchIndirect: {
                const auto c = rhi::readCmd<rhi::cmd::DispatchIndirect>(d);
                list.dispatchIndirect(mapBuffer(c.buffer), c.offset);
                break;
            }
            case Op::BeginRendering: {
                rendering = rhi::readCmd<rhi::RenderingInfo>(d);
                const rhi::RenderingInfo original = rendering;
                for (uint32_t k = 0; k < rendering.colorCount; ++k) {
                    rendering.colors[k].view = mapView(rendering.colors[k].view);
                    if (auto vi = views.find(original.colors[k].view.value); vi != views.end())
                        layout[mapTexture(vi->second.texture).value] = rendering.colors[k].layout;
                }
                if (rendering.hasDepth) {
                    rendering.depth.view = mapView(original.depth.view);
                    if (auto vi = views.find(original.depth.view.value); vi != views.end()) layout[mapTexture(vi->second.texture).value] = rendering.depth.layout;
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

    // ---- what the pass writes: readable in shaders (the preview, pixel reads)
    for (uint32_t r : p.written) {
        if (r >= g.resources.size() || g.resources[r].buffer) continue;
        auto it = obj.texMap.find(g.resources[r].texture.value);
        if (it == obj.texMap.end()) continue;
        const rhi::Texture copy = it->second;
        rhi::TextureBarrier b;
        b.texture = copy;
        b.aspect = rhi::aspectOf(obj.copyDesc[copy.value].format);
        b.oldLayout = layout[copy.value];
        b.newLayout = rhi::Layout::ShaderReadOnly;
        b.srcStages = rhi::stage::AllCommands;
        b.srcAccess = rhi::access::MemoryWrite;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead | rhi::access::TransferRead;
        if (b.oldLayout != rhi::Layout::ShaderReadOnly) list.barrier(b);
        out.textures.emplace_back(r, copy);
        layout[copy.value] = rhi::Layout::ShaderReadOnly;
    }
    // ---- one texel of a copy (pixel history), read back with the same submission
    if (options.probeResource != UINT32_MAX) {
        rhi::Texture probed;
        for (const auto& [res, tex] : out.textures)
            if (res == options.probeResource) probed = tex;
        const rhi::TextureDesc* pd = probed ? &obj.copyDesc[probed.value] : nullptr;
        if (pd && pd->samples <= 1 && !rhi::isCompressed(pd->format)) {
            if (!obj.probe) obj.probe = device_.createBuffer({16, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "Frame capture: pixel history readback"});
            if (obj.probe) {
                // the probe buffer is reused by every replay of the pass: after the previous copy into it
                list.barrier(rhi::MemoryBarrier{rhi::stage::AllTransfer | rhi::stage::Host, rhi::access::TransferWrite | rhi::access::HostRead, rhi::stage::Copy,
                                                rhi::access::TransferWrite});
                rhi::TextureBarrier b;
                b.texture = probed;
                b.aspect = rhi::aspectOf(pd->format);
                b.oldLayout = rhi::Layout::ShaderReadOnly;
                b.newLayout = rhi::Layout::TransferSrc;
                b.srcStages = rhi::stage::AllCommands;
                b.srcAccess = rhi::access::MemoryWrite;
                b.dstStages = rhi::stage::Copy;
                b.dstAccess = rhi::access::TransferRead;
                list.barrier(b);
                rhi::BufferTextureCopy copy;
                copy.texture.aspect = rhi::isDepthFormat(pd->format) ? rhi::aspect::Depth : rhi::aspect::Color;
                copy.texture.baseLayer = pd->type == rhi::TextureType::Tex3D ? 0 : std::min(options.probeLayer, std::max(pd->layers, 1u) - 1);
                copy.texture.z = pd->type == rhi::TextureType::Tex3D ? static_cast<int32_t>(options.probeLayer) : 0;
                copy.texture.x = static_cast<int32_t>(std::min(options.probeX, pd->width - 1));
                copy.texture.y = static_cast<int32_t>(std::min(options.probeY, pd->height - 1));
                copy.texture.width = copy.texture.height = 1;
                list.copyTextureToBuffer(probed, rhi::Layout::TransferSrc, obj.probe, std::span<const rhi::BufferTextureCopy>(&copy, 1));
                std::swap(b.oldLayout, b.newLayout);
                b.srcStages = rhi::stage::Copy;
                b.srcAccess = 0;
                b.dstStages = rhi::stage::AllCommands;
                b.dstAccess = rhi::access::ShaderSampledRead;
                list.barrier(b);
                list.barrier(rhi::MemoryBarrier{rhi::stage::Copy, rhi::access::TransferWrite, rhi::stage::Host, rhi::access::HostRead});
            }
        }
    }
    out.ticket = device_.submitAsync([&](rhi::CommandList& cmd) { cmd.append(list); });
    out.pending = true;
    if (wait) {
        device_.wait(out.ticket);
        poll(slot);
    } else {
        poll(slot);  // backends without background work are done already
    }
    out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return out;
}

bool FrameCapture::readTexel(rhi::Texture texture, const rhi::TextureDesc& desc, uint32_t x, uint32_t y, uint32_t layer, uint32_t mip, float out[4]) {
    if (!texture || desc.samples > 1 || rhi::isCompressed(desc.format)) return false;
    rhi::Format decodeAs = desc.format;
    if (desc.format == rhi::Format::D32FloatS8Uint) decodeAs = rhi::Format::D32Float;
    if (desc.format == rhi::Format::D24UnormS8Uint) decodeAs = rhi::Format::X8D24Unorm;
    if (desc.format == rhi::Format::D16UnormS8Uint) decodeAs = rhi::Format::D16Unorm;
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
    device_.destroyBuffer(buffer);
    return ok;
}

// ============================================================================== pixel history

PixelHistoryJob::PixelHistoryJob(FrameCapture& capture, uint32_t graph, uint32_t resource, uint32_t x, uint32_t y, uint32_t layer, size_t maxEvents)
    : capture_(capture), graph_(graph), resource_(resource), x_(x), y_(y), layer_(layer) {
    if (graph >= capture.graphs.size() || resource >= capture.graphs[graph].resources.size()) {
        done_ = true;
        return;
    }
    const CaptureGraph& g = capture.graphs[graph];
    const CaptureResource& res = g.resources[resource];
    if (res.buffer) {
        done_ = true;
        return;
    }
    // the value at the start of the frame (imported textures)
    for (const auto& [pass, snap] : res.history)
        if (pass == UINT32_MAX && snap < capture.snapshots.size() && capture.snapshots[snap].texture) {
            PixelHistoryEntry e;
            e.pass = 0;
            e.event = UINT32_MAX;
            if (auto info = capture.device().debug().texture(capture.snapshots[snap].texture);
                info && capture.readTexel(capture.snapshots[snap].texture, info->desc, x, y, layer, 0, e.value)) {
                std::memcpy(prev_, e.value, sizeof prev_);
                havePrev_ = true;
                e.note = "start of the frame";
                entries_.push_back(e);
            }
        }
    // every command that may write the texel: from the tree, without replaying anything
    for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
        const CapturePass& p = g.passes[pi];
        if (p.culled || std::find(p.written.begin(), p.written.end(), resource) == p.written.end()) continue;
        CaptureState state;
        uint32_t at = UINT32_MAX;
        for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
            const CaptureEvent& e = p.events[ei];
            const bool candidate = e.kind == CaptureEventKind::Draw || e.kind == CaptureEventKind::Dispatch || e.kind == CaptureEventKind::Clear ||
                                   e.kind == CaptureEventKind::Copy || e.op == rhi::cmd::Op::BeginRendering;
            if (!candidate) continue;
            if (e.kind == CaptureEventKind::Draw || e.op == rhi::cmd::Op::BeginRendering) {  // draws: only those rendering into this texture
                state = capture.stateAt(p, ei, state, at);
                at = ei;
                bool target = false;
                auto check = [&](rhi::TextureView v) {
                    if (auto vi = capture.views.find(v.value); vi != capture.views.end()) target |= vi->second.texture == res.texture;
                };
                for (uint32_t k = 0; k < state.rendering.colorCount; ++k) check(state.rendering.colors[k].view);
                if (state.rendering.hasDepth) check(state.rendering.depth.view);
                if (!target) continue;
            }
            if (candidates_.size() >= maxEvents) {
                PixelHistoryEntry stop;
                stop.pass = pi;
                stop.event = ei;
                stop.note = std::format("stopped after {} commands", maxEvents);
                stopEntry_ = stop;
                hasStop_ = true;
                return;
            }
            candidates_.emplace_back(pi, ei);
        }
    }
    if (candidates_.empty()) done_ = true;
}

void PixelHistoryJob::finishEntry() {
    const CaptureReplay& r = capture_.lastReplay(1);
    const auto [pi, ei] = candidates_[next_];
    PixelHistoryEntry h;
    h.pass = pi;
    h.event = ei;
    if (!r.valid()) {
        h.note = r.error;
    } else if (!r.probeValid) {
        h.note = r.texture(resource_) ? "cannot be read back (multisampled?)" : "not written up to this command";
    } else {
        std::memcpy(h.value, r.probe, sizeof h.value);
        h.changed = !havePrev_ || std::memcmp(prev_, h.value, sizeof prev_) != 0;
        const CapturePass& p = capture_.graphs[graph_].passes[pi];
        if (!h.changed && p.events[ei].kind == CaptureEventKind::Draw) {
            const CaptureState s = capture_.stateAt(p, ei);
            auto pit = capture_.pipelines.find(s.graphicsPipeline.value);
            if (pit != capture_.pipelines.end()) {
                const rhi::GraphicsState& gs = pit->second.graphics;
                if (gs.depthTest) h.note = "unchanged: outside the triangles, rejected by the depth test, or blended to the same value";
                else if (!gs.blend.empty() && gs.blend[0].writeMask == 0) h.note = "unchanged: color writes are masked off";
                else h.note = "unchanged: outside the triangles, or blended to the same value";
            }
        }
        std::memcpy(prev_, h.value, sizeof prev_);
        havePrev_ = true;
    }
    entries_.push_back(h);
    ++next_;
}

bool PixelHistoryJob::step() {
    if (done_) return true;
    if (inFlight_) {
        if (!capture_.poll(1)) return false;
        inFlight_ = false;
        finishEntry();
    }
    if (cancelled_ || next_ >= candidates_.size()) {
        if (!cancelled_ && hasStop_) entries_.push_back(stopEntry_);
        if (cancelled_) {
            PixelHistoryEntry stop;
            stop.note = "cancelled";
            stop.event = UINT32_MAX - 1;
            entries_.push_back(stop);
        }
        capture_.releaseReplay(1);
        done_ = true;
        return true;
    }
    const auto [pi, ei] = candidates_[next_];
    ReplayOptions o;
    o.probeResource = resource_;
    o.probeX = x_;
    o.probeY = y_;
    o.probeLayer = layer_;
    o.allowUnknownContent = true;  // a pixel's history: zeros where the content is not known (noted)
    const CaptureReplay& r = capture_.replayAsync(graph_, pi, ei, 1, o);
    if (!r.valid() || !r.pending) {
        finishEntry();  // failed (no GPU work) or done already
        return false;
    }
    inFlight_ = true;
    return false;
}

std::vector<PixelHistoryEntry> FrameCapture::pixelHistory(uint32_t gi, uint32_t resource, uint32_t x, uint32_t y, uint32_t layer, size_t maxEvents) {
    PixelHistoryJob job(*this, gi, resource, x, y, layer, maxEvents);
    while (!job.step())
        if (replays_[1].pending) device_.wait(replays_[1].ticket);
    return job.entries();
}

}  // namespace me::render
