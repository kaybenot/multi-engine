// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// The light of the fog (shaders/fog.slang, lib/me_fog.slang, docs/design/fog.md): the air of a place takes the light of that place.
// A dark room with a window must stay clear in haze that hides far things outside; volumetric fog must show the sun's beam through
// the window, and the air beside the beam must stay dark. In the open the fog is the sky's, with global illumination or without.
void testFogLight(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("the light of the fog\n");
    const uint32_t W = 640, H = 360;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 2000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.1f, 0.6f, 1.0f});
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;  // fixed
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    FogSettings& fog = view.environment.fog;
    fog.maxHeight = 100.0f;
    fog.maxDistance = 2000.0f;
    fog.volumetricDistance = 40.0f;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    q.ssgiQuality = 3;
    scene.setQuality(q);

    std::vector<DrawItem> items;
    enum Air { Clear, Simple, Volumetric };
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
    auto shot = [&](bool gi, Air air, float meanFreePath, const char* name) {
        view.environment.ssgi.enabled = gi ? 1 : 0;
        fog.enabled = air != Clear ? 1 : 0;
        fog.volumetric = air == Volumetric ? 1 : 0;
        fog.meanFreePath = meanFreePath;
        view.cut = true;
        const Image img = more(40);
        img.writePpm(outPrefix + "_foglight_" + name + ".ppm");
        return img;
    };
    // the mean light (linear, 1 = white) of a square around a point
    auto light = [&](const Image& img, Vec3 p) {
        float sx = 0, sy = 0, depth = 0;
        CHECK(projectToScreen(view.viewProj(), p, sx, sy, depth));
        const int cx = static_cast<int>(sx * float(W)), cy = static_cast<int>(sy * float(H));
        CHECK(cx >= 6 && cy >= 6 && cx < int(W) - 6 && cy < int(H) - 6);
        double sum = 0;
        auto linear = [](uint8_t c) { return c <= 10 ? c / 255.0 / 12.92 : std::pow((c / 255.0 + 0.055) / 1.055, 2.4); };
        for (int y = std::max(cy - 5, 0); y <= std::min(cy + 5, int(H) - 1); ++y)
            for (int x = std::max(cx - 5, 0); x <= std::min(cx + 5, int(W) - 1); ++x) {
                const uint8_t* px = &img.rgba[(size_t(y) * W + size_t(x)) * 4];
                sum += 0.2126 * linear(px[0]) + 0.7152 * linear(px[1]) + 0.0722 * linear(px[2]);
            }
        return static_cast<float>(sum / 121.0);
    };
    auto look = [&](Vec3 eye, Vec3 target, float ev) {
        view.cameraPosition = eye;
        view.view = lookAt(eye, target, {0, 1, 0});
        view.environment.exposure.fixedEV = ev;
    };

    // a long dark hall, one window in its left wall lets the sun in
    const float wall = 0.4f;
    view.lighting.sunDirection = normalize(Vec3{-1.0f, 0.7f, 0.15f});
    items = {
        box({0, -0.4f, 0}, {400, 0.1f, 400}, 0.45f, 0.45f, 0.4f),      // ground outside
        box({0, -0.3f, 0}, {6.6f, 0.3f, 24.6f}, wall, wall, wall),      // floor
        box({0, 4.0f, 0}, {6.6f, 0.3f, 24.6f}, wall, wall, wall),       // ceiling
        box({3.15f, 0, 0}, {0.3f, 4.0f, 24.6f}, wall, wall, wall),      // right wall
        box({0, 0, -12.15f}, {6.6f, 4.0f, 0.3f}, wall, wall, wall),     // far wall
        box({0, 0, 12.15f}, {6.6f, 4.0f, 0.3f}, wall, wall, wall),      // behind the camera
        box({-3.15f, 0, 5.4f}, {0.3f, 4.0f, 13.2f}, wall, wall, wall),  // left wall, this side of the window
        box({-3.15f, 0, -7.4f}, {0.3f, 4.0f, 9.2f}, wall, wall, wall),  // beyond it
        box({-3.15f, 0, -2.0f}, {0.3f, 1.6f, 1.6f}, wall, wall, wall),  // below it
        box({-3.15f, 3.2f, -2.0f}, {0.3f, 0.8f, 1.6f}, wall, wall, wall),  // above it
    };
    look({0.8f, 1.6f, 11.0f}, {-0.2f, 1.7f, -12.0f}, 7.0f);
    const Vec3 farWall{1.8f, 3.2f, -11.9f};  // seen past the beam
    const Vec3 beam{-1.9f, 2.0f, -2.0f};     // in the air
    const float haze = 300.0f;
    const Image clear = shot(true, Clear, haze, "room_clear");
    const Image simple = shot(true, Simple, haze, "room_simple");
    const Image volumetric = shot(true, Volumetric, haze, "room_volumetric");
    std::printf("  in a dark hall, 23 m to its end: %.4f, simple fog %.4f, volumetric %.4f; where the sun comes in: %.4f, %.4f, %.4f\n", light(clear, farWall),
                light(simple, farWall), light(volumetric, farWall), light(clear, beam), light(simple, beam), light(volumetric, beam));

    if (!compat) {  // (the Compat tier has no GI in the air: light probes light its fog)
        CHECK(light(simple, farWall) < 1.35f * light(clear, farWall));
        // (the sunlight behind the walls stays there; the sunlit patch on the floor alone adds 0.025 to the air on the way, worked out by hand)
        CHECK(light(volumetric, farWall) < 1.5f * light(clear, farWall));
        CHECK(light(simple, beam) < 2.0f * light(clear, beam));
    }
    CHECK(light(volumetric, beam) > 5.0f * light(clear, beam));
    // a still camera: the light in the cells is taken from other places every frame, which must not show
    auto flicker = [&](Air air) {
        Image last = shot(true, air, haze, "room_still");
        int worst = 0, wx = 0, wy = 0;
        for (int i = 0; i < 16; ++i) {
            const Image next = more(1);
            for (size_t k = 0; k < last.rgba.size(); ++k)
                if (const int change = std::abs(int(next.rgba[k]) - int(last.rgba[k])); change > worst) {
                    worst = change;
                    wx = static_cast<int>(k / 4 % W);
                    wy = static_cast<int>(k / 4 / W);
                }
            last = next;
        }
        std::printf("  a still camera, %s: a pixel changes by %d of 255 a frame at most (%d, %d)\n", air == Clear ? "clear air" : air == Simple ? "simple fog" : "volumetric", worst, wx, wy);
        return worst;
    };
    const int still = flicker(Clear);
    CHECK(flicker(Simple) <= still + 1);
    CHECK(flicker(Volumetric) <= still + 4);
    // the sun goes out in one frame: its beam does not stay in the air
    const float day = view.lighting.sunIntensity;
    view.lighting.sunIntensity = day * 0.001f;
    const Image dark = more(1);
    std::printf("  the frame after the sun went out: %.4f where the beam was\n", light(dark, beam));
    if (!compat) CHECK(light(dark, beam) < 0.1f * light(volumetric, beam));  // (the sky fills the hall on the Compat tier)
    view.lighting.sunIntensity = day;

    // The same hall through a narrow lens, and one as large as a church: far away the picture shows all that is around the air, and that is walls.
    auto lens = [&](float fovY) {
        view.fovY = fovY;
        view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    };
    lens(0.44f);
    const Image narrowClear = shot(true, Clear, haze, "narrow_clear"), narrowSimple = shot(true, Simple, haze, "narrow_simple");
    const Image narrowVolumetric = shot(true, Volumetric, haze, "narrow_volumetric");
    const Vec3 middle{0.6f, 2.6f, -11.9f};
    std::printf("  the same through a narrow lens: %.4f, simple fog %.4f, volumetric %.4f\n", light(narrowClear, middle), light(narrowSimple, middle), light(narrowVolumetric, middle));
    if (!compat) CHECK(light(narrowSimple, middle) < 2.0f * light(narrowClear, middle) && light(narrowVolumetric, middle) < 2.0f * light(narrowClear, middle));
    lens(1.0472f);
    std::vector<DrawItem> small = items;
    items = {items[0]};
    for (const DrawItem& part : {box({0, -0.3f, 0}, {20.6f, 0.3f, 70.6f}, wall, wall, wall), box({0, 14, 0}, {20.6f, 0.3f, 70.6f}, wall, wall, wall),
                                 box({10.15f, 0, 0}, {0.3f, 14, 70.6f}, wall, wall, wall), box({0, 0, -35.15f}, {20.6f, 14, 0.3f}, wall, wall, wall),
                                 box({0, 0, 35.15f}, {20.6f, 14, 0.3f}, wall, wall, wall), box({-10.15f, 0, 9.6f}, {0.3f, 14, 51.4f}, wall, wall, wall),
                                 box({-10.15f, 0, -26.7f}, {0.3f, 14, 17.2f}, wall, wall, wall), box({-10.15f, 0, -17.1f}, {0.3f, 6, 2.0f}, wall, wall, wall),
                                 box({-10.15f, 9, -17.1f}, {0.3f, 5, 2.0f}, wall, wall, wall)})
        items.push_back(part);
    look({3.0f, 1.7f, 33.0f}, {1.0f, 5.0f, -35.0f}, 7.0f);
    const Vec3 end{5.0f, 9.0f, -34.9f};
    const Image largeClear = shot(true, Clear, haze, "large_clear"), largeSimple = shot(true, Simple, haze, "large_simple");
    const Image largeVolumetric = shot(true, Volumetric, haze, "large_volumetric");
    std::printf("  in a large hall, 68 m to its end: %.4f, simple fog %.4f, volumetric %.4f\n", light(largeClear, end), light(largeSimple, end), light(largeVolumetric, end));
    if (!compat) CHECK(light(largeSimple, end) < 1.25f * light(largeClear, end) && light(largeVolumetric, end) < 1.25f * light(largeClear, end));
    items = small;

    // in the open: what is far fades into the sky's color, and global illumination does not change that
    view.lighting.sunDirection = normalize(Vec3{0.5f, 0.7f, 0.3f});
    items = {items[0], box({-14, -0.3f, -60}, {8, 9, 8}, 0.2f, 0.2f, 0.2f), box({26, -0.3f, -190}, {24, 26, 10}, 0.2f, 0.2f, 0.2f)};
    look({0, 1.7f, 0}, {0, 4, -60}, 14.5f);
    const Vec3 nearHouse{-14, 4, -55.9f}, farHouse{24, 14, -184.9f};
    const Image openClear = shot(true, Clear, 400.0f, "open_clear");
    const Image openSimple = shot(true, Simple, 400.0f, "open_simple");
    const Image openSky = shot(false, Simple, 400.0f, "open_simple_no_gi");
    const Image openVolumetric = shot(true, Volumetric, 400.0f, "open_volumetric");
    for (const auto& [name, p] : {std::pair{"60 m", nearHouse}, std::pair{"190 m", farHouse}})
        std::printf("  in the open, a house %s away: %.4f, simple fog %.4f (without GI %.4f), volumetric %.4f\n", name, light(openClear, p), light(openSimple, p),
                    light(openSky, p), light(openVolumetric, p));
    for (const Vec3& p : {nearHouse, farHouse}) {
        const float hidden = light(openSky, p) - light(openClear, p);
        CHECK(hidden > 0.015f);
        CHECK(std::abs(light(openSimple, p) - light(openSky, p)) < 0.3f * hidden);
        CHECK(light(openVolumetric, p) > light(openClear, p) + 0.5f * hidden);
    }
}
