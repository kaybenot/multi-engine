// Deferred lighting against clustered forward on the GPU (docs/design/deferred-rendering.md): one scene with every kind
// of surface the two paths treat differently, rendered with both. Both light with meShadeLit(), so the pictures may
// differ only by what the G-buffer rounds. Two exceptions: screen-space effects know alpha-clipped surfaces only from the
// G-buffer (the prepass has no normals of them), so those pixels do not count there; and with MSAA deferred lights a
// surface at a place its samples see, forward at the pixel's center even where another surface is, so there both are
// held against a supersampled picture. Included by RenderTests.cpp, inside its anonymous namespace.

void testDeferred(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("deferred against forward\n");
    using namespace me::shadergraph;
    std::vector<std::pair<ShaderHandle, MaterialHandle>> made;
    auto material = [&](const char* name, const Graph& g) -> MaterialHandle {
        std::string error;
        const CompiledShader compiled = compileGraph(app.device().caps(), g, std::string("deferred_") + name);
        const ShaderHandle sh = compiled.vertexSpirv.empty() ? 0 : scene.createShader(compiled, &error);
        const MaterialHandle m = sh ? scene.createMaterial(sh, MaterialFile{}) : 0;
        if (!m) std::printf("  no material %s: %s\n", name, error.c_str());
        CHECK(m != 0);
        made.push_back({sh, m});
        return m;
    };
    // the Fragment master's inputs: base color 0, normal 1, metallic 2, smoothness 3, emission 4, occlusion 5, alpha 6
    auto lit = [&](float metallic, float smoothness) {
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        Node* f = g.find(g.master(false));
        f->values[2] = {metallic, 0, 0, 0};
        f->values[3] = {smoothness, 0, 0, 0};
        return g;
    };
    const MaterialHandle metal = material("metal", lit(1.0f, 0.85f));
    const MaterialHandle glossy = material("glossy", lit(0.0f, 0.95f));
    Graph emissive = lit(0.0f, 0.3f);
    emissive.find(emissive.master(false))->values[4] = {3000.0f, 9000.0f, 1500.0f, 0};
    emissive.find(emissive.master(false))->values[5] = {0.4f, 0, 0, 0};
    const MaterialHandle glow = material("emissive", emissive);
    Graph bumpy = lit(0.2f, 0.6f);
    {
        const NodeId noise = bumpy.add("proc.simplenoise", 0, 0), normal = bumpy.add("art.normalfromheight", 0, 0);
        CHECK(bumpy.connect(noise, 0, normal, 0));
        CHECK(bumpy.connect(normal, 0, bumpy.master(false), 1));
    }
    const MaterialHandle bumps = material("normals", bumpy);
    Graph clipped = lit(0.0f, 0.4f);
    clipped.settings.alphaClip = true;
    clipped.settings.cull = CullMode::Off;
    {
        const NodeId noise = clipped.add("proc.simplenoise", 0, 0);
        CHECK(clipped.connect(noise, 0, clipped.master(false), 6));
    }
    const MaterialHandle clip = material("clip", clipped);
    const MaterialHandle unlit = material("unlit", makeDefaultGraph(MaterialModel::Unlit));
    Graph glass = lit(0.0f, 0.9f);
    glass.settings.transparent = true;
    glass.find(glass.master(false))->values[6] = {0.4f, 0, 0, 0};
    const MaterialHandle transparent = material("transparent", glass);

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.cameraPosition = {0, 5, 13};
    view.view = lookAt(view.cameraPosition, {0, 0.6f, 0}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    const Mat4 perspectiveProjection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.projection = perspectiveProjection;
    view.drawGrid = false;
    constexpr float kSun = 100000.0f, kLumens = 4.0f * 3.14159265f * 100000.0f;
    view.lighting.sunIntensity = 0.5f * kSun;
    view.lighting.ambientIntensity = 0.15f * kSun;
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 48, 24));
    std::vector<DrawItem> items;
    auto put = [&](Vec3 p, Vec3 size, std::array<float, 3> color, MaterialHandle m, MeshHandle mesh) {
        DrawItem item = box(p, size, color[0], color[1], color[2]);
        item.material = m;
        item.mesh = mesh;
        item.entity = static_cast<uint32_t>(items.size() + 1);
        items.push_back(item);
    };
    put({0, -0.1f, 0}, {40, 0.1f, 40}, {0.8f, 0.8f, 0.8f}, 0, 0);
    const MaterialHandle row[] = {0, metal, glossy, glow, bumps, clip, unlit};
    for (int i = 0; i < 7; ++i) {
        const float x = (static_cast<float>(i) - 3.0f) * 2.4f;
        const std::array<float, 3> color{0.3f + 0.1f * static_cast<float>(i), 0.8f - 0.08f * static_cast<float>(i), 0.35f + 0.25f * static_cast<float>(i % 3)};
        put({x, 0, 0}, {1.8f, 1.8f, 1.8f}, color, row[i], sphere);
        put({x + 0.5f, 0, -3}, {1.4f, 2.6f, 1.0f}, color, row[i], 0);
        put({x, 0, 3.2f}, {0.9f, 0.5f, 0.9f}, color, row[i], 0);  // (some hide parts of the others)
    }
    for (int i = 0; i < 24; ++i)  // behind the camera and far to the sides: culled
        put({i % 2 ? 60.0f : -60.0f, 0, static_cast<float>(i) * 4 - 20}, {1, 1, 1}, {0.5f, 0.5f, 0.5f}, row[i % 7], i % 3 ? sphere : 0);
    items[4].instance.highlight = 1.0f;  // the editor's selection
    put({-1.5f, 0.2f, 5}, {3.0f, 1.4f, 0.1f}, {0.4f, 0.7f, 0.9f}, transparent, 0);
    auto light = [&](LightType type, Vec3 p, Vec3 direction, std::array<float, 3> color, float intensity, float range, bool shadows) {
        SceneLight l;
        l.id = 500 + view.lighting.lights.size();
        l.type = type;
        l.position = p;
        l.direction = normalize(direction);
        for (int c = 0; c < 3; ++c) l.color[c] = color[static_cast<size_t>(c)];
        l.intensity = intensity * kLumens;
        l.range = range;
        l.castShadows = shadows;
        view.lighting.lights.push_back(l);
    };
    light(LightType::Spot, {-6, 5, 3}, {1, -2, -1}, {1, 0.8f, 0.5f}, 8, 14, true);
    light(LightType::Point, {4, 2.5f, 2}, {0, -1, 0}, {0.5f, 0.7f, 1}, 4, 9, true);
    light(LightType::Rect, {0, 3.5f, -1}, {0, -1, 0.2f}, {1, 0.5f, 0.8f}, 2, 8, false);
    for (int i = 0; i < 40; ++i)
        light(LightType::Point, {static_cast<float>(i % 10) * 1.8f - 8, 0.4f, static_cast<float>(i / 10) * 2.5f - 4}, {0, -1, 0},
              {i % 3 == 0 ? 1.0f : 0.2f, i % 3 == 1 ? 1.0f : 0.2f, i % 3 == 2 ? 1.0f : 0.2f}, 0.15f, 2.5f, false);
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;  // (follows the depth of earlier frames)
    scene.setLightAssignment(GpuWork::Auto);

    const EnvironmentSettings plain = view.environment;
    const float orthoX = 5.0f * static_cast<float>(W) / static_cast<float>(H);
    struct Case {
        const char* name;
        int frames;
        std::function<void(EnvironmentSettings&, QualityLevel&)> set;
        bool orthographic = false, contact = false, gpuCulling = false, msaa = false, effects = false;
    };
    const Case cases[] = {
        {"plain", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::None; }},
        {"effects", 12, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.sky.type = static_cast<int32_t>(SkyType::Physical);
             e.ambientOcclusion.intensity = 1.0f;
             e.ssr.enabled = 1;
         }, false, true, false, false, true},
        {"ssgi", 24, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.ssgi.enabled = 1;
         }, false, false, false, false, true},
        {"taa_fog", 16, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::TAA;
             q.renderScale = 0.75f;
             e.sky.type = static_cast<int32_t>(SkyType::Physical);
             e.ambientOcclusion.intensity = 1.0f;
             e.fog.enabled = 1;
             e.fog.volumetric = 1;
         }, false, false, false, false, true},
        {"culled", 3, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.ambientOcclusion.intensity = 1.0f;
         }, false, false, true, false, true},
        {"orthographic", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::None; }, true},
        {"msaa", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::MSAA4; }, false, false, true, true},
        {"msaa_effects", 12, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::MSAA4;
             e.sky.type = static_cast<int32_t>(SkyType::Physical);
             e.ambientOcclusion.intensity = 1.0f;
             e.ssr.enabled = 1;
         }, false, true, true, true, true},
    };
    std::vector<uint8_t> clipped2D(size_t{W} * H, 0);  // pixels near an alpha-clipped surface
    for (const Case& c : cases) {
        QualityLevel quality;
        view.environment = plain;
        c.set(view.environment, quality);
        view.orthographic = c.orthographic;
        view.projection = c.orthographic ? orthographic(-orthoX, orthoX, -5.0f, 5.0f, view.nearPlane, view.farPlane)
                                         : perspectiveProjection;
        shadows.contact.enabled = c.contact;
        scene.setShadowSettings(shadows);
        scene.setQuality(quality);
        uint32_t draws = 0;  // of the last picture
        const std::vector<DrawItem>* drawn = &items;
        auto ran = [&](const char* name) {
            for (const RGPassInfo& p : scene.graph().passInfo())
                if (p.name == name && !p.culled) return true;
            return false;
        };
        auto picture = [&](RenderPath path, GpuWork culling, uint32_t scale = 1) {
            const SceneRenderer::TargetHandle target = scene.createTarget();  // a new one: both start without history
            scene.setTarget(target);
            scene.ensureTarget(W * scale, H * scale);
            scene.setRenderPath(path);
            scene.setGpuCulling(culling);
            for (int f = 0; f < c.frames; ++f) {
                view.cut = f == 0;
                view.time = static_cast<float>(f) / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, *drawn); });
            }
            Image img = readback(app.device(), scene.colorImage(), W * scale, H * scale);
            CHECK(scene.activeRenderPath() == path);
            CHECK(scene.lastCulledOnGpu() == (culling == GpuWork::On));
            draws = scene.stats().drawCalls;
            CHECK((scene.lightingPathItems() > 0) == (path == RenderPath::Deferred));
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
            return img;
        };
        if (&c == &cases[0]) {
            std::vector<DrawItem> others;
            for (const DrawItem& item : items)
                if (item.material != clip) others.push_back(item);
            const Image with = picture(RenderPath::ClusteredForward, GpuWork::Off);
            drawn = &others;
            const Image without = picture(RenderPath::ClusteredForward, GpuWork::Off);
            drawn = &items;
            for (int y = 0; y < static_cast<int>(H); ++y)
                for (int x = 0; x < static_cast<int>(W); ++x) {
                    const size_t i = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4;
                    if (std::equal(with.rgba.begin() + static_cast<ptrdiff_t>(i), with.rgba.begin() + static_cast<ptrdiff_t>(i) + 3,
                                   without.rgba.begin() + static_cast<ptrdiff_t>(i)))
                        continue;
                    for (int v = std::max(y - 4, 0); v <= std::min(y + 4, static_cast<int>(H) - 1); ++v)
                        for (int u = std::max(x - 4, 0); u <= std::min(x + 4, static_cast<int>(W) - 1); ++u)
                            clipped2D[static_cast<size_t>(v) * W + static_cast<size_t>(u)] = 1;
                }
        }
        const Image forward = picture(RenderPath::ClusteredForward, GpuWork::Off);
        const Image again = picture(RenderPath::ClusteredForward, GpuWork::Off);  // what differs by itself (noise over frames)
        const Image deferred = picture(RenderPath::Deferred, GpuWork::Off);
        CHECK(ran(c.msaa ? "Deferred Lighting (MSAA)" : "Deferred Lighting") && ran(c.msaa ? "G-Buffer (MSAA)" : "G-Buffer"));
        if (c.effects && app.device().caps().tier == rhi::Tier::Full) {
            // the effects read the G-buffer: the prepass only draws the unlit objects, and nothing when there are none
            CHECK(ran("Depth Prepass"));
            std::vector<DrawItem> litItems;
            for (const DrawItem& item : items)
                if (item.material != unlit) litItems.push_back(item);
            drawn = &litItems;
            picture(RenderPath::Deferred, GpuWork::Off);
            CHECK(!ran("Depth Prepass") && ran(c.msaa ? "G-Buffer (MSAA)" : "G-Buffer"));
            drawn = &items;
        }
        if (c.gpuCulling) {
            // the G-buffer and the forward rest from the GPU's culled lists: the same picture, never more draw calls
            const uint32_t cpuDraws = draws;
            const Image culled = picture(RenderPath::Deferred, GpuWork::On);
            CHECK(culled.rgba == deferred.rgba);
            CHECK(draws <= cpuDraws);
            std::printf("  GPU culling: %s, %u draw calls (CPU %u)\n", culled.rgba == deferred.rgba ? "the same picture" : "ANOTHER picture", draws, cpuDraws);
        }
        forward.writePpm(outPrefix + "_deferred_" + c.name + "_forward.ppm");
        deferred.writePpm(outPrefix + "_deferred_" + c.name + "_deferred.ppm");
        struct Diff {
            int max = 0;
            uint32_t off = 0;  // pixels with a channel off by more than 4 / 255
            double mean = 0;
        };
        auto compare = [&](const Image& a, const Image& b) {
            Diff d;
            for (size_t i = 0; i + 3 < a.rgba.size() && i + 3 < b.rgba.size(); i += 4) {
                if (c.effects && clipped2D[i / 4]) continue;
                int worst = 0;
                for (size_t k = 0; k < 3; ++k) {
                    const int v = std::abs(static_cast<int>(a.rgba[i + k]) - static_cast<int>(b.rgba[i + k]));
                    d.mean += v;
                    worst = std::max(worst, v);
                }
                d.max = std::max(d.max, worst);
                if (worst > 4) ++d.off;
            }
            d.mean /= static_cast<double>(W) * H * 3;
            return d;
        };
        const Diff noise = compare(forward, again), diff = compare(forward, deferred);
        // (reflections: Deferred knows the roughness before materials read them and averages the rays of a surface's cone)
        const uint32_t allowed = view.environment.ssr.enabled ? W * H / 300 : W * H / 1000;
        std::printf("  %-12s mean %.4f, max %d, %u pixels off by more than 4 (forward twice: %.4f, %d, %u)\n", c.name, diff.mean, diff.max, diff.off,
                    noise.mean, noise.max, noise.off);
        CHECK(forward.rgba.size() == size_t{W} * H * 4 && deferred.rgba.size() == forward.rgba.size());
        if (!c.msaa) {
            CHECK(diff.off <= noise.off + allowed);
            CHECK(diff.mean <= noise.mean + 0.1);
            continue;
        }
        // MSAA: every pixel of a picture without it at 4 x 4 the resolution, averaged
        constexpr uint32_t kScale = 4;
        QualityLevel plainQuality = quality;
        plainQuality.antiAliasing = AntiAliasing::None;
        scene.setQuality(plainQuality);
        const Image large = picture(RenderPath::ClusteredForward, GpuWork::Off, kScale);
        Image reference = forward;
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x)
                for (size_t k = 0; k < 3; ++k) {
                    uint32_t sum = 0;
                    for (uint32_t s = 0; s < kScale * kScale; ++s)
                        sum += large.rgba[(size_t{y * kScale + s / kScale} * W * kScale + x * kScale + s % kScale) * 4 + k];
                    reference.rgba[(size_t{y} * W + x) * 4 + k] = static_cast<uint8_t>(sum / (kScale * kScale));
                }
        reference.writePpm(outPrefix + "_deferred_" + c.name + "_reference.ppm");
        const Diff forwardError = compare(reference, forward), deferredError = compare(reference, deferred);
        std::printf("  %-12s against 16 x supersampling: forward %.4f, %u pixels off, deferred %.4f, %u pixels off\n", c.name, forwardError.mean,
                    forwardError.off, deferredError.mean, deferredError.off);
        CHECK(deferredError.mean <= forwardError.mean * 1.02 + 0.01);
        CHECK(deferredError.off <= forwardError.off + allowed);
    }
    app.device().waitIdle();
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setGpuCulling(GpuWork::Auto);
    scene.setQuality(QualityLevel{});
    scene.setShadowSettings(ShadowSettings{});
    for (const auto& [sh, m] : made) {
        if (m) scene.destroyMaterial(m);
        if (sh) scene.destroyShader(sh);
    }
}

