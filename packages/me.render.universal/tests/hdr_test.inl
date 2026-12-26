// HDR on the display (docs/design/hdr-output.md), without one: the numbers of the display and of the game put together,
// the PQ curve, the tone curves that go on above white, the pass that makes the display's signal in its three formats, and
// a window whose frames take the HDR path (HdrOutput::Simulate). What a real monitor makes of the signal is not checked
// here. Included by RenderTests.cpp, inside its anonymous namespace.

void testHdrNumbers() {
    std::printf("HDR numbers\n");
    auto near = [](float a, float b, float tolerance) { return std::abs(a - b) <= tolerance; };
    HdrOutput o = HdrOutput::Off;
    for (const HdrOutput each : {HdrOutput::Off, HdrOutput::Auto, HdrOutput::Hdr10, HdrOutput::ScRgb, HdrOutput::Simulate})
        CHECK(hdrOutputFromName(hdrOutputName(each), o) && o == each);
    CHECK(hdrOutputFromName("on", o) && o == HdrOutput::Auto && !hdrOutputFromName("HDR", o) && o == HdrOutput::Auto);

    // PQ: values of SMPTE ST 2084 / ITU-R BT.2408
    CHECK(near(pqFromNits(0), 0, 1e-5f) && near(pqFromNits(100), 0.5081f, 2e-4f) && near(pqFromNits(203), 0.5807f, 2e-4f));
    CHECK(near(pqFromNits(1000), 0.7518f, 2e-4f) && near(pqFromNits(10000), 1, 1e-5f) && near(pqFromNits(20000), 1, 1e-5f));
    for (const float nits : {0.01f, 1.0f, 80.0f, 203.0f, 1000.0f, 4000.0f}) CHECK(near(nitsFromPq(pqFromNits(nits)) / nits, 1, 0.01f));

    // the display: SDL's numbers as nits
    HdrDisplay d = hdrDisplay("windows", HdrOutput::Hdr10, true, 2.5f, 4.0f);
    CHECK(d.enabled && near(d.white, 200, 0.01f) && near(d.peak, 800, 0.1f));
    d = hdrDisplay("windows", HdrOutput::Hdr10, false, 2.5f, 1.0f);  // (HDR turned off in the system)
    CHECK(!d.enabled && d.white == 203.0f && d.peak == 0.0f);
    CHECK(!hdrDisplay("windows", HdrOutput::Hdr10, true, 1.0f, 1.0f).enabled);
    CHECK(near(hdrDisplay("wayland", HdrOutput::ScRgb, true, 2.5f, 2.0f).white, 203, 0.01f));
    CHECK(near(hdrDisplay("cocoa", HdrOutput::Hdr10, true, 1, 2).white, 100, 0.01f));
    CHECK(near(hdrDisplay("cocoa", HdrOutput::ScRgb, true, 1, 2).peak, 160, 0.01f));
    CHECK(near(hdrDisplay("windows", HdrOutput::ScRgb, true, 0.0f, 2.0f).white, 80, 0.01f));

    // what is drawn: the player's numbers where there are some, the display's elsewhere
    HdrRequest want;
    HdrState s;
    resolveHdr(want, hdrDisplay("windows", HdrOutput::Hdr10, true, 2.5f, 4.0f), s);
    CHECK(near(s.paperWhite, 200, 0.01f) && near(s.uiWhite, 200, 0.01f) && near(s.peak, 800, 0.1f));
    CHECK(near(s.headroom(), 4, 0.01f) && near(s.sceneScale(), 1, 1e-5f));
    want.paperWhite = 250;
    want.uiWhite = 125;
    want.peak = 1500;
    resolveHdr(want, hdrDisplay("windows", HdrOutput::Hdr10, true, 2.5f, 4.0f), s);
    CHECK(s.paperWhite == 250 && s.peak == 1500 && s.uiWhite == 125 && near(s.headroom(), 6, 1e-4f) && near(s.sceneScale(), 2, 1e-5f));
    want = {};
    resolveHdr(want, {}, s);  // a display that says nothing about its peak
    CHECK(s.peak == 1000);
    want.paperWhite = 500;
    want.peak = 300;  // a peak under white: nothing above white, never less than it
    resolveHdr(want, {}, s);
    CHECK(s.peak == 500 && s.headroom() == 1);
    want.paperWhite = std::numeric_limits<float>::quiet_NaN();
    want.uiWhite = -5;
    want.peak = 1e9f;
    resolveHdr(want, {}, s);
    CHECK(s.paperWhite == 80 && s.uiWhite == 80 && s.peak == 10000);
}

