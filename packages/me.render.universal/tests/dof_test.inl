// Depth of field (docs/design/depth-of-field.md) against what a lens really does. The scene is made of cards at fixed
// distances, so the picture through any point of the lens is known exactly: every card moved by its blur radius. Their
// average over the lens is the reference. Included by RenderTests.cpp, inside its anonymous namespace.

struct DofScene {
    static constexpr float kNear = 0.1f, kFar = 500.0f;
    uint32_t width = 640, height = 360;
    bool rivets = true;  // small spots far brighter than white
    float sunny = 0;     // > 0: the twigs are leaves in the sun, brighter than white, at this distance (the wall far behind them is blurred)
    float leafWidth = 0.8f;  // half of one (0.8: about 3 pixels of a picture 540 high, 0.3: one)
    float jitterX = 0, jitterY = 0;                 // of the depth buffer, pixels: TAA moves it from frame to frame
    uint32_t depthWidth = 640, depthHeight = 360;   // (smaller than the picture with an upscaler)
    struct Hit {
        Rgb color{};
        float distance = 0.0f;
    };
    struct Card {
        float distance;
        bool (*covers)(float x, float y);
        Rgb (*color)(float x, float y);
        float rivetSpacing;
    };
    // x, y: pixels of a picture 640 x 360 without blur
    static bool everywhere(float, float) { return true; }
    static bool shelf(float x, float y) { return x > 330 && y > 60 && y < 190; }
    static bool pillar(float x, float) { return x > 230 && x < 330; }
    static float acrossTwig(float x, float y) { return std::abs(std::fmod(x * 0.8f + y * 0.3f, 40.0f) - 20.0f); }
    static bool twigs(float x, float y) { return acrossTwig(x, y) < 0.8f && x > 330 && y > 210; }
    static bool bars(float x, float y) { return (x < 150 && std::fmod(x, 50.0f) < 16.0f) || (x > 480 && std::hypot(x - 560.0f, y - 180.0f) < 60.0f); }
    static Rgb checker(float x, float y) {
        const bool odd = (static_cast<int>(x / 24.0f) + static_cast<int>(y / 24.0f)) & 1;
        return odd ? Rgb{0.05f, 0.08f, 0.2f} : Rgb{0.35f, 0.3f, 0.2f};
    }
    static Rgb brick(float x, float y) { return std::fmod(y, 12.0f) < 2.0f || std::fmod(x, 30.0f) < 2.0f ? Rgb{0.5f, 0.5f, 0.45f} : Rgb{0.4f, 0.08f, 0.04f}; }
    static Rgb stripes(float x, float y) { return std::fmod(x + y, 6.0f) < 3.0f ? Rgb{0.6f, 0.6f, 0.55f} : Rgb{0.08f, 0.25f, 0.08f}; }
    static Rgb dark(float, float) { return {0.02f, 0.02f, 0.02f}; }
    static Rgb leaf(float x, float y) { return std::fmod(x - y * 0.5f + 400.0f, 14.0f) < 5.0f ? Rgb{0.25f, 0.5f, 0.05f} : Rgb{0.06f, 0.2f, 0.03f}; }
    static std::span<const Card> cards() {  // front to back
        static const Card all[] = {{1.5f, bars, leaf, 0}, {5.0f, pillar, stripes, 33}, {5.2f, twigs, dark, 0}, {9.0f, shelf, brick, 0}, {40.0f, everywhere, checker, 45}};
        return all;
    }
    Hit card(size_t i, float x, float y) const {
        const float scale = 360.0f / static_cast<float>(height), sx = x * scale, sy = y * scale;
        const Card& c = cards()[i];
        if (sx < -200 || sy < -200 || !c.covers(std::max(sx, 0.0f), std::max(sy, 0.0f))) return {};
        Hit h{c.color(std::max(sx, 0.0f), std::max(sy, 0.0f)), c.distance};
        if (sunny > 0 && c.covers == twigs) h = acrossTwig(sx, sy) < leafWidth ? Hit{{3.0f, 6.0f, 0.8f}, sunny} : Hit{};
        if (rivets && c.rivetSpacing > 0) {
            const float rx = std::fmod(std::max(sx, 0.0f), c.rivetSpacing) - c.rivetSpacing * 0.5f, ry = std::fmod(std::max(sy, 0.0f), c.rivetSpacing) - c.rivetSpacing * 0.5f;
            if (rx * rx + ry * ry < 1.5f) h.color = {60, 50, 40};
        }
        return h;
    }
    Hit look(float x, float y) const {
        for (size_t i = 0; i < cards().size(); ++i)
            if (const Hit h = card(i, x, y); h.distance > 0) return h;
        return {};
    }
};

