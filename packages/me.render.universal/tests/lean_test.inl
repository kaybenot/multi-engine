// Lean pipelines (docs/design/lean-pipelines.md): the same shaders without the code of what a view has none of. They draw the
// same picture, whatever a view has, are made without a frame waiting for them, and are left again as soon as something
// appears. Included by RenderTests.cpp, inside its anonymous namespace.

void testLeanCode() {
    std::printf("shaders without unused features\n");
    std::string error;
    const auto code = [&](const char* name) {
        const std::vector<uint32_t> words = scene_detail::readSpirv(std::string(ME_SHADER_DIR) + "/" + name + ".spv", &error);
        CHECK(!words.empty());
        return words;
    };
    // what each shader has: a feature that is missing here lost its constant, and costs every view that does not use it again
    const std::vector<uint32_t> lit = code("default.psMain");
    CHECK(shaderFeatures(lit) == kAllShaderFeatures);
    CHECK(shaderFeatures(code("default.psMain.compat")) == kAllShaderFeatures);
    CHECK(shaderFeatures(code("default.psGBuffer")) == kFeatureDecals);
    CHECK(shaderFeatures(code("deferred.psDeferredLighting")) == (kAllShaderFeatures & ~kFeatureDecals));
    CHECK(shaderFeatures(code("fog.csInject")) == (kFeatureProbes | kFeatureLightPatterns));
    CHECK(shaderFeatures(code("ssgi.csSsgiTrace")) == (kFeatureProbes | kFeatureLightRecords));
    CHECK(shaderFeatures(code("prepass.psPrepass")) == 0);
    CHECK(shaderFeatures(std::vector<uint32_t>{0x12345678, 1, 2, 3, 4, 5}) == 0);

    CHECK(withoutShaderFeatures(lit, 0) == lit);
    const std::vector<uint32_t> lean = withoutShaderFeatures(lit, kAllShaderFeatures);
    size_t changed = 0;
    for (size_t i = 0; i < std::min(lit.size(), lean.size()); ++i) changed += lit[i] != lean[i];
    CHECK(lean.size() == lit.size() && changed == 5);
}

