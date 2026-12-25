// Normal maps placed in the world without texture coordinates: the terrain's layers and the Triplanar node of the shader
// graph. A bump must lean the way it leans on a real surface: red towards the right of the image, green towards its top
// (V grows down the image). Included by RenderTests.cpp after layers_test.inl.

namespace world_normals {
constexpr uint64_t kGrey = 0x776e'0001ull, kFlat = 0x776e'0002ull, kRight = 0x776e'0003ull, kLeft = 0x776e'0004ull, kTop = 0x776e'0005ull, kBottom = 0x776e'0006ull;

// One color everywhere: grey, and normal maps leaning by 0.6 (0.8 up).
bool texture(uint64_t id, TextureData& out) {
    std::array<uint8_t, 4> c{};
    switch (id) {
        case kGrey: c = {188, 188, 188, 255}; break;
        case kFlat: c = {128, 128, 255, 255}; break;
        case kRight: c = {204, 128, 230, 255}; break;
        case kLeft: c = {51, 128, 230, 255}; break;
        case kTop: c = {128, 204, 230, 255}; break;
        case kBottom: c = {128, 51, 230, 255}; break;
        default: return false;
    }
    out.width = out.height = 4;
    out.srgb = id == kGrey;
    out.mips.assign(1, {});
    for (int i = 0; i < 16; ++i) out.mips[0].insert(out.mips[0].end(), c.begin(), c.end());
    return true;
}
}  // namespace world_normals

