// The web probe of the renderer (docs/design/rhi.md, "Platformy"): the scenes "simple" and "many" of
// render_bench drawn by the C++ renderer at the Compat tier through the browser's WebGPU. No C#, no
// networking, no package system: what is checked is whether the RHI, the render graph, the renderer
// and the WebGPU backend make assumptions a browser does not allow (threads, waiting for the GPU,
// mapping buffers, loading files, size). Build: web/CMakeLists.txt.
//
// The scene image is shown with Dear ImGui (ImGui::Image), as the game client does, with an overlay:
// the adapter, the frame time, the CPU time of recording (SceneRenderer::render) and of translating
// the list into WebGPU, and the GPU passes when the browser has timestamp queries.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <SDL3/SDL.h>
#include <emscripten/emscripten.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_wgpu.h>

#include "WebGpuDevice.h"
#include "me/render/WebGpuBackend.h"
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/render/SceneRenderer.h"

using namespace me;
using namespace me::render;

namespace {

EM_JS(int, urlFlag, (const char* name), { return new URLSearchParams(location.search).has(UTF8ToString(name)) ? 1 : 0; });
EM_JS(int, urlScene, (), { return new URLSearchParams(location.search).get("scene") === "many" ? 1 : 0; });
// For tests and measurements from the page: window.meProbe.
EM_JS(void, publishStats, (int frames, double frameMs, double renderMs, double translateMs, double gpuMs, int errors, int scene, int drawCalls), {
    window.meProbe = {frames, frameMs, renderMs, translateMs, gpuMs, errors, scene, drawCalls};
});

DrawItem box(Vec3 position, Vec3 scale, float r, float g, float b, MeshHandle mesh = 0) {
    DrawItem item;
    item.mesh = mesh;
    SceneInstance& in = item.instance;
    in.position[0] = position.x;
    in.position[1] = position.y;
    in.position[2] = position.z;
    in.scale[0] = scale.x;
    in.scale[1] = scale.y;
    in.scale[2] = scale.z;
    in.color[0] = r;
    in.color[1] = g;
    in.color[2] = b;
    in.color[3] = 1.0f;
    return item;
}

struct Rng {  // the same numbers as render_bench
    uint32_t s = 12345;
    float next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return static_cast<float>(s & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    }
    float range(float a, float b) { return a + (b - a) * next(); }
};

struct Scene {
    const char* name = "";
    SceneView view;
    std::vector<DrawItem> items;
    Vec3 eye, target;
};

void gameLook(EnvironmentSettings& e) {
    e.exposure.mode = static_cast<int32_t>(ExposureMode::Automatic);
    e.tonemapping.mode = static_cast<int32_t>(TonemapMode::ACES);
    e.bloom.intensity = 0.3f;
    e.sky.type = static_cast<int32_t>(SkyType::Physical);
}

Scene simpleScene() {
    Scene s;
    s.name = "simple";
    s.eye = {0, 14, 16};
    s.target = {0, 0, 1};
    gameLook(s.view.environment);
    s.items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f), box({0, 0, 0}, {1, 2, 1}, 0.9f, 0.5f, 0.3f),
               box({3, 0, -3}, {1.5f, 1, 1.5f}, 0.4f, 0.6f, 0.9f), box({-6, 0, 0}, {1, 1.5f, 1}, 0.5f, 0.9f, 0.4f),
               box({6, 0, 4.5f}, {1, 2, 1}, 0.9f, 0.9f, 0.4f)};
    return s;
}

Scene manyScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "many";
    s.eye = {0, 25, 70};
    s.target = {0, 0, 0};
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 48; ++i) meshes.push_back(renderer.addMesh(makeSphereMesh(0.5f, 12 + i, 6 + i / 2)));
    meshes.push_back(0);
    Rng rng;
    s.items.push_back(box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.7f, 0.7f, 0.7f));
    for (int i = 0; i < 6000; ++i) {
        const float x = rng.range(-90, 90), z = rng.range(-90, 90), size = rng.range(0.4f, 2.5f);
        DrawItem it = box({x, 0, z}, {size, size * rng.range(0.5f, 3.0f), size}, rng.next(), rng.next(), rng.next(),
                          meshes[static_cast<size_t>(rng.next() * static_cast<float>(meshes.size() - 1) + 0.5f)]);
        it.entity = static_cast<uint32_t>(i + 1);
        s.items.push_back(it);
    }
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 400; ++i) {
        SceneLight l;
        l.id = static_cast<uint64_t>(i + 1);
        l.type = i % 4 == 0 ? LightType::Spot : LightType::Point;
        l.position = {rng.range(-90, 90), rng.range(1, 6), rng.range(-90, 90)};
        l.direction = normalize(Vec3{rng.range(-1, 1), -2, rng.range(-1, 1)});
        l.color[0] = rng.range(0.3f, 1);
        l.color[1] = rng.range(0.3f, 1);
        l.color[2] = rng.range(0.3f, 1);
        l.intensity = rng.range(2, 10) * kLumens;
        l.range = rng.range(5, 15);
        l.castShadows = i < 24;
        s.view.lighting.lights.push_back(l);
    }
    s.view.lighting.sunIntensity = 20000.0f;
    return s;
}

