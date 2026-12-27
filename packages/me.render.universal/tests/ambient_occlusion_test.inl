// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// Ambient occlusion (docs/design/ambient-occlusion.md): a box on a floor under an even sky. The floor and the box get darker
// where they meet and nowhere else, there is no rim around the box, and without TAA the picture stands still. Then the same
// beside light found with rays, which here is the same everywhere: an extension that says how much it knows by itself keeps
// the occlusion to what is smaller.
namespace occlusion_test {
bool ran = false, told = false;  // the extension found the light; it was told that occlusion runs
float detail = 0.0f;

struct EvenLight : RendererExtension {
    bool init(SceneRenderer&, const ExtensionInit&, std::string*) override { return true; }
    void shutdown() override {}
    ExtensionTracing tracesLight(const ExtensionFrame& frame) override {
        told = frame.ambientOcclusion;
        ExtensionTracing t;
        t.light = true;
        t.detail = detail;
        return t;
    }
    bool recordTracedLight(const ExtensionTraceInputs& in, RGTexture a, RGTexture b) override {
        in.frame->graph->addPass("Even Light", RGPassType::Raster, [&](RGBuilder& builder) -> RGExecute {
            builder.setColor(0, a, RGLoad::Clear, {1.0f, 0, 0, 0});
            builder.setColor(1, b, RGLoad::Clear, {0, 0, 1.0f, 5.0f});
            return [](RGContext&) {};
        });
        return ran = true;
    }
};
}  // namespace occlusion_test

void testAmbientOcclusion(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("ambient occlusion\n");
    const uint32_t W = 480, H = 270;
    scene.ensureTarget(W, H);
    SceneView view;
    view.fovY = 1.0472f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.cameraPosition = {0, 1.6f, 3.6f};
    view.view = lookAt(view.cameraPosition, {0, 0.4f, 0}, {0, 1, 0});
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 10000.0f;
    for (int i = 0; i < 3; ++i) view.lighting.ambientSky[i] = view.lighting.ambientEquator[i] = view.lighting.ambientGround[i] = 1.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 10.5f;  // (a bright picture: one step of 255 is little of its light)
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    scene.setShadowSettings(ShadowSettings{});
    const std::vector<DrawItem> items = {box({0, -0.2f, 0}, {40, 0.2f, 40}, 0.4f, 0.4f, 0.4f), box({0, 0, 0}, {1, 1, 1}, 0.4f, 0.4f, 0.4f)};
    QualityLevel q;
    auto frame = [&](AntiAliasing aa, float intensity, float radius, int frames = 10) {
        q.antiAliasing = aa;
        scene.setQuality(q);
        view.environment.ambientOcclusion.intensity = intensity;
        view.environment.ambientOcclusion.radius = radius;
        view.cut = true;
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
    // the light left at a point of the scene, of what is there without occlusion
    const Mat4 viewProj = view.projection * view.view;
    auto left = [&](const Image& with, const Image& without, Vec3 p) {
        const auto clip = [&](int row) { return viewProj.m[0][row] * p.x + viewProj.m[1][row] * p.y + viewProj.m[2][row] * p.z + viewProj.m[3][row]; };
        const uint32_t x = static_cast<uint32_t>((clip(0) / clip(3) * 0.5f + 0.5f) * W), y = static_cast<uint32_t>((clip(1) / clip(3) * 0.5f + 0.5f) * H);
        double a = 0, b = 0;
        for (uint32_t j = y - 1; j <= y + 1; ++j)
            for (uint32_t i = x - 1; i <= x + 1; ++i) {
                a += srgbToLinear(with.rgba[(size_t{j} * W + i) * 4 + 1] / 255.0f);
                b += srgbToLinear(without.rgba[(size_t{j} * W + i) * 4 + 1] / 255.0f);
            }
        return a / std::max(b, 1e-6);
    };
    const Vec3 atBox{0, 0, 0.54f}, near{0, 0, 0.8f}, open{0, 0, 1.9f}, boxFoot{0, 0.06f, 0.5f}, boxTop{0, 1, 0};
    for (const AntiAliasing aa : {AntiAliasing::None, AntiAliasing::MSAA4, AntiAliasing::TAA}) {
        const Image off = frame(aa, 0.0f, 1.0f), on = frame(aa, 1.0f, 1.0f);
        const char* name = aa == AntiAliasing::None ? "none" : aa == AntiAliasing::MSAA4 ? "MSAA 4x" : "TAA";
        std::printf("  anti-aliasing %s: %.2f of the light left beside the box, %.2f at 0.3 m, %.2f at its foot, %.3f in the open, %.3f on its top\n", name, left(on, off, atBox),
                    left(on, off, near), left(on, off, boxFoot), left(on, off, open), left(on, off, boxTop));
        // (half of the sky is behind the box there; light between the two gives some of it back)
        CHECK(left(on, off, atBox) > 0.45 && left(on, off, atBox) < 0.75);
        CHECK(left(on, off, boxFoot) > 0.45 && left(on, off, boxFoot) < 0.85);
        CHECK(left(on, off, near) > left(on, off, atBox) + 0.05 && left(on, off, near) < 0.95);
        CHECK(left(on, off, open) > 0.98);
        CHECK(left(on, off, boxTop) > 0.95);  // (seen at a flat angle, a few pixels tall: 2 to 3 % come from the pixels beside it)
        if (aa == AntiAliasing::None) {
            on.writePpm(outPrefix + "_ambient_occlusion.ppm");
            const Image later = frame(aa, 1.0f, 1.0f, 13);
            int worst = 0;
            for (size_t i = 0; i < on.rgba.size(); ++i) worst = std::max(worst, std::abs(int(on.rgba[i]) - int(later.rgba[i])));
            std::printf("  a still camera without TAA: %d of 255 between two frames at most\n", worst);
            CHECK(worst <= 3);  // (dithering)
        }
    }

    ExtensionType even;
    even.id = "test.even_light";
    even.create = [] { return std::make_unique<occlusion_test::EvenLight>(); };
    RendererExtensionRegistry::instance().add(even);
    occlusion_test::ran = false;
    occlusion_test::detail = 0.0f;
    const Image off = frame(AntiAliasing::None, 0.0f, 1.0f);
    CHECK(occlusion_test::ran && !occlusion_test::told);
    const Image whole = frame(AntiAliasing::None, 1.0f, 1.0f);
    CHECK(occlusion_test::told);
    occlusion_test::detail = 0.2f;
    const Image small = frame(AntiAliasing::None, 1.0f, 1.0f);
    std::printf("  beside light from rays: %.2f left beside the box, %.2f at 0.3 m; of what is under 0.2 m: %.3f, %.3f\n", left(whole, off, atBox), left(whole, off, near),
                left(small, off, atBox), left(small, off, near));
    CHECK(left(whole, off, atBox) < 0.75 && left(whole, off, near) < 0.95);
    CHECK(left(small, off, atBox) < 0.85 && left(small, off, near) > 0.97);  // (0.3 m away: nearly all of it)
    RendererExtensionRegistry::instance().remove("test.even_light");
    view.environment.ambientOcclusion.intensity = 0.0f;
    scene.setQuality(QualityLevel{});
}