// The node in a material, on the ground and on two walls, against squares that really are turned.
void testTriplanarNormals(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("triplanar normal maps\n");
    using namespace me::shadergraph;
    AssetLoader loader;
    loader.texture = world_normals::texture;
    scene.setAssetLoader(loader);
    Graph bumpy = makeDefaultGraph(MaterialModel::Lit);
    bumpy.settings.normalSpace = NormalSpace::World;
    {
        Property p;
        p.id = "77e10001";
        p.name = "Normal Map";
        p.reference = "_NormalMap";
        p.type = ShaderPropertyType::Texture2D;
        p.textureDefault = TextureDefault::Normal;
        bumpy.properties.push_back(p);
        const NodeId map = bumpy.add("property", 0, 0), node = bumpy.add("texture.triplanar", 0, 0);
        bumpy.find(map)->texts["Property"] = p.id;
        bumpy.find(node)->choices["Type"] = 1;
        CHECK(bumpy.connect(map, 0, node, 0));
        CHECK(bumpy.connect(node, 0, bumpy.master(false), 1));
    }
    std::string error;
    const ShaderHandle bumps = scene.createShader(compileGraph(app.device().caps(), bumpy, "triplanar_normals"), &error);
    const ShaderHandle plain = scene.createShader(compileGraph(app.device().caps(), makeDefaultGraph(MaterialModel::Lit), "triplanar_plain"), &error);
    CHECK(bumps != 0 && plain != 0);
    const auto material = [&](ShaderHandle shader, uint64_t map) {
        MaterialFile file;
        if (map) file.textures["_NormalMap"] = map;
        const MaterialHandle m = scene.createMaterial(shader, file);
        CHECK(m != 0);
        return m;
    };
    const MaterialHandle right = material(bumps, world_normals::kRight), top = material(bumps, world_normals::kTop), smooth = material(plain, 0);

    const uint32_t W = 160, H = 90;
    SceneView view;
    view.fovY = 0.5f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.5f, 1.0f, 0.6f});
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 10000.0f;
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings noShadows;
    noShadows.enabled = false;
    scene.setShadowSettings(noShadows);
    const auto square = [&](Vec3 u, Vec3 v, Vec3 normal) {
        MeshData m;
        for (int i = 0; i < 4; ++i) {
            const Vec3 p = u * (i % 2 ? 1.0f : -1.0f) + v * (i / 2 ? 1.0f : -1.0f);
            MeshVertex vertex{};
            vertex.position[0] = p.x, vertex.position[1] = p.y, vertex.position[2] = p.z;
            vertex.normal[0] = normal.x, vertex.normal[1] = normal.y, vertex.normal[2] = normal.z;
            vertex.color = 0xffffffffu;
            m.vertices.push_back(vertex);
        }
        if (dot(cross(v, u), normal) > 0.0f) m.indices = {0, 2, 1, 1, 2, 3};
        else m.indices = {0, 1, 2, 1, 3, 2};
        computeBounds(m);
        return scene.addMesh(m);
    };
    const auto brightness = [&](MeshHandle mesh, MaterialHandle mat) {
        DrawItem d = box({0, 0, 0}, {1, 1, 1}, 0.8f, 0.8f, 0.8f);
        d.entity = 1;
        d.mesh = mesh;
        d.material = mat;
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, {&d, 1}); });
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        return static_cast<int>(image.rgba[(size_t{H / 2} * W + W / 2) * 4 + 1]);
    };
    // The node reads the texture at (x, z) from above, (x, y) and (z, y) from the sides: where V grows is the image's bottom.
    struct Case {
        const char* name;
        Vec3 u, v, normal;
    };
    const Vec3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
    const Case cases[] = {{"ground", X, Z, Y}, {"wall along x", X, Y, Z}, {"wall along z", Z, Y, X}};
    for (const Case& c : cases) {
        view.cameraPosition = c.normal * 3.0f + Vec3{0.2f, 0.3f, 0.2f};
        view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
        for (int row = 0; row < 2; ++row) {
            const Vec3 lean = (row ? c.v * -1.0f : c.u) * 0.6f;
            const int got = brightness(square(c.u, c.v, c.normal), row ? top : right);
            const int real = brightness(square(c.u, c.v, c.normal * 0.8f + lean), smooth), wrong = brightness(square(c.u, c.v, c.normal * 0.8f - lean), smooth);
            std::printf("  %s, towards %s: %d, a real surface %d, turned the other way %d\n", c.name, row ? "the top" : "the right", got, real, wrong);
            CHECK(std::abs(real - wrong) > 12 && std::abs(got - real) <= 4);
        }
    }
    (void)outPrefix;
    app.device().waitIdle();
    for (MaterialHandle m : {right, top, smooth}) scene.destroyMaterial(m);
    scene.destroyShader(bumps);
    scene.destroyShader(plain);
    scene.setQuality(qualityBefore);
    scene.setShadowSettings(shadowsBefore);
    scene.setAssetLoader({});
}