void testLeanPipelines(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("lean pipelines\n");
    rhi::Device& device = app.device();
    constexpr uint64_t kShader = 0x1ea4'0001ull, kPaint = 0x1ea4'0002ull, kStripes = 0x1ea4'0003ull;
    me::shadergraph::Graph graph;
    std::string error;
    CHECK(me::shadergraph::fromJson(nlohmann::json::parse(me::editor::standardLitGraph()), graph, &error));
    AssetLoader loader;
    loader.shader = [&](uint64_t id, CompiledShader& out) {
        if (id != kShader) return false;
        out = compileGraph(device.caps(), graph, "standard_lit_lean");
        return !out.vertexSpirv.empty();
    };
    loader.material = [&](uint64_t id, MaterialFile& out) {
        if (id != kPaint) return false;
        out.shader = kShader;
        out.values["_BaseColor"] = {1, 0, 0, 1};
        return true;
    };
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id != kStripes) return false;
        out.width = out.height = 32;
        out.mips.assign(1, {});
        for (int i = 0; i < 32 * 32; ++i)
            for (int c = 0; c < 4; ++c) out.mips[0].push_back(c == 3 || i % 8 < 4 ? 255 : 0);
        generateMips(out);
        return true;
    };
    scene.setAssetLoader(loader);

    const uint32_t W = 480, H = 270;
    SceneView view;
    view.cameraPosition = {0, 4, 6};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 0.9f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.environment.fog.enabled = 1;
    view.environment.fog.volumetric = 1;
    const QualityLevel before = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    SceneLight lamp;
    lamp.id = 7;
    lamp.type = LightType::Spot;
    lamp.position = {0, 4, 0};
    lamp.direction = {0, -1, 0};
    lamp.right = {1, 0, 0};
    lamp.up = {0, 0, -1};
    lamp.range = 20.0f;
    lamp.innerAngle = 0.6f;
    lamp.outerAngle = 0.7f;
    lamp.intensity = 2.0e7f;
    view.lighting.lights = {lamp};
    std::vector<DrawItem> items{box({0, -0.2f, 0}, {12, 0.2f, 12}, 0.5f, 0.5f, 0.5f), box({-1.5f, 0, 0}, {1, 1, 1}, 0.7f, 0.6f, 0.5f), box({1.5f, 0, 0}, {1, 1, 1}, 0.5f, 0.6f, 0.7f)};
    SurfaceLight blue;
    blue.harmonics[0][2] = 20000.0f / 0.282095f;
    SceneDecal paint;
    paint.right = {1, 0, 0};
    paint.up = {0, 0, -1};
    paint.size = {1.5f, 1.5f, 0.5f};
    paint.material = kPaint;
    paint.drawDistance = 0.0f;

    enum : uint32_t { kNone = 0, kRecord = 1, kDecal = 2, kPattern = 4 };
    const auto set = [&](uint32_t what) {
        items[1].light = what & kRecord ? &blue : nullptr;
        view.lighting.decals.clear();
        if (what & kDecal) view.lighting.decals.push_back(paint);
        view.lighting.lights[0].cookie = what & kPattern ? kStripes : 0;
    };
    float time = 0.0f;
    const auto frames = [&](int count) {
        for (int f = 0; f < count; ++f) {
            view.time = time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        }
    };
    CHECK(app.setOffscreen(true, 64, 64) || device.caps().backend == rhi::Backend::WebGPU);
    LeanPipelines& lean = scene.leanPipelines();
    const auto picture = [&](LeanPipelines::Mode mode, RenderPath path) {
        lean.setMode(mode);
        scene.setRenderPath(path);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        view.cut = true;
        time = 0.0f;
        frames(1);
        view.cut = false;
        frames(3);
        Image image = readback(device, scene.colorImage(), W, H);
        device.waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return image;
    };

    // ---- the same picture, with every combination of what a view may have
    const bool webgpu = device.caps().backend == rhi::Backend::WebGPU;  // (WGSL has no lean form: the full pipelines draw)
    std::array<Image, 8> full;
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred})
        for (uint32_t what = 0; what < 8; ++what) {
            set(what);
            full[what] = picture(LeanPipelines::Mode::Off, path);
            const uint64_t made = device.pipelineStats().created;
            const Image leanPicture = picture(LeanPipelines::Mode::Always, path);
            const uint64_t leanMade = device.pipelineStats().created - made;
            int most = 0;
            const uint32_t off = differingPixels(full[what], leanPicture, most);
            std::printf("  %s, %s%s%s%s: %u pixels differ, by at most %d; %llu lean pipelines made\n", path == RenderPath::Deferred ? "deferred" : "forward",
                        what ? "" : "nothing", what & kRecord ? "baked light " : "", what & kDecal ? "decal " : "", what & kPattern ? "pattern" : "", off, most,
                        static_cast<unsigned long long>(leanMade));
            CHECK(most <= 3 || off < W * H / 2000);
            if (webgpu) CHECK(leanMade == 0);
            else if (path == RenderPath::ClusteredForward || !(what & kDecal)) CHECK(leanMade > 0);  // (the lighting pass knows of no decals)
            // (the feature is there to be seen: else this compares nothing)
            if (what) CHECK(differingPixels(full[0], full[what], most) > W * H / 500);
        }
    full[kDecal | kPattern | kRecord].writePpm(outPrefix + "_lean_all.ppm");

    // ---- in a game: made in the background once a view has gone without for a while; the frame a decal appears in shows it
    if (device.caps().backgroundPipelines) {
        SceneRenderer game;
        CHECK(game.init(device, ME_SHADER_DIR, &error));
        game.setAssetLoader(loader);
        game.setQuality(quality);
        game.ensureTarget(W, H);
        const auto play = [&](int count) {
            for (int f = 0; f < count; ++f) {
                view.time = time += 1.0f / 60.0f;
                app.beginUi();
                app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { game.render(cmd, frameIndex, view, items); });
            }
        };
        const auto see = [&] {
            Image image = readback(device, game.colorImage(), W, H);
            device.waitIdle();
            return image;
        };
        set(kDecal);
        play(2);  // (the decal's maps are made)
        const uint64_t loading = device.pipelineStats().created;
        set(kNone);
        play(40);
        CHECK(device.pipelineStats().created == loading);  // none while the game loads: its loading screen would wait for them
        const Image plain = see();
        device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
        const rhi::PipelineStats begin = device.pipelineStats();
        for (int i = 0; i < 20; ++i) {
            play(2);
            device.waitPipelines();
        }
        const rhi::PipelineStats after = device.pipelineStats();
        std::printf("  while playing: %llu lean pipelines, %llu that a frame made or waited for\n", static_cast<unsigned long long>(after.created - begin.created),
                    static_cast<unsigned long long>(after.duringGameplay - begin.duringGameplay));
        CHECK(after.created > begin.created && after.duringGameplay == begin.duringGameplay && after.waits == begin.waits);
        int most = 0;
        uint32_t off = differingPixels(plain, see(), most);
        std::printf("  with them: %u pixels differ, by at most %d\n", off, most);
        CHECK(most <= 3 || off < W * H / 200);
        set(kDecal);
        play(1);
        const Image decal = see();
        CHECK(device.pipelineStats().created == after.created);  // the full ones are there
        CHECK(differingPixels(plain, decal, most) > W * H / 500 && most > 40);
        set(kNone);
        play(1);
        off = differingPixels(plain, see(), most);
        CHECK(most <= 3 || off < W * H / 200);
        CHECK(device.pipelineStats().created == after.created);
        device.setPipelinePhase(rhi::PipelinePhase::Loading);
        device.waitIdle();
        game.shutdown();
    }
    lean.setMode(g_lean ? LeanPipelines::Mode::Always : LeanPipelines::Mode::Auto);
    app.setOffscreen(false);
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setAssetLoader({});
    scene.setQuality(before);
}
