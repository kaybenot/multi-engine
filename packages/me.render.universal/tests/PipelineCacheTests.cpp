// Tests of the pipeline cache and the shader warm-up (docs/design/pipeline-cache.md).
//
//   pipeline_cache_tests [--validation] [--rhi=...] [--tier=compat] [--scenes simple,many,...] [--measure] [--measure-mode no-warmup|warmup]
//
// Without a GPU (always): the cache file's format (valid, damaged, cut short, another GPU, driver,
// game version), atomic writes, recorded pipeline keys, the settings.
// With a GPU (ME_TEST_SKIP_GPU=1 skips it):
//   - the persistent cache: written at exit, read at the next start (no longer a first launch, the
//     driver reports cache hits with Vulkan 1.3), a damaged file or another driver = an empty cache
//     without an error; keys are the same in both runs;
//   - coverage: for render_bench's scenes at several quality settings, a fresh renderer is warmed up
//     (SceneRenderer::prewarmEngine + one warm-up frame inside rhi::AsyncPipelines), then renders while
//     the device is in PipelinePhase::Gameplay: no pipeline may be made then. A renderer module that
//     makes pipelines outside the warm-up fails here (and the log names it);
//   - the control: without a warm-up the same frames do make pipelines (the check sees them).
// --measure: also times cold (no cache) and warm starts of every scene (docs/design/pipeline-cache.md §11).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include "me/render/GameWarmup.h"
#include "me/render/SceneRenderer.h"
#include "me/render/ShaderWarmup.h"
#include "me/rendering/RenderingSettings.h"
#include "me/rhi/PipelineCacheFile.h"
#include "me/terrain/TerrainStore.h"
#ifdef ME_WEBGPU_BACKEND
#include "me/render/WebGpuBackend.h"
#endif

using namespace me;
using namespace me::render;
namespace fs = std::filesystem;
namespace pc = me::rhi::pipeline_cache;