// The terrain's layers: flat ground with a normal map against ground that really slopes, and cliffs, where the map comes
// from the side.
void testTerrainNormals(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("terrain normal maps\n");
    namespace fs = std::filesystem;
    using namespace world_normals;
    constexpr uint32_t kSamples = 129;  // (the fewest a terrain has)
    constexpr float kSize = 128.0f;
    const fs::path root = fs::temp_directory_path() / ("me_terrain_normals_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    AssetDatabase* before = activeAssets();
    setActiveAssets(&assets);
    TerrainStore& store = TerrainStore::instance();
    AssetLoader loader;
    loader.texture = world_normals::texture;
    scene.setAssetLoader(loader);
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerTerrainComponents(reg);
    reg.finalize();

    const uint32_t W = 160, H = 90;
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    int count = 0;
    // The middle of a terrain that rises by `rise` (x, z) per meter, seen from above, with one normal map everywhere.
    const auto brightness = [&](float riseX, float riseZ, uint64_t map) {
        const std::string name = std::to_string(count++);
        TerrainMaterial material;
        material.layers.resize(1);
        material.layers[0].albedo = kGrey;
        material.layers[0].normal = map;
        material.layers[0].smoothness = 0.0f;
        material.layers[0].triplanar = true;
        material.distanceTiling = 0.0f;
        material.macroVariation = 0.0f;
        CHECK(material.save(root / "Assets" / (name + ".terrainmat"), &error));
        TerrainData data;
        data.create(kSamples, kSize, 0.0f);
        for (uint32_t z = 0; z < kSamples; ++z)
            for (uint32_t x = 0; x < kSamples; ++x)
                data.baseHeights()[z * kSamples + x] = (static_cast<float>(x) - 64.0f) * riseX + (static_cast<float>(z) - 64.0f) * riseZ;
        data.copyBaseToFinal({0, 0, static_cast<int>(kSamples), static_cast<int>(kSamples)});
        data.finalChangedAll();
        const fs::path file = root / "Assets" / (name + ".terrain");
        CHECK(data.save(file, &error));
        World world(reg);
        const EntityId e = world.create();
        world.add<Transform>(e)->position = {-kSize * 0.5f, 0, -kSize * 0.5f};
        Terrain* t = world.add<Terrain>(e);
        *t = Terrain{};
        t->data = assets.ensure(file);
        t->material = assets.ensure(root / "Assets" / (name + ".terrainmat"));
        t->castShadows = 0;
        const EntityId sun = world.create();
        world.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.6f, -0.9f, 0.0f);  // from +x, +z and above
        world.add<DirectionalLight>(sun)->castShadows = 0;
        const EntityId eye = world.create();
        Transform* camera = world.add<Transform>(eye);
        camera->position = {0, 400, 0};
        camera->rotation = quatFromYawPitchRoll(0.0f, -1.5707f, 0.0f);
        world.add<Camera>(eye)->fieldOfView = 2.0f;
        RenderStats stats;
        for (int f = 0; f < 200 && (f < 5 || stats.terrainsLoading > 0); ++f) {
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
            stats = scene.stats();
        }
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        image.writePpm(outPrefix + "_terrain_normals_" + name + ".ppm");
        return static_cast<int>(image.rgba[(size_t{H / 2} * W + W / 2) * 4 + 1]);
    };

    // ---- flat ground, the texture from above: its right is +x, its top -z. A slope that falls towards somewhere leans there
    struct Lean {
        const char* name;
        uint64_t map;
        float riseX, riseZ;  // of real ground that leans like the map
    };
    for (const Lean& l : {Lean{"right", kRight, -0.75f, 0}, Lean{"left", kLeft, 0.75f, 0}, Lean{"top", kTop, 0, 0.75f}, Lean{"bottom", kBottom, 0, -0.75f}}) {
        const int got = brightness(0, 0, l.map), real = brightness(l.riseX, l.riseZ, kFlat), wrong = brightness(-l.riseX, -l.riseZ, kFlat);
        std::printf("  flat ground, towards the %s: %d, real ground %d, turned the other way %d\n", l.name, got, real, wrong);
        CHECK(std::abs(real - wrong) > 12 && std::abs(got - real) <= 6);
    }
    // ---- cliffs (70 degrees) that face +x and +z: the texture is read at the height, so its top points down, away from the sun
    for (int axis = 0; axis < 2; ++axis) {
        const float x = axis == 0 ? -2.75f : 0.0f, z = axis == 0 ? 0.0f : -2.75f;
        const int top = brightness(x, z, kTop), flat = brightness(x, z, kFlat), bottom = brightness(x, z, kBottom);
        std::printf("  cliff towards %s: the image's top %d, flat %d, bottom %d\n", axis == 0 ? "+x" : "+z", top, flat, bottom);
        CHECK(top + 12 < flat && flat + 6 < bottom);
    }

    app.device().waitIdle();
    scene.setQuality(qualityBefore);
    scene.setTarget(0);
    scene.destroyTarget(output);
    scene.setAssetLoader({});
    store.clear();
    AssetManager::instance().waitIdle();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    setActiveAssets(before);
    std::error_code ec;
    fs::remove_all(root, ec);
}
