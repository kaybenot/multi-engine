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
#include "me/assets/Mesh.h"
#include "me/core/Log.h"
#include "me/render/SceneRenderer.h"

using namespace me;
using namespace me::render;

namespace {

// The next frame: the browser's next animation frame (the canvas is shown when the frame's task ends), or
// with ?bench in the address at once (setTimeout 0: frames as fast as the CPU and GPU go, also when the page
// is not shown, where animation frames stop).
EM_ASYNC_JS(void, waitNextFrame, (int bench), {
    await new Promise((resolve) => bench ? setTimeout(resolve, 0) : requestAnimationFrame(resolve));
});
EM_JS(int, urlFlag, (const char* name), { return new URLSearchParams(location.search).has(UTF8ToString(name)) ? 1 : 0; });
EM_JS(int, urlScene, (), { return new URLSearchParams(location.search).get("scene") === "many" ? 1 : 0; });
// For tests and measurements from the page: window.meProbe.
EM_JS(void, publishStats, (int frames, double frameMs, double renderMs, double translateMs, double gpuMs, int errors, int scene), {
    window.meProbe = {frames, frameMs, renderMs, translateMs, gpuMs, errors, scene};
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

}  // namespace

int main() {
    std::printf("me_web_probe: starting\n");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window* window = SDL_CreateWindow("Multi Engine - web probe", 1280, 720, SDL_WINDOW_RESIZABLE);
    if (!window) {
        std::printf("SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    webgpu::WebGpuDevice device;
    ContextSettings context;
    // ?cpu: accept a software adapter (SwiftShader in a headless browser: tests without a graphics card)
    if (urlFlag("cpu")) context.webgpuAdapter = "cpu";
    std::string error;
    if (!device.init(window, context, &error)) {
        std::printf("WebGPU: %s\n", error.c_str());
        return 1;
    }
    SceneRenderer renderer;
    if (!renderer.init(device, "/shaders", &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return 1;
    }
    ShadowSettings shadows;
    renderer.setShadowSettings(shadows);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui_ImplSDL3_InitForOther(window);
    ImGui_ImplWGPU_InitInfo ui;
    ui.Device = device.device();
    ui.NumFramesInFlight = static_cast<int>(rhi::Device::kFramesInFlight);
    ui.RenderTargetFormat = device.surfaceFormat();
    ImGui_ImplWGPU_Init(&ui);

    std::vector<Scene> scenes;
    scenes.push_back(simpleScene());
    scenes.push_back(manyScene(renderer));
    int current = urlScene();
    const int bench = urlFlag("bench");
    int frames = 0;
    const rhi::Caps& caps = device.caps();
    std::printf("me_web_probe: %s on %s, tier %s\n", caps.apiVersion.c_str(), caps.adapterName.c_str(), rhi::tierName(caps.tier));

    Average frameMs, renderMs, translateMs, gpuMs;
    uint64_t sceneTexture = 0;
    rhi::TextureView shownView;
    auto last = std::chrono::steady_clock::now();
    float time = 0;
    bool cut = true;
    for (;;) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) device.resized();
        }
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        frameMs.add(dt);
        time += static_cast<float>(std::min(dt, 100.0) / 1000.0);

        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        Scene& s = scenes[static_cast<size_t>(current)];
        s.view.cameraPosition = s.eye;
        s.view.view = lookAt(s.eye, s.target, {0, 1, 0});
        s.view.fovY = 1.0472f;
        s.view.nearPlane = 0.1f;
        s.view.farPlane = 2000.0f;
        s.view.projection = perspective(s.view.fovY, static_cast<float>(std::max(w, 1)) / static_cast<float>(std::max(h, 1)), 0.1f, 2000.0f);
        s.view.drawGrid = false;
        s.view.time = time;
        s.view.deltaTime = static_cast<float>(dt / 1000.0);
        s.view.cut = cut;
        cut = false;

        ImGui_ImplWGPU_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        rhi::CommandList* cmd = nullptr;
        uint32_t frameIndex = 0;
        if (device.beginFrame(cmd, frameIndex)) {
            renderer.ensureTarget(static_cast<uint32_t>(std::max(w, 1)), static_cast<uint32_t>(std::max(h, 1)));
            const auto t0 = std::chrono::steady_clock::now();
            renderer.render(*cmd, frameIndex, s.view, s.items);
            renderMs.add(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            double gpu = 0;
            bool measured = false;
            for (const RGPassInfo& p : renderer.graph().passInfo())
                if (!p.culled && p.gpuMs >= 0) {
                    gpu += p.gpuMs;
                    measured = true;
                }
            if (measured) gpuMs.add(gpu);

            // the scene, full window, as the game client shows it
            const rhi::TextureView view = renderer.colorView();
            if (view != shownView) {
                sceneTexture = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device.nativeView(view)));
                shownView = view;
            }
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##scene", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                                 ImGuiWindowFlags_NoSavedSettings);
            ImGui::Image(static_cast<ImTextureID>(sceneTexture), ImGui::GetIO().DisplaySize);
            ImGui::End();
            ImGui::PopStyleVar();

            ImGui::SetNextWindowPos(ImVec2(10, 10));
            ImGui::SetNextWindowBgAlpha(0.6f);
            ImGui::Begin("Multi Engine - web probe", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
            ImGui::Text("%s, tier %s", caps.apiVersion.c_str(), rhi::tierName(caps.tier));
            ImGui::Text("%s", caps.adapterName.c_str());
            ImGui::Text("%d x %d, frame %.2f ms (%.0f FPS)", w, h, frameMs.value, frameMs.value > 0 ? 1000.0 / frameMs.value : 0.0);
            ImGui::Text("CPU: render %.2f ms, translate %.2f ms", renderMs.value, translateMs.value);
            if (gpuMs.value > 0) ImGui::Text("GPU: %.2f ms (timestamp queries)", gpuMs.value);
            else ImGui::TextDisabled("GPU: no timestamp queries in this browser");
            ImGui::Text("%u draw calls, %llu triangles", renderer.stats().drawCalls, static_cast<unsigned long long>(renderer.stats().triangles));
            ImGui::Text("WebGPU errors: %u", device.errorCount());
            for (int i = 0; i < static_cast<int>(scenes.size()); ++i) {
                if (i) ImGui::SameLine();
                if (ImGui::RadioButton(scenes[static_cast<size_t>(i)].name, current == i)) {
                    current = i;
                    cut = true;
                }
            }
            ImGui::End();
            ImGui::Render();
            device.endFrame([](WGPURenderPassEncoder pass) { ImGui_ImplWGPU_RenderDrawData(ImGui::GetDrawData(), pass); });
            translateMs.add(device.lastTranslateMs());
        } else {
            ImGui::Render();
        }
        if (++frames % 30 == 0)
            publishStats(frames, frameMs.value, renderMs.value, translateMs.value, gpuMs.value, static_cast<int>(device.errorCount()), current);
        waitNextFrame(bench);
    }
}
