// Decals (docs/design/decals.md): which way a picture lies, what stays as it was (outside the box, steep sides, other rendering
// layers), what covers what, normals, smoothness and emission, the limits, every way of drawing, glass, terrain, and decals of a
// world (components, placed ones, attached ones). Included by RenderTests.cpp, inside its anonymous namespace, after
// compile_graph.inl.

// Pictures made here, by asset id: four quarters (red, green / blue, nothing), a normal map bent towards U, ORM, and what the
// images for the documentation show: a crack, a splash, a painted arrow, a footprint.
struct DecalPictures {
    static constexpr uint64_t kQuarters = 0xdeca'0001ull, kBent = 0xdeca'0002ull, kOrm = 0xdeca'0003ull, kCrack = 0xdeca'0004ull, kCrackNormal = 0xdeca'0005ull,
                              kSplash = 0xdeca'0006ull, kArrow = 0xdeca'0007ull, kFoot = 0xdeca'0008ull;

    static float crackDepth(float x, float y) {  // 0..1, x and y in -1..1
        float deepest = 0.0f;
        for (int arm = 0; arm < 6; ++arm) {
            const float a = static_cast<float>(arm) * 1.05f + 0.3f * std::sin(static_cast<float>(arm) * 5.0f);
            const float along = x * std::cos(a) + y * std::sin(a), across = -x * std::sin(a) + y * std::cos(a);
            const float length = 0.65f + 0.3f * std::sin(static_cast<float>(arm) * 2.3f);
            if (along < 0.0f || along > length) continue;
            const float bend = 0.06f * std::sin(along * 14.0f + static_cast<float>(arm) * 1.7f) + 0.025f * std::sin(along * 41.0f + static_cast<float>(arm));
            const float width = 0.045f * (1.0f - along / length) + 0.006f;
            deepest = std::max(deepest, std::clamp(1.5f - std::abs(across - bend) / width, 0.0f, 1.0f));
        }
        return deepest;
    }
    static std::array<float, 4> color(uint64_t id, float u, float v) {  // sRGB, u to the right, v down
        const float x = u * 2.0f - 1.0f, y = 1.0f - v * 2.0f, r = std::sqrt(x * x + y * y), a = std::atan2(y, x);
        switch (id) {
            case kQuarters: return v < 0.5f ? (u < 0.5f ? std::array{1.0f, 0.0f, 0.0f, 1.0f} : std::array{0.0f, 1.0f, 0.0f, 1.0f})
                                            : (u < 0.5f ? std::array{0.0f, 0.0f, 1.0f, 1.0f} : std::array{1.0f, 1.0f, 1.0f, 0.0f});
            case kOrm: return {1.0f, 0.1f, 1.0f, 1.0f};
            case kCrack: {
                const float dust = std::clamp(0.5f - r * 0.6f, 0.0f, 0.35f);
                return {0.10f, 0.09f, 0.08f, std::max(crackDepth(x, y), dust)};
            }
            case kSplash: {
                float edge = 0.42f + 0.10f * std::sin(a * 5.0f) + 0.09f * std::sin(a * 11.0f + 1.0f) + 0.05f * std::sin(a * 23.0f);
                float inside = std::clamp((edge - r) * 40.0f, 0.0f, 1.0f);
                for (int i = 0; i < 14; ++i) {
                    const float da = static_cast<float>(i) * 2.4f, dr = 0.62f + 0.28f * std::sin(static_cast<float>(i) * 3.7f);
                    const float dx = x - std::cos(da) * dr, dy = y - std::sin(da) * dr;
                    inside = std::max(inside, std::clamp((0.025f + 0.03f * std::abs(std::sin(static_cast<float>(i)))- std::sqrt(dx * dx + dy * dy)) * 40.0f, 0.0f, 1.0f));
                }
                return {0.42f, 0.01f, 0.02f, inside};
            }
            case kArrow: {
                const bool head = y > 0.1f && y < 0.85f && std::abs(x) < (0.85f - y) * 0.75f, shaft = y <= 0.1f && y > -0.85f && std::abs(x) < 0.2f;
                const float worn = 0.75f + 0.25f * std::sin(x * 37.0f + std::sin(y * 29.0f) * 2.0f) * std::sin(y * 43.0f + x * 11.0f);
                return {0.95f, 0.85f, 0.25f, head || shaft ? worn : 0.0f};
            }
            case kFoot: {
                const auto oval = [&](float cx, float cy, float rx, float ry) { return (x - cx) * (x - cx) / (rx * rx) + (y - cy) * (y - cy) / (ry * ry) < 1.0f; };
                const bool sole = oval(0.0f, 0.35f, 0.36f, 0.5f) || oval(0.0f, -0.62f, 0.27f, 0.28f);
                return {0.12f, 0.08f, 0.05f, sole && std::sin(y * 40.0f) > -0.5f ? 0.8f : 0.0f};
            }
            default: return {1, 1, 1, 1};
        }
    }
    static bool load(uint64_t id, TextureData& out) {
        if ((id >> 16) != 0xdecaull) return false;
        const uint32_t size = id < kCrack ? 64 : 512;
        out.width = out.height = size;
        out.srgb = id != kBent && id != kOrm && id != kCrackNormal;
        std::vector<uint8_t> pixels(size_t{size} * size * 4);
        for (uint32_t y = 0; y < size; ++y)
            for (uint32_t x = 0; x < size; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size), v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);
                std::array<float, 4> c;
                if (id == kBent) {
                    c = {0.8f, 0.5f, 0.9f, 1.0f};
                } else if (id == kCrackNormal) {
                    const float px = u * 2 - 1, py = 1 - v * 2, e = 2.0f / static_cast<float>(size), h = crackDepth(px, py);
                    const Vec3 n = normalize(Vec3{(crackDepth(px + e, py) - h) * 2.0f, (crackDepth(px, py + e) - h) * 2.0f, 1.0f});
                    c = {n.x * 0.5f + 0.5f, n.y * 0.5f + 0.5f, n.z * 0.5f + 0.5f, 1.0f};
                } else {
                    c = color(id, u, v);
                }
                for (size_t i = 0; i < 4; ++i) pixels[(size_t{y} * size + x) * 4 + i] = static_cast<uint8_t>(std::clamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        out.mips.assign(1, std::move(pixels));
        return true;
    }
};

