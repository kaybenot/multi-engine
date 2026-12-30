// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// What fog remembers of the last frames when a lamp was not there or was another one (shaders/fog.slang, docs/design/fog.md): a dark
// room at night, the headlights of a parked car in front of its window. The air of the room is lit by the beam through the window and by
// nothing else, whatever happens to the lamps: the history must not bring what the headlights would give without the wall.
void testLampsAndFogHistory(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("lamps that come and go in the fog\n");
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.1f;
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
    view.environment.exposure.fixedEV = 3.6f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    FogSettings& fog = view.environment.fog;
    fog.enabled = fog.volumetric = 1;
    fog.maxHeight = 300.0f;
    fog.meanFreePath = 60.0f;
    fog.anisotropy = 0.55f;
    fog.volumetricDistance = 160.0f;
    scene.setShadowSettings(ShadowSettings{});
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    scene.setQuality(q);

    const std::vector<DrawItem> items = {
        box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.10f, 0.10f, 0.10f),
        // a room of 8 x 8 m, its front (z = -4) with a window of 2 x 1 m
        box({-2.5f, 0, -4}, {3, 3, 0.2f}, 0.05f, 0.04f, 0.03f),
        box({2.5f, 0, -4}, {3, 3, 0.2f}, 0.05f, 0.04f, 0.03f),
        box({0, 0, -4}, {2, 0.9f, 0.2f}, 0.05f, 0.04f, 0.03f),
        box({0, 1.9f, -4}, {2, 1.1f, 0.2f}, 0.05f, 0.04f, 0.03f),
        box({-4, 0, 0}, {0.2f, 3, 8.2f}, 0.05f, 0.04f, 0.03f),
        box({4, 0, 0}, {0.2f, 3, 8.2f}, 0.05f, 0.04f, 0.03f),
        box({0, 0, 4}, {8, 3, 0.2f}, 0.05f, 0.04f, 0.03f),
        box({0, 3, 0}, {8.4f, 0.2f, 8.4f}, 0.05f, 0.04f, 0.03f),
    };
    struct Pose {
        float yaw = 0.35f;      // of the camera, to the right of the window
        float rock = 0.0f;      // m: the car on its springs
        float headlights = 1.0f;
        float bulb = 0.0f;      // of a weak lamp in the room
        float torch = 0.0f;     // in the hand of who looks: it goes where the camera goes
    } pose;
    uint64_t bulbId = 3;
    auto place = [&] {
        view.lighting.lights.clear();
        for (const float side : {-1.0f, 1.0f}) {
            SceneLight lamp;
            lamp.id = side < 0 ? 1 : 2;
            lamp.type = LightType::Spot;
            lamp.position = Vec3{side * 0.55f, 0.9f + pose.rock, -14.0f};
            lamp.direction = Vec3{0.0f, 0.03f, 1.0f};
            lamp.color[1] = 0.67f;
            lamp.color[2] = 0.30f;
            lamp.intensity = 130000.0f * pose.headlights;
            lamp.range = 95.0f;
            lamp.innerAngle = 0.10f;
            lamp.outerAngle = 0.56f;
            lamp.castShadows = true;
            view.lighting.lights.push_back(lamp);
        }
        SceneLight bulb;
        bulb.id = bulbId;
        bulb.position = Vec3{2.0f, 2.4f, -1.0f};
        bulb.intensity = 20.0f * pose.bulb;
        bulb.range = 3.0f;
        view.lighting.lights.push_back(bulb);
        const Vec3 eye{-1.5f, 1.6f, 3.0f};
        if (pose.torch > 0.0f) {
            SceneLight torch;
            torch.id = 5;
            torch.type = LightType::Spot;
            torch.direction = normalize(Vec3{std::sin(pose.yaw), -0.05f, -std::cos(pose.yaw)});
            torch.position = eye + torch.direction * 0.22f - Vec3{0, 0.18f, 0};
            torch.color[1] = 0.87f;
            torch.color[2] = 0.66f;
            torch.intensity = 100000.0f * pose.torch;
            torch.range = 46.0f;
            torch.innerAngle = 0.14f;
            torch.outerAngle = 0.44f;
            torch.fogIntensity = 0.008f;
            view.lighting.lights.push_back(torch);
        }
        view.cameraPosition = eye;
        view.view = lookAt(eye, eye + Vec3{std::sin(pose.yaw), -0.05f, -std::cos(pose.yaw)}, {0, 1, 0});
    };
    // Mean linear light (1 = white) of squares of 20 pixels.
    constexpr uint32_t kSquare = 20, kX = W / kSquare, kY = H / kSquare;
    using Squares = std::vector<float>;
    auto squares = [&](const Image& img) {
        Squares s(size_t(kX) * kY);
        auto linear = [](uint8_t c) { return c <= 10 ? c / 255.0f / 12.92f : std::pow((c / 255.0f + 0.055f) / 1.055f, 2.4f); };
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                const uint8_t* px = &img.rgba[(size_t(y) * W + x) * 4];
                s[size_t(y / kSquare) * kX + x / kSquare] += (0.2126f * linear(px[0]) + 0.7152f * linear(px[1]) + 0.0722f * linear(px[2])) / float(kSquare * kSquare);
            }
        return s;
    };
    auto frame = [&](const char* name = nullptr) {
        place();
        view.time += 1.0f / 60.0f;
        view.deltaTime = 1.0f / 60.0f;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        view.cut = false;
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        if (name) img.writePpm(outPrefix + "_lamps_" + name + ".ppm");
        return squares(img);
    };
    auto rest = [&](int frames) {
        view.cut = true;
        for (int i = 0; i < frames; ++i) frame();
    };
    // The truth: the same without a history, the average of all 16 places of a cell. How much brighter than that is the picture?
    auto truth = [&](const char* name) {
        const float blend = fog.temporalBlend;
        fog.temporalBlend = 0.0f;
        Squares sum(size_t(kX) * kY);
        for (int i = 0; i < 16; ++i) {
            const Squares s = frame(i ? nullptr : name);
            for (size_t k = 0; k < s.size(); ++k) sum[k] += s[k] / 16.0f;
        }
        fog.temporalBlend = blend;
        return sum;
    };
    auto brighter = [&](const Squares& s, const Squares& than) {
        float most = 0.0f;
        for (size_t i = 0; i < s.size(); ++i) most = std::max(most, s[i] - than[i]);
        return most;
    };
    auto report = [&](const char* what, float value, float limit) {
        std::printf("  %-52s up to %.4f brighter than it is (limit %.3f)\n", what, value, limit);
        CHECK(value < limit);
    };

    rest(1);
    const Squares dark = truth("truth");
    std::printf("  the room without a history: up to %.4f\n", *std::max_element(dark.begin(), dark.end()));
    rest(48);
    report("at rest", brighter(frame("rest"), dark), 0.02f);

    // the engine runs: the lamps shake by half a millimeter
    float worst = 0.0f;
    for (int i = 0; i < 48; ++i) {
        pose.rock = (i & 1) ? 0.0005f : 0.0f;
        worst = std::max(worst, brighter(frame(i == 47 ? "shaking" : nullptr), dark));
    }
    pose.rock = 0.0f;
    report("the car shakes", worst, 0.02f);

    // a weak bulb is switched on in a corner: nothing but its own light comes
    pose.bulb = 1.0f;
    const Squares withBulb = truth("bulb_truth");
    pose.bulb = 0.0f;
    rest(32);
    pose.bulb = 1.0f;
    worst = 0.0f;
    for (int i = 0; i < 6; ++i) worst = std::max(worst, brighter(frame(i == 0 ? "bulb" : nullptr), withBulb));
    report("a bulb is switched on", worst, 0.02f);
    // it blinks
    worst = 0.0f;
    for (int i = 0; i < 32; ++i) {
        pose.bulb = (i / 4) & 1 ? 1.0f : 0.02f;
        worst = std::max(worst, brighter(frame(i == 31 ? "blinks" : nullptr), withBulb));
    }
    report("a bulb blinks", worst, 0.02f);
    // the game makes it anew every frame instead of keeping it: the same lamp, the same picture
    pose.bulb = 1.0f;
    rest(32);
    worst = 0.0f;
    for (int i = 0; i < 48; ++i) {
        pose.bulb = 1.0f;
        bulbId = 100 + static_cast<uint64_t>(i);
        worst = std::max(worst, brighter(frame(i == 47 ? "made_anew" : nullptr), withBulb));
    }
    bulbId = 3;
    report("a bulb is made anew every frame", worst, 0.02f);
    // it grows from a tenth to its full light, some percent a frame (a game that sets its lamps by what the eye is used to)
    pose.bulb = 0.1f;
    rest(32);
    worst = 0.0f;
    for (int i = 0; i < 40; ++i) {
        pose.bulb = std::min(1.0f, pose.bulb * 1.08f);
        worst = std::max(worst, brighter(frame(i == 31 ? "grows" : nullptr), withBulb));
    }
    pose.bulb = 0.0f;
    report("a bulb grows", worst, 0.02f);

    // the headlights are switched on
    pose.headlights = 0.0f;
    rest(32);
    pose.headlights = 1.0f;
    worst = 0.0f;
    for (int i = 0; i < 6; ++i) worst = std::max(worst, brighter(frame(i == 1 ? "headlights" : nullptr), dark));
    report("the headlights are switched on", worst, 0.03f);

    // turning: the strip that comes into view has no history, and must look like the rest; also while the lamps shake and a bulb grows
    const float to = pose.yaw;
    for (const bool lively : {false, true}) {
        pose.yaw = to - 0.6f;
        pose.bulb = lively ? 0.3f : 0.0f;
        rest(32);
        for (int i = 1; i <= 6; ++i) {
            pose.yaw = to - 0.6f + 0.1f * float(i);
            pose.rock = lively && (i & 1) ? 0.003f : 0.0f;
            if (lively) pose.bulb = std::min(1.0f, pose.bulb * 1.25f);
            if (i < 6) frame();
        }
        const Squares turned = frame(lively ? "turned_lively" : "turned");
        report(lively ? "turning, lamps shake and grow" : "turning", brighter(turned, lively ? withBulb : dark), 0.03f);
        std::printf("    and up to %.4f darker\n", brighter(lively ? withBulb : dark, turned));
    }
    pose = {};

    // the same with a torch in the hand: it turns with the camera, what the headlights light does not
    pose.torch = 1.0f;
    for (const bool lively : {false, true})
        for (const float way : {-1.0f, 1.0f}) {
            pose.yaw = to;
            pose.rock = 0.0f;
            const Squares torchlit = truth(lively || way > 0 ? nullptr : "torch_truth");
            pose.yaw = to + 0.6f * way;
            rest(32);
            for (int i = 1; i < 20; ++i) {
                pose.yaw = to + 0.6f * way * (1.0f - 0.05f * float(i));
                pose.rock = lively && (i & 1) ? 0.003f : 0.0f;
                frame();
            }
            pose.yaw = to;
            const std::string name = std::string("torch") + (lively ? "_lively" : "") + (way > 0 ? "_left" : "_right");
            const Squares turned = frame(name.c_str());
            report(name.c_str(), brighter(turned, torchlit), 0.03f);
            std::printf("    and up to %.4f darker\n", brighter(torchlit, turned));
        }
    pose = {};

    // a second camera in the same frame (a car's mirror), drawn first, with other lamps before it: each has its own lamps of the last frame
    auto mirrored = [&](bool other) {
        const SceneRenderer::TargetHandle mirror = scene.createTarget();
        Squares seen;
        float unlike = 0.0f;
        for (int i = 0; i < 40; ++i) {
            pose.rock = (i & 1) ? 0.003f : 0.0f;
            place();
            view.time += 1.0f / 60.0f;
            SceneView away = view;
            away.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{0, -0.05f, 1}, {0, 1, 0});
            SceneLight lamp;
            lamp.id = 4;
            lamp.position = Vec3{0, 1.5f, 3.0f + ((i & 1) ? 0.01f : 0.0f)};
            lamp.intensity = 0.01f;
            lamp.range = 2.0f;
            away.lighting.lights.assign(1, lamp);
            view.cut = away.cut = i == 0;
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
                scene.setTarget(mirror);
                scene.ensureTarget(W, H);
                scene.render(cmd, frameIndex, view, items);
                scene.setTarget(0);
                if (other) scene.render(cmd, frameIndex, away, items);
            });
            scene.setTarget(mirror);
            const Image img = readback(app.device(), scene.colorImage(), W, H);
            scene.setTarget(0);
            if (i == 39) img.writePpm(outPrefix + (other ? "_lamps_mirror.ppm" : "_lamps_mirror_alone.ppm"));
            const Squares s = squares(img);
            if (i >= 24) unlike = std::max({unlike, brighter(s, seen.empty() ? s : seen), brighter(seen.empty() ? s : seen, s)});
            seen = s;
        }
        view.cut = false;
        pose = {};
        scene.destroyTarget(mirror);
        return unlike;  // from one frame to the next
    };
    const float alone = mirrored(false), both = mirrored(true);
    std::printf("  a mirror changes by up to %.4f a frame, and by %.4f with another camera in the frame\n", alone, both);
    CHECK(both < alone * 1.5f + 0.002f);
}
