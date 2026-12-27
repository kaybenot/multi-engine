// Motion blur (docs/design/motion-blur.md) against what an open shutter really sees: the mean of many sharp pictures, taken
// one after another while it is open. And the automatic focus of the depth of field in the same hall.
// Included by RenderTests.cpp, inside its anonymous namespace.

struct MotionCase {
    const char* name;
    float turn;          // of the camera, degrees a second
    Vec3 walk;           // of the camera, m a second
    Vec3 box;            // of the box in the middle, m a second
    float most;          // how far from an open shutter at most
    float mostSmoothed;  // the same with MSAA, TAA or SMAA, which smooth edges the mean of sharp pictures has too
    int twigs = 0;       // 1: thin dark things close to the camera instead of the box, 2: a crown of them, bright leaves at many distances
};

// A hall of colored bricks, columns to both sides, a striped box in the middle that can move.
std::vector<DrawItem> motionBlurScene(Vec3 box, int twigs = 0) {
    std::vector<DrawItem> items;
    uint32_t entity = 1;
    const auto put = [&](Vec3 p, Vec3 size, Rgb color) {
        DrawItem it;
        it.instance.position[0] = p.x, it.instance.position[1] = p.y, it.instance.position[2] = p.z;
        it.instance.scale[0] = size.x, it.instance.scale[1] = size.y, it.instance.scale[2] = size.z;
        it.instance.tint = packTint(color[0], color[1], color[2]);
        it.entity = entity++;
        items.push_back(it);
    };
    for (int i = 0; twigs == 2 && i < 2400; ++i) {
        const float a = static_cast<float>(i) * 2.39996323f, r = std::sqrt((static_cast<float>(i) + 0.5f) / 2400.0f), thick = 0.006f + 0.003f * static_cast<float>(i % 5);
        const float length = 0.12f + 0.04f * static_cast<float>(i % 7), away = 2.0f + 3.0f * static_cast<float>((i * 37) % 101) / 101.0f;
        const Vec3 size = i % 3 == 0 ? Vec3{length, thick, thick} : i % 3 == 1 ? Vec3{thick, length, thick} : Vec3{0.05f + thick * 3, 0.04f + thick * 2, thick};
        const Rgb color = i % 3 != 2 ? Rgb{0.05f, 0.035f, 0.02f} : i % 2 ? Rgb{0.35f, 0.8f, 0.15f} : Rgb{0.08f, 0.25f, 0.04f};
        put({std::cos(a) * r * 0.9f * away, 1.5f + std::sin(a) * r * 0.5f * away, -away}, size, color);
    }
    for (int i = 0; twigs == 1 && i < 220; ++i) {
        const float a = static_cast<float>(i) * 2.39996323f, r = std::sqrt((static_cast<float>(i) + 0.5f) / 220.0f), thick = 0.004f + 0.002f * static_cast<float>(i % 5);
        const float length = 0.1f + 0.03f * static_cast<float>(i % 7);
        const Vec3 size = i % 3 == 0 ? Vec3{length, thick, thick} : i % 3 == 1 ? Vec3{thick, length, thick} : Vec3{0.02f + thick * 2, 0.02f + thick * 2, thick};
        put({std::cos(a) * r * 1.3f, 1.5f + std::sin(a) * r * 0.8f, -1.5f - 0.05f * static_cast<float>(i % 13)}, size, i % 3 == 2 ? Rgb{0.1f, 0.3f, 0.04f} : Rgb{0.05f, 0.035f, 0.02f});
    }
    for (int i = 0; !twigs && i < 5; ++i) put({box.x, box.y + 0.3f * static_cast<float>(i), box.z}, {0.9f, 0.3f, 0.9f}, i & 1 ? Rgb{0.9f, 0.25f, 0.1f} : Rgb{0.9f, 0.85f, 0.7f});
    for (int x = -12; x < 12; ++x)
        for (int z = -14; z < 2; ++z) put({static_cast<float>(x) + 0.5f, -0.2f, static_cast<float>(z)}, {1, 0.2f, 1}, (x + z) & 1 ? Rgb{0.5f, 0.45f, 0.4f} : Rgb{0.15f, 0.17f, 0.2f});
    for (int x = -24; x < 24; ++x)
        for (int y = 0; y < 14; ++y) {
            const float shade = 0.25f + 0.5f * static_cast<float>((x * 7 + y * 13 + 400) % 11) / 11.0f;
            put({static_cast<float>(x) * 0.5f + (y & 1 ? 0.25f : 0.0f), static_cast<float>(y) * 0.4f, -14}, twigs ? Vec3{0.5f, 0.4f, 0.5f} : Vec3{0.46f, 0.36f, 0.5f}, {shade, shade * 0.8f, shade * 0.6f});
        }
    for (int i = 0; i < 5; ++i)
        for (const float side : {-3.0f, 3.0f}) put({side, 0, -1.0f - 2.5f * static_cast<float>(i)}, {0.5f, 5, 0.5f}, i & 1 ? Rgb{0.2f, 0.35f, 0.6f} : Rgb{0.75f, 0.7f, 0.6f});
    return items;
}