namespace {

constexpr uint32_t W = 320, H = 180;
#include "BenchScenes.inl"

int g_failures = 0, g_checks = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

int g_warnings = 0;
void sink(LogLevel level, std::string_view message) {
    if (level >= LogLevel::Warn) ++g_warnings;
    if (level >= LogLevel::Error) std::printf("  log: %.*s\n", static_cast<int>(message.size()), message.data());
}

fs::path tempDir(const char* name) {
    std::error_code ec;
    fs::path p = fs::temp_directory_path(ec) / name;
    fs::remove_all(p, ec);
    fs::create_directories(p, ec);
    return p;
}

double msSince(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// ============================================================================== no GPU

void testCacheFile() {
    std::printf("cache file\n");
    pc::Identity id;
    id.vendorId = 0x10de;
    id.deviceId = 0x2484;
    id.driverVersion = 616;
    id.uuid[3] = 7;
    id.engineHash = 11;
    id.contentHash = 22;
    std::vector<uint8_t> data(1000);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i * 7);
    const std::vector<uint8_t> file = pc::pack(id, data);
    CHECK(file.size() == pc::kHeaderBytes + data.size());
    std::span<const uint8_t> out;
    CHECK(pc::unpack(file, id, out) == pc::Verdict::Ok);
    CHECK(out.size() == data.size() && std::equal(out.begin(), out.end(), data.begin()));
    CHECK(pc::unpack({}, id, out) == pc::Verdict::Missing);
    // damaged: one byte of the data, cut short, wrong magic
    std::vector<uint8_t> bad = file;
    bad[pc::kHeaderBytes + 10] ^= 0xFF;
    CHECK(pc::unpack(bad, id, out) == pc::Verdict::Damaged && out.empty());
    CHECK(pc::unpack(std::span(file).first(file.size() - 1), id, out) == pc::Verdict::Damaged);
    CHECK(pc::unpack(std::span(file).first(40), id, out) == pc::Verdict::Damaged);
    bad = file;
    bad[0] = 'X';
    CHECK(pc::unpack(bad, id, out) == pc::Verdict::Damaged);
    bad = file;
    bad[8] = 99;  // format version
    CHECK(pc::unpack(bad, id, out) == pc::Verdict::OtherFormat);
    // another GPU, driver, game version, tier
    pc::Identity other = id;
    other.deviceId = 0x2486;
    CHECK(pc::unpack(file, other, out) == pc::Verdict::OtherDevice);
    other = id;
    other.uuid[0] = 1;
    CHECK(pc::unpack(file, other, out) == pc::Verdict::OtherDriver);
    other = id;
    other.driverVersion = 617;
    CHECK(pc::unpack(file, other, out) == pc::Verdict::OtherDriver);
    other = id;
    other.contentHash = 23;
    CHECK(pc::unpack(file, other, out) == pc::Verdict::OtherVersion);
    other = id;
    other.tier = 1;
    CHECK(pc::unpack(file, other, out) == pc::Verdict::OtherVersion);
    // one file per GPU and tier
    other = id;
    other.deviceId = 0x1234;
    CHECK(pc::fileName(id) != pc::fileName(other));
    other = id;
    other.tier = 1;
    CHECK(pc::fileName(id) != pc::fileName(other));
    // atomic write: the file, no temporary left; a second write replaces it
    const fs::path dir = tempDir("me_pipeline_cache_file");
    const std::string path = pc::pathText(dir / "sub" / pc::fileName(id));
    CHECK(pc::writeAtomic(path, file));
    CHECK(pc::readFile(path) == file);
    CHECK(!fs::exists(path + ".tmp"));
    CHECK(pc::writeAtomic(path, pc::pack(id, {})));
    CHECK(pc::readFile(path).size() == pc::kHeaderBytes);
    CHECK(pc::readFile(pc::pathText(dir / "missing.pcache")).empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

void testRecipes() {
    std::printf("recorded pipeline keys\n");
    SceneRenderer::PipelineRecipe r;
    r.shader = 0x1234'5678'9abc'def0ull;
    r.kind = SceneRenderer::PipelineRecipe::Kind::Variant;
    r.color = rhi::Format::RGBA16Float;
    r.depth = rhi::Format::D32Float;
    r.depthTest = 2;
    r.depthWrite = 0;
    r.cull = -1;
    r.samples = 4;
    const std::string line = SceneRenderer::recipeText(r);
    SceneRenderer::PipelineRecipe back;
    CHECK(SceneRenderer::parseRecipe(line, back) && back == r);
    CHECK(!SceneRenderer::parseRecipe("# a comment", back));
    CHECK(!SceneRenderer::parseRecipe("123 variant 1 2", back));
    CHECK(!SceneRenderer::parseRecipe("0000000000000000 main 97 126 -1 -1 -1 1", back));  // no shader
    CHECK(!SceneRenderer::parseRecipe("123456789abcdef0 sideways 97 126 -1 -1 -1 1", back));
    const fs::path dir = tempDir("me_pipeline_keys");
    const fs::path file = dir / "PipelineKeys.txt";
    SceneRenderer::PipelineRecipe s = r;
    s.kind = SceneRenderer::PipelineRecipe::Kind::Shadow;
    CHECK(appendPipelineKeys(file, {r, s, r}));
    CHECK(appendPipelineKeys(file, {s}));  // already there: nothing added
    const std::vector<SceneRenderer::PipelineRecipe> read = readPipelineKeys(file);
    CHECK(read.size() == 2 && read[0] == r && read[1] == s);
    // prefabs spawned from code, per map (a map name may have spaces)
    const fs::path spawnedFile = dir / "SpawnedPrefabs.txt";
    const SpawnedPrefab a{"Crypt", 0x1111'2222'3333'4444ull}, b{"Old Town", 0x5555'6666'7777'8888ull};
    CHECK(appendSpawnedPrefabs(spawnedFile, {a, b, a}));
    CHECK(appendSpawnedPrefabs(spawnedFile, {b, SpawnedPrefab{"", 1}, SpawnedPrefab{"Crypt", 0}}));  // known or incomplete: nothing added
    const std::vector<SpawnedPrefab> spawned = readSpawnedPrefabs(spawnedFile);
    CHECK(spawned.size() == 2 && spawned[0] == a && spawned[1] == b);
    CHECK(readSpawnedPrefabs(dir / "missing.txt").empty());
    std::error_code ec;
    fs::remove_all(dir, ec);
}

void testSettings() {
    std::printf("settings\n");
    ShaderWarmupSettings a;
    a.firstLaunch = false;
    a.background = true;
    a.missingPipeline = MissingPipelinePolicy::SkipUntilReady;
    a.alwaysWarm = {"Assets/UI", "Assets/Fx/Spark.vfx"};
    a.threads = 3;
    a.cacheLimitMB = 64;
    ShaderWarmupSettings b;
    b.read(a.write());
    CHECK(b.firstLaunch == false && b.onMapLoad && b.background && b.missingPipeline == MissingPipelinePolicy::SkipUntilReady);
    CHECK(b.alwaysWarm == a.alwaysWarm && b.threads == 3 && b.cacheLimitMB == 64);
    RenderingSettings r;
    r.shaderWarmup = a;
    RenderingSettings r2;
    r2.read(r.write());
    CHECK(r2.shaderWarmup.background && r2.shaderWarmup.alwaysWarm.size() == 2);
    RenderingSettings old;  // a project from before the warm-up: the defaults
    old.read(nlohmann::json::object());
    CHECK(old.shaderWarmup.firstLaunch && old.shaderWarmup.onMapLoad && !old.shaderWarmup.background);
    CHECK(gameShaderCacheDir("Studio", "Game", "/tmp/user") == fs::path("/tmp/user") / "ShaderCache");
    const fs::path def = gameShaderCacheDir("Studio", "Game");
    CHECK(def.empty() || (def.filename() == "ShaderCache" && def.parent_path().filename() == "Game"));
}

// ============================================================================== GPU

ContextSettings g_graphics;
bool g_validation = false;

struct Gpu {
    AppWindow app;
    bool ok = false;
    explicit Gpu(const fs::path& cacheDir) {
        AppWindowSettings ws;
        ws.title = "pipeline_cache_tests";
        ws.width = 320;
        ws.height = 200;
        ws.context = g_graphics;
        ws.context.validation = g_validation;
        ws.context.vsync = false;
        ws.context.pipelineCache.directory = cacheDir.empty() ? std::string() : pc::pathText(cacheDir);
        ws.context.pipelineCache.contentVersion = "tests";
        ws.shaderDirectory = ME_SHADER_DIR;
        std::string error;
        ok = app.init(ws, &error);
        if (!ok) std::printf("  no GPU: %s\n", error.c_str());
    }
    ~Gpu() {
        if (ok) app.shutdown();
    }
};

// Renders `frames` frames of a scene.
void renderFrames(AppWindow& app, SceneRenderer& renderer, Scene& s, int frames, bool async = false) {
    const float dt = 1.0f / 60.0f;
    for (int f = 0; f < frames; ++f) {
        s.view.time += dt;
        s.view.deltaTime = dt;
        if (s.animate) s.animate(s, s.view.time);
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            if (async) {
                rhi::AsyncPipelines scope(app.device());
                renderer.render(cmd, frameIndex, s.view, s.items);
            } else {
                renderer.render(cmd, frameIndex, s.view, s.items);
            }
        });
        s.view.cut = false;
    }
}

Scene makeScene(const std::string& name, SceneRenderer& renderer) {
    if (name == "many") return manyScene(renderer);
    if (name == "outdoor") return outdoorScene();
    if (name == "interior") return interiorScene();
    if (name == "forest") return forestScene(renderer);
    if (name == "crowd") return crowdScene(renderer, 200);
    return simpleScene();
}

struct Variant {
    const char* name;
    std::function<void(QualityLevel&, ShadowSettings&)> apply;
    std::vector<RendererFeatureEntry> features;  // renderer features drawing with pipelines of their own
};

// A Full Screen Pass (a built-in effect) and Render Objects drawing the opaque objects again with another
// depth test and no depth write (x-ray): variants of every material the frame draws (RendererFeature::prewarm).
std::vector<RendererFeatureEntry> featureEntries() {
    RendererFeatureEntry fullScreen;
    fullScreen.type = "FullScreenPass";
    fullScreen.name = "Sepia";
    fullScreen.settings = {{"effect", 3}, {"intensity", 0.5f}};
    RendererFeatureEntry objects;
    objects.type = "RenderObjects";
    objects.name = "X-ray";
    objects.injection = "afterTransparent";
    objects.settings = {{"queue", 0}, {"depthTest", 5}, {"depthWrite", 2}};  // Greater, no depth write
    return {fullScreen, objects};
}
const std::vector<Variant>& variants() {
    static const std::vector<Variant> v = {
        {"default", [](QualityLevel&, ShadowSettings&) {}},
        {"MSAA 4x", [](QualityLevel& q, ShadowSettings&) { q.antiAliasing = AntiAliasing::MSAA4; }},
        {"FXAA, no post", [](QualityLevel& q, ShadowSettings&) {
             q.antiAliasing = AntiAliasing::FXAA;
             q.postProcessing = false;
         }},
        {"SMAA, GI, contact shadows", [](QualityLevel& q, ShadowSettings& s) {
             q.antiAliasing = AntiAliasing::SMAA;
             q.ssgiQuality = 2;
             s.contact.enabled = true;
         }},
        {"Full Screen, Render Objects", [](QualityLevel&, ShadowSettings&) {}, featureEntries()},
    };
    return v;
}

// The persistent cache: written at exit, read at the next start, damaged files ignored.
void testPersistentCache(const std::vector<std::string>& sceneNames) {
    std::printf("persistent cache\n");
    const fs::path dir = tempDir("me_pipeline_cache_gpu");
    std::set<uint64_t> keysA, keysB;
    std::string file;
    auto run = [&](std::set<uint64_t>* keys, rhi::PipelineCacheInfo& info, rhi::PipelineStats& stats, double& ms) -> bool {
        Gpu gpu(dir);
        if (!gpu.ok) return false;
        rhi::Device& device = gpu.app.device();
        info = device.pipelineCacheInfo();
        const auto start = std::chrono::steady_clock::now();
        {
            SceneRenderer renderer;
            std::string error;
            if (!renderer.init(device, ME_SHADER_DIR, &error)) {
                std::printf("  renderer: %s\n", error.c_str());
                return false;
            }
            renderer.ensureTarget(W, H);
            for (const std::string& name : sceneNames) {
                Scene s = makeScene(name, renderer);
                renderer.setQuality(s.quality);
                renderer.setShadowSettings(s.shadows);
                s.view.cut = true;
                renderFrames(gpu.app, renderer, s, 3);
            }
            device.waitIdle();
            ms = msSince(start);
            stats = device.pipelineStats();
            if (keys)
                for (const rhi::PipelineEvent& e : device.recentPipelines()) {
                    keys->insert(e.key);
                    if (std::getenv("ME_TEST_PRINT_KEYS")) std::printf("    %016llx %s\n", static_cast<unsigned long long>(e.key), e.name.c_str());
                }
            renderer.shutdown();
        }
        return true;
    };
    rhi::PipelineCacheInfo info;
    rhi::PipelineStats stats;
    double coldMs = 0, warmMs = 0;
    if (!run(&keysA, info, stats, coldMs)) return;
    CHECK(info.enabled);
    CHECK(info.firstLaunch && !info.loaded);
    file = info.path;
    std::printf("  first start: %s, %llu pipelines, %.0f ms\n", info.status.c_str(), static_cast<unsigned long long>(stats.created), coldMs);
    CHECK(fs::exists(file) && fs::file_size(file) > pc::kHeaderBytes);
    // the second start finds them
    rhi::PipelineStats warm;
    if (!run(&keysB, info, warm, warmMs)) return;
    CHECK(info.loaded && !info.firstLaunch && info.loadedBytes > 0);
    std::printf("  second start: %s, %llu pipelines (cache hits %llu, misses %llu), %.0f ms\n", info.status.c_str(),
                static_cast<unsigned long long>(warm.created), static_cast<unsigned long long>(warm.cacheHits),
                static_cast<unsigned long long>(warm.cacheMisses), warmMs);
    // a driver that keeps compiled pipelines in VkPipelineCache reports hits (Vulkan 1.3 feedback); some keep
    // only a header there and use a cache of their own (Mesa's llvmpipe: MESA_SHADER_CACHE_DISABLE)
    const bool driverKeepsPipelines = info.loadedBytes > 64;
    if (!driverKeepsPipelines) std::printf("  (this driver keeps nothing in VkPipelineCache: %llu bytes)\n", static_cast<unsigned long long>(info.loadedBytes));
    if (info.loaded && driverKeepsPipelines && warm.cacheHits + warm.cacheMisses > 0) CHECK(warm.cacheHits > 0);
    // keys are stable between runs (the same scenes make the same pipelines)
    size_t common = 0;
    for (uint64_t k : keysB) common += keysA.count(k);
    std::printf("  keys: %zu, %zu in both runs\n", keysB.size(), common);
    // recentPipelines() keeps the latest 64: with more, the two runs' lists are cut at different places (background
    // compiles finish in any order), so only runs that kept every event are compared key by key
    const bool complete = stats.created <= 64 && warm.created <= 64;
    if (!complete) std::printf("  (over 64 pipelines: the latest 64 of each run compared, 90%% must be in both)\n");
    for (uint64_t k : keysB)
        if (!keysA.count(k) && complete) std::printf("    only in the second run: %016llx\n", static_cast<unsigned long long>(k));
    CHECK(!keysB.empty() && (complete ? common == keysB.size() : common * 10 >= keysB.size() * 9));
    // a damaged file: an empty cache, no error, and it is written again
    {
        std::vector<uint8_t> bytes = pc::readFile(file);
        CHECK(bytes.size() > pc::kHeaderBytes);
        if (bytes.size() > pc::kHeaderBytes) bytes[pc::kHeaderBytes + (bytes.size() - pc::kHeaderBytes) / 2] ^= 0x5A;
        CHECK(pc::writeAtomic(file, bytes));
        const int errorsBefore = g_failures;
        rhi::PipelineStats s;
        double ms = 0;
        if (!run(nullptr, info, s, ms)) return;
        CHECK(!info.loaded && info.firstLaunch && info.status == "damaged");
        CHECK(g_failures == errorsBefore);
        CHECK(pc::readFile(file).size() > pc::kHeaderBytes);  // written again at exit
    }
    // another driver (the cache UUID in our header): an empty cache
    {
        std::vector<uint8_t> bytes = pc::readFile(file);
        if (bytes.size() > 40) bytes[33] ^= 0xFF;
        CHECK(pc::writeAtomic(file, bytes));
        rhi::PipelineStats s;
        double ms = 0;
        if (!run(nullptr, info, s, ms)) return;
        CHECK(!info.loaded && info.firstLaunch && info.status == "other driver");
    }
    // cleared: the file is gone, the next start is a first launch
    {
        Gpu gpu(dir);
        if (gpu.ok) {
            gpu.app.device().clearPipelineCache();
            CHECK(!fs::exists(file));
        }
    }
    {
        Gpu gpu(dir);
        if (gpu.ok) CHECK(gpu.app.device().pipelineCacheInfo().firstLaunch);
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// Background compiles: handles at once, ready later, destroyed while compiling.
void testBackground(AppWindow& app) {
    std::printf("background pipelines\n");
    rhi::Device& device = app.device();
    if (!device.backgroundPipelines()) {
        std::printf("  (this device compiles every pipeline in the create call)\n");
        return;
    }
    SceneRenderer renderer;
    std::string error;
    CHECK(renderer.init(device, ME_SHADER_DIR, &error));
    renderer.ensureTarget(W, H);
    // init() compiled its pipelines side by side; they all finish
    CHECK(device.waitPipelines(120000.0));
    CHECK(device.pendingPipelines() == 0);
    // prewarm returns at once and its pipelines compile in the background
    const uint64_t before = device.pipelineStats().background;
    renderer.setQuality([] {
        QualityLevel q;
        q.antiAliasing = AntiAliasing::MSAA8;
        return q;
    }());
    renderer.prewarmEngine();
    CHECK(device.pipelineStats().background > before);
    // a renderer destroyed while its pipelines compile: nothing leaks or crashes
    renderer.shutdown();
    CHECK(device.waitPipelines(120000.0));
    device.waitIdle();
}

// Warm-up coverage: after the warm-up no pipeline is made during gameplay.
void testCoverage(AppWindow& app, const std::vector<std::string>& sceneNames) {
    std::printf("warm-up coverage\n");
    rhi::Device& device = app.device();
    for (const std::string& name : sceneNames)
        for (const Variant& v : variants()) {
            SceneRenderer renderer;
            std::string error;
            if (!renderer.init(device, ME_SHADER_DIR, &error)) {
                std::printf("  renderer: %s\n", error.c_str());
                CHECK(false);
                return;
            }
            renderer.ensureTarget(W, H);
            Scene s = makeScene(name, renderer);
            v.apply(s.quality, s.shadows);
            renderer.setQuality(s.quality);
            renderer.setShadowSettings(s.shadows);
            renderer.setFeatures(v.features);
            device.setPipelinePhase(rhi::PipelinePhase::Loading);
            // the warm-up: the engine's pipelines (explicit), then one frame inside AsyncPipelines
            const uint64_t created0 = device.pipelineStats().created;
            renderer.prewarmEngine();
            device.waitPipelines();
            const uint64_t explicitCount = device.pipelineStats().created - created0;
            const uint64_t frame0 = device.pipelineStats().created;
            s.view.cut = true;
            renderFrames(app, renderer, s, ShaderWarmup::kWarmupFrames, true);  // (the first after a cut, the second continuing it)
            device.waitPipelines();
            const uint64_t frameCount = device.pipelineStats().created - frame0;
            // pipelines the frame asked the device for (they have a key): nobody asked for them before. A native
            // variant of a pipeline made earlier (WebGPU: no key, Device::noteLatePipeline) is not one of them.
            uint64_t unasked = 0;
            if (frameCount) {  // what the explicit warm-up missed (the warm-up frame made it)
                const std::vector<rhi::PipelineEvent> recent = device.recentPipelines();
                const size_t listed = std::min<size_t>(recent.size(), frameCount);
                for (size_t i = recent.size() - listed; i < recent.size(); ++i) {
                    if (recent[i].key == 0) continue;
                    ++unasked;
                    std::printf("    in the warm-up frame: '%s' at %s\n", recent[i].name.c_str(), recent[i].createdAt.c_str());
                }
                unasked += frameCount - listed;  // (past the latest 64: counted as unasked)
            }
            // the game: no pipeline may be made now
            device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
            const uint64_t during0 = device.pipelineStats().duringGameplay;
            renderFrames(app, renderer, s, 12);
            device.waitIdle();
            const uint64_t during = device.pipelineStats().duringGameplay - during0;
            std::printf("  %-9s %-26s warm-up: %3llu explicit + %2llu in the warm-up frame; during gameplay: %llu\n", name.c_str(), v.name,
                        static_cast<unsigned long long>(explicitCount), static_cast<unsigned long long>(frameCount),
                        static_cast<unsigned long long>(during));
            if (during)
                for (const rhi::PipelineEvent& e : device.recentPipelines(true))
                    std::printf("    made during gameplay: '%s' (%016llx) at %s\n", e.name.c_str(), static_cast<unsigned long long>(e.key),
                                e.createdAt.c_str());
            CHECK(during == 0);
            // the modules' own warm-up (prewarmEngine, RendererExtension::prewarm) covers the frame: a module that
            // only the warm-up frame catches has no prewarm() (its pipelines are missing at a first launch's warm-up).
            // WebGPU makes native pipelines when they are first drawn (they depend on what is bound), so there the
            // frame compiles natives of pipelines asked for earlier, never pipelines nobody asked for.
            if (device.caps().backend == rhi::Backend::WebGPU) CHECK(unasked == 0);
            else CHECK(frameCount == 0);
            device.setPipelinePhase(rhi::PipelinePhase::Loading);
            device.waitIdle();
            renderer.shutdown();
        }
    // the control: without a warm-up the same frames make pipelines while "playing" (the check sees them)
    {
        SceneRenderer renderer;
        std::string error;
        CHECK(renderer.init(device, ME_SHADER_DIR, &error));
        device.waitPipelines();
        renderer.ensureTarget(W, H);
        Scene s = makeScene(sceneNames.front(), renderer);
        renderer.setQuality(s.quality);
        renderer.setShadowSettings(s.shadows);
        device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
        const uint64_t during0 = device.pipelineStats().duringGameplay;
        s.view.cut = true;
        renderFrames(app, renderer, s, 3);
        device.waitIdle();
        const uint64_t during = device.pipelineStats().duringGameplay - during0;
        std::printf("  control (no warm-up): %llu pipelines during gameplay\n", static_cast<unsigned long long>(during));
        CHECK(during > 0);
        CHECK(!device.recentPipelines(true).empty());
        device.setPipelinePhase(rhi::PipelinePhase::Loading);
        renderer.shutdown();
    }
}

// ShaderWarmup: the steps, progress and the warm-up frame of a request.
void testShaderWarmup(AppWindow& app) {
    std::printf("shader warm-up steps\n");
    rhi::Device& device = app.device();
    SceneRenderer renderer;
    std::string error;
    CHECK(renderer.init(device, ME_SHADER_DIR, &error));
    renderer.ensureTarget(W, H);
    Scene s = simpleScene();
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    ShaderWarmup warmup(renderer);
    ShaderWarmup::Request r;
    r.scope = ShaderWarmup::kEngine | ShaderWarmup::kWarmupFrame | ShaderWarmup::kRecorded;
    SceneRenderer::PipelineRecipe stale;  // a shader that does not exist: skipped quietly
    stale.shader = 0xDEAD'BEEF'0000'0001ull;
    r.recipes = {stale};
    r.label = "test";
    bool finished = false;
    warmup.setOnFinished([&](const ShaderWarmup::Finished& f) {
        if (f.label == "test") finished = !f.cancelled;
    });
    const uint64_t id = warmup.begin(std::move(r));
    // a second request queued behind it (the loaded materials): progress() covers both
    ShaderWarmup::Request second;
    second.scope = ShaderWarmup::kLoaded;
    const uint64_t id2 = warmup.begin(std::move(second));
    CHECK(warmup.running() && !warmup.done(id));
    float last = 0, lastAll = 0;
    bool monotonic = true, monotonicAll = true, framed = false;
    s.view.cut = true;
    for (int i = 0; i < 20000 && !warmup.done(id2); ++i) {
        warmup.update(4.0);
        // never back, although steps queue pipelines (the denominator grows) and requests finish
        const float p = warmup.progress(id);
        monotonic = monotonic && p >= last;
        last = p;
        const float all = warmup.progress();
        monotonicAll = monotonicAll && all >= lastAll;
        lastAll = all;
        if (warmup.wantsWarmupFrame()) {
            renderFrames(app, renderer, s, 1, true);
            warmup.warmupFrameDone();
            framed = true;
        }
        if (!warmup.done(id2)) device.waitPipelines(5.0);
    }
    CHECK(warmup.done(id) && warmup.done(id2) && finished && framed);
    CHECK(monotonic && monotonicAll);
    CHECK(warmup.progress() == 1.0f && !warmup.running());
    // cancelled: stops at once, what was asked for compiles on
    ShaderWarmup::Request c;
    c.scope = ShaderWarmup::kEngine | ShaderWarmup::kWarmupFrame;
    const uint64_t cid = warmup.begin(std::move(c));
    warmup.cancel(cid);
    for (int i = 0; i < 20000 && !warmup.done(cid); ++i) {
        warmup.update(4.0);
        device.waitPipelines(5.0);
    }
    CHECK(warmup.done(cid) && !warmup.wantsWarmupFrame());
    device.waitIdle();
    renderer.shutdown();
}

// --measure: the first frames of every scene without and with the warm-up (docs/design/pipeline-cache.md §11).
// Wall time per frame (on llvmpipe the "GPU" is the CPU too). A cold driver: MESA_SHADER_CACHE_DISABLE=true (Mesa),
// __GL_SHADER_DISK_CACHE=0 (NVIDIA), an empty %LOCALAPPDATA%\AMD\VkCache (AMD).
// Columns: the renderer's start (its ~110 built-in pipelines, side by side), the warm-up (prewarmEngine + the warm-up frame),
// the average compile time of one pipeline on a pipeline thread, the first and longest of `frames` frames of gameplay; then
// the variants a switch to MSAA 4x needs (prewarmEngine + every loaded material again): what VK_EXT_graphics_pipeline_library
// would make cheaper.
// modes: 1 without the warm-up, 2 with it, 3 both. The driver keeps what it compiled in memory for the rest of the
// process (also with its disk cache off), so a truly cold number is the first scene of a process: one mode and one
// scene per run (--measure-mode no-warmup|warmup --scenes <one>).
void measure(AppWindow& app, const std::vector<std::string>& sceneNames, int frames, int modes) {
    std::printf("measure (%d frames per scene)\n", frames);
    rhi::Device& device = app.device();
    std::printf("| scene | warm-up | renderer start (ms) | warm-up time (ms) | pipelines in the warm-up | ms per pipeline | first frame (ms) | "
                "longest frame (ms) | pipelines during gameplay | MSAA 4x: pipelines | ms | ms per pipeline |\n"
                "|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (const std::string& name : sceneNames)
        for (const bool warm : {false, true}) {
            if (!(modes & (warm ? 2 : 1))) continue;
            SceneRenderer renderer;
            std::string error;
            const auto i0 = std::chrono::steady_clock::now();
            if (!renderer.init(device, ME_SHADER_DIR, &error)) return;
            device.waitPipelines();
            const double initMs = msSince(i0);
            renderer.ensureTarget(W, H);
            Scene s = makeScene(name, renderer);
            renderer.setQuality(s.quality);
            renderer.setShadowSettings(s.shadows);
            device.setPipelinePhase(rhi::PipelinePhase::Loading);
            double warmMs = 0, perPipeline = 0;
            uint64_t warmPipelines = 0;
            if (warm) {
                const rhi::PipelineStats before = device.pipelineStats();
                const auto t0 = std::chrono::steady_clock::now();
                renderer.prewarmEngine();
                device.waitPipelines();
                s.view.cut = true;
                renderFrames(app, renderer, s, ShaderWarmup::kWarmupFrames, true);
                device.waitIdle();
                warmMs = msSince(t0);
                const rhi::PipelineStats after = device.pipelineStats();
                warmPipelines = after.created - before.created;
                perPipeline = warmPipelines ? (after.compileMs - before.compileMs) / static_cast<double>(warmPipelines) : 0.0;
            }
            device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
            const uint64_t d0 = device.pipelineStats().duringGameplay;
            double first = 0, longest = 0;
            s.view.cut = true;
            for (int f = 0; f < frames; ++f) {
                const auto t = std::chrono::steady_clock::now();
                renderFrames(app, renderer, s, 1);
                const double ms = msSince(t);
                if (f == 0) first = ms;
                longest = std::max(longest, ms);
            }
            device.waitIdle();
            const uint64_t during = device.pipelineStats().duringGameplay - d0;
            device.setPipelinePhase(rhi::PipelinePhase::Loading);
            // the switch to MSAA 4x (after a warm-up only: what the settings change asks for)
            uint64_t msaaPipelines = 0;
            double msaaMs = 0, msaaPer = 0;
            if (warm) {
                QualityLevel q = s.quality;
                q.antiAliasing = AntiAliasing::MSAA4;
                renderer.setQuality(q);
                const rhi::PipelineStats before = device.pipelineStats();
                const auto t0 = std::chrono::steady_clock::now();
                renderer.prewarmEngine();
                renderer.prewarmLoadedMaterials();
                device.waitPipelines();
                msaaMs = msSince(t0);
                const rhi::PipelineStats after = device.pipelineStats();
                msaaPipelines = after.created - before.created;
                msaaPer = msaaPipelines ? (after.compileMs - before.compileMs) / static_cast<double>(msaaPipelines) : 0.0;
            }
            std::printf("| %s | %s | %.0f | %.0f | %llu | %.1f | %.1f | %.1f | %llu | %llu | %.0f | %.1f |\n", name.c_str(), warm ? "yes" : "no", initMs,
                        warmMs, static_cast<unsigned long long>(warmPipelines), perPipeline, first, longest, static_cast<unsigned long long>(during),
                        static_cast<unsigned long long>(msaaPipelines), msaaMs, msaaPer);
            device.waitIdle();
            renderer.shutdown();
        }
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> scenes = {"simple", "many", "outdoor", "interior", "crowd"};
    int measureFrames = 0, measureModes = 3;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--validation") == 0) g_validation = true;
        else if (std::strcmp(argv[i], "--measure") == 0) measureFrames = 60;
        else if (std::strcmp(argv[i], "--measure-mode") == 0 && i + 1 < argc) {
            const std::string m = argv[++i];
            measureFrames = 60;
            measureModes = m == "no-warmup" ? 1 : m == "warmup" ? 2 : 3;
        }
        else if (std::strcmp(argv[i], "--scenes") == 0 && i + 1 < argc) {
            scenes.clear();
            std::string list = argv[++i];
            for (size_t p = 0; p <= list.size();) {
                const size_t c = std::min(list.find(',', p), list.size());
                if (c > p) scenes.push_back(list.substr(p, c - p));
                p = c + 1;
            }
        } else if (std::string flagError; parseGraphicsFlag(argv[i], g_graphics, &flagError) && !flagError.empty())
            std::printf("%s\n", flagError.c_str());
    }
    setLogSink(sink);
    testCacheFile();
    testRecipes();
    testSettings();
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
    if (!(skip && std::strcmp(skip, "1") == 0) && !scenes.empty()) {
        registerTerrainRendering();
        registerWaterRendering();
        registerVfxRendering();
#ifdef ME_WEBGPU_BACKEND
        registerWebGpuBackend();
#endif
        if (measureFrames) {  // only the measurement
            Gpu gpu({});
            if (gpu.ok) measure(gpu.app, scenes, measureFrames, measureModes);
            setLogSink(nullptr);
            return 0;
        }
        testPersistentCache({scenes.front()});
        Gpu gpu({});
        if (gpu.ok) {
            const rhi::Caps& caps = gpu.app.device().caps();
            std::printf("%s %s, tier %s\n", rhi::backendName(caps.backend), caps.adapterName.c_str(), rhi::tierName(caps.tier));
            testBackground(gpu.app);
            testShaderWarmup(gpu.app);
            testCoverage(gpu.app, scenes);
        }
    }
    setLogSink(nullptr);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