// Mean over the last frames (the overlay would flicker otherwise).
struct Average {
    double sum = 0;
    int count = 0;
    double value = 0;
    void add(double v) {
        sum += v;
        if (++count == 30) {
            value = sum / count;
            sum = 0;
            count = 0;
        }
    }
};

// Everything the frames use. Frames are callbacks of the browser (emscripten_set_main_loop): nothing in the
// probe waits, the browser's answers (the device, readbacks) arrive between frames.
struct Probe {
    SDL_Window* window = nullptr;
    webgpu::WebGpuDevice device;
    SceneRenderer renderer;
    std::vector<Scene> scenes;
    int current = 0;
    int frames = 0;
    bool started = false;
    Average frameMs, renderMs, translateMs, gpuMs;
    uint64_t sceneTexture = 0;
    rhi::TextureView shownView;
    std::chrono::steady_clock::time_point last;
    float time = 0;
    bool cut = true;
};

// The device has come: the renderer, the UI and the scenes.
bool start(Probe& p) {
    ContextSettings context;
    std::string error;
    if (!p.device.init(p.window, context, &error)) {
        std::printf("WebGPU: %s\n", error.c_str());
        return false;
    }
    if (!p.renderer.init(p.device, "/shaders", &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return false;
    }
    ShadowSettings shadows;
    p.renderer.setShadowSettings(shadows);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui_ImplSDL3_InitForOther(p.window);
    ImGui_ImplWGPU_InitInfo ui;
    ui.Device = p.device.device();
    ui.NumFramesInFlight = static_cast<int>(rhi::Device::kFramesInFlight);
    ui.RenderTargetFormat = p.device.surfaceFormat();
    ImGui_ImplWGPU_Init(&ui);

    p.scenes.push_back(simpleScene());
    p.scenes.push_back(manyScene(p.renderer));
    p.current = urlScene();
    const rhi::Caps& caps = p.device.caps();
    std::printf("me_web_probe: %s on %s, tier %s\n", caps.apiVersion.c_str(), caps.adapterName.c_str(), rhi::tierName(caps.tier));
    p.last = std::chrono::steady_clock::now();
    return true;
}

void frame(void* user) {
    Probe& p = *static_cast<Probe*>(user);
    if (!p.started) {
        // ?cpu: accept a software adapter (SwiftShader in a headless browser: tests without a graphics card)
        std::string error;
        const BrowserDeviceState state = prepareBrowserDevice(urlFlag("cpu") != 0, &error);
        if (state == BrowserDeviceState::Pending) return;  // the browser answers between frames
        if (state == BrowserDeviceState::Failed || !start(p)) {
            if (!error.empty()) std::printf("WebGPU: %s\n", error.c_str());
            emscripten_cancel_main_loop();
            return;
        }
        // ?cpuculling, ?gpuculling: to compare them (else as the size of the scene decides)
        if (urlFlag("cpuculling")) p.renderer.setGpuCulling(GpuWork::Off);
        if (urlFlag("gpuculling")) p.renderer.setGpuCulling(GpuWork::On);
        p.started = true;
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        ImGui_ImplSDL3_ProcessEvent(&e);
        if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) p.device.resized();
    }
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double, std::milli>(now - p.last).count();
    p.last = now;
    p.frameMs.add(dt);
    p.time += static_cast<float>(std::min(dt, 100.0) / 1000.0);

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(p.window, &w, &h);
    Scene& s = p.scenes[static_cast<size_t>(p.current)];
    s.view.cameraPosition = s.eye;
    s.view.view = lookAt(s.eye, s.target, {0, 1, 0});
    s.view.fovY = 1.0472f;
    s.view.nearPlane = 0.1f;
    s.view.farPlane = 2000.0f;
    s.view.projection = perspective(s.view.fovY, static_cast<float>(std::max(w, 1)) / static_cast<float>(std::max(h, 1)), 0.1f, 2000.0f);
    s.view.drawGrid = false;
    s.view.time = p.time;
    s.view.deltaTime = static_cast<float>(dt / 1000.0);
    s.view.cut = p.cut;
    p.cut = false;

    ImGui_ImplWGPU_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    rhi::CommandList* cmd = nullptr;
    uint32_t frameIndex = 0;
    const rhi::Caps& caps = p.device.caps();
    if (p.device.beginFrame(cmd, frameIndex)) {
        p.renderer.ensureTarget(static_cast<uint32_t>(std::max(w, 1)), static_cast<uint32_t>(std::max(h, 1)));
        const auto t0 = std::chrono::steady_clock::now();
        p.renderer.render(*cmd, frameIndex, s.view, s.items);
        p.renderMs.add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        double gpu = 0;
        bool measured = false;
        for (const RGPassInfo& pass : p.renderer.graph().passInfo())
            if (!pass.culled && pass.gpuMs >= 0) {
                gpu += pass.gpuMs;
                measured = true;
            }
        if (measured) p.gpuMs.add(gpu);

        // the scene, full window, as the game client shows it
        const rhi::TextureView view = p.renderer.colorView();
        if (view != p.shownView) {
            p.sceneTexture = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p.device.nativeView(view)));
            p.shownView = view;
        }
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##scene", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                             ImGuiWindowFlags_NoSavedSettings);
        ImGui::Image(static_cast<ImTextureID>(p.sceneTexture), ImGui::GetIO().DisplaySize);
        ImGui::End();
        ImGui::PopStyleVar();

        ImGui::SetNextWindowPos(ImVec2(10, 10));
        ImGui::SetNextWindowBgAlpha(0.6f);
        ImGui::Begin("Multi Engine - web probe", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
        ImGui::Text("%s, tier %s", caps.apiVersion.c_str(), rhi::tierName(caps.tier));
        ImGui::Text("%s", caps.adapterName.c_str());
        ImGui::Text("%d x %d, frame %.2f ms (%.0f FPS)", w, h, p.frameMs.value, p.frameMs.value > 0 ? 1000.0 / p.frameMs.value : 0.0);
        ImGui::Text("CPU: render %.2f ms, translate %.2f ms", p.renderMs.value, p.translateMs.value);
        if (p.gpuMs.value > 0) ImGui::Text("GPU: %.2f ms (timestamp queries)", p.gpuMs.value);
        else ImGui::TextDisabled("GPU: no timestamp queries in this browser");
        ImGui::Text("%u draw calls, %llu triangles", p.renderer.stats().drawCalls, static_cast<unsigned long long>(p.renderer.stats().triangles));
        ImGui::Text("WebGPU errors: %u", p.device.errorCount());
        for (int i = 0; i < static_cast<int>(p.scenes.size()); ++i) {
            if (i) ImGui::SameLine();
            if (ImGui::RadioButton(p.scenes[static_cast<size_t>(i)].name, p.current == i)) {
                p.current = i;
                p.cut = true;
            }
        }
        ImGui::End();
        ImGui::Render();
        p.device.endFrame([](WGPURenderPassEncoder pass) { ImGui_ImplWGPU_RenderDrawData(ImGui::GetDrawData(), pass); });
        p.translateMs.add(p.device.lastTranslateMs());
    } else {
        ImGui::Render();
    }
    if (++p.frames < 10 || p.frames % 10 == 0)
        publishStats(p.frames, p.frameMs.value, p.renderMs.value, p.translateMs.value, p.gpuMs.value, static_cast<int>(p.device.errorCount()), p.current,
                     static_cast<int>(p.renderer.stats().drawCalls));
}

}  // namespace

int main() {
    std::printf("me_web_probe: starting\n");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    auto* probe = new Probe();  // lives as long as the page
    probe->window = SDL_CreateWindow("Multi Engine - web probe", 1280, 720, SDL_WINDOW_RESIZABLE);
    if (!probe->window) {
        std::printf("SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    // frames: the browser's animation frames (the canvas is shown when a frame's task ends), or with ?bench in
    // the address as fast as the CPU and GPU go (also when the page is not shown, where animation frames stop)
    emscripten_set_main_loop_arg(frame, probe, 0, false);
    if (urlFlag("bench")) emscripten_set_main_loop_timing(EM_TIMING_SETTIMEOUT, 0);
    return 0;
}
