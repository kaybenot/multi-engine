// Included by RenderTests.cpp (needs its Image, readback and CHECK).
// Screen-space global illumination (docs/design/ssgi.md): a room with a window in a sunny scene, the
// camera inside. Without SSGI the floor in the room's far corner gets the whole sky's light; with it,
// what comes in through the window and bounces: darker, redder next to the red wall, brighter next to
// the sunlit patch. Open ground: about the same as without (no double darkening). A thin post in front
// of a lit wall barely darkens the wall behind it (the bitmask's thickness). A glowing box lights the
// floor around it. A closed bright room does not keep getting brighter (bounces converge). The camera
// moving and turning: no flicker; after a cut: no black frame.
namespace {
std::vector<uint32_t> readShaderWords(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::vector<uint32_t> w((bytes.size() + 3) / 4, 0u);
    if (!bytes.empty()) std::memcpy(w.data(), bytes.data(), bytes.size());
    return w;
}
}  // namespace

void testScreenSpaceGI(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("screen-space global illumination\n");
    const uint32_t W = 640, H = 360;
    scene.ensureTarget(W, H);
    SceneView view;
    auto aim = [&](Vec3 eye, Vec3 target) {
        view.cameraPosition = eye;
        view.view = lookAt(eye, target, {0, 1, 0});
    };
    aim({-4.4f, 1.6f, -2.6f}, {2.5f, 0.8f, 3.0f});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 12.0f;  // an interior lit by a window (the sky alone does not saturate it)
    view.environment.ambientOcclusion.intensity = 1.0f;  // GTAO without SSGI (SSGI replaces it)
    view.environment.bloom.intensity = 0.0f;              // (a glowing box would spread over the points measured)
    // the glowing material (shaders/defaultemissive.slang)
    MaterialHandle glow = 0;
    {
        const std::string suffix = rhi::shaderFileSuffix(app.device().caps());
        CompiledShader s;
        s.name = "Default (emissive)";
        s.vertexSpirv = readShaderWords(std::string(ME_SHADER_DIR) + "/defaultemissive.vsMain" + suffix);
        s.fragmentSpirv = readShaderWords(std::string(ME_SHADER_DIR) + "/defaultemissive.psMain" + suffix);
        if (const ShaderHandle h = scene.createShader(s)) glow = scene.createMaterial(h, MaterialFile{});
        CHECK(glow != 0);
    }
    const float wall = 0.8f;
    std::vector<DrawItem> room = {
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
    std::vector<DrawItem> items = room;
    ShadowSettings shadows;
    scene.setShadowSettings(shadows);
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    q.ssgiQuality = 3;
    scene.setQuality(q);
    auto passRan = [&](const char* name) {
        for (const RGPassInfo& p : scene.graph().passInfo())
            if (p.name == name && !p.culled) return true;
        return false;
    };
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
        if (!projectToScreen(view.viewProj(), p, sx, sy, depth)) sx = sy = -1.0f;  // behind the camera: off screen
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
    auto redness = [&](const Image& img, Vec3 p) {
        float c[3];
        rgb(img, p, c);
        return c[0] / std::max(c[1], 1e-3f);
    };
    const Vec3 corner{-3.0f, 0.0f, 0.5f};    // the floor on the room's left, away from the window and the sunlit patch
    const Vec3 nearRed{4.5f, 0.0f, -2.0f};    // floor next to the red wall, out of the sun
    const Vec3 nearPatch{0.0f, 0.0f, 0.6f};   // floor next to the sunlit patch, in shadow
    auto visible = [&](Vec3 p) {
        int x, y;
        pixel(p, x, y);
        return x >= 2 && y >= 2 && x < int(W) - 2 && y < int(H) - 2;
    };
    CHECK(visible(corner) && visible(nearRed) && visible(nearPatch));

    // --- the room: SSGI against the sky's ambient light
    view.cut = true;
    view.environment.ssgi.enabled = 0;
    const Image sky = frame(4);
    sky.writePpm(outPrefix + "_ssgi_off.ppm");
    CHECK(!passRan("SSGI Trace"));
    view.environment.ssgi.enabled = 1;
    view.cut = true;
    const Image first = frame(1);  // right after a cut: no history, no black frame
    first.writePpm(outPrefix + "_ssgi_first.ppm");
    CHECK(passRan("Depth Pyramid") && passRan("SSGI Trace") && passRan("SSGI Temporal") && passRan("SSGI Filter") && passRan("Color History"));
    CHECK(!passRan("GTAO"));  // the bitmask's visibility instead
    const Image gi = frame(40);
    gi.writePpm(outPrefix + "_ssgi_on.ppm");
    std::printf("  corner %.3f (sky only %.3f, first frame %.3f), next to the patch %.3f, red wall: r/g %.2f (sky only %.2f)\n", lum(gi, corner),
                lum(sky, corner), lum(first, corner), lum(gi, nearPatch), redness(gi, nearRed), redness(sky, nearRed));
    CHECK(lum(gi, corner) > 0.2f * lum(gi, nearPatch));    // (not black: light bounces around the room)
    CHECK(lum(gi, nearPatch) > lum(gi, corner));          // brighter by the light coming in
    CHECK(redness(gi, nearRed) > 1.1f * redness(sky, nearRed));  // red bounce light
    // the first frame after a cut: no color history yet, the fallback (sky) in the open directions only: darker
    // indoors (no bounced light yet), but not a black frame
    auto mean = [](const Image& img) {
        double s = 0;
        for (size_t i = 0; i < img.rgba.size(); i += 4) s += 0.2126 * img.rgba[i] + 0.7152 * img.rgba[i + 1] + 0.0722 * img.rgba[i + 2];
        return s / (img.rgba.size() / 4) / 255.0;
    };
    std::printf("  first frame after a cut: mean %.3f (settled %.3f)\n", mean(first), mean(gi));
    CHECK(mean(first) > 0.5 * mean(gi));

    // --- a closed room lit by a glowing box: the floor around it lit (emission through the history),
    // the brightness converges (the light carried from frame to frame does not pile up)
    items = room;
    items[8].instance.scale[1] = 3.5f;  // the window closed
    DrawItem lamp = box({0, 0.0f, 0}, {0.6f, 0.6f, 0.6f}, 1.0f, 0.9f, 0.7f);
    lamp.material = glow;
    items.push_back(lamp);
    const Vec3 nearLamp{-0.9f, 0.0f, -0.3f};  // the floor in front of the box (not behind it)
    view.environment.ssgi.enabled = 1;
    items.back().instance.color[3] = 0.0f;  // the lamp off (no emission)
    view.environment.ssgi.enabled = 0;
    view.cut = true;
    const Image closedSky = frame(4);
    view.environment.ssgi.enabled = 1;
    view.cut = true;
    const Image dark10 = frame(10);
    const Image dark = frame(30);
    dark.writePpm(outPrefix + "_ssgi_closed.ppm");
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::SsgiVisibility);
    frame(2).writePpm(outPrefix + "_ssgi_closed_visibility.ppm");
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::SsgiRaw);
    frame(2).writePpm(outPrefix + "_ssgi_closed_raw.ppm");
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::None);
    frame(10);
    // the sealed room: the sky alone lights it through the walls, SSGI mostly not (the walls and the ceiling on
    // screen close the hemisphere; what is off screen is assumed as closed as what is on it)
    std::printf("  sealed room: floor %.3f (sky only %.3f)\n", lum(dark, corner), lum(closedSky, corner));
    CHECK(lum(dark, corner) < 0.75f * lum(closedSky, corner));  // (display values: about half the light)
    items.back().instance.color[3] = 1.0f;
    view.cut = true;
    const Image lit60 = frame(60);
    const Image lit120 = frame(60);
    lit120.writePpm(outPrefix + "_ssgi_glow.ppm");
    std::printf("  glowing box: floor next to it %.3f (lamp off %.3f), after 60 / 120 frames %.3f / %.3f; closed room corner %.3f (window open %.3f)\n",
                lum(lit120, nearLamp),
                lum(dark, nearLamp), lum(lit60, nearLamp), lum(lit120, nearLamp), lum(dark, nearPatch), lum(gi, nearPatch));
    CHECK(lum(dark, nearPatch) < 0.8f * lum(gi, nearPatch));  // the window closed: no sunlit patch bouncing light around
    CHECK(lum(lit120, nearLamp) > lum(dark, nearLamp) + 0.03f);
    CHECK(std::abs(lum(lit120, nearLamp) - lum(lit60, nearLamp)) < 0.03f + 0.05f * lum(lit60, nearLamp));

    // --- open ground: with SSGI about what the sky alone gives (no darkening twice), and a thin post in
    // front of a lit wall barely darkens the wall behind it
    items = {box({0, -0.1f, 0}, {200, 0.1f, 200}, 0.6f, 0.6f, 0.6f),
             box({0, 0, -6}, {12, 4, 0.5f}, 0.8f, 0.8f, 0.8f)};  // a wall facing the camera
    aim({0, 1.7f, 6}, {0, 1.2f, -6});
    view.lighting.sunDirection = normalize(Vec3{-0.4f, 0.8f, -0.2f});  // the wall in shadow: lit by the sky only
    view.environment.exposure.fixedEV = 13.0f;
    const Vec3 ground{3.5f, 0.0f, 2.0f}, wallSpot{0.0f, 1.5f, -5.74f};
    view.environment.ssgi.enabled = 0;
    view.cut = true;
    const Image openSky = frame(4);
    view.environment.ssgi.enabled = 1;
    view.cut = true;
    const Image openGi = frame(30);
    openGi.writePpm(outPrefix + "_ssgi_open.ppm");
    // the debug views of the same frame (the editor's Scene view > draw mode): light, visibility, history
    for (const auto& [mode, name] : {std::pair{SceneRenderer::ShadowDebugView::SsgiLight, "light"},
                                     std::pair{SceneRenderer::ShadowDebugView::SsgiVisibility, "visibility"},
                                     std::pair{SceneRenderer::ShadowDebugView::SsgiHistory, "history"}}) {
        scene.setShadowDebugView(mode);
        frame(2).writePpm(outPrefix + "_ssgi_debug_" + name + ".ppm");
    }
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::None);
    items.push_back(box({0, 0, -4.5f}, {0.12f, 3.5f, 0.12f}, 0.3f, 0.3f, 0.3f));  // a thin post 1.2 m in front of the wall
    view.cut = true;
    const Image post = frame(30);
    post.writePpm(outPrefix + "_ssgi_post.ppm");
    // the wall right behind the post, beside it (the post itself covers the point straight behind it)
    const Vec3 behind{0.35f, 1.5f, -5.74f};
    std::printf("  open ground %.3f (sky only %.3f), wall %.3f (sky only %.3f), behind a thin post %.3f (without it %.3f)\n", lum(openGi, ground),
                lum(openSky, ground), lum(openGi, wallSpot), lum(openSky, wallSpot), lum(post, behind), lum(openGi, behind));
    CHECK(std::abs(lum(openGi, ground) - lum(openSky, ground)) < 0.15f * lum(openSky, ground) + 0.02f);
    CHECK(lum(post, behind) > 0.85f * lum(openGi, behind));

    // --- the camera turning (90 degrees in 30 frames) in the room: the biggest change of brightness at
    // fixed points from one frame to the next (the camera's own motion changes pixels a little anyway)
    items = room;
    view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});
    view.environment.exposure.fixedEV = 12.0f;
    auto turn = [&](bool on) {
        view.environment.ssgi.enabled = on ? 1 : 0;
        view.cut = true;
        aim({-2.0f, 1.6f, -1.0f}, {2.0f, 1.0f, -1.0f});
        frame(30);
        float worst = 0.0f;
        const Vec3 probes[3] = {nearRed, nearPatch, {0.0f, 0.0f, -3.0f}};
        Image last = frame(1);
        for (int i = 1; i <= 30; ++i) {
            const float a = 0.5f * 3.14159265f * static_cast<float>(i) / 30.0f;
            aim({-2.0f, 1.6f, -1.0f}, {-2.0f + 4.0f * std::cos(a), 1.0f, -1.0f + 4.0f * std::sin(a)});
            const Image now = frame(1);
            for (const Vec3& p : probes) {
                int x, y;
                pixel(p, x, y);
                if (x < 4 || y < 4 || x >= int(W) - 4 || y >= int(H) - 4) continue;
                worst = std::max(worst, std::abs(lum(now, p) - lum(last, p)));
            }
            last = now;
        }
        return worst;
    };
    const float turnSky = turn(false), turnGi = turn(true);
    std::printf("  turning: biggest change between frames %.3f (sky only %.3f)\n", turnGi, turnSky);
    CHECK(turnGi < turnSky + 0.05f);
    (void)compat;
    view.environment.ssgi.enabled = 0;
}
