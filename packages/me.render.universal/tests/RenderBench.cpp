// Renderer benchmark: fixed scenes and a fixed camera at 1920x1080, measured over many frames.
//
//   render_bench [--scene simple|many|outdoor|vfx|all] [--frames N] [--warmup N] [--vfx <dir of .vfxc>]
//                [--out <folder>] [--validation] [--runs N] [--shaders <dir>] [--compare <folder>]
//
// --compare: after measuring, compares each scene's last frame with <folder>/<scene>.ppm (reference
// images of an earlier build, backend or tier) with a tolerance; exit code 1 when one differs.
//
// --shaders: compiled shaders of another build (an A/B comparison with a kept copy of an older
// build: copy bin\ and shaders\ of it, run both alternately in one session).
//
// For every scene it prints (and appends to <out>/bench.md) the CPU time of recording a frame
// (SceneRenderer::render: building the render graph + recording every pass, median and mean over the
// measured frames) and the GPU time of each render graph pass (timestamps, mean), with the GPU and
// driver. The last frame of every scene is written to <out>/<scene>.ppm: the reference images of the
// image comparison tests (--compare).
//
// Frames are real frames (frames in flight, vsync off), so the CPU time is what a game pays per
// frame; nothing waits for the GPU between frames except the frame ring itself.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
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
#include "me/render/SceneRenderer.h"
#include "me/terrain/TerrainStore.h"
#include "me/vfx/VfxEffect.h"

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t W = 1920, H = 1080;
int g_vulkanErrors = 0;

void sink(LogLevel level, std::string_view message) {
    if (level == LogLevel::Error && message.find("[vulkan]") != std::string_view::npos) ++g_vulkanErrors;
    if (level >= LogLevel::Warn) std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
}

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

// Deterministic pseudo random numbers (the same scene on every run and machine).
struct Rng {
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
    std::string name;
    SceneView view;
    std::vector<DrawItem> items;
    QualityLevel quality;
    ShadowSettings shadows;
};

void camera(SceneView& v, Vec3 eye, Vec3 target, float farPlane = 2000.0f) {
    v.cameraPosition = eye;
    v.view = lookAt(eye, target, {0, 1, 0});
    v.fovY = 1.0472f;
    v.nearPlane = 0.1f;
    v.farPlane = farPlane;
    v.projection = perspective(v.fovY, static_cast<float>(W) / static_cast<float>(H), v.nearPlane, v.farPlane);
    v.drawGrid = false;
}

// What a game's volume usually turns on: automatic exposure, ACES, bloom, physical sky.
void gameLook(EnvironmentSettings& e) {
    e.exposure.mode = static_cast<int32_t>(ExposureMode::Automatic);
    e.tonemapping.mode = static_cast<int32_t>(TonemapMode::ACES);
    e.bloom.intensity = 0.3f;
    e.sky.type = static_cast<int32_t>(SkyType::Physical);
}

Scene simpleScene() {
    Scene s;
    s.name = "simple";
    camera(s.view, {0, 14, 16}, {0, 0, 1});
    gameLook(s.view.environment);
    s.items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f), box({0, 0, 0}, {1, 2, 1}, 0.9f, 0.5f, 0.3f),
               box({3, 0, -3}, {1.5f, 1, 1.5f}, 0.4f, 0.6f, 0.9f), box({-6, 0, 0}, {1, 1.5f, 1}, 0.5f, 0.9f, 0.4f),
               box({6, 0, 4.5f}, {1, 2, 1}, 0.9f, 0.9f, 0.4f)};
    return s;
}

// Many objects of many meshes (draw calls, instancing, culling, shadows) and many lights.
Scene manyScene(SceneRenderer& renderer) {
    Scene s;
    s.name = "many";
    camera(s.view, {0, 25, 70}, {0, 0, 0});
    gameLook(s.view.environment);
    s.view.environment.ambientOcclusion.intensity = 1.0f;
    std::vector<MeshHandle> meshes;
    for (int i = 0; i < 48; ++i) meshes.push_back(renderer.addMesh(makeSphereMesh(0.5f, 12 + i, 6 + i / 2)));
    meshes.push_back(0);  // the cube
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
        l.castShadows = i < 24;  // a few shadowed local lights (point: 6 tiles each)
        s.view.lighting.lights.push_back(l);
    }
    s.view.lighting.sunIntensity = 20000.0f;  // late afternoon: the local lights show
    return s;
}

