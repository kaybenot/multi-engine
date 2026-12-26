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
                    CHECK(scene.lastOcclusionCulled() == (t == 1));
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
        CHECK(fewestHidden > 100 && mostHidden < items.size());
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

// Auto counts triangles too: a few very detailed objects are worth the test, a few plain ones are not.
void testOcclusionAuto(AppWindow& app, SceneRenderer& scene) {
    const MeshHandle detailed = scene.addMesh(makeSphereMesh(0.5f, 200, 100));  // about 40,000 triangles
    scene.setGpuCulling(GpuWork::On);
    scene.setOcclusionCulling(GpuWork::Auto);
    SceneView view;
    view.cameraPosition = {0, 2, 12};
    view.view = lookAt(view.cameraPosition, {0, 1, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.projection = perspective(view.fovY, 1.0f, view.nearPlane, view.farPlane);
    view.drawGrid = false;
    for (const bool many : {false, true}) {
        std::vector<DrawItem> items;
        for (int i = 0; i < 30; ++i) {
            items.push_back(box({static_cast<float>(i % 6) - 2.5f, 0, -static_cast<float>(i / 6)}, {0.8f, 0.8f, 0.8f}, 0.7f, 0.7f, 0.7f));
            if (many) items.back().mesh = detailed;
        }
        windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
            scene.ensureTarget(128, 128);
            scene.render(cmd, frameIndex, view, items);
        });
        CHECK(scene.lastOcclusionCulled() == many);
    }
    scene.setGpuCulling(GpuWork::Auto);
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

// The sun's shadows without the casters the sun cannot see: a yard of boxes and balls under a roof, which opens in the
// middle, while the camera walks and the sun moves. The same frames are drawn with and without the test, one after the
// other: the shadow maps belong to one target at a time (kept cascades would be drawn again all the time).
void testShadowCasterOcclusion(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("occlusion culling of shadow casters\n");
    const uint32_t W = 500, H = 270;
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {120, 0.1f, 120}, 0.7f, 0.7f, 0.7f)};
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 12, 8));
    for (int i = 0; i < 4; ++i) items.push_back(box({-15.0f + 10.0f * static_cast<float>(i), 3.5f, -8}, {9.7f, 0.2f, 18}, 0.8f, 0.6f, 0.5f));  // light falls through the gaps
    const size_t openRoof = 1 + 1;
    for (int z = 0; z < 24; ++z)
        for (int x = 0; x < 50; ++x) {
            DrawItem item = box({(static_cast<float>(x) - 24.5f) * 0.9f, 0, 2.0f - static_cast<float>(z) * 0.9f}, {0.5f, 0.6f + 0.1f * static_cast<float>((x * 5 + z * 3) % 7), 0.5f},
                                0.2f + 0.015f * static_cast<float>(x), 0.9f - 0.03f * static_cast<float>(z), 0.3f + 0.1f * static_cast<float>((x + z) % 7));
            if ((x + z) % 3 == 0) item.mesh = sphere;
            items.push_back(item);
        }
    scene.setGpuCulling(GpuWork::On);
    scene.setOcclusionCulling(GpuWork::On);

    struct Case {
        const char* name;
        CascadeUpdate update;
        ShadowPrecision precision;
        uint32_t cascades, resolution;
        bool fit;
    };
    const Case cases[] = {
        {"every_frame", CascadeUpdate::EveryFrame, ShadowPrecision::Depth32, 4, 1024, false},
        {"staggered", CascadeUpdate::Staggered, ShadowPrecision::Depth32, 4, 1024, true},
        {"depth16", CascadeUpdate::EveryFrame, ShadowPrecision::Depth16, 3, 1024, false},
        {"one_cascade", CascadeUpdate::EveryFrame, ShadowPrecision::Depth32, 1, 1000, false},  // (no power of two)
    };
    // (the staggered cascades take turns of three, except where all are drawn, the first frame and the sun's jump: with a
    // multiple of three left, every run starts with the same one)
    constexpr int kFrames = 14;
    for (const Case& c : cases) {
        QualityLevel quality;
        quality.antiAliasing = AntiAliasing::None;
        scene.setQuality(quality);
        ShadowSettings shadows;
        shadows.cascadeUpdate = c.update;
        shadows.precision = c.precision;
        shadows.cascadeCount = c.cascades;
        shadows.cascadeResolution = c.resolution;
        shadows.fitToDepth = c.fit;
        shadows.distance = 60.0f;
        scene.setShadowSettings(shadows);
        std::vector<Image> pictures[3];  // without the test, with it, and without any shadows
        uint32_t fewestHidden = UINT32_MAX, mostHidden = 0;
        for (int run = 0; run < 3; ++run) {
            scene.setCasterOcclusionCulling(run == 1);
            const SceneRenderer::TargetHandle target = scene.createTarget();
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            for (int f = 0; f < kFrames; ++f) {
                SceneView view;
                const float x = -1.0f + 0.35f * static_cast<float>(f);
                view.cameraPosition = {x, 6.0f, 14};
                view.view = lookAt(view.cameraPosition, {x + (f >= 9 ? 2.0f : 0.0f), 1.0f, -2}, {0, 1, 0});
                view.fovY = 1.0472f;
                view.nearPlane = 0.1f;
                view.farPlane = 200.0f;
                view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
                view.drawGrid = false;
                view.lighting.sunIntensity = 60000.0f;
                view.lighting.ambientIntensity = 20000.0f;
                view.lighting.sunCastShadows = run != 2;
                // a slow sun, and a jump (every cascade is drawn anew then)
                const float sun = 0.005f * static_cast<float>(f) + (f >= 11 ? 0.5f : 0.0f);
                view.lighting.sunDirection = normalize(Vec3{0.3f + sun, 1.0f, 0.25f});
                view.time = static_cast<float>(f) / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                view.cut = f == 0;
                std::vector<DrawItem> frameItems = items;
                if (f >= 5) frameItems.erase(frameItems.begin() + openRoof);  // the light falls on what is under it at once
                if (f >= 7) frameItems[frameItems.size() / 2].instance.position[1] += 6.0f;  // one flies above the roof
                windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, frameItems); });
                CHECK(scene.lastCastersOcclusionCulled() == (run == 1));
                if (run != 1) CHECK(scene.stats().occludedCasters == 0);
                else if (f >= 3) {
                    fewestHidden = std::min(fewestHidden, scene.stats().occludedCasters);
                    mostHidden = std::max(mostHidden, scene.stats().occludedCasters);
                }
                pictures[run].push_back(readback(app.device(), scene.colorImage(), W, H));
            }
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
        }
        uint32_t worst = 0, fewestShadowed = UINT32_MAX;
        for (int f = 0; f < kFrames; ++f) {
            int maxDiff = 0;
            const uint32_t off = differingPixels(pictures[0][f], pictures[1][f], maxDiff);
            fewestShadowed = std::min(fewestShadowed, differingPixels(pictures[0][f], pictures[2][f], maxDiff));
            if (off > 0 && off >= worst) {
                std::printf("  %s, frame %d: %u pixels differ\n", c.name, f, off);
                pictures[0][f].writePpm(outPrefix + "_casters_" + c.name + "_off.ppm");
                pictures[1][f].writePpm(outPrefix + "_casters_" + c.name + "_on.ppm");
            }
            worst = std::max(worst, off);
        }
        pictures[1][6].writePpm(outPrefix + "_casters_" + c.name + ".ppm");
        std::printf("  %-12s %u pixels differ at most, %u-%u casters hidden (all cascades), %u pixels in shadow at least\n", c.name, worst, fewestHidden, mostHidden,
                    fewestShadowed);
        CHECK(worst == 0);
        CHECK(fewestHidden > 50);
        CHECK(fewestShadowed > W * H / 50);
    }
    scene.setCasterOcclusionCulling(true);
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}