// Screen-space reflections on what the G-buffer says of a surface (screenfx.slang csSSR, reflections.slang): a rough floor with a
// fine normal map reflects a bright wall evenly instead of in grains, as strongly as the wall fills its cone, and the same in every
// frame; surfaces too rough for reflections get no rays without those beside them losing any.
void testReflectionsOfGBuffer(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    if (app.device().caps().tier != rhi::Tier::Full) return;  // (no SSR)
    std::printf("reflections on the G-buffer's surfaces\n");
    using namespace me::shadergraph;
    std::vector<std::pair<ShaderHandle, MaterialHandle>> made;
    auto material = [&](const char* name, float smoothness, bool bumpy) -> MaterialHandle {
        Graph graph = makeDefaultGraph(MaterialModel::Lit);
        graph.find(graph.master(false))->values[3] = {smoothness, 0, 0, 0};
        if (bumpy) {
            const NodeId noise = graph.add("proc.simplenoise", 0, 0), normal = graph.add("art.normalfromheight", 0, 0);
            graph.find(noise)->values[1] = {2500.0f, 0, 0, 0};
            graph.find(normal)->values[1] = {0.05f, 0, 0, 0};
            CHECK(graph.connect(noise, 0, normal, 0));
            CHECK(graph.connect(normal, 0, graph.master(false), 1));
        }
        const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, std::string("reflecting_") + name));
        const MaterialHandle m = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
        CHECK(m != 0);
        made.push_back({shader, m});
        return m;
    };
    const MaterialHandle stone = material("stone", 0.38f, true), matte = material("matte", 0.1f, false), polished = material("polished", 0.9f, false);

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.cameraPosition = {0, 1.7f, 7};
    view.view = lookAt(view.cameraPosition, {0, 0.6f, -4}, {0, 1, 0});
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.1f, 0.25f, 1.0f});  // onto the wall
    view.lighting.sunIntensity = 100000.0f;
    view.lighting.ambientIntensity = 1000.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 12.0f;
    view.environment.bloom.intensity = 0.0f;
    const RenderPath pathBefore = scene.renderPath();
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    scene.setShadowSettings(shadows);
    // the picture in linear light
    auto picture = [&](RenderPath path, bool reflections, const std::vector<DrawItem>& items, const char* name, int frames = 4) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        scene.setRenderPath(path);
        view.environment.ssr.enabled = reflections ? 1 : 0;
        for (int f = 0; f < frames; ++f) {
            view.cut = f == 0;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        img.writePpm(outPrefix + "_reflections_" + name + ".ppm");
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        std::vector<float> light(size_t{W} * H);
        for (size_t i = 0; i < light.size(); ++i) light[i] = std::pow(static_cast<float>(img.rgba[i * 4 + 1]) / 255.0f, 2.2f);
        return light;
    };
    auto thing = [](Vec3 p, Vec3 size, float color, MaterialHandle m) {
        DrawItem item = box(p, size, color, color, color);
        item.material = m;
        return item;
    };
    const DrawItem wall = thing({0, 0, -5}, {8, 3, 0.3f}, 0.9f, matte);

    // the reflection alone in the middle of the floor: how far a pixel is from the mean of those around it
    const std::vector<DrawItem> rough = {thing({0, -0.1f, 0}, {40, 0.1f, 40}, 0.02f, stone), wall};
    const std::vector<float> with = picture(RenderPath::Deferred, true, rough, "stone", 24), next = picture(RenderPath::Deferred, true, rough, "stone_next", 25),
                             without = picture(RenderPath::Deferred, false, rough, "stone_off");
    double grain = 0, reflected = 0, change = 0, rows[2] = {};
    for (uint32_t y = 200; y < 290; ++y)
        for (uint32_t x = 220; x < 420; ++x) {
            const auto at = [&](uint32_t u, uint32_t v) { return static_cast<double>(with[size_t{v} * W + u] - without[size_t{v} * W + u]); };
            double around = 0;
            for (uint32_t v = y - 4; v <= y + 4; ++v)
                for (uint32_t u = x - 4; u <= x + 4; ++u) around += at(u, v) / 81.0;
            grain += std::abs(at(x, y) - around);
            reflected += std::abs(around);
            change += std::abs(next[size_t{y} * W + x] - with[size_t{y} * W + x]);
            if (y < 210) rows[0] += around / (10.0 * 200.0);
            if (y >= 280) rows[1] += around / (10.0 * 200.0);
        }
    std::printf("  a rough floor's reflection: %.4f, its grain %.0f %% of it, its change to the next frame %.1f %%, near the wall %.1f times that far from it\n",
                reflected / (90.0 * 200.0), 100.0 * grain / std::max(reflected, 1e-9), 100.0 * change / std::max(reflected, 1e-9), rows[0] / std::max(rows[1], 1e-9));
    CHECK(reflected / (90.0 * 200.0) > 0.05);
    CHECK(grain < 0.12 * reflected);
    CHECK(change < 0.05 * reflected);
    CHECK(rows[0] > 5.0 * rows[1]);  // (the wall fills 32 % of the cone there and 3.4 % here: GGX, counted)

    // Smooth floors, darker than what they reflect, in front of a row of posts: a clean picture of them, the same in every frame. (Rays were
    // spread over the cone of glass but hardly averaged: red grains in a shop window in place of the car in front of it.)
    std::vector<DrawItem> posts;
    for (int i = 0; i < 9; ++i) posts.push_back(thing({(static_cast<float>(i) - 4.0f) * 1.2f, 0, -5}, {0.5f, 3, 0.3f}, 0.9f, matte));
    for (const float smoothness : {0.95f, 0.88f, 0.8f, 0.7f}) {
        std::vector<DrawItem> smooth = posts;
        const std::string name = "glass" + std::to_string(static_cast<int>(smoothness * 100.0f + 0.5f));
        smooth.push_back(thing({0, -0.1f, 0}, {40, 0.1f, 40}, 0.02f, material(name.c_str(), smoothness, false)));
        const std::vector<float> now = picture(RenderPath::Deferred, true, smooth, name.c_str(), 24), after = picture(RenderPath::Deferred, true, smooth, (name + "_next").c_str(), 25),
                                 off = picture(RenderPath::Deferred, false, smooth, (name + "_off").c_str());
        double light = 0, flicker = 0;
        for (uint32_t y = 200; y < 290; ++y)
            for (uint32_t x = 160; x < 480; ++x) {
                const size_t i = size_t{y} * W + x;
                light += std::abs(now[i] - off[i]);
                flicker += std::abs(after[i] - now[i]);
            }
        std::printf("  a floor of smoothness %.2f: %.4f reflected, its change to the next frame %.1f %%\n", smoothness, light / (90.0 * 320.0), 100.0 * flicker / std::max(light, 1e-9));
        CHECK(light / (90.0 * 320.0) > 0.01);
        CHECK(flicker < 0.06 * light);
    }

    // A glowing tube in front of a dark wall, both mirrored by a floor of glass: the tube shows once, in its place. The mirrored wall, which
    // the picture shows right beside the tube, takes none of its light. (A red line across every shop window from one neon sign.)
    {
        Graph graph = makeDefaultGraph(MaterialModel::Lit);
        graph.find(graph.master(false))->values[4] = {200000.0f, 200000.0f, 200000.0f, 0};
        const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, "reflecting_neon"));
        const MaterialHandle neon = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
        CHECK(neon != 0);
        made.push_back({shader, neon});
        std::vector<DrawItem> dark = {thing({0, -0.1f, 0}, {40, 0.1f, 40}, 0.02f, material("glass_floor", 0.88f, false)), thing({0, 0, -5}, {30, 6, 0.3f}, 0.02f, matte)};
        const std::vector<float> plain = picture(RenderPath::Deferred, true, dark, "neon_off", 8);
        dark.push_back(thing({0, 1.97f, 0}, {5, 0.06f, 0.06f}, 0.9f, neon));
        const std::vector<float> lit = picture(RenderPath::Deferred, true, dark, "neon", 8);
        double image = 0, spill = 0;
        for (uint32_t x = 270; x < 370; ++x) {
            for (uint32_t y = 292; y < 322; ++y) image += std::max(lit[size_t{y} * W + x] - plain[size_t{y} * W + x], 0.0f) / 100.0;
            for (uint32_t y = 232; y < 264; ++y) spill += std::max(lit[size_t{y} * W + x] - plain[size_t{y} * W + x], 0.0f) / 100.0;
        }
        std::printf("  a glowing tube in a floor of glass: %.3f in its place, %.3f on the mirrored wall behind it\n", image, spill);
        CHECK(image > 0.7);
        CHECK(spill < 0.05 * image);
    }

    // stripes of matte and polished floor: rays only for the polished ones, which show what a floor polished everywhere shows
    std::vector<DrawItem> stripes = {wall}, plain = {wall};
    for (int i = 0; i < 24; ++i) {
        const Vec3 at{(static_cast<float>(i) - 11.5f) * 0.4f, -0.1f, 1}, size{0.4f, 0.1f, 11};
        stripes.push_back(thing(at, size, 0.1f, i % 2 ? matte : polished));
        plain.push_back(thing(at, size, 0.1f, polished));
    }
    const std::vector<float> all = picture(RenderPath::Deferred, true, plain, "polished"), some = picture(RenderPath::Deferred, true, stripes, "stripes"),
                             none = picture(RenderPath::Deferred, false, plain, "polished_off");
    size_t reflecting = 0, same = 0;
    for (uint32_t y = 200; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const size_t i = size_t{y} * W + x;
            if (std::abs(all[i] - none[i]) < 0.05f) continue;
            ++reflecting;
            same += std::abs(all[i] - some[i]) < 0.02f ? 1 : 0;
        }
    std::printf("  matte and polished stripes: %zu of %zu pixels as on a floor polished everywhere\n", same, reflecting);
    CHECK(reflecting > 1000);
    CHECK(same > reflecting * 40 / 100 && same < reflecting * 60 / 100);  // (every second stripe; the pixels at its edges share half a texel with the matte one)

    scene.setRenderPath(pathBefore);
    scene.setQuality(qualityBefore);
    for (const auto& [shader, m] : made) {
        if (m) scene.destroyMaterial(m);
        if (shader) scene.destroyShader(shader);
    }
}

