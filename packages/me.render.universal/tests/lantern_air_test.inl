// Included by RenderTests.cpp (needs its Image, readback, box, compileGraph and CHECK).
// Small bright things in dark air (shaders/ssgivolume.slang, shaders/fog.slang, docs/design/fog.md): two lanterns by a house at night, their
// glass hundreds of times brighter than anything around, in volumetric fog with global illumination, and through a pane like a windscreen.
// No bright patches in the air or on the pane, at rest or in motion, and no streak that a lantern leaves when the camera walks past it.
void testLanternsInFog(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("lanterns in the fog\n");
    using namespace me::shadergraph;
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    std::string error;
    Graph g = makeDefaultGraph(MaterialModel::Lit);
    g.find(g.master(false))->values[4] = {60.0f, 36.0f, 11.0f, 0};  // nits
    const MaterialHandle glow = scene.createMaterial(scene.createShader(compileGraph(app.device().caps(), g, "lantern"), &error), MaterialFile{});
    CHECK(glow != 0);

    SceneView view;
    view.fovY = 1.1f;
    view.nearPlane = 0.1f;
    view.farPlane = 2000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 0.7f, 0.5f});
    view.lighting.sunIntensity = 0.3f;  // the moon
    view.environment.sky.type = static_cast<int32_t>(SkyType::Gradient);
    GradientSkySettings& sky = view.environment.gradientSky;
    sky.top = {0.05f, 0.07f, 0.12f, 1};
    sky.middle = {0.09f, 0.12f, 0.17f, 1};
    sky.bottom = {0.05f, 0.06f, 0.08f, 1};
    sky.intensity = 3.2f;
    view.environment.sky.ambientIntensity = 1.5f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 1.6f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    view.environment.ssgi.enabled = 1;
    FogSettings& fog = view.environment.fog;
    fog.enabled = fog.volumetric = 1;
    fog.maxHeight = 300.0f;
    fog.meanFreePath = 100.0f;
    fog.anisotropy = 0.55f;
    fog.volumetricDistance = 160.0f;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::TAA;
    q.ssgiQuality = 3;
    scene.setQuality(q);

    const std::vector<DrawItem> village = {
        box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.12f, 0.09f, 0.06f),
        box({-2.5f, 0, -12}, {7, 3.2f, 5}, 0.10f, 0.05f, 0.03f),
        box({-14, 0, -20}, {5, 4, 5}, 0.05f, 0.07f, 0.03f),
    };
    std::vector<DrawItem> items = village;
    const Vec3 lanterns[2] = {{-2.6f, 2.5f, -5.0f}, {2.0f, 2.5f, -2.5f}};
    for (const Vec3& at : lanterns) {
        items.push_back(box({at.x, 0, at.z}, {0.14f, at.y - 0.12f, 0.14f}, 0.05f, 0.03f, 0.02f));
        items.push_back(box({at.x, at.y + 0.13f, at.z}, {0.36f, 0.05f, 0.36f}, 0.03f, 0.03f, 0.03f));
        items.push_back(box({at.x, at.y - 0.12f, at.z}, {0.25f, 0.25f, 0.25f}, 0.8f, 0.6f, 0.4f));
        items.back().material = glow;
        SceneLight lamp;
        lamp.id = items.size();
        lamp.position = at;
        lamp.color[1] = 0.55f;
        lamp.color[2] = 0.16f;
        lamp.intensity = 90.0f;
        lamp.range = 9.0f;
        view.lighting.lights.push_back(lamp);
    }
    Vec3 eye;
    auto look = [&](float yaw, Vec3 from) {
        eye = from;
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{std::sin(yaw), 0.14f, -std::cos(yaw)}, {0, 1, 0});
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

    // The picture in squares of 12 pixels (half a column of the GI's grid in the air): mean linear light, 1 = white. Only those where the
    // sky is behind the air, for every pose of the camera below: above the houses and lanterns, and between them.
    constexpr uint32_t kSquare = 12, kX = W / kSquare, kY = H / kSquare;
    using Squares = std::vector<float>;
    auto isAir = [](uint32_t x, uint32_t y) { return (x >= 1 && x < kX - 1 && y >= 2 && y < 18) || (x >= 44 && x < 53 && y >= 2 && y < 26); };
    auto squares = [&](const Image& img) {
        Squares s(size_t(kX) * kY);
        auto linear = [](uint8_t c) { return c <= 10 ? c / 255.0f / 12.92f : std::pow((c / 255.0f + 0.055f) / 1.055f, 2.4f); };
        for (uint32_t y = 0; y < kY * kSquare; ++y)
            for (uint32_t x = 0; x < kX * kSquare; ++x) {
                const uint8_t* px = &img.rgba[(size_t(y) * W + x) * 4];
                s[size_t(y / kSquare) * kX + x / kSquare] += (0.2126f * linear(px[0]) + 0.7152f * linear(px[1]) + 0.0722f * linear(px[2])) / float(kSquare * kSquare);
            }
        return s;
    };
    // the brightest spot: how much brighter a square is than those two columns of the grid away
    auto spot = [&](const Squares& s) {
        float worst = 0.0f;
        const int away = 4;
        for (int y = 0; y < int(kY); ++y)
            for (int x = 0; x < int(kX); ++x) {
                if (!isAir(x, y)) continue;
                float around = 0.0f;
                int count = 0;
                for (const auto& [dx, dy] : {std::pair{-away, 0}, std::pair{away, 0}, std::pair{0, -away}, std::pair{0, away}})
                    if (x + dx >= 0 && y + dy >= 0 && isAir(x + dx, y + dy)) {
                        around += s[size_t(y + dy) * kX + size_t(x + dx)];
                        ++count;
                    }
                if (count >= 3) worst = std::max(worst, s[size_t(y) * kX + size_t(x)] - around / float(count));
            }
        return worst;
    };
    auto difference = [&](const Squares& a, const Squares& b) {
        float worst = 0.0f;
        for (uint32_t y = 0; y < kY; ++y)
            for (uint32_t x = 0; x < kX; ++x)
                if (isAir(x, y)) worst = std::max(worst, std::abs(a[size_t(y) * kX + x] - b[size_t(y) * kX + x]));
        return worst;
    };

    // the same place reached in three ways: a cut and a while at rest, turning there, walking there
    struct Views {
        Squares still, turned, walked;
    };
    const Vec3 place{0, 1.7f, 2.0f};
    const int steps = 24;
    auto views = [&](const std::string& name) {
        Views v;
        look(0.0f, place);
        view.cut = true;
        const Image still = more(48);
        still.writePpm(outPrefix + "_lantern_" + name + "_still.ppm");
        v.still = squares(still);
        look(-0.4f, place);
        view.cut = true;
        more(24);
        for (int i = 1; i < steps; ++i) {
            look(-0.4f + 0.4f * float(i) / float(steps), place);
            more(1);
        }
        look(0.0f, place);
        const Image turned = more(1);
        turned.writePpm(outPrefix + "_lantern_" + name + "_turned.ppm");
        v.turned = squares(turned);
        look(0.0f, {1.6f, 1.7f, 2.0f});
        view.cut = true;
        more(24);
        for (int i = 1; i < steps; ++i) {
            look(0.0f, {1.6f - 1.6f * float(i) / float(steps), 1.7f, 2.0f});
            more(1);
        }
        look(0.0f, place);
        const Image walked = more(1);
        walked.writePpm(outPrefix + "_lantern_" + name + "_walked.ppm");
        v.walked = squares(walked);
        std::printf("  %s: the brightest spot %.4f at rest, %.4f turning, %.4f walking; against the picture at rest %.4f turning, %.4f walking\n", name.c_str(),
                    spot(v.still), spot(v.turned), spot(v.walked), difference(v.turned, v.still), difference(v.walked, v.still));
        return v;
    };
    auto check = [&](const Views& v, float limit) {
        CHECK(spot(v.still) < limit);
        CHECK(spot(v.turned) < limit);
        CHECK(spot(v.walked) < limit);
        CHECK(difference(v.turned, v.still) < limit);
        CHECK(difference(v.walked, v.still) < limit);
    };
    for (const bool gi : {true, false}) {
        view.environment.ssgi.enabled = gi ? 1 : 0;
        check(views(gi ? "fog" : "fog_without_gi"), 0.007f);  // (the sky there is 0.08, and a lantern does have a glow)
    }

    // The same on a pane in front of the camera, without fog: a windscreen takes the light in the air too. (Its alpha stays 1: only that
    // light is in the picture.)
    view.environment.ssgi.enabled = 1;
    fog.enabled = 0;
    Graph paneGraph = makeDefaultGraph(MaterialModel::Lit);
    paneGraph.settings.transparent = true;
    Node* master = paneGraph.find(paneGraph.master(false));
    master->values[0] = {0.8f, 0.8f, 0.8f, 0};
    master->values[3] = {0.1f, 0, 0, 0};
    const MaterialHandle pane = scene.createMaterial(scene.createShader(compileGraph(app.device().caps(), paneGraph, "lantern_pane"), &error), MaterialFile{});
    CHECK(pane != 0);
    const size_t count = items.size();
    auto withPane = [&](Vec3 at) {
        items.resize(count);
        items.push_back(box({at.x, at.y - 2.0f, at.z - 1.0f}, {6, 4, 0.01f}, 1, 1, 1));
        items.back().material = pane;
    };
    withPane(place);
    check(views("pane"), 0.004f);
    scene.destroyMaterial(pane);
    scene.destroyMaterial(glow);
}
