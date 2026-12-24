// Occlusion culling and local light shadows culled on the GPU (docs/design/gpu-driven.md): both must draw the picture of
// the CPU path, whatever the camera and the objects do from one frame to the next. Included by RenderTests.cpp, inside its
// anonymous namespace.

// Frames through the window's loop, so that the frames in flight and what is read back from them work as in a game.
void windowFrame(AppWindow& app, const std::function<void(rhi::CommandList&, uint32_t)>& draw) {
    app.pollEvents({});
    app.beginUi();
    app.endFrame(draw);
}

// A street between house walls, with a yard full of boxes behind them; the camera walks along it and turns, and a wall
// opens in the middle. Every frame is drawn twice, with and without occlusion culling, into targets of their own.
void testOcclusionCulling(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("occlusion culling\n");
    const uint32_t W = 500, H = 270;  // (not a power of two, and no multiple of the pyramid's groups)
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {120, 0.1f, 120}, 0.7f, 0.7f, 0.7f)};
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 12, 8));
    for (int i = 0; i < 9; ++i) items.push_back(box({-16.0f + 4.0f * static_cast<float>(i), 0, 0}, {3.6f, 4, 0.4f}, 0.8f, 0.6f, 0.5f));  // gaps between them
    const size_t openWall = 4;  // (items[5]: right in front of the camera)
    for (int z = 0; z < 30; ++z)
        for (int x = 0; x < 40; ++x) {
            DrawItem item = box({(static_cast<float>(x) - 19.5f) * 0.9f, 0, -2.0f - static_cast<float>(z) * 0.9f}, {0.5f, 0.6f + 0.1f * static_cast<float>((x * 5 + z * 3) % 7), 0.5f},
                                0.2f + 0.02f * static_cast<float>(x), 0.9f - 0.025f * static_cast<float>(z), 0.3f + 0.1f * static_cast<float>((x + z) % 7));
            if ((x + z) % 3 == 0) item.mesh = sphere;
            items.push_back(item);
        }
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    scene.setGpuCulling(GpuWork::On);
    const bool possible = app.device().caps().indirectFirstInstance;

    struct Case {
        const char* name;
        AntiAliasing aa;
        bool prepass;  // screen-space effects need the depth first
        RenderPath path;
    };
    const Case cases[] = {
        {"forward", AntiAliasing::None, false, RenderPath::ClusteredForward},   {"prepass", AntiAliasing::None, true, RenderPath::ClusteredForward},
        {"taa", AntiAliasing::TAA, true, RenderPath::ClusteredForward},         {"msaa", AntiAliasing::MSAA4, false, RenderPath::ClusteredForward},
        {"msaa_prepass", AntiAliasing::MSAA4, true, RenderPath::ClusteredForward}, {"deferred", AntiAliasing::None, false, RenderPath::Deferred},
        {"deferred_prepass", AntiAliasing::None, true, RenderPath::Deferred},   {"deferred_msaa", AntiAliasing::MSAA4, false, RenderPath::Deferred},
        {"deferred_msaa_prepass", AntiAliasing::MSAA4, true, RenderPath::Deferred},
    };
    for (const Case& c : cases) {
        QualityLevel quality;
        quality.antiAliasing = c.aa;
        scene.setQuality(quality);
        scene.setRenderPath(c.path);
        const SceneRenderer::TargetHandle targets[2] = {scene.createTarget(), scene.createTarget()};
        uint32_t worst = 0, fewestHidden = UINT32_MAX, mostHidden = 0;
        int worstDiff = 0;
        constexpr int kFrames = 12;
        for (int f = 0; f < kFrames; ++f) {
            SceneView view;
            // one step sideways a frame, a turn in the middle, and a jump that no camera cut announces
            const float x = -1.0f + 0.35f * static_cast<float>(f) + (f >= 9 ? 9.0f : 0.0f);
            view.cameraPosition = {x, 1.7f, 6};
            view.view = lookAt(view.cameraPosition, {x + (f >= 6 ? 2.0f : 0.0f), 1.5f, 0}, {0, 1, 0});
            view.fovY = 1.0472f;
            view.nearPlane = 0.1f;
            view.farPlane = 200.0f;
            view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
            view.drawGrid = false;
            view.lighting.sunIntensity = 60000.0f;
            view.lighting.ambientIntensity = 20000.0f;
            view.environment.ambientOcclusion.intensity = c.prepass ? 1.0f : 0.0f;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            view.cut = f == 0;
            std::vector<DrawItem> frameItems = items;
            if (f >= 4) frameItems.erase(frameItems.begin() + 1 + openWall);  // everything behind it shows at once
            Image pictures[2];
            windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
                for (int t = 0; t < 2; ++t) {
                    scene.setTarget(targets[t]);
                    scene.ensureTarget(W, H);
                    scene.setOcclusionCulling(t == 0 ? GpuWork::Off : GpuWork::On);
                    scene.render(cmd, frameIndex, view, frameItems);
                    CHECK(scene.lastOcclusionCulled() == (t == 1 && possible));
                    if (t == 0) CHECK(scene.stats().occluded == 0);
                }
            });
            if (f >= 4) {  // (read back from the frames in flight before)
                fewestHidden = std::min(fewestHidden, scene.stats().occluded);
                mostHidden = std::max(mostHidden, scene.stats().occluded);
            }
            for (int t = 0; t < 2; ++t) {
                scene.setTarget(targets[t]);
                pictures[t] = readback(app.device(), scene.colorImage(), W, H);
            }
            int maxDiff = 0;
            const uint32_t off = differingPixels(pictures[0], pictures[1], maxDiff);
            if (off > 0) {
                std::printf("  %s, frame %d: %u pixels differ (max %d)\n", c.name, f, off, maxDiff);
                pictures[0].writePpm(outPrefix + "_occlusion_" + c.name + "_off.ppm");
                pictures[1].writePpm(outPrefix + "_occlusion_" + c.name + "_on.ppm");
            } else if (f == 3) pictures[1].writePpm(outPrefix + "_occlusion_" + c.name + ".ppm");
            worst = std::max(worst, off);
            worstDiff = std::max(worstDiff, maxDiff);
        }
        std::printf("  %-16s %u pixels differ at most (max %d), %u-%u of %zu objects hidden\n", c.name, worst, worstDiff, fewestHidden, mostHidden, items.size());
        CHECK(worst < W * H / 5000);  // (surfaces that meet at the same depth may come out in another order)
        if (possible) CHECK(fewestHidden > 100 && mostHidden < items.size());
        app.device().waitIdle();
        scene.setTarget(0);
        for (const SceneRenderer::TargetHandle t : targets) scene.destroyTarget(t);
    }
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}

