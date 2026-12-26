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
            // window frames: the renderer uses a frame's resource sets again only once the frame number has moved on
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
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
    CHECK(lum(gi, corner) > 0.12f);                       // (not black: light bounces around the room)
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
    items.back().instance.tint &= 0x00FFFFFFu;  // the lamp off (no emission)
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
    // the sealed room: the sky alone lights it through the walls, SSGI only partly (the walls and the ceiling on screen
    // close the hemisphere, what is off screen is judged by how the screen ends; gaps between the few far samples still
    // let some of it in: docs/design/ssgi.md section 19)
    std::printf("  sealed room: floor %.3f (sky only %.3f)\n", lum(dark, corner), lum(closedSky, corner));
    CHECK(lum(dark, corner) < 0.9f * lum(closedSky, corner));  // (display values: about 4/5 of the light)
    items.back().instance.tint |= 0xFF000000u;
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

// Stability in a game's conditions (the MultiShowcase atrium): temporal anti-aliasing (a jittered
// projection), automatic exposure, a room lit mostly by small sunlit patches, a box moving across
// the floor (with motion vectors) and one moving without them (a skinned character's animated parts:
// their motion vectors only follow the entity). Measured with the camera still, over frames after the
// history settled: how much the image changes from frame to frame (flicker, crawling blotches) and
// what the moving boxes leave behind (smearing), each against SSGI off.
void testScreenSpaceGIStability(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("screen-space global illumination: stability\n");
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {3.8f, 1.7f, 3.0f};
    view.view = lookAt(view.cameraPosition, {-3.5f, 0.6f, -2.5f}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{-0.6f, 0.35f, 0.75f});  // late afternoon: low, through the window
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 1;  // automatic, like the atrium
    view.environment.exposure.compensation = 0.4f;
    view.environment.ambientOcclusion.intensity = 1.0f;
    view.environment.bloom.intensity = 0.0f;
    const float wall = 0.85f;
    std::vector<DrawItem> room = {
        box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f),
        box({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f}, 0.8f, 0.77f, 0.7f),     // floor
        box({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f}, wall, wall, wall),       // ceiling
        box({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f}, wall, wall, wall),     // back wall
        box({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.75f, 0.1f, 0.07f),    // red wall
        box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, 0.12f, 0.6f, 0.15f),     // green wall
        box({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall),  // window wall
        box({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall),
        box({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),
        box({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),
        box({-2.0f, 0, -2.6f}, {1.6f, 1.6f, 1.6f}, wall, wall, wall),   // a block
        box({2.2f, 0, -1.8f}, {0.7f, 3.5f, 0.7f}, wall, wall, wall),    // a pillar
    };
    QualityLevel q;
    q.antiAliasing = AntiAliasing::TAA;
    q.ssgiQuality = 3;
    scene.setQuality(q);
    scene.setShadowSettings(ShadowSettings{});
    std::vector<DrawItem> items = room;
    auto frame = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            view.time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            // window frames: the renderer uses a frame's resource sets again only once the frame number has moved on
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    auto lumAt = [&](const Image& img, size_t i) {
        return (0.2126f * img.rgba[i * 4] + 0.7152f * img.rgba[i * 4 + 1] + 0.0722f * img.rgba[i * 4 + 2]) / 255.0f;
    };
    // the camera still: the mean change of a pixel from one frame to the next (relative to the mean
    // brightness) and the share of pixels that change by more than 4 / 255 (crawling blotches)
    struct Flicker {
        float mean = 0, big = 0;
    };
    auto flicker = [&](bool on, const char* name) {
        view.environment.ssgi.enabled = on ? 1 : 0;
        items = room;
        view.cut = true;
        frame(120);  // the exposure and the history settle
        Image last = frame(1);
        double diff = 0, sum = 0, big = 0;
        const size_t n = size_t(W) * H;
        for (int f = 0; f < 30; ++f) {
            const Image now = frame(1);
            if (f == 0) now.writePpm(outPrefix + "_ssgi_still_" + name + ".ppm");
            for (size_t i = 0; i < n; ++i) {
                const float d = std::abs(lumAt(now, i) - lumAt(last, i));
                diff += d;
                sum += lumAt(now, i);
                big += d > 4.0f / 255.0f ? 1.0 : 0.0;
            }
            last = now;
        }
        return Flicker{static_cast<float>(diff / std::max(sum, 1e-6)), static_cast<float>(big / (30.0 * n))};
    };
    const Flicker still0 = flicker(false, "off"), still1 = flicker(true, "on");
    std::printf("  camera still: change per frame %.4f of the brightness, pixels changing > 4/255: %.2f%% (SSGI off %.4f, %.2f%%)\n", still1.mean,
                100.0f * still1.big, still0.mean, 100.0f * still0.big);
    CHECK(still1.mean < still0.mean * 1.5f + 0.002f);
    CHECK(still1.big < still0.big + 0.005f);

    // a box sliding across the floor through the sunlit patch (with motion vectors), and one beside it
    // without them; afterwards the floor where they passed must look like before (no trail)
    auto slide = [&](bool on, const char* name) {
        view.environment.exposure.mode = 0;  // (fixed: the eye adapting to the boxes would be measured too)
        view.environment.exposure.fixedEV = 10.0f;
        view.environment.ssgi.enabled = on ? 1 : 0;
        items = room;
        view.cut = true;
        const Image before = frame(120);
        DrawItem mover = box({0, 0, 0}, {0.6f, 1.2f, 0.6f}, 0.9f, 0.5f, 0.3f);
        mover.entity = 4242;
        DrawItem ghost = box({0, 0, 0}, {0.5f, 1.0f, 0.5f}, 0.3f, 0.5f, 0.9f);  // no entity: no motion vectors
        for (int f = 0; f <= 60; ++f) {
            const float x = -3.5f + 7.0f * static_cast<float>(f) / 60.0f;
            mover.instance.position[0] = x;
            mover.instance.position[2] = 1.5f;
            ghost.instance.position[0] = -x;
            ghost.instance.position[2] = 0.0f;
            items = room;
            items.push_back(mover);
            items.push_back(ghost);
            const Image img = frame(1);
            if (f == 30) img.writePpm(outPrefix + "_ssgi_moving_" + name + ".ppm");
        }
        items = room;
        const size_t n = size_t(W) * H;
        auto change = [&](const Image& img) {
            double diff = 0;
            for (size_t i = 0; i < n; ++i) diff += std::abs(lumAt(img, i) - lumAt(before, i));
            return static_cast<float>(diff / n);
        };
        // crawling blotches: the change from one frame to the next minus its average over 41 x 41 pixels (a room
        // settling back evenly changes slowly and smoothly; spots that come and go do not), over the 16 frames
        // after the boxes left
        auto spots = [&](const Image& a, const Image& b) {
            std::vector<double> sat((size_t(W) + 1) * (H + 1), 0.0);
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x)
                    sat[(y + 1) * (W + 1) + x + 1] = lumAt(b, y * W + x) - lumAt(a, y * W + x) + sat[y * (W + 1) + x + 1] +
                                                     sat[(y + 1) * (W + 1) + x] - sat[y * (W + 1) + x];
            double sum = 0;
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x) {
                    const uint32_t x0 = x >= 20 ? x - 20 : 0, y0 = y >= 20 ? y - 20 : 0, x1 = std::min(W, x + 21), y1 = std::min(H, y + 21);
                    const double box = (sat[y1 * (W + 1) + x1] - sat[y0 * (W + 1) + x1] - sat[y1 * (W + 1) + x0] + sat[y0 * (W + 1) + x0]) /
                                       double((x1 - x0) * (y1 - y0));
                    sum += std::abs(lumAt(b, y * W + x) - lumAt(a, y * W + x) - box);
                }
            return sum / n;
        };
        Image last = frame(4);  // 4 frames after they left
        last.writePpm(outPrefix + "_ssgi_trail_" + name + ".ppm");
        const float after4 = change(last);
        double crawl = 0;
        for (int f = 0; f < 16; ++f) {
            Image now = frame(1);
            crawl += spots(last, now);
            last = std::move(now);
        }
        view.environment.exposure.mode = 1;
        return std::array<float, 3>{after4, change(last), static_cast<float>(crawl / 16.0)};
    };
    const auto trail0 = slide(false, "off"), trail1 = slide(true, "on");
    std::printf("  after two boxes slid across: mean change 4 / 20 frames later %.4f / %.4f, crawling spots %.5f (SSGI off %.4f / %.4f, %.5f)\n",
                trail1[0], trail1[1], trail1[2], trail0[0], trail0[1], trail0[2]);
    // (the bounce light settles over a few frames: what lags is the light the boxes took away)
    CHECK(trail1[1] < trail0[1] + 0.025f);
    CHECK(trail1[2] < trail0[2] * 2.5f + 0.0005f);  // (Medium on Compat / WebGPU: one direction per pixel, a little more grain)

    // how fast it follows a change of the light: the window closed in the settled room; frames until the
    // image is within 2 / 255 of where it ends up (fixed exposure: only the lighting changes)
    constexpr int kReact = 200;
    auto react = [&](bool on) {
        view.environment.exposure.mode = 0;
        view.environment.exposure.fixedEV = 10.0f;
        view.environment.ssgi.enabled = on ? 1 : 0;
        items = room;
        view.cut = true;
        frame(120);
        items[8].instance.scale[1] = 3.5f;  // the window closed
        std::vector<Image> seq;
        for (int f = 0; f < kReact; ++f) seq.push_back(frame(1));
        const Image settled = frame(120);
        const size_t n = size_t(W) * H;
        int frames = kReact;
        for (int f = kReact - 1; f >= 0; --f) {
            double diff = 0;
            for (size_t i = 0; i < n; ++i) diff += std::abs(lumAt(seq[f], i) - lumAt(settled, i));
            if (diff / n > 2.0 / 255.0) break;
            frames = f + 1;
        }
        view.environment.exposure.mode = 1;
        return frames;
    };
    const int react0 = react(false), react1 = react(true);
    std::printf("  the window closed: settled after %d frames (SSGI off %d)\n", react1, react0);

    // the camera going round the room (a third-person camera following a player: 70 degrees in 80 frames):
    // the history is reprojected all the time and new parts of the room come into view. Smoke: the image\x27s
    // fine detail (each pixel against its 9 x 9 average) over what the room has without SSGI
    auto orbit = [&](bool on, const char* name) {
        view.environment.ssgi.enabled = on ? 1 : 0;
        items = room;
        const Vec3 center{0.0f, 0.8f, -0.5f};
        auto place = [&](float a) {
            view.cameraPosition = {center.x + 4.2f * std::sin(a), 1.7f, center.z + 4.2f * std::cos(a)};
            view.view = lookAt(view.cameraPosition, center, {0, 1, 0});
        };
        place(0.3f);
        view.cut = true;
        frame(90);
        double detail = 0;
        int counted = 0;
        for (int f = 1; f <= 80; ++f) {
            place(0.3f - 1.22f * static_cast<float>(f) / 80.0f);
            const Image img = frame(1);
            if (f == 50) img.writePpm(outPrefix + "_ssgi_orbit_" + name + ".ppm");
            if (f < 20) continue;
            std::vector<double> sat((size_t(W) + 1) * (H + 1), 0.0);
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x)
                    sat[(y + 1) * (W + 1) + x + 1] = lumAt(img, y * W + x) + sat[y * (W + 1) + x + 1] + sat[(y + 1) * (W + 1) + x] - sat[y * (W + 1) + x];
            double sum = 0;
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x) {
                    const uint32_t x0 = x >= 4 ? x - 4 : 0, y0 = y >= 4 ? y - 4 : 0, x1 = std::min(W, x + 5), y1 = std::min(H, y + 5);
                    const double box = (sat[y1 * (W + 1) + x1] - sat[y0 * (W + 1) + x1] - sat[y1 * (W + 1) + x0] + sat[y0 * (W + 1) + x0]) /
                                       double((x1 - x0) * (y1 - y0));
                    sum += std::abs(lumAt(img, y * W + x) - box);
                }
            detail += sum / (double(W) * H);
            ++counted;
        }
        return static_cast<float>(detail / counted);
    };
    const float orbit0 = orbit(false, "off"), orbit1 = orbit(true, "on");
    std::printf("  the camera going round: fine detail %.4f (SSGI off %.4f)\n", orbit1, orbit0);
    CHECK(orbit1 < orbit0 + 0.003f);
    CHECK(react1 <= 170);  // (the room is lit by its bounces alone, and each waits for the last: docs/design/ssgi.md, sections 20.3 and 23)

    // the MultiShowcase atrium (its Atrium.scene in boxes: a room with a red and a green wall, side windows, a
    // skylight, a block, a pillar, a bench, a rug, a player) seen by a third-person camera: no rings on the floor.
    // (Far samples at a fixed distance drew rings around every bright patch and every object: the floor's structure
    // at a scale of tens of pixels, its 9 x 9 average against its 61 x 61 average, was 0.017 against 0.002 without
    // SSGI; now the light's own grain, about 0.010)
    {
        const float w = 0.91f;
        items = {
            box({0, -0.2f, -8}, {48, 0.2f, 48}, 0.49f, 0.51f, 0.47f),          // courtyard
            box({0, 0, -16}, {12, 0.05f, 16}, 0.85f, 0.82f, 0.76f),          // room floor
            box({0, 0, -24.2f}, {12.8f, 6, 0.4f}, w, w, w),                  // back wall
            box({-4.1f, 0, -7.8f}, {4.6f, 6, 0.4f}, w, w, w), box({4.1f, 0, -7.8f}, {4.6f, 6, 0.4f}, w, w, w),
            box({0, 3.2f, -7.8f}, {3.6f, 2.8f, 0.4f}, w, w, w),
            box({-6.2f, 0, -16}, {0.4f, 1.2f, 16}, 0.72f, 0.15f, 0.1f), box({-6.2f, 4.2f, -16}, {0.4f, 1.8f, 16}, 0.72f, 0.15f, 0.1f),
            box({-6.2f, 1.2f, -21.5f}, {0.4f, 3, 5}, 0.72f, 0.15f, 0.1f), box({-6.2f, 1.2f, -10.5f}, {0.4f, 3, 5}, 0.72f, 0.15f, 0.1f),
            box({6.2f, 0, -16}, {0.4f, 1.2f, 16}, 0.18f, 0.6f, 0.23f), box({6.2f, 4.2f, -16}, {0.4f, 1.8f, 16}, 0.18f, 0.6f, 0.23f),
            box({6.2f, 1.2f, -21.5f}, {0.4f, 3, 5}, 0.18f, 0.6f, 0.23f), box({6.2f, 1.2f, -10.5f}, {0.4f, 3, 5}, 0.18f, 0.6f, 0.23f),
            box({0, 6, -21.1f}, {12.8f, 0.3f, 6.6f}, w, w, w), box({0, 6, -10.9f}, {12.8f, 0.3f, 6.2f}, w, w, w),
            box({-3.95f, 6, -16}, {4.9f, 0.3f, 4}, w, w, w), box({3.95f, 6, -16}, {4.9f, 0.3f, 4}, w, w, w),
            box({-2.5f, 0.05f, -20.5f}, {2, 2, 2}, w, w, w), box({3, 0.05f, -18}, {0.8f, 4.5f, 0.8f}, w, w, w),
            box({0, 0.05f, -22.6f}, {5, 0.6f, 1.2f}, 0.88f, 0.63f, 0.13f), box({0, 0.05f, -15}, {4, 0.02f, 3}, 0.18f, 0.53f, 0.87f),
            box({0, 0.05f, -12.5f}, {0.6f, 1.4f, 0.5f}, 0.6f, 0.2f, 0.2f),   // the player
        };
        view.lighting.sunDirection = normalize(Vec3{-0.75f, 0.5f, 0.3f});  // afternoon: through the west window
        view.cameraPosition = {0.0f, 3.12f, -8.34f};
        view.view = lookAt(view.cameraPosition, {0.0f, 0.9f, -14.0f}, {0, 1, 0});
        view.farPlane = 4000.0f;
        view.environment.ssgi.enabled = 1;
        view.environment.exposure.mode = 1;
        view.cut = true;
        auto rings = [&](const Image& img) {
            std::vector<double> sat((size_t(W) + 1) * (H + 1), 0.0);
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x)
                    sat[(y + 1) * (W + 1) + x + 1] = lumAt(img, y * W + x) + sat[y * (W + 1) + x + 1] + sat[(y + 1) * (W + 1) + x] - sat[y * (W + 1) + x];
            auto avg = [&](uint32_t x, uint32_t y, uint32_t r) {
                const uint32_t x0 = x >= r ? x - r : 0, y0 = y >= r ? y - r : 0, x1 = std::min(W, x + r + 1), y1 = std::min(H, y + r + 1);
                return (sat[y1 * (W + 1) + x1] - sat[y0 * (W + 1) + x1] - sat[y1 * (W + 1) + x0] + sat[y0 * (W + 1) + x0]) / double((x1 - x0) * (y1 - y0));
            };
            double sum = 0;
            size_t count = 0;
            for (uint32_t y = H * 72 / 100; y < H * 98 / 100; ++y)  // the floor in front of the player
                for (uint32_t x = W * 5 / 100; x < W * 95 / 100; ++x, ++count) sum += std::abs(avg(x, y, 4) - avg(x, y, 30));
            return static_cast<float>(sum / std::max<size_t>(count, 1));
        };
        const Image atriumOn = frame(150);
        atriumOn.writePpm(outPrefix + "_ssgi_atrium_on.ppm");
        view.environment.ssgi.enabled = 0;
        const Image atriumOff = frame(30);
        std::printf("  the atrium: floor structure %.4f (SSGI off %.4f)\n", rings(atriumOn), rings(atriumOff));
        CHECK(rings(atriumOn) < 0.013f);
    }
    view.environment.ssgi.enabled = 0;
}