// Terrain + ocean + volumetric clouds + volumetric fog + screen-space effects.
Scene outdoorScene() {
    Scene s;
    s.name = "outdoor";
    camera(s.view, {0, 40, 0}, {300, 10, 300}, 5000.0f);
    EnvironmentSettings& e = s.view.environment;
    gameLook(e);
    e.clouds.enabled = 1;
    e.fog.enabled = 1;
    e.fog.volumetric = 1;
    e.fog.meanFreePath = 600.0f;
    e.fog.maxHeight = 80.0f;
    e.ambientOcclusion.intensity = 1.0f;
    e.ssr.enabled = 1;
    s.quality.cloudsQuality = 2;

    auto data = std::make_shared<TerrainData>();
    data->create(1025, 1024.0f, 0.0f);
    std::vector<float>& h = data->finalHeights();
    const uint32_t n = data->resolution();
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(n), fz = static_cast<float>(z) / static_cast<float>(n);
            float v = 0, amp = 30, freq = 3;
            for (int o = 0; o < 5; ++o, amp *= 0.45f, freq *= 2.1f)
                v += amp * std::sin(fx * freq * 6.28318f + static_cast<float>(o)) * std::cos(fz * freq * 5.1f + static_cast<float>(o) * 1.7f);
            h[size_t{z} * n + x] = v + 10.0f;
        }
    data->baseHeights() = h;
    data->finalChangedAll();
    TerrainStore::instance().put(0xBE7C4001, data);
    auto terrains = std::make_shared<std::vector<SceneTerrain>>();
    SceneTerrain t;
    t.terrain.data = 0xBE7C4001;
    t.position = {-200, -15, -200};
    t.entity = 1;
    terrains->push_back(t);
    s.view.lighting.extensions["me.terrain"] = terrains;

    auto waters = std::make_shared<SceneWaters>();
    SceneWater ocean;
    ocean.surface.type = static_cast<uint32_t>(WaterType::Ocean);
    ocean.position = {0, 0, 0};
    ocean.entity = 2;
    waters->waters = {ocean};
    waters->time = 12.5;
    s.view.lighting.extensions["me.water"] = waters;

    Rng rng;
    for (int i = 0; i < 300; ++i) {
        const float x = rng.range(50, 500), z = rng.range(50, 500);
        s.items.push_back(box({x, rng.range(0, 30), z}, {2, rng.range(3, 12), 2}, 0.5f, 0.4f, 0.3f));
    }
    return s;
}

Scene vfxScene(size_t effects) {
    Scene s;
    s.name = "vfx";
    camera(s.view, {0, 6, 22}, {0, 1.5f, 0}, 300.0f);
    gameLook(s.view.environment);
    s.view.lighting.sunIntensity = 2000.0f;  // dusk: emission and particle lights show
    s.view.lighting.ambientIntensity = 1500.0f;
    s.items = {box({0, -0.1f, 0}, {60, 0.1f, 60}, 0.6f, 0.6f, 0.6f)};
    const int perRow = 4;
    for (size_t i = 0; i < effects; ++i) {
        SceneEffect fx;
        fx.id = 1000 + i;
        fx.asset = i + 1;
        fx.seed = 7;
        fx.entity = static_cast<uint32_t>(100 + i);
        fx.position = {(static_cast<float>(i % perRow) - 1.5f) * 6.0f, 0, -static_cast<float>(i / perRow) * 6.0f};
        DrawItem pillar = box(fx.position, {0.5f, 1.0f, 0.5f}, 0.3f, 0.3f, 0.35f);
        pillar.entity = fx.entity;  // Position: Mesh samples this model
        s.items.push_back(pillar);
        s.view.lighting.effects.push_back(fx);
    }
    return s;
}

struct Result {
    std::string scene;
    std::vector<double> cpuMs;
    std::map<std::string, std::vector<float>> gpu;  // pass -> per measured frame
    std::vector<double> gpuFrame;                   // all passes of a frame
    std::vector<std::string> order;
    uint32_t drawCalls = 0, instances = 0, passes = 0;
    uint64_t triangles = 0;
};

// The 10th percentile: what a frame costs when nothing else (other programs, a lower GPU clock)
// gets in the way; steadier between runs than the median on a desktop.
double p10(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 10];
}
double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
double mean(const std::vector<double>& v) {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / static_cast<double>(v.size());
}