// Lamps with shadows over many boxes: their tiles culled on the GPU look like those culled on the CPU, and a kept tile is
// drawn again exactly when a caster in it came, went or changed.
void testLocalLightShadows(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("local light shadows\n");
    const uint32_t W = 480, H = 270;
    QualityLevel still;
    still.antiAliasing = AntiAliasing::None;  // the same scene, the same picture
    scene.setQuality(still);
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 9, 16};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 2000.0f;
    constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
    for (int i = 0; i < 6; ++i) {
        SceneLight l;
        l.id = 500 + static_cast<uint64_t>(i);
        l.type = i % 2 == 0 ? LightType::Point : LightType::Spot;
        l.position = {-10.0f + 4.0f * static_cast<float>(i), 2.4f, i % 3 == 0 ? 2.0f : -2.0f};
        l.direction = normalize(Vec3{0.3f, -1, 0.2f});
        l.intensity = 0.6f * kLumens;
        l.range = 7.0f;
        l.castShadows = true;
        view.lighting.lights.push_back(l);
    }
    // enough objects that the tiles do not fit in one go (16 MB of culling results): most of them far from the lamps
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 10, 6));
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {300, 0.1f, 300}, 0.8f, 0.8f, 0.8f)};
    for (int i = 0; i < 16000; ++i) {
        const bool near = i < 400;
        const float x = near ? (static_cast<float>(i % 25) - 12.0f) : static_cast<float>(i % 125) * 1.5f - 93.0f;
        const float z = near ? (static_cast<float>(i / 25) - 8.0f) : -30.0f - static_cast<float>(i / 125) * 1.0f;
        DrawItem item = box({x, 0, z}, {0.4f, 0.5f + 0.2f * static_cast<float>(i % 4), 0.4f}, 0.8f, 0.6f, 0.4f);
        if (i % 3 == 0) item.mesh = sphere;
        item.castShadows = i % 7 != 0;
        item.entity = static_cast<uint32_t>(i + 1);
        items.push_back(item);
    }
    auto frame = [&](const std::vector<DrawItem>& draw, GpuWork culling, bool cache) {
        ShadowSettings shadows;
        shadows.cacheLocalShadows = cache;
        scene.setShadowSettings(shadows);
        scene.setGpuCulling(culling);
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, draw); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    frame(items, GpuWork::Off, false);  // (the target's first frame)
    const Image cpu = frame(items, GpuWork::Off, false);
    const RenderStats onCpu = scene.stats();
    const Image gpu = frame(items, GpuWork::On, false);
    const RenderStats onGpu = scene.stats();
    int maxDiff = 0;
    const uint32_t off = differingPixels(cpu, gpu, maxDiff);
    cpu.writePpm(outPrefix + "_lamps_cpu.ppm");
    gpu.writePpm(outPrefix + "_lamps_gpu.ppm");
    std::printf("  %u tiles, CPU and GPU culling: %u pixels differ (max %d), %u and %u draw calls\n", onGpu.shadowViews, off, maxDiff, onCpu.shadowDrawCalls,
                onGpu.shadowDrawCalls);
    CHECK(onCpu.shadowViews > 12 && onGpu.shadowViews == onCpu.shadowViews);
    CHECK(off < W * H / 5000);
    std::vector<DrawItem> noCasters = items;
    for (DrawItem& i : noCasters) i.castShadows = false;
    int shadowDiff = 0;
    CHECK(differingPixels(cpu, frame(noCasters, GpuWork::On, false), shadowDiff) > W * H / 100);  // (there are shadows to compare)

    for (const GpuWork culling : {GpuWork::Off, GpuWork::On}) {
        const char* where = culling == GpuWork::On ? "GPU" : "CPU";
        std::vector<DrawItem> now = items;
        // how many tiles a frame draws again; what it shows is what drawing every tile would
        auto redrawn = [&](const char* what) {
            const Image kept = frame(now, culling, true);
            const RenderStats s = scene.stats();
            CHECK(s.shadowViews + s.shadowViewsCached == onCpu.shadowViews);
            int d = 0;
            frame(now, culling, true);
            CHECK(scene.stats().shadowViews == 0);  // nothing changed since
            const uint32_t wrong = differingPixels(kept, frame(now, culling, false), d);
            CHECK(wrong < W * H / 5000);
            frame(now, culling, true);
            std::printf("  %s, %s: %u of %u tiles drawn again, %u pixels wrong\n", where, what, s.shadowViews, onCpu.shadowViews, wrong);
            return s.shadowViews;
        };
        redrawn("first");
        now[1 + 206].instance.position[0] += 0.3f;  // next to a lamp in the middle
        const uint32_t moved = redrawn("one box moved");
        CHECK(moved > 0 && moved < onCpu.shadowViews);
        now[1 + 9000].instance.position[0] += 0.3f;  // far from every lamp
        CHECK(redrawn("a far box moved") == 0);
        now.erase(now.begin() + 1 + 206);
        CHECK(redrawn("one box gone") > 0);
        now.insert(now.begin() + 1 + 206, items[1 + 206]);
        CHECK(redrawn("one box back") > 0);
        std::rotate(now.begin() + 1, now.begin() + 1 + 5000, now.end());  // another order, the same scene
        CHECK(redrawn("another order") == 0);
    }
    scene.setGpuCulling(GpuWork::Auto);
    scene.setShadowSettings(ShadowSettings{});
    scene.setQuality(QualityLevel{});
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
}

