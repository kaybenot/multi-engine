// Temporal anti-aliasing with nothing moving (docs/design/taa.md): bars thinner than a pixel must not flash each time the sub-pixel
// offset misses them, every 8 frames. And what does change, without motion vectors to tell (a shadow, a light), leaves no
// trail for that. And the glow (bloom) of thin, very bright marks stays about the same whether they move or not, and that of a sign that
// leaves the picture goes slowly. Included by RenderTests.cpp, inside its anonymous namespace.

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

// Marks thinner than a pixel and many times brighter than white (the dials of a car at night), with bloom: their glow on the dark wall
// around them must be the same standing still, moving, and without temporal anti-aliasing. Switched off, it goes at once.
void testTemporalGlow(AppWindow& app, const std::string& outPrefix) {
    std::printf("bloom of thin bright marks with temporal anti-aliasing\n");
    const uint32_t W = 320, H = 180;
    SceneRenderer scene;
    std::string error;
    CHECK(scene.init(app.device(), ME_SHADER_DIR, &error));
    scene.ensureTarget(W, H);
    using namespace me::shadergraph;
    Graph lamp = makeDefaultGraph(MaterialModel::Lit);
    lamp.find(lamp.master(false))->values[0] = {0, 0, 0, 0};
    // (a color typed into the port itself ends at white)
    const NodeId light = lamp.add("input.color", 0, 0);
    lamp.find(light)->values[1] = {14.0f, 0, 0, 0};  // 14 times white
    CHECK(lamp.connect(light, 0, lamp.master(false), 4));
    const CompiledShader compiled = compileGraph(app.device().caps(), lamp, "taa_glow");
    const ShaderHandle shader = compiled.vertexSpirv.empty() ? 0 : scene.createShader(compiled, &error);
    const MaterialHandle shining = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
    CHECK(shining != 0);

    SceneView view;
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 0.0f;
    view.environment.bloom.intensity = 0.2f;
    view.environment.bloom.threshold = 1.0f;

    // a wall in the dark and 24 marks of a fifth of a pixel to a whole one (a pixel is 4 cm there)
    std::vector<DrawItem> items = {box({0, 0, -0.5f}, {30, 20, 0.2f}, 0.5f, 0.5f, 0.5f)};
    for (int i = 0; i < 24; ++i) {
        const float width = 0.008f + 0.032f * static_cast<float>(i % 5) / 4.0f;
        items.push_back(box({-1.15f + 0.1f * static_cast<float>(i), 1.5f, 0}, {width, 0.3f, 0.02f}, 0, 0, 0));
        items.back().material = shining;
        items.back().instance.roll = 0.3f * static_cast<float>(i % 7 - 3);
    }
    for (DrawItem& item : items) item.entity = static_cast<uint32_t>(&item - items.data()) + 1;
    const std::vector<DrawItem> dark = {items[0]};
    std::vector<DrawItem> flash = {items[0], box({0, 1.5f, 0}, {1.0f, 0.3f, 0.02f}, 0, 0, 0)};
    flash.back().material = shining;

    QualityLevel q;
    float at = 0.0f;  // where the camera is, to the side
    const auto frame = [&](float step, const std::vector<DrawItem>& drawn) {
        at += step;
        view.time += view.deltaTime;
        view.cameraPosition = {at, 1.5f, 6};
        view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{0.03f, 0.02f, -1}, {0, 1, 0});
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, drawn); });
    };
    // the light of the wall above and below the marks, linear
    const auto glow = [&] {
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        double sum = 0;
        size_t n = 0;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 120; x < 200; ++x) {
                const int away = std::abs(int(y) - int(H) / 2);
                if (away < 12 || away > 22) continue;
                sum += std::pow(img.rgba[(size_t{y} * W + x) * 4 + 1] / 255.0, 2.2);
                ++n;
            }
        return 1000.0 * sum / static_cast<double>(n);
    };
    struct Range {
        double low = 1e9, high = 0, mean = 0;
    };
    const auto during = [&](int frames, float step) {
        Range r;
        for (int i = 0; i < frames; ++i) {
            frame(step, items);
            const double g = glow();
            r.low = std::min(r.low, g), r.high = std::max(r.high, g), r.mean += g / frames;
        }
        return r;
    };
    for (const bool high : {false, true}) {
        q.highQualityBloom = high;
        q.antiAliasing = AntiAliasing::None;
        q.renderScale = 1.0f;
        at = 0.0f;
        scene.setQuality(q);
        const Range plain = during(16, 0.011f);
        for (const float scale : {1.0f, 0.67f}) {
            q.antiAliasing = AntiAliasing::TAA;
            q.renderScale = scale;
            scene.setQuality(q);
            at = 0.0f;
            during(48, 0.0f);
            const Range still = during(16, 0.0f);
            readback(app.device(), scene.colorImage(), W, H).writePpm(outPrefix + "_taa_glow.ppm");
            const Range slow = during(24, 0.011f), fast = during(24, -0.05f), stopped = during(24, 0.0f);
            frame(0.0f, dark);
            const double off1 = glow();
            for (int i = 0; i < 3; ++i) frame(0.0f, dark);
            const double off4 = glow();
            frame(0.0f, flash);
            const double flash1 = glow();
            for (int i = 0; i < 24; ++i) frame(0.0f, flash);
            const double flash25 = glow();
            std::printf("  bloom from 1/%d, render scale %.2f: glow without TAA %.2f (%.2f to %.2f); still %.2f (%.2f to %.2f), slow %.2f (%.2f to %.2f), "
                        "fast %.2f (%.2f to %.2f), stopped %.2f (%.2f to %.2f); switched off: %.2f, after 4 frames %.2f; a flash %.2f of %.2f\n",
                        high ? 2 : 4, scale, plain.mean, plain.low, plain.high, still.mean, still.low, still.high, slow.mean, slow.low, slow.high, fast.mean,
                        fast.low, fast.high, stopped.mean, stopped.low, stopped.high, off1, off4, flash1, flash25);
            const double low = std::min({still.low, slow.low, fast.low, stopped.low}), top = std::max({still.high, slow.high, fast.high, stopped.high});
            CHECK(top < 1.7 * low);  // (the resolved picture alone: over 20 times)
            CHECK(low > 0.5 * plain.mean && top < 1.6 * plain.mean);
            CHECK(still.high < 1.05 * still.low);
            CHECK(off4 < 0.05 * still.mean);
            CHECK(flash1 > 0.5 * flash25 && flash1 < 1.4 * flash25);
        }
    }
    app.device().waitIdle();
    scene.shutdown();
}

