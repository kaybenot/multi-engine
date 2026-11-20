// Included by RenderTests.cpp (needs its Image, readback and CHECK).
// Global illumination from probes (docs/design/shadows-gi.md §4): a closed room with a window in a
// sunny scene. Without GI the floor in the room's dark corner gets the whole sky's light (blue); with
// GI it gets only what comes in through the window and bounces: much darker, and redder next to the
// red wall; the sunlit patch's surroundings brighter than the far corner. A sealed room (the window
// closed) must stay dark: no light leaks through the walls.
void testGlobalIllumination(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("global illumination\n");
    const uint32_t W = 640, H = 360;
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {-4.4f, 1.6f, -2.6f};
    view.view = lookAt(view.cameraPosition, {2.5f, 0.8f, 3.0f}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 11.0f;  // an interior lit by a window
    auto box = [](Vec3 p, Vec3 s, float r, float g, float b) {
        DrawItem it;
        it.instance.position[0] = p.x;
        it.instance.position[1] = p.y;
        it.instance.position[2] = p.z;
        it.instance.scale[0] = s.x;
        it.instance.scale[1] = s.y;
        it.instance.scale[2] = s.z;
        it.instance.color[0] = r;
        it.instance.color[1] = g;
        it.instance.color[2] = b;
        it.instance.color[3] = 1.0f;
        return it;
    };
    const float wall = 0.8f;
    std::vector<DrawItem> items = {
        box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f),     // ground outside
        box({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f}, wall, wall, wall),     // floor
        box({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f}, wall, wall, wall),      // ceiling
        box({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f}, wall, wall, wall),    // back wall
        box({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, wall, wall, wall),     // left wall
        box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.9f, 0.05f, 0.04f),    // red wall
        box({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall), // window wall, left of the window
        box({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall),  // right of it
        box({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),      // below
        box({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),   // above
    };
    ShadowSettings shadows;
    scene.setShadowSettings(shadows);
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    scene.setQuality(q);
    auto frame = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            view.time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    auto pixel = [&](Vec3 p, int& x, int& y) {
        float sx = 0, sy = 0, depth = 0;
        projectToScreen(view.viewProj(), p, sx, sy, depth);
        x = static_cast<int>(sx * static_cast<float>(W));
        y = static_cast<int>(sy * static_cast<float>(H));
    };
    auto rgb = [&](const Image& img, Vec3 p, float out[3]) {
        int cx, cy;
        pixel(p, cx, cy);
        out[0] = out[1] = out[2] = 0;
        int n = 0;
        for (int y = cy - 2; y <= cy + 2; ++y)
            for (int x = cx - 2; x <= cx + 2; ++x) {
                if (x < 0 || y < 0 || x >= int(W) || y >= int(H)) continue;
                const uint8_t* px = &img.rgba[(size_t(y) * W + size_t(x)) * 4];
                for (int c = 0; c < 3; ++c) out[c] += float(px[c]) / 255.0f;
                ++n;
            }
        for (int c = 0; c < 3; ++c) out[c] /= float(std::max(n, 1));
    };
    auto lum = [&](const Image& img, Vec3 p) {
        float c[3];
        rgb(img, p, c);
        return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
    };
    const Vec3 corner{-4.2f, 0.0f, -3.4f};   // the dark corner away from the window (floor)
    const Vec3 nearRed{4.5f, 0.0f, -2.0f};    // floor next to the red wall, out of the sun
    const Vec3 nearPatch{0.0f, 0.0f, 0.6f};   // floor next to the sunlit patch, in shadow

    view.cut = true;
    view.environment.globalIllumination.enabled = 0;
    const Image sky = frame(4);
    sky.writePpm(outPrefix + "_gi_off.ppm");
    view.environment.globalIllumination.enabled = 1;
    view.cut = true;
    const Image gi = frame(compat ? 90 : 60);  // the probes fill in over a few frames
    gi.writePpm(outPrefix + "_gi_on.ppm");
    const GlobalIllumination* g = scene.globalIllumination();
    CHECK(g && g->stats().cascades >= (compat ? 1u : 2u));
    float redGi[3], redSky[3];
    rgb(gi, nearRed, redGi);
    rgb(sky, nearRed, redSky);
    std::printf("  corner %.3f (sky only %.3f), next to the patch %.3f, red wall: r/g %.2f (sky only %.2f)\n", lum(gi, corner), lum(sky, corner),
                lum(gi, nearPatch), redGi[0] / std::max(redGi[1], 1e-3f), redSky[0] / std::max(redSky[1], 1e-3f));
    CHECK(lum(gi, corner) < 0.8f * lum(sky, corner));                  // no sky light through the walls
    CHECK(lum(gi, nearPatch) > lum(gi, corner));                         // brighter by the light coming in
    CHECK(redGi[0] / std::max(redGi[1], 1e-3f) > 1.15f * redSky[0] / std::max(redSky[1], 1e-3f));  // red bounce light

    // moving through the room (3 m: several probe cells): no popping. The biggest change of brightness
    // from one frame to the next at fixed points of the room, with GI and without (the camera's own
    // motion changes pixels a little in both).
    const SceneView standing = view;
    auto walk = [&](bool on) {
        view.environment.globalIllumination.enabled = on ? 1 : 0;
        view.cameraPosition = {-4.4f, 1.6f, -2.6f};
        view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{6.9f, -0.8f, 5.6f}, {0, 1, 0});
        view.cut = true;
        frame(on ? 240 : 4);  // settled first (4 s): the test is about moving, not converging
        float worst = 0, prev[3] = {-1, -1, -1};
        const Vec3 spots[3] = {Vec3{1.0f, 0.0f, 1.5f}, Vec3{5.0f, 1.5f, 0.5f}, Vec3{3.0f, 2.0f, 4.0f}};  // floor, red wall, window wall
        for (int f = 0; f < 120; ++f) {
            view.cameraPosition.x += 3.0f / 120.0f;
            view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{6.9f, -0.8f, 5.6f}, {0, 1, 0});
            const Image img = frame(1);
            for (int s = 0; s < 3; ++s) {
                float sx = 0, sy = 0, depth = 0;
                if (!projectToScreen(view.viewProj(), spots[s], sx, sy, depth) || sx < 0.05f || sx > 0.95f || sy < 0.05f || sy > 0.95f) {
                    prev[s] = -1;  // off screen: no comparison
                    continue;
                }
                const float l = lum(img, spots[s]);
                if (prev[s] >= 0) worst = std::max(worst, std::abs(l - prev[s]));
                prev[s] = l;
            }
        }
        return worst;
    };
    const float jumpGi = walk(true), jumpSky = walk(false);
    view = standing;
    std::printf("  walking 3 m: biggest frame-to-frame change %.4f (without GI %.4f)\n", jumpGi, jumpSky);
    CHECK(jumpGi < jumpSky + 0.02f);  // (0.03 before fixing: new probes popping in, the cascade fade jumping with the grid)
    // the window closed: a sealed box in the sun stays dark inside (no leaking through 0.3 m walls)
    items.push_back(box({0, 1.0f, 4.15f}, {3.0f, 1.5f, 0.3f}, wall, wall, wall));
    view.cut = true;
    const Image sealed = frame(compat ? 90 : 60);
    sealed.writePpm(outPrefix + "_gi_sealed.ppm");
    std::printf("  sealed room: corner %.3f, middle %.3f\n", lum(sealed, corner), lum(sealed, nearPatch));
    CHECK(lum(sealed, nearPatch) < 0.25f * lum(gi, nearPatch) + 0.01f);
    CHECK(lum(sealed, corner) < 0.5f * lum(gi, corner) + 0.01f);
    // the moving sun: lighting follows it without the probes starting over (no cut)
    items.pop_back();
    view.cut = true;
    frame(30);
    view.lighting.sunDirection = normalize(Vec3{-0.4f, 0.5f, 1.0f});
    const Image moved = frame(30);
    CHECK(lum(moved, nearPatch) > 0.0f);
    view.environment.globalIllumination.enabled = 0;
    frame(1);
}