// The blur radius of a distance in pixels, negative in front of the focus (what lib/me_dof.slang does).
float dofRadius(const DepthOfFieldSettings& d, float distance, float height) {
    const float most = d.maxRadius * height / 1080.0f;
    if (d.mode == static_cast<int32_t>(DepthOfFieldMode::Gaussian))
        return (std::clamp((distance - d.farStart) / (d.farEnd - d.farStart), 0.0f, 1.0f) - std::clamp((d.nearEnd - distance) / (d.nearEnd - d.nearStart), 0.0f, 1.0f)) * most;
    const float f = d.focalLength * 0.001f, s = d.focusDistance;
    return std::clamp(f * f / d.aperture * (distance - s) / (distance * (s - f)) / 0.024f * height * 0.5f, -most, most);
}

using Pixels = std::vector<std::array<float, 4>>;

void eachRow(uint32_t height, const std::function<void(uint32_t)>& row) {
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> workers;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
        workers.emplace_back([&] {
            for (uint32_t y; (y = next++) < height;) row(y);
        });
    for (std::thread& t : workers) t.join();
}

// The picture without blur (smooth edges, as after TAA) and its depth buffer.
void drawDofScene(const DofScene& scene, const Mat4& invProj, Pixels& color, Pixels& depth) {
    color.assign(size_t{scene.width} * scene.height, {});
    depth.assign(size_t{scene.depthWidth} * scene.depthHeight, {});
    eachRow(scene.height, [&](uint32_t y) {
        for (uint32_t x = 0; x < scene.width; ++x) {
            std::array<float, 4>& c = color[size_t{y} * scene.width + x];
            for (int s = 0; s < 16; ++s) {
                const Rgb h = scene.look(static_cast<float>(x) + (static_cast<float>(s % 4) + 0.5f) / 4.0f, static_cast<float>(y) + (static_cast<float>(s / 4) + 0.5f) / 4.0f).color;
                for (size_t k = 0; k < 3; ++k) c[k] += h[k] / 16.0f;
            }
            c[3] = 1;
        }
    });
    float ray[4];
    ScreenEffects::uvToView(invProj, ray);
    eachRow(scene.depthHeight, [&](uint32_t y) {
        for (uint32_t x = 0; x < scene.depthWidth; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(scene.depthWidth), v = (static_cast<float>(y) + 0.5f) / static_cast<float>(scene.depthHeight);
            const float rx = (u * 2 - 1) * ray[0] + ray[2], ry = (v * 2 - 1) * ray[1] + ray[3];
            const float distance = scene.look(u * static_cast<float>(scene.width) + scene.jitterX, v * static_cast<float>(scene.height) + scene.jitterY).distance;
            const float eye = distance / std::sqrt(1 + rx * rx + ry * ry), n = DofScene::kNear, f = DofScene::kFar;
            depth[size_t{y} * scene.depthWidth + x][0] = n * (f - eye) / ((f - n) * eye);  // reversed: 1 at the near plane
        }
    });
}

