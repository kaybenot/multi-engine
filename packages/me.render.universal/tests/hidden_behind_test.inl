// Included by RenderTests.cpp (needs its Image, readback, box, readShaderWords and CHECK).
// What a surface hides must not show on it. A big alpha-clipped sheet fills the picture (a curtain; the picture lies inside
// what its mask keeps), with a fence and shelves behind it or nothing at all: the effects that read the depth prepass
// (ambient occlusion, screen-space GI, contact shadows) must give the same picture. Without the sheet's depth in the
// prepass they shade the things behind it; without its normal they take theirs (docs/design/ssgi.md §2.2).
//
// Then the air in front of a dark wall that reaches below the horizon: no edge where the view passes the horizon, and none
// of it in front of a wall as near as one of a room.
void testHiddenBehind(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("what is behind a surface, and the air at the horizon\n");
    const uint32_t W = 320, H = 180;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 5000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 0.6f, 1.0f});
    view.lighting.sunIntensity = 20000.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 13.0f;
    view.environment.bloom.intensity = 0.0f;
    MaterialHandle clipped = 0;
    {
        const std::string suffix = rhi::shaderFileSuffix(app.device().caps());
        auto stage = [&](const char* entry) { return readShaderWords(std::string(ME_SHADER_DIR) + "/defaultclip." + entry + suffix); };
        CompiledShader s;
        s.name = "Default (alpha clip)";
        s.state.alphaClip = true;
        s.state.cull = CullMode::Off;
        s.vertexSpirv = stage("vsMain");
        s.fragmentSpirv = stage("psMain");
        s.shadowSpirv = stage("psShadow");
        if (const ShaderHandle h = scene.createShader(s)) clipped = scene.createMaterial(h, MaterialFile{});
        CHECK(clipped != 0);
    }
    ShadowSettings shadows;
    shadows.contact.enabled = true;
    scene.setShadowSettings(shadows);
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    q.contactShadowSteps = 12;
    q.ssgiQuality = 3;
    scene.setQuality(q);
    std::vector<DrawItem> items;
    auto frame = [&](int frames) {
        view.cut = true;
        view.time = 0.0f;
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
    view.cameraPosition = {0, 10, 1.5f};
    view.view = lookAt(view.cameraPosition, {0.3f, 10.2f, 0}, {0, 1, 0});
    DrawItem sheet = box({0, 0, 0}, {20, 20, 0.02f}, 0.8f, 0.2f, 0.15f);
    sheet.material = clipped;
    std::vector<DrawItem> behind;
    for (int i = -8; i <= 8; ++i) behind.push_back(box({float(i) * 0.25f, 8, -0.3f}, {0.06f, 4, 0.06f}, 0.5f, 0.5f, 0.5f));
    for (int i = -4; i <= 4; ++i) behind.push_back(box({0, 10 + float(i) * 0.3f, -0.45f}, {6, 0.08f, 0.3f}, 0.5f, 0.5f, 0.5f));
    behind.push_back(box({0, 7, -1.0f}, {10, 6, 0.2f}, 0.5f, 0.5f, 0.5f));
    struct Case {
        const char* name;
        float ao;
        int32_t ssgi;
    };
    for (const Case& c : {Case{"ambient occlusion", 1.0f, 0}, Case{"screen-space GI", 0.0f, 1}, Case{"contact shadows alone", 0.0f, 0}}) {
        view.environment.ambientOcclusion.intensity = c.ao;
        view.environment.ssgi.enabled = c.ssgi;
        items = {sheet};
        const Image alone = frame(12);
        items = behind;
        items.push_back(sheet);
        const Image hiding = frame(12);
        hiding.writePpm(outPrefix + "_hidden_behind_" + (c.ssgi ? "ssgi" : c.ao > 0 ? "ao" : "contact") + ".ppm");
        int worst = 0;
        double sum = 0, light = 0;
        for (size_t i = 0; i < alone.rgba.size(); ++i) {
            if (i % 4 == 3) continue;
            const int d = std::abs(int(alone.rgba[i]) - int(hiding.rgba[i]));
            worst = std::max(worst, d);
            sum += d;
            light += alone.rgba[i];
        }
        const double count = double(alone.rgba.size()) * 0.75;
        std::printf("  %s: differs by %.3f of 255 on average, %d at most (the sheet: %.1f)\n", c.name, sum / count, worst, light / count);
        CHECK(light / count > 10.0);
        CHECK(sum / count < 0.1 && worst <= 4);
    }

    // a dark wall that also covers what is below the horizon, with the air in front of it and without
    view.environment.ambientOcclusion.intensity = 0.0f;
    view.environment.ssgi.enabled = 0;
    view.environment.exposure.fixedEV = 12.0f;
    view.lighting.sunIntensity = 100000.0f;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 1.0f, -0.3f});  // (behind the wall)
    view.cameraPosition = {0, 2, 0};
    view.view = lookAt(view.cameraPosition, {0, 2, -10}, {0, 1, 0});
    auto wallAt = [&](float distance) {
        items = {box({0, -1500, -distance}, {8000, 3000, 1}, 0, 0, 0)};
        view.environment.physicalSky.aerialPerspective = 0.0f;
        const Image without = frame(4);
        view.environment.physicalSky.aerialPerspective = 1.0f;
        const Image with = frame(4);
        with.writePpm(outPrefix + "_air_" + std::to_string(static_cast<int>(distance)) + "m.ppm");
        std::vector<double> rows(H);  // how much brighter the air makes each row
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x)
                for (size_t c = 0; c < 3; ++c) rows[y] += double(with.rgba[(size_t(y) * W + x) * 4 + c]) - without.rgba[(size_t(y) * W + x) * 4 + c];
            rows[y] /= W * 3.0;
        }
        return rows;
    };
    const std::vector<double> far = wallAt(1000.0f), near = wallAt(10.0f);
    double step = 0;
    for (uint32_t y = H / 2 - 20; y < H / 2 + 20; ++y) step = std::max(step, std::abs(far[y + 1] - far[y]));
    std::printf("  the air before a wall 1 km away: %.1f of 255 above the horizon, %.1f below it, largest step between two rows %.2f; 10 m away: %.2f\n",
                far[H / 2 - 20], far[H / 2 + 20], step, near[H / 2 - 20]);
    CHECK(far[H / 2 - 20] > 5.0);  // (there is air to see)
    CHECK(step < 1.0);
    CHECK(far[H / 2 + 20] > 0.8 * far[H / 2 - 20]);
    CHECK(std::abs(near[H / 2 - 20]) < 0.1);
}