float halfToFloat(uint16_t h) {
    const int exponent = (h >> 10) & 31, mantissa = h & 1023;
    const float value = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24) : std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
    return h & 0x8000 ? -value : value;
}

using Rgb = std::array<float, 3>;

// Pixels of any of the formats here, as the numbers the shader wrote.
std::vector<Rgb> readColors(rhi::Device& device, rhi::Texture image, rhi::Format format, uint32_t width, uint32_t height) {
    const size_t texel = format == rhi::Format::RGBA16Float ? 8 : 4, count = size_t{width} * height;
    const rhi::Buffer buffer = device.createBuffer({count * texel, rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "HDR test"});
    device.waitIdle();
    device.immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::TransferSrc, rhi::stage::AllCommands,
                          rhi::access::MemoryWrite, rhi::stage::Copy, rhi::access::TransferRead);
        rhi::BufferTextureCopy copy;
        copy.texture.width = width;
        copy.texture.height = height;
        cmd.copyTextureToBuffer(image, rhi::Layout::TransferSrc, buffer, std::span<const rhi::BufferTextureCopy>(&copy, 1));
        rhi::imageBarrier(cmd, image, rhi::aspect::Color, rhi::Layout::TransferSrc, rhi::Layout::ShaderReadOnly, rhi::stage::Copy, 0,
                          rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
    });
    device.invalidate(buffer, 0, count * texel);
    std::vector<Rgb> out(count);
    const auto* bytes = static_cast<const uint8_t*>(device.mapped(buffer));
    for (size_t i = 0; bytes && i < count; ++i)
        for (size_t c = 0; c < 3; ++c) {
            if (format == rhi::Format::RGBA16Float) {
                uint16_t half = 0;
                std::memcpy(&half, bytes + i * 8 + c * 2, 2);
                out[i][c] = halfToFloat(half);
            } else if (format == rhi::Format::RGB10A2Unorm) {
                uint32_t word = 0;
                std::memcpy(&word, bytes + i * 4, 4);
                out[i][c] = static_cast<float>((word >> (10 * c)) & 1023u) / 1023.0f;
            } else {
                out[i][c] = static_cast<float>(bytes[i * 4 + c]) / 255.0f;
            }
        }
    device.destroyBuffer(buffer);
    return out;
}

struct HdrImage {
    rhi::Texture texture;
    rhi::TextureView view;
    HdrImage(rhi::Device& device, rhi::Format format, uint32_t width, uint32_t height, const std::vector<std::array<float, 4>>* pixels = nullptr)
        : device_(device) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled | rhi::texture_usage::TransferSrc | rhi::texture_usage::TransferDst;
        desc.name = "HDR test";
        texture = device.createTexture(desc);
        view = device.createView(texture, {});
        const uint64_t size = uint64_t{width} * height * 16;
        const rhi::Buffer staging = pixels ? device.createBuffer({size, rhi::buffer_usage::TransferSrc, rhi::Memory::Upload, "HDR test"}) : rhi::Buffer{};
        if (staging) {
            std::memcpy(device.mapped(staging), pixels->data(), size);
            device.flush(staging, 0, size);
        }
        device.immediate([&](rhi::CommandList& cmd) {
            rhi::imageBarrier(cmd, texture, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::TransferDst, rhi::stage::AllCommands, 0, rhi::stage::Copy,
                              rhi::access::TransferWrite);
            if (staging) {
                rhi::BufferTextureCopy copy;
                copy.texture.width = width;
                copy.texture.height = height;
                cmd.copyBufferToTexture(staging, texture, rhi::Layout::TransferDst, std::span<const rhi::BufferTextureCopy>(&copy, 1));
            }
            rhi::imageBarrier(cmd, texture, rhi::aspect::Color, rhi::Layout::TransferDst, rhi::Layout::ShaderReadOnly, rhi::stage::Copy,
                              rhi::access::TransferWrite, rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
        });
        if (staging) device.destroyBuffer(staging);
    }
    ~HdrImage() {
        device_.waitIdle();
        device_.destroyView(view);
        device_.destroyTexture(texture);
    }
    HdrImage(const HdrImage&) = delete;
    HdrImage& operator=(const HdrImage&) = delete;

private:
    rhi::Device& device_;
};

float srgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float linearToSrgb(float v) { return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

// Every tonemapper on grays from far below middle gray to the brightest there is, for displays with more and more above white.
void testHdrToneCurves(AppWindow& app, const std::string& outPrefix) {
    std::printf("tone curves for HDR displays\n");
    rhi::Device& device = app.device();
    constexpr uint32_t W = 256, H = 4;
    std::vector<std::array<float, 4>> ramp(size_t{W} * H);
    std::vector<float> input(W);
    for (uint32_t x = 0; x < W; ++x) {
        input[x] = 0.18f * std::exp2(-8.0f + 16.0f * static_cast<float>(x) / static_cast<float>(W - 1));  // 8 stops below and above middle gray
        for (uint32_t y = 0; y < H; ++y) ramp[size_t{y} * W + x] = {input[x], input[x], input[x], 1};
    }
    HdrImage source(device, rhi::Format::RGBA32Float, W, H, &ramp);
    HdrImage sdrOut(device, rhi::Format::RGBA8Unorm, W, H), hdrOut(device, rhi::Format::RGBA16Float, W, H);
    LeanPipelines lean;
    PostProcess post;
    std::string error;
    CHECK(post.init(device, ME_SHADER_DIR, lean, &error));
    RenderGraph graph;
    graph.init(device);
    EnvironmentSettings env;
    env.exposure.mode = 0;  // fixed
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    // (linear, 1 = paper white)
    auto curve = [&](int mode, int look, float headroom, float scale, bool encodeOnly = false) {
        env.tonemapping.mode = mode;
        env.tonemapping.agxLook = look;
        HdrImage& out = headroom > 0 ? hdrOut : sdrOut;
        const rhi::Format format = headroom > 0 ? rhi::Format::RGBA16Float : rhi::Format::RGBA8Unorm;
        device.immediate([&](rhi::CommandList& cmd) {
            graph.begin(0);
            RGImportedTexture from{source.texture, source.view, {}, rhi::Layout::ShaderReadOnly, rhi::stage::FragmentShader, 0, rhi::Layout::ShaderReadOnly};
            RGImportedTexture to{out.texture, out.view, {}, rhi::Layout::ShaderReadOnly, rhi::stage::AllCommands, 0, rhi::Layout::ShaderReadOnly};
            const RGTexture hdr = graph.importTexture("Ramp", {W, H, rhi::Format::RGBA32Float}, from);
            const RGTexture destination = graph.importTexture("Out", {W, H, format}, to);
            if (encodeOnly) {
                post.recordEncode(graph, 0, hdr, destination, AntiAliasing::None, headroom, scale);
            } else {
                PostProcess::Inputs in;
                in.graph = &graph;
                in.hdr = hdr;
                in.destination = destination;
                in.hdrHeadroom = headroom;
                in.hdrScale = scale;
                in.env = &env;
                in.quality = &quality;
                in.preExposure = post.preExposure(0, env, 0);
                CHECK(post.record(in));
            }
            graph.compile();
            graph.execute(cmd);
        });
        std::vector<Rgb> pixels = readColors(device, out.texture, format, W, H);
        std::vector<float> values(W);
        for (uint32_t x = 0; x < W; ++x) values[x] = srgbToLinear(pixels[size_t{W} + x][1]);
        return values;
    };
    const struct {
        const char* name;
        int mode, look;
    } tonemappers[] = {{"None", 0, 0}, {"Neutral", 1, 0}, {"ACES", 2, 0}, {"AgX", 3, 0}, {"AgX punchy", 3, 1}, {"Reinhard", 4, 0}};
    std::ofstream table(outPrefix + "_hdr_curves.csv");
    table << "tonemapper,headroom,input,output\n";
    for (const auto& t : tonemappers) {
        const std::vector<float> sdr = curve(t.mode, t.look, 0, 1), one = curve(t.mode, t.look, 1, 1);
        float apart = 0;
        for (uint32_t x = 0; x < W; ++x) apart = std::max(apart, std::abs(linearToSrgb(sdr[x]) - linearToSrgb(one[x])));
        // nothing above white: the SDR picture, whose dither is a step up or down, and which has waves in Neutral's grays
        // (post.slang, applyLut)
        CHECK(apart < (t.mode == 1 ? 10.0f : 2.6f) / 255.0f);
        std::printf("  %-10s SDR brightest %.3f, apart at headroom 1: %.4f;", t.name, one.back(), apart);
        float before = one.back();
        for (const float headroom : {1.05f, 2.0f, 5.0f, 12.5f}) {
            const std::vector<float> v = curve(t.mode, t.look, headroom, 1);
            float dark = 0, drop = 0, brightest = 0;
            for (uint32_t x = 0; x < W; ++x) {
                table << t.name << ',' << headroom << ',' << input[x] << ',' << v[x] << '\n';
                if (input[x] <= 0.16f) dark = std::max(dark, std::abs(linearToSrgb(v[x]) - linearToSrgb(one[x])));
                if (x > 0) drop = std::max(drop, (v[x - 1] - v[x]) / headroom);
                brightest = std::max(brightest, v[x]);
            }
            std::printf(" %.2f: %.3f (dark %.4f, drop %.4f)", headroom, brightest, dark, drop);
            CHECK(dark < 0.012f);                      // up to middle gray the same picture
            CHECK(drop < 0.002f);                      // brighter never comes out darker
            CHECK(brightest <= headroom * 1.005f);     // never above what the display can
            CHECK(brightest > before * (headroom < 2 ? 0.995f : 1.2f));  // and more of it with a better display
            if (headroom >= 2) CHECK(brightest > headroom * 0.8f);       // up to its peak (the ramp ends under the brightest there is)
            before = brightest;
        }
        std::printf("\n");
    }
    // a UI of another white than paper: the scene's picture is scaled, whatever draws it
    const std::vector<float> plain = curve(2, 0, 5, 1), twice = curve(2, 0, 5, 2), encoded = curve(2, 0, 5, 2, true);
    for (uint32_t x = 0; x < W; x += 5) {
        CHECK(std::abs(twice[x] - plain[x] * 2) < 0.01f + plain[x] * 0.02f);
        const float expected = std::min(input[x], 5.0f) * 2;
        CHECK(std::abs(encoded[x] - expected) < 0.01f + expected * 0.01f);
    }
    device.waitIdle();
    graph.shutdown();
    post.shutdown();
}

// The display's signal: what goes in as nits comes out as the format's numbers.
void testDisplayPass(AppWindow& app) {
    std::printf("the display's signal\n");
    rhi::Device& device = app.device();
    constexpr uint32_t W = 64, H = 64;
    DisplayPass pass;
    std::string error;
    CHECK(!pass.init(device, std::string(ME_SHADER_DIR) + "/nowhere", &error) && !error.empty() && !pass);
    error.clear();
    CHECK(pass.init(device, ME_SHADER_DIR, &error));
    if (!pass) {
        std::printf("  %s\n", error.c_str());
        return;
    }
    HdrState s;
    s.active = true;
    s.uiWhite = 200;
    s.paperWhite = 250;
    s.peak = 1000;
    // rows of colors, in nits of Rec.709 light
    const Rgb colors[8] = {{0, 0, 0}, {1, 1, 1}, {100, 100, 100}, {200, 200, 200}, {1000, 1000, 1000}, {400, 0, 0}, {0, 300, 0}, {20, 60, 900}};
    std::vector<std::array<float, 4>> pixels(size_t{W} * H);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x)
            for (size_t c = 0; c < 3; ++c) pixels[size_t{y} * W + x][c] = linearToSrgb(colors[y / 8][c] / s.uiWhite);
    HdrImage frame(device, rhi::Format::RGBA32Float, W, H, &pixels);
    const std::pair<HdrOutput, rhi::Format> encodings[] = {
        {HdrOutput::Hdr10, rhi::Format::RGB10A2Unorm}, {HdrOutput::ScRgb, rhi::Format::RGBA16Float}, {HdrOutput::Simulate, rhi::Format::RGBA8Unorm}};
    for (const auto& [output, format] : encodings) {
        HdrImage out(device, format, W, H);
        s.output = output;
        s.format = format;
        auto draw = [&](bool pattern) {
            device.immediate([&](rhi::CommandList& cmd) {
                rhi::imageBarrier(cmd, out.texture, rhi::aspect::Color, rhi::Layout::ShaderReadOnly, rhi::Layout::ColorAttachment, rhi::stage::AllCommands, 0,
                                  rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite);
                CHECK(pass.record(cmd, frame.view, out.view, format, W, H, s, pattern));
                rhi::imageBarrier(cmd, out.texture, rhi::aspect::Color, rhi::Layout::ColorAttachment, rhi::Layout::ShaderReadOnly,
                                  rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite, rhi::stage::FragmentShader, rhi::access::ShaderSampledRead);
            });
            return readColors(device, out.texture, format, W, H);
        };
        auto expected = [&](const Rgb& nits, size_t c) {
            if (output == HdrOutput::ScRgb) return nits[c] / 80.0f;
            if (output == HdrOutput::Simulate) return std::min(linearToSrgb(nits[c] / s.uiWhite), 1.0f);
            static constexpr float to2020[3][3] = {{0.6274f, 0.3293f, 0.0433f}, {0.0691f, 0.9195f, 0.0114f}, {0.0164f, 0.0880f, 0.8956f}};  // ITU-R BT.2087
            return pqFromNits(to2020[c][0] * nits[0] + to2020[c][1] * nits[1] + to2020[c][2] * nits[2]);
        };
        const std::vector<Rgb> drawn = draw(false);
        float worst = 0;
        for (uint32_t row = 0; row < 8; ++row)
            for (size_t c = 0; c < 3; ++c) {
                float mean = 0;
                for (uint32_t y = 0; y < 8; ++y)
                    for (uint32_t x = 0; x < W; ++x) mean += drawn[size_t{row * 8 + y} * W + x][c] / (8.0f * W);
                const float e = expected(colors[row], c);
                worst = std::max(worst, std::abs(mean - e) / std::max(1.0f, e));
            }
        const float step = output == HdrOutput::Hdr10 ? 1.0f / 1023.0f : 1.0f / 255.0f;
        std::printf("  %s: at most %.5f off\n", hdrOutputName(output), worst);
        CHECK(worst < step);
        // the same picture gives the same signal: frame generation looks for the UI in the difference
        CHECK(draw(false) == drawn);

        // the calibration's picture: a field as bright as the signal can say, a square of the set peak, only where it was put
        s.pattern = {true, 0.25f, 0.25f, 0.5f, 0.5f};
        CHECK(draw(false) == drawn);
        const std::vector<Rgb> test = draw(true);
        auto at = [&](uint32_t x, uint32_t y) { return test[size_t{y} * W + x][1]; };
        const float field = output == HdrOutput::ScRgb ? 125.0f : 1.0f, square = expected({s.peak, s.peak, s.peak}, 1);
        CHECK(std::abs(at(18, 18) - field) <= 2 * step * std::max(field, 1.0f) && std::abs(at(46, 46) - field) <= 2 * step * std::max(field, 1.0f));
        CHECK(std::abs(at(32, 32) - square) <= 2 * step * std::max(square, 1.0f) && std::abs(at(26, 38) - square) <= 2 * step * std::max(square, 1.0f));
        CHECK(test[size_t{8} * W + 32] == drawn[size_t{8} * W + 32] && test[size_t{40} * W + 50] == drawn[size_t{40} * W + 50]);
        s.pattern = {};
    }
    device.waitIdle();
}