// The average over the lens. soft: points of the lens weigh less towards its edge (the Gaussian mode's fall-off).
Pixels dofReference(const DofScene& scene, const DepthOfFieldSettings& d, bool soft, int samples = 512) {
    std::vector<std::array<float, 3>> lens;
    float total = 0;
    for (int i = 0; i < samples; ++i) {
        const float r2 = (static_cast<float>(i) + 0.5f) / static_cast<float>(samples), r = std::sqrt(r2), a = static_cast<float>(i) * 2.39996323f;
        const float w = soft ? (1 - r2) * (1 - r2) : 1.0f, reach = soft ? 1.25f : 1.0f;
        lens.push_back({std::cos(a) * r * reach, std::sin(a) * r * reach, w});
        total += w;
    }
    std::vector<float> radius;
    for (const DofScene::Card& c : DofScene::cards())
        radius.push_back(dofRadius(d, scene.sunny > 0 && c.covers == DofScene::twigs ? scene.sunny : c.distance, static_cast<float>(scene.height)));
    Pixels out(size_t{scene.width} * scene.height);
    eachRow(scene.height, [&](uint32_t y) {
        for (uint32_t x = 0; x < scene.width; ++x) {
            std::array<float, 4>& c = out[size_t{y} * scene.width + x];
            for (size_t s = 0; s < lens.size(); ++s) {
                // (a place of its own in the pixel for every sample: what is in focus is smooth as well)
                const float px = static_cast<float>(x) + (static_cast<float>(s % 16) + 0.5f) / 16.0f, py = static_cast<float>(y) + (static_cast<float>(s * 7 % 16) + 0.5f) / 16.0f;
                for (size_t i = 0; i < radius.size(); ++i) {
                    const DofScene::Hit h = scene.card(i, px + lens[s][0] * radius[i], py + lens[s][1] * radius[i]);
                    if (h.distance <= 0) continue;
                    for (size_t k = 0; k < 3; ++k) c[k] += h.color[k] * lens[s][2] / total;
                    break;
                }
            }
            c[3] = 1;
        }
    });
    return out;
}

void writeDofPicture(const Pixels& p, uint32_t width, uint32_t height, const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << width << " " << height << "\n255\n";
    for (const std::array<float, 4>& c : p)
        for (size_t k = 0; k < 3; ++k) out.put(static_cast<char>(static_cast<uint8_t>(std::clamp(linearToSrgb(std::min(c[k] * 1.5f, 1.0f)), 0.0f, 1.0f) * 255.0f + 0.5f)));
}

// The difference of two pictures as seen (0..255, root of the mean square), of the pixels `counts` says.
float dofError(const Pixels& a, const Pixels& b, const std::function<bool(size_t)>& counts = {}) {
    double sum = 0;
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (counts && !counts(i)) continue;
        for (size_t k = 0; k < 3; ++k) {
            const double e = 255.0 * (linearToSrgb(std::min(a[i][k], 1.0f)) - linearToSrgb(std::min(b[i][k], 1.0f)));
            sum += e * e;
        }
        n += 3;
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(std::max<size_t>(n, 1))));
}

