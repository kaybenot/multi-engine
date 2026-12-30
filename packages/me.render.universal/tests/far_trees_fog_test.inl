// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// The fog's light in the open (shaders/ssgivolume.slang, lib/me_lighting.slang: meAirLight, docs/design/fog.md): trees far away in the haze of
// a gray day, looked at through a narrow lens. They are a small part of what is around the air above and beside them, so the sky behind them
// is as bright as without global illumination: no dark patches around the trees, and none that jump while the camera turns.
void testFarTreesInFog(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("far trees in the fog\n");
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 0.44f;
    view.nearPlane = 0.1f;
    view.farPlane = 2000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 0.6f, 0.4f});
    view.lighting.sunIntensity = 3400.0f;  // behind clouds
    view.environment.sky.type = static_cast<int32_t>(SkyType::Gradient);
    view.environment.sky.ambientIntensity = 1.5f;
    GradientSkySettings& sky = view.environment.gradientSky;
    sky.top = {0.40f, 0.42f, 0.45f, 1};
    sky.middle = {0.60f, 0.63f, 0.68f, 1};
    sky.bottom = {0.28f, 0.29f, 0.31f, 1};
    sky.intensity = 6750.0f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 13.0f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    FogSettings& fog = view.environment.fog;
    fog.enabled = 1;
    fog.maxHeight = 300.0f;
    fog.anisotropy = 0.55f;
    fog.volumetricDistance = 160.0f;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::TAA;
    q.ssgiQuality = 2;
    scene.setQuality(q);

    // a field, and a wood that ends in the middle of the picture
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {2000, 0.1f, 2000}, 0.18f, 0.16f, 0.07f)};
    uint32_t seed = 7;
    auto random = [&] {
        seed = seed * 1664525u + 1013904223u;
        return float(seed >> 8) / float(1u << 24);
    };
    for (int i = 0; i < 160; ++i) {
        const float away = 45.0f + 330.0f * random(), side = (random() * 0.5f - 0.42f) * away, tall = 6.0f + 6.0f * random();
        items.push_back(box({side, 0, -away}, {0.4f, 2.5f, 0.4f}, 0.05f, 0.04f, 0.03f));
        items.push_back(box({side, 2.0f, -away}, {0.35f * tall, tall, 0.35f * tall}, 0.05f, 0.07f, 0.03f));
        items.push_back(box({side, 2.0f + 0.2f * tall, -away}, {0.55f * tall, 0.5f * tall, 0.55f * tall}, 0.07f, 0.06f, 0.02f));
    }
    const Vec3 eye{0, 1.7f, 0};
    auto look = [&](float degrees) {
        const float yaw = degrees * 0.0174533f;
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{std::sin(yaw), 0.09f, -std::cos(yaw)}, {0, 1, 0});
    };
    auto more = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            view.time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };

    // The picture in squares of 12 pixels, where nothing but the sky is behind the air: mean linear light, 0 = a tree or the field there.
    constexpr uint32_t kSquare = 12, kX = W / kSquare, kY = H / kSquare;
    using Squares = std::vector<float>;
    auto squares = [&](const Image& img) {
        Squares s(size_t(kX) * kY);
        auto linear = [](uint8_t c) { return c <= 10 ? c / 255.0f / 12.92f : std::pow((c / 255.0f + 0.055f) / 1.055f, 2.4f); };
        for (uint32_t y = 0; y < kY * kSquare; ++y)
            for (uint32_t x = 0; x < kX * kSquare; ++x) {
                const uint8_t* px = &img.rgba[(size_t(y) * W + x) * 4];
                s[size_t(y / kSquare) * kX + x / kSquare] += (0.2126f * linear(px[0]) + 0.7152f * linear(px[1]) + 0.0722f * linear(px[2])) / float(kSquare * kSquare);
            }
        auto cover = [&](float x0, float y0, float x1, float y1) {
            for (int y = std::max(int(y0 * float(kY) - 0.3f), 0); y <= std::min(int(y1 * float(kY) + 0.3f), int(kY) - 1); ++y)
                for (int x = std::max(int(x0 * float(kX) - 0.3f), 0); x <= std::min(int(x1 * float(kX) + 0.3f), int(kX) - 1); ++x) s[size_t(y) * kX + size_t(x)] = 0.0f;
        };
        float sx = 0, sy = 0, depth = 0;
        for (size_t i = 1; i < items.size(); ++i) {
            const SceneInstance& in = items[i].instance;
            float x0 = 9, y0 = 9, x1 = -9, y1 = -9;
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 p{in.position[0] + (corner & 1 ? 0.5f : -0.5f) * in.scale[0], in.position[1] + (corner & 2 ? 1.0f : 0.0f) * in.scale[1],
                             in.position[2] + (corner & 4 ? 0.5f : -0.5f) * in.scale[2]};
                if (!projectToScreen(view.viewProj(), p, sx, sy, depth)) continue;
                x0 = std::min(x0, sx), x1 = std::max(x1, sx), y0 = std::min(y0, sy), y1 = std::max(y1, sy);
            }
            if (x1 >= x0) cover(x0, y0, x1, y1);
        }
        const Vec3 ahead = normalize(Vec3{-view.view.m[0][2], 0, -view.view.m[2][2]});
        if (projectToScreen(view.viewProj(), eye + ahead * 900.0f + Vec3{0, -1.7f, 0}, sx, sy, depth)) cover(0.0f, sy, 1.0f, 1.0f);
        return s;
    };

    struct Air {
        const char* name;
        bool volumetric;
        float meanFreePath;
    };
    const int steps = 13;
    for (const Air& air : {Air{"simple, 1300 m", false, 1300.0f}, Air{"simple, 300 m", false, 300.0f}, Air{"volumetric, 300 m", true, 300.0f}, Air{"volumetric, 70 m", true, 70.0f}}) {
        fog.volumetric = air.volumetric ? 1 : 0;
        fog.meanFreePath = air.meanFreePath;
        std::vector<Squares> open, lit;
        for (const bool gi : {false, true}) {
            view.environment.ssgi.enabled = gi ? 1 : 0;
            view.cut = true;
            look(0.0f);
            more(gi ? 24 : 8);
            for (int i = 0; i < steps; ++i) {
                look(0.3f * float(i));
                const Image img = more(3);
                (gi ? lit : open).push_back(squares(img));
                if (i % 6 == 0) img.writePpm(outPrefix + "_fartrees_" + (air.volumetric ? "vol" : "simple") + std::to_string(int(air.meanFreePath)) + (gi ? "_gi_" : "_sky_") + std::to_string(i) + ".ppm");
            }
        }
        // how much of the sky's light is left where the sky is seen, and how much that changes from one pose to the next, 0.3 degrees on
        float darkest = 1.0f, jump = 0.0f;
        int seen = 0;
        for (int i = 0; i < steps; ++i)
            for (size_t k = 0; k < open[size_t(i)].size(); ++k) {
                if (open[size_t(i)][k] <= 0.0f) continue;
                const float share = lit[size_t(i)][k] / open[size_t(i)][k];
                darkest = std::min(darkest, share);
                ++seen;
                if (i > 0 && open[size_t(i) - 1][k] > 0.0f) {
                    const float last = lit[size_t(i) - 1][k] / open[size_t(i) - 1][k];
                    jump = std::max(jump, std::abs(share - last));
                }
            }
        std::printf("  %s: the sky beside the trees has %.3f of its light at least, and changes by %.3f in a step at most (%d squares)\n", air.name, darkest, jump, seen);
        CHECK(seen > 1000);
        CHECK(darkest > 0.87f);  // 0.71 to 0.81 when the trees counted as all that is around the air
        CHECK(jump < 0.03f);     // up to 0.12 then
    }
}