// A window's frames through the HDR path: the scene in half floats, the UI over it, the signal of an ordinary display.
void testHdrFrames(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("frames on the HDR path\n");
    rhi::Device& device = app.device();
    const uint32_t W = 320, H = 200;
    const QualityLevel qualityBefore = scene.quality();
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    SceneView view;
    view.cameraPosition = {0, 1.5f, 6};
    view.view = lookAt(view.cameraPosition, {0, 1.0f, 0}, {0, 1, 0});
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 11.5f;  // (the sunny side of the box far above white)
    view.environment.tonemapping.mode = 2;
    std::vector<DrawItem> items = {box({0, 0, 0}, {2, 2, 2}, 1, 1, 1)};
    HdrState hdr;
    hdr.active = true;
    hdr.output = HdrOutput::Hdr10;
    hdr.format = rhi::Format::RGB10A2Unorm;
    hdr.paperWhite = hdr.uiWhite = 200;
    hdr.peak = 1000;
    auto render = [&](const HdrState& state, AntiAliasing aa) {
        QualityLevel q;
        q.antiAliasing = aa;
        scene.setQuality(q);
        scene.setHdr(state);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readColors(device, scene.colorImage(), state.active ? rhi::Format::RGBA16Float : rhi::Format::RGBA8Unorm, W, H);
    };
    const std::vector<Rgb> before = render({}, AntiAliasing::None);
    for (const AntiAliasing aa : {AntiAliasing::None, AntiAliasing::FXAA, AntiAliasing::SMAA, AntiAliasing::MSAA4, AntiAliasing::TAA}) {
        const std::vector<Rgb> sdr = render({}, aa), bright = render(hdr, aa);
        CHECK(scene.hdr().active && !scene.ensureTarget(W, H));
        float brightest = 0, darkest = 0;
        for (size_t i = 0; i < sdr.size(); ++i) {
            brightest = std::max(brightest, srgbToLinear(bright[i][1]));
            if (std::max({sdr[i][0], sdr[i][1], sdr[i][2]}) < 0.3f && aa == AntiAliasing::None)
                for (size_t c = 0; c < 3; ++c) darkest = std::max(darkest, std::abs(sdr[i][c] - bright[i][c]));
        }
        std::printf("  anti-aliasing %d: brightest %.2f x paper white\n", static_cast<int>(aa), brightest);
        if (aa == AntiAliasing::None) std::printf("  dark parts at most %.4f apart\n", darkest);
        CHECK(brightest > 1.5f && brightest <= hdr.headroom() * 1.05f && darkest < 0.02f);
    }
    // back to SDR: the picture as it was
    CHECK(render({}, AntiAliasing::None) == before);
    CHECK(!scene.hdr().active);

    // HDR turned on and off while a game runs smaller or larger than the window: the depth keeps the render resolution and can still
    // be copied (XeSS Frame Generation does), and the picture is the one a target that was HDR from the start gets
    for (const float scale : {0.5f, 1.0f, 1.5f}) {
        QualityLevel q;
        q.antiAliasing = AntiAliasing::None;
        q.renderScale = scale;
        q.ambientOcclusion = true;  // (reads the depth)
        scene.setQuality(q);
        const uint32_t width = static_cast<uint32_t>(std::lround(W * scale)), height = static_cast<uint32_t>(std::lround(H * scale));
        auto picture = [&](const HdrState& state) {
            scene.setHdr(state);
            scene.ensureTarget(W, H);
            for (int f = 0; f < 3; ++f) device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            const SceneRenderer::DepthImage depth = scene.depthImage();
            const rhi::TextureDesc desc = device.textureDesc(depth.image);
            CHECK(depth.width == width && depth.height == height && desc.width == width && desc.height == height);
            CHECK((desc.usage & rhi::texture_usage::TransferSrc) != 0);
            return readColors(device, scene.colorImage(), state.active ? rhi::Format::RGBA16Float : rhi::Format::RGBA8Unorm, W, H);
        };
        const std::vector<Rgb> sdr = picture({}), switched = picture(hdr);
        CHECK(picture({}) == sdr);
        const SceneRenderer::TargetHandle fresh = scene.createTarget();
        scene.setTarget(fresh);
        CHECK(picture(hdr) == switched);
        scene.setTarget(target);
        scene.destroyTarget(fresh);
    }

    // the window: asked for by name, and what it says about itself
    HdrRequest request;
    auto show = [&](const std::string& save) {
        app.pollEvents({});
        app.beginUi();
        scene.setHdr(app.hdr());
        scene.ensureTarget(W, H);
        const uint64_t texture = app.sceneTexture(scene.colorView());
        ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), {0, 0}, ImGui::GetMainViewport()->Size);
        ImGui::GetForegroundDrawList()->AddRectFilled({10, 10}, {60, 60}, IM_COL32(255, 255, 255, 255));
        ImGui::GetForegroundDrawList()->AddRectFilled({10, 70}, {60, 120}, IM_COL32(128, 128, 128, 255));
        Image image;
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        if (!save.empty()) {
            CHECK(app.readFrame(image.rgba, image.width, image.height));
            image.writePpm(save);
        }
        return image;
    };
    // (in the window first, then in the background, where the frame can be read)
    app.setHdr({.output = HdrOutput::Simulate});
    for (int i = 0; i < 3; ++i) show({});
    CHECK(app.hdr().active);
    app.setHdr({});
    show({});
    if (!app.setOffscreen(true, static_cast<int>(W), static_cast<int>(H))) {
        std::printf("  the frame cannot be read here\n");
        scene.setTarget(0);
        scene.destroyTarget(target);
        scene.setQuality(qualityBefore);
        return;
    }
    show({});
    const Image plain = show(outPrefix + "_hdr_window_off.ppm");
    CHECK(!app.hdr().active && app.hdr().format == rhi::Format::Undefined);
    request.output = HdrOutput::Simulate;
    request.paperWhite = 200;
    request.peak = 1000;
    app.setHdr(request);
    show({});
    const Image simulated = show(outPrefix + "_hdr_window_simulated.ppm");
    CHECK(app.hdr().active && app.hdr().output == HdrOutput::Simulate && app.hdr().paperWhite == 200 && app.hdr().headroom() == 5);
    CHECK(plain.width == simulated.width && plain.width > 100);
    for (const auto& [x, y] : {std::pair{35, 35}, std::pair{35, 95}}) CHECK(std::abs(plain.luminance(x, y) - simulated.luminance(x, y)) < 0.01f);  // the UI
    CHECK(std::abs(plain.luminance(35, 95) - 128.0f / 255.0f) < 0.01f);
    // a UI half as bright as paper white: on this screen its white is the brightest there is, so the scene is twice as bright under it
    request.uiWhite = 100;
    request.pattern = {true, 0.7f, 0.1f, 0.2f, 0.3f};
    app.setHdr(request);
    show({});
    show(outPrefix + "_hdr_window_pattern.ppm");
    CHECK(app.hdr().sceneScale() == 2);
    // encodings this window does not have: an ordinary picture, and why
    for (const HdrOutput output : {HdrOutput::Auto, HdrOutput::Hdr10}) {
        app.setHdr({.output = output});
        show({});
        const bool active = app.hdr().active;
        std::printf("  %s here: %s%s%s\n", hdrOutputName(output), active ? "on" : "off", active ? "" : ", ", app.hdr().reason.c_str());
        CHECK(active || !app.hdr().reason.empty());
    }
    app.setHdr({});
    show({});
    const Image after = show(outPrefix + "_hdr_window_off_again.ppm");
    CHECK(after.rgba == plain.rgba && !app.hdr().active);
    app.setOffscreen(false);
    device.waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.setQuality(qualityBefore);
}

void testHdr(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    testHdrToneCurves(app, outPrefix);
    testDisplayPass(app);
    testHdrFrames(app, scene, outPrefix);
}