void testDepthOfField(AppWindow& app, const std::string& outPrefix) {
    std::printf("depth of field\n");
    rhi::Device& device = app.device();
    LeanPipelines lean;
    PostProcess post;
    ScreenEffects effects;
    std::string error;
    CHECK(post.init(device, ME_SHADER_DIR, lean, &error));
    CHECK(effects.init(device, &post, &error));
    RenderGraph graph;
    graph.init(device);
    QualityLevel quality;

    const auto run = [&](const DofScene& scene, const DepthOfFieldSettings& settings, const char* name, Pixels* input = nullptr) {
        const uint32_t W = scene.width, H = scene.height;
        const Mat4 projection = reversedDepth(perspective(1.0f, static_cast<float>(W) / static_cast<float>(H), DofScene::kNear, DofScene::kFar), DofScene::kNear, DofScene::kFar);
        ScreenEffects::Camera cam;
        cam.viewProj = cam.prevViewProj = projection;
        cam.view = Mat4::identity();
        cam.invViewProj = inverse(projection);
        cam.nearPlane = DofScene::kNear;
        cam.farPlane = DofScene::kFar;
        Pixels color, depth;
        drawDofScene(scene, cam.invViewProj, color, depth);
        if (input) *input = color;
        HdrImage colorImage(device, rhi::Format::RGBA32Float, W, H, &color), depthImage(device, rhi::Format::RGBA32Float, scene.depthWidth, scene.depthHeight, &depth);
        HdrImage out(device, rhi::Format::RGBA16Float, W, H);
        EnvironmentSettings env;
        env.depthOfField = settings;
        double ms = 1e9;
        for (int i = 0; i < 3; ++i) {
            const auto start = std::chrono::steady_clock::now();
            device.immediate([&](rhi::CommandList& cmd) {
                graph.begin(0);
                const RGImportedTexture c{colorImage.texture, colorImage.view, {}, rhi::Layout::ShaderReadOnly, rhi::stage::FragmentShader, 0, rhi::Layout::ShaderReadOnly};
                const RGImportedTexture z{depthImage.texture, depthImage.view, {}, rhi::Layout::ShaderReadOnly, rhi::stage::FragmentShader, 0, rhi::Layout::ShaderReadOnly};
                const RGImportedTexture o{out.texture, out.view, {}, rhi::Layout::ShaderReadOnly, rhi::stage::AllCommands, 0, rhi::Layout::ShaderReadOnly};
                const RGTexture colorIn = graph.importTexture("Color", {W, H, rhi::Format::RGBA32Float}, c);
                const RGTexture depthIn = graph.importTexture("Depth", {scene.depthWidth, scene.depthHeight, rhi::Format::RGBA32Float}, z);
                const RGTexture target = graph.importTexture("Out", {W, H, rhi::Format::RGBA16Float}, o);
                const RGTexture blurred = effects.recordDepthOfField(graph, 0, env, quality, cam, colorIn, depthIn);
                CHECK(blurred != colorIn);
                post.recordEncode(graph, 0, blurred, target, AntiAliasing::None, 1.0e6f, 1.0f);  // (sRGB values, nothing cut off above white)
                graph.compile();
                graph.execute(cmd);
            });
            ms = std::min(ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        const std::vector<Rgb> read = readColors(device, out.texture, rhi::Format::RGBA16Float, W, H);
        Pixels result(read.size());
        for (size_t i = 0; i < read.size(); ++i) result[i] = {srgbToLinear(read[i][0]), srgbToLinear(read[i][1]), srgbToLinear(read[i][2]), 1};
        std::printf("  %-18s %.1f ms", name, ms);
        writeDofPicture(result, W, H, outPrefix + "_dof_" + name + ".ppm");
        return result;
    };

    const auto settings = [](DepthOfFieldMode mode, float radius) {  // radius: pixels of a picture 540 high
        DepthOfFieldSettings d;
        d.mode = static_cast<int32_t>(mode);
        d.maxRadius = radius * 2;
        d.focusDistance = 5.0f;
        d.aperture = 1.4f;
        d.focalLength = radius > 10 ? 85.0f : 50.0f;
        d.nearStart = 1.0f, d.nearEnd = 3.0f;
        d.farStart = 6.0f, d.farEnd = 15.0f;
        return d;
    };
    DofScene scene;
    scene.width = scene.depthWidth = 960;
    scene.height = scene.depthHeight = 540;
    // pixels well inside the pillar, the only big thing in focus; and of the wall behind it, around a rivet
    const auto at = [&](size_t i) { return std::pair{static_cast<float>(i % 960) / 1.5f, static_cast<float>(i / 960) / 1.5f}; };
    const auto onPillar = [&](size_t i) { return at(i).first > 236 && at(i).first < 324; };
    const auto onRivet = [&](size_t i) { return std::hypot(at(i).first - 157.5f, at(i).second - 157.5f) < 6.0f; };

    // how far from a lens, and from the picture without blur: the first pass (40 samples a pixel) had 5.0, 8.4, 7.8 and 12.4
    const struct {
        DepthOfFieldMode mode;
        float radius, most;
        const char* name;
    } cases[] = {{DepthOfFieldMode::Gaussian, 8, 6.0f, "gaussian"}, {DepthOfFieldMode::Gaussian, 24, 7.0f, "gaussian_wide"}, {DepthOfFieldMode::Bokeh, 8, 5.5f, "bokeh"}, {DepthOfFieldMode::Bokeh, 24, 6.5f, "bokeh_wide"}};
    for (const auto& c : cases) {
        const DepthOfFieldSettings d = settings(c.mode, c.radius);
        const bool soft = c.mode == DepthOfFieldMode::Gaussian;
        scene.rivets = false;
        Pixels sharp;
        const Pixels result = run(scene, d, c.name, &sharp), lens = dofReference(scene, d, soft, 256);
        writeDofPicture(lens, scene.width, scene.height, outPrefix + "_dof_" + c.name + "_lens.ppm");
        const float error = dofError(result, lens), kept = dofError(result, sharp, onPillar);
        std::printf(", %.2f from a lens (without blur %.2f), in focus %.3f", error, dofError(sharp, lens), kept);
        CHECK(error < c.most);
        CHECK(kept < 0.1f);
        // the depth buffer half a pixel further: the same picture, without edges that flicker
        scene.jitterX = 0.4f, scene.jitterY = -0.3f;
        const Pixels moved = run(scene, d, "\n    jitter");
        scene.jitterX = scene.jitterY = 0;
        std::printf(", %.2f apart", dofError(result, moved));
        CHECK(dofError(result, moved) < 2.5f);
        // spots far brighter than white: a lens makes even discs of them, the Gaussian mode a faint haze; no grain in either
        scene.rivets = true;
        const Pixels spots = run(scene, d, (std::string(c.name) + "_rivets").c_str()), spotLens = dofReference(scene, d, soft, 256);
        writeDofPicture(spotLens, scene.width, scene.height, outPrefix + "_dof_" + c.name + "_rivets_lens.ppm");
        float brightest = 0, darkest = 1e9f;
        double grain = 0;
        size_t pixels = 0;
        for (size_t i = 0; i < spots.size(); ++i) {
            if (!onRivet(i)) continue;
            brightest = std::max(brightest, spots[i][1]);
            darkest = std::min(darkest, spots[i][1]);
            const float mean = (spots[i - 1][1] + spots[i + 1][1] + spots[i - 960][1] + spots[i + 960][1]) * 0.25f;
            grain += std::abs(spots[i][1] - mean) / (mean + 0.01f);
            ++pixels;
        }
        grain /= static_cast<double>(pixels);
        std::printf(", %.2f from a lens; a rivet %.2f to %.2f, grain %.3f\n", dofError(spots, spotLens), darkest, brightest, grain);
        CHECK(grain < 0.1);
        if (soft) CHECK(brightest < 4.0f);
        if (!soft) CHECK(dofError(spots, spotLens) < 16.0f);
    }
    // leaves in the sun in front of a blurred wall, in focus and a little out of it: they must not put light of theirs into
    // the blur around them. The wall beside them, from two pixels away on, with the depth buffer in place and moved by TAA
    scene.rivets = false;
    const auto besideTwig = [&](size_t i) {
        const auto [x, y] = at(i);
        const float across = DofScene::acrossTwig(x, y);
        return x > 345 && x < 465 && y > 225 && across > 2.4f && across < 9.0f;
    };
    // the leaf and its edges: smooth in the picture (TAA), steps in the depth buffer. No steps in the result, and steady
    const auto onTwig = [&](size_t i) {
        const auto [x, y] = at(i);
        return x > 345 && x < 465 && y > 225 && DofScene::acrossTwig(x, y) < 2.0f;
    };
    for (const DepthOfFieldMode mode : {DepthOfFieldMode::Gaussian, DepthOfFieldMode::Bokeh})
        for (const auto& [distance, width] : {std::pair{5.2f, 0.8f}, {6.8f, 0.8f}, {7.5f, 0.8f}, {5.2f, 0.3f}, {7.5f, 0.3f}}) {
            const bool soft = mode == DepthOfFieldMode::Gaussian;
            const DepthOfFieldSettings d = settings(mode, 8);
            scene.sunny = distance;
            scene.leafWidth = width;
            const std::string name = std::string(soft ? "gaussian" : "bokeh") + "_sunny_" + std::to_string(static_cast<int>(distance * 10)) + (width < 0.5f ? "_thin" : "");
            const Pixels lens = dofReference(scene, d, soft, 256);
            writeDofPicture(lens, scene.width, scene.height, outPrefix + "_dof_" + name + "_lens.ppm");
            Pixels still;
            for (const float jitter : {0.0f, 0.4f}) {
                scene.jitterX = jitter, scene.jitterY = -jitter;
                const Pixels result = run(scene, d, name.c_str());
                if (jitter == 0.0f) still = result;
                double glow = 0;
                size_t n = 0;
                for (size_t i = 0; i < result.size(); ++i)
                    if (besideTwig(i)) glow += result[i][1] - lens[i][1], ++n;
                glow /= static_cast<double>(n);
                const float error = dofError(result, lens, besideTwig);
                std::printf(", blur %.1f, jitter %.1f: beside a leaf in the sun %.2f from a lens, %+.3f green; the leaf and its edges %.2f, %.2f apart\n", dofRadius(d, distance, 540), jitter, error, glow, dofError(result, lens, onTwig), dofError(result, still, onTwig));
                CHECK(error < 4.0f);  // (up to 25 when the filter mixed the leaf into the blur)
                CHECK(std::abs(glow) < 0.004);
                CHECK(dofError(result, still, onTwig) < 6.0f);  // (25 when every pixel was either the leaf or the wall)
                if (distance < 6.0f) CHECK(dofError(result, lens, onTwig) < 10.0f);
            }
        }
    scene.jitterX = scene.jitterY = 0;
    scene.sunny = 0;
    // the same strongly blurred, in front of the focus, behind it and in it: smooth, without the large texels it is made of
    for (const DepthOfFieldMode mode : {DepthOfFieldMode::Gaussian, DepthOfFieldMode::Bokeh})
        for (const float distance : {2.5f, 5.0f, 9.0f}) {
            const bool soft = mode == DepthOfFieldMode::Gaussian;
            const DepthOfFieldSettings d = settings(mode, 24);
            scene.sunny = distance;
            scene.leafWidth = 0.8f;
            const std::string name = std::string(soft ? "gaussian" : "bokeh") + "_large_" + std::to_string(static_cast<int>(distance * 10));
            const Pixels lens = dofReference(scene, d, soft, 512), result = run(scene, d, name.c_str());
            writeDofPicture(lens, scene.width, scene.height, outPrefix + "_dof_" + name + "_lens.ppm");
            // steps: how far a pixel is from the middle of those beside it, beyond what a lens leaves there
            const auto stepsOf = [&](const Pixels& p) {
                double sum = 0;
                size_t n = 0;
                for (size_t i = 0; i < p.size(); ++i) {
                    const auto [x, y] = at(i);
                    if (x < 345 || x > 465 || y < 225 || y > 350) continue;
                    const auto bend = [&](size_t along) { return linearToSrgb(p[i][1]) * 2 - linearToSrgb(p[i - along][1]) - linearToSrgb(p[i + along][1]); };
                    sum += 255.0f * (std::abs(bend(1)) + std::abs(bend(960)));
                    ++n;
                }
                return static_cast<float>(sum / static_cast<double>(n));
            };
            std::printf(", blur %.1f: %.2f from a lens, roughness %.2f (a lens %.2f)\n", dofRadius(d, distance, 540), dofError(result, lens), stepsOf(result), stepsOf(lens));
            CHECK(dofError(result, lens) < (distance == 9.0f ? 10.0f : 7.5f));  // (behind the focus 17 when a blurred leaf stayed sharp before the wall)
            CHECK(stepsOf(result) < stepsOf(lens) + 0.5f);
        }
    scene.sunny = 0;
    // an upscaler: the depth buffer is smaller than the picture
    scene.rivets = false;
    scene.depthWidth = 640, scene.depthHeight = 360;
    const DepthOfFieldSettings d = settings(DepthOfFieldMode::Bokeh, 8);
    const float upscaled = dofError(run(scene, d, "bokeh_upscaled"), dofReference(scene, d, false, 256));
    std::printf(", %.2f from a lens\n", upscaled);
    CHECK(upscaled < 7.0f);
    device.waitIdle();
    graph.shutdown();
    effects.shutdown();
    post.shutdown();
}
