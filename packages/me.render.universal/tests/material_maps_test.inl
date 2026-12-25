// The maps of Standard Lit (docs/design/material-maps.md), through the graph projects get. A normal map must light a
// surface like a surface that really is turned that way: whichever way the texture lies on it, with the mesh's tangents
// and without, mirrored and skinned. An ORM map and an emission map must light like the same values as numbers. Forward
// and deferred. Included by RenderTests.cpp, inside its anonymous namespace, after compile_graph.inl.

void testMaterialMaps(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("material maps\n");
    constexpr uint64_t kTurnedU = 0x6d61'0001ull, kTurnedV = 0x6d61'0002ull, kOrm = 0x6d61'0003ull, kEmission = 0x6d61'0004ull, kDark = 0x6d61'0005ull;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        std::array<uint8_t, 4> c{};
        switch (id) {
            case kTurnedU: c = {204, 128, 230, 255}; break;  // (0.6, 0, 0.8): towards U
            case kTurnedV: c = {128, 204, 230, 255}; break;  // (0, 0.6, 0.8): towards the top of the image
            case kOrm: c = {255, 102, 204, 255}; break;      // roughness 0.4, metallic 0.8
            case kEmission: c = {255, 0, 255, 255}; break;
            case kDark: c = {0, 102, 204, 255}; break;  // the same, fully occluded
            default: return false;
        }
        out.width = out.height = 4;
        out.srgb = id == kEmission;
        out.mips.assign(1, {});
        for (int i = 0; i < 16; ++i) out.mips[0].insert(out.mips[0].end(), c.begin(), c.end());
        return true;
    };
    scene.setAssetLoader(loader);

    me::shadergraph::Graph graph;
    std::string error;
    CHECK(me::shadergraph::fromJson(nlohmann::json::parse(me::editor::standardLitGraph()), graph, &error));
    const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, "standard_lit"), &error);
    CHECK(shader != 0);
    std::vector<MaterialHandle> made;
    const auto material = [&](std::map<std::string, std::array<float, 4>> values, std::map<std::string, AssetId> textures) {
        MaterialFile file;
        file.values = std::move(values);
        file.textures = std::move(textures);
        made.push_back(scene.createMaterial(shader, file));
        CHECK(made.back() != 0);
        return made.back();
    };

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.cameraPosition = {0, 9, 6};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 0.9f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 1.0f, -0.35f});
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 10000.0f;
    const QualityLevel before = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;  // (no history, no jitter)
    scene.setQuality(quality);
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings noShadows;
    noShadows.enabled = false;
    scene.setShadowSettings(noShadows);
    const auto picture = [&](RenderPath path, const std::vector<DrawItem>& items) {
        scene.setRenderPath(path);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return image;
    };

    // ---- normal maps: squares lying on the ground, the texture turned on each of them
    struct Case {
        const char* name;
        Vec3 u, v;             // where the texture's U and V grow (V: down the image)
        bool tangents = true;  // the mesh's; without them the shader works them out per pixel
        bool skinned = false;  // turned by a bone instead
        float flip = 1.0f;     // the entity's scale along X
    };
    const Vec3 X{1, 0, 0}, Z{0, 0, 1};
    const Case cases[] = {
        {"as it is", X, Z},        {"turned", Z, X * -1.0f},        {"mirrored", X * -1.0f, Z},        {"mirrored and turned", Z, X},
        {"skinned", X, Z, true, true}, {"skinned, mirrored", X * -1.0f, Z, true, true}, {"mirrored entity", X, Z, true, false, -1.0f},
        {"no tangents", X, Z, false}, {"no tangents, turned", Z, X * -1.0f, false}, {"no tangents, mirrored", X * -1.0f, Z, false},
        {"no tangents, mirrored entity", X, Z, false, false, -1.0f},
    };
    constexpr int kCases = static_cast<int>(std::size(cases));
    // a bone that turns by 90 degrees around Y: X becomes -Z, Z becomes X
    const float palette[12] = {0, 0, 1, 0, 0, 1, 0, 0, -1, 0, 0, 0};
    const auto turned = [](Vec3 d) { return Vec3{d.z, d.y, -d.x}; };
    const auto square = [&](Vec3 u, Vec3 v, Vec3 normal, bool tangents, bool skinned, bool reversed) {
        MeshData m;
        for (int i = 0; i < 4; ++i) {
            const float x = i % 2 ? 0.5f : -0.5f, z = i / 2 ? 0.5f : -0.5f;
            MeshVertex vertex{};
            vertex.position[0] = x;
            vertex.position[2] = z;
            vertex.normal[0] = normal.x, vertex.normal[1] = normal.y, vertex.normal[2] = normal.z;
            vertex.color = 0xffffffffu;
            vertex.uv[0] = x * u.x + z * u.z + 0.5f;
            vertex.uv[1] = x * v.x + z * v.z + 0.5f;
            m.vertices.push_back(vertex);
        }
        if (reversed) m.indices = {0, 1, 2, 1, 3, 2};  // (a mirrored entity shows the triangles' other side)
        else m.indices = {0, 2, 1, 1, 2, 3};
        if (skinned) {
            m.boneCount = 1;
            m.skin.assign(4, SkinVertex{{0, 0, 0, 0}, {65535, 0, 0, 0}});
        }
        if (tangents) buildMeshTangents(m);
        computeBounds(m);
        return scene.addMesh(m);
    };
    const auto place = [&](int c, int row) { return Vec3{(static_cast<float>(c) - 5.0f) * 1.1f, 0, (static_cast<float>(row) - 0.5f) * 2.0f}; };
    const MaterialHandle flat = material({}, {});
    const MaterialHandle maps[2] = {material({}, {{"_NormalMap", kTurnedU}}), material({}, {{"_NormalMap", kTurnedV}})};
    std::vector<DrawItem> mapped, real, opposite;
    for (int c = 0; c < kCases; ++c)
        for (int row = 0; row < 2; ++row) {
            const Case& k = cases[c];
            DrawItem item = box(place(c, row), {k.flip, 1, 1}, 0.8f, 0.8f, 0.8f);
            item.entity = static_cast<uint32_t>(c * 2 + row + 1);
            item.mesh = square(k.u, k.v, {0, 1, 0}, k.tangents, k.skinned, k.flip < 0.0f);
            item.material = maps[row];
            if (k.skinned) {
                item.bones = palette;
                item.boneCount = 1;
                item.boundsMin = {-1, -1, -1};
                item.boundsMax = {1, 1, 1};
            }
            mapped.push_back(item);
            Vec3 towards = row == 0 ? k.u : k.v * -1.0f;
            towards.x *= k.flip;
            if (k.skinned) towards = turned(towards);
            for (float sign : {1.0f, -1.0f}) {
                DrawItem other = box(place(c, row), {1, 1, 1}, 0.8f, 0.8f, 0.8f);
                other.entity = item.entity;
                other.mesh = square(X, Z, Vec3{0, 0.8f, 0} + towards * (0.6f * sign), true, false, false);
                other.material = flat;
                (sign > 0 ? real : opposite).push_back(other);
            }
        }
    const Mat4 vp = view.projection * view.view;
    const auto at = [&](const Image& image, int c, int row) {
        const Vec3 p = place(c, row);
        float s[4];
        for (int k = 0; k < 4; ++k) s[k] = vp.m[0][k] * p.x + vp.m[1][k] * p.y + vp.m[2][k] * p.z + vp.m[3][k];
        const auto px = static_cast<size_t>((s[0] / s[3] * 0.5f + 0.5f) * static_cast<float>(W)), py = static_cast<size_t>((s[1] / s[3] * 0.5f + 0.5f) * static_cast<float>(H));
        return static_cast<int>(image.rgba[(py * W + px) * 4 + 1]);
    };
    for (RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const char* name = path == RenderPath::ClusteredForward ? "forward" : "deferred";
        const Image a = picture(path, mapped), b = picture(path, real), wrong = picture(path, opposite);
        a.writePpm(outPrefix + "_maps_normal_" + name + ".ppm");
        b.writePpm(outPrefix + "_maps_normal_" + name + "_real.ppm");
        int off = 0;
        for (int c = 0; c < kCases; ++c)
            for (int row = 0; row < 2; ++row) {
                const int got = at(a, c, row), expected = at(b, c, row), other = at(wrong, c, row);
                CHECK(std::abs(expected - other) > 12);  // the wrong way round would show
                if (std::abs(got - expected) <= 3) continue;
                ++off;
                std::printf("    %s, %s, towards %s: %d instead of %d (the other way: %d)\n", name, cases[c].name, row ? "the top" : "U", got, expected, other);
            }
        std::printf("  normal maps, %s: %d of %d surfaces lit like real ones\n", name, 2 * kCases - off, 2 * kCases);
        CHECK(off == 0);
    }

    // ---- ORM and emission maps against numbers
    const MeshHandle sphere = scene.addMesh(makeSphereMesh(0.5f, 48, 24));
    const auto spheres = [&](std::array<MaterialHandle, 4> materials) {
        std::vector<DrawItem> items;
        for (int i = 0; i < 4; ++i) {
            DrawItem item = box({(static_cast<float>(i) - 1.5f) * 2.8f, 0, 0}, {2.4f, 2.4f, 2.4f}, 0.9f, 0.6f, 0.3f);
            item.entity = static_cast<uint32_t>(i + 1);
            item.mesh = sphere;
            item.material = materials[static_cast<size_t>(i)];
            items.push_back(item);
        }
        return items;
    };
    const auto number = [](float v) { return std::array<float, 4>{v, 0, 0, 0}; };
    const std::array<MaterialHandle, 4> withMaps = {
        material({{"_Metallic", number(1)}, {"_Smoothness", number(0)}}, {{"_OrmMap", kOrm}}),
        material({{"_Metallic", number(0.5f)}, {"_Smoothness", number(0.5f)}}, {{"_OrmMap", kOrm}}),
        material({{"_EmissionColor", {4000, 4000, 2000, 1}}}, {{"_EmissionMap", kEmission}}),
        material({{"_Metallic", number(1)}, {"_Smoothness", number(0)}, {"_OcclusionStrength", number(0)}}, {{"_OrmMap", kDark}}),
    };
    const std::array<MaterialHandle, 4> withNumbers = {
        material({{"_Metallic", number(0.8f)}, {"_Smoothness", number(0.6f)}}, {}),
        material({{"_Metallic", number(0.4f)}, {"_Smoothness", number(0.8f)}}, {}),
        material({{"_EmissionColor", {4000, 0, 2000, 1}}}, {}),
        material({{"_Metallic", number(0.8f)}, {"_Smoothness", number(0.6f)}}, {}),
    };
    const MaterialHandle occluded = material({{"_Metallic", number(1)}, {"_Smoothness", number(0)}}, {{"_OrmMap", kDark}});
    for (RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const char* name = path == RenderPath::ClusteredForward ? "forward" : "deferred";
        const Image a = picture(path, spheres(withMaps)), b = picture(path, spheres(withNumbers)), none = picture(path, spheres({flat, flat, flat, flat}));
        a.writePpm(outPrefix + "_maps_surface_" + name + ".ppm");
        int maxDiff = 0, maxNone = 0;
        const uint32_t off = differingPixels(a, b, maxDiff), seen = differingPixels(a, none, maxNone);
        std::printf("  ORM and emission maps, %s: %u pixels differ from the same numbers (max %d), %u from no maps\n", name, off, maxDiff, seen);
        CHECK(off < W * H / 500 && seen > W * H / 12);
        // occlusion takes the surrounding light only
        const Image dark = picture(path, spheres({occluded, withNumbers[1], withNumbers[2], withNumbers[3]}));
        double left[2] = {}, right[2] = {};
        for (uint32_t y = 0; y < H; ++y)
            for (uint32_t x = 0; x < W; ++x) {
                double* sum = x < W * 3 / 8 ? left : right;
                sum[0] += dark.rgba[(static_cast<size_t>(y) * W + x) * 4];
                sum[1] += b.rgba[(static_cast<size_t>(y) * W + x) * 4];
            }
        std::printf("  occlusion, %s: %.3f of the light there, %.3f elsewhere\n", name, left[0] / left[1], right[0] / right[1]);
        CHECK(left[0] < left[1] * 0.99 && std::abs(right[0] / right[1] - 1.0) < 0.005);
    }

    scene.setRenderPath(RenderPath::ClusteredForward);
    app.device().waitIdle();
    for (MaterialHandle m : made) scene.destroyMaterial(m);
    scene.destroyShader(shader);
    scene.setQuality(before);
    scene.setShadowSettings(shadowsBefore);
    scene.setAssetLoader({});
}
