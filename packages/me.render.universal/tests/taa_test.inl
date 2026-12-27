// Temporal anti-aliasing with nothing moving (docs/design/taa.md): bars thinner than a pixel must not flash each time the sub-pixel
// offset misses them, every 8 frames. And what does change, without motion vectors to tell (a shadow, a light), leaves no
// trail for that. Included by RenderTests.cpp, inside its anonymous namespace.

void testTemporalAntiAliasing(AppWindow& app, SceneRenderer& shared, const std::string& outPrefix) {
    std::printf("temporal anti-aliasing\n");
    (void)shared;
    const uint32_t W = 320, H = 180;
    SceneRenderer scene;
    std::string error;
    CHECK(scene.init(app.device(), ME_SHADER_DIR, &error));
    scene.ensureTarget(W, H);
    scene.setShadowSettings(ShadowSettings{});

    SceneView view;
    view.cameraPosition = {0, 1.5f, 6};
    view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{0.03f, 0.02f, -1}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    view.lighting.sunDirection = normalize(Vec3{0.0f, 1.0f, 1.0f});  // from behind the camera, 45 degrees up
    view.lighting.sunIntensity = 30000.0f;
    view.lighting.sunCastShadows = true;
    view.lighting.ambientIntensity = 5000.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 12.0f;

    // a dark wall and in front of it bright bars of a third of a pixel to a whole one (a pixel is 4 cm there)
    std::vector<DrawItem> items = {box({0, -2, -0.5f}, {30, 10, 0.2f}, 0.12f, 0.12f, 0.12f)};
    for (int i = 0; i < 40; ++i) {
        const float width = 0.013f + 0.027f * static_cast<float>(i % 5) / 4.0f;
        items.push_back(box({-3.9f + 0.2f * static_cast<float>(i), 0, 0}, {width, 3, 0.02f}, 0.95f, 0.95f, 0.95f));
        items.back().instance.roll = 0.04f * static_cast<float>(i % 7 - 3);
    }
    // casts its shadow on the middle of the picture from above, where the camera does not see it
    items.push_back(box({0, 5, 5}, {3, 3, 0.2f}, 0.5f, 0.5f, 0.5f));
    for (DrawItem& item : items) item.entity = static_cast<uint32_t>(&item - items.data()) + 1;
    DrawItem& shade = items.back();
    const float inTheSun = 40.0f;  // to the side: no shadow in the picture

    QualityLevel q;
    q.antiAliasing = AntiAliasing::TAA;
    const auto frame = [&](bool read = true) {
        view.time += view.deltaTime;
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return read ? readback(app.device(), scene.colorImage(), W, H) : Image{};
    };
    const auto settled = [&](int frames) {
        for (int i = 1; i < frames; ++i) frame(false);
        return frame();
    };
    // pixels whose green moves by more than `limit` of 255 during two rounds of the offsets
    const auto restless = [&](int limit) {
        std::vector<int> low(size_t{W} * H, 255), high(low.size(), 0);
        for (int f = 0; f < 16; ++f) {
            const Image img = frame();
            for (size_t i = 0; i < low.size(); ++i) {
                low[i] = std::min(low[i], int(img.rgba[i * 4 + 1]));
                high[i] = std::max(high[i], int(img.rgba[i * 4 + 1]));
            }
        }
        size_t n = 0;
        for (size_t i = 0; i < low.size(); ++i) n += high[i] - low[i] > limit;
        return n;
    };
    // Pixels far from another picture, on the wall alone or everywhere. (A bar thinner than a pixel is whole again only after
    // some rounds of the offsets: that is no trail.)
    std::vector<uint8_t> wall(size_t{W} * H, 0);
    const auto apart = [&](const Image& a, const Image& b, bool everywhere = false) {
        size_t n = 0;
        for (size_t i = 0; i < size_t{W} * H; ++i) n += (everywhere || wall[i]) && std::abs(int(a.rgba[i * 4 + 1]) - int(b.rgba[i * 4 + 1])) > 16;
        return n;
    };

    for (const float scale : {1.0f, 0.67f}) {
        q.renderScale = scale;
        scene.setQuality(q);
        shade.instance.position[0] = inTheSun;
        const Image sun = settled(48);
        sun.writePpm(outPrefix + "_taa_bars.ppm");
        for (size_t y = 2; y + 2 < H; ++y)
            for (size_t x = 2; x + 2 < W; ++x) {
                int low = 255, high = 0;
                for (size_t k = 0; k < 25; ++k) {
                    const int v = sun.rgba[((y + k / 5 - 2) * W + x + k % 5 - 2) * 4 + 1];
                    low = std::min(low, v), high = std::max(high, v);
                }
                wall[y * W + x] = high - low < 12;
            }
        const size_t moving = restless(20);
        std::printf("  render scale %.2f: %zu of %u pixels flash with nothing moving\n", scale, moving, W * H);
        CHECK(moving < size_t{W} * H / 100);

        // the shadow comes and goes at once, without motion vectors
        shade.instance.position[0] = 0.0f;
        const Image third = settled(3), round = settled(9), dark = settled(48);
        dark.writePpm(outPrefix + "_taa_shadow.ppm");
        shade.instance.position[0] = inTheSun;
        const Image back = settled(3), backRound = settled(9), again = settled(48);
        const size_t area = apart(sun, dark);
        std::printf("  a shadow on %zu pixels of the wall: after 3 frames %zu wrong, after 12 %zu; gone again: %zu, %zu; everywhere in the end %zu\n", area,
                    apart(third, dark), apart(round, dark), apart(back, sun), apart(backRound, sun), apart(again, sun, true));
        CHECK(area > size_t{W} * H / 100);
        CHECK(apart(third, dark) < area / 5 && apart(back, sun) < area / 5);
        CHECK(apart(round, dark) < area / 15 && apart(backRound, sun) < area / 15);
        CHECK(apart(again, sun, true) < size_t{W} * H / 500);
    }
    app.device().waitIdle();
    scene.shutdown();
}
