// A world of many terrains (docs/design/terrain-streaming.md): the ones far away are drawn from coarser copies of their
// data, loaded and uploaded while the camera moves. There must be no holes, whatever is there already, and the picture
// must be that of drawing everything in full. Included by RenderTests.cpp, inside its anonymous namespace.

void testTerrainStreaming(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("terrain streaming\n");
    namespace fs = std::filesystem;
    constexpr int kSide = 12;  // 144 terrains, 12 x 12 km
    constexpr uint32_t kSamples = 513;
    constexpr float kSize = 1024.0f;
    const float half = kSide * kSize * 0.5f;
    auto ground = [](float x, float z) {
        return 90.0f * std::sin(x * 0.0021f) * std::cos(z * 0.0017f) + 25.0f * std::sin(x * 0.011f + z * 0.007f) + 3.0f * std::sin(x * 0.06f) * std::sin(z * 0.05f);
    };
    const fs::path root = fs::temp_directory_path() / ("me_terrain_streaming_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    AssetDatabase* before = activeAssets();
    setActiveAssets(&assets);
    TerrainStore& store = TerrainStore::instance();
    const TerrainSettings settingsBefore = store.settings();

    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerTerrainComponents(reg);
    reg.finalize();
    World world(reg);
    TerrainMaterial material = TerrainMaterial::defaultMaterial();
    CHECK(material.save(root / "Assets" / "ground.terrainmat", &error));
    const uint64_t materialId = assets.ensure(root / "Assets" / "ground.terrainmat");
    for (int tz = 0; tz < kSide; ++tz)
        for (int tx = 0; tx < kSide; ++tx) {
            const float ox = static_cast<float>(tx) * kSize - half, oz = static_cast<float>(tz) * kSize - half;
            TerrainData data;
            data.create(kSamples, kSize, 0.0f);
            for (uint32_t z = 0; z < kSamples; ++z)
                for (uint32_t x = 0; x < kSamples; ++x)
                    data.baseHeights()[z * kSamples + x] = ground(ox + static_cast<float>(x) * data.cellSize(), oz + static_cast<float>(z) * data.cellSize());
            data.copyBaseToFinal({0, 0, static_cast<int>(kSamples), static_cast<int>(kSamples)});
            data.finalChangedAll();
            const fs::path file = root / "Assets" / ("t" + std::to_string(tz) + "_" + std::to_string(tx) + ".terrain");
            CHECK(data.save(file, &error));
            const uint64_t id = assets.ensure(file);
            CHECK(TerrainStore::writeLods(assets, id, data, &error));
            const EntityId e = world.create();
            world.add<Transform>(e)->position = {ox, 0, oz};
            Terrain* t = world.add<Terrain>(e);
            *t = Terrain{};
            t->data = id;
            t->material = materialId;
            t->castShadows = 0;
        }
    const EntityId sun = world.create();
    world.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.6f, -0.5f, 0.0f);
    world.add<DirectionalLight>(sun)->castShadows = 0;
    const EntityId eye = world.create();
    world.add<Transform>(eye);
    Camera* camera = world.add<Camera>(eye);
    camera->farClip = 20000.0f;
    camera->nearClip = 0.5f;
    camera->clearColor = 0xFFFF00FFu;  // magenta: a hole
    const uint32_t W = 480, H = 270;
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);

    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    int frames = 0;
    auto draw = [&](Vec3 position, float yaw, float pitch, RenderStats* stats = nullptr) {
        Transform* t = world.get<Transform>(eye);
        *t = Transform{};
        t->position = position;
        t->rotation = quatFromYawPitchRoll(yaw, pitch, 0.0f);
        app.pollEvents({});
        app.beginUi();
        frame.begin();
        ClientFrame::GameViewInput in;
        in.world = &world;
        in.aspect = static_cast<float>(W) / static_cast<float>(H);
        in.time = frames++ / 60.0;
        in.deltaTime = 1.0f / 60.0f;
        CHECK(frame.prepareGameView(in));
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { frame.renderGameView(cmd, index); });
        if (stats) *stats = scene.stats();
        return readback(app.device(), scene.colorImage(), W, H);
    };
    auto holes = [&](const Image& image) {  // magenta below the horizon: under a pixel of ground
        int n = 0;
        for (uint32_t x = 0; x < W; ++x) {
            bool ground = false;
            for (uint32_t y = 0; y < H; ++y) {
                const uint8_t* p = &image.rgba[(size_t{y} * W + x) * 4];
                const bool sky = p[0] > 150 && p[1] < 90 && p[2] > 150;
                n += sky && ground;
                ground |= !sky;
            }
        }
        return n;
    };
    auto different = [](const Image& a, const Image& b) {  // share of the pixels that differ visibly
        size_t n = 0;
        for (size_t i = 0; i < a.rgba.size(); i += 4) {
            int d = 0;
            for (size_t c = 0; c < 3; ++c) d = std::max(d, std::abs(int{a.rgba[i + c]} - int{b.rgba[i + c]}));
            n += d > 24;
        }
        return static_cast<double>(n) / static_cast<double>(a.rgba.size() / 4);
    };
    const Vec3 above{-half + 2500.0f, 420.0f, -half + 2500.0f};
    const float yaw = 3.9270f, pitch = -0.42f;  // towards +x +z, down

    // ---- streamed, from nothing: no holes from the first frame with the nearest terrains on
    TerrainSettings settings;
    settings.fullDetailDistance = 700.0f;
    settings.uploadMegabytes = 1;
    store.configure(settings);
    RenderStats stats;
    int settled = -1, holed = 0;
    Image image;
    for (int f = 0; f < 400 && settled < 0; ++f) {
        image = draw(above, yaw, pitch, &stats);
        if (f == 0) image.writePpm(outPrefix + "_terrain_first.ppm");
        if (f >= 30 && holes(image)) ++holed;
        if (stats.terrainsLoading == 0 && f > 2) settled = f;
    }
    image.writePpm(outPrefix + "_terrain_streamed.ppm");
    const RenderStats streamed = stats;
    std::printf("  streamed: settled after %d frames, %u terrains, %llu MB of maps, %d frames with holes\n", settled, stats.terrains,
                static_cast<unsigned long long>(stats.terrainBytes >> 20), holed);
    CHECK(settled > 5 && holed == 0 && holes(image) == 0);
    CHECK(streamed.terrains > 60);

    // ---- a flight across it: no holes, also where a terrain is still drawn from another copy than its neighbor
    int flightHoles = 0, waited = 0;
    for (int f = 0; f < 60; ++f) {
        const float way = static_cast<float>(f) * 90.0f;  // 90 m a frame
        const Vec3 at{above.x + way * 0.7f, 420.0f, above.z + way * 0.7f};
        const Image seen = draw(at, yaw, pitch - 0.1f, &stats);
        const int n = holes(seen);
        if (n && !flightHoles) seen.writePpm(outPrefix + "_terrain_hole.ppm");
        flightHoles += n;
        waited += stats.terrainsLoading > 0;
    }
    std::printf("  flight: %d pixels of holes, loading in %d of 60 frames\n", flightHoles, waited);
    CHECK(flightHoles == 0);

    // ---- memory: the renderer holds the data of what it draws, not of what it has drawn; the maps are still right
    // when the camera comes back
    settings.memoryMegabytes = 8;
    store.configure(settings);
    for (int f = 0; f < 200 && (f < 3 || stats.terrainsLoading > 0); ++f) image = draw(above, yaw, pitch, &stats);
    CHECK(stats.terrainsLoading == 0);
    uint64_t under = 0;
    if (TerrainTile tile; terrainTileAt(world, above.x, above.z, tile)) under = tile.terrain.data;
    std::weak_ptr<const TerrainData> data = store.loaded(under);
    CHECK(!data.expired());
    for (int f = 0; f < 30; ++f) draw({-above.x, 420.0f, -above.z}, yaw + 3.1416f, pitch);
    CHECK(data.expired());
    Image back;
    int waitedBack = 0, holesBack = 0;
    for (int f = 0; f < 200 && (f < 3 || stats.terrainsLoading > 0); ++f, ++waitedBack) {
        back = draw(above, yaw, pitch, &stats);
        holesBack += holes(back);
    }
    std::printf("  there and back: %d frames, %d pixels of holes, %.2f%% of the pixels differ\n", waitedBack, holesBack, different(image, back) * 100.0);
    CHECK(stats.terrainsLoading == 0 && holesBack == 0 && different(image, back) < 0.001);
    settings.memoryMegabytes = settingsBefore.memoryMegabytes;

    // ---- everything in full: the same picture
    settings.fullDetailDistance = 0.0f;
    store.configure(settings);
    RenderStats full;
    Image reference;
    for (int f = 0; f < 200 && (f < 3 || full.terrainsLoading > 0); ++f) reference = draw(above, yaw, pitch, &full);  // (a slow machine reads some of them later)
    reference.writePpm(outPrefix + "_terrain_full.ppm");
    std::printf("  full: %u terrains, %llu MB of maps, %d holes\n", full.terrains, static_cast<unsigned long long>(full.terrainBytes >> 20), holes(reference));
    CHECK(full.terrainsLoading == 0 && holes(reference) == 0);
    const double off = different(image, reference);
    std::printf("  streamed against full: %.2f%% of the pixels differ\n", off * 100.0);
    CHECK(off < 0.02);
    CHECK(streamed.terrains == full.terrains && streamed.terrainBytes * 2 < full.terrainBytes);
    // from the middle of an edge the whole world is in view: more terrains than a frame could draw before (64)
    RenderStats wide;
    for (int f = 0; f < 200 && (f < 1 || wide.terrainsLoading > 0); ++f) draw({0, 900, half + 3000.0f}, 0.0f, -0.12f, &wide);
    std::printf("  whole world: %u terrains\n", wide.terrains);
    CHECK(wide.terrains > 100);

    app.device().waitIdle();
    scene.setQuality(qualityBefore);
    scene.setTarget(0);
    scene.destroyTarget(output);
    store.clear();
    store.configure(settingsBefore);
    AssetManager::instance().waitIdle();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    setActiveAssets(before);
    std::error_code ec;
    fs::remove_all(root, ec);
}