void writePpm(VulkanContext& ctx, SceneRenderer& scene, const fs::path& path) {
    const VkDeviceSize bytes = VkDeviceSize{W} * H * 4;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(ctx.allocator(), &bci, &aci, &buffer, &allocation, &info) != VK_SUCCESS) return;
    ctx.waitIdle();
    ctx.immediate([&](VkCommandBuffer cmd) {
        VulkanContext::imageBarrier(cmd, scene.colorImage(), VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                                    VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {W, H, 1};
        vkCmdCopyImageToBuffer(cmd, scene.colorImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        VulkanContext::imageBarrier(cmd, scene.colorImage(), VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, 0,
                                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    });
    vmaInvalidateAllocation(ctx.allocator(), allocation, 0, bytes);
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << W << " " << H << "\n255\n";
    const auto* px = static_cast<const uint8_t*>(info.pMappedData);
    for (size_t i = 0; i < bytes; i += 4) out.write(reinterpret_cast<const char*>(px + i), 3);
    vmaDestroyBuffer(ctx.allocator(), buffer, allocation);
}

bool readPpm(const fs::path& path, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgb) {
    std::ifstream in(path, std::ios::binary);
    std::string magic;
    int maxValue = 0;
    if (!(in >> magic >> w >> h >> maxValue) || magic != "P6" || maxValue != 255) return false;
    in.get();
    rgb.resize(size_t{w} * h * 3);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size())));
}

// Image comparison with a tolerance: the same scene through another backend, tier or build.
// mean: mean absolute difference per channel (0..255); bad: share of pixels with a channel off by
// more than `threshold`.
struct ImageDiff {
    bool ok = false;
    double mean = 0, bad = 0;
};
ImageDiff compareImages(const fs::path& a, const fs::path& b, int threshold = 24) {
    ImageDiff d;
    uint32_t wa = 0, ha = 0, wb = 0, hb = 0;
    std::vector<uint8_t> pa, pb;
    if (!readPpm(a, wa, ha, pa) || !readPpm(b, wb, hb, pb) || wa != wb || ha != hb) return d;
    uint64_t sum = 0, badPixels = 0;
    for (size_t i = 0; i < pa.size(); i += 3) {
        int worst = 0;
        for (size_t c = 0; c < 3; ++c) {
            const int diff = std::abs(int(pa[i + c]) - int(pb[i + c]));
            sum += static_cast<uint64_t>(diff);
            worst = std::max(worst, diff);
        }
        if (worst > threshold) ++badPixels;
    }
    d.ok = true;
    d.mean = static_cast<double>(sum) / static_cast<double>(pa.size());
    d.bad = static_cast<double>(badPixels) / static_cast<double>(pa.size() / 3);
    return d;
}

Result run(AppWindow& app, SceneRenderer& renderer, Scene& s, int warmup, int frames, const fs::path& outDir) {
    Result r;
    r.scene = s.name;
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    s.view.cut = true;
    // a fixed clock: animated things (water, clouds, effects) look the same on every run
    const float dt = 1.0f / 60.0f;
    for (int f = 0; f < warmup + frames; ++f) {
        s.view.time = static_cast<float>(f) * dt;
        s.view.deltaTime = dt;
        app.pollEvents({});
        app.beginUi();
        double cpu = 0;
        app.endFrame([&](VkCommandBuffer cmd, uint32_t frameIndex) {
            const auto t0 = std::chrono::steady_clock::now();
            renderer.render(cmd, frameIndex, s.view, s.items);
            cpu = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        });
        s.view.cut = false;
        if (f < warmup) continue;
        r.cpuMs.push_back(cpu);
        // passes of the same name in one frame (bloom levels, shadow tiles) are added up
        std::map<std::string, float> frame;
        for (const RGPassInfo& p : renderer.graph().passInfo()) {
            if (p.culled || p.gpuMs < 0) continue;
            if (!frame.count(p.name) && !r.gpu.count(p.name)) r.order.push_back(p.name);
            frame[p.name] += p.gpuMs;
        }
        double total = 0;
        for (const auto& [name, ms] : frame) {
            r.gpu[name].push_back(ms);
            total += ms;
        }
        if (!frame.empty()) r.gpuFrame.push_back(total);
    }
    const RenderStats& st = renderer.stats();
    r.drawCalls = st.drawCalls;
    r.instances = st.instances;
    r.triangles = st.triangles;
    r.passes = renderer.graph().stats().passes - renderer.graph().stats().culled;
    if (!outDir.empty()) {
        // The image: the same 90 frames from the same moment whatever was measured before (frame
        // counts, runs), effects started again, temporal history cut.
        for (SceneEffect& fx : s.view.lighting.effects) ++fx.restart;
        s.view.cut = true;
        for (int f = 0; f < 90; ++f) {
            s.view.time = 10.0f + static_cast<float>(f) * dt;
            s.view.deltaTime = dt;
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](VkCommandBuffer cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
            s.view.cut = false;
        }
        writePpm(app.context(), renderer, outDir / (s.name + ".ppm"));
    }
    return r;
}

