// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// Lamps that move with the camera in volumetric fog (shaders/fog.slang, docs/design/fog.md): the driver's view of a car at night, its two
// headlights in front of the cabin. The world around is the same everywhere, so the picture inside must not depend on the speed: the fog
// the lamps lit a moment ago, where the cabin is now, must not come in with it as two bright streaks.
void testDrivingInFog(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("driving in the fog\n");
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.2f;
    view.nearPlane = 0.05f;
    view.farPlane = 2000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 0.7f, 0.5f});
    view.lighting.sunIntensity = 0.05f;  // the moon
    view.environment.sky.type = static_cast<int32_t>(SkyType::Gradient);
    GradientSkySettings& sky = view.environment.gradientSky;
    sky.top = {0.05f, 0.07f, 0.12f, 1};
    sky.middle = {0.09f, 0.12f, 0.17f, 1};
    sky.bottom = {0.05f, 0.06f, 0.08f, 1};
    sky.intensity = 0.4f;
    view.environment.exposure.mode = 0;  // fixed
    view.environment.exposure.fixedEV = 1.6f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    FogSettings& fog = view.environment.fog;
    fog.enabled = fog.volumetric = 1;
    fog.maxHeight = 300.0f;
    fog.meanFreePath = 100.0f;
    fog.anisotropy = 0.55f;
    fog.volumetricDistance = 160.0f;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;  // (the boxes of the car are new ones every frame)
    scene.setQuality(q);

    std::vector<DrawItem> items;
    float along = 0.0f;  // how far the car has driven
    auto pose = [&] {
        const float z = -along;
        items = {
            box({0, -0.1f, z}, {400, 0.1f, 400}, 0.10f, 0.10f, 0.10f),
            box({0, 0.25f, z}, {1.5f, 0.05f, 1.8f}, 0.05f, 0.04f, 0.03f),              // the floor of the cabin
            box({0, 0.25f, z - 0.85f}, {1.5f, 0.70f, 0.12f}, 0.05f, 0.04f, 0.03f),     // the dashboard, down to the floor
            box({0, 0.80f, z - 1.35f}, {1.5f, 0.10f, 0.9f}, 0.10f, 0.02f, 0.02f),      // the bonnet
            box({-0.75f, 0.25f, z}, {0.05f, 0.75f, 1.8f}, 0.05f, 0.04f, 0.03f),
            box({0.75f, 0.25f, z}, {0.05f, 0.75f, 1.8f}, 0.05f, 0.04f, 0.03f),
        };
        view.lighting.lights.clear();
        for (const float side : {-1.0f, 1.0f}) {
            SceneLight lamp;
            lamp.id = side < 0 ? 1 : 2;
            lamp.type = LightType::Spot;
            lamp.position = Vec3{side * 0.55f, 0.65f, z - 1.8f};
            lamp.direction = normalize(Vec3{side * 0.03f, -0.028f, -1.0f});
            lamp.color[1] = 0.67f;
            lamp.color[2] = 0.30f;
            lamp.intensity = 130000.0f;
            lamp.range = 95.0f;
            lamp.innerAngle = 0.10f;
            lamp.outerAngle = 0.56f;
            lamp.castShadows = side < 0;
            view.lighting.lights.push_back(lamp);
        }
        const Vec3 eye{-0.3f, 1.15f, z + 0.25f};
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{0.25f, -0.62f, -1.0f}, {0, 1, 0});
    };
    // a while at this speed (m/s); the picture is taken while it moves
    auto drive = [&](float speed, int frames) {
        for (int i = 0; i < frames; ++i) {
            along += speed / 60.0f;
            pose();
            view.time += 1.0f / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    // Mean linear light (1 = white) of squares of 20 pixels. Below the row kInside everything is inside the car.
    constexpr uint32_t kSquare = 20, kX = W / kSquare, kInside = 12, kY = H / kSquare;
    auto squares = [&](const Image& img) {
        std::vector<float> s;
        auto linear = [](uint8_t c) { return c <= 10 ? c / 255.0f / 12.92f : std::pow((c / 255.0f + 0.055f) / 1.055f, 2.4f); };
        for (uint32_t sy = 0; sy < kY; ++sy)
            for (uint32_t sx = 0; sx < kX; ++sx) {
                float sum = 0.0f;
                for (uint32_t y = sy * kSquare; y < (sy + 1) * kSquare; ++y)
                    for (uint32_t x = sx * kSquare; x < (sx + 1) * kSquare; ++x) {
                        const uint8_t* px = &img.rgba[(size_t(y) * W + x) * 4];
                        sum += 0.2126f * linear(px[0]) + 0.7152f * linear(px[1]) + 0.0722f * linear(px[2]);
                    }
                s.push_back(sum / float(kSquare * kSquare));
            }
        return s;
    };
    view.cut = true;
    const Image parked = drive(0.0f, 48);
    parked.writePpm(outPrefix + "_driving_0.ppm");
    const std::vector<float> still = squares(parked);
    std::printf("  parked: up to %.4f inside the car\n", *std::max_element(still.begin() + kInside * kX, still.end()));
    for (const float speed : {2.0f, 8.0f, 17.0f, 40.0f}) {
        const Image moving = drive(speed, 40);
        moving.writePpm(outPrefix + "_driving_" + std::to_string(static_cast<int>(speed)) + ".ppm");
        const std::vector<float> s = squares(moving);
        float inside = 0.0f, anywhere = 0.0f;
        for (size_t i = 0; i < s.size(); ++i) {
            const float difference = std::abs(s[i] - still[i]);
            anywhere = std::max(anywhere, difference);
            if (i >= kInside * kX) inside = std::max(inside, difference);
        }
        std::printf("  %.0f m/s: up to %.4f off the parked car's picture inside, %.4f anywhere\n", speed, inside, anywhere);
        CHECK(inside < 0.002f);
        CHECK(anywhere < 0.02f);  // (the glow of the headlights outside is up to 0.38)
    }

    // Somebody beside the road: the car drives by, and its lights and their glow are where it is, with nothing left behind. A red lamp at
    // the back, seen in the fog as strongly as its fogIntensity says.
    auto beside = [&](float fogIntensity) {
        pose();
        for (SceneLight& lamp : view.lighting.lights) lamp.intensity = 3000.0f;
        SceneLight back;
        back.id = 3;
        back.position = Vec3{0.0f, 0.75f, -along + 1.4f};
        back.color[1] = 0.02f;
        back.color[2] = 0.01f;
        back.intensity = 60.0f;
        back.range = 5.5f;
        back.fogIntensity = fogIntensity;
        view.lighting.lights.push_back(back);
        const Vec3 eye{7.0f, 1.6f, -100.0f};
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{-1.0f, -0.05f, 0.0f}, {0, 1, 0});
    };
    auto watch = [&](float to, float speed, int frames, float fogIntensity) {
        for (int i = 0; i < frames; ++i) {
            along = to - speed / 60.0f * static_cast<float>(frames - 1 - i);
            beside(fogIntensity);
            view.time += 1.0f / 60.0f;
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
            view.cut = false;
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    auto off = [&](const std::vector<float>& a, const std::vector<float>& b) {
        float most = 0.0f;
        for (size_t i = 0; i < a.size(); ++i) most = std::max(most, std::abs(a[i] - b[i]));
        return most;
    };
    std::vector<float> stands[2];
    for (const float strength : {1.0f, 0.0f}) {
        view.cut = true;
        const Image there = watch(100.0f, 0.0f, 48, strength);
        there.writePpm(outPrefix + "_driving_beside_" + (strength > 0 ? "1" : "0") + ".ppm");
        stands[strength > 0 ? 0 : 1] = squares(there);
    }
    view.cut = true;
    const Image drivesBy = watch(100.0f, 17.0f, 40, 1.0f);
    drivesBy.writePpm(outPrefix + "_driving_by.ppm");
    const float left = off(squares(drivesBy), stands[0]);
    std::printf("  a car that drives by: up to %.4f off its picture at rest (glow up to %.4f)\n", left, *std::max_element(stands[0].begin(), stands[0].end()));
    CHECK(left < 0.012f);

    // half the strength: half of what the lamp adds to the air
    view.cut = true;
    const std::vector<float> half = squares(watch(100.0f, 0.0f, 48, 0.5f));
    size_t most = 0;
    for (size_t i = 0; i < half.size(); ++i)
        if (stands[0][i] - stands[1][i] > stands[0][most] - stands[1][most]) most = i;
    const float whole = stands[0][most] - stands[1][most], part = half[most] - stands[1][most];
    std::printf("  the red lamp in the fog: %.4f, at half strength %.4f\n", whole, part);
    CHECK(whole > 0.005f);
    CHECK(part > 0.4f * whole && part < 0.6f * whole);
}