// Walking past a neon sign: its glow lights a good part of the picture, and may not go out within the few frames the sign takes to cross
// the edge. What is not far brighter than white glows at the edge as in the middle: no dark frame around a bright picture.
void testBloomAtEdge(AppWindow& app, const std::string& outPrefix) {
    std::printf("bloom of what leaves the picture\n");
    const uint32_t W = 320, H = 180;
    SceneRenderer scene;
    std::string error;
    CHECK(scene.init(app.device(), ME_SHADER_DIR, &error));
    scene.ensureTarget(W, H);
    using namespace me::shadergraph;
    const auto shining = [&](float light) {
        Graph graph = makeDefaultGraph(MaterialModel::Lit);
        graph.find(graph.master(false))->values[0] = {0, 0, 0, 0};
        const NodeId color = graph.add("input.color", 0, 0);
        graph.find(color)->values[1] = {light, 0, 0, 0};
        CHECK(graph.connect(color, 0, graph.master(false), 4));
        const CompiledShader compiled = compileGraph(app.device().caps(), graph, "bloom_edge");
        const ShaderHandle shader = compiled.vertexSpirv.empty() ? 0 : scene.createShader(compiled, &error);
        return shader ? scene.createMaterial(shader, MaterialFile{}) : MaterialHandle{0};
    };
    const MaterialHandle neon = shining(14.0f), pale = shining(0.4f);
    CHECK(neon != 0 && pale != 0);

    SceneView view;
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 0.0f;
    view.environment.bloom.intensity = 0.2f;
    view.environment.bloom.threshold = 1.0f;
    view.environment.bloom.scatter = 0.9f;  // (far over the picture)
    const auto frame = [&](float at, const std::vector<DrawItem>& drawn) {
        view.time += view.deltaTime;
        view.cameraPosition = {at, 1.5f, 6};
        view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{0, 0, -1}, {0, 1, 0});
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, drawn); });
        return readback(app.device(), scene.colorImage(), W, H);
    };
    // green, linear, of the columns from x0 to x1
    const auto light = [&](const Image& img, uint32_t x0, uint32_t x1) {
        double sum = 0;
        for (uint32_t y = 60; y < 120; ++y)
            for (uint32_t x = x0; x < x1; ++x) sum += std::pow(img.rgba[(size_t{y} * W + x) * 4 + 1] / 255.0, 2.2);
        return 1000.0 * sum / (60.0 * (x1 - x0));
    };

    // the picture is 11.7 m wide at the sign: its edge comes to the sign (25 cm wide) when the camera is at 1.7 m, after 14 frames
    std::vector<DrawItem> street = {box({0, 0, -0.5f}, {60, 40, 0.2f}, 0.5f, 0.5f, 0.5f), box({-4.0f, 1.5f, 0}, {0.25f, 3.0f, 0.02f}, 0, 0, 0)};
    street.back().material = neon;
    std::vector<DrawItem> wall = {box({0, 0, -0.5f}, {60, 40, 0.2f}, 0, 0, 0)};
    wall.back().material = pale;
    for (std::vector<DrawItem>* items : {&street, &wall})
        for (DrawItem& item : *items) item.entity = static_cast<uint32_t>(&item - items->data()) + 1;
    for (const bool high : {false, true}) {
        QualityLevel q;
        q.highQualityBloom = high;
        q.antiAliasing = AntiAliasing::None;
        q.renderScale = 1.0f;
        scene.setQuality(q);
        std::vector<double> glow;
        for (int i = 0; i < 24; ++i) {
            const Image img = frame(0.6f + 0.08f * static_cast<float>(i), street);
            if (i == 6) img.writePpm(outPrefix + (high ? "_bloom_edge_high.ppm" : "_bloom_edge.ppm"));
            glow.push_back(light(img, 60, 200));
        }
        const double first = glow[0], near = glow[6], touching = glow[13];
        std::printf("  bloom from 1/%d: a sign leaves the picture: glow %.2f, close to the edge %.2f, touching it %.2f, gone %.2f\n", high ? 2 : 4, first, near,
                    touching, glow.back());
        CHECK(near > 0.2 * first);
        CHECK(touching < 0.15 * first);  // (went on glowing with 0.6 until then, and with nothing three frames later)
        CHECK(glow.back() < 0.05 * first);

        view.environment.bloom.threshold = 0.0f;
        const Image flat = frame(0, wall);
        view.environment.bloom.threshold = 1.0f;
        const double middle = light(flat, 140, 180), edge = light(flat, 0, 8);
        std::printf("  a wall that shines everywhere: %.1f in the middle, %.1f at the edge\n", middle, edge);
        CHECK(edge > 0.97 * middle && edge < 1.03 * middle);
    }
    app.device().waitIdle();
    scene.shutdown();
}
