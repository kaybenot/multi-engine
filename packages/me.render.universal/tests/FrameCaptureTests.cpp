// Frame Debugger coverage (docs/design/profiler-frame-debugger.md §5.8): renders the scenes of
// render_bench with every effect on and checks what the debugger relies on, so that a pass, a
// feature or a resource added later without a name (or outside the render graph) fails the build:
//
//   - every command of a frame lies inside a pass of the render graph (its label) - between passes
//     only the graph's own barriers and the renderer's frame timestamps,
//   - every pipeline, buffer and texture the commands use has a name (rhi::DebugRegistry),
//   - every render pass (BeginRendering) has attachments that are views of known textures,
//   - no Op::Native inside the graph (the only opaque command),
//   - every pass that ran has a GPU time once timestamps come back (when the device has them).
//
//   frame_capture_tests [--vfx <dir of .vfxc>] [--validation] [--tier=compat] [--rhi=...]
//
// Needs a GPU (a hidden window). Exit code: the number of failed checks.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "TerrainRenderer.h"
#include "DeferredLighting.h"
#include "TerrainRendering.h"
#include "VfxRendering.h"
#include "WaterRenderer.h"
#include "WaterRendering.h"
#include "me/assets/Mesh.h"
#include "me/core/FrameReport.h"
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/core/Profiler.h"
#include "me/render/AppWindow.h"
#include "me/render/CaptureTree.h"
#include "me/render/FrameCapture.h"
#include "me/render/GpuCosts.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"
#include "me/render/TexturePreview.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rhi/Debug.h"
#include "me/terrain/TerrainStore.h"
#include "me/rendering/VfxEffect.h"
#include "me/testing/Check.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t W = 640, H = 360;
int g_apiErrors = 0;
int g_graphErrors = 0;  // "render graph: ..." errors (an unclosed group)
bool g_webgpu = false;

void sink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && (message.find("[vulkan]") != std::string_view::npos || message.find("[webgpu]") != std::string_view::npos))
        ++g_apiErrors;
    if (level == LogLevel::Error && message.rfind("render graph:", 0) == 0) ++g_graphErrors;
    if (level >= LogLevel::Warn) std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
}

#include "BenchScenes.inl"

// Every effect the scene can show: what the debugger must see through.
void everything(Scene& s) {
    EnvironmentSettings& e = s.view.environment;
    e.ssgi.enabled = 1;
    e.ssr.enabled = 1;
    e.ambientOcclusion.intensity = 1.0f;
    e.motionBlur.intensity = 0.5f;
    e.depthOfField.mode = 1;
    e.fog.enabled = 1;
    e.fog.volumetric = 1;
    // contact shadows: their pipeline does not validate on WebGPU (an issue of the effect, open in
    // docs/design/profiler-frame-debugger.md), so not there
    s.shadows.contact.enabled = !g_webgpu;
    s.quality.ssgiQuality = 2;
}

// What one frame's commands of a renderer must satisfy.
struct FrameCheck {
    std::set<std::string> problems;  // each kind once per scene
    uint32_t commands = 0, labels = 0, renderPasses = 0, draws = 0, dispatches = 0;
};

void checkCommands(rhi::Device& device, std::span<const uint8_t> bytes, FrameCheck& out) {
    rhi::CommandList list;
    list.assign(bytes);
    rhi::CommandList::Reader reader(list);
    rhi::cmd::Op op;
    const uint8_t* d = nullptr;
    const rhi::DebugRegistry& reg = device.debug();
    int depth = 0;
    auto named = [&](const std::string& name, const char* what, uint64_t handle) {
        if (!name.empty() || !handle) return;
        out.problems.insert(std::string("unnamed ") + what);
    };
    auto texture = [&](rhi::Texture t, const char* what) {
        if (t) named(reg.name(t), what, t.value);
    };
    auto buffer = [&](rhi::Buffer b, const char* what) {
        if (b) named(reg.name(b), what, b.value);
    };
    auto view = [&](rhi::TextureView v, const char* what) {
        if (!v) return;
        const auto info = reg.view(v);
        if (!info) {
            out.problems.insert(std::string("unknown view: ") + what);
            return;
        }
        texture(info->texture, what);
    };
    while (reader.next(op, d)) {
        ++out.commands;
        using rhi::cmd::Op;
        if (op == Op::BeginLabel) {
            ++depth;
            ++out.labels;
            continue;
        }
        if (op == Op::EndLabel) {
            --depth;
            if (depth < 0) out.problems.insert("a label ended twice");
            continue;
        }
        if (depth == 0 && op != Op::Barrier && op != Op::ResetQueries && op != Op::WriteTimestamp && op != Op::Marker)
            out.problems.insert(std::string("a command outside every pass (op ") + std::to_string(static_cast<int>(op)) + ")");
        switch (op) {
            case Op::Native: out.problems.insert("Op::Native in the render graph"); break;
            case Op::BindPipeline: {
                const auto c = rhi::readCmd<rhi::cmd::BindPipeline>(d);
                named(reg.name(c.pipeline), "pipeline", c.pipeline.value);
                break;
            }
            case Op::BindVertexBuffers: {
                const auto c = rhi::readCmd<rhi::cmd::BindVertexBuffers>(d);
                for (uint32_t i = 0; i < c.count; ++i)
                    buffer(rhi::readCmd<rhi::Buffer>(d + sizeof(rhi::cmd::BindVertexBuffers) + i * sizeof(rhi::Buffer)), "vertex buffer");
                break;
            }
            case Op::BindIndexBuffer: buffer(rhi::readCmd<rhi::cmd::BindIndexBuffer>(d).buffer, "index buffer"); break;
            case Op::BindSets: {
                const auto c = rhi::readCmd<rhi::cmd::BindSets>(d);
                for (uint32_t i = 0; i < c.setCount; ++i) {
                    const auto set = rhi::readCmd<rhi::ResourceSet>(d + sizeof(rhi::cmd::BindSets) + i * sizeof(rhi::ResourceSet));
                    if (const auto info = reg.set(set))
                        for (const rhi::ResourceWrite& w : info->writes) {
                            buffer(w.buffer, "buffer in a resource set");
                            view(w.view, "texture in a resource set");
                        }
                }
                break;
            }
            case Op::BeginRendering: {
                ++out.renderPasses;
                const auto ri = rhi::readCmd<rhi::RenderingInfo>(d);
                for (uint32_t i = 0; i < ri.colorCount; ++i) view(ri.colors[i].view, "color attachment");
                if (ri.hasDepth) view(ri.depth.view, "depth attachment");
                break;
            }
            case Op::Draw:
            case Op::DrawIndexed:
            case Op::DrawIndirect:
            case Op::DrawIndexedIndirect:
            case Op::DrawIndexedIndirectCount: ++out.draws; break;
            case Op::Dispatch:
            case Op::DispatchIndirect: ++out.dispatches; break;
            case Op::CopyBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBuffer>(d);
                buffer(c.src, "copy source");
                buffer(c.dst, "copy destination");
                break;
            }
            case Op::CopyBufferToTexture:
            case Op::CopyTextureToBuffer: {
                const auto c = rhi::readCmd<rhi::cmd::CopyBufferTexture>(d);
                buffer(c.buffer, "copy buffer");
                texture(c.texture, "copy texture");
                break;
            }
            case Op::CopyTexture: {
                const auto c = rhi::readCmd<rhi::cmd::CopyTexture>(d);
                texture(c.src, "copy source");
                texture(c.dst, "copy destination");
                break;
            }
            case Op::ClearColor: texture(rhi::readCmd<rhi::cmd::ClearColor>(d).texture, "cleared texture"); break;
            case Op::ClearDepth: texture(rhi::readCmd<rhi::cmd::ClearDepth>(d).texture, "cleared texture"); break;
            case Op::FillBuffer: buffer(rhi::readCmd<rhi::cmd::FillBuffer>(d).buffer, "filled buffer"); break;
            case Op::UpdateBuffer: buffer(rhi::readCmd<rhi::cmd::UpdateBuffer>(d).buffer, "updated buffer"); break;
            default: break;
        }
    }
    if (depth != 0) out.problems.insert("labels not balanced");
}