std::string gpuDescription(VulkanContext& ctx) {
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext = &driver;
    vkGetPhysicalDeviceProperties2(ctx.physicalDevice(), &props);
    const uint32_t v = props.properties.apiVersion;
    return std::string(props.properties.deviceName) + ", " + driver.driverName + " " + driver.driverInfo + ", Vulkan " +
           std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) + "." + std::to_string(VK_API_VERSION_PATCH(v));
}

}  // namespace

int main(int argc, char** argv) {
    std::string which = "all", vfxDir, shaderDir = ME_SHADER_DIR;
    int frames = 300, warmup = 120, runs = 1;
    bool validation = false;
    fs::path outDir, compareDir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) which = argv[++i];
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = std::max(0, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--runs") == 0 && i + 1 < argc) runs = std::max(1, std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--vfx") == 0 && i + 1 < argc) vfxDir = argv[++i];
        else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outDir = argv[++i];
        else if (std::strcmp(argv[i], "--validation") == 0) validation = true;
        else if (std::strcmp(argv[i], "--compare") == 0 && i + 1 < argc) compareDir = argv[++i];
        else if (std::strcmp(argv[i], "--shaders") == 0 && i + 1 < argc) shaderDir = argv[++i];
        else {
            std::printf("usage: render_bench [--scene simple|many|outdoor|vfx|all] [--frames N] [--warmup N] [--runs N] [--vfx <dir>] [--out <dir>] [--validation]\n");
            return 2;
        }
    }
    if (outDir.empty()) outDir = fs::absolute(fs::path(argv[0])).parent_path() / "render_bench_out";
    std::error_code ec;
    fs::create_directories(outDir, ec);
    setLogSink(sink);

    registerTerrainRendering();
    registerWaterRendering();
    registerVfxRendering();

    AppWindowSettings ws;
    ws.title = "render_bench";
    ws.width = 320;
    ws.height = 200;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.shaderDirectory = shaderDir;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("no GPU: %s\n", error.c_str());
        return 1;
    }
    bindVulkan(app.context());
    SceneRenderer renderer;
    if (!renderer.init(app.context(), ws.shaderDirectory, &error)) {
        std::printf("renderer: %s\n", error.c_str());
        return 1;
    }
    std::vector<fs::path> effects;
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
    ShadowSettings shadows;
    renderer.setShadowSettings(shadows);

    std::vector<Scene> scenes;
    if (which == "all" || which == "simple") scenes.push_back(simpleScene());
    if (which == "all" || which == "many") scenes.push_back(manyScene(renderer));
    if (which == "all" || which == "outdoor") scenes.push_back(outdoorScene());
    if ((which == "all" || which == "vfx") && !effects.empty()) scenes.push_back(vfxScene(effects.size()));
    if (scenes.empty()) {
        std::printf("no scene to measure (vfx needs --vfx <dir of .vfxc files>)\n");
        return 2;
    }

    const std::string gpu = gpuDescription(app.context());
    std::printf("GPU: %s\n%dx%d, %d warm-up + %d measured frames, %d run(s)\n", gpu.c_str(), W, H, warmup, frames, runs);
    std::ofstream md(outDir / "bench.md", std::ios::app);
    md << "\n## " << gpu << " — " << W << "x" << H << ", " << frames << " frames\n";
    // Runs interleave the scenes. The GPU's clocks change with its load (a light scene can run at
    // half the clock of the one before), so a scene's figure is the best run (the least disturbed
    // one) and the spread over the runs is printed next to it.
    struct Summary {
        std::vector<double> cpu, gpu, cpuP10, gpuP10;
        std::string bestPasses;
        double bestGpu = 1e30;
        uint32_t passes = 0, drawCalls = 0, instances = 0;
        uint64_t triangles = 0;
    };
    std::vector<Summary> summary(scenes.size());
    for (int run_ = 0; run_ < runs; ++run_)
        for (size_t si = 0; si < scenes.size(); ++si) {
            Scene& s = scenes[si];
            const Result r = ::run(app, renderer, s, warmup, frames, outDir);
            std::string passes;
            for (const std::string& name : r.order) {
                const auto& v = r.gpu.at(name);
                char line[256];
                std::snprintf(line, sizeof line, "    %-28s %7.3f ms\n", name.c_str(), median(std::vector<double>(v.begin(), v.end())));
                passes += line;
            }
            const double cpu = median(r.cpuMs), gpuMs = median(r.gpuFrame);
            std::printf("%-8s run %d: CPU %.3f ms (mean %.3f), GPU %.3f ms\n", s.name.c_str(), run_ + 1, cpu, mean(r.cpuMs), gpuMs);
            Summary& sum = summary[si];
            sum.cpu.push_back(cpu);
            sum.gpu.push_back(gpuMs);
            sum.cpuP10.push_back(p10(r.cpuMs));
            sum.gpuP10.push_back(p10(r.gpuFrame));
            if (gpuMs < sum.bestGpu) {
                sum.bestGpu = gpuMs;
                sum.bestPasses = passes;
            }
            sum.passes = r.passes;
            sum.drawCalls = r.drawCalls;
            sum.instances = r.instances;
            sum.triangles = r.triangles;
        }
    md << "\n| scene | CPU record (ms) | GPU frame (ms) | CPU runs | GPU runs | passes | draw calls | instances | triangles | CPU p10 (ms) | GPU p10 (ms) |\n"
          "|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (size_t si = 0; si < scenes.size(); ++si) {
        const Summary& sum = summary[si];
        auto list = [](const std::vector<double>& v) {
            std::string out;
            for (double x : v) {
                char b[32];
                std::snprintf(b, sizeof b, "%s%.3f", out.empty() ? "" : " / ", x);
                out += b;
            }
            return out;
        };
        const double cpu = *std::min_element(sum.cpu.begin(), sum.cpu.end());
        const double gpuMs = *std::min_element(sum.gpu.begin(), sum.gpu.end());
        char row[1024];
        std::snprintf(row, sizeof row, "| %s | %.3f | %.3f | %s | %s | %u | %u | %u | %llu | %.3f | %.3f |\n", scenes[si].name.c_str(), cpu, gpuMs, list(sum.cpu).c_str(),
                      list(sum.gpu).c_str(), sum.passes, sum.drawCalls, sum.instances, static_cast<unsigned long long>(sum.triangles),
                      *std::min_element(sum.cpuP10.begin(), sum.cpuP10.end()), *std::min_element(sum.gpuP10.begin(), sum.gpuP10.end()));
        md << row;
        std::printf("%s", row);
    }
    for (size_t si = 0; si < scenes.size(); ++si)
        md << "\n<details><summary>" << scenes[si].name << ": GPU per pass (median, best run)</summary>\n\n```\n" << summary[si].bestPasses
           << "```\n</details>\n";
    int differing = 0;
    if (!compareDir.empty()) {
        md << "\nImage comparison with " << compareDir.string() << ":\n\n";
        for (const Scene& s : scenes) {
            const ImageDiff d = compareImages(outDir / (s.name + ".ppm"), compareDir / (s.name + ".ppm"));
            // temporal effects and GPU-ordered particles differ a little between runs; a broken pass does not
            const bool same = d.ok && d.mean <= 1.5 && d.bad <= 0.01;
            if (!same) ++differing;
            char line[256];
            std::snprintf(line, sizeof line, "  %-8s %s (mean difference %.3f, pixels off by more than 24: %.3f%%)\n", s.name.c_str(),
                          !d.ok ? "NO REFERENCE" : same ? "same" : "DIFFERENT", d.mean, d.bad * 100.0);
            std::printf("%s", line);
            md << line;
        }
    }
    app.context().waitIdle();
    renderer.shutdown();
    app.shutdown();
    std::printf("vulkan validation errors: %d%s\n", g_vulkanErrors, validation ? "" : " (validation off)");
    return g_vulkanErrors == 0 && differing == 0 ? 0 : 1;
}