// The shadows of lamps without the casters a lamp cannot see: two halls full of boxes, each with a wall through it, lamps on
// one side of the walls. Something moves in every frame, so tiles are drawn again; a lamp is carried around, a wall opens, a box
// rises over a wall. Every run draws the same frames: without the test, with it, and without any shadows.
void testTileOcclusion(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("occlusion culling of what lamps cannot see\n");
    const uint32_t W = 500, H = 270;
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 12, 8));
    scene.setGpuCulling(GpuWork::On);
    scene.setOcclusionCulling(GpuWork::On);
    struct Case {
        const char* name;
        ShadowPrecision precision;
        uint32_t atlas;
        bool cache;
        float offset;  // where the scene is: far from the origin the vertices' own rounding is larger
        int objects;   // more of them far away: the tiles then go in several chunks
    };
    const Case cases[] = {
        {"depth32", ShadowPrecision::Depth32, 2048, true, 0.0f, 0},
        {"depth16", ShadowPrecision::Depth16, 1024, true, 0.0f, 0},
        {"far", ShadowPrecision::Depth32, 4096, true, 900.0f, 0},
        {"no_cache", ShadowPrecision::Depth32, 2048, false, 0.0f, 0},
        {"chunks", ShadowPrecision::Depth32, 2048, false, 0.0f, 30000},
    };
    constexpr int kFrames = 12;
    for (const Case& c : cases) {
        const float ox = c.offset, oz = -0.7f * c.offset;
        std::vector<DrawItem> items = {box({ox, -0.1f, oz}, {300, 0.1f, 300}, 0.7f, 0.7f, 0.7f)};
        const size_t openWall = items.size();
        for (int hall = 0; hall < 2; ++hall) {
            const float x = ox + (hall == 0 ? -9.0f : 9.0f);
            items.push_back(box({x, 0, oz - 1.0f}, {16, 3.2f, 0.3f}, 0.8f, 0.6f, 0.5f));
            items.push_back(box({x, 0, oz - 0.95f}, {4, 1.5f, 0.2f}, 0.4f, 0.6f, 0.9f));  // a panel exactly in the wall's front side
            for (int z = 0; z < 16; ++z)
                for (int k = 0; k < 24; ++k) {
                    DrawItem item = box({x + (static_cast<float>(k) - 11.5f) * 0.65f, 0, oz - 1.8f - static_cast<float>(z) * 0.65f},
                                        {0.4f, 0.4f + 0.15f * static_cast<float>((k * 5 + z * 3) % 7), 0.4f}, 0.3f + 0.02f * static_cast<float>(k), 0.8f, 0.5f);
                    if ((k + z) % 3 == 0) item.mesh = sphere;
                    items.push_back(item);
                }
        }
        for (int i = 0; i < 40; ++i)  // and some in front of the walls
            items.push_back(box({ox - 16.0f + 0.8f * static_cast<float>(i), 0, oz + 0.6f + static_cast<float>(i % 4)}, {0.3f, 0.5f + 0.2f * static_cast<float>(i % 3), 0.3f}, 0.9f, 0.7f, 0.3f));
        for (int i = 0; i < c.objects; ++i)
            items.push_back(box({ox + static_cast<float>(i % 120) - 60.0f, 0, oz - 40.0f - static_cast<float>(i / 120)}, {0.5f, 0.5f, 0.5f}, 0.5f, 0.5f, 0.5f));
        const size_t walker = items.size();
        items.push_back(box({0, 0, 0}, {0.5f, 1.8f, 0.5f}, 0.9f, 0.4f, 0.3f));
        QualityLevel quality;
        quality.antiAliasing = AntiAliasing::None;
        scene.setQuality(quality);
        ShadowSettings shadows;
        shadows.precision = c.precision;
        shadows.atlasSize = c.atlas;
        shadows.cacheLocalShadows = c.cache;
        scene.setShadowSettings(shadows);
        std::vector<Image> pictures[3];
        uint32_t fewestHidden = UINT32_MAX, mostHidden = 0, tiles = 0;
        for (int run = 0; run < 3; ++run) {
            scene.setCasterOcclusionCulling(run == 1);
            const SceneRenderer::TargetHandle target = scene.createTarget();
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            for (int f = 0; f < kFrames; ++f) {
                SceneView view;
                view.cameraPosition = {ox - 2.0f + 0.3f * static_cast<float>(f), 11, oz + 11};
                view.view = lookAt(view.cameraPosition, {ox, 0, oz - 3}, {0, 1, 0});
                view.fovY = 1.0472f;
                view.nearPlane = 0.1f;
                view.farPlane = 200.0f;
                view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
                view.drawGrid = false;
                view.lighting.sunIntensity = 0.0f;
                view.lighting.ambientIntensity = 2000.0f;
                constexpr float kLumens = 4.0f * 3.14159265f * 100000.0f;
                for (int i = 0; i < 4; ++i) {
                    SceneLight l;
                    l.id = 700 + static_cast<uint64_t>(i);
                    l.type = i == 3 ? LightType::Spot : LightType::Point;
                    l.position = {ox - 9.0f + 6.0f * static_cast<float>(i), 2.2f, oz + 2.0f};
                    if (i == 1) l.position.x += 0.25f * static_cast<float>(f);  // carried
                    l.direction = normalize(Vec3{0, -0.35f, -1});
                    l.intensity = 0.7f * kLumens;
                    l.range = 14.0f;
                    l.castShadows = run != 2;
                    view.lighting.lights.push_back(l);
                }
                view.time = static_cast<float>(f) / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                view.cut = f == 0;
                std::vector<DrawItem> frameItems = items;
                frameItems[walker].instance.position[0] = ox - 14.0f + 2.4f * static_cast<float>(f);  // past every lamp
                frameItems[walker].instance.position[2] = oz + 0.4f;
                if (f >= 8) frameItems[openWall + 40].instance.position[1] += 2.8f;             // above the wall
                if (f >= 6) frameItems.erase(frameItems.begin() + static_cast<std::ptrdiff_t>(openWall));  // the light falls on what was behind it at once
                windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, frameItems); });
                if (run != 2) CHECK(scene.lastTilesOcclusionCulled() == (run == 1));
                if (run != 1) CHECK(scene.stats().occludedCasters == 0);
                else {
                    tiles = std::max(tiles, scene.stats().shadowViews);
                    if (f >= 4) {
                        fewestHidden = std::min(fewestHidden, scene.stats().occludedCasters);
                        mostHidden = std::max(mostHidden, scene.stats().occludedCasters);
                    }
                }
                pictures[run].push_back(readback(app.device(), scene.colorImage(), W, H));
            }
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
        }
        uint32_t worst = 0, fewestShadowed = UINT32_MAX;
        for (int f = 0; f < kFrames; ++f) {
            int maxDiff = 0;
            const uint32_t off = differingPixels(pictures[0][f], pictures[1][f], maxDiff);
            fewestShadowed = std::min(fewestShadowed, differingPixels(pictures[0][f], pictures[2][f], maxDiff));
            if (off > 0 && off >= worst) {
                std::printf("  %s, frame %d: %u pixels differ\n", c.name, f, off);
                pictures[0][f].writePpm(outPrefix + "_tiles_" + c.name + "_off.ppm");
                pictures[1][f].writePpm(outPrefix + "_tiles_" + c.name + "_on.ppm");
            }
            worst = std::max(worst, off);
        }
        pictures[1][7].writePpm(outPrefix + "_tiles_" + c.name + ".ppm");
        std::printf("  %-12s %u pixels differ at most, %u tiles, %u-%u casters hidden (all tiles), %u pixels in shadow at least\n", c.name, worst, tiles, fewestHidden,
                    mostHidden, fewestShadowed);
        CHECK(worst == 0);
        CHECK(fewestHidden > 50 && mostHidden < 20 * items.size());
        CHECK(fewestShadowed > W * H / 50);
    }
    scene.setCasterOcclusionCulling(true);
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}