void runScene(AppWindow& app, SceneRenderer& renderer, Scene s, const char* variant) {
    std::printf("%s%s\n", s.name.c_str(), variant);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel(s.name);
    s.view.cut = true;
    FrameCheck check;
    rhi::Device& device = app.device();
    // the persistent sets are recorded always; the per-frame ones only while tracked (as in a capture)
    device.debug().setTrackFrameSets(true);
    const float dt = 1.0f / 60.0f;
    for (int f = 0; f < 6; ++f) {
        s.view.time = static_cast<float>(f) * dt;
        s.view.deltaTime = dt;
        if (s.animate) s.animate(s, s.view.time);
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            const size_t before = cmd.data().size();
            renderer.render(cmd, frameIndex, s.view, s.items);
            if (f == 5) checkCommands(device, cmd.data().subspan(before), check);
        });
        s.view.cut = false;
    }
    device.debug().setTrackFrameSets(false);
    for (const std::string& p : check.problems) std::printf("  problem: %s\n", p.c_str());
    CHECK(check.problems.empty());
    CHECK(check.labels > 0);
    // every pass of the last complete frame that ran has a GPU time (timestamps of an older frame)
    if (device.caps().timestamps) {
        uint32_t timed = 0, untimed = 0;
        for (const RGExecutionInfo& e : renderer.graph().lastFrame())
            for (const RGPassInfo& p : e.passes) {
                if (p.culled) continue;
                if (p.gpuMs >= 0) ++timed;
                else {
                    ++untimed;
                    std::printf("  no GPU time: %s / %s\n", e.label.c_str(), p.name.c_str());
                }
            }
        CHECK(untimed == 0);
        CHECK(timed > 0);
    }
    // every resource of the graph has a name
    for (const RGExecutionInfo& e : renderer.graph().lastFrame())
        for (const RGResourceInfo& r : e.resources) CHECK(!r.name.empty());
    // every pass sits in a group of passes (the frame's phases, a feature's group): a pass at the top
    // level is a warning (the Frame Debugger still shows it, just not where it belongs). Passes that may
    // stay at the top level are listed here, never in the debugger.
    static const std::set<std::string> topLevelAllowed = {};
    std::set<std::string> topLevel;
    for (const RGExecutionInfo& e : renderer.graph().lastFrame())
        for (const RGPassInfo& p : e.passes)
            if (p.group == UINT32_MAX && !topLevelAllowed.contains(p.name)) topLevel.insert(p.name);
    for (const std::string& name : topLevel) std::printf("  warning: pass outside any group: %s\n", name.c_str());
    std::printf("  %u commands, %u labels, %u render passes, %u draws, %u dispatches\n", check.commands, check.labels, check.renderPasses,
                check.draws, check.dispatches);
}

// Every texel of mip 0 (all layers) as bytes (depth formats: the depth aspect); empty for MSAA.
std::vector<uint8_t> readRaw(rhi::Device& device, rhi::Texture texture) {
    std::vector<uint8_t> out;
    const auto info = device.debug().texture(texture);
    if (!info || info->desc.samples > 1) return out;
    const rhi::TextureDesc& d = info->desc;
    uint32_t bpp = rhi::bytesPerPixel(d.format);
    if (d.format == rhi::Format::D32FloatS8Uint || d.format == rhi::Format::D24UnormS8Uint) bpp = 4;
    const uint32_t layers = d.type == rhi::TextureType::Tex3D ? d.depth : std::max(d.layers, 1u);
    const uint64_t bytes = uint64_t{d.width} * d.height * layers * bpp;
    const rhi::Buffer buffer = device.createBuffer({bytes, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "test readback"});
    device.waitIdle();
    device.immediate([&](rhi::CommandList& cmd) {
        rhi::TextureBarrier b;
        b.texture = texture;
        b.aspect = rhi::aspectOf(d.format);
        b.oldLayout = rhi::Layout::ShaderReadOnly;
        b.newLayout = rhi::Layout::TransferSrc;
        b.srcStages = rhi::stage::AllCommands;
        b.dstStages = rhi::stage::Copy;
        b.dstAccess = rhi::access::TransferRead;
        cmd.barrier(b);
        rhi::BufferTextureCopy c;
        c.texture.aspect = rhi::isDepthFormat(d.format) ? rhi::aspect::Depth : rhi::aspect::Color;
        c.texture.layerCount = d.type == rhi::TextureType::Tex3D ? 1 : layers;
        c.texture.width = d.width;
        c.texture.height = d.height;
        c.texture.depth = d.type == rhi::TextureType::Tex3D ? d.depth : 1;
        cmd.copyTextureToBuffer(texture, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&c, 1));
        std::swap(b.oldLayout, b.newLayout);
        b.srcStages = rhi::stage::Copy;
        b.dstStages = rhi::stage::AllCommands;
        b.dstAccess = rhi::access::ShaderSampledRead;
        cmd.barrier(b);
    });
    device.invalidate(buffer, 0, bytes);
    if (const auto* m = static_cast<const uint8_t*>(device.mapped(buffer))) out.assign(m, m + bytes);
    device.destroyBuffer(buffer);
    return out;
}

