// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// Screen-space reflections in a car that drives (shaders/screenfx.slang csSSR, reflections.slang, docs/design/reflections.md): the driver's view
// of a dark cabin in a sunny plain. The world around is the same everywhere, so the picture must not depend on the speed: what the ledges of
// the doors reflect is the car itself, which was somewhere else a frame ago, not what stands in its old place now.
void testReflectionsWhileDriving(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    if (app.device().caps().tier != rhi::Tier::Full) return;  // (no SSR)
    std::printf("reflections in a car that drives\n");
    using namespace me::shadergraph;
    Graph graph = makeDefaultGraph(MaterialModel::Lit);
    graph.find(graph.master(false))->values[3] = {0.7f, 0, 0, 0};
    const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, "driving_ledge"));
    const MaterialHandle ledge = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
    CHECK(ledge != 0);

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.fovY = 1.2f;
    view.nearPlane = 0.05f;
    view.farPlane = 2000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.2f, 1.0f, 0.1f});
    view.lighting.sunIntensity = 100000.0f;
    view.lighting.ambientIntensity = 8000.0f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 13.0f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    const RenderPath pathBefore = scene.renderPath();
    const QualityLevel qualityBefore = scene.quality();
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    scene.setShadowSettings(shadows);

    float along = 0.0f;  // how far the car has driven
    std::vector<DrawItem> items;
    auto pose = [&] {
        const float z = -along;
        items = {
            box({0, -0.1f, z}, {400, 0.1f, 400}, 0.80f, 0.75f, 0.60f),
            box({0, 0.25f, z}, {1.5f, 0.05f, 1.8f}, 0.02f, 0.02f, 0.02f),            // the floor of the cabin
            box({0, 0.25f, z - 0.85f}, {1.5f, 0.70f, 0.12f}, 0.02f, 0.02f, 0.02f),   // the dashboard
            box({0, 1.60f, z}, {1.6f, 0.05f, 1.8f}, 0.02f, 0.02f, 0.02f),            // the roof
            box({-0.75f, 0.25f, z}, {0.05f, 0.85f, 1.8f}, 0.60f, 0.30f, 0.20f),      // the doors
            box({0.75f, 0.25f, z}, {0.05f, 0.85f, 1.8f}, 0.60f, 0.30f, 0.20f),
            box({-0.62f, 0.70f, z - 0.1f}, {0.24f, 0.05f, 1.3f}, 0.02f, 0.02f, 0.02f),  // their arm rests
            box({0.62f, 0.70f, z - 0.1f}, {0.24f, 0.05f, 1.3f}, 0.02f, 0.02f, 0.02f),
        };
        for (size_t i = 0; i < items.size(); ++i) items[i].entity = static_cast<uint32_t>(i + 1);
        items[6].material = items[7].material = ledge;
        const Vec3 eye{-0.1f, 1.25f, z + 0.45f};
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{-0.45f, -0.55f, -1.0f}, {0, 1, 0});
    };
    // a while at this speed (m/s); the picture is taken while it moves
    auto drive = [&](float speed, int frames) {
        for (int i = 0; i < frames; ++i) {
            along += speed / 60.0f;
            pose();
            view.time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    // how far squares of 10 pixels are from another picture's, in linear light (1 = white)
    auto off = [&](const Image& a, const Image& b) {
        auto linear = [](uint8_t c) { return std::pow(static_cast<float>(c) / 255.0f, 2.2f); };
        float most = 0.0f;
        for (uint32_t sy = 0; sy < H / 10; ++sy)
            for (uint32_t sx = 0; sx < W / 10; ++sx) {
                float sum = 0.0f;
                for (uint32_t y = sy * 10; y < sy * 10 + 10; ++y)
                    for (uint32_t x = sx * 10; x < sx * 10 + 10; ++x) {
                        const size_t p = (size_t{y} * W + x) * 4 + 1;
                        sum += linear(a.rgba[p]) - linear(b.rgba[p]);
                    }
                most = std::max(most, std::abs(sum) / 100.0f);
            }
        return most;
    };
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred})
        for (const AntiAliasing smoothing : {AntiAliasing::None, AntiAliasing::TAA}) {
            QualityLevel quality;
            quality.antiAliasing = smoothing;
            scene.setQuality(quality);
            const SceneRenderer::TargetHandle target = scene.createTarget();
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            scene.setRenderPath(path);
            const std::string name = std::string(path == RenderPath::Deferred ? "deferred" : "forward") + (smoothing == AntiAliasing::TAA ? "_taa" : "");
            view.environment.ssr.enabled = 0;
            view.cut = true;
            const Image without = drive(0.0f, 16);
            view.environment.ssr.enabled = 1;
            const Image parked = drive(0.0f, 24);
            parked.writePpm(outPrefix + "_driving_reflections_" + name + "_0.ppm");
            const float seen = off(parked, without);
            std::printf("  %s, parked: the reflections change it by up to %.4f\n", name.c_str(), seen);
            CHECK(seen > 0.0015f);  // (there is something to compare)
            for (const float speed : {3.0f, 20.0f}) {
                const Image moving = drive(speed, 24);
                moving.writePpm(outPrefix + "_driving_reflections_" + name + "_" + std::to_string(static_cast<int>(speed)) + ".ppm");
                const float wrong = off(moving, parked);
                std::printf("  %s, %.0f m/s: up to %.4f off the parked car's picture\n", name.c_str(), speed, wrong);
                CHECK(wrong < 0.02f);
            }
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
        }

    // A wheel that turns by a quarter in every frame, square, so that it looks the same in every picture. Its lower half is seen below a white
    // bumper, and the polished road mirrors it: what is below now was behind the bumper a frame ago, whose light is not the wheel's.
    auto wheel = [&](bool turning, int frames) {
        for (int i = 0; i < frames; ++i) {
            const float angle = turning ? 1.5707963f * static_cast<float>(i % 4) : 0.0f;
            items = {
                box({0, -0.1f, 0}, {60, 0.1f, 60}, 0.05f, 0.05f, 0.05f),
                box({0, 0.45f - 0.4f * std::cos(angle), -0.4f * std::sin(angle)}, {0.8f, 0.8f, 0.8f}, 0.03f, 0.03f, 0.03f),
                box({0, 0.50f, 0.65f}, {2.0f, 0.45f, 0.2f}, 0.9f, 0.9f, 0.9f),
            };
            items[1].instance.pitch = angle;
            for (size_t k = 0; k < items.size(); ++k) items[k].entity = static_cast<uint32_t>(k + 1);
            items[0].material = ledge;
            view.time += 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    view.lighting.sunDirection = normalize(Vec3{0.1f, 0.5f, 1.0f});  // onto the bumper
    view.cameraPosition = {0, 0.55f, 3.0f};
    view.view = lookAt(view.cameraPosition, {0, 0.2f, 0}, {0, 1, 0});
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        QualityLevel quality;
        quality.antiAliasing = AntiAliasing::None;
        scene.setQuality(quality);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        scene.setRenderPath(path);
        const std::string name = path == RenderPath::Deferred ? "deferred" : "forward";
        view.cut = true;
        const Image stands = wheel(false, 24), turns = wheel(true, 24);
        stands.writePpm(outPrefix + "_driving_wheel_" + name + "_stands.ppm");
        turns.writePpm(outPrefix + "_driving_wheel_" + name + "_turns.ppm");
        const float wrong = off(turns, stands);
        std::printf("  %s, a turning wheel: up to %.4f off the picture of one that stands\n", name.c_str(), wrong);
        CHECK(wrong < 0.02f);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
    }
    scene.setRenderPath(pathBefore);
    scene.setQuality(qualityBefore);
    if (ledge) scene.destroyMaterial(ledge);
    if (shader) scene.destroyShader(shader);
}