// A bump that faces sideways on a wall seen from the front reflects toward the viewer only what is behind the wall: nothing. (Woven
// cloth under an open sky had single pixels as bright as the sky, which flickered when the camera turned.) Flat surfaces seen at a
// grazing angle keep their reflection.
// Noon turned into night by a menu: the light of the sky in the shade is the night's in the very next frame, not a sixth of it after the
// other (what gathers light over many frames, such as screen-space GI, would keep the day's for seconds).
void testSkyAfterJump(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("the sky's light after noon became night\n");
    const uint32_t W = 160, H = 90;
    SceneView view;
    view.fovY = 0.5f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.cameraPosition = {0, 2, 8};
    view.view = lookAt(view.cameraPosition, {0, 2, 0}, {0, 1, 0});
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    view.environment.physicalSky.aerialPerspective = 0.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 4.0f;
    view.environment.bloom.intensity = 0.0f;
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    CHECK(quality.skyUpdateFrames > 1);
    auto sun = [&](float lux) {
        view.lighting.sunIntensity = lux;
        view.lighting.sunDirection = normalize(Vec3{0.2f, 1.0f, -0.6f});  // behind the wall the camera looks at
    };
    // the wall in its own shade, in the first frame at night
    auto night = [&](int daysBefore) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        const std::vector<DrawItem> items = {box({0, 2, -0.3f}, {20, 20, 0.3f}, 0.8f, 0.8f, 0.8f)};
        for (int f = 0; f <= daysBefore; ++f) {
            sun(f < daysBefore ? 100000.0f : 100.0f);
            view.cut = f == 0;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        img.writePpm(outPrefix + (daysBefore ? "_night_after_noon.ppm" : "_night.ppm"));
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        double sum = 0;
        for (uint32_t y = H / 2 - 10; y < H / 2 + 10; ++y)
            for (uint32_t x = W / 2 - 10; x < W / 2 + 10; ++x) sum += std::pow(img.rgba[(size_t{y} * W + x) * 4 + 1] / 255.0, 2.2) / 400.0;
        return sum;
    };
    const double fresh = night(0), after = night(5);
    std::printf("  a wall in the shade: at night %.4f, in the first frame after noon %.4f\n", fresh, after);
    CHECK(fresh > 0.002);
    CHECK(fresh < 0.7);
    CHECK(std::abs(after - fresh) < 0.1 * fresh);
    scene.setQuality(qualityBefore);
}

