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
#include "TerrainRendering.h"
#include "VfxRendering.h"
#include "WaterRenderer.h"
#include "WaterRendering.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#include "me/render/FrameCapture.h"
#include "me/render/SceneRenderer.h"
#include "me/rhi/Debug.h"
#include "me/terrain/TerrainStore.h"
#include "me/vfx/VfxEffect.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t W = 640, H = 360;
int g_failures = 0;
int g_apiErrors = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            ++g_failures;                                                           \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                           \
    } while (0)

void sink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && (message.find("[vulkan]") != std::string_view::npos || message.find("[webgpu]") != std::string_view::npos))
        ++g_apiErrors;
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
    s.shadows.contact.enabled = true;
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
            case Op::DrawIndexedIndirect: ++out.draws; break;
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
    std::printf("  %u commands, %u labels, %u render passes, %u draws, %u dispatches\n", check.commands, check.labels, check.renderPasses,
                check.draws, check.dispatches);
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

}  // namespace

int main(int argc, char** argv) {
    std::string vfxDir;
    ContextSettings graphics;
    bool validation = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::string flagError; parseGraphicsFlag(argv[i], graphics, &flagError)) {
            if (!flagError.empty()) std::printf("%s\n", flagError.c_str());
        }
    }
    setLogSink(sink);
    registerTerrainRendering();
    registerWaterRendering();
    registerVfxRendering();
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
    for (Scene& s : scenes) {
        everything(s);
        runScene(app, renderer, s, "");
    }
    // MSAA instead of TAA (its own resolve passes)
    Scene msaa = simpleScene();
    everything(msaa);
    msaa.quality.antiAliasing = AntiAliasing::MSAA4;
    runScene(app, renderer, msaa, " (MSAA 4x)");
    testCapture(app, renderer);

    app.device().waitIdle();
    renderer.shutdown();
    app.shutdown();
    std::printf("API errors: %d%s\n", g_apiErrors, validation ? "" : " (validation off)");
    CHECK(g_apiErrors == 0);
    std::printf(g_failures ? "%d check(s) FAILED\n" : "all checks passed\n", g_failures);
    return g_failures;
}