// One frame of `s` through the hub; returns the completed capture (null when it did not complete).
std::shared_ptr<FrameCapture> captureFrame(AppWindow& app, SceneRenderer& renderer, Scene& s, const std::string& filter,
                                           const std::function<void(rhi::CommandList&, uint32_t)>& extra = {}) {
    FrameCapture::Settings settings;
    settings.filter = filter;
    auto capture = std::make_shared<FrameCapture>(app.device(), settings);
    frameCaptureHub().request(capture);
    for (int f = 0; f < 3 && !capture->complete(); ++f) {
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            renderer.render(cmd, frameIndex, s.view, s.items);
            if (extra) extra(cmd, frameIndex);
        });
        frameCaptureHub().update(app.device(), app.device().frameNumber());
    }
    return capture->complete() ? capture : nullptr;
}

// Stage 2 of the Frame Debugger: what a capture holds (docs/design/profiler-frame-debugger.md §5.4).
void testCapture(AppWindow& app, SceneRenderer& renderer) {
    std::printf("capture\n");
    rhi::Device& device = app.device();
    Scene s = simpleScene();
    everything(s);
    s.quality.antiAliasing = AntiAliasing::None;  // the last pass writes exactly what the view shows
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("Scene view");
    auto frames = [&](int n) {
        for (int f = 0; f < n; ++f) {
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
        }
    };
    frames(40);  // pools, shadows and GPU times settled
    device.waitIdle();
    device.flushDeferred();
    const size_t texturesBefore = device.debug().count(rhi::ObjectType::Texture);
    const size_t buffersBefore = device.debug().count(rhi::ObjectType::Buffer);
    const auto passesBefore = renderer.graph().lastFrame();
    size_t expectedPasses = 0;
    for (const RGExecutionInfo& e : passesBefore) expectedPasses += e.passes.size();
    {
        std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
        CHECK(capture != nullptr);
        if (!capture) return;
        CHECK(capture->graphs.size() == 1);
        if (capture->graphs.empty()) return;
        const CaptureGraph& g = capture->graphs[0];
        CHECK(g.label == "Scene view");
        std::printf("  %zu passes (%zu expected), %zu resources, %zu snapshots, %.1f MB, aliasing saves %.1f MB\n", g.passes.size(), expectedPasses,
                    g.resources.size(), capture->snapshots.size(), static_cast<double>(capture->snapshotBytes) / (1024.0 * 1024.0),
                    static_cast<double>(g.aliasedBytes) / (1024.0 * 1024.0));
        CHECK(g.passes.size() == expectedPasses);
        size_t events = 0, draws = 0;
        for (const CapturePass& p : g.passes) {
            if (p.culled) {
                CHECK(p.commands.empty());
                continue;
            }
            CHECK(!p.commands.empty());
            CHECK(!p.events.empty());
            events += p.events.size();
            for (const CaptureEvent& e : p.events) draws += e.kind == CaptureEventKind::Draw;
            // the state of every event can be worked out
            if (!p.events.empty()) (void)capture->stateAt(p, static_cast<uint32_t>(p.events.size() - 1));
            for (uint32_t snap : p.after) CHECK(snap < capture->snapshots.size());
        }
        CHECK(events > 0);
        CHECK(draws > 0);
        // the shadow pass draws into cascades: a snapshot per render pass (cascade) inside it
        for (const CapturePass& p : g.passes)
            if (p.name == "Shadows" && !p.culled) {
                CHECK(!p.renderPasses.empty());
                for (const CaptureRenderPass& rp : p.renderPasses) CHECK(!rp.snapshots.empty());
            }
        // the output after the last pass that wrote it == what the view shows
        uint32_t output = UINT32_MAX;
        for (uint32_t r = 0; r < g.resources.size(); ++r)
            if (g.resources[r].name == "Camera Output") output = r;
        CHECK(output != UINT32_MAX);
        if (output != UINT32_MAX && !g.resources[output].history.empty()) {
            const CaptureSnapshot& snap = capture->snapshots[g.resources[output].history.back().second];
            CHECK(snap.skipped.empty());
            if (snap.texture) {
                const std::vector<uint8_t> a = rhi::readTexture(device, snap.texture, snap.width, snap.height);
                const std::vector<uint8_t> b = rhi::readTexture(device, renderer.colorImage(), snap.width, snap.height);
                size_t diff = 0;
                for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) diff += a[i] != b[i];
                std::printf("  final snapshot vs view: %zu of %zu bytes differ\n", diff, a.size());
                CHECK(!a.empty() && a.size() == b.size() && diff == 0);
            }
        }
        // ---- replay (etap 4): the last command of a pass gives the snapshot after it; the barrier that
        // opens a pass (before anything wrote) gives the snapshot before it
        if (device.caps().frameCaptureReplay) {
            uint32_t passes = 0, compared = 0, differing = 0, beforeCompared = 0, beforeDiffering = 0;
            double replayMs = 0, worstMs = 0;
            for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
                const CapturePass& p = g.passes[pi];
                if (p.culled || p.events.empty()) continue;
                const CaptureReplay& r = capture->replay(0, pi, static_cast<uint32_t>(p.events.size() - 1));
                if (!r.valid()) {
                    std::printf("  replay of %s: %s\n", p.name.c_str(), r.error.c_str());
                    CHECK(r.valid());
                    continue;
                }
                ++passes;
                replayMs += r.milliseconds;
                worstMs = std::max(worstMs, r.milliseconds);
                for (const auto& [res, tex] : r.textures) {
                    const uint32_t snap = capture->snapshotAfter(g, res, pi);
                    if (snap >= capture->snapshots.size() || !capture->snapshots[snap].texture) continue;
                    // snapshots after a render pass inside the pass cover one layer: compare full ones only
                    const CaptureSnapshot& sn = capture->snapshots[snap];
                    if (sn.mip != 0 || sn.layer != 0 || sn.layerCount != std::max(g.resources[res].desc.layers, 1u)) continue;
                    const std::vector<uint8_t> a = readRaw(device, tex), b = readRaw(device, sn.texture);
                    if (a.empty() || a.size() != b.size()) continue;
                    ++compared;
                    if (a != b) {
                        ++differing;
                        size_t n = 0;
                        for (size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
                        std::printf("  replay != snapshot after %s: %s (%zu of %zu bytes)\n", p.name.c_str(), g.resources[res].name.c_str(), n, a.size());
                    }
                }
                // the first barrier of the pass: textures that keep their content (old layout known) = before
                for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
                    if (p.events[ei].op != rhi::cmd::Op::Barrier) continue;
                    const uint8_t* d = capture->commandData(p, p.events[ei]);
                    const auto c = rhi::readCmd<rhi::cmd::BarrierCmd>(d);
                    const CaptureReplay& rb = capture->replay(0, pi, ei, 1);
                    for (uint32_t k = 0; k < c.textures && rb.valid(); ++k) {
                        const auto tb = rhi::readCmd<rhi::TextureBarrier>(d + sizeof(rhi::cmd::BarrierCmd) + k * sizeof(rhi::TextureBarrier));
                        if (tb.oldLayout == rhi::Layout::Undefined) continue;  // discarded: nothing to compare
                        const uint32_t res = capture->findTexture(g, tb.texture);
                        const rhi::Texture tex = rb.texture(res);
                        const uint32_t snap = capture->snapshotBefore(g, res, pi);
                        if (!tex || snap >= capture->snapshots.size() || !capture->snapshots[snap].texture) continue;
                        const std::vector<uint8_t> a = readRaw(device, tex), b = readRaw(device, capture->snapshots[snap].texture);
                        if (a.empty() || a.size() != b.size()) continue;
                        ++beforeCompared;
                        if (a != b) {
                            ++beforeDiffering;
                            std::printf("  replay to the opening barrier != snapshot before %s: %s\n", p.name.c_str(), g.resources[res].name.c_str());
                        }
                    }
                    break;
                }
            }
            std::printf("  replay: %u passes (%.1f ms on average, %.1f ms at worst), after: %u textures compared, %u differ; before: %u compared, %u differ\n",
                        passes, passes ? replayMs / passes : 0.0, worstMs, compared, differing, beforeCompared, beforeDiffering);
            CHECK(passes > 0 && compared > 0);
            CHECK(differing == 0);
            CHECK(beforeDiffering == 0);
            // pixel history of the output's center: the passes that write it, the last value = the snapshot's
            uint32_t out = UINT32_MAX;
            for (uint32_t r = 0; r < g.resources.size(); ++r)
                if (g.resources[r].name == "Camera Color") out = r;
            if (out != UINT32_MAX) {
                const auto t0 = std::chrono::steady_clock::now();
                const std::vector<PixelHistoryEntry> h = capture->pixelHistory(0, out, W / 2, H / 2, 0);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                uint32_t changed = 0;
                for (const PixelHistoryEntry& e : h) changed += e.changed;
                std::printf("  pixel history of Camera Color (%u, %u): %zu steps, %u changed it, %.0f ms\n", W / 2, H / 2, h.size(), changed, ms);
                CHECK(!h.empty());
                CHECK(changed > 0);
            }
        }
    }
    // the capture released: no objects left behind (its copies and images were destroyed)
    frames(4);
    device.waitIdle();
    device.flushDeferred();
    const size_t texturesAfter = device.debug().count(rhi::ObjectType::Texture);
    const size_t buffersAfter = device.debug().count(rhi::ObjectType::Buffer);
    std::printf("  RHI objects: textures %zu -> %zu, buffers %zu -> %zu\n", texturesBefore, texturesAfter, buffersBefore, buffersAfter);
    CHECK(texturesAfter <= texturesBefore);
    CHECK(buffersAfter <= buffersBefore);

    // two graphs in one frame: the filter picks one, an empty filter takes both
    auto second = [&](rhi::CommandList& cmd, uint32_t frameIndex) {
        renderer.setLabel("Game view");
        renderer.render(cmd, frameIndex, s.view, s.items);
        renderer.setLabel("Scene view");
    };
    if (auto c = captureFrame(app, renderer, s, "Game view", second)) {
        CHECK(c->graphs.size() == 1 && c->graphs[0].label == "Game view");
    } else {
        CHECK(false);
    }
    if (auto c = captureFrame(app, renderer, s, "", second)) {
        CHECK(c->graphs.size() == 2);
    } else {
        CHECK(false);
    }
}

