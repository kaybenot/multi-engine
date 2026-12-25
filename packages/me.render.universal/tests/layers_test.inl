// Layered Lit (docs/design/layered-surfaces.md): layers blended by a mesh's weights must look like one material with the
// blended numbers, bumps must lean the way they lean on a real surface, whichever way a layer is projected, and a layer
// must stay where it is in the world. Forward and deferred. Included by RenderTests.cpp after material_maps_test.inl.

void testLayers(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("layers\n");
    constexpr uint64_t kTurnedU = 0x6c61'0001ull, kTurnedV = 0x6c61'0002ull, kHigh = 0x6c61'0003ull, kLow = 0x6c61'0004ull, kStripes = 0x6c61'0005ull, kPacked = 0x6c61'0006ull;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        out.width = out.height = 64;
        out.srgb = false;
        out.mips.assign(1, {});
        for (int i = 0; i < 64 * 64; ++i) {
            std::array<uint8_t, 4> c{};
            switch (id) {
                case kTurnedU: c = {204, 128, 230, 255}; break;  // (0.6, 0, 0.8): towards U
                case kTurnedV: c = {128, 204, 230, 255}; break;  // (0, 0.6, 0.8): towards the top of the image
                case kHigh: c = {255, 255, 255, 230}; break;
                case kLow: c = {255, 255, 255, 60}; break;
                case kPacked: c = {255, 102, 204, 255}; break;  // roughness 0.4, metallic 0.8
                case kStripes: c = (i % 64) < 32 ? std::array<uint8_t, 4>{255, 255, 255, 255} : std::array<uint8_t, 4>{20, 20, 20, 255}; break;
                default: return false;
            }
            out.mips[0].insert(out.mips[0].end(), c.begin(), c.end());
        }
        return true;
    };
    scene.setAssetLoader(loader);

    me::shadergraph::Graph plainGraph;
    std::string error;
    CHECK(me::shadergraph::fromJson(nlohmann::json::parse(me::editor::standardLitGraph()), plainGraph, &error));
    const ShaderHandle plain = scene.createShader(compileGraph(app.device().caps(), plainGraph, "layers_standard_lit"), &error);
    const ShaderHandle layered = scene.createShader(compileGraph(app.device().caps(), me::shadergraph::makeLayeredLitGraph(), "layered_lit"), &error);
    CHECK(plain != 0 && layered != 0);
    std::vector<MaterialHandle> made;
    using Values = std::map<std::string, std::array<float, 4>>;
    using Textures = std::map<std::string, AssetId>;
    const auto material = [&](ShaderHandle shader, Values values, Textures textures = {}) {
        MaterialFile file;
        file.values = std::move(values);
        file.textures = std::move(textures);
        made.push_back(scene.createMaterial(shader, file));
        CHECK(made.back() != 0);
        return made.back();
    };
    const auto number = [](float v) { return std::array<float, 4>{v, 0, 0, 0}; };
    const auto toSrgb = [](float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; };
    const auto linear = [&](float r, float g, float b) { return std::array<float, 4>{toSrgb(r), toSrgb(g), toSrgb(b), 1}; };

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.fovY = 0.9f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 1.0f, 0.6f});
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 10000.0f;
    const auto look = [&](Vec3 from, Vec3 to) {
        view.cameraPosition = from;
        view.view = lookAt(from, to, {0, 1, 0});
    };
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
    // The weights of layers 1 to 4 as MeshData.LayerColor (C#) stores them.
    const auto weights = [&](float a, float b, float c, float d) { return packColor(toSrgb(a), toSrgb(b), toSrgb(c), d); };
    // A square around the origin with the axes u and v (v: down the image), a vertex color for u = -0.5 and one for u = 0.5.
    const auto square = [&](Vec3 u, Vec3 v, Vec3 normal, uint32_t left, uint32_t right) {
        MeshData m;
        for (int i = 0; i < 4; ++i) {
            const float x = i % 2 ? 0.5f : -0.5f, y = i / 2 ? 0.5f : -0.5f;
            const Vec3 p = u * x + v * y;
            MeshVertex vertex{};
            vertex.position[0] = p.x, vertex.position[1] = p.y, vertex.position[2] = p.z;
            vertex.normal[0] = normal.x, vertex.normal[1] = normal.y, vertex.normal[2] = normal.z;
            vertex.color = i % 2 ? right : left;
            vertex.uv[0] = x + 0.5f, vertex.uv[1] = y + 0.5f;
            m.vertices.push_back(vertex);
        }
        const Vec3 face = cross(v, u);  // the side counter-clockwise triangles are seen from
        if (dot(face, normal) > 0.0f) m.indices = {0, 2, 1, 1, 2, 3};
        else m.indices = {0, 1, 2, 1, 3, 2};
        buildMeshTangents(m);
        computeBounds(m);
        return scene.addMesh(m);
    };
    const Vec3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
    const uint32_t white = 0xffffffffu;
    uint32_t entity = 0;
    const auto item = [&](MeshHandle mesh, MaterialHandle mat, Vec3 at, float size = 1.0f) {
        DrawItem d = box(at, {size, size, size}, 1, 1, 1);
        d.entity = ++entity;
        d.mesh = mesh;
        d.material = mat;
        return d;
    };
    const auto pixel = [&](const Image& image, Vec3 p) {
        const Mat4 vp = view.projection * view.view;
        float s[4];
        for (int k = 0; k < 4; ++k) s[k] = vp.m[0][k] * p.x + vp.m[1][k] * p.y + vp.m[2][k] * p.z + vp.m[3][k];
        return image.color(static_cast<int>((s[0] / s[3] * 0.5f + 0.5f) * static_cast<float>(W)), static_cast<int>((s[1] / s[3] * 0.5f + 0.5f) * static_cast<float>(H)));
    };
    const auto off = [](std::array<float, 3> a, std::array<float, 3> b) { return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}) * 255.0f; };

    // five clearly different layers
    const std::array<std::array<float, 3>, 5> colors = {{{0.05f, 0.4f, 0.05f}, {0.5f, 0.05f, 0.05f}, {0.05f, 0.05f, 0.6f}, {0.5f, 0.5f, 0.05f}, {0.6f, 0.6f, 0.6f}}};
    const auto layerValues = [&](float heightBlend) {
        Values v{{"_HeightBlend", number(heightBlend)}, {"_FarTiling", number(0)}};
        for (size_t i = 0; i < 5; ++i) v["_BaseColor" + (i ? std::to_string(i) : std::string())] = linear(colors[i][0], colors[i][1], colors[i][2]);
        return v;
    };
    for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
        const char* name = path == RenderPath::ClusteredForward ? "forward" : "deferred";
        // ---- weights: each square like one material of the blended color
        look({0, 7, 4}, {0, 0, 0});
        const std::array<std::array<float, 4>, 6> cases = {{{0, 0, 0, 0}, {1, 0, 0, 0}, {0, 0, 0, 1}, {0.5f, 0, 0, 0}, {0.2f, 0.3f, 0.1f, 0.15f}, {0, 0.7f, 0.3f, 0}}};
        std::vector<DrawItem> layers, numbers;
        const MaterialHandle blended = material(layered, layerValues(0));
        for (size_t c = 0; c < cases.size(); ++c) {
            const Vec3 at{(static_cast<float>(c) - 2.5f) * 1.2f, 0, 0};
            const auto& w = cases[c];
            const uint32_t packed = weights(w[0], w[1], w[2], w[3]);
            layers.push_back(item(square(X, Z, Y, packed, packed), blended, at));
            const float rest = 1.0f - w[0] - w[1] - w[2] - w[3];
            std::array<float, 3> mix{};
            for (size_t k = 0; k < 3; ++k) mix[k] = colors[0][k] * rest + colors[1][k] * w[0] + colors[2][k] * w[1] + colors[3][k] * w[2] + colors[4][k] * w[3];
            numbers.push_back(item(square(X, Z, Y, white, white), material(plain, {{"_BaseColor", linear(mix[0], mix[1], mix[2])}, {"_Smoothness", number(0)}}), at));
        }
        const Image a = picture(path, layers), b = picture(path, numbers);
        a.writePpm(outPrefix + "_layers_weights_" + name + ".ppm");
        float worst = 0;
        for (size_t c = 0; c < cases.size(); ++c) {
            const Vec3 at{(static_cast<float>(c) - 2.5f) * 1.2f, 0, 0};
            worst = std::max(worst, off(pixel(a, at), pixel(b, at)));
        }
        std::printf("  weights, %s: at most %.1f of 255 off one material of the blended color\n", name, worst);
        CHECK(worst < 4.0f);

        // ---- heights: the higher layer wins where both weigh the same; without height blending it does not matter
        const uint32_t half = weights(0.5f, 0, 0, 0);
        const auto two = [&](float blend, AssetId ground, AssetId layer) {
            return item(square(X, Z, Y, half, half), material(layered, layerValues(blend), {{"_OrmMap", ground}, {"_OrmMap1", layer}}), {0, 0, 0});
        };
        const auto only = [&](size_t k) { return item(square(X, Z, Y, white, white), material(plain, {{"_BaseColor", linear(colors[k][0], colors[k][1], colors[k][2])}, {"_Smoothness", number(0)}}), {0, 0, 0}); };
        const auto center = [&](const DrawItem& d) { return pixel(picture(path, {d}), {0, 0, 0}); };
        const auto ground = center(only(0)), stone = center(only(1)), even = center(two(0, kLow, kHigh));
        CHECK(off(center(two(1, kLow, kHigh)), stone) < 3.0f && off(center(two(1, kHigh, kLow)), ground) < 3.0f);
        CHECK(off(even, stone) > 15.0f && off(even, ground) > 15.0f && off(center(two(0, kHigh, kLow)), even) < 1.0f);

        // ---- maps of a layer against numbers
        {
            Values v = layerValues(0);
            v["_Smoothness2"] = number(0.5f);
            const uint32_t full = weights(0, 1, 0, 0);
            const auto mapped = center(item(square(X, Z, Y, full, full), material(layered, v, {{"_OrmMap2", kPacked}}), {0, 0, 0}));
            const auto expected = center(item(square(X, Z, Y, white, white), material(plain, {{"_BaseColor", linear(colors[2][0], colors[2][1], colors[2][2])}, {"_Smoothness", number(0.8f)}}), {0, 0, 0}));
            CHECK(off(mapped, expected) < 3.0f);
        }

        // ---- bumps: on the ground, on two walls and with the mesh's coordinates turned
        struct Case {
            const char* name;
            Vec3 u, v, normal, right, up;  // the square, and where the texture's right and top point on it
            bool meshUv;
        };
        const Vec3 minusX = X * -1.0f, minusY = Y * -1.0f, minusZ = Z * -1.0f;
        const Case surfaces[] = {{"ground", X, Z, Y, X, minusZ, false},
                                 {"wall along x", X, minusY, Z, X, Y, false},
                                 {"wall along z", minusZ, minusY, X, Z, Y, false},
                                 {"mesh coordinates", Z, minusX, Y, Z, X, true}};
        for (const Case& c : surfaces) {
            look((c.normal * 2.0f) + Vec3{0.4f, 0.5f, 0.3f}, {0, 0, 0});
            for (int row = 0; row < 2; ++row) {
                Values v = layerValues(0.35f);
                v["_ThreeSides3"] = number(1);
                v["_MeshUv3"] = number(c.meshUv ? 1.0f : 0.0f);
                const uint32_t full = weights(0, 0, 1, 0);
                const auto got = center(item(square(c.u, c.v, c.normal, full, full), material(layered, v, {{"_NormalMap3", row ? kTurnedV : kTurnedU}}), {0, 0, 0}));
                const Values surface{{"_BaseColor", linear(colors[3][0], colors[3][1], colors[3][2])}, {"_Smoothness", number(0)}};
                const Vec3 lean = (row ? c.up : c.right) * 0.6f;
                const auto real = center(item(square(c.u, c.v, c.normal * 0.8f + lean, white, white), material(plain, surface), {0, 0, 0}));
                const auto wrong = center(item(square(c.u, c.v, c.normal * 0.8f - lean, white, white), material(plain, surface), {0, 0, 0}));
                // (a bump leans the surface's normal, so its length differs a little from the map's)
                const float right = off(got, real), other = off(got, wrong);
                if (right > 10.0f || other < right * 2.0f + 5.0f) std::printf("    %s, %s, towards %s: %.1f off, the other way %.1f\n", name, c.name, row ? "the top" : "the right", right, other);
                CHECK(right <= 10.0f && other >= right * 2.0f + 5.0f);
            }
        }

        // ---- the place in the world: far from the origin the same picture, wherever the render origin is
        {
            const uint32_t none = weights(0, 0, 0, 0);
            const MaterialHandle striped = material(layered, {{"_FarTiling", number(0)}}, {{"_BaseMap", kStripes}});
            const MeshHandle ground4 = square(X, Z, Y, none, none);
            look({0.3f, 5, 3}, {0, 0, 0});
            const Image near = picture(path, {item(ground4, striped, {0, 0, 0}, 4)});
            const Vec3 away{16384, 0, -8192};  // (a multiple of the texture's 2 m)
            look(Vec3{0.3f, 5, 3} + away, away);
            const Image far = picture(path, {item(ground4, striped, away, 4)});
            near.writePpm(outPrefix + "_layers_stripes_" + name + ".ppm");
            int maxDiff = 0;
            const uint32_t moved = differingPixels(near, far, maxDiff);
            std::printf("  16 km away, %s: %u pixels differ\n", name, moved);
            CHECK(moved < W * H / 200);
        }
    }

    scene.setRenderPath(RenderPath::ClusteredForward);
    app.device().waitIdle();
    for (MaterialHandle m : made) scene.destroyMaterial(m);
    scene.destroyShader(plain);
    scene.destroyShader(layered);
    scene.setQuality(before);
    scene.setShadowSettings(shadowsBefore);
    scene.setAssetLoader({});
}