// The motion blur, or (focus) the automatic focus of the depth of field.
void testMotionBlur(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool focus = false) {
    std::printf(focus ? "automatic focus\n" : "motion blur\n");
    const uint32_t W = 960, H = 540;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.sunDirection = normalize(Vec3{0.4f, 0.7f, 0.8f});
    view.lighting.ambientIntensity = 0.3f;
    view.environment.exposure.mode = static_cast<int32_t>(ExposureMode::Fixed);
    view.environment.exposure.fixedEV = 14.5f;
    view.environment.tonemapping.mode = static_cast<int32_t>(TonemapMode::None);
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    ShadowSettings noShadows;
    noShadows.enabled = false;
    scene.setShadowSettings(noShadows);

    Mat4 lensPoint = Mat4::identity();  // where on the lens the picture is taken from
    // the picture at a moment
    const auto draw = [&](const MotionCase& c, float at, float dt, bool cut) {
        const Vec3 eye = Vec3{0, 1.6f, 1.0f} + c.walk * at;
        const float yaw = c.turn * at * 3.14159265f / 180.0f;
        view.cameraPosition = eye;
        view.view = lensPoint * lookAt(eye, eye + Vec3{std::sin(yaw), -0.05f, -std::cos(yaw)}, {0, 1, 0});
        view.time += std::max(dt, 0.001f);
        view.deltaTime = dt;
        view.cut = cut;
        const std::vector<DrawItem> items = motionBlurScene(Vec3{0, 0, -4} + c.box * at, c.twigs);
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
    };
    const auto read = [&] {
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        Pixels p(size_t{W} * H);
        for (size_t i = 0; i < p.size(); ++i)
            for (size_t k = 0; k < 3; ++k) p[i][k] = srgbToLinear(static_cast<float>(image.rgba[i * 4 + k]) / 255.0f);
        return p;
    };
    // a game at so many frames a second that arrives at the moment 0
    const auto play = [&](const MotionCase& c, float fps, int frames) {
        for (int i = frames; i >= 0; --i) draw(c, -static_cast<float>(i) / fps, 1.0f / fps, i == frames);
        return read();
    };
    const auto quality = [&](AntiAliasing aa, bool blur) {
        QualityLevel q;
        q.antiAliasing = aa;
        q.motionBlur = blur;
        scene.setQuality(q);
    };
    const auto save = [&](const Pixels& p, const std::string& name) { writeDofPicture(p, W, H, outPrefix + "_mb_" + name + ".ppm"); };
    // how much a pixel differs from the mean of the pixels around it, where the shutter's picture is smooth
    const auto grainOf = [&](const Pixels& p, const Pixels& smooth) {
        double sum = 0;
        size_t n = 0;
        for (uint32_t y = 1; y + 1 < H; ++y)
            for (uint32_t x = 1; x + 1 < W; ++x) {
                const size_t i = size_t{y} * W + x;
                const auto off = [&](const Pixels& q) { return linearToSrgb(q[i][1]) - 0.25f * (linearToSrgb(q[i - 1][1]) + linearToSrgb(q[i + 1][1]) + linearToSrgb(q[i - W][1]) + linearToSrgb(q[i + W][1])); };
                if (std::abs(off(smooth)) > 0.004f) continue;
                sum += std::abs(off(p)) * 255.0f;
                ++n;
            }
        return static_cast<float>(sum / static_cast<double>(std::max<size_t>(n, 1)));
    };

    // how many pixels stand out as thin upright lines where an open shutter sees none: the outlines of what has moved on
    const auto linesOf = [&](const Pixels& p, const Pixels& smooth) {
        size_t lines = 0;
        const auto depth = [&](const Pixels& q, size_t i) { return 255.0f * (std::min(linearToSrgb(q[i - 2][1]), linearToSrgb(q[i + 2][1])) - linearToSrgb(q[i][1])); };
        for (uint32_t y = 60; y < 420; ++y)
            for (uint32_t x = 60; x < W - 60; ++x) lines += depth(p, size_t{y} * W + x) > 6.0f && depth(smooth, size_t{y} * W + x) < 2.0f;
        return lines;
    };

    MotionBlurSettings& mb = view.environment.motionBlur;
    const float open = 1.0f / 60.0f;  // half a frame of 30 a second
    const MotionCase cases[] = {
        {"turn", 120, {}, {}, 2.8f, 4.0f},
        {"walk", 0, {0, 0, -4}, {}, 3.8f, 6.2f},
        {"box", 0, {}, {5, 0, 0}, 0.9f, 6.8f},
        {"follow", 0, {5, 0, 0}, {5, 0, 0}, 2.7f, 5.2f},
        {"turn_box", -90, {}, {4, 1, 0}, 3.0f, 4.2f},
        {"twigs", 0, {4, 0, 0}, {}, 4.0f, 4.0f, 1},
        {"crown", 0, {9, 0, 0}, {}, 5.8f, 5.6f, 2},
    };
    for (const MotionCase& c : focus ? std::span<const MotionCase>() : std::span<const MotionCase>(cases)) {
        mb = {};
        quality(c.twigs ? AntiAliasing::MSAA4 : AntiAliasing::None, false);
        const int kParts = 48;
        Pixels shutter(size_t{W} * H);
        for (int i = 0; i < kParts; ++i) {
            draw(c, ((static_cast<float>(i) + 0.5f) / static_cast<float>(kParts) - 0.5f) * open, 0.01f, true);
            const Pixels p = read();
            for (size_t k = 0; k < p.size(); ++k)
                for (size_t j = 0; j < 3; ++j) shutter[k][j] += p[k][j] / static_cast<float>(kParts);
        }
        save(shutter, std::string(c.name) + "_shutter");
        const Pixels sharp = play(c, 60, 2);
        save(sharp, std::string(c.name) + "_sharp");
        std::printf("  %-9s without %.2f from an open shutter;", c.name, dofError(sharp, shutter));
        mb.intensity = 0.5f;
        quality(AntiAliasing::None, true);
        Pixels slow;
        for (const float fps : {30.0f, 60.0f, 144.0f, 300.0f}) {
            const Pixels blurred = play(c, fps, static_cast<int>(fps / 20.0f) + 1);
            save(blurred, std::string(c.name) + "_" + std::to_string(static_cast<int>(fps)));
            const float error = dofError(blurred, shutter), grain = grainOf(blurred, shutter);
            std::printf(" %.0f fps %.2f (grain %.2f)", fps, error, grain);
            CHECK(error < c.most);
            CHECK(grain < 1.0f);
            // as much at every frame rate (it used to be a part of one frame's way: next to nothing at 144 a second)
            if (fps == 30.0f) slow = blurred;
            CHECK(dofError(blurred, slow) < 1.0f);
        }
        for (const auto& [aa, name] : {std::pair{AntiAliasing::MSAA4, "msaa"}, {AntiAliasing::TAA, "taa"}, {AntiAliasing::SMAA, "smaa"}}) {
            quality(aa, true);
            const Pixels blurred = play(c, 144, 12);
            save(blurred, std::string(c.name) + "_" + name);
            const float error = dofError(blurred, shutter);
            std::printf(", %s %.2f", name, error);
            if (c.twigs) {
                std::printf(" (%zu pixels of outlines)", linesOf(blurred, shutter));
                // (twigs: 1400 with TAA when the wall beside a twig kept its share of the twig's color; crown: 5000 with MSAA when
                // what is partly hidden by something nearer stayed sharp)
                CHECK(linesOf(blurred, shutter) < (c.twigs == 1 ? 800u : 2200u));
            }
            CHECK(error < c.mostSmoothed);
        }
        // the deferred path, and a picture drawn smaller and upscaled (the way of a pixel is then in pixels of the large one)
        const RenderPath pathBefore = scene.renderPath();
        scene.setRenderPath(RenderPath::Deferred);
        quality(AntiAliasing::None, true);
        const Pixels deferred = play(c, 144, 12);
        CHECK(scene.activeRenderPath() == RenderPath::Deferred);
        scene.setRenderPath(pathBefore);
        QualityLevel scaled;
        scaled.antiAliasing = AntiAliasing::TAA;
        scaled.renderScale = 0.67f;
        scene.setQuality(scaled);
        const Pixels upscaled = play(c, 144, 12);
        save(upscaled, std::string(c.name) + "_upscaled");
        if (c.twigs) {
            std::printf(", upscaled %zu pixels of outlines", linesOf(upscaled, shutter));
            CHECK(linesOf(upscaled, shutter) < (c.twigs == 1 ? 900u : 1600u));
        }
        std::printf(", deferred %.2f, upscaled %.2f\n", dofError(deferred, shutter), dofError(upscaled, shutter));
        std::fflush(stdout);
        CHECK(dofError(deferred, shutter) < c.most);
        CHECK(dofError(upscaled, shutter) < c.mostSmoothed + 2.5f);
    }

    const MotionCase still{"still", 0, {}, {}, 0, 0};
    if (!focus) {
        // a camera and things that stand still: the same picture as without
        quality(AntiAliasing::None, false);
        const Pixels without = play(still, 60, 4);
        const float dither = dofError(play(still, 60, 5), without);  // (another one every frame)
        quality(AntiAliasing::None, true);
        const float stands = dofError(play(still, 60, 4), without);
        // a cut to another place is no movement
        draw({"jump", 0, {}, {}, 0, 0}, 0, 1.0f / 60.0f, false);
        draw({"jump", 0, {0, 0, 60}, {}, 0, 0}, -1.0f / 60.0f, 1.0f / 60.0f, true);
        const Pixels cut = read();
        quality(AntiAliasing::None, false);
        draw({"jump", 0, {0, 0, 60}, {}, 0, 0}, -1.0f / 60.0f, 1.0f / 60.0f, true);
        const float jumped = dofError(cut, read());
        std::printf("  still %.3f, after a cut %.3f from the picture without; two pictures without %.3f\n", stands, jumped, dither);
        CHECK(stands < dither + 0.05f);
        CHECK(jumped < dither + 0.05f);
        scene.setQuality(QualityLevel{});
        scene.setShadowSettings(ShadowSettings{});
        return;
    }

    // the automatic focus of the depth of field: on the box in the middle, on the wall once the camera has turned away
    DepthOfFieldSettings& dof = view.environment.depthOfField;
    dof.focus = static_cast<int32_t>(DepthOfFieldFocus::Middle);
    dof.focalLength = 75.0f;
    dof.aperture = 1.8f;
    dof.maxRadius = 16.0f;
    mb = {};
    for (const auto& [mode, name] : {std::pair{DepthOfFieldMode::Gaussian, "gaussian"}, {DepthOfFieldMode::Bokeh, "bokeh"}}) {
        dof.mode = static_cast<int32_t>(DepthOfFieldMode::Off);
        quality(AntiAliasing::MSAA4, false);
        const Pixels plain = play(still, 60, 4);
        dof.mode = static_cast<int32_t>(mode);
        const Pixels box = play(still, 60, 8);
        save(box, std::string("focus_") + name + "_box");
        const float onBox = scene.focusDistance();
        CHECK(std::abs(onBox - 4.55f) < 0.15f);
        // the box stays sharp, the wall behind it does not
        const auto differs = [&](uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
            double sum = 0;
            for (uint32_t y = y0; y < y1; ++y)
                for (uint32_t x = x0; x < x1; ++x) sum += std::abs(linearToSrgb(box[size_t{y} * W + x][1]) - linearToSrgb(plain[size_t{y} * W + x][1])) * 255.0f;
            return static_cast<float>(sum / ((x1 - x0) * (y1 - y0)));
        };
        // what a lens focused on the box sees: the mean of what every point of it sees, each with the box in its place
        if (mode == DepthOfFieldMode::Bokeh) {
            dof.mode = static_cast<int32_t>(DepthOfFieldMode::Off);
            const int kPoints = 96;
            const float focal = dof.focalLength * 0.001f, focused = onBox * 0.999f;
            // (the engine blurs as this lens does over a film 24 mm high, whatever the camera's angle of view is)
            const float radius = focal * focal / (dof.aperture * (focused - focal)) / 0.024f * std::tan(view.fovY * 0.5f) * focused;
            Pixels lens(size_t{W} * H);
            for (int i = 0; i < kPoints; ++i) {
                const float r = radius * std::sqrt((static_cast<float>(i) + 0.5f) / static_cast<float>(kPoints)), a = static_cast<float>(i) * 2.39996323f;
                Mat4& beside = lensPoint = Mat4::identity();  // the point of the lens, sheared so that everything in the plane in focus stays where it is
                beside.m[3][0] = -r * std::cos(a), beside.m[3][1] = -r * std::sin(a);
                beside.m[2][0] = beside.m[3][0] / focused, beside.m[2][1] = beside.m[3][1] / focused;
                draw(still, 0, 0.01f, true);
                const Pixels p = read();
                for (size_t k = 0; k < p.size(); ++k)
                    for (size_t j = 0; j < 3; ++j) lens[k][j] += p[k][j] / static_cast<float>(kPoints);
            }
            lensPoint = Mat4::identity();
            save(lens, "focus_lens");
            dof.mode = static_cast<int32_t>(mode);
            // the edges of the columns before the wall
            const auto worst = [&](const Pixels& p) {
                size_t rough = 0;
                for (uint32_t y = 110; y < 300; ++y)
                    for (uint32_t x = 200; x < 760; ++x) {
                        float most = 0;
                        for (size_t k = 0; k < 3; ++k) most = std::max(most, std::abs(linearToSrgb(p[size_t{y} * W + x][k]) - linearToSrgb(lens[size_t{y} * W + x][k])));
                        rough += most > 0.15f;
                    }
                return rough;
            };
            for (const auto& [aa, smooth] : {std::pair{AntiAliasing::MSAA2, "msaa2"}, {AntiAliasing::MSAA4, "msaa4"}, {AntiAliasing::TAA, "taa"}, {AntiAliasing::SMAA, "smaa"}}) {
                quality(aa, false);
                const Pixels blurred = play(still, 60, 24);
                save(blurred, std::string("focus_lens_") + smooth);
                std::printf("  focus %-6s %.2f from a lens (without %.2f), %zu pixels at the edges of columns far from it\n", smooth, dofError(blurred, lens), dofError(plain, lens), worst(blurred));
                CHECK(dofError(blurred, lens) < 3.6f);
                CHECK(worst(blurred) < 200);  // (sharp columns before the blurred wall: every joint between its bricks left a dark dot there)
            }
            quality(AntiAliasing::MSAA4, false);
            play(still, 60, 8);
        }
        const float sharp = differs(445, 275, 515, 330), wall = differs(330, 120, 420, 220);
        // the camera looks aside at the wall 15 m away: the focus goes there within a second and does not jump
        float before = onBox, largestStep = 0;
        for (int i = 0; i < 90; ++i) {
            draw({"aside", 8, {}, {}, 0, 0}, 1.0f, 1.0f / 60.0f, false);
            const float now = scene.focusDistance();
            largestStep = std::max(largestStep, std::abs(1.0f / now - 1.0f / before));
            before = now;
        }
        save(read(), std::string("focus_") + name + "_wall");
        std::printf("  focus %-8s box at %.2f m, wall at %.2f m, largest step %.4f / m; sharp %.2f, wall %.2f\n", name, onBox, before, largestStep, sharp, wall);
        CHECK(before > 12.0f && before < 18.0f);
        CHECK(largestStep < 0.03f);
        CHECK(sharp < 1.5f);
        CHECK(wall > 4.0f);
        // back at the box with a cut: there at once
        play(still, 60, 5);
        CHECK(std::abs(scene.focusDistance() - 4.55f) < 0.15f);
    }
    dof = {};
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
}