// The Frame Debugger's tree without its window (me/render/CaptureTree.h): graphs as roots, the
// renderer's groups, repetitions collapsed, numbered passes, stable keys.
void testCaptureTree(AppWindow& app) {
    std::printf("capture tree\n");
    rhi::Device& device = app.device();
    FrameCapture capture(device, {});
    auto addPass = [](CaptureGraph& g, const char* name, uint32_t group, bool culled = false) {
        CapturePass p;
        p.name = name;
        p.group = group;
        p.culled = culled;
        p.gpuMs = culled ? -1.0f : 0.5f;
        for (const CapturePass& o : g.passes) p.occurrence += o.group == group && o.name == p.name;
        g.passes.push_back(std::move(p));
    };
    // graph 0: Post-processing > Bloom > {Prefilter, Down x3, Up x2}, Post-processing > Uber; a top-level pass; a culled one
    CaptureGraph& a = capture.graphs.emplace_back();
    a.label = "Scene view";
    a.groups = {{"Post-processing", UINT32_MAX, 0}, {"Bloom", 0, 1}, {"Empty", 0, 1}};
    addPass(a, "Opaque", UINT32_MAX);
    addPass(a, "Bloom Prefilter", 1);
    addPass(a, "Bloom Down", 1);
    addPass(a, "Bloom Down", 1);
    addPass(a, "Bloom Down", 1);
    addPass(a, "Bloom Up", 1);
    addPass(a, "Bloom Up", 1);
    addPass(a, "Uber Post", 0);
    addPass(a, "Debug", 0, true);
    // graph 1: another view with the same label: its own root
    CaptureGraph& b = capture.graphs.emplace_back();
    b.label = "Scene view";
    addPass(b, "Opaque", UINT32_MAX);

    CaptureTree tree;
    tree.build(capture, {});
    CHECK(tree.roots().size() == 2);
    const CaptureTreeNode& root = tree.node(tree.roots()[0]);
    CHECK(root.kind == CaptureTreeNode::Kind::Graph && root.name == "Scene view");
    CHECK(root.children.size() == 2);  // Opaque, Post-processing (the empty group is not shown)
    const uint32_t post = root.children.size() > 1 ? root.children[1] : 0;
    CHECK(tree.node(post).kind == CaptureTreeNode::Kind::Group && tree.node(post).name == "Post-processing");
    CHECK(tree.node(post).children.size() == 2);  // Bloom, Uber Post (Debug was culled: hidden)
    const uint32_t bloom = tree.node(post).children.empty() ? 0 : tree.node(post).children[0];
    CHECK(tree.node(bloom).name == "Bloom" && tree.node(bloom).children.size() == 3);  // Prefilter, Down x3, Up x2
    if (tree.node(bloom).children.size() == 3) {
        const CaptureTreeNode& down = tree.node(tree.node(bloom).children[1]);
        CHECK(down.kind == CaptureTreeNode::Kind::Repeat && down.name == "Bloom Down" && down.repeat == 3);
        CHECK(down.children.size() == 3 && tree.node(down.children[2]).name == "Bloom Down #3");
        CHECK(tree.path(down.children[2]) == "Scene view > Post-processing > Bloom > Bloom Down #3");
        const CaptureTreeNode& up = tree.node(tree.node(bloom).children[2]);
        CHECK(up.kind == CaptureTreeNode::Kind::Repeat && up.repeat == 2);
        CHECK(std::abs(tree.node(bloom).gpuMs - 3.0f) < 1e-4f);  // six passes x 0.5 ms
        CHECK(tree.node(post).passes == 7);
    }
    // keys: the same frame structure gives the same keys, and keys find the same nodes
    const uint32_t third = tree.findPass(0, 4);
    CHECK(third != UINT32_MAX && tree.node(third).key == "Scene view/Post-processing/Bloom/Bloom Down#2");
    CHECK(tree.findKey(tree.node(third).key) == third);
    CHECK(tree.node(tree.roots()[1]).key == "Scene view#1");
    // culled passes on request
    tree.build(capture, {.showCulled = true});
    CHECK(tree.findPass(0, 8) != UINT32_MAX && tree.node(tree.findPass(0, 8)).culled);
    // without collapsing: the passes side by side
    tree.build(capture, {.collapseRepeats = false});
    CHECK(tree.node(tree.findPass(0, 3)).parent == tree.findKey("Scene view/Post-processing/Bloom"));

    // a group left open is an error of the graph (debug builds), closed at compile()
    RenderGraph graph;
    graph.init(device);
    graph.begin(0);
    const int before = g_graphErrors;
    graph.beginGroup("Left open");
    graph.addPass("Lonely", RGPassType::Compute, [](RGBuilder& bld) -> RGExecute {
        bld.sideEffects();
        return {};
    });
    graph.compile();
#ifndef NDEBUG
    CHECK(g_graphErrors == before + 1);
#else
    (void)before;
#endif
    graph.shutdown();
}

