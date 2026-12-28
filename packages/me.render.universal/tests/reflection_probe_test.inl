// Reflection probes (docs/design/reflection-probes.md). On the CPU: files, sizes, what roughness a mip holds, how probes go
// through the light clusters. On the GPU: a closed room whose walls have different colors, seen in a mirror ball and a mirror
// floor: directions, the correction for the room's shape, probes that cover each other, brightness, the three modes, baking, the
// sky. Included by RenderTests.cpp, inside its anonymous namespace.

void testReflectionProbeFiles() {
    std::printf("reflection probe files\n");
    CHECK(reflectionProbeMips(128) == 6 && reflectionProbeMips(16) == 3);
    CHECK(std::abs(reflectionProbeRoughness(4) - 1.0f) < 1e-6f);
    for (uint32_t size = 8; size <= 1024; size *= 2) {
        CHECK(reflectionProbeRoughness(size) < reflectionProbeRoughness(size / 2));
        // (the inverse in me_reflectionprobes.slang)
        const float mipsBeforeLast = -1.2f * std::log2(reflectionProbeRoughness(size));
        CHECK(std::abs(mipsBeforeLast - (std::log2(static_cast<float>(size)) - 2.0f)) < 1e-3f);
    }
    auto make = [](uint32_t resolution) {
        ReflectionProbeAsset a;
        a.resolution = resolution;
        for (uint32_t m = 0; m < reflectionProbeMips(resolution); ++m) {
            const uint32_t size = resolution >> m;
            std::vector<uint16_t> data(ReflectionProbeAsset::mipBytes(size) / 2);
            for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint16_t>(0x3c00 + (i / (size_t{size} * size * 4)));  // about 1, by side
            a.mips.push_back(std::move(data));
        }
        return a;
    };
    const auto dir = std::filesystem::temp_directory_path() / ("me_probe_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const ReflectionProbeAsset a = make(64);
    std::string error;
    CHECK(writeReflectionProbe(dir / "a.reflectionprobe", a, &error));
    ReflectionProbeAsset b;
    CHECK(readReflectionProbe(dir / "a.reflectionprobe", b, &error));
    CHECK(b.resolution == 64 && b.mips == a.mips);
    // a file cut short is an error, not a crash
    std::filesystem::resize_file(dir / "a.reflectionprobe", std::filesystem::file_size(dir / "a.reflectionprobe") / 2);
    CHECK(!readReflectionProbe(dir / "a.reflectionprobe", b, &error) && !error.empty());
    CHECK(!readReflectionProbe(dir / "none.reflectionprobe", b, &error));
    std::filesystem::remove_all(dir);
    // other resolutions: the blurred mips stay as they are
    ReflectionProbeAsset smaller = a, bigger = a;
    resizeReflectionProbe(smaller, 16);
    resizeReflectionProbe(bigger, 128);
    CHECK(smaller.resolution == 16 && smaller.mips.size() == 3 && smaller.mips.back() == a.mips.back() && smaller.mips.front() == a.mips[2]);
    CHECK(bigger.resolution == 128 && bigger.mips.size() == 6 && bigger.mips[1] == a.mips[0]);
    CHECK(bigger.mips[0].size() == ReflectionProbeAsset::mipBytes(128) / 2);
}

void testReflectionProbeClusters() {
    std::printf("reflection probes in the light clusters\n");
    const SceneView view = cameraAt({5, 4, 5}, 0.0f);
    std::vector<SceneLight> lights = makeLights(2, 6);
    SceneLight global;
    global.type = LightType::Directional;
    lights.push_back(global);
    std::vector<GpuLight> probes(2);
    for (size_t i = 0; i < probes.size(); ++i) {
        const Vec3 c = view.cameraPosition;
        probes[i].positionRange[0] = c.x;
        probes[i].positionRange[1] = c.y;
        probes[i].positionRange[2] = c.z;
        probes[i].positionRange[3] = 1e5f;
        probes[i].colorType[0] = static_cast<float>(i);
        probes[i].colorType[3] = kGpuLightProbe;
    }
    ClusteredLights without, with;
    without.build(view, lights, 256);
    with.build(view, lights, 256, false, probes);
    CHECK(with.globalCount() == without.globalCount());
    CHECK(with.lights().size() == without.lights().size() + 2);
    CHECK(with.sources().size() == with.lights().size());
    const uint32_t first = with.globalCount();
    CHECK(with.lights()[first].colorType[3] == kGpuLightProbe && !with.sources()[first]);
    size_t together = 0;
    for (size_t c = 0; c < ClusteredLights::kClusters; ++c) {
        const uint32_t at = with.clusters()[c * 2], count = with.clusters()[c * 2 + 1];
        CHECK(count == without.clusters()[c * 2 + 1] + 2);  // both probes reach everything here
        if (count < 2) continue;
        CHECK(with.indices()[at] == first && with.indices()[at + 1] == first + 1);  // first, in their order
        together += count > 2;
    }
    CHECK(together > 0);
}

void testReflectionProbes(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("reflection probes\n");
    using namespace me::shadergraph;
    auto metal = [&](const char* name, float smoothness) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        Node* f = g.find(g.master(false));
        f->values[2] = {1.0f, 0, 0, 0};
        f->values[3] = {smoothness, 0, 0, 0};
        std::string error;
        const CompiledShader compiled = compileGraph(app.device().caps(), g, std::string("probes_") + name);
        const ShaderHandle sh = compiled.vertexSpirv.empty() ? 0 : scene.createShader(compiled, &error);
        const MaterialHandle m = sh ? scene.createMaterial(sh, MaterialFile{}) : 0;
        if (!m) std::printf("  no material %s: %s\n", name, error.c_str());
        CHECK(m != 0);
        return std::pair{sh, m};
    };
    const auto mirror = metal("mirror", 1.0f), rough = metal("rough", 0.55f);
    const uint32_t W = 480, H = 270;
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.05f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    auto look = [&](Vec3 from, Vec3 to) {
        view.cameraPosition = from;
        view.view = lookAt(from, to, {0, 1, 0});
    };
    constexpr float kLux = 10000.0f;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = kLux;
    for (int c = 0; c < 3; ++c) view.lighting.ambientSky[c] = view.lighting.ambientEquator[c] = view.lighting.ambientGround[c] = 1.0f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 12.0f;
    view.environment.bloom.intensity = 0.0f;

    // a room of 8 x 4 x 6 m around (0, 2, 0): red +X, green -X, blue +Z, grey -Z with a red pillar flat on it, a white ceiling
    const Vec3 half{4, 2, 3};
    std::vector<DrawItem> room;
    room.push_back(box({0, -0.2f, 0}, {9, 0.2f, 7}, 0.5f, 0.5f, 0.5f));
    room.push_back(box({0, 4.0f, 0}, {9, 0.2f, 7}, 0.9f, 0.9f, 0.9f));
    room.push_back(box({4.1f, 0, 0}, {0.2f, 4, 6}, 0.8f, 0.05f, 0.05f));
    room.push_back(box({-4.1f, 0, 0}, {0.2f, 4, 6}, 0.05f, 0.7f, 0.05f));
    room.push_back(box({0, 0, 3.1f}, {8.4f, 4, 0.2f}, 0.05f, 0.05f, 0.8f));
    room.push_back(box({0, 0, -3.1f}, {8.4f, 4, 0.2f}, 0.4f, 0.4f, 0.4f));
    const Vec3 pillar{2.0f, 2.0f, -3.0f};
    room.push_back(box({pillar.x, 0.0f, -2.99f}, {0.8f, 4, 0.04f}, 0.9f, 0.02f, 0.02f));
    SceneReflectionProbe probe;
    probe.id = 500;
    probe.position = Vec3{0, 2, 0};
    probe.size = half * 2.0f;
    probe.captureOffset = {-1.5f, 0.8f, 1.6f};  // (not the middle: the correction has to know it)
    probe.mode = ReflectionProbeMode::OnDemand;

    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 64, 32));
    const Vec3 ballAt{0, 1.5f, 0};
    auto ball = [&](Vec3 p, MaterialHandle m) {
        DrawItem item = box(p, {1, 1, 1}, 0.95f, 0.95f, 0.95f);
        item.mesh = sphere;
        item.material = m;
        return item;
    };
    std::vector<DrawItem> items = room;
    CHECK(app.setOffscreen(true, 64, 64));  // (real frames: the pictures are spread over them)
    items.push_back(ball(ballAt, mirror.second));

    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    quality.reflectionProbeResolution = 128;
    quality.reflectionProbeFaces = 6;
    auto picture = [&](int frames = 4, RenderPath path = RenderPath::ClusteredForward, GpuWork culling = GpuWork::Off) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        scene.setQuality(quality);
        scene.setRenderPath(path);
        scene.setGpuCulling(culling);
        for (int f = 0; f < frames; ++f) {
            view.cut = f == 0;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        }
        Image img = readback(app.device(), scene.colorImage(), W, H);
        CHECK(scene.activeRenderPath() == path);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return img;
    };
    auto at = [&](const Image& img, Vec3 p) {
        float x = 0, y = 0, depth = 0;
        CHECK(projectToScreen(view.viewProj(), p, x, y, depth));
        return img.color(static_cast<int>(x * static_cast<float>(W)), static_cast<int>(y * static_cast<float>(H)));
    };
    using Rgb = std::array<float, 3>;
    auto lum = [](const Rgb& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    auto show = [](const char* what, const Rgb& c) { std::printf("  %s: %.3f %.3f %.3f\n", what, c[0], c[1], c[2]); };
    auto isRed = [](const Rgb& c) { return c[0] > 0.2f && c[0] > 1.8f * c[1] && c[0] > 1.8f * c[2]; };
    auto isGreen = [](const Rgb& c) { return c[1] > 0.2f && c[1] > 1.8f * c[0] && c[1] > 1.8f * c[2]; };
    auto isBlue = [](const Rgb& c) { return c[2] > 0.2f && c[2] > 1.8f * c[0] && c[2] > 1.8f * c[1]; };
    auto mean = [&](const Image& a, const Image& b) {
        double sum = 0;
        for (size_t i = 0; i < a.rgba.size() && i < b.rgba.size(); ++i) sum += std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
        return sum / static_cast<double>(a.rgba.size());
    };
    // the point of the ball whose mirror image from the camera is in direction r
    auto towards = [&](Vec3 r) { return ballAt + normalize(normalize(r) + normalize(view.cameraPosition - ballAt)) * 0.5f; };

    // --- directions: the ball shows every wall where it is
    look({0, 1.6f, 2.6f}, ballAt);
    const Image sky = picture();
    CHECK(scene.reflectionProbeStats().shown == 0);
    view.lighting.reflectionProbes = {probe};
    const Image mirrorBall = picture();
    mirrorBall.writePpm(outPrefix + "_probe_ball.ppm");
    sky.writePpm(outPrefix + "_probe_ball_sky.ppm");
    const auto stats = scene.reflectionProbeStats();
    std::printf("  shown %u, waiting %u, places %u, pictures %llu\n", stats.shown, stats.waiting, stats.slots, static_cast<unsigned long long>(stats.captures));
    CHECK(stats.shown == 1 && stats.waiting == 0 && stats.captures == 2);  // (twice: the second one with reflections in it)
    const Rgb right = at(mirrorBall, towards({1, 0, 0})), left = at(mirrorBall, towards({-1, 0, 0})), front = at(mirrorBall, towards({0.1f, 0.05f, 1})),
              up = at(mirrorBall, towards({0, 1, 0.1f}));
    show("right", right);
    show("left", left);
    show("front", front);
    show("up", up);
    CHECK(isRed(right) && isGreen(left) && isBlue(front));
    CHECK(lum(up) > 0.5f && !isRed(up) && !isGreen(up) && !isBlue(up));
    const Rgb before = at(sky, towards({1, 0, 0}));
    CHECK(!isRed(before));

    // --- the shape of the room: a mirror floor shows the pillar where a real mirror would
    items = room;
    items[0].material = mirror.second;
    look({-1.0f, 1.6f, 2.5f}, {1.0f, 0.2f, -2.0f});
    auto onFloor = [&](Vec3 seen) {  // the point of the floor that mirrors `seen` to the camera
        const Vec3 image{seen.x, -seen.y, seen.z};
        const Vec3 c = view.cameraPosition;
        return c + (image - c) * (c.y / (c.y + seen.y));
    };
    const Image corrected = picture();
    corrected.writePpm(outPrefix + "_probe_floor.ppm");
    view.lighting.reflectionProbes[0].boxProjection = false;
    const Image flat = picture();
    flat.writePpm(outPrefix + "_probe_floor_uncorrected.ppm");
    view.lighting.reflectionProbes[0].boxProjection = true;
    for (float y : {0.8f, 1.6f}) {
        const Rgb on = at(corrected, onFloor({pillar.x, y, pillar.z})), beside = at(corrected, onFloor({pillar.x - 0.75f, y, pillar.z})),
                  behind = at(corrected, onFloor({pillar.x + 0.75f, y, pillar.z})), wrong = at(flat, onFloor({pillar.x, y, pillar.z}));
        show("pillar in the floor", on);
        show("next to it", beside);
        show("without the correction", wrong);
        CHECK(isRed(on) && !isRed(beside) && !isRed(behind));
        CHECK(!isRed(wrong));
    }

    // --- every way of drawing, the same picture
    const Image deferred = picture(4, RenderPath::Deferred);
    std::printf("  deferred: mean %.4f off\n", mean(corrected, deferred));
    CHECK(mean(corrected, deferred) < 0.5);
    if (!compat) {
        const Image culled = picture(4, RenderPath::ClusteredForward, GpuWork::On);
        std::printf("  GPU culling: mean %.4f off\n", mean(corrected, culled));
        CHECK(mean(corrected, culled) < 0.05);
        scene.setLightAssignment(GpuWork::On);
        const Image clustered = picture();
        scene.setLightAssignment(GpuWork::Auto);
        std::printf("  clusters filled on the GPU: mean %.4f off\n", mean(corrected, clustered));
        CHECK(mean(corrected, clustered) < 0.05);
    }

    // --- roughness: blurred, about as bright
    items = room;
    items.push_back(ball(ballAt, rough.second));
    look({0, 1.6f, 2.6f}, ballAt);
    const Image roughBall = picture();
    roughBall.writePpm(outPrefix + "_probe_ball_rough.ppm");
    const Rgb roughRight = at(roughBall, towards({1, 0, 0})), roughLeft = at(roughBall, towards({-1, 0, 0}));
    show("rough, right", roughRight);
    CHECK(roughRight[0] > 1.2f * roughRight[1] && roughLeft[1] > 1.2f * roughLeft[0]);

    // --- order: the higher priority covers, at the same priority the smaller box does; between two boxes one fades into the other
    items = room;
    items.push_back(ball(ballAt, mirror.second));
    SceneReflectionProbe outside = probe;  // another place, high above, where there is only a big orange box around
    outside.id = 501;
    outside.captureOffset = {0, 30, 0};
    for (const DrawItem& i : {box({0, 31, -4}, {10, 4, 0.2f}, 0.9f, 0.4f, 0.0f), box({0, 31, 4}, {10, 4, 0.2f}, 0.9f, 0.4f, 0.0f), box({-5, 31, 0}, {0.2f, 4, 10}, 0.9f, 0.4f, 0.0f),
                              box({5, 31, 0}, {0.2f, 4, 10}, 0.9f, 0.4f, 0.0f), box({0, 35, 0}, {10, 0.2f, 10}, 0.9f, 0.4f, 0.0f), box({0, 30.8f, 0}, {10, 0.2f, 10}, 0.9f, 0.4f, 0.0f)})
        items.push_back(i);
    outside.boxProjection = false;
    outside.size = half * 2.5f;
    view.lighting.reflectionProbes = {outside, probe};
    const Rgb smallWins = at(picture(6), towards({-1, 0, 0}));
    show("the smaller box", smallWins);
    CHECK(isGreen(smallWins));
    view.lighting.reflectionProbes[0].priority = 1;
    const Rgb priorityWins = at(picture(), towards({-1, 0, 0}));
    show("the higher priority", priorityWins);
    CHECK(!isGreen(priorityWins) && priorityWins[0] > 1.2f * priorityWins[1]);
    view.lighting.reflectionProbes[0].priority = 0;
    {
        // the room's probe ends in the middle of the ball, fading over half a meter towards -X
        SceneReflectionProbe& p = view.lighting.reflectionProbes[1];
        p.position = Vec3{2.0f, 2, 0};
        p.captureOffset = {-3.5f, 0.3f, 0.8f};
        p.size = {4.0f, 4, 6};
        p.blendDistance = 0.5f;
        p.boxProjection = false;
        const Image faded = picture(6);
        faded.writePpm(outPrefix + "_probe_blend.ppm");
        // along the ball from the right (the room's) to the left (the other's): no step
        float last = -1.0f, biggest = 0.0f;
        for (int i = 0; i <= 24; ++i) {
            const float x = 0.12f - 0.5f * static_cast<float>(i) / 24.0f;
            const Rgb c = at(faded, ballAt + Vec3{x, -0.1f, std::sqrt(0.25f - x * x - 0.01f)});
            const float orange = c[0] / std::max(c[0] + c[2], 1e-3f);
            if (last >= 0.0f) biggest = std::max(biggest, std::abs(orange - last));
            last = orange;
        }
        std::printf("  between two probes: the biggest step %.3f, ends at %.3f\n", biggest, last);
        CHECK(biggest < 0.2f && last > 0.7f);
    }

    // --- brightness: a surface that knows its place gets a quarter of the light: so do its reflections
    items = room;
    items.push_back(ball(ballAt, mirror.second));
    view.lighting.reflectionProbes = {probe};
    // (what the probe sees is itself lit by the sky's 1, so "the same light" is the walls' own average, roughly)
    SurfaceLight dim, bright;
    for (int c = 0; c < 3; ++c) {
        bright.harmonics[0][c] = 0.5f * kLux / 3.14159265f / 0.282095f;
        dim.harmonics[0][c] = bright.harmonics[0][c] * 0.25f;
    }
    items.back().light = &bright;
    const Rgb inLight = at(picture(), towards({1, 0, 0}));
    items.back().light = &dim;
    const Rgb inShade = at(picture(), towards({1, 0, 0}));
    view.lighting.reflectionProbes[0].brightnessAdaptation = 0.0f;
    const Rgb as = at(picture(), towards({1, 0, 0}));
    show("in the light", inLight);
    show("in the shade", inShade);
    show("in the shade, not adapted", as);
    CHECK(isRed(inShade) && inShade[0] < 0.75f * inLight[0]);
    CHECK(std::abs(as[0] - right[0]) < 0.03f);
    items.back().light = nullptr;

    // --- with screen-space GI and reflections: still the walls, no light twice
    view.lighting.reflectionProbes = {probe};
    view.environment.ssgi.enabled = 1;
    view.environment.ssr.enabled = 1;
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const Image all = picture(24, path);
        all.writePpm(outPrefix + (path == RenderPath::Deferred ? "_probe_ssgi_deferred.ppm" : "_probe_ssgi.ppm"));
        const Rgb r = at(all, towards({1, 0, 0})), l = at(all, towards({-1, 0, 0})), f = at(all, towards({0.1f, 0.05f, 1}));
        show("with SSGI and SSR, right", r);
        // (dim: the room is closed, all its light was the sky's, which SSGI does not let in; its reflections darken with it. What is
        // left only has to be enough to tell the walls' colors)
        CHECK(r[0] > 0.03f && r[0] > 1.8f * std::max(r[1], r[2]));
        CHECK(l[1] > 0.03f && l[1] > 1.8f * std::max(l[0], l[2]));
        CHECK(f[2] > 0.03f && f[2] > 1.8f * std::max(f[0], f[1]));
        CHECK(r[0] < right[0] + 0.12f && f[2] < front[2] + 0.12f);
    }
    view.environment.ssgi.enabled = 0;
    view.environment.ssr.enabled = 0;

    // --- refreshed on demand: the old picture stays until asked; live: follows by itself
    view.lighting.reflectionProbes = {probe};
    picture();
    std::swap(items[2].instance.tint, items[3].instance.tint);  // red and green change places
    const Rgb old = at(picture(), towards({1, 0, 0}));
    CHECK(isRed(old));
    ++view.lighting.reflectionProbes[0].refreshRequest;
    const Rgb asked = at(picture(), towards({1, 0, 0}));
    show("after RequestRefresh", asked);
    CHECK(isGreen(asked));
    view.lighting.reflectionProbes[0].mode = ReflectionProbeMode::Live;
    std::swap(items[2].instance.tint, items[3].instance.tint);
    CHECK(isRed(at(picture(), towards({1, 0, 0}))));
    // one side per frame: nothing is seen of a picture that is not finished
    quality.reflectionProbeFaces = 1;
    const uint64_t taken = scene.reflectionProbeStats().captures;
    picture(12);
    CHECK(scene.reflectionProbeStats().captures == taken + 2);
    quality.reflectionProbeFaces = 6;

    // --- baked: the file has the same picture, and shows it without drawing anything
    ReflectionProbeAsset baked;
    probe.mode = ReflectionProbeMode::Baked;
    view.lighting.reflectionProbes = {probe};
    CHECK(scene.bakeReflectionProbe(view, items, probe, 256, baked));
    CHECK(baked.resolution == 256 && baked.mips.size() == reflectionProbeMips(256));
    constexpr uint64_t kAsset = 0x7e57'0001;
    AssetManager::instance().put<ReflectionProbeAsset>(kAsset, std::make_shared<ReflectionProbeAsset>(baked));
    probe.baked = kAsset;
    view.lighting.reflectionProbes = {probe};
    quality.reflectionProbeFaces = 0;
    const uint64_t beforeBaked = scene.reflectionProbeStats().captures;
    const Image fromFile = picture();
    fromFile.writePpm(outPrefix + "_probe_baked.ppm");
    CHECK(scene.reflectionProbeStats().shown == 1 && scene.reflectionProbeStats().captures == beforeBaked);
    std::printf("  baked against taken in the game: mean %.4f off\n", mean(mirrorBall, fromFile));
    CHECK(mean(mirrorBall, fromFile) < 1.0);
    CHECK(isRed(at(fromFile, towards({1, 0, 0}))) && isGreen(at(fromFile, towards({-1, 0, 0}))));

    // --- baked again: the same asset has another picture, shown without opening the project again. Both ways it can come:
    //     a new value of the asset, and an asset the manager forgot and reads anew
    std::swap(items[2].instance.tint, items[3].instance.tint);  // red and green change places
    CHECK(isRed(at(picture(), towards({1, 0, 0}))));            // (nothing is drawn into a baked probe)
    CHECK(scene.bakeReflectionProbe(view, items, probe, 256, baked));
    AssetManager::instance().put<ReflectionProbeAsset>(kAsset, std::make_shared<ReflectionProbeAsset>(baked));
    const Rgb again = at(picture(), towards({1, 0, 0}));
    show("baked again", again);
    CHECK(isGreen(again));
    std::swap(items[2].instance.tint, items[3].instance.tint);
    CHECK(scene.bakeReflectionProbe(view, items, probe, 256, baked));
    AssetManager::instance().invalidate<ReflectionProbeAsset>(kAsset);
    AssetManager::instance().put<ReflectionProbeAsset>(kAsset, std::make_shared<ReflectionProbeAsset>(baked));
    const Rgb forgotten = at(picture(), towards({1, 0, 0}));
    show("baked again, forgotten in between", forgotten);
    CHECK(isRed(forgotten));

    // --- outdoors: a probe that saw only the sky shows the sky of now, not the one of its picture
    items = {ball(ballAt, mirror.second)};
    probe.baked = 0;
    CHECK(scene.bakeReflectionProbe(view, {}, probe, 64, baked));
    float most = 0.0f;
    for (size_t i = 3; i < baked.mips[0].size(); i += 4) most = std::max(most, static_cast<float>(baked.mips[0][i]));
    std::printf("  a picture of the sky: alpha at most 0x%04x\n", static_cast<unsigned>(most));
    CHECK(most == 0.0f);
    quality.reflectionProbeFaces = 6;
    probe.id = 502;
    probe.mode = ReflectionProbeMode::OnDemand;
    view.lighting.reflectionProbes = {};
    view.lighting.ambientIntensity = 0.5f * kLux;
    const Image noProbe = picture();
    view.lighting.reflectionProbes = {probe};
    const Image throughProbe = picture();
    std::printf("  the sky through a probe: mean %.4f off\n", mean(noProbe, throughProbe));
    CHECK(mean(noProbe, throughProbe) < 0.1);

    // --- shadows in a live picture come from things its sides do not see: a slab high above the probe darkens the ground
    //     under it, in the sun and under a lamp. And the view keeps the shadow maps it has: the sides draw into their own.
    const float ambient = view.lighting.ambientIntensity;
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::Staggered;
    scene.setShadowSettings(shadows);
    view.lighting.ambientIntensity = 0.05f * kLux;
    probe.id = 503;
    probe.position = ballAt;
    probe.captureOffset = {0, 0, 0};
    probe.size = {60, 60, 60};
    probe.boxProjection = false;
    probe.mode = ReflectionProbeMode::Live;
    const DrawItem ground = box({0, -0.2f, 0}, {40, 0.2f, 40}, 0.6f, 0.6f, 0.6f), slab = box({0, 8, 0}, {7, 0.3f, 7}, 0.6f, 0.6f, 0.6f);
    SceneLight lamp;
    lamp.type = LightType::Point;
    lamp.id = 77;
    lamp.position = {0, 12, 0};
    lamp.range = 40.0f;
    lamp.intensity = 10000.0f * kLux;
    lamp.castShadows = true;
    for (const bool sun : {true, false}) {
        view.lighting.sunDirection = normalize(Vec3{0.05f, 1.0f, 0.02f});
        view.lighting.sunIntensity = sun ? kLux : 0.0f;
        view.lighting.sunCastShadows = true;
        view.lighting.lights = sun ? std::vector<SceneLight>{} : std::vector<SceneLight>{lamp};
        const Vec3 down = towards({0.25f, -1.0f, 0.25f});
        items = {ball(ballAt, mirror.second), ground};
        view.lighting.reflectionProbes = {probe};
        const Rgb open = at(picture(6), down);
        items.push_back(slab);
        const Rgb shaded = at(picture(6), down);
        const RenderStats with = scene.stats();
        view.lighting.reflectionProbes = {};
        picture(6);
        const RenderStats without = scene.stats();
        show(sun ? "the ground in the sun" : "the ground under a lamp", open);
        show("  under the slab", shaded);
        std::printf("  shadow maps kept: %u cascades, %u tiles; without the probe %u, %u\n", with.shadowCascadesCached, with.shadowViewsCached,
                    without.shadowCascadesCached, without.shadowViewsCached);
        CHECK(lum(open) > 0.2f && lum(shaded) < 0.5f * lum(open));
        CHECK(with.shadowCascadesCached == without.shadowCascadesCached && with.shadowViewsCached == without.shadowViewsCached);
        CHECK(sun ? without.shadowCascadesCached > 0 : without.shadowViewsCached == 6);
    }
    view.lighting.lights.clear();
    view.lighting.sunIntensity = 0.0f;
    view.lighting.reflectionProbes = {probe};
    view.lighting.ambientIntensity = ambient;
    items = {ball(ballAt, mirror.second)};
    scene.setShadowSettings(shadowsBefore);

    // --- off
    quality.reflectionProbeResolution = 0;
    CHECK(picture().rgba == noProbe.rgba);
    CHECK(scene.reflectionProbeStats().shown == 0);

    app.setOffscreen(false);
    scene.setQuality(QualityLevel{});
    for (const auto& m : {mirror, rough}) {
        scene.destroyMaterial(m.second);
        scene.destroyShader(m.first);
    }
}
