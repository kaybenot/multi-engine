// Included by RenderTests.cpp (needs its Image, readback, box, compileGraph and CHECK).
// Transparent surfaces while a global illumination method runs (shaders/ssgivolume.slang, docs/design/ssgi.md, section 24).
// They are not in the depth prepass, so screen-space GI has no light for them; they must take that of the surfaces around
// them and not the open sky's: a room with a window, in it a card seen as an opaque and as a transparent surface, and a
// smooth pane, which reflects what is around it. In the open they must keep the sky. Without a flicker while the camera moves.
void testGiOnTransparent(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("global illumination on transparent surfaces\n");
    using namespace me::shadergraph;
    const uint32_t W = 640, H = 360;
    scene.ensureTarget(W, H);
    std::string error;
    auto material = [&](const std::string& name, float smoothness, bool transparent) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        g.settings.transparent = transparent;
        g.find(g.master(false))->values[3] = {smoothness, 0, 0, 0};  // (alpha stays 1: only the light may differ)
        const MaterialHandle m = scene.createMaterial(scene.createShader(compileGraph(app.device().caps(), g, "gi_" + name), &error), MaterialFile{});
        CHECK(m != 0);
        return m;
    };
    const MaterialHandle matte = material("matte", 0.1f, false), matteThrough = material("matte_through", 0.1f, true);
    const MaterialHandle smooth = material("smooth", 0.95f, false), smoothThrough = material("smooth_through", 0.95f, true);

    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, 1.0f});
    view.lighting.sunIntensity = 100000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 9.0f;  // (the room is dark: at 12 the cards were 3 of 255)
    view.environment.bloom.intensity = 0.0f;
    view.environment.ssgi.enabled = 1;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    q.ssgiQuality = 3;
    scene.setQuality(q);

    std::vector<DrawItem> items;
    auto frame = [&](int frames) {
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
    auto passRan = [&]() {
        for (const RGPassInfo& p : scene.graph().passInfo())
            if (p.name == "GI Volume" && !p.culled) return true;
        return false;
    };
    // the mean brightness of a square around a point (0..1, as the picture has it)
    auto lum = [&](const Image& img, Vec3 p) {
        float sx = 0, sy = 0, depth = 0;
        CHECK(projectToScreen(view.viewProj(), p, sx, sy, depth));
        const int cx = static_cast<int>(sx * float(W)), cy = static_cast<int>(sy * float(H));
        CHECK(cx >= 6 && cy >= 6 && cx < int(W) - 6 && cy < int(H) - 6);
        double sum = 0;
        for (int y = cy - 5; y <= cy + 5; ++y)
            for (int x = cx - 5; x <= cx + 5; ++x) {
                const uint8_t* px = &img.rgba[(size_t(y) * W + size_t(x)) * 4];
                sum += 0.2126 * px[0] + 0.7152 * px[1] + 0.0722 * px[2];
            }
        return static_cast<float>(sum / (121.0 * 255.0));
    };
    auto look = [&](Vec3 eye, Vec3 target) {
        view.cameraPosition = eye;
        view.view = lookAt(eye, target, {0, 1, 0});
        view.cut = true;
    };
    const float wall = 0.6f;
    const std::vector<DrawItem> room = {
        box({0, -0.4f, 0}, {200, 0.1f, 200}, 0.45f, 0.5f, 0.35f),      // ground outside
        box({0, -0.3f, 0}, {10.6f, 0.3f, 8.6f}, wall, wall, wall),      // floor
        box({0, 3.5f, 0}, {10.6f, 0.3f, 8.6f}, wall, wall, wall),       // ceiling
        box({0, 0, -4.15f}, {10.6f, 3.5f, 0.3f}, wall, wall, wall),     // back wall
        box({-5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, wall, wall, wall),      // left wall
        box({5.15f, 0, 0}, {0.3f, 3.5f, 8.6f}, wall, wall, wall),       // right wall
        box({-3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall),  // window wall, left of the window
        box({3.25f, 0, 4.15f}, {3.5f, 3.5f, 0.3f}, wall, wall, wall),   // right of it
        box({0, 0, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),       // below
        box({0, 2.5f, 4.15f}, {3.0f, 1.0f, 0.3f}, wall, wall, wall),    // above
    };
    const DrawItem card = box({-1.0f, 0.8f, -3.0f}, {1.2f, 1.2f, 0.02f}, wall, wall, wall);  // facing the camera, a meter off the back wall
    const DrawItem pane = box({1.6f, 0.8f, -3.9f}, {1.2f, 1.2f, 0.02f}, 0.02f, 0.02f, 0.02f);  // on the back wall
    const Vec3 onCard{-1.0f, 1.4f, -2.99f}, onPane{1.6f, 1.4f, -3.89f};
    auto inRoom = [&](MaterialHandle cardMaterial, MaterialHandle paneMaterial) {
        items = room;
        items.push_back(card);
        items.back().material = cardMaterial;
        items.push_back(pane);
        items.back().material = paneMaterial;
        look({0.6f, 1.6f, 1.5f}, {0.2f, 1.3f, -4.0f});
        return frame(40);
    };
    const Image opaque = inRoom(matte, smooth);
    CHECK(!passRan());  // (nothing transparent: nothing to pay for)
    const Image through = inRoom(matteThrough, smoothThrough);
    CHECK(passRan() == !compat);
    opaque.writePpm(outPrefix + "_gi_opaque.ppm");
    through.writePpm(outPrefix + "_gi_transparent.ppm");
    view.environment.ssgi.enabled = 0;
    const Image sky = inRoom(matteThrough, smoothThrough);
    CHECK(!passRan());
    sky.writePpm(outPrefix + "_gi_transparent_off.ppm");
    view.environment.ssgi.enabled = 1;
    std::printf("  in a room: a matte card %.3f, transparent %.3f (with the sky's light %.3f); a smooth pane %.3f, transparent %.3f (%.3f)\n", lum(opaque, onCard),
                lum(through, onCard), lum(sky, onCard), lum(opaque, onPane), lum(through, onPane), lum(sky, onPane));
    if (!compat) {
        CHECK(std::abs(lum(through, onCard) - lum(opaque, onCard)) < 0.2f * lum(opaque, onCard));
        CHECK(lum(through, onCard) < 0.75f * lum(sky, onCard));
        CHECK(lum(through, onPane) < 0.5f * lum(sky, onPane));
    }

    // the camera moving past: how much the cards change from one frame to the next, the transparent one against the opaque
    auto moving = [&](MaterialHandle cardMaterial) {
        inRoom(cardMaterial, smooth);
        Image last = frame(1);
        float worst = 0.0f;
        for (int i = 1; i <= 24; ++i) {
            const float x = 0.6f + 0.02f * float(i);
            view.cameraPosition = {x, 1.6f, 1.5f};
            view.view = lookAt(view.cameraPosition, {x - 0.4f, 1.3f, -4.0f}, {0, 1, 0});
            const float before = lum(last, onCard);
            last = frame(1);
            worst = std::max(worst, std::abs(lum(last, onCard) - before));
        }
        return worst;
    };
    const float movingOpaque = moving(matte), movingThrough = moving(matteThrough);
    std::printf("  the camera moving: the card changes by %.4f a frame at most, transparent by %.4f\n", movingOpaque, movingThrough);
    CHECK(movingThrough < movingOpaque + 0.006f);  // (about one step of 255 more)

    // in the open: a card and a pane standing on the ground, which do have the sky
    auto inTheOpen = [&](bool gi, MaterialHandle cardMaterial, MaterialHandle paneMaterial) {
        view.environment.ssgi.enabled = gi ? 1 : 0;
        view.environment.exposure.fixedEV = 14.5f;
        items = {room[0], box({-1.0f, 0.3f, -3.0f}, {1.2f, 1.2f, 0.02f}, wall, wall, wall), box({1.6f, 0.3f, -3.0f}, {1.2f, 1.2f, 0.02f}, 0.02f, 0.02f, 0.02f)};
        items[1].material = cardMaterial;
        items[2].material = paneMaterial;
        look({0.3f, 1.6f, 1.5f}, {0.3f, 1.0f, -4.0f});
        return frame(30);
    };
    const Vec3 outsideCard{-1.0f, 0.9f, -2.99f}, outsidePane{1.6f, 0.9f, -2.99f};
    view.lighting.sunDirection = normalize(Vec3{0.25f, 0.55f, -1.0f});  // (from behind them: the sky lights this side)
    const Image openSky = inTheOpen(false, matteThrough, smoothThrough), openGi = inTheOpen(true, matteThrough, smoothThrough), openOpaque = inTheOpen(true, matte, smooth);
    openGi.writePpm(outPrefix + "_gi_transparent_open.ppm");
    std::printf("  in the open: a matte card %.3f (opaque %.3f, without GI %.3f), a smooth pane %.3f (%.3f, %.3f)\n", lum(openGi, outsideCard), lum(openOpaque, outsideCard),
                lum(openSky, outsideCard), lum(openGi, outsidePane), lum(openOpaque, outsidePane), lum(openSky, outsidePane));
    if (!compat) CHECK(std::abs(lum(openGi, outsideCard) - lum(openOpaque, outsideCard)) < 0.2f * lum(openOpaque, outsideCard));
    CHECK(std::abs(lum(openGi, outsidePane) - lum(openSky, outsidePane)) < 0.25f * lum(openSky, outsidePane));

    // A mesh with normals that are no numbers (made in code from the cross product of a quad without area) somewhere in the picture: the
    // grid asks the whole picture, and one such pixel was enough to turn the reflections of every pane in it white or black (section 36).
    MeshData broken;
    for (int i = 0; i < 4; ++i) {
        MeshVertex v{};
        v.position[0] = (i & 1) ? 0.5f : -0.5f;
        v.position[1] = (i & 2) ? 1.0f : 0.0f;
        for (float& n : v.normal) n = std::numeric_limits<float>::quiet_NaN();
        v.color = 0xffffffffu;
        broken.vertices.push_back(v);
    }
    broken.indices = {0, 1, 2, 1, 3, 2, 0, 2, 1, 1, 2, 3};  // (seen from both sides)
    computeBounds(broken);
    const MeshHandle brokenMesh = scene.addMesh(broken);
    auto paneFrom = [&](float side, bool withBroken) {
        inTheOpen(true, matteThrough, smoothThrough);
        if (withBroken) {
            items.push_back(box({0.3f, 0.2f, -3.0f}, {0.2f, 0.2f, 1.0f}, 0.5f, 0.5f, 0.5f));
            items.back().mesh = brokenMesh;
        }
        look({0.3f, 1.6f, -3.0f + side * 4.5f}, {0.3f, 1.0f, -3.0f - side});
        const Image img = frame(30);
        if (withBroken) img.writePpm(outPrefix + (side > 0.0f ? "_gi_transparent_broken_front.ppm" : "_gi_transparent_broken_back.ppm"));
        return lum(img, {1.6f, 0.9f, -3.0f + side * 0.01f});
    };
    for (const float side : {1.0f, -1.0f}) {
        const float clean = paneFrom(side, false), beside = paneFrom(side, true);
        std::printf("  a pane from the %s: %.3f, with broken normals in the picture %.3f\n", side > 0.0f ? "front" : "back", clean, beside);
        CHECK(std::abs(beside - clean) < 0.02f + 0.1f * clean);
    }
    view.environment.ssgi.enabled = 0;
    for (const MaterialHandle m : {matte, matteThrough, smooth, smoothThrough}) scene.destroyMaterial(m);
}