// Patches of a terrain behind its hills and behind a wall: the picture of drawing all of them, whatever the camera does.
void testTerrainOcclusion(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("occlusion culling of terrain patches\n");
    namespace fs = std::filesystem;
    constexpr uint32_t kSamples = 513;
    constexpr float kSize = 1024.0f;
    const uint32_t W = 500, H = 270;
    const fs::path root = fs::temp_directory_path() / ("me_terrain_occlusion_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    AssetDatabase* before = activeAssets();
    setActiveAssets(&assets);
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerTerrainComponents(reg);
    reg.finalize();
    World world(reg);
    auto ground = [](float x, float z) { return 45.0f * std::sin(x * 0.021f) * std::cos(z * 0.027f) + 6.0f * std::sin(x * 0.07f + z * 0.05f); };
    CHECK(TerrainMaterial::defaultMaterial().save(root / "Assets" / "ground.terrainmat", &error));
    const uint64_t material = assets.ensure(root / "Assets" / "ground.terrainmat");
    for (int tile = 0; tile < 2; ++tile) {  // (a batch per terrain and kind of patch)
        const float ox = -512.0f, oz = -static_cast<float>(tile + 1) * kSize + 200.0f;
        TerrainData data;
        data.create(kSamples, kSize, 0.0f);
        for (uint32_t z = 0; z < kSamples; ++z)
            for (uint32_t x = 0; x < kSamples; ++x)
                data.baseHeights()[z * kSamples + x] = ground(ox + static_cast<float>(x) * data.cellSize(), oz + static_cast<float>(z) * data.cellSize());
        data.copyBaseToFinal({0, 0, static_cast<int>(kSamples), static_cast<int>(kSamples)});
        data.finalChangedAll();
        const fs::path file = root / "Assets" / ("t" + std::to_string(tile) + ".terrain");
        CHECK(data.save(file, &error));
        const EntityId e = world.create();
        world.add<Transform>(e)->position = {ox, 0, oz};
        Terrain* t = world.add<Terrain>(e);
        *t = Terrain{};
        t->data = assets.ensure(file);
        t->material = material;
        t->detail = 4.0f;
    }
    SceneLighting lighting;
    lighting.sunIntensity = 60000.0f;
    lighting.ambientIntensity = 20000.0f;
    if (const ExtensionType* type = RendererExtensionRegistry::instance().find("me.terrain")) type->collect(world, nullptr, lighting, lighting.extensions[type->id]);
    CHECK(lighting.extensions.count("me.terrain") == 1);

    struct Case {
        const char* name;
        AntiAliasing aa;
        bool prepass;
        RenderPath path;
        bool objects;  // false: a terrain with nothing on it
        GpuWork gpuCulling;
    };
    const Case cases[] = {
        {"forward", AntiAliasing::None, false, RenderPath::ClusteredForward, true, GpuWork::On},
        {"alone", AntiAliasing::None, false, RenderPath::ClusteredForward, false, GpuWork::Auto},
        {"few_objects", AntiAliasing::None, true, RenderPath::ClusteredForward, true, GpuWork::Auto},  // (the objects are culled on the CPU)
        {"prepass", AntiAliasing::None, true, RenderPath::ClusteredForward, true, GpuWork::On},
        {"msaa", AntiAliasing::MSAA4, false, RenderPath::ClusteredForward, true, GpuWork::On},
        {"msaa_prepass", AntiAliasing::MSAA4, true, RenderPath::ClusteredForward, true, GpuWork::On},
        {"deferred", AntiAliasing::None, false, RenderPath::Deferred, true, GpuWork::On},
        {"deferred_prepass", AntiAliasing::None, true, RenderPath::Deferred, true, GpuWork::On},
        {"deferred_msaa", AntiAliasing::MSAA4, false, RenderPath::Deferred, true, GpuWork::On},
    };
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    for (const Case& c : cases) {
        QualityLevel quality;
        quality.antiAliasing = c.aa;
        scene.setQuality(quality);
        scene.setRenderPath(c.path);
        scene.setGpuCulling(c.gpuCulling);
        const SceneRenderer::TargetHandle targets[2] = {scene.createTarget(), scene.createTarget()};
        uint32_t worst = 0, fewestHidden = UINT32_MAX, mostHidden = 0, patches = 0;
        constexpr int kFrames = 10;
        for (int f = 0; f < kFrames; ++f) {
            SceneView view;
            const float x = -75.0f + 3.0f * static_cast<float>(f) + (f >= 7 ? 90.0f : 0.0f);  // in a valley, a hill in front
            view.cameraPosition = {x, ground(x, 0) + 3.0f, 0};
            view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{f >= 5 ? 4.0f : 0.0f, 0.4f, -10}, {0, 1, 0});
            view.fovY = 1.0472f;
            view.nearPlane = 0.1f;
            view.farPlane = 3000.0f;
            view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
            view.drawGrid = false;
            view.lighting = lighting;
            view.environment.ambientOcclusion.intensity = c.prepass ? 1.0f : 0.0f;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            view.cut = f == 0;
            std::vector<DrawItem> items;
            if (c.objects) {
                for (int i = 0; i < 60; ++i) {
                    const float bx = static_cast<float>(i % 10) * 12.0f - 130.0f, bz = -20.0f - static_cast<float>(i / 10) * 40.0f;
                    items.push_back(box({bx, ground(bx, bz), bz}, {2, 4, 2}, 0.8f, 0.4f, 0.3f));
                }
                if (f < 4) items.push_back(box({x, ground(x, 0) - 4, -8}, {9, 16, 0.5f}, 0.8f, 0.8f, 0.7f));  // a wall across much of the view, gone at once
            }
            Image pictures[2];
            windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
                for (int t = 0; t < 2; ++t) {
                    scene.setTarget(targets[t]);
                    scene.ensureTarget(W, H);
                    scene.setOcclusionCulling(t == 0 ? GpuWork::Off : GpuWork::On);
                    scene.render(cmd, frameIndex, view, items);
                    if (f > 0) CHECK(scene.lastOcclusionCulled() == (t == 1));  // (whether there are patches is known from the frame before)
                    if (t == 0) CHECK(scene.stats().occludedParts == 0);
                }
            });
            patches = std::max(patches, scene.stats().terrainPatches);
            if (f >= 4) {
                fewestHidden = std::min(fewestHidden, scene.stats().occludedParts);
                mostHidden = std::max(mostHidden, scene.stats().occludedParts);
            }
            for (int t = 0; t < 2; ++t) {
                scene.setTarget(targets[t]);
                pictures[t] = readback(app.device(), scene.colorImage(), W, H);
            }
            int maxDiff = 0;
            const uint32_t off = differingPixels(pictures[0], pictures[1], maxDiff);
            if (off > 0) {
                std::printf("  %s, frame %d: %u pixels differ (max %d)\n", c.name, f, off, maxDiff);
                pictures[0].writePpm(outPrefix + "_patches_" + c.name + "_off.ppm");
                pictures[1].writePpm(outPrefix + "_patches_" + c.name + "_on.ppm");
            } else if (f == 5) pictures[1].writePpm(outPrefix + "_patches_" + c.name + ".ppm");
            worst = std::max(worst, off);
        }
        std::printf("  %-16s %u pixels differ at most, %u-%u of at most %u patches hidden\n", c.name, worst, fewestHidden, mostHidden, patches);
        CHECK(worst == 0);
        // (the deferred path draws terrains after its G-buffer: without a prepass only the objects hide patches)
        const bool hills = c.path != RenderPath::Deferred || (c.prepass && scene.quality().ambientOcclusion);
        CHECK(mostHidden > (hills ? 15u : 2u) && mostHidden < patches);
        app.device().waitIdle();
        scene.setTarget(0);
        for (const SceneRenderer::TargetHandle t : targets) scene.destroyTarget(t);
    }
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
    TerrainStore::instance().clear();
    AssetManager::instance().waitIdle();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    setActiveAssets(before);
    std::error_code ec;
    fs::remove_all(root, ec);
}