void testReflectionsOfBumps(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("reflections of the surroundings on bumps\n");
    using namespace me::shadergraph;
    std::vector<std::pair<ShaderHandle, MaterialHandle>> made;
    auto material = [&](const char* name, bool sideways) -> MaterialHandle {
        Graph graph = makeDefaultGraph(MaterialModel::Lit);
        graph.find(graph.master(false))->values[3] = {0.35f, 0, 0, 0};
        if (sideways) {
            const NodeId normal = graph.add("input.vector3", 0, 0);
            graph.find(normal)->values[0] = {0.98f, 0, 0, 0};
            graph.find(normal)->values[1] = {0.0f, 0, 0, 0};
            graph.find(normal)->values[2] = {0.2f, 0, 0, 0};
            CHECK(graph.connect(normal, 0, graph.master(false), 1));
        }
        const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, std::string("bumps_") + name));
        const MaterialHandle m = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
        CHECK(m != 0);
        made.push_back({shader, m});
        return m;
    };
    const MaterialHandle flat = material("flat", false), sideways = material("sideways", true);

    const uint32_t W = 320, H = 180;
    SceneView view;
    view.fovY = 0.5f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 1000.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 7.0f;
    view.environment.bloom.intensity = 0.0f;
    const RenderPath pathBefore = scene.renderPath();
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    // the light of a black wall (its reflection alone) in the middle of the picture
    auto reflected = [&](RenderPath path, MaterialHandle m, Vec3 camera, const char* name) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        scene.setRenderPath(path);
        view.cameraPosition = camera;
        view.view = lookAt(camera, {0, 0, 0}, {0, 1, 0});
        DrawItem wall = box({0, -20, -0.3f}, {40, 40, 0.3f}, 0, 0, 0);
        wall.material = m;
        const std::vector<DrawItem> items = {wall};
        for (int f = 0; f < 3; ++f) {
            view.cut = f == 0;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        img.writePpm(outPrefix + "_bumps_" + name + (path == RenderPath::Deferred ? "_deferred" : "_forward") + ".ppm");
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        double sum = 0;
        for (uint32_t y = H / 2 - 10; y < H / 2 + 10; ++y)
            for (uint32_t x = W / 2 - 10; x < W / 2 + 10; ++x) sum += std::pow(img.rgba[(size_t{y} * W + x) * 4 + 1] / 255.0, 2.2) / 400.0;
        return sum;
    };
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const double front = reflected(path, flat, {0, 0, 8}, "front"), bump = reflected(path, sideways, {0, 0, 8}, "sideways"),
                     grazing = reflected(path, flat, {8, 0, 0.8f}, "grazing");
        std::printf("  %s: a wall from the front %.4f, bumps that face sideways %.4f, the wall at a grazing angle %.4f\n",
                    path == RenderPath::Deferred ? "deferred" : "forward", front, bump, grazing);
        CHECK(front > 0.002);
        CHECK(bump < 0.5 * front);
        CHECK(grazing > 2.0 * front);
    }

    scene.setRenderPath(pathBefore);
    scene.setQuality(qualityBefore);
    for (const auto& [shader, m] : made) {
        if (m) scene.destroyMaterial(m);
        if (shader) scene.destroyShader(shader);
    }
}