// Many surfaces at exactly the same depth, where only the order of drawing decides which one shows: culling on the GPU keeps
// the CPU's order (of the draws of a call, and of the instances of a draw), so the picture is the CPU's in every frame.
void testCullingOrder(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("order of what the GPU culled\n");
    const uint32_t W = 480, H = 270;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    SceneView view;
    view.cameraPosition = {0, 12, 20};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    // every place has six boxes of other colors: instances of one draw, and the cube's parts, each part a draw of its own
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {80, 0.1f, 80}, 0.7f, 0.7f, 0.7f)};
    for (int k = 0; k < 6; ++k)
        for (int i = 0; i < 40 * 30; ++i) {
            DrawItem item = box({(static_cast<float>(i % 40) - 19.5f) * 1.1f, 0, (static_cast<float>(i / 40) - 20.0f) * 1.1f}, {0.8f, 0.8f, 0.8f},
                                k % 3 == 0 ? 0.9f : 0.15f, k % 3 == 1 ? 0.9f : 0.15f, k % 2 == 0 ? 0.9f : 0.15f);
            if ((i + k) % 3 != 0) {
                item.firstIndex = static_cast<uint32_t>((i * 5 + k) % 6) * 6;
                item.indexCount = 36 - item.firstIndex;
            }
            items.push_back(item);
        }
    for (const bool prepass : {false, true}) {
        view.environment.ambientOcclusion.intensity = prepass ? 1.0f : 0.0f;
        const SceneRenderer::TargetHandle targets[2] = {scene.createTarget(), scene.createTarget()};
        uint32_t worst = 0;
        for (int f = 0; f < 12; ++f) {
            view.cut = f == 0;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            Image pictures[2];
            windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
                for (int t = 0; t < 2; ++t) {
                    scene.setTarget(targets[t]);
                    scene.ensureTarget(W, H);
                    scene.setGpuCulling(t == 0 ? GpuWork::Off : GpuWork::On);
                    scene.setOcclusionCulling(f % 2 == 0 ? GpuWork::Off : GpuWork::On);
                    scene.render(cmd, frameIndex, view, items);
                }
            });
            for (int t = 0; t < 2; ++t) {
                scene.setTarget(targets[t]);
                pictures[t] = readback(app.device(), scene.colorImage(), W, H);
            }
            int maxDiff = 0;
            worst = std::max(worst, differingPixels(pictures[0], pictures[1], maxDiff));
            if (f == 11) {
                pictures[0].writePpm(outPrefix + "_order_cpu.ppm");
                pictures[1].writePpm(outPrefix + "_order_gpu.ppm");
            }
        }
        std::printf("  %s: %u pixels differ from the CPU at most\n", prepass ? "with a prepass" : "without a prepass", worst);
        CHECK(worst == 0);
        app.device().waitIdle();
        scene.setTarget(0);
        for (const SceneRenderer::TargetHandle t : targets) scene.destroyTarget(t);
    }
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}