// The groups of a real frame: the renderer's phases and the effects' groups in the capture and its
// tree (no name of a pass or group in the tree's code; these checks only read the result).
void testCaptureGroups(AppWindow& app, SceneRenderer& renderer) {
    std::printf("capture groups\n");
    Scene s = simpleScene();
    everything(s);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("Scene view");
    for (int f = 0; f < 4; ++f) {
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
    }
    std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
    CHECK(capture != nullptr);
    if (!capture || capture->graphs.empty()) return;
    const CaptureGraph& g = capture->graphs[0];
    CHECK(!g.groups.empty());
    CaptureTree tree;
    tree.build(*capture, {});
    const uint32_t bloom = tree.findKey("Scene view/Post-processing/Bloom");
    CHECK(bloom != UINT32_MAX);
    bool repeat = false;
    if (bloom != UINT32_MAX)
        for (uint32_t c : tree.node(bloom).children) repeat |= tree.node(c).kind == CaptureTreeNode::Kind::Repeat && tree.node(c).repeat >= 2;
    CHECK(repeat);  // "Bloom Down x N"
    size_t topLevelPasses = 0;
    for (uint32_t c : tree.node(tree.roots()[0]).children) topLevelPasses += tree.node(c).kind == CaptureTreeNode::Kind::Pass;
    std::printf("  %zu groups, tree of %zu nodes, %zu passes at the top level, bloom %s\n", g.groups.size(), tree.size(), topLevelPasses,
                bloom != UINT32_MAX ? tree.path(bloom).c_str() : "-");
    CHECK(topLevelPasses == 0);
    // the group's GPU time is the sum of its passes'
    if (bloom != UINT32_MAX && app.device().caps().timestamps) CHECK(tree.node(bloom).gpuMs >= 0);
}

// What the Frame Debugger's tree costs on a big capture (docs/design/profiler-benchmark.md, "Stabilność i
// okna"): the window before the model (every frame: a text per command, each walking its pass from the
// start for the pipeline's name, when a search is active or the tree is open) against the model (built
// once per capture: the tree, the texts with one walk per pass, checkpoints; a search filters it once).
void testTreeCost(AppWindow& app, SceneRenderer& renderer) {
    Scene s = crowdScene(renderer, 600);
    everything(s);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("Scene view");
    for (int f = 0; f < 3; ++f) {
        s.view.time = static_cast<float>(f) / 60.0f;
        s.view.deltaTime = 1.0f / 60.0f;
        if (s.animate) s.animate(s, s.view.time);
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
    }
    std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
    CHECK(capture != nullptr);
    if (!capture || capture->graphs.empty()) return;
    const CaptureGraph& g = capture->graphs[0];
    size_t events = 0, draws = 0;
    for (const CapturePass& p : g.passes)
        for (const CaptureEvent& e : p.events) {
            ++events;
            draws += e.kind == CaptureEventKind::Draw;
        }
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
    // ---- before: a text per command every frame, the state walked from the pass's start for each
    std::string sink;
    auto t0 = Clock::now();
    for (const CapturePass& p : g.passes)
        for (uint32_t i = 0; i < p.events.size(); ++i) {
            const CaptureEvent& e = p.events[i];
            if (e.kind == CaptureEventKind::Tag || e.kind == CaptureEventKind::Timing || e.kind == CaptureEventKind::State) continue;
            if ((e.kind == CaptureEventKind::Draw && e.tag == UINT32_MAX) || e.kind == CaptureEventKind::Dispatch) {
                const CaptureState st = capture->stateAt(p, i);
                sink = std::format("{} {}", i, st.graphicsPipeline.value + st.computePipeline.value);
            } else {
                sink = std::format("{} {}", i, static_cast<int>(e.op));
            }
        }
    const double before = ms(t0);
    // ---- after: the model and the texts once (one walk through each pass)
    t0 = Clock::now();
    CaptureTree tree;
    tree.build(*capture, {});
    size_t texts = 0;
    for (const CapturePass& p : g.passes) {
        CaptureState st;
        uint32_t at = UINT32_MAX;
        for (uint32_t i = 0; i < p.events.size(); ++i) {
            st = capture->stateAt(p, i, st, at);
            at = i;
            sink = std::format("{} {}", i, st.graphicsPipeline.value + st.computePipeline.value);
            ++texts;
        }
    }
    const double build = ms(t0);
    // a search: every node's text compared once (not every frame)
    t0 = Clock::now();
    size_t matches = 0;
    for (const CaptureTreeNode& n : tree.nodes()) matches += n.name.find("Opaque") != std::string::npos;
    const double search = ms(t0);
    std::printf("tree cost: %zu commands, %zu draws, %zu nodes; before: %.2f ms every frame; after: %.2f ms once per capture, a search %.3f ms once\n",
                events, draws, tree.size(), before, build, search);
    CHECK(draws >= 5000);
    (void)matches;
    (void)texts;
}

