// The camera's depth far away (docs/design/reversed-depth.md). Included by RenderTests.cpp, inside its anonymous namespace.

void testReversedProjection() {
    std::printf("reversed depth\n");
    auto depthAt = [](const Mat4& p, double z) {
        return static_cast<float>((static_cast<double>(p.m[2][2]) * z + static_cast<double>(p.m[3][2])) / (static_cast<double>(p.m[2][3]) * z + static_cast<double>(p.m[3][3])));
    };
    auto near = [](double a, double b, double tolerance) { return std::abs(a - b) <= tolerance * std::abs(b); };
    // exactly near / distance (scaled to end at the far plane), however far that is
    for (const float zFar : {100.0f, 2000.0f, 100000.0f, 1.0e6f}) {
        const Mat4 r = reversedDepth(perspective(1.0f, 1.6f, 0.1f, zFar), 0.1f, zFar);
        CHECK(near(depthAt(r, -0.1), 1.0, 1e-6));
        CHECK(std::abs(depthAt(r, -static_cast<double>(zFar))) < 1e-10f);
        const double half = zFar * 0.5;
        CHECK(near(depthAt(r, -half), 0.1 * (zFar - half) / (half * (zFar - 0.1)), 1e-5));
    }
    // orthographic and unusual projections: 1 - depth
    const Mat4 ortho = orthographic(-5, 5, -5, 5, 0.1f, 50.0f), oblique = [] {
        Mat4 m = perspective(1.0f, 1.0f, 0.1f, 50.0f);
        m.m[1][2] = 0.3f;
        return m;
    }();
    for (const Mat4& p : {ortho, oblique}) {
        const Mat4 r = reversedDepth(p, 0.1f, 50.0f);
        for (const float z : {-1.0f, -20.0f, -49.0f}) CHECK(std::abs(depthAt(r, z) - (1.0f - depthAt(p, z))) < 1e-5f);
    }
    // the frustum of a reversed matrix is the same one, near and far included
    const Mat4 view = lookAlong({0, 0, 0}, {0, 0, -1}), plain = perspective(1.0f, 1.0f, 0.5f, 50.0f);
    const Frustum a = Frustum::fromViewProj(plain * view), b = Frustum::fromViewProj(reversedDepth(plain, 0.5f, 50.0f) * view, true);
    for (int p = 0; p < 6; ++p)
        for (int i = 0; i < 4; ++i) CHECK(std::abs(a.planes[p][i] - b.planes[p][i]) < 1e-3f);
}

// Walls one behind another, a small part of their distance apart, up to 80 km away: every pixel shows the front one. (With
// ordinary depth, walls less than about 500 m apart at 30 km fight for the pixels.)
void testFarDepth(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("depth far away\n");
    const uint32_t W = 480, H = 270;
    scene.ensureTarget(W, H);
    ShadowSettings shadows;
    shadows.enabled = false;
    scene.setShadowSettings(shadows);
    struct Case {
        const char* name;
        AntiAliasing aa;
        RenderPath path;
        GpuWork gpu;
    };
    for (const Case& c : {Case{"forward", AntiAliasing::None, RenderPath::ClusteredForward, GpuWork::Off}, Case{"msaa", AntiAliasing::MSAA4, RenderPath::ClusteredForward, GpuWork::Off},
                          Case{"culled", AntiAliasing::None, RenderPath::ClusteredForward, GpuWork::On}, Case{"deferred", AntiAliasing::None, RenderPath::Deferred, GpuWork::On}}) {
        QualityLevel quality;
        quality.antiAliasing = c.aa;
        scene.setQuality(quality);
        scene.setRenderPath(c.path);
        scene.setGpuCulling(c.gpu);
        scene.setOcclusionCulling(c.gpu);
        for (const float distance : {1000.0f, 10000.0f, 30000.0f, 80000.0f}) {
            const float gap = distance * 1e-4f, size = distance * 4.0f;
            // (box(): the position is the middle of the bottom) the green wall in front, the red one behind it, drawn in both orders
            std::vector<DrawItem> items = {box({0, -size * 0.5f, -distance - gap}, {size, size, gap * 0.5f}, 0.9f, 0.02f, 0.02f), box({0, -size * 0.5f, -distance}, {size, size, gap * 0.5f}, 0.02f, 0.9f, 0.02f)};
            for (int order = 0; order < 2; ++order) {
                SceneView view;
                view.cameraPosition = {0, 0, 0};
                view.view = lookAt({0, 0, 0}, {0.12f, 0.08f, -1}, {0, 1, 0});
                view.nearPlane = 0.1f;
                view.farPlane = 200000.0f;
                view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
                view.drawGrid = false;
                view.lighting.sunDirection = normalize(Vec3{0.2f, 0.4f, 1.0f});
                view.lighting.sunIntensity = 60000.0f;
                view.lighting.ambientIntensity = 20000.0f;
                view.cut = true;
                for (int f = 0; f < 2; ++f) windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
                const Image image = readback(app.device(), scene.colorImage(), W, H);
                uint32_t wrong = 0;
                for (uint32_t y = 0; y < H; ++y)
                    for (uint32_t x = 0; x < W; ++x) {
                        const uint8_t* p = &image.rgba[(static_cast<size_t>(y) * W + x) * 4];
                        wrong += !(p[1] > p[0] + 40);
                    }
                if (wrong) {
                    std::printf("  %s, %.0f m, order %d: %u pixels of %u wrong\n", c.name, static_cast<double>(distance), order, wrong, W * H);
                    image.writePpm(outPrefix + "_depth_" + c.name + ".ppm");
                }
                CHECK(wrong == 0);
                std::swap(items[0], items[1]);
            }
        }
    }
    scene.setQuality(QualityLevel{});
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setShadowSettings(ShadowSettings{});
}
