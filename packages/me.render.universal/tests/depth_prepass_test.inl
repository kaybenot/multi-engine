// The depth of the opaque objects first (SceneRenderer::setDepthPrepass, docs/design/depth-prepass.md) must not change the
// picture, on every path, with and without occlusion culling; and what Auto decides. Included by RenderTests.cpp, inside
// its anonymous namespace (needs windowFrame of occlusion_test.inl).

// Boxes and leaves in front of each other in no order, under lamps with shadows, and a camera that moves.
void testDepthPrepass(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("depth first\n");
    const uint32_t W = 400, H = 226;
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
    std::vector<DrawItem> plain = {box({0, -0.1f, 0}, {60, 0.1f, 60}, 0.7f, 0.7f, 0.7f)};
    for (int i = 0; i < 120; ++i) {
        const float x = static_cast<float>((i * 37) % 24) - 11.5f, z = -static_cast<float>((i * 53) % 29) * 0.6f;
        plain.push_back(box({x * 0.6f, 0, z}, {0.4f, 0.5f + 0.2f * static_cast<float>(i % 7), 0.4f}, 0.3f + 0.05f * static_cast<float>(i % 9), 0.6f, 0.4f));
    }
    std::vector<DrawItem> leafy = plain;
    for (int i = 0; i < 150; ++i) {
        const float x = static_cast<float>((i * 29) % 31) - 15.0f, z = 1.0f - static_cast<float>((i * 41) % 37) * 0.45f;
        DrawItem leaf = box({x * 0.4f, 0.3f + 0.11f * static_cast<float>(i % 17), z}, {0.5f, 0.6f, 0.02f}, 0.2f, 0.6f, 0.2f);
        leaf.material = clipped;
        leafy.push_back(leaf);
    }
    scene.setShadowSettings(ShadowSettings{});
    scene.setGpuCulling(GpuWork::On);
    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 20000.0f;
    view.environment.ambientOcclusion.intensity = 0.0f;
    std::vector<SceneLight> lamps;
    for (int i = 0; i < 5; ++i) {
        SceneLight l;
        l.id = 5000 + static_cast<uint64_t>(i);
        l.type = LightType::Point;
        l.position = {static_cast<float>(i) * 2.5f - 5.0f, 2.5f, -2.0f - static_cast<float>(i % 3) * 3.0f};
        l.intensity = 20000.0f;
        l.range = 8.0f;
        l.castShadows = i < 3;
        lamps.push_back(l);
    }

    struct Case {
        const char* name;
        AntiAliasing aa;
        RenderPath path;
        GpuWork culling, occlusion;
    };
    const Case cases[] = {
        {"forward", AntiAliasing::None, RenderPath::ClusteredForward, GpuWork::On, GpuWork::Off},
        {"forward_cpu", AntiAliasing::None, RenderPath::ClusteredForward, GpuWork::Off, GpuWork::Off},
        {"forward_hidden", AntiAliasing::None, RenderPath::ClusteredForward, GpuWork::On, GpuWork::On},
        {"msaa", AntiAliasing::MSAA2, RenderPath::ClusteredForward, GpuWork::On, GpuWork::Off},
        {"msaa_hidden", AntiAliasing::MSAA4, RenderPath::ClusteredForward, GpuWork::On, GpuWork::On},
        {"deferred", AntiAliasing::None, RenderPath::Deferred, GpuWork::On, GpuWork::On},
        {"deferred_msaa", AntiAliasing::MSAA2, RenderPath::Deferred, GpuWork::On, GpuWork::On},
    };
    view.lighting.lights = lamps;
    for (const Case& c : cases) {
        QualityLevel quality;
        quality.antiAliasing = c.aa;
        scene.setQuality(quality);
        scene.setRenderPath(c.path);
        scene.setGpuCulling(c.culling);
        scene.setOcclusionCulling(c.occlusion);
        const SceneRenderer::TargetHandle targets[2] = {scene.createTarget(), scene.createTarget()};
        uint32_t worst = 0;
        int worstDiff = 0;
        for (int f = 0; f < 5; ++f) {
            view.cameraPosition = {-1.0f + 0.4f * static_cast<float>(f), 1.7f, 4};
            view.view = lookAt(view.cameraPosition, {view.cameraPosition.x + (f == 3 ? 2.0f : 0.0f), 1.2f, 0}, {0, 1, 0});
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            view.cut = f == 0;
            windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
                for (int t = 0; t < 2; ++t) {
                    scene.setTarget(targets[t]);
                    scene.ensureTarget(W, H);
                    scene.setDepthPrepass(t == 0 ? GpuWork::Off : GpuWork::On);
                    scene.render(cmd, frameIndex, view, leafy);
                    CHECK(scene.lastDepthPrepass() == (t == 1));  // (deferred: the leaves, whose shader has no G-buffer stage)
                }
            });
            Image pictures[2];
            for (int t = 0; t < 2; ++t) {
                scene.setTarget(targets[t]);
                pictures[t] = readback(app.device(), scene.colorImage(), W, H);
            }
            int maxDiff = 0;
            const uint32_t off = differingPixels(pictures[0], pictures[1], maxDiff);
            if (off > 0 || f == 4) {
                pictures[0].writePpm(outPrefix + "_depth_first_" + c.name + "_off.ppm");
                pictures[1].writePpm(outPrefix + "_depth_first_" + c.name + "_on.ppm");
            }
            worst = std::max(worst, off);
            worstDiff = std::max(worstDiff, maxDiff);
        }
        std::printf("  %-16s %u pixels differ at most (max %d)\n", c.name, worst, worstDiff);
        // Surfaces that meet at the same depth may come out in another order. Deferred: a pixel beside a leaf takes the plane of its
        // surface from the depth around it (meFacetNormal), and the leaf is in that depth only when it is drawn first.
        const bool deferred = c.path == RenderPath::Deferred;
        CHECK(worst < W * H / (deferred ? 400 : 5000));
        if (deferred) CHECK(worstDiff <= 16);
        app.device().waitIdle();
        scene.setTarget(0);
        for (const SceneRenderer::TargetHandle t : targets) scene.destroyTarget(t);
    }

    // Auto: with alpha-clipped materials, or from some lamps on
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setOcclusionCulling(GpuWork::Auto);
    scene.setDepthPrepass(GpuWork::Auto);
    auto decides = [&](const std::vector<DrawItem>& items, size_t lights) {
        view.lighting.lights.assign(lamps.begin(), lamps.begin() + static_cast<std::ptrdiff_t>(lights));
        windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) {
            scene.ensureTarget(W, H);
            scene.render(cmd, frameIndex, view, items);
        });
        return scene.lastDepthPrepass();
    };
    CHECK(!decides(plain, 0));
    CHECK(!decides(plain, 3));
    CHECK(decides(plain, 4));
    CHECK(decides(leafy, 0));
}
