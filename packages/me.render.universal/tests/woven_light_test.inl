// Screen-space global illumination on woven cloth (docs/design/ssgi.md §23). In deferred rendering the effects read the normals after
// the normal map, and one pixel of a cloth is one thread: taken as the surface, every low-resolution texel was another surface, nothing
// was filtered, and the light flickered in squares. Drawn as players see it worst: Low, MSAA, no temporal anti-aliasing. The camera
// stands still, then moves slowly. Included by RenderTests.cpp, inside its anonymous namespace, after compile_graph.inl.
void testWovenLight(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("screen-space global illumination on woven cloth\n");
    using namespace me::shadergraph;
    Graph graph = makeDefaultGraph(MaterialModel::Lit);
    {
        const NodeId noise = graph.add("proc.simplenoise", 0, 0), normal = graph.add("art.normalfromheight", 0, 0);
        graph.find(noise)->values[1] = {400.0f, 0, 0, 0};  // (a thread is smaller than a pixel)
        graph.find(normal)->values[1] = {0.015f, 0, 0, 0};
        CHECK(graph.connect(noise, 0, normal, 0));
        CHECK(graph.connect(normal, 0, graph.master(false), 1));
    }
    std::string error;
    const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, "woven_light"), &error);
    const MaterialHandle cloth = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
    if (!cloth) std::printf("  no material: %s\n", error.c_str());
    CHECK(cloth != 0);

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{-0.6f, 0.35f, 0.75f});  // through the window
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 10.0f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.ssgi.enabled = 1;
    std::vector<DrawItem> room = {
        box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f),
        box({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f}, 0.8f, 0.77f, 0.7f),
        box({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f}, 0.85f, 0.85f, 0.85f),
        box({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f}, 0.85f, 0.85f, 0.85f),
        box({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.75f, 0.1f, 0.07f),
        box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.12f, 0.6f, 0.15f),
        box({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, 0.85f, 0.85f, 0.85f),
        box({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, 0.85f, 0.85f, 0.85f),
        box({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f}, 0.85f, 0.85f, 0.85f),
        box({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f}, 0.85f, 0.85f, 0.85f),
        box({-2.0f, 0, -2.6f}, {1.6f, 1.6f, 1.6f}, 0.85f, 0.85f, 0.85f),
        box({2.2f, 0, -1.8f}, {0.7f, 3.5f, 0.7f}, 0.85f, 0.85f, 0.85f),
    };
    for (DrawItem& item : room) item.material = cloth;
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::MSAA2;
    quality.ssgiQuality = 1;
    scene.setQuality(quality);
    scene.setShadowSettings(ShadowSettings{});
    const RenderPath pathBefore = scene.renderPath();
    scene.setRenderPath(RenderPath::Deferred);
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);

    constexpr uint32_t kBlock = 16;
    const uint32_t across = W / kBlock, down = H / kBlock;
    const auto frame = [&](float x, bool cut) {
        view.cameraPosition = {3.8f + x, 1.7f, 3.0f};
        view.view = lookAt(view.cameraPosition, {-3.5f + x, 0.6f, -2.5f}, {0, 1, 0});
        view.time += 1.0f / 60.0f;
        view.deltaTime = 1.0f / 60.0f;
        view.cut = cut;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, room); });
    };
    // the picture's brightness in blocks: single pixels of the dither and of the threads average out, spots of light do not
    const auto blocks = [&](const char* name) {
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        if (name) img.writePpm(outPrefix + "_ssgi_woven_" + name + ".ppm");
        std::vector<float> out(size_t{across} * down);
        for (uint32_t y = 0; y < down * kBlock; ++y)
            for (uint32_t x = 0; x < across * kBlock; ++x) {
                const uint8_t* p = &img.rgba[(size_t{y} * W + x) * 4];
                const float l = std::pow((0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2]) / 255.0f, 2.2f);
                out[size_t{y / kBlock} * across + x / kBlock] += l / static_cast<float>(kBlock * kBlock);
            }
        return out;
    };
    // the change of a block from one frame to the next against its brightness: the median and the 90th percentile of all blocks. In motion
    // the change of that change: what slides by evenly does not count
    const auto flicker = [&](float speed, const char* name) {
        for (int f = 0; f < 60; ++f) frame(0, f == 0);
        std::vector<std::vector<float>> seen;
        for (int f = 0; f < 12; ++f) {
            frame(speed * static_cast<float>(f + 1), false);
            seen.push_back(blocks(f == 11 ? name : nullptr));
        }
        std::vector<float> changes;
        const size_t first = speed != 0.0f ? 2 : 1;
        for (size_t b = 0; b < seen[0].size(); ++b) {
            float sum = 0, change = 0;
            for (const auto& s : seen) sum += s[b] / static_cast<float>(seen.size());
            for (size_t f = first; f < seen.size(); ++f)
                change += std::abs(first == 2 ? seen[f][b] - 2.0f * seen[f - 1][b] + seen[f - 2][b] : seen[f][b] - seen[f - 1][b]) / static_cast<float>(seen.size() - first);
            if (sum > 0.003f) changes.push_back(change / sum);
        }
        CHECK(!changes.empty());
        if (changes.empty()) return std::array<float, 2>{1, 1};
        std::sort(changes.begin(), changes.end());
        return std::array<float, 2>{changes[changes.size() / 2], changes[changes.size() * 9 / 10]};
    };
    const auto still = flicker(0.0f, "still"), moving = flicker(0.01f, "moving");
    std::printf("  blocks of the picture change by %.2f %% a frame (nine of ten by less than %.2f %%), with the camera moving by %.2f %% (%.2f %%)\n", 100.0 * static_cast<double>(still[0]),
                100.0 * static_cast<double>(still[1]), 100.0 * static_cast<double>(moving[0]), 100.0 * static_cast<double>(moving[1]));
    CHECK(still[0] < 0.005f);
    CHECK(still[1] < 0.015f);
    CHECK(moving[0] < 0.02f);

    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.setRenderPath(pathBefore);
    scene.setQuality(qualityBefore);
    if (cloth) scene.destroyMaterial(cloth);
    if (shader) scene.destroyShader(shader);
}
