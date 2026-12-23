// Deferred lighting against clustered forward on the GPU (docs/design/deferred-rendering.md): one scene with every kind
// of surface the two paths treat differently, rendered with both. Both light with meShadeLit(), so the pictures may
// differ only by what the G-buffer rounds. Included by RenderTests.cpp, inside its anonymous namespace.

// Compiles a graph's generated source with slangc for this device; empty stages when slangc fails.
CompiledShader compileGraph(const rhi::Caps& caps, const me::shadergraph::Graph& graph, const std::string& name) {
    using namespace me::shadergraph;
    namespace fs = std::filesystem;
    CodeGenOptions options;
    options.name = name;
    const CodeGenResult gen = generate(graph, options);
    CHECK(gen.ok());
    const fs::path dir = fs::temp_directory_path() / "me_render_tests";
    fs::create_directories(dir);
    const fs::path source = dir / (name + ".slang");
    std::ofstream(source) << gen.source;
    auto compile = [&](const char* entry, const char* stage, bool table = false) {
        const fs::path out = dir / (name + "." + entry + (table ? ".table" : "") + rhi::shaderFileSuffix(caps));
        std::error_code ec;
        fs::remove(out, ec);  // never a file of an earlier run
        const char* target = caps.backend == rhi::Backend::WebGPU ? " -target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1"
                             : caps.tier == rhi::Tier::Compat     ? " -target spirv -profile spirv_1_3 -D ME_TIER_COMPAT=1"
                             : table                              ? " -target spirv -D ME_TEXTURE_TABLE=1"
                                                                  : " -target spirv";
        std::string cmd = std::string("\"") + ME_TEST_SLANGC + "\" \"" + source.string() + "\" -I \"" + ME_TEST_SHADER_LIB + "\"" + target +
                          " -fvk-use-entrypoint-name -entry " + entry + " -stage " + stage + " -o \"" + out.string() + "\"";
#ifdef _WIN32
        cmd = "\"" + cmd + "\"";  // cmd.exe /c strips the outer quotes
#endif
        if (std::system(cmd.c_str()) != 0) return std::vector<uint32_t>{};
        std::ifstream f(out, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        std::vector<uint32_t> w((bytes.size() + 3) / 4, 0u);
        if (!bytes.empty()) std::memcpy(w.data(), bytes.data(), bytes.size());
        return w;
    };
    CompiledShader shader = gen.shader;
    shader.vertexSpirv = compile("vsMain", "vertex");
    shader.fragmentSpirv = compile("psMain", "fragment");
    if (graph.settings.alphaClip) shader.shadowSpirv = compile("psShadow", "fragment");
    if (graph.settings.model == MaterialModel::Lit && !graph.settings.transparent) {
        shader.gbufferSpirv = compile("psGBuffer", "fragment");
        CHECK(!shader.gbufferSpirv.empty());
    }
    CHECK(!shader.vertexSpirv.empty() && !shader.fragmentSpirv.empty());
    if (shader.find(std::string(kTextureIndicesReference) + "0") && caps.resourceTables > 0) {  // the textures of all materials in one table
        shader.tableVertexSpirv = compile("vsMain", "vertex", true);
        shader.tableFragmentSpirv = compile("psMain", "fragment", true);
        if (!shader.shadowSpirv.empty()) shader.tableShadowSpirv = compile("psShadow", "fragment", true);
        if (!shader.gbufferSpirv.empty()) shader.tableGBufferSpirv = compile("psGBuffer", "fragment", true);
        CHECK(!shader.tableVertexSpirv.empty() && !shader.tableFragmentSpirv.empty());
    }
    shader.compatVertexSpirv = shader.wgslVertex = shader.vertexSpirv;
    shader.compatFragmentSpirv = shader.wgslFragment = shader.fragmentSpirv;
    shader.compatShadowSpirv = shader.wgslShadow = shader.shadowSpirv;
    shader.compatGBufferSpirv = shader.wgslGBuffer = shader.gbufferSpirv;
    return shader;
}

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
        bool orthographic = false, contact = false, gpuCulling = false, msaa = false;
    };
    const Case cases[] = {
        {"plain", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::None; }},
        {"effects", 12, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.sky.type = static_cast<int32_t>(SkyType::Physical);
             e.ambientOcclusion.intensity = 1.0f;
             e.ssr.enabled = 1;
         }, false, true},
        {"ssgi", 24, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.ssgi.enabled = 1;
         }},
        {"taa_fog", 16, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::TAA;
             q.renderScale = 0.75f;
             e.sky.type = static_cast<int32_t>(SkyType::Physical);
             e.ambientOcclusion.intensity = 1.0f;
             e.fog.enabled = 1;
             e.fog.volumetric = 1;
         }},
        {"culled", 3, [](EnvironmentSettings& e, QualityLevel& q) {
             q.antiAliasing = AntiAliasing::None;
             e.ambientOcclusion.intensity = 1.0f;
         }, false, false, true},
        {"orthographic", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::None; }, true},
        {"msaa", 3, [](EnvironmentSettings&, QualityLevel& q) { q.antiAliasing = AntiAliasing::MSAA4; }, false, false, false, true},
    };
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
        auto picture = [&](RenderPath path, GpuWork culling) {
            const SceneRenderer::TargetHandle target = scene.createTarget();  // a new one: both start without history
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            scene.setRenderPath(path);
            scene.setGpuCulling(culling);
            for (int f = 0; f < c.frames; ++f) {
                view.cut = f == 0;
                view.time = static_cast<float>(f) / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            }
            Image img = readback(app.device(), scene.colorImage(), W, H);
            CHECK(scene.activeRenderPath() == path);
            CHECK(scene.lastCulledOnGpu() == (culling == GpuWork::On && app.device().caps().indirectFirstInstance));
            draws = scene.stats().drawCalls;
            CHECK((scene.lightingPathItems() > 0) == (path == RenderPath::Deferred && !c.msaa));
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
            return img;
        };
        const Image forward = picture(RenderPath::ClusteredForward, GpuWork::Off);
        const Image again = picture(RenderPath::ClusteredForward, GpuWork::Off);  // what differs by itself (noise over frames)
        const Image deferred = picture(RenderPath::Deferred, GpuWork::Off);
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
        std::printf("  %-12s mean %.4f, max %d, %u pixels off by more than 4 (forward twice: %.4f, %d, %u)\n", c.name, diff.mean, diff.max, diff.off,
                    noise.mean, noise.max, noise.off);
        CHECK(forward.rgba.size() == size_t{W} * H * 4 && deferred.rgba.size() == forward.rgba.size());
        CHECK(diff.off <= noise.off + W * H / 1000);
        CHECK(diff.mean <= noise.mean + 0.1);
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
