// Where surfaces take the light of their surroundings from (docs/design/base-light.md): objects that bring their own
// (DrawItem::light) in forward, deferred, with MSAA and with the GPU's culling, how screen-space GI goes on with it, the
// light modes and the Light Sources view. Included by RenderTests.cpp, inside its anonymous namespace.

void testBaseLight(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("where surfaces take their base light from\n");
    const uint32_t W = 480, H = 270;
    SceneView view;
    view.cameraPosition = {0, 5, 11};
    view.view = lookAt(view.cameraPosition, {0, 0.8f, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    constexpr float kLux = 10000.0f;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = kLux;
    for (int c = 0; c < 3; ++c) view.lighting.ambientSky[c] = view.lighting.ambientEquator[c] = view.lighting.ambientGround[c] = 1.0f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 12.0f;
    view.environment.bloom.intensity = 0.0f;
    // the same light from everywhere: `r`, `g`, `b` times what the AmbientLight above gives
    auto even = [&](float r, float g, float b, bool complete) {
        SurfaceLight l;
        l.complete = complete;
        const float color[3] = {r, g, b};
        for (int c = 0; c < 3; ++c) l.harmonics[0][c] = color[c] * kLux / 3.14159265f / 0.282095f;
        return l;
    };
    const SurfaceLight same = even(1, 1, 1, false), red = even(1.0f, 0.1f, 0.1f, false), complete = even(1, 1, 1, true);
    SurfaceLight fromAbove = even(0.5f, 0.5f, 0.5f, false);
    for (int c = 0; c < 3; ++c) fromAbove.harmonics[1][c] = fromAbove.harmonics[0][c] * 0.282095f / 0.488603f;  // up: twice the average, down: nothing

    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 48, 24));
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.6f, 0.6f, 0.6f)};
    constexpr int kSpheres = 5;
    auto sphereAt = [](int i) { return Vec3{(static_cast<float>(i) - 2.0f) * 2.4f, 0.5f, 1.0f}; };
    for (int i = 0; i < kSpheres; ++i) {
        DrawItem item = box(sphereAt(i), {1.8f, 1.8f, 1.8f}, 0.6f, 0.6f, 0.6f);
        item.mesh = sphere;
        items.push_back(item);
    }
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    scene.setShadowSettings(shadows);
    auto ran = [&](const char* name) {
        for (const RGPassInfo& p : scene.graph().passInfo())
            if (p.name == name && !p.culled) return true;
        return false;
    };
    uint32_t draws = 0;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    quality.ssgiQuality = 4;  // (what High was when the limits below were chosen: a small moving thing is found with fewer samples at the levels under it)
    auto picture = [&](int frames = 2, RenderPath path = RenderPath::ClusteredForward, GpuWork culling = GpuWork::Off) {
        const SceneRenderer::TargetHandle target = scene.createTarget();  // a new one: no history
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        scene.setQuality(quality);
        scene.setRenderPath(path);
        scene.setGpuCulling(culling);
        for (int f = 0; f < frames; ++f) {
            view.cut = f == 0;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        Image img = readback(app.device(), scene.colorImage(), W, H);
        CHECK(scene.activeRenderPath() == path);
        draws = scene.stats().drawCalls;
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
    auto lum = [](const std::array<float, 3>& c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; };
    struct Diff {
        double mean = 0;
        int max = 0;
        uint32_t off = 0;  // pixels with a channel off by more than 4 / 255
    };
    auto compare = [&](const Image& a, const Image& b) {
        Diff d;
        CHECK(a.rgba.size() == b.rgba.size());
        for (size_t i = 0; i + 3 < a.rgba.size() && i + 3 < b.rgba.size(); i += 4) {
            int worst = 0;
            for (size_t k = 0; k < 3; ++k) {
                const int v = std::abs(static_cast<int>(a.rgba[i + k]) - static_cast<int>(b.rgba[i + k]));
                d.mean += v;
                worst = std::max(worst, v);
            }
            d.max = std::max(d.max, worst);
            if (worst > 4) ++d.off;
        }
        d.mean /= static_cast<double>(W) * H * 3;
        return d;
    };

    // --- a record that says what the sky says changes nothing, and nothing is drawn for objects without one
    const Image plain = picture();
    const uint32_t plainDraws = draws;
    CHECK(!ran("Surface Lights"));
    CHECK(lum(at(plain, sphereAt(2))) > 0.1f);
    for (DrawItem& item : items) item.light = &same;
    const Image equal = picture();
    Diff d = compare(plain, equal);
    std::printf("  the sky's light from a record: mean %.4f, max %d\n", d.mean, d.max);
    CHECK(d.max <= 1);

    // --- each object its own light, still one draw for the spheres
    for (DrawItem& item : items) item.light = nullptr;
    items[2].light = &red;
    items[4].light = &fromAbove;
    const Image own = picture();
    own.writePpm(outPrefix + "_baselight_forward.ppm");
    CHECK(draws == plainDraws);
    CHECK(!ran("Surface Lights"));  // (nothing asks for it: forward knows it from the instance)
    const auto redSphere = at(own, sphereAt(1)), plainSphere = at(own, sphereAt(2));
    std::printf("  red light: %.3f %.3f %.3f, its neighbour %.3f %.3f %.3f\n", redSphere[0], redSphere[1], redSphere[2], plainSphere[0], plainSphere[1], plainSphere[2]);
    CHECK(redSphere[0] > 1.8f * redSphere[1]);
    CHECK(std::abs(plainSphere[0] - plainSphere[1]) < 0.02f);
    const float top = lum(at(own, sphereAt(3) + Vec3{0, 0.7f, 0.5f})), bottom = lum(at(own, sphereAt(3) + Vec3{0, -0.35f, 0.8f}));
    std::printf("  light from above: top %.3f, low %.3f\n", top, bottom);
    CHECK(top > 1.2f * bottom);

    // --- every way of drawing gives the same light
    constexpr bool deferred = true;  // (the tests link me.render.deferred)
    if (deferred) {
        const Image other = picture(2, RenderPath::Deferred);
        other.writePpm(outPrefix + "_baselight_deferred.ppm");
        CHECK(ran("Surface Lights"));
        d = compare(own, other);
        std::printf("  deferred: mean %.4f, max %d, %u pixels off by more than 4\n", d.mean, d.max, d.off);
        CHECK(d.off <= W * H / 1000 && d.mean < 0.2);
        if (!compat) {
            const Image culled = picture(2, RenderPath::Deferred, GpuWork::On);
            CHECK(ran("Surface Lights") && scene.lastCulledOnGpu());
            CHECK(culled.rgba == other.rgba);
        }
    }
    if (!compat) CHECK(picture(2, RenderPath::ClusteredForward, GpuWork::On).rgba == own.rgba);
    quality.antiAliasing = AntiAliasing::MSAA4;
    const Image smooth = picture();
    d = compare(own, smooth);
    CHECK(d.off < W * H / 20);  // (edges)
    if (deferred) {
        const Image other = picture(2, RenderPath::Deferred);
        d = compare(smooth, other);
        std::printf("  deferred with MSAA: mean %.4f, max %d, %u pixels off by more than 4\n", d.mean, d.max, d.off);
        CHECK(d.off <= W * H / 200 && d.mean < 0.3);
    }
    quality.antiAliasing = AntiAliasing::None;

    // --- the Light Sources view: each source its color, stripes over what waits for a bake
    items[5].waitsForBake = true;
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::LightSources);
    const Image sources = picture();
    scene.setShadowDebugView(SceneRenderer::ShadowDebugView::None);
    sources.writePpm(outPrefix + "_baselight_sources.ppm");
    CHECK(ran("Light Sources"));
    const auto skyColor = at(sources, sphereAt(2)), ownColor = at(sources, sphereAt(1));
    CHECK(skyColor[2] > 1.2f * skyColor[0]);
    CHECK(ownColor[1] > 1.2f * ownColor[0] && ownColor[1] > 1.2f * ownColor[2]);
    auto orange = [&](Vec3 p) {  // share of pixels around p in the stripes' color
        float x = 0, y = 0, depth = 0;
        projectToScreen(view.viewProj(), p, x, y, depth);
        int n = 0;
        for (int v = -9; v < 9; ++v)
            for (int u = -9; u < 9; ++u) {
                const uint8_t* px = &sources.rgba[(static_cast<size_t>(static_cast<int>(y * static_cast<float>(H)) + v) * W +
                                                   static_cast<size_t>(static_cast<int>(x * static_cast<float>(W)) + u)) * 4];
                n += px[0] > px[2] + 30;
            }
        return static_cast<float>(n) / (18.0f * 18.0f);
    };
    std::printf("  stripes: %.2f of the marked sphere, %.2f of another\n", orange(sphereAt(4)), orange(sphereAt(2)));
    CHECK(orange(sphereAt(4)) > 0.25f && orange(sphereAt(4)) < 0.75f);
    CHECK(orange(sphereAt(2)) == 0.0f);
    items[5].waitsForBake = false;

    // --- screen-space GI: a complete record has the still objects in it already, so between such objects it changes nothing;
    //     one that is not complete gets the near surroundings from the screen, like the sky's light
    {
        std::vector<DrawItem> corner = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.6f, 0.6f, 0.6f), box({0, 0, -2}, {12, 5, 0.3f}, 0.6f, 0.6f, 0.6f)};
        items = corner;
        const Vec3 crease{0, 0.02f, -1.6f};
        view.environment.ssgi.enabled = 1;
        const Image live = picture(24);
        CHECK(ran("SSGI Trace") && !ran("Surface Lights"));
        for (DrawItem& item : items) item.light = &same;
        const Image incomplete = picture(24);
        CHECK(ran("Surface Lights"));
        for (DrawItem& item : items) item.light = &complete;
        const Image baked = picture(24);
        view.environment.ssgi.enabled = 0;
        const Image without = picture();
        view.environment.ssgi.enabled = 1;
        live.writePpm(outPrefix + "_baselight_ssgi_live.ppm");
        baked.writePpm(outPrefix + "_baselight_ssgi_complete.ppm");
        const Diff filled = compare(live, incomplete), kept = compare(without, baked);
        std::printf("  SSGI, not complete: mean %.4f from the sky's; complete: mean %.4f, max %d from no SSGI; crease %.3f, live %.3f\n", filled.mean, kept.mean, kept.max,
                    lum(at(baked, crease)), lum(at(live, crease)));
        CHECK(filled.mean < 1.0);
        CHECK(kept.mean < 1.0 && kept.off < W * H / 200);
        CHECK(lum(at(live, crease)) < 0.95f * lum(at(baked, crease)));  // (live: the corner's own occlusion)
        // a moving red box in front of the wall: the baked floor next to it gets its color, far away nothing changes
        DrawItem mover = box({0, 0, 0.5f}, {2.0f, 2.0f, 0.5f}, 0.9f, 0.05f, 0.05f);
        items.push_back(mover);
        const Image moving = picture(24);
        moving.writePpm(outPrefix + "_baselight_ssgi_moving.ppm");
        const auto nearMover = at(moving, {0, 0, 1.25f}), before = at(baked, {0, 0, 1.25f});
        std::printf("  a moving red box: floor r/g %.3f (before %.3f), %.3f (before %.3f), far %.3f (before %.3f)\n", nearMover[0] / nearMover[1], before[0] / before[1],
                    lum(nearMover), lum(before), lum(at(moving, {-6, 0, 3})), lum(at(baked, {-6, 0, 3})));
        CHECK(nearMover[0] / nearMover[1] > 1.02f * before[0] / before[1]);
        CHECK(std::abs(lum(at(moving, {-6, 0, 3})) - lum(at(baked, {-6, 0, 3}))) < 0.02f);
        view.environment.ssgi.enabled = 0;
    }

    // --- light modes: they count only while the world shows baked light
    items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.6f, 0.6f, 0.6f), box({0, 0, 0}, {1, 3, 1}, 0.6f, 0.6f, 0.6f)};
    view.lighting.sunIntensity = 12000.0f;
    view.lighting.sunDirection = normalize(Vec3{1.0f, 1.2f, 0.4f});
    SceneLight lamp;
    lamp.id = 900;
    lamp.position = {4, 2, 3};
    lamp.color[0] = 0.1f, lamp.color[1] = 0.1f, lamp.color[2] = 1.0f;
    lamp.intensity = 4.0f * 3.14159265f * 30000.0f;
    lamp.range = 6.0f;
    lamp.castShadows = true;
    view.lighting.lights = {lamp};
    const Image live = picture();
    CHECK(scene.stats().shadowLights == 1);
    view.lighting.sunMode = LightMode::Baked;
    view.lighting.lights[0].mode = LightMode::Baked;
    CHECK(picture().rgba == live.rgba);  // no bake: live
    view.lighting.baked = true;
    const Image both = picture();
    CHECK(scene.stats().shadowLights == 0 && scene.stats().shadowCascades + scene.stats().shadowCascadesCached == 0);
    const Vec3 lampSpot{4, 0, 3}, sunSpot{-6, 0, 3}, shadowSpot{-1.8f, 0, -0.75f};
    CHECK(at(live, lampSpot)[2] > 1.05f * at(live, lampSpot)[0]);
    CHECK(lum(at(live, shadowSpot)) < 0.9f * lum(at(live, sunSpot)));
    std::printf("  baked sun and lamp: sun %.3f -> %.3f, lamp %.3f -> %.3f, shadow %.3f -> %.3f\n", lum(at(live, sunSpot)), lum(at(both, sunSpot)), lum(at(live, lampSpot)),
                lum(at(both, lampSpot)), lum(at(live, shadowSpot)), lum(at(both, shadowSpot)));
    CHECK(lum(at(both, sunSpot)) < 0.9f * lum(at(live, sunSpot)));
    CHECK(std::abs(at(both, lampSpot)[2] - at(both, lampSpot)[0]) < 0.02f);
    CHECK(std::abs(lum(at(both, shadowSpot)) - lum(at(both, sunSpot))) < 0.02f);
    view.lighting.lights.clear();
    view.lighting.sunIntensity = 0.0f;
    CHECK(compare(both, picture()).max <= 1);  // nothing of them is left
    if (deferred) {
        view.lighting.sunIntensity = 12000.0f;
        view.lighting.lights = {lamp};
        view.lighting.lights[0].mode = LightMode::Baked;
        CHECK(compare(both, picture(2, RenderPath::Deferred)).off <= W * H / 1000);
    }
    view.lighting.sunIntensity = 12000.0f;
    view.lighting.lights = {lamp};
    view.lighting.lights[0].mode = view.lighting.sunMode = LightMode::Mixed;
    CHECK(picture().rgba == live.rgba);  // their direct light is drawn

    app.device().waitIdle();
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}
