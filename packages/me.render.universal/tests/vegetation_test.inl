// Plants on terrains (package me.vegetation, docs/design/vegetation.md) as the game draws them, through
// render::ClientFrame. Included by RenderTests.cpp, inside its anonymous namespace.

void testVegetation(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("vegetation\n");
    namespace fs = std::filesystem;
    constexpr int kSide = 2;
    constexpr uint32_t kSamples = 257;
    constexpr float kSize = 512.0f;
    const auto ground = [](float x, float z) { return 12.0f * std::sin(x * 0.012f) * std::cos(z * 0.01f); };
    const fs::path root = fs::temp_directory_path() / ("me_vegetation_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    std::string error;
    CHECK(assets.open(root, &error));
    AssetDatabase* before = activeAssets();
    setActiveAssets(&assets);
    TerrainStore& terrains = TerrainStore::instance();
    VegetationStore& store = VegetationStore::instance();
    const VegetationSettings settingsBefore = store.settings();

    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    registerTerrainComponents(reg);
    registerVegetationComponents(reg);
    reg.finalize();
    World world(reg);
    TerrainMaterial material = TerrainMaterial::defaultMaterial();
    CHECK(material.save(root / "Assets" / "ground.terrainmat", &error));
    const uint64_t materialId = assets.ensure(root / "Assets" / "ground.terrainmat");
    VegetationSet set;
    {
        Plant& tree = set.add(PlantKind::Model, "Tree");
        tree.mesh = static_cast<uint64_t>(BuiltinMesh::Capsule);
        tree.spacing = 9.0f;
        tree.scaleMin = 2.0f;
        tree.scaleMax = 4.0f;
        tree.drawDistance = 600.0f;
        tree.impostorDistance = -1.0f;  // (models at any distance first)
        tree.colorA = packColor(0.1f, 0.35f, 0.1f);
        tree.colorB = packColor(0.35f, 0.5f, 0.1f);
        Plant& stone = set.add(PlantKind::Model, "Stone");
        stone.mesh = static_cast<uint64_t>(BuiltinMesh::Cube);
        stone.spacing = 5.0f;
        stone.amount = 0.4f;
        stone.align = 1.0f;
        stone.scaleMin = 0.3f;
        stone.scaleMax = 0.9f;
        stone.drawDistance = 120.0f;
        stone.shadowDistance = 40.0f;
        stone.colorA = stone.colorB = packColor(0.6f, 0.6f, 0.62f);
    }
    CHECK(set.save(root / "Assets" / "forest.vegetation", &error));
    const uint64_t setId = assets.ensure(root / "Assets" / "forest.vegetation");
    std::vector<EntityId> planted;
    for (int tz = 0; tz < kSide; ++tz)
        for (int tx = 0; tx < kSide; ++tx) {
            const float ox = static_cast<float>(tx) * kSize, oz = static_cast<float>(tz) * kSize;
            TerrainData data;
            data.create(kSamples, kSize, 0.0f);
            for (uint32_t z = 0; z < kSamples; ++z)
                for (uint32_t x = 0; x < kSamples; ++x)
                    data.baseHeights()[z * kSamples + x] = ground(ox + static_cast<float>(x) * data.cellSize(), oz + static_cast<float>(z) * data.cellSize());
            data.copyBaseToFinal({0, 0, static_cast<int>(kSamples), static_cast<int>(kSamples)});
            data.finalChangedAll();
            const fs::path file = root / "Assets" / ("t" + std::to_string(tz) + std::to_string(tx) + ".terrain");
            CHECK(data.save(file, &error));
            const uint64_t id = assets.ensure(file);
            const EntityId e = world.create();
            world.add<Transform>(e)->position = {ox, 0, oz};
            Terrain* t = world.add<Terrain>(e);
            *t = Terrain{};
            t->data = id;
            t->material = materialId;
            Vegetation* v = world.add<Vegetation>(e);
            *v = Vegetation{};
            v->set = setId;
            planted.push_back(e);
        }
    const EntityId sun = world.create();
    world.add<Transform>(sun)->rotation = quatFromYawPitchRoll(0.6f, -0.7f, 0.0f);
    world.add<DirectionalLight>(sun);
    const EntityId eye = world.create();
    Transform* at = world.add<Transform>(eye);
    at->position = {256.0f, ground(256, 256) + 14.0f, 256.0f};
    at->rotation = quatFromYawPitchRoll(3.9270f, -0.2f, 0.0f);  // towards +x +z, over the border
    world.add<Camera>(eye)->farClip = 2000.0f;
    const uint32_t W = 640, H = 360;
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    scene.setShadowSettings(ShadowSettings{});

    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    int frames = 0;
    RenderStats stats;
    const auto draw = [&](bool settle) {
        for (int f = 0; f < (settle ? 40 : 1); ++f) {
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
            stats = scene.stats();
            if (settle) store.finishJobs();
        }
        return readback(app.device(), scene.colorImage(), W, H);
    };
    // the plants a view gets, without drawing
    const auto collected = [&](std::vector<ItemView> views) {
        std::vector<DrawItem> items;
        for (int f = 0; f < 40; ++f) {
            items.clear();
            collectExtensionItems(world, scene, views, items);
            store.finishJobs();
        }
        return items;
    };

    const Image forest = draw(true);
    forest.writePpm(outPrefix + "_vegetation.ppm");
    const RenderStats full = stats;
    std::printf("  %u instances in %u draws, %llu triangles, %zu plants in %zu cells\n", full.instances, full.drawCalls,
                static_cast<unsigned long long>(full.triangles), store.stats().plants, store.stats().cells);
    CHECK(full.instances > 200);
    CHECK(app.device().caps().tier == rhi::Tier::Compat || full.drawCalls < 200);  // batched, not a draw each

    ItemView view;
    view.position = at->position;
    view.farPlane = 2000.0f;
    const std::vector<DrawItem> near = collected({view});
    size_t trees = 0, stones = 0, farTrees = 0, farStones = 0, floating = 0;
    for (const DrawItem& i : near) {
        const float dx = i.instance.position[0] - view.position.x, dz = i.instance.position[2] - view.position.z, d = std::sqrt(dx * dx + dz * dz);
        const bool stone = i.mesh == scene.meshFor(static_cast<uint64_t>(BuiltinMesh::Cube));
        (stone ? stones : trees)++;
        farTrees += !stone && d > 600.0f;
        farStones += stone && d > 120.0f;
        if (stone) CHECK(i.castShadows == (distanceSq({i.instance.position[0], i.instance.position[1], i.instance.position[2]}, view.position) < 1600.0f));
        floating += std::fabs(i.instance.position[1] - ground(i.instance.position[0], i.instance.position[2])) > 0.5f;
    }
    std::printf("  near the camera: %zu trees, %zu stones\n", trees, stones);
    CHECK(trees > 1000 && stones > 200 && farTrees == 0 && farStones == 0 && floating == 0);

    // what is in the way to a place behind a tree: that tree, and none of those beside it
    const ExtensionType* type = RendererExtensionRegistry::instance().find("me.vegetation");
    CHECK(type && type->solids);
    const auto inTheWay = [&](Vec3 to) {
        std::vector<ExtensionSolid> out;
        if (type && type->solids) type->solids(world, scene, view.position, to, out);
        return out;
    };
    int asked = 0, hidden = 0;
    size_t most = 0;
    for (size_t i = 0; i < near.size(); i += 37) {
        const Vec3 tree{near[i].instance.position[0], near[i].instance.position[1], near[i].instance.position[2]};
        const Vec3 way = tree - view.position;
        const float distance = std::sqrt(lengthSq(way));
        const std::vector<ExtensionSolid> found = inTheWay(tree + way * (10.0f / distance)), before = inTheWay(tree - way * (10.0f / distance));
        const auto has = [&](const std::vector<ExtensionSolid>& in) {
            return std::any_of(in.begin(), in.end(), [&](const ExtensionSolid& s) {
                return distanceSq(s.pose.position, tree) < 1e-4f && scene.meshFor(s.model.mesh) == near[i].mesh && std::fabs(s.pose.scale.x - near[i].instance.scale[0]) < 1e-4f;
            });
        };
        ++asked;
        hidden += has(found) && !has(before);
        most = std::max(most, found.size());
    }
    std::printf("  behind %d plants: %d in the way, at most %zu at once\n", asked, hidden, most);
    CHECK(asked > 30 && hidden == asked && most < 100);
    CHECK(inTheWay(view.position + Vec3{0, 300, 1}).empty());

    // far trees as flat pictures: hardly any triangles, and the forest looks the same
    set.plants[0].impostorDistance = 0.0f;
    CHECK(set.save(root / "Assets" / "flat.vegetation", &error));
    const uint64_t flatId = assets.ensure(root / "Assets" / "flat.vegetation");
    for (const EntityId e : planted) world.get<Vegetation>(e)->set = flatId;
    const Image flat = draw(true);
    flat.writePpm(outPrefix + "_vegetation_flat.ppm");
    const RenderStats pictures = stats;
    double off = 0.0;
    int shift[3] = {};
    for (size_t i = 0; i < flat.rgba.size(); ++i) {
        if (i % 4 == 3) continue;
        const int d = int{flat.rgba[i]} - int{forest.rgba[i]};
        off += std::abs(d);
        shift[i % 4] += d;
    }
    const double pixels = static_cast<double>(flat.rgba.size() / 4);
    off /= pixels * 3.0;
    std::printf("  far trees as pictures: %llu triangles in %u draws, colors off by %.2f, on average %.2f %.2f %.2f\n", static_cast<unsigned long long>(pictures.triangles),
                pictures.drawCalls, off, shift[0] / pixels, shift[1] / pixels, shift[2] / pixels);
    CHECK(pictures.triangles < full.triangles * 3 / 4 && pictures.drawCalls < full.drawCalls + 40);
    const std::vector<DrawItem> models = collected({view});
    CHECK(models.size() < near.size() / 2);  // the renderer gets the near ones only
    for (const EntityId e : planted) world.get<Vegetation>(e)->set = setId;

    // the same again, whatever the cameras are: a second camera far away adds its own plants and takes none
    ItemView other = view;
    other.position = {900.0f, 10.0f, 900.0f};
    const std::vector<DrawItem> both = collected({view, other}), again = collected({view});
    CHECK(both.size() > near.size() && again.size() == near.size());
    bool same = again.size() == near.size();
    for (size_t i = 0; same && i < near.size(); ++i) same = std::memcmp(&again[i].instance, &near[i].instance, sizeof(SceneInstance)) == 0;
    CHECK(same);

    // fewer of them with less density, none beyond a shorter distance, none without the component
    VegetationSettings settings;
    settings.density = 0.5f;
    store.configure(settings);
    const size_t half = collected({view}).size();
    CHECK(half > near.size() * 2 / 5 && half < near.size() * 3 / 5);
    settings.density = 1.0f;
    settings.distance = 0.25f;
    store.configure(settings);
    for (const DrawItem& i : collected({view})) CHECK(std::hypot(i.instance.position[0] - view.position.x, i.instance.position[2] - view.position.z) <= 150.0f);
    store.configure(VegetationSettings{});
    for (const EntityId e : planted) world.remove(reg.idOf(kVegetationName), e);
    CHECK(collected({view}).empty());
    const Image bare = draw(true);
    CHECK(stats.instances < full.instances);
    size_t changed = 0;
    for (size_t i = 0; i < bare.rgba.size(); i += 4) changed += std::abs(int{bare.rgba[i + 1]} - int{forest.rgba[i + 1]}) > 8;
    CHECK(changed > bare.rgba.size() / 4 / 20);

    // ---- grass, and wind in it
    const auto differing = [](const Image& x, const Image& y) {
        size_t n = 0;
        for (size_t i = 0; i < x.rgba.size(); i += 4)
            n += std::abs(int{x.rgba[i]} - int{y.rgba[i]}) + std::abs(int{x.rgba[i + 1]} - int{y.rgba[i + 1]}) + std::abs(int{x.rgba[i + 2]} - int{y.rgba[i + 2]}) > 12;
        return n;
    };
    VegetationSet meadow;
    {
        Plant& grass = meadow.add(PlantKind::Grass, "Grass");
        grass.colorA = packColor(0.22f, 0.38f, 0.08f);
        grass.colorB = packColor(0.45f, 0.5f, 0.16f);
        CHECK(grass.kind == PlantKind::Grass && grass.shadowDistance < 0.0f && grass.drawDistance > 0.0f);
    }
    CHECK(meadow.save(root / "Assets" / "meadow.vegetation", &error));
    const uint64_t meadowId = assets.ensure(root / "Assets" / "meadow.vegetation");
    at->position = {256.0f, ground(256, 256) + 1.7f, 256.0f};
    const Image earth = draw(true);
    const RenderStats without = stats;
    for (const EntityId e : planted) {
        Vegetation* v = world.add<Vegetation>(e);
        *v = Vegetation{};
        v->set = meadowId;
    }
    const auto blow = [&](float speed) {
        const fs::path file = root / "Assets" / ("wind" + std::to_string(static_cast<int>(speed)) + ".volume");
        VolumeProfile profile;
        profile.read(nlohmann::json{{"effects", {{"wind", {{"speed", speed}}}}}});
        CHECK(profile.overrides.size() == 1);
        CHECK(writeVolumeProfile(file, profile, &error));
        return assets.ensure(file);
    };
    const EntityId air = world.create();
    world.add<Transform>(air);
    world.add<Volume>(air)->profile = blow(0.0f);
    const Image calm = draw(true);
    calm.writePpm(outPrefix + "_grass.ppm");
    const uint64_t triangles = stats.triangles - without.triangles;
    const uint32_t draws = stats.drawCalls - without.drawCalls;
    std::printf("  grass: %llu triangles in %u draws, %zu places in %zu cells, %zu pixels\n", static_cast<unsigned long long>(triangles), draws,
                store.stats().plants, store.stats().cells, differing(earth, calm));
    CHECK(triangles > 100000 && triangles < 6000000 && draws > 10 && draws < 400);
    CHECK(differing(earth, calm) > calm.rgba.size() / 4 / 4);
    CHECK(differing(calm, draw(false)) == 0);  // nothing moves without wind
    world.get<Volume>(air)->profile = blow(40.0f);
    const Image windy = draw(false);
    windy.writePpm(outPrefix + "_grass_wind.ppm");
    CHECK(differing(calm, windy) > calm.rgba.size() / 4 / 20);
    for (int i = 0; i < 20; ++i) draw(false);
    const Image later = draw(false);
    std::printf("  wind: %zu pixels moved, %zu more after a third of a second\n", differing(calm, windy), differing(windy, later));
    CHECK(differing(windy, later) > calm.rgba.size() / 4 / 50);
    // half as dense, then shadows of it
    settings = VegetationSettings{};
    settings.density = 0.5f;
    store.configure(settings);
    draw(true);
    CHECK(stats.triangles - without.triangles < triangles * 3 / 4 && stats.triangles - without.triangles > triangles / 4);
    store.configure(VegetationSettings{});
    meadow.plants[0].shadowDistance = 30.0f;
    CHECK(meadow.save(root / "Assets" / "shaded.vegetation", &error));
    const uint64_t shadedId = assets.ensure(root / "Assets" / "shaded.vegetation");
    for (const EntityId e : planted) world.get<Vegetation>(e)->set = shadedId;
    draw(true);
    std::printf("  its shadows: %llu triangles (without %llu)\n", static_cast<unsigned long long>(stats.shadowTriangles), static_cast<unsigned long long>(without.shadowTriangles));
    CHECK(stats.shadowTriangles > without.shadowTriangles + 10000);

    // ---- the same plants without the terrain's rules: placed by the game, on an entity of their own
    {
        PlacedPlants& placed = PlacedPlants::instance();
        const auto compare = [&](const char* what, const Image& rules, const Image& own, double most) {
            const double share = static_cast<double>(differing(rules, own)) / static_cast<double>(own.rgba.size() / 4);
            std::printf("  %s placed by the game: %.2f%% of the pixels differ\n", what, 100.0 * share);
            own.writePpm(outPrefix + "_placed_" + what + ".ppm");
            CHECK(share < most);
        };
        world.get<Volume>(air)->profile = blow(0.0f);
        const EntityId piece = world.create();
        const Vec3 corner{0.0f, 3.0f, 0.0f};
        world.add<Transform>(piece)->position = corner;

        // grass: the ground's heights at the terrain's own samples, the same seed
        for (const EntityId e : planted) world.get<Vegetation>(e)->set = meadowId;
        const Image rules = draw(true);
        const uint64_t rulesTriangles = stats.triangles;
        const auto tufts = [&] {  // by their square
            std::map<std::pair<int32_t, int32_t>, Vec3> all;
            plantsIn(world).each([&](const PlantGrid& g) {
                const Vec3 from = view.position - Vec3(g.origin);
                for (uint32_t z = 0; z < g.rows; ++z)
                    for (uint32_t x = 0; x < g.columns; ++x)
                        if (g.distanceTo(from, x, z) < 60.0f)
                            for (const PlantInstance& p : g.at(x, z, 0.0f, true)->plants) all[{p.x, p.z}] = g.origin + p.position;
            });
            return all;
        };
        const auto byRules = tufts();
        for (const EntityId e : planted) world.get<Vegetation>(e)->set = 0;
        GroundGrid grid{0.0f, 0.0f, 2.0f, 257, 257, {}, {}};
        for (uint32_t z = 0; z < grid.rows; ++z)
            for (uint32_t x = 0; x < grid.columns; ++x)
                grid.heights.push_back(ground(corner.x + 2.0f * static_cast<float>(x), corner.z + 2.0f * static_cast<float>(z)) - corner.y);
        Plant blades = meadow.plants[0];
        blades.shadowDistance = -1.0f;
        const uint64_t lawn = placed.addGrass(world, piece, blades, grid, 1);
        CHECK(lawn != 0);
        const Image own = draw(true);
        CHECK(differing(earth, own) > own.rgba.size() / 4 / 4);
        // the same tufts, each within centimeters: the terrain has its own way between samples and its own normals, which moves
        // thin blades by a pixel here and there
        const auto byGame = tufts();
        size_t shared = 0;
        float apart = 0.0f;
        for (const auto& [square, foot] : byGame)
            if (const auto it = byRules.find(square); it != byRules.end()) {
                ++shared;
                apart = std::max(apart, std::sqrt(distanceSq(foot, it->second)));
            }
        std::printf("  grass by rules and by the game: %zu tufts in common, at most %.4f m apart, %llu and %llu triangles\n", shared, apart,
                    static_cast<unsigned long long>(rulesTriangles), static_cast<unsigned long long>(stats.triangles));
        CHECK(shared > 50000 && apart < 0.03f);
        // (a cell of the piece is as large as one of the terrain, and begins where one does: the same ones are near)
        CHECK(stats.triangles == rulesTriangles);
        compare("grass", rules, own, 0.03);
        CHECK(placed.remove(lawn));
        CHECK(differing(earth, draw(true)) == 0);

        // trees, near ones as models and far ones as pictures
        at->position = {256.0f, ground(256, 256) + 14.0f, 256.0f};
        set.plants[0].drawDistance = 0.0f;  // (which ones are left out far away is drawn by lot)
        set.plants[1].drawDistance = 0.0f;
        CHECK(set.save(root / "Assets" / "all.vegetation", &error));
        const uint64_t allId = assets.ensure(root / "Assets" / "all.vegetation");
        for (const EntityId e : planted) world.get<Vegetation>(e)->set = allId;
        const Image woods = draw(true);
        const RenderStats woodsStats = stats;
        std::vector<PlantPlace> places[2];
        plantsIn(world).each([&](const PlantGrid& g) {
            for (uint32_t z = 0; z < g.rows; ++z)
                for (uint32_t x = 0; x < g.columns; ++x)
                    for (const PlantInstance& p : g.at(x, z, 0.0f, true)->plants) places[g.index].push_back({(g.origin + p.position) - WorldPosition(corner), p.rotation, p.scale, p.color});
        });
        for (const EntityId e : planted) world.get<Vegetation>(e)->set = 0;
        for (size_t k = 0; k < 2; ++k) CHECK(placed.add(world, piece, set.plants[k], places[k]) != 0);
        const Image game = draw(true);
        std::printf("  %zu trees and %zu stones: %u instances in %u draws, %llu triangles (by rules %u, %u, %llu)\n", places[0].size(), places[1].size(), stats.instances,
                    stats.drawCalls, static_cast<unsigned long long>(stats.triangles), woodsStats.instances, woodsStats.drawCalls, static_cast<unsigned long long>(woodsStats.triangles));
        compare("trees", woods, game, 0.01);
        CHECK(stats.triangles < woodsStats.triangles * 11 / 10 && stats.triangles * 11 / 10 > woodsStats.triangles);
        world.destroy(piece);
        CHECK(collected({view}).empty() && placed.in(world).empty());
        placed.forget(world);
    }

    scene.setQuality(qualityBefore);
    scene.setTarget(0);
    scene.destroyTarget(output);
    store.clear();
    store.configure(settingsBefore);
    terrains.clear();
    AssetManager::instance().waitIdle();
    AssetManager::instance().invalidateAll<TerrainData>(true);
    setActiveAssets(before);
    std::error_code ec;
    fs::remove_all(root, ec);
}