#include "FrameCaptureStress.inl"

}  // namespace

// The profiler's GPU track (docs/design/profiler-frame-debugger.md §6): while a recorder wants GPU
// zones, every measured pass and (Vulkan) every label group inside non-raster passes arrives as a
// zone on the CPU's clock; frames keep rendering normally.
struct GpuSink final : profiling::Sink {
    struct Z {
        std::string name, track;
        uint16_t depth;
        profiling::GpuZoneKind kind;
        int64_t start, end;
    };
    std::vector<Z> zones;
    void begin(const profiling::ZoneDesc*) override {}
    void begin(const char*) override {}
    void end() override {}
    void counter(const char*, double) override {}
    void frame(const char*) override {}
    void gpu(const profiling::GpuZone& z) override { zones.push_back({z.name, z.track, z.depth, z.kind, z.start, z.end}); }
};

void testGpuTimeline(AppWindow& app, SceneRenderer& renderer) {
    rhi::Device& device = app.device();
    if (!device.caps().timestamps) {
        std::printf("GPU track: no timestamps on this device (skipped)\n");
        return;
    }
    Scene s = simpleScene();
    everything(s);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("GPU track");
    s.view.cut = true;
    GpuSink sink;
    profiling::addReceiver(&sink);
    profiling::setGpuTimeline(true);
    for (int f = 0; f < 8; ++f) {
        s.view.time = static_cast<float>(f) / 60.0f;
        s.view.deltaTime = 1.0f / 60.0f;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
        s.view.cut = false;
    }
    profiling::setGpuTimeline(false);
    profiling::removeReceiver(&sink);
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    size_t passes = 0, groups = 0, cascades = 0, ordered = 0, passGroups = 0;
    for (const GpuSink::Z& z : sink.zones) {
        CHECK(z.end >= z.start);  // (the first results may be the previous test's frames: they come two frames late)
        if (z.track != "GPU track") continue;
        // on the CPU's clock: the last seconds of the test (slow software rasterizers with validation
        // take a few seconds for these frames), never ahead of now
        if (!(z.end <= now + 5'000'000 && z.end > now - 10'000'000'000))
            std::printf("  zone %s (kind %d) ends %.3f s before now\n", z.name.c_str(), static_cast<int>(z.kind), static_cast<double>(now - z.end) / 1e9);
        CHECK(z.end <= now + 5'000'000 && z.end > now - 10'000'000'000);
        if (z.kind == profiling::GpuZoneKind::Pass) ++passes;
        else if (z.kind == profiling::GpuZoneKind::Label) ++groups;
        else ++passGroups;
        if (z.kind == profiling::GpuZoneKind::Label && z.name.rfind("Cascade", 0) == 0) ++cascades;
    }
    // a label group lies inside its pass
    for (size_t i = 0; i < sink.zones.size(); ++i) {
        const GpuSink::Z& g = sink.zones[i];
        if (g.kind != profiling::GpuZoneKind::Label) continue;
        for (const GpuSink::Z& p : sink.zones)
            if (p.kind == profiling::GpuZoneKind::Pass && p.start <= g.start + 1000 && p.end + 1000 >= g.end) {
                ++ordered;
                break;
            }
    }
    const char* clock = profiling::gpuClockNote();
    std::printf("GPU track: %zu pass zones, %zu label groups (%zu cascades), %zu groups of passes, clock: %s\n", passes, groups, cascades, passGroups,
                *clock ? clock : "?");
    CHECK(passes > 0);
    CHECK(passGroups > 0);  // the renderer's phases and effects as spans over their passes
    bool shadows = false;
    for (const GpuSink::Z& z : sink.zones) shadows |= z.kind == profiling::GpuZoneKind::Pass && z.name == "Shadows";
    CHECK(shadows);
    if (device.caps().backend == rhi::Backend::Vulkan) {
        CHECK(cascades > 0);         // the Shadows pass's cascades, timed on their own
        CHECK(ordered == groups);    // inside a pass
    }
    // the statistics' pass times are still there (label groups do not take their place)
    bool timedPass = false;
    for (const RGExecutionInfo& e : renderer.graph().lastFrame())
        for (const RGPassInfo& p : e.passes) timedPass |= p.name == "Shadows" && p.gpuMs >= 0;
    CHECK(timedPass);
}

// What every stage and effect takes (GpuCosts): the times add up to the whole frame's, nothing is counted twice, the parts of the
// shadow pass are apart, and a view that is not drawn any more costs nothing.
void testGpuCosts(AppWindow& app, SceneRenderer& renderer) {
    if (!app.device().caps().timestamps) {
        std::printf("GPU costs: no timestamps on this device (skipped)\n");
        return;
    }
    Scene s = simpleScene();
    everything(s);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    const auto draw = [&](const char* label, int frames) {
        renderer.setLabel(label);
        for (int f = 0; f < frames; ++f) {
            gpuCosts().want();
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
            perf::frame();
        }
    };
    draw("Costs", 16);
    // one pass after another: none begins before the ones before it are done
    for (const RGExecutionInfo& e : renderer.graph().lastFrame()) {
        uint64_t done = 0;
        float sum = 0;
        uint64_t first = UINT64_MAX;
        for (const RGPassInfo& p : e.passes) {
            if (p.gpuMs < 0) continue;
            CHECK(p.gpuBeginNs + 100 >= done && p.gpuEndNs >= p.gpuBeginNs);
            first = std::min(first, p.gpuBeginNs);
            done = p.gpuEndNs;
            sum += p.gpuMs;
        }
        CHECK(done > first && std::abs(sum - static_cast<float>(done - first) * 1e-6f) < 0.01f + sum * 1e-3f);
    }
    const GpuCostReport r = gpuCosts().report(1000.0);
    CHECK(r.frames > 0 && r.passes > 0 && !r.costs.empty());
    bool cascades = false, bloom = false;
    float sum = 0;
    for (const GpuCost& c : r.costs) {
        CHECK(c.view == "Costs" && !c.stage.empty() && !c.effect.empty());
        CHECK(c.average > 0 && c.longest >= c.average * 0.999f && c.stageLongest >= c.longest * 0.999f && c.viewLongest >= c.stageLongest * 0.999f);
        cascades |= c.stage == "Shadows" && c.effect == "Cascade";
        bloom |= c.stage == "Post-processing" && c.effect == "Bloom";
        sum += c.average;
    }
    CHECK(bloom && std::abs(sum - r.passes) < 0.01f + sum * 1e-3f);
    CHECK(cascades || app.device().caps().backend != rhi::Backend::Vulkan);
    if (app.device().caps().backend == rhi::Backend::Vulkan) {  // the whole frame is measured on its own
        double whole = 0;
        const uint64_t end = perf::gpuTimedFrames();
        for (uint64_t f = end - r.frames; f < end; ++f) whole += perf::valueAt(perf::Stat::GpuTotal, f);
        whole /= r.frames;
        std::printf("GPU costs: %zu parts, passes %.2f + others %.2f + UI %.2f of %.2f ms\n", r.costs.size(), r.passes, r.rest, r.ui, whole);
        CHECK(std::abs(r.whole() - whole) < whole * 0.01 + 0.05);
        CHECK(r.uiLongest >= r.ui * 0.999f && r.restLongest >= r.rest * 0.999f);
    }
    // another view instead: after its frames the first one is gone
    draw("Costs 2", 16);
    for (uint64_t f = perf::gpuTimedFrames() - 3; f < perf::gpuTimedFrames(); ++f)
        CHECK(perf::valueAt(perf::find("GPU: Costs / Post-processing / Bloom"), f) == 0.0f &&
              perf::valueAt(perf::find("GPU: Costs 2 / Post-processing / Bloom"), f) > 0.0f);
    renderer.setLabel("Scene view");
}

// A future renderer feature (stage 10): a package nobody told the debugger or the profiler about adds a
// compute-type pass and two raster passes with textures of its own. Without any change in them it is in
// the capture's tree with its commands, textures and snapshots, has a GPU time (statistics and the GPU
// track), replays, and moves with its injection point.
struct FutureFeature final : RendererFeature {
    void record(RenderContext& ctx) override {
        RenderGraph& graph = ctx.graph();
        RGTextureDesc d;
        d.width = std::max(ctx.width() / 2, 1u);
        d.height = std::max(ctx.height() / 2, 1u);
        d.format = rhi::Format::RGBA8Unorm;
        RGTexture mask = graph.createTexture("Future Mask", d);
        graph.addPass("Future Prepare", RGPassType::Compute, [mask](RGBuilder& b) {
            b.write(mask, RGUsage::TransferDst);
            return [mask](RGContext& c) {
                const float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
                c.cmd.clearColor(c.image(mask), rhi::Layout::TransferDst, color);
            };
        });
        ctx.blit("Future Blit", ctx.cameraColor(), mask);       // raster: the camera's colors into its own texture
        ctx.blit("Future Composite", mask, ctx.cameraColor());  // and back over the picture
    }
};

void testFutureFeature(AppWindow& app, SceneRenderer& renderer) {
    std::printf("future feature\n");
    RendererFeatureRegistry::instance().add({.id = "Tests.Future", .displayName = "Future", .defaultInjection = InjectionPoint::AfterOpaque,
                                             .create = [] { return std::make_unique<FutureFeature>(); }, .source = "tests"});
    Scene s = simpleScene();
    everything(s);
    s.quality.antiAliasing = AntiAliasing::None;
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("Scene view");
    auto passOrder = [&](const char* injection) -> std::vector<std::string> {
        renderer.setFeatures({RendererFeatureEntry{"Tests.Future", "Future", true, injection, nlohmann::json::object()}});
        for (int f = 0; f < 8; ++f) {
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
        }
        std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
        CHECK(capture != nullptr);
        std::vector<std::string> order;
        if (!capture || capture->graphs.empty()) return order;
        const CaptureGraph& g = capture->graphs[0];
        for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
            const CapturePass& p = g.passes[pi];
            order.push_back(p.name);
            if (p.name.rfind("Future", 0) != 0) continue;
            CHECK(!p.culled && !p.events.empty() && !p.after.empty());  // commands and snapshots after it
            if (capture->device().caps().frameCaptureReplay) {
                const CaptureReplay& r = capture->replay(0, pi, static_cast<uint32_t>(p.events.size() - 1));
                CHECK(r.valid());
            }
        }
        // its passes are in the group named after its entry (made by the renderer, nothing in the feature)
        for (const CapturePass& p : g.passes)
            if (p.name.rfind("Future", 0) == 0) CHECK(p.group < g.groups.size() && g.groups[p.group].name == "Future");
        bool maskSeen = false;
        for (const CaptureResource& r : g.resources) maskSeen |= r.name == "Future Mask" && !r.history.empty();
        CHECK(maskSeen);  // its own texture, with its contents after each step
        // GPU time in the statistics of the frames before (the GPU track gets the same passes)
        bool timed = false;
        for (const RGExecutionInfo& e : renderer.graph().lastFrame())
            for (const RGPassInfo& pass : e.passes) timed |= pass.name == "Future Blit" && pass.gpuMs >= 0;
        CHECK(timed || !app.device().caps().timestamps);
        return order;
    };
    auto indexOf = [](const std::vector<std::string>& v, const char* name) {
        return static_cast<int>(std::find(v.begin(), v.end(), name) - v.begin());
    };
    const auto afterOpaque = passOrder("afterOpaque");
    const auto afterPost = passOrder("afterPostProcessing");
    const int a = indexOf(afterOpaque, "Future Blit"), b = indexOf(afterPost, "Future Blit");
    const int opaqueA = indexOf(afterOpaque, "Opaque"), postA = indexOf(afterOpaque, "Uber Post"), postB = indexOf(afterPost, "Uber Post");
    std::printf("  Future Blit: pass %d of %zu after Opaque, pass %d of %zu after post-processing\n", a, afterOpaque.size(), b, afterPost.size());
    CHECK(a < static_cast<int>(afterOpaque.size()) && b < static_cast<int>(afterPost.size()));
    CHECK(a > opaqueA && (postA >= static_cast<int>(afterOpaque.size()) || a < postA));  // where it was put
    CHECK(postB >= static_cast<int>(afterPost.size()) || b > postB);                      // moved: after post-processing
    renderer.setFeatures({});
    RendererFeatureRegistry::instance().remove("Tests.Future");
}

// What a capture costs at 1920x1080 with every effect (docs/design/profiler-benchmark.md): the time from the
// request to the complete capture (the captured frame and its copies) and the snapshots' GPU memory.
void testCaptureCost(AppWindow& app, SceneRenderer& renderer) {
    for (const bool msaa : {false, true}) {
        Scene s = simpleScene();
        everything(s);
        s.quality.antiAliasing = msaa ? AntiAliasing::MSAA4 : AntiAliasing::TAA;
        renderer.setQuality(s.quality);
        renderer.setShadowSettings(s.shadows);
        renderer.setLabel("Scene view");
        renderer.ensureTarget(1920, 1080);
        for (int f = 0; f < 20; ++f) {
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
        }
        app.device().waitIdle();
        const auto t0 = std::chrono::steady_clock::now();
        std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(capture != nullptr);
        if (!capture) continue;
        uint64_t bytes = 0;
        size_t skipped = 0;
        std::set<std::string> reasons;
        for (const CaptureSnapshot& sn : capture->snapshots) {
            bytes += sn.bytes;
            skipped += sn.skipped.empty() ? 0 : 1;
            if (!sn.skipped.empty()) reasons.insert(sn.skipped);
        }
        std::string why;
        for (const std::string& r : reasons) why += (why.empty() ? "" : "; ") + r;
        std::printf("capture cost, 1920x1080, %s: %.2f s, %zu snapshots, %.0f MB, %zu not copied (%s)\n", msaa ? "MSAA 4x" : "TAA", seconds,
                    capture->snapshots.size(), static_cast<double>(bytes) / (1024.0 * 1024.0), skipped, why.c_str());
        capture.reset();
        app.device().waitIdle();
        app.device().flushDeferred();
    }
    renderer.ensureTarget(W, H);
}

int main(int argc, char** argv) {
    std::string vfxDir;
    ContextSettings graphics;
    bool validation = false, costs = false, stress = false, stressFull = false, stressOnly = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::strcmp(argv[i], "--costs") == 0) costs = true;  // the capture's time and memory at 1080p
        else if (std::strcmp(argv[i], "--stress") == 0) stress = true;  // the Frame Debugger's stress test (sampled commands)
        else if (std::strcmp(argv[i], "--stress-full") == 0) stress = stressFull = true;  // every command, 100 captures
        else if (std::strcmp(argv[i], "--stress-only") == 0) stress = stressOnly = true;
        else if (std::string flagError; parseGraphicsFlag(argv[i], graphics, &flagError)) {
            if (!flagError.empty()) std::printf("%s\n", flagError.c_str());
        }
    }
    setLogSink(sink);
    registerTerrainRendering();
    registerWaterRendering();
    registerVfxRendering();
    deferred::registerDeferredLighting();
#ifdef ME_WEBGPU_BACKEND
    registerWebGpuBackend();
#endif
    AppWindowSettings ws;
    ws.title = "frame_capture_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context = graphics;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.context.debugMarkers = true;  // the editor's device
    ws.context.frameCapture = true;
    ws.shaderDirectory = ME_SHADER_DIR;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("no GPU: %s (skipped)\n", error.c_str());
        return 0;
    }
    g_webgpu = app.device().caps().backend == rhi::Backend::WebGPU;
    std::printf("%s %s, tier %s\n", rhi::backendName(app.device().caps().backend), app.device().caps().adapterName.c_str(),
                rhi::tierName(app.device().caps().tier));
    SceneRenderer renderer;
    if (!renderer.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return 1;
    }
    std::vector<fs::path> effects;
    std::error_code ec;
    if (!vfxDir.empty())
        for (const auto& e : fs::directory_iterator(vfxDir, ec))
            if (e.path().extension() == ".vfxc") effects.push_back(e.path());
    std::sort(effects.begin(), effects.end());
    AssetLoader loader;
    loader.effect = [&effects](uint64_t id, vfx::CompiledEffect& out) {
        return id >= 1 && id <= effects.size() && vfx::readCompiledEffect(effects[static_cast<size_t>(id - 1)], out);
    };
    renderer.setAssetLoader(loader);
    renderer.ensureTarget(W, H);

    std::vector<Scene> scenes;
    scenes.push_back(simpleScene());
    scenes.push_back(manyScene(renderer));
    scenes.push_back(outdoorScene());
    scenes.push_back(interiorScene());
    scenes.push_back(crowdScene(renderer));
    if (!effects.empty()) scenes.push_back(vfxScene(effects.size()));
    if (!stressOnly) {
        for (Scene& s : scenes) {
            everything(s);
            runScene(app, renderer, s, "");
        }
        // the deferred lighting path (package me.render.deferred): the G-buffer and its lighting pass
        renderer.setRenderPath(RenderPath::Deferred);
        for (const Scene& s : scenes) {
            runScene(app, renderer, s, " (deferred)");
            CHECK(renderer.lightingPathItems() > 0);
        }
        renderer.setRenderPath(RenderPath::ClusteredForward);
        // MSAA instead of TAA (its own resolve passes)
        Scene msaa = simpleScene();
        everything(msaa);
        msaa.quality.antiAliasing = AntiAliasing::MSAA4;
        runScene(app, renderer, msaa, " (MSAA 4x)");
        renderer.setRenderPath(RenderPath::Deferred);
        runScene(app, renderer, msaa, " (deferred, MSAA 4x)");
        renderer.setRenderPath(RenderPath::ClusteredForward);
        testCapture(app, renderer);
        testCaptureTree(app);
        testCaptureGroups(app, renderer);
        testGpuTimeline(app, renderer);
        testGpuCosts(app, renderer);
        testFutureFeature(app, renderer);
        if (costs) {
            testCaptureCost(app, renderer);
            testTreeCost(app, renderer);
        }
    }
    if (stress) testStress(app, renderer, stressFull);

    app.device().waitIdle();
    renderer.shutdown();
    app.shutdown();
    std::printf("API errors: %d%s\n", g_apiErrors, validation ? "" : " (validation off)");
    CHECK(g_apiErrors == 0);
    std::printf(g_failures ? "%d check(s) FAILED\n" : "all checks passed\n", g_failures);
    return g_failures;
}