void testDecals(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("decals\n");
    using P = DecalPictures;
    constexpr uint64_t kShader = 0xdeca'1000ull;
    std::map<uint64_t, MaterialFile> files;
    auto material = [&](std::map<std::string, std::array<float, 4>> values, std::map<std::string, AssetId> textures = {}) {
        const uint64_t id = kShader + 1 + files.size();
        MaterialFile m;
        m.shader = kShader;
        m.values = std::move(values);
        m.textures = std::move(textures);
        files[id] = std::move(m);
        return id;
    };
    const auto number = [](float v) { return std::array<float, 4>{v, 0, 0, 0}; };
    const uint64_t quarters = material({{"_Smoothness", number(0.2f)}}, {{"_BaseMap", P::kQuarters}});
    const uint64_t red = material({{"_BaseColor", {1, 0, 0, 1}}, {"_Smoothness", number(0.2f)}}), green = material({{"_BaseColor", {0, 1, 0, 1}}, {"_Smoothness", number(0.2f)}});
    const uint64_t bent = material({{"_Smoothness", number(0.2f)}}, {{"_NormalMap", P::kBent}});
    const uint64_t metal = material({{"_Metallic", number(1)}, {"_Smoothness", number(0)}}, {{"_OrmMap", P::kOrm}});
    const uint64_t glowing = material({{"_BaseColor", {0, 0, 0, 1}}, {"_EmissionColor", {0, 0, 1, 1}}});
    const uint64_t crack = material({{"_Smoothness", number(0.1f)}, {"_NormalStrength", number(1.5f)}}, {{"_BaseMap", P::kCrack}, {"_NormalMap", P::kCrackNormal}});
    const uint64_t splash = material({{"_Smoothness", number(0.92f)}}, {{"_BaseMap", P::kSplash}});
    const uint64_t arrow = material({{"_Smoothness", number(0.35f)}}, {{"_BaseMap", P::kArrow}});
    const uint64_t foot = material({{"_Smoothness", number(0.6f)}}, {{"_BaseMap", P::kFoot}});

    std::string error;
    me::shadergraph::Graph graph;
    CHECK(me::shadergraph::fromJson(nlohmann::json::parse(me::editor::standardLitGraph()), graph, &error));
    AssetLoader loader;
    loader.texture = P::load;
    loader.shader = [&](uint64_t id, CompiledShader& out) {
        if (id != kShader) return false;
        out = compileGraph(app.device().caps(), graph, "standard_lit");
        return !out.vertexSpirv.empty();
    };
    loader.material = [&](uint64_t id, MaterialFile& out) {
        const auto it = files.find(id);
        if (it != files.end()) out = it->second;
        return it != files.end();
    };
    scene.setAssetLoader(loader);

    const uint32_t W = 480, H = 270;
    SceneView view;
    view.fovY = 0.9f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    auto look = [&](Vec3 from, Vec3 to) {
        view.cameraPosition = from;
        view.view = lookAt(from, to, {0, 1, 0});
    };
    look({0, 5, 2.5f}, {0, 0, 0});
    view.lighting.sunDirection = normalize(Vec3{0.6f, 1.0f, 0.1f});
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 10000.0f;
    const QualityLevel before = scene.quality();
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings noShadows;
    noShadows.enabled = false;
    scene.setShadowSettings(noShadows);
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    quality.decalResolution = 256;
    // (WebGPU draws into the window)
    CHECK(app.setOffscreen(true, 64, 64) || app.device().caps().backend == rhi::Backend::WebGPU);
    std::vector<DrawItem> items;
    auto pictureOf = [&](uint32_t width, uint32_t height, int frames, RenderPath path, GpuWork culling) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(width, height);
        scene.setQuality(quality);
        scene.setRenderPath(path);
        scene.setGpuCulling(culling);
        for (int f = 0; f < frames; ++f) {
            view.cut = f == 0;
            view.time = static_cast<float>(f) / 60.0f;
            view.deltaTime = 1.0f / 60.0f;
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
        }
        Image img = readback(app.device(), scene.colorImage(), width, height);
        CHECK(scene.activeRenderPath() == path);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return img;
    };
    auto picture = [&](RenderPath path = RenderPath::ClusteredForward, GpuWork culling = GpuWork::Off) { return pictureOf(W, H, 3, path, culling); };
    using Rgb = std::array<float, 3>;
    auto at = [&](const Image& img, Vec3 p) {
        float x = 0, y = 0, depth = 0;
        CHECK(projectToScreen(view.viewProj(), p, x, y, depth));
        return img.color(static_cast<int>(x * static_cast<float>(img.width)), static_cast<int>(y * static_cast<float>(img.height)));
    };
    auto show = [](const char* what, const Rgb& c) { std::printf("  %s: %.3f %.3f %.3f\n", what, c[0], c[1], c[2]); };
    auto strongest = [](const Rgb& c, size_t i) { return c[i] > 0.2f && c[i] > 1.6f * c[(i + 1) % 3] && c[i] > 1.6f * c[(i + 2) % 3]; };
    auto same = [](const Rgb& a, const Rgb& b, float off = 0.012f) { return std::abs(a[0] - b[0]) < off && std::abs(a[1] - b[1]) < off && std::abs(a[2] - b[2]) < off; };
    auto mean = [&](const Image& a, const Image& b) {
        double sum = 0;
        for (size_t i = 0; i < a.rgba.size() && i < b.rgba.size(); ++i) sum += std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i]));
        return sum / static_cast<double>(a.rgba.size());
    };
    auto onGround = [](Vec3 p, Vec3 size, uint64_t mat) {  // the top of the picture towards -z
        SceneDecal d;
        d.position = p;
        d.right = {1, 0, 0};
        d.up = {0, 0, -1};
        d.size = size;
        d.material = mat;
        d.drawDistance = 0.0f;
        return d;
    };
    std::vector<SceneDecal>& decals = view.lighting.decals;

    // (with --lean the pictures with and without a decal come from two compiled shaders, which round differently)
    const double unseen = g_lean ? 0.01 : 0.0;
    // (and without it none may come into use meanwhile, from the background: the pictures are compared bit by bit)
    const LeanPipelines::Mode leanBefore = scene.leanPipelines().mode();
    if (!g_lean) scene.leanPipelines().setMode(LeanPipelines::Mode::Off);
    // --- the picture, where it ends, what a step gets
    items = {box({0, -0.2f, 0}, {12, 0.2f, 12}, 0.5f, 0.5f, 0.5f), box({2.6f, 0, 0}, {0.8f, 0.4f, 0.8f}, 0.5f, 0.5f, 0.5f)};
    const Image none = picture();
    CHECK(scene.decalStats().shown == 0 && scene.decalStats().maps == 0);
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, quarters), onGround({2.6f, 0.2f, 0}, {1.6f, 1.6f, 1.0f}, red)};
    const Image quartersSeen = picture();
    quartersSeen.writePpm(outPrefix + "_decal_quarters.ppm");
    const auto stats = scene.decalStats();
    std::printf("  shown %u, maps %u of %u, made %llu\n", stats.shown, stats.maps, stats.capacity, static_cast<unsigned long long>(stats.made));
    CHECK(stats.shown == 2 && stats.maps == 1 && stats.made == 1);
    show("top left", at(quartersSeen, {-0.5f, 0, -0.5f}));
    show("top right", at(quartersSeen, {0.5f, 0, -0.5f}));
    show("bottom left", at(quartersSeen, {-0.5f, 0, 0.5f}));
    CHECK(strongest(at(quartersSeen, {-0.5f, 0, -0.5f}), 0) && strongest(at(quartersSeen, {0.5f, 0, -0.5f}), 1) && strongest(at(quartersSeen, {-0.5f, 0, 0.5f}), 2));
    for (Vec3 p : {Vec3{0.5f, 0, 0.5f}, Vec3{-1.1f, 0, -0.5f}, Vec3{-0.5f, 0, 1.1f}, Vec3{-2.0f, 0, -2.0f}}) CHECK(same(at(quartersSeen, p), at(none, p)));
    CHECK(strongest(at(quartersSeen, {2.6f, 0.4f, 0}), 0) && strongest(at(quartersSeen, {2.6f, 0, 0.6f}), 0));  // the step's top, the ground at its foot
    CHECK(same(at(quartersSeen, {2.6f, 0.2f, 0.4f}), at(none, {2.6f, 0.2f, 0.4f})));                            // its side is too steep
    decals[1].maxAngle = 180.0f;
    CHECK(strongest(at(picture(), {2.6f, 0.2f, 0.4f}), 0));

    // --- every way of drawing, the same picture
    const Image forward = picture();
    const Image deferred = picture(RenderPath::Deferred);
    std::printf("  deferred: mean %.4f off\n", mean(forward, deferred));
    CHECK(mean(forward, deferred) < 0.5);
    quality.antiAliasing = AntiAliasing::MSAA4;
    const Image smooth = picture();
    std::printf("  MSAA: mean %.4f off\n", mean(forward, smooth));
    CHECK(mean(forward, smooth) < 0.6);
    quality.antiAliasing = AntiAliasing::None;
    if (!compat) {
        const Image culled = picture(RenderPath::ClusteredForward, GpuWork::On);
        std::printf("  GPU culling: mean %.4f off\n", mean(forward, culled));
        CHECK(mean(forward, culled) < 0.05);
    }

    // --- what covers what: more in one place than a cluster has lights, the last one on top, unless one has a higher priority
    decals.clear();
    for (int i = 0; i < 400; ++i) decals.push_back(onGround({0, 0, 0}, {2, 2, 0.5f}, i == 399 ? green : red));
    CHECK(strongest(at(picture(), {0.5f, 0, 0}), 1) && scene.decalStats().shown == 400);
    if (!compat) {
        scene.setLightAssignment(GpuWork::On);
        CHECK(strongest(at(picture(), {0.5f, 0, 0}), 1));
        scene.setLightAssignment(GpuWork::Auto);
    }
    decals[7].priority = 1;
    CHECK(strongest(at(picture(), {0.5f, 0, 0}), 0));

    // --- limits: the nearest ones stay; the distance
    decals = {onGround({0, 0, -1.5f}, {1, 1, 0.5f}, red), onGround({0, 0, 1.0f}, {1, 1, 0.5f}, green)};
    quality.maxDecals = 1;
    const Image nearest = picture();
    CHECK(scene.decalStats().shown == 1 && strongest(at(nearest, {0, 0, 1.0f}), 1) && same(at(nearest, {0, 0, -1.5f}), at(none, {0, 0, -1.5f})));
    quality.maxDecals = 0;
    CHECK(mean(picture(), none) <= unseen);
    quality.maxDecals = 512;
    decals[0].drawDistance = 4.0f;
    CHECK(same(at(picture(), {0, 0, -1.5f}), at(none, {0, 0, -1.5f})) && scene.decalStats().shown == 1);

    // --- rendering layers, those above the first sixteen too
    for (uint32_t layer : {1u, 9u, 20u, 31u}) {
        decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, red)};
        decals[0].layers = 1u << layer;
        CHECK(mean(picture(), none) <= unseen);
        items[0].layers = 1u | (1u << layer);
        CHECK(strongest(at(picture(), {0.5f, 0, 0}), 0) && strongest(at(picture(RenderPath::Deferred), {0.5f, 0, 0}), 0));
        items[0].layers = 1;
    }

    // --- color and opacity
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, quarters)};
    decals[0].color[0] = 0.0f;
    CHECK(at(picture(), {-0.5f, 0, -0.5f})[0] < 0.1f);
    decals[0].color[0] = 1.0f;
    decals[0].opacity = 0.5f;
    const Rgb half = at(picture(), {-0.5f, 0, -0.5f}), full = at(quartersSeen, {-0.5f, 0, -0.5f}), bare = at(none, {-0.5f, 0, -0.5f});
    show("half as opaque", half);
    CHECK(half[1] > full[1] + 0.05f && half[1] < bare[1] - 0.05f);

    // --- only the normal: bent towards the sun it gets lighter, turned round darker, without a trace of its white color
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, bent)};
    decals[0].affectsColor = decals[0].affectsSmoothness = false;
    const Rgb toSun = at(picture(), {0.3f, 0, 0});
    decals[0].right = {-1, 0, 0};
    decals[0].up = {0, 0, 1};
    const Rgb fromSun = at(picture(), {0.3f, 0, 0}), level = at(none, {0.3f, 0, 0});
    show("bent towards the sun", toSun);
    show("away from it", fromSun);
    show("neither", level);
    CHECK(toSun[1] > level[1] + 0.01f && fromSun[1] < level[1] - 0.05f);
    decals[0].affectsNormal = false;
    CHECK(mean(picture(), none) <= unseen);

    // --- only smoothness and metal; emission
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, metal)};
    decals[0].affectsColor = false;
    const Rgb shiny = at(picture(), {0.3f, 0, 0});
    show("polished metal", shiny);
    CHECK(shiny[1] < 0.8f * level[1]);
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, glowing)};
    CHECK(strongest(at(picture(), {0.3f, 0, 0}), 2));
    decals[0].emission = 0.0f;
    CHECK(at(picture(), {0.3f, 0, 0})[2] < 0.25f);

    // --- a material that is not there: magenta, like a model's
    decals = {onGround({0, 0, 0}, {2, 2, 0.5f}, 0)};
    const Rgb missing = at(picture(), {0.3f, 0, 0});
    CHECK(missing[0] > 2.0f * missing[1] && missing[2] > 2.0f * missing[1]);

    // --- on glass
    {
        me::shadergraph::Graph glassGraph = me::shadergraph::makeDefaultGraph(me::shadergraph::MaterialModel::Lit);
        glassGraph.settings.transparent = true;
        me::shadergraph::Node* f = glassGraph.find(glassGraph.master(false));
        for (size_t i = 0; i < f->values.size(); ++i)
            if (f->values[i][0] == 1.0f && i + 1 == f->values.size()) f->values[i] = {0.2f, 0, 0, 0};  // alpha
        const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), glassGraph, "decal_glass"), &error);
        const MaterialHandle glass = scene.createMaterial(shader, MaterialFile{});
        CHECK(glass != 0);
        items.push_back(box({-2.2f, 0.6f, 0}, {1.6f, 0.05f, 1.6f}, 0.6f, 0.7f, 0.8f));
        items.back().material = glass;
        decals = {onGround({-2.2f, 0.65f, 0}, {1, 1, 0.3f}, red)};
        const Image onGlass = picture(), glassDeferred = picture(RenderPath::Deferred);
        CHECK(strongest(at(onGlass, {-2.2f, 0.65f, 0}), 0) && strongest(at(glassDeferred, {-2.2f, 0.65f, 0}), 0));
        items.pop_back();
        app.device().waitIdle();
        scene.destroyMaterial(glass);
        scene.destroyShader(shader);
    }

    // --- more materials than the texture array starts with: it grows, what was in it stays
    {
        decals.clear();
        for (int i = 0; i < 30; ++i) {
            const uint64_t m = material({{"_Smoothness", number(0.2f)}, {"_Metallic", number(static_cast<float>(i) * 0.001f)}}, {{"_BaseMap", P::kQuarters}});
            decals.push_back(onGround({static_cast<float>(i % 6) * 0.7f - 1.75f, 0, static_cast<float>(i / 6) * 0.7f - 1.4f}, {0.6f, 0.6f, 0.3f}, m));
        }
        const Image many = pictureOf(W, H, 6, RenderPath::ClusteredForward, GpuWork::Off);  // (at most 12 in a frame)
        many.writePpm(outPrefix + "_decal_many.ppm");
        CHECK(scene.decalStats().shown == 30 && scene.decalStats().maps >= 30 && scene.decalStats().capacity >= 32);
        for (const SceneDecal& d : decals) {
            const Vec3 p = d.position;
            if (p.x > 1.5f) continue;  // (the step)
            CHECK(strongest(at(many, p + Vec3{-0.15f, 0, -0.15f}), 0) && strongest(at(many, p + Vec3{0.15f, 0, -0.15f}), 1) && strongest(at(many, p + Vec3{-0.15f, 0, 0.15f}), 2));
        }
    }

    // --- a world: components, placed ones, on terrain and attached to an entity that moves
    {
        ComponentRegistry reg;
        registerBuiltins(reg);
        registerNetComponents(reg);
        registerRenderComponents(reg);
        registerTerrainComponents(reg);
        reg.finalize();
        World world(reg);
        namespace fs = std::filesystem;
        const fs::path root = fs::temp_directory_path() / ("me_decals_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(root / "Assets");
        AssetDatabase assets;
        CHECK(assets.open(root, &error));
        AssetDatabase* assetsBefore = activeAssets();
        setActiveAssets(&assets);
        TerrainMaterial ground = TerrainMaterial::defaultMaterial();
        CHECK(ground.save(root / "Assets" / "ground.terrainmat", &error));
        TerrainData data;
        data.create(65, 16.0f, 0.0f);
        const uint64_t groundId = assets.ensure(root / "Assets" / "ground.terrainmat");
        CHECK(data.save(root / "Assets" / "t.terrain", &error));
        const EntityId terrain = world.create();
        world.add<Transform>(terrain)->position = {-8, 0, -8};
        Terrain* t = world.add<Terrain>(terrain);
        *t = Terrain{};
        t->data = assets.ensure(root / "Assets" / "t.terrain");
        t->material = groundId;
        const EntityId sun = world.create();
        world.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.6f, -1.0f, 0.0f);
        world.add<DirectionalLight>(sun)->castShadows = 0;
        const EntityId eye = world.create();
        *world.add<Transform>(eye) = Transform{};
        world.get<Transform>(eye)->position = {0, 6, 0.01f};
        world.get<Transform>(eye)->rotation = quatFromYawPitchRoll(0.0f, -1.5707f, 0.0f);
        world.add<Camera>(eye);
        const Quat down = quatFromYawPitchRoll(0.0f, -1.5707963f, 0.0f);  // the picture's side up
        const EntityId sign = world.create();
        world.add<Transform>(sign)->rotation = down;
        world.get<Transform>(sign)->position = {-2, 0, 0};
        world.add<Decal>(sign)->material = red;
        const EntityId cart = world.create();
        world.add<Transform>(cart)->position = {2, 0, -1};
        PlacedDecal placed;
        placed.decal.material = green;
        placed.rotation = down;
        placed.attachedTo = cart;
        PlacedDecals::instance().place(&world, placed);
        placed.attachedTo = kInvalidEntity;
        placed.position = {0, 0, 0};
        placed.decal.material = glowing;
        PlacedDecals::instance().place(&world, placed);

        const SceneRenderer::TargetHandle output = scene.createTarget();
        scene.setTarget(output);
        scene.ensureTarget(W, H);
        scene.setQuality(quality);
        scene.setRenderPath(RenderPath::ClusteredForward);
        ClientFrame frame;
        frame.configure({&scene, nullptr, "render_tests", false});
        auto draw = [&](int frames) {
            for (int f = 0; f < frames; ++f) {
                app.pollEvents({});
                app.beginUi();
                frame.begin();
                ClientFrame::GameViewInput in;
                in.world = &world;
                in.aspect = static_cast<float>(W) / static_cast<float>(H);
                in.time = f / 60.0;
                in.deltaTime = 1.0f / 60.0f;
                CHECK(frame.prepareGameView(in));
                app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { frame.renderGameView(cmd, index); });
            }
            return readback(app.device(), scene.colorImage(), W, H);
        };
        // straight down from 6 m
        const float perMeter = static_cast<float>(H) * 0.5f / (6.0f * std::tan(world.get<Camera>(eye)->fieldOfView * 0.5f * 3.14159265f / 180.0f));
        auto below = [&](const Image& img, float x, float z) {
            return img.color(static_cast<int>(static_cast<float>(W) * 0.5f + x * perMeter), static_cast<int>(static_cast<float>(H) * 0.5f + z * perMeter));
        };
        const Image first = draw(8);
        first.writePpm(outPrefix + "_decal_terrain.ppm");
        show("a Decal on terrain", below(first, -2, 0));
        show("a placed one", below(first, 0, 0));
        show("an attached one", below(first, 2, -1));
        CHECK(scene.decalStats().shown == 3);
        CHECK(strongest(below(first, -2, 0), 0) && strongest(below(first, 0, 0), 2) && strongest(below(first, 2, -1), 1));
        world.get<Transform>(cart)->position = {2, 0, 1};
        const Image moved = draw(3);
        CHECK(strongest(below(moved, 2, 1), 1) && !strongest(below(moved, 2, -1), 1));
        world.destroy(cart);
        PlacedDecals::instance().clear(&world);
        draw(1);
        CHECK(scene.decalStats().shown == 1);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(output);
        setActiveAssets(assetsBefore);
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    // --- how it looks: for a person
    {
        scene.setShadowSettings(ShadowSettings{});
        quality = QualityLevel{};
        quality.decalResolution = 1024;
        look({1.6f, 1.9f, 4.6f}, {-0.1f, 0.75f, 0});
        view.lighting.sunDirection = normalize(Vec3{0.75f, 0.8f, 0.55f});
        view.lighting.sunIntensity = 90000.0f;
        view.lighting.ambientIntensity = 40000.0f;
        view.environment.exposure.mode = 0;  // fixed
        view.environment.exposure.fixedEV = 13.3f;
        view.projection = perspective(view.fovY, 16.0f / 9.0f, view.nearPlane, view.farPlane);
        items = {box({0, -0.2f, 0}, {14, 0.2f, 14}, 0.45f, 0.44f, 0.42f), box({0, 0, -1.6f}, {14, 5.0f, 0.3f}, 0.62f, 0.58f, 0.52f), box({1.6f, 0, -0.6f}, {0.9f, 0.9f, 0.9f}, 0.35f, 0.42f, 0.5f),
                 box({-2.2f, 0, -0.9f}, {0.7f, 1.7f, 0.7f}, 0.6f, 0.6f, 0.6f)};
        auto onWall = [&](Vec3 p, Vec3 size, uint64_t mat) {
            SceneDecal d = onGround(p, size, mat);
            d.up = {0, 1, 0};
            return d;
        };
        decals = {onWall({0.1f, 1.5f, -1.45f}, {1.8f, 1.8f, 0.5f}, crack), onGround({-0.7f, 0, 0.6f}, {1.7f, 1.7f, 0.5f}, splash), onGround({1.9f, 0, 1.3f}, {1.3f, 1.3f, 0.5f}, arrow),
                  onWall({-2.2f, 1.0f, -0.55f}, {1.1f, 1.1f, 0.6f}, splash)};
        for (int i = 0; i < 6; ++i) {
            decals.push_back(onGround({0.55f + 0.12f * static_cast<float>(i % 2 ? 1 : -1), 0, 2.2f - 0.42f * static_cast<float>(i)}, {0.3f, 0.42f, 0.3f}, foot));
        }
        pictureOf(1280, 720, 16, RenderPath::ClusteredForward, GpuWork::Off).writePpm(outPrefix + "_decal_room.ppm");
        decals.clear();
        pictureOf(1280, 720, 16, RenderPath::ClusteredForward, GpuWork::Off).writePpm(outPrefix + "_decal_room_without.ppm");
    }

    app.device().waitIdle();
    scene.setQuality(before);
    scene.leanPipelines().setMode(leanBefore);
    scene.setShadowSettings(shadowsBefore);
    scene.setAssetLoader({});
}
