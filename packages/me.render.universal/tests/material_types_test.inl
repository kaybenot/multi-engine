// The material types (docs/design/material-types.md), through the ready-made graphs projects get: skin, leaves, clear
// coat, cloth and glass. Each must show what it is for, none may give back more light than reaches it, and both render
// paths must show the same. Included by RenderTests.cpp, inside its anonymous namespace, after compile_graph.inl.

void testMaterialTypes(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("material types\n");
    std::string error;
    AssetLoader loader;
    constexpr uint64_t kLeafMap = 0x6d74'0001ull;  // opaque in the middle, nothing around it
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id != kLeafMap) return false;
        out.width = out.height = 16;
        out.srgb = true;
        out.mips.assign(1, {});
        for (int i = 0; i < 256; ++i) {
            const bool inside = std::abs(i % 16 - 8) < 6 && std::abs(i / 16 - 8) < 6;
            for (int c = 0; c < 4; ++c) out.mips[0].push_back(c < 3 || inside ? 255 : 0);
        }
        return true;
    };
    scene.setAssetLoader(loader);
    std::array<ShaderHandle, kSurfaceTypeCount> shaders{};
    for (int i = 0; i < kSurfaceTypeCount; ++i) {
        const auto type = static_cast<SurfaceType>(i);
        me::shadergraph::Graph graph;
        CHECK(me::shadergraph::fromJson(me::editor::surfaceGraph(type), graph, &error));
        CHECK(graph.settings.surface == type);
        const CompiledShader compiled = compileGraph(app.device().caps(), graph, "type_" + std::to_string(i));
        CHECK(compiled.state.surface == type && compiled.state.transparent == (type == SurfaceType::Glass));
        shaders[static_cast<size_t>(i)] = scene.createShader(compiled, &error);
        CHECK(shaders[static_cast<size_t>(i)] != 0);
    }
    using Values = std::map<std::string, std::array<float, 4>>;
    std::vector<MaterialHandle> made;
    const auto material = [&](SurfaceType type, Values values, std::map<std::string, AssetId> textures = {}) {
        MaterialFile file;
        file.values = std::move(values);
        file.textures = std::move(textures);
        made.push_back(scene.createMaterial(shaders[static_cast<size_t>(type)], file));
        CHECK(made.back() != 0);
        return made.back();
    };
    const auto number = [](float v) { return std::array<float, 4>{v, 0, 0, 0}; };

    const uint32_t W = 480, H = 270;
    SceneView view;
    const auto look = [&](Vec3 eye, Vec3 at, float fov = 0.7f) {
        view.cameraPosition = eye;
        view.view = lookAt(eye, at, {0, 1, 0});
        view.fovY = fov;
        view.nearPlane = 0.1f;
        view.farPlane = 100.0f;
        view.projection = perspective(fov, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    };
    view.drawGrid = false;
    const QualityLevel before = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;  // (no history, no jitter)
    scene.setQuality(quality);
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    const auto surroundings = [&](float light) {  // the same from everywhere
        for (float* c : {view.lighting.ambientSky, view.lighting.ambientEquator, view.lighting.ambientGround}) c[0] = c[1] = c[2] = 1.0f;
        view.lighting.ambientIntensity = light;
    };
    const auto sun = [&](Vec3 towards, float lux) {
        view.lighting.sunDirection = normalize(towards);
        view.lighting.sunIntensity = lux;
        for (float& c : view.lighting.sunColor) c = 1.0f;
    };
    // what a pixel shows, linear
    struct Picture {
        Image image;
        std::array<float, 3> at(int x, int y) const {  // the average of 3 x 3
            std::array<float, 3> sum{};
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const uint8_t* p = &image.rgba[(static_cast<size_t>(std::clamp(y + dy, 0, static_cast<int>(image.height) - 1)) * image.width +
                                                    static_cast<size_t>(std::clamp(x + dx, 0, static_cast<int>(image.width) - 1))) * 4];
                    for (size_t c = 0; c < 3; ++c) {
                        const float v = static_cast<float>(p[c]) / 255.0f;
                        sum[c] += (v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f)) / 9.0f;
                    }
                }
            return sum;
        }
    };
    const auto picture = [&](const std::vector<DrawItem>& items, const char* name = nullptr, RenderPath path = RenderPath::ClusteredForward) {
        scene.setRenderPath(path);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        Picture p{readback(app.device(), scene.colorImage(), W, H)};
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        scene.setRenderPath(RenderPath::ClusteredForward);
        if (name) p.image.writePpm(outPrefix + "_types_" + name + ".ppm");
        return p;
    };
    // where a point of the world is in the picture
    const auto pixel = [&](Vec3 p) {
        const Mat4 vp = view.projection * view.view;
        float s[4];
        for (int k = 0; k < 4; ++k) s[k] = vp.m[0][k] * p.x + vp.m[1][k] * p.y + vp.m[2][k] * p.z + vp.m[3][k];
        return std::array<int, 2>{static_cast<int>((s[0] / s[3] * 0.5f + 0.5f) * static_cast<float>(W)), static_cast<int>((s[1] / s[3] * 0.5f + 0.5f) * static_cast<float>(H))};
    };
    const auto at = [&](const Picture& p, Vec3 world) {
        const auto [x, y] = pixel(world);
        return p.at(x, y);
    };
    const MeshHandle sphereMesh = scene.addMesh(makeSphereMesh(0.5f, 96, 48));
    uint32_t entity = 1;
    const auto ball = [&](Vec3 position, MaterialHandle m, float size = 2.0f) {
        DrawItem item = box(position, {size, size, size}, 1, 1, 1);
        item.entity = entity++;
        item.mesh = sphereMesh;
        item.material = m;
        return item;
    };
    const auto slab = [&](Vec3 position, Vec3 scale, MaterialHandle m) {
        DrawItem item = box({position.x, position.y - scale.y * 0.5f, position.z}, scale, 1, 1, 1);  // (the box stands on its origin)
        item.entity = entity++;
        item.material = m;
        return item;
    };
    const auto green = [](const std::array<float, 3>& c) { return c[1]; };

    // ---- not more light than there is: white balls in light that is the same from everywhere (0.8 of it comes back from
    // the standard white one, so more than all of it would show)
    {
        ShadowSettings none;
        none.enabled = false;
        scene.setShadowSettings(none);
        look({0, 0, 9}, {0, 0, 0});
        surroundings(60000.0f);
        sun({0, 1, 0}, 0.0f);
        const std::array<float, 4> white{1, 1, 1, 1};
        const MaterialHandle all[] = {
            material(SurfaceType::Standard, {{"_BaseColor", white}, {"_Smoothness", number(0)}}),
            material(SurfaceType::Skin, {{"_BaseColor", white}, {"_Smoothness", number(0)}}),
            material(SurfaceType::Leaves, {{"_BaseColor", white}, {"_Smoothness", number(0)}, {"_Translucency", number(1)}}),
            material(SurfaceType::ClearCoat, {{"_BaseColor", white}, {"_Smoothness", number(0)}}),
            material(SurfaceType::Cloth, {{"_BaseColor", white}, {"_Smoothness", number(0)}, {"_SheenColor", white}, {"_SheenRoughness", number(0.3f)}}),
        };
        float standard = 0;
        for (size_t i = 0; i < std::size(all); ++i) {
            const Picture p = picture({ball({0, 0, 0}, all[i], 4.0f)}, i == 4 ? "furnace_cloth" : nullptr);
            float most = 0, least = 1e9f;
            for (float r = 0; r <= 1.9f; r += 0.1f) most = std::max(most, green(at(p, {r, 0, 0}))), least = std::min(least, green(at(p, {r, 0, 0})));
            if (i == 0) standard = most;
            std::printf("  type %d: gives back %.3f to %.3f (standard: at most %.3f)\n", static_cast<int>(i), least, most, standard);
            CHECK(most <= standard * 1.06f && least > standard * 0.6f);
        }
        scene.setShadowSettings(shadowsBefore);
    }

    // ---- a leaf between the camera and the sun: dark unless light comes through, and in its shadow when something stands
    // behind it
    {
        look({0, 0, 6}, {0, 0, 0});
        surroundings(2000.0f);
        sun({0.2f, 0.3f, -1}, 90000.0f);
        const Values leaf = {{"_BaseColor", {0.35f, 0.7f, 0.2f, 1}}, {"_Smoothness", number(0.2f)}};
        const MaterialHandle standard = material(SurfaceType::Standard, leaf);
        const MaterialHandle leaves = material(SurfaceType::Leaves, leaf, {{"_BaseMap", kLeafMap}});
        const Vec3 thin{1.6f, 1.6f, 0.01f};
        // on the right something stands between the leaf and the sun (outside of the picture's middle, only its shadow falls there)
        const DrawItem wall = slab(Vec3{1.6f, 0, 0} + view.lighting.sunDirection * 3.0f, {1.2f, 1.2f, 0.1f}, standard);
        const Picture dull = picture({slab({-1.6f, 0, 0}, thin, standard), slab({1.6f, 0, 0}, thin, standard)});
        const Picture lit = picture({slab({-1.6f, 0, 0}, thin, leaves), slab({1.6f, 0, 0}, thin, leaves), wall}, "leaves");
        const auto a = at(dull, {-1.6f, 0, 0.005f}), b = at(lit, {-1.6f, 0, 0.005f}), shaded = at(lit, {1.6f, 0, 0.005f}), corner = at(lit, {-2.3f, 0.7f, 0.005f});
        std::printf("  a leaf against the sun: %.3f %.3f %.3f, of the standard type %.3f, in a shadow %.3f, cut out %.3f\n", b[0], b[1], b[2], a[1], shaded[1], corner[1]);
        CHECK(b[1] > a[1] * 4.0f && b[1] > b[0] * 1.5f && b[1] > b[2] * 1.5f);
        CHECK(shaded[1] < b[1] * 0.4f && corner[1] < b[1] * 0.3f);
    }

    // ---- skin: past the edge of the light it is lit on, in red
    {
        look({0, 0, 6}, {0, 0, 0});
        surroundings(300.0f);
        sun({1, 0, 0}, 150000.0f);
        const Values values = {{"_BaseColor", {0.8f, 0.8f, 0.8f, 1}}, {"_Smoothness", number(0.2f)}};
        const Picture plain = picture({ball({0, 0, 0}, material(SurfaceType::Standard, values), 3.0f)}, "skin_standard");
        const Picture skin = picture({ball({0, 0, 0}, material(SurfaceType::Skin, values), 3.0f)}, "skin");
        const auto past = at(skin, {-0.15f, 0, 1.49f}), pastPlain = at(plain, {-0.15f, 0, 1.49f});  // a little in the dark
        const auto far = at(skin, {-1.2f, 0, 0.9f}), farPlain = at(plain, {-1.2f, 0, 0.9f});
        const auto day = at(skin, {1.1f, 0, 1.0f}), dayPlain = at(plain, {1.1f, 0, 1.0f});
        std::printf("  skin past the edge of the light: %.3f %.3f %.3f (standard %.3f), far from it %.3f (%.3f), in the light %.3f (%.3f)\n", past[0], past[1], past[2],
                    pastPlain[0], far[0], farPlain[0], day[1], dayPlain[1]);
        CHECK(past[0] > pastPlain[0] + 0.02f && past[0] > past[1] * 1.5f && past[1] > past[2]);
        CHECK(far[0] < farPlain[0] + 0.01f);
        CHECK(day[1] > dayPlain[1] * 0.7f && day[1] < dayPlain[1] * 1.1f);
        // brightness must not jump where the shadow of the ball itself begins
        float jump = 0;
        for (float a = -0.5f; a < 0.5f; a += 0.02f) {
            const auto p = [&](float angle) { return at(skin, Vec3{std::sin(angle), 0, std::cos(angle)} * 1.5f)[0]; };
            jump = std::max(jump, std::abs(p(a + 0.02f) - p(a)));
        }
        std::printf("  the largest step across the edge: %.4f\n", jump);
        CHECK(jump < 0.03f);
        const Picture ear = picture({slab({0, 0, 0}, {2, 2, 0.02f}, material(SurfaceType::Skin, {{"_Thickness", number(0)}}))});
        sun({0, 0.2f, -1}, 60000.0f);
        const Picture glowing = picture({slab({0, 0, 0}, {2, 2, 0.02f}, made.back())});
        const auto g = at(glowing, {0, 0, 0.01f});
        std::printf("  a thin part against the light: %.3f %.3f %.3f\n", g[0], g[1], g[2]);
        CHECK(g[0] > 0.1f && g[0] > g[1] * 1.8f && at(ear, {0, 0, 0.01f})[0] < g[0]);
    }

    // ---- clear coat: a sharp highlight on a rough surface
    {
        look({0, 0, 6}, {0, 0, 0});
        surroundings(1000.0f);
        sun({0.3f, 0.3f, 1}, 60000.0f);
        const Values paint = {{"_BaseColor", {0.5f, 0.05f, 0.05f, 1}}, {"_Smoothness", number(0.3f)}, {"_Metallic", number(0.5f)}};
        Values without = paint;
        without["_Coat"] = number(0);
        const Picture plain = picture({ball({0, 0, 0}, material(SurfaceType::Standard, paint), 3.0f)});
        const Picture coat = picture({ball({0, 0, 0}, material(SurfaceType::ClearCoat, paint), 3.0f)}, "coat");
        const Picture none = picture({ball({0, 0, 0}, material(SurfaceType::ClearCoat, without), 3.0f)});
        const Vec3 shine = normalize(view.lighting.sunDirection + Vec3{0, 0, 1}) * 1.5f;
        const auto [sx, sy] = pixel(shine);
        std::array<float, 3> a{}, b{};  // the brightest of the pixels around it
        for (int y = sy - 4; y <= sy + 4; ++y)
            for (int x = sx - 4; x <= sx + 4; ++x)
                for (size_t c = 0; c < 3; ++c) a[c] = std::max(a[c], plain.at(x, y)[c]), b[c] = std::max(b[c], coat.at(x, y)[c]);
        int most = 0;
        const uint32_t off = differingPixels(plain.image, none.image, most);
        std::printf("  the highlight: %.3f %.3f %.3f, without lacquer %.3f %.3f %.3f; coat 0: %u pixels differ from standard (max %d)\n", b[0], b[1], b[2], a[0], a[1], a[2], off,
                    most);
        CHECK(b[1] > a[1] * 4.0f && b[1] > 0.2f && most <= 2);
    }

    // ---- cloth: bright towards its edge
    {
        look({0, 0, 6}, {0, 0, 0});
        surroundings(8000.0f);
        sun({0, 0.5f, 1}, 30000.0f);
        const Values wool = {{"_BaseColor", {0.2f, 0.05f, 0.3f, 1}}, {"_Smoothness", number(0.1f)}};
        const Picture plain = picture({ball({0, 0, 0}, material(SurfaceType::Standard, wool), 3.0f)});
        const Picture cloth = picture({ball({0, 0, 0}, material(SurfaceType::Cloth, wool), 3.0f)}, "cloth");
        const Vec3 edge{1.46f, 0, 0.2f}, middle{0, 0, 1.5f};
        std::printf("  the edge: %.3f (standard %.3f), the middle: %.3f (%.3f)\n", green(at(cloth, edge)), green(at(plain, edge)), green(at(cloth, middle)), green(at(plain, middle)));
        CHECK(green(at(cloth, edge)) > green(at(plain, edge)) * 1.8f);
        CHECK(green(at(cloth, edge)) / green(at(cloth, middle)) > 1.5f * green(at(plain, edge)) / green(at(plain, middle)));
    }

    // ---- leaves in the G-buffer: lit there like in the forward pass, with the sun and a lamp behind them, with and without
    // samples, glowing ones too, next to standard surfaces
    {
        look({0, 0.4f, 7}, {0, 0.2f, 0});
        surroundings(3000.0f);
        sun({0.4f, 0.7f, -1}, 60000.0f);
        SceneLight lamp;
        lamp.id = 900;
        lamp.type = LightType::Point;
        lamp.position = {-1.2f, 0.4f, -1.0f};
        lamp.range = 6.0f;
        lamp.intensity = 40000.0f;
        lamp.color[1] = 0.7f, lamp.color[2] = 0.4f;
        view.lighting.lights = {lamp};
        const Values green{{"_BaseColor", {0.35f, 0.7f, 0.2f, 1}}, {"_Smoothness", number(0.4f)}, {"_TranslucencyColor", {0.8f, 1.0f, 0.3f, 1}}};
        Values red{{"_BaseColor", {0.8f, 0.15f, 0.1f, 1}}, {"_Smoothness", number(0.1f)}, {"_Translucency", number(0.35f)}};
        Values glowing = green;
        glowing["_EmissionColor"] = {0.05f, 0.0f, 0.4f, 1};
        const MaterialHandle leaf = material(SurfaceType::Leaves, green, {{"_BaseMap", kLeafMap}});
        const MaterialHandle curtain = material(SurfaceType::Leaves, red), glow = material(SurfaceType::Leaves, glowing, {{"_BaseMap", kLeafMap}});
        const MaterialHandle stone = material(SurfaceType::Standard, {});
        std::vector<DrawItem> items = {slab({0, -1.2f, 0}, {12, 0.2f, 12}, stone), slab({-2.2f, 0.3f, 0}, {1.5f, 1.5f, 0.01f}, leaf), slab({0, 0.3f, 0}, {1.6f, 2.4f, 0.01f}, curtain),
                                       slab({2.2f, 0.3f, 0}, {1.5f, 1.5f, 0.01f}, glow),       slab({0.9f, 0.2f, -0.8f}, {0.3f, 2.2f, 0.3f}, stone),
                                       ball({-1.0f, -0.6f, 1.2f}, stone, 0.7f)};
        for (const AntiAliasing samples : {AntiAliasing::None, AntiAliasing::MSAA4}) {
            quality.antiAliasing = samples;
            scene.setQuality(quality);
            const bool msaa = samples != AntiAliasing::None;
            const Picture forward = picture(items, msaa ? "leaves_forward_msaa" : "leaves_forward"), deferred = picture(items, msaa ? "leaves_deferred_msaa" : "leaves_deferred", RenderPath::Deferred);
            CHECK(scene.lightingPathItems() == items.size());
            // (what a glowing leaf lets through is kept in few steps: up to 4 levels)
            uint32_t off = 0;
            int most = 0;
            for (size_t i = 0; i + 3 < forward.image.rgba.size(); i += 4) {
                int difference = 0;
                for (size_t c = 0; c < 3; ++c) difference = std::max(difference, std::abs(int{forward.image.rgba[i + c]} - int{deferred.image.rgba[i + c]}));
                off += difference > 6;
                most = std::max(most, difference);
            }
            const auto f = at(forward, {-2.2f, 0.3f, 0}), d = at(deferred, {-2.2f, 0.3f, 0}), c = at(deferred, {0, 0.3f, 0}), g = at(deferred, {2.2f, 0.3f, 0});
            std::printf("  leaves in the G-buffer%s: %u pixels differ (max %d); a leaf %.3f %.3f %.3f (forward %.3f %.3f %.3f), a curtain %.3f %.3f %.3f, a glowing leaf %.3f %.3f %.3f\n",
                        msaa ? ", 4 samples" : "", off, most, d[0], d[1], d[2], f[0], f[1], f[2], c[0], c[1], c[2], g[0], g[1], g[2]);
            CHECK(off < W * H / 100);  // (the edges of shadows: the position is rebuilt from the depth)
            CHECK(d[1] > 0.05f && c[0] > c[1] * 2.0f && g[2] > d[2] + 0.02f);  // light through all of them, and the glow
        }
        quality.antiAliasing = AntiAliasing::None;
        scene.setQuality(quality);
        // without leaves in view their shader does not run
        const std::vector<DrawItem> plain = {items[0], items[4]};
        picture(plain, nullptr, RenderPath::Deferred);
        const uint32_t without = scene.stats().drawCalls;
        picture(items, nullptr, RenderPath::Deferred);
        std::printf("  draw calls: %u without leaves, %u with four more objects\n", without, scene.stats().drawCalls);
        view.lighting.lights.clear();
    }

    // ---- both render paths light them the same way (the G-buffer has no room for skin, clear coat, cloth and glass: forward on both)
    {
        look({0, 0.5f, 9}, {0, 0, 0});
        surroundings(8000.0f);
        sun({0.7f, 0.6f, 0.5f}, 40000.0f);
        std::vector<DrawItem> items;
        for (int i = 0; i < 5; ++i) items.push_back(ball({(static_cast<float>(i) - 2.0f) * 1.9f, 0, 0}, material(static_cast<SurfaceType>(i), {{"_BaseColor", {0.7f, 0.4f, 0.3f, 1}}}), 1.7f));
        items.push_back(slab({0, -1.4f, 0}, {12, 0.5f, 12}, material(SurfaceType::Standard, {})));
        items.push_back(ball({0.9f, 0.6f, 2}, material(SurfaceType::Glass, {}), 1.0f));
        const Picture forward = picture(items, "forward"), deferred = picture(items, "deferred", RenderPath::Deferred);
        int most = 0;
        const uint32_t off = differingPixels(forward.image, deferred.image, most);
        std::printf("  forward and deferred: %u pixels differ (max %d)\n", off, most);
        CHECK(off < W * H / 100);
    }

    // ---- glass: stripes behind it
    {
        look({0, 0, 6}, {0, 0, 0});
        surroundings(90000.0f);
        sun({0.3f, 1, 0.6f}, 0.0f);
        std::vector<DrawItem> stripes;
        const MaterialHandle dark = material(SurfaceType::Standard, {{"_BaseColor", {0.05f, 0.05f, 0.05f, 1}}, {"_Smoothness", number(0)}});
        const MaterialHandle bright = material(SurfaceType::Standard, {{"_BaseColor", {0.9f, 0.9f, 0.9f, 1}}, {"_Smoothness", number(0)}});
        for (int i = -8; i <= 8; ++i) stripes.push_back(slab({static_cast<float>(i) * 0.5f, 0, -2}, {0.5f, 6, 0.1f}, i & 1 ? dark : bright));
        const auto with = [&](std::vector<DrawItem> more) {
            more.insert(more.begin(), stripes.begin(), stripes.end());
            return more;
        };
        const Vec3 pane{3, 2, 0.02f};
        const auto glass = [&](Values values) { return material(SurfaceType::Glass, std::move(values)); };
        const Picture empty = picture(stripes);
        const Picture clear = picture(with({slab({0, 0, 1}, pane, glass({}))}), "glass_pane");
        const Picture thick = picture(with({slab({0, 0, 1}, pane, glass({{"_GlassThickness", number(0.3f)}}))}));
        const Picture frosted = picture(with({slab({0, 0, 1}, pane, glass({{"_Smoothness", number(0.4f)}}))}), "glass_frosted");
        const Picture lens = picture(with({ball({0, 0, 1}, glass({{"_GlassThickness", number(0.75f)}}), 2.0f)}), "glass_ball");
        const Picture red = picture(with({slab({0, 0, 1}, pane, glass({{"_GlassThickness", number(0.2f)}, {"_AbsorptionColor", {1, 0.3f, 0.3f, 1}}, {"_AbsorptionDistance", number(0.1f)}}))}));
        // the stripes' contrast along the middle of the pane, and how much of it is where it was
        const auto along = [&](const Picture& p, const Picture& q) {
            double sum = 0;
            int n = 0;
            for (int x = static_cast<int>(W) * 2 / 5; x < static_cast<int>(W) * 3 / 5; ++x, ++n) sum += std::abs(p.at(x, static_cast<int>(H) / 2)[1] - q.at(x, static_cast<int>(H) / 2)[1]);
            return sum / n;
        };
        const auto contrast = [&](const Picture& p) {
            float low = 1e9f, high = 0;
            for (int x = static_cast<int>(W) * 2 / 5; x < static_cast<int>(W) * 3 / 5; ++x) {
                const float v = p.at(x, static_cast<int>(H) / 2)[1];
                low = std::min(low, v), high = std::max(high, v);
            }
            return high - low;
        };
        std::printf("  stripes behind glass: a thin pane changes them by %.4f, a thick one seen head on by %.4f, a ball by %.4f; contrast %.3f, frosted %.3f\n", along(empty, clear),
                    along(empty, thick), along(empty, lens), contrast(clear), contrast(frosted));
        CHECK(along(empty, clear) < 0.05 && along(empty, lens) > 0.1);
        CHECK(contrast(clear) > contrast(empty) * 0.8f && contrast(frosted) < contrast(clear) * 0.5f);
        const auto r = red.at(static_cast<int>(W) / 2, static_cast<int>(H) / 2), c = clear.at(static_cast<int>(W) / 2, static_cast<int>(H) / 2);
        std::printf("  red glass lets %.3f %.3f %.3f through of %.3f\n", r[0], r[1], r[2], c[1]);
        CHECK(r[0] > c[0] * 0.75f && r[1] < c[1] * 0.3f);
        // frosted glass blurs what is far behind it more than what is near
        std::vector<DrawItem> close;
        for (const DrawItem& item : stripes) {
            close.push_back(item);
            close.back().instance.position[2] = 0.85f;
        }
        close.push_back(slab({0, 0, 1}, pane, glass({{"_Smoothness", number(0.6f)}})));
        const float near = contrast(picture(close)), farther = contrast(picture(with({slab({0, 0, 1}, pane, made.back())})));
        std::printf("  frosted, stripes close behind: contrast %.3f, far behind: %.3f\n", near, farther);
        CHECK(near > farther * 1.5f);

        // what is transparent between two panes shows through the near one when there is a copy for it
        const auto between = [&](uint32_t layers) {
            QualityLevel q = quality;
            q.refractionLayers = layers;
            scene.setQuality(q);
            return picture(with({slab({0, 0, 0}, pane, glass({})), slab({0, 0, 1}, {1.5f, 1, 0.02f}, glass({{"_BaseColor", {1, 0.1f, 0.1f, 1}}})),
                                 slab({0, 0, 2}, {1, 0.7f, 0.02f}, glass({}))}),
                           layers == 3 ? "glass_layers" : nullptr);
        };
        const Picture three = between(3), one = between(1), zero = between(0);
        const auto m3 = three.at(static_cast<int>(W) / 2, static_cast<int>(H) / 2), m1 = one.at(static_cast<int>(W) / 2, static_cast<int>(H) / 2),
                   m0 = zero.at(static_cast<int>(W) / 2, static_cast<int>(H) / 2);
        std::printf("  red glass behind glass: %.3f %.3f %.3f with three copies, %.3f %.3f %.3f with one, %.3f %.3f %.3f with none\n", m3[0], m3[1], m3[2], m1[0], m1[1], m1[2],
                    m0[0], m0[1], m0[2]);
        CHECK(m3[0] > m3[1] * 4.0f && m1[0] < m1[1] * 1.2f && m0[1] > 0.05f);
        scene.setQuality(quality);
        // an object in front of the pane does not smear into it
        std::vector<DrawItem> front = with({slab({0, 0, 1}, pane, glass({{"_GlassThickness", number(0.3f)}, {"_Smoothness", number(1)}})),
                                            slab({0, 0, 2}, {0.4f, 0.4f, 0.1f}, material(SurfaceType::Standard, {{"_EmissionColor", {0, 1, 0, 1}}, {"_Smoothness", number(0)}}))});
        const Picture f = picture(front, "glass_front");
        const auto [fx, fy] = pixel({0.2f, 0, 2.05f});
        int smeared = 0;
        for (int x = fx + 4; x < fx + 40; ++x) {
            const auto v = f.at(x, fy);
            if (v[1] > v[0] * 1.3f + 0.02f) ++smeared;
        }
        std::printf("  an object in front of the glass: smeared over %d pixels beside it\n", smeared);
        CHECK(smeared <= 1);
    }

    app.device().waitIdle();
    for (MaterialHandle m : made) scene.destroyMaterial(m);
    for (ShaderHandle s : shaders) scene.destroyShader(s);
    scene.setQuality(before);
    scene.setShadowSettings(shadowsBefore);
    scene.setAssetLoader({});
}
