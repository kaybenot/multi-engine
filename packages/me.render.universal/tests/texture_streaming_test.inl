// Texture streaming (docs/design/texture-streaming.md): included by RenderTests.cpp.

// planTextureLevels(): who gets which level.
void testTexturePlan() {
    std::printf("texture streaming: the plan\n");
    // 4096 x 4096 BC7: 16 MB + mips, tail 128 x 128
    std::array<uint64_t, 13> bytes{};
    for (int l = 12; l >= 0; --l) {
        const uint64_t side = std::max(4096 >> l, 4);
        bytes[static_cast<size_t>(l)] = side * side + (l < 12 ? bytes[static_cast<size_t>(l) + 1] : 0);
    }
    const auto texture = [&](float want, uint8_t current, float give = 1.0f, uint64_t used = 0) {
        TexturePlan t;
        t.bytesFrom = bytes.data();
        t.tail = 5;
        t.current = current;
        t.want = want;
        t.give = give;
        t.used = used;
        return t;
    };
    // no limit: what the picture needs, never less than it
    std::vector<TexturePlan> t{texture(0.0f, 5), texture(1.9f, 5), texture(3.0f, 5), texture(9.0f, 5), texture(-4.0f, 5)};
    TexturePlanResult r = planTextureLevels(t, 0, 0.0f);
    CHECK(t[0].target == 0 && t[1].target == 1 && t[2].target == 3 && t[3].target == 5 && t[4].target == 0);
    CHECK(r.loss == 0.0f && r.bytes == r.wanted && r.bytes == 2 * bytes[0] + bytes[1] + bytes[3] + bytes[5]);
    // sharper than needed stays while there is room; the longest unused goes first
    t = {texture(5.0f, 0, 1.0f, 1), texture(5.0f, 0, 1.0f, 2)};
    r = planTextureLevels(t, 0, 0.0f);
    CHECK(t[0].target == 0 && t[1].target == 0);
    r = planTextureLevels(t, bytes[0] + bytes[5], 0.0f);
    CHECK(t[0].target == 5 && t[1].target == 0 && r.bytes == bytes[0] + bytes[5]);
    // a limit: all of them a little less sharp, those out of view first, and never above it
    t.assign(20, texture(0.0f, 5));
    for (size_t i = 10; i < t.size(); ++i) t[i].give = 2.0f;
    const uint64_t limit = 10 * bytes[1] + 10 * bytes[2];
    r = planTextureLevels(t, limit, 0.0f);
    std::printf("  20 textures of %.0f MB in %.0f MB: %.0f MB, levels %d in view and %d out of it\n", static_cast<double>(bytes[0]) / 1e6, static_cast<double>(limit) / 1e6,
                static_cast<double>(r.bytes) / 1e6, t[0].target, t[19].target);
    CHECK(r.bytes <= limit && r.wanted == 20 * bytes[0] && r.loss > 0.0f && t[0].target == 1 && t[19].target == 2);
    // the same again: nothing moves
    for (TexturePlan& p : t) p.current = p.target;
    const TexturePlanResult again = planTextureLevels(t, limit, r.loss);
    for (const TexturePlan& p : t) CHECK(p.target == p.current);
    CHECK(again.bytes == r.bytes);
    // what must be there is there, whatever the limit
    t = {texture(5.0f, 5), texture(0.0f, 5)};
    t[0].most = 0;
    r = planTextureLevels(t, 1000, 0.0f);
    CHECK(t[0].target == 0 && t[1].target == 5);
    // a device that cannot start with every level gets the next sharper one
    t = {texture(1.5f, 5)};
    t[0].canStart = ~(1u << 1);
    planTextureLevels(t, 0, 0.0f);
    CHECK(t[0].target == 0);
}

// One color per level: the picture tells which one is drawn.
TextureData levelColors(uint32_t side) {
    TextureData t;
    t.width = t.height = side;
    t.srgb = false;
    static constexpr uint8_t kColors[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {0, 255, 255}, {255, 0, 255}};
    for (uint32_t l = 0; side >> l; ++l) {
        const uint8_t* c = kColors[std::min<size_t>(l, 5)];
        std::vector<uint8_t>& mip = t.mips.emplace_back(size_t{side >> l} * (side >> l) * 4, uint8_t{255});
        for (size_t i = 0; i < mip.size(); i += 4) std::copy(c, c + 3, &mip[i]);
    }
    return t;
}

// A small project on the disk: near things get sharp levels, far ones do not, the limit holds, a jump of the camera waits
// for the new place, and whoever asks for a whole texture gets it.
void testTextureStreaming(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("texture streaming\n");
    rhi::Device& device = app.device();
    using namespace me::shadergraph;
    Graph g = makeDefaultGraph(MaterialModel::Unlit);
    Property p;
    p.id = g.newPropertyId();
    p.name = "Texture";
    p.reference = "_Texture";
    p.type = ShaderPropertyType::Texture2D;
    g.properties.push_back(p);
    const NodeId property = g.add("property", 0, 0), sample = g.add("texture.sample", 0, 0);
    g.find(property)->texts["Property"] = p.id;
    CHECK(g.connect(property, 0, sample, 0) && g.connect(sample, 0, g.master(false), 0));
    std::string error;
    // (as in a file: with the stages for the Compat tier, which the renderer follows on the CPU whatever it draws with)
    const auto compiled = [&](const Graph& graph, const std::string& name) {
        rhi::Caps compat = device.caps();
        compat.backend = rhi::Backend::Vulkan;
        compat.tier = rhi::Tier::Compat;
        compat.resourceTables = 0;
        CompiledShader shader = compileGraph(device.caps(), graph, name);
        shader.compatFragmentSpirv = compileGraph(compat, graph, name + "_compat").fragmentSpirv;
        if (device.caps().backend == rhi::Backend::Vulkan && device.caps().tier == rhi::Tier::Compat) shader.fragmentSpirv = shader.compatFragmentSpirv;
        return shader;
    };
    const ShaderHandle sh = scene.createShader(compiled(g, "texture_streaming"), &error);
    CHECK(sh != 0);
    if (!sh) return;

    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("me_streaming_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "Assets");
    AssetDatabase assets;
    CHECK(assets.open(root, &error));
    AssetDatabase* before = activeAssets();
    setActiveAssets(&assets);
    AssetLoader loader;
    loader.project = &assets;
    scene.setAssetLoader(loader);
    constexpr size_t kCount = 4;
    constexpr uint64_t kMB = uint64_t{1} << 20;
    uint64_t ids[kCount];
    std::vector<MaterialHandle> materials;
    for (size_t i = 0; i < kCount; ++i) {
        const fs::path source = root / "Assets" / ("t" + std::to_string(i) + ".png");
        std::ofstream(source) << "x";
        ids[i] = assets.ensure(source);
        fs::create_directories(assets.importedPath(ids[i], ".tex").parent_path());
        CHECK(writeTexture(assets.importedPath(ids[i], ".tex"), levelColors(1024)));
        MaterialFile file;
        file.textures["_Texture"] = ids[i];
        materials.push_back(scene.createMaterial(sh, file));
    }

    const uint32_t W = 384, H = 216;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneRenderer::TextureStreaming on;
    on.enabled = true;
    on.memoryMB = 0;
    on.uploadMB = 1;
    scene.setTextureStreaming(on);
    SceneView view;
    view.fovY = 1.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane = 0.1f, view.farPlane = 1000.0f);
    view.drawGrid = false;
    const auto lookFrom = [&](Vec3 from) {
        view.cameraPosition = from;
        view.view = lookAt(from, from + Vec3{0, 0, -1}, {0, 1, 0});
    };
    // 0: 2 m wide, 2.5 m in front; 1: the same 100 m away; 2: behind the camera; 3: alone, 500 m to the side
    std::vector<DrawItem> items{box({-0.8f, 0, 0}, {2, 2, 2}, 1, 1, 1), box({8, 0, -100}, {2, 2, 2}, 1, 1, 1), box({0, 0, 8}, {2, 2, 2}, 1, 1, 1),
                                box({500, 0, 0}, {2, 2, 2}, 1, 1, 1)};
    for (size_t i = 0; i < kCount; ++i) items[i].material = materials[i];
    uint64_t mostUploaded = 0;
    const auto draw = [&] {
        const uint64_t uploaded = scene.textureStreamingStats().uploaded;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t index) { scene.render(cmd, index, view, items); });
        mostUploaded = std::max(mostUploaded, scene.textureStreamingStats().uploaded - uploaded);
    };
    const auto settle = [&](double least = 0.0) {  // until all is sharp; frames
        const auto start = std::chrono::steady_clock::now();
        int frames = 0;
        for (;; ++frames) {
            draw();
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if ((s >= least && scene.texturesSharp()) || s > 20.0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(scene.texturesSharp());
        return frames;
    };
    const auto levels = [&](const char* what) {
        const auto s = scene.textureStreamingStats();
        std::printf("  %s: levels %u %u %u %u, %.1f MB (wanted %.1f)\n", what, scene.textureLevel(ids[0]), scene.textureLevel(ids[1]), scene.textureLevel(ids[2]),
                    scene.textureLevel(ids[3]), static_cast<double>(s.bytes) / kMB, static_cast<double>(s.wanted) / kMB);
    };
    lookFrom({0, 0, 3.5f});
    draw();
    CHECK(!scene.texturesSharp());
    const int frames = settle();
    levels("first place");
    std::printf("  sharp after %d frames\n", frames);
    // 216 / (2 x 2.5 x tan(0.5)) = 79 pixels per meter: 158 pixels, 1024 / 158 = 2^2.7
    CHECK(scene.textureLevel(ids[0]) == 2);
    CHECK(scene.textureLevel(ids[1]) == 3 && scene.textureLevel(ids[3]) == 3);  // the tail
    Image img = readback(device, scene.colorImage(), W, H);
    img.writePpm(outPrefix + "_streaming.ppm");
    const auto left = img.color(static_cast<int>(W) / 2 - 53, static_cast<int>(H) / 2);
    std::printf("  the near one: %.2f %.2f %.2f\n", left[0], left[1], left[2]);
    // (between level 2, blue, and level 3, yellow: the picture is the one of a whole texture)
    SceneRenderer::TextureStreaming off;
    scene.setTextureStreaming(off);
    settle();
    CHECK(scene.textureLevel(ids[0]) == 0 && scene.textureLevel(ids[1]) == 0);
    const Image full = readback(device, scene.colorImage(), W, H);
    double difference = 0.0;
    for (size_t i = 0; i < full.rgba.size(); ++i) difference = std::max(difference, std::abs(double(full.rgba[i]) - img.rgba[i]));
    std::printf("  streamed against whole: %.0f of 255 at most\n", difference);
    CHECK(difference <= 1.0);

    // what the shader does counts: a picture stretched over eight cubes, tiled eight times, read at a level the shader names
    {
        ShaderHandle shaders[3] = {};
        MaterialHandle made[3] = {};
        uint64_t shown[3] = {};
        std::vector<DrawItem> all = items;
        for (size_t i = 0; i < 3; ++i) {
            Graph other = makeDefaultGraph(MaterialModel::Unlit);
            other.properties.push_back(p);
            const NodeId from = other.add("property", 0, 0), read = other.add(i == 2 ? "texture.samplelod" : "texture.sample", 0, 0);
            other.find(from)->texts["Property"] = p.id;
            CHECK(other.connect(from, 0, read, 0) && other.connect(read, 0, other.master(false), 0));
            if (i < 2) {
                const NodeId tiling = other.add("uv.tilingoffset", 0, 0);
                const float by = i == 0 ? 0.125f : 8.0f;
                other.find(tiling)->values[1] = {by, by, 0, 0};
                CHECK(other.connect(tiling, 0, read, 1));
            }
            shaders[i] = scene.createShader(compiled(other, "texture_streaming_" + std::to_string(i)), &error);
            CHECK(shaders[i] != 0);
            const fs::path source = root / "Assets" / ("s" + std::to_string(i) + ".png");
            std::ofstream(source) << "x";
            shown[i] = assets.ensure(source);
            CHECK(writeTexture(assets.importedPath(shown[i], ".tex"), levelColors(1024)));
            MaterialFile file;
            file.textures["_Texture"] = shown[i];
            made[i] = scene.createMaterial(shaders[i], file);
            all.push_back(box({static_cast<float>(i) * 3.0f - 3.0f, 3, i == 2 ? -100.0f : 0.0f}, {2, 2, 2}, 1, 1, 1));
            all.back().material = made[i];
        }
        scene.setTextureStreaming(on);
        std::swap(items, all);
        settle(0.5);
        std::printf("  stretched: level %u, tiled: %u, a level named by the shader: %u\n", scene.textureLevel(shown[0]), scene.textureLevel(shown[1]), scene.textureLevel(shown[2]));
        CHECK(scene.textureLevel(shown[0]) == 0 && scene.textureLevel(shown[1]) == 3 && scene.textureLevel(shown[2]) == 0);
        std::swap(items, all);
        device.waitIdle();
        for (size_t i = 0; i < 3; ++i) {
            scene.destroyMaterial(made[i]);
            scene.destroyShader(shaders[i]);
            scene.invalidateAsset(shown[i]);
        }
    }

    // nearer: a sharper level, without anybody asking; a few megabytes per frame
    scene.setTextureStreaming(on);
    settle();
    mostUploaded = 0;
    lookFrom({0, 0, 1.5f});
    settle(0.4);
    levels("0.5 m away");
    CHECK(scene.textureLevel(ids[0]) == 0);
    std::printf("  uploads: %.2f MB in a frame at most\n", static_cast<double>(mostUploaded) / kMB);
    CHECK(mostUploaded > 0 && mostUploaded <= kMB);

    // another place: nothing is sharp until the renderer knows what it needs and has it
    lookFrom({500, 0, 1.4f});
    draw();
    CHECK(!scene.texturesSharp());
    settle();
    levels("500 m on");
    CHECK(scene.textureLevel(ids[3]) == 0);

    // a limit: held, by what is not needed first
    on.memoryMB = 7;
    scene.setTextureStreaming(on);
    settle(0.5);
    levels("7 MB");
    CHECK(scene.textureStreamingStats().bytes <= 7 * kMB && scene.textureLevel(ids[3]) == 0 && scene.textureLevel(ids[0]) > 0);
    on.memoryMB = 2;
    scene.setTextureStreaming(on);
    settle(0.5);
    levels("2 MB");
    CHECK(scene.textureStreamingStats().bytes <= 2 * kMB && scene.textureLevel(ids[3]) == 1);
    CHECK(scene.textureStreamingStats().wanted > 2 * kMB);

    // the player changes the limit in the game's menu (C#: GraphicsSettings.TextureMemoryMB) and the camera stands still: up,
    // down, and to a value that everything fits in
    RenderingSettings project;
    project.textureUploadMB = 1;
    struct Step {
        int32_t limit;
        uint32_t level;
    };
    for (const Step step : {Step{7, 0u}, Step{2, 1u}, Step{1, 2u}, Step{0, 0u}, Step{256, 0u}, Step{2, 1u}, Step{1024, 0u}}) {
        textureStreamingOverride().memoryMB = step.limit;
        applyTextureStreaming(scene, project);
        settle(0.5);
        levels(("the player's " + std::to_string(step.limit) + " MB").c_str());
        CHECK(scene.textureLevel(ids[3]) == step.level);
        CHECK(step.limit == 0 || scene.textureStreamingStats().bytes <= static_cast<uint64_t>(step.limit) * kMB);
    }
    textureStreamingOverride().memoryMB = -1;
    on.memoryMB = 2;
    scene.setTextureStreaming(on);
    settle(0.5);

    // loaded ahead (C#: Assets.PreloadAsync): on the card, but still streamed and within the limit
    {
        GameWarmup warmup;
        GameWarmup::Setup setup;
        setup.renderer = &scene;
        setup.assets = &assets;
        setup.editor = true;
        warmup.init(setup);
        for (const uint64_t id : ids) CHECK(warmup.prepare(*assets.find(id), true));
        settle(0.5);
        levels("loaded ahead");
        CHECK(scene.textureLevel(ids[1]) > 0 && scene.textureStreamingStats().bytes <= 2 * kMB);
        device.waitIdle();
        warmup.shutdown();
    }

    // who asks for the texture itself (UI, tools) gets all of it, and it stays
    CHECK(static_cast<bool>(scene.textureView(ids[1])));
    CHECK(scene.textureLevel(ids[1]) == 0);
    settle(0.3);
    CHECK(scene.textureLevel(ids[1]) == 0);
    on.memoryMB = 0;  // (the whole one leaves the others no room)
    scene.setTextureStreaming(on);
    // imported again: read again
    CHECK(writeTexture(assets.importedPath(ids[3], ".tex"), levelColors(256)));
    scene.invalidateAsset(ids[3]);
    settle(0.3);
    CHECK(scene.textureLevel(ids[3]) == 0);
    // "Always sharp"
    TextureData always = levelColors(1024);
    always.whole = true;
    CHECK(writeTexture(assets.importedPath(ids[2], ".tex"), always));
    scene.invalidateAsset(ids[2]);
    settle(0.3);
    CHECK(scene.textureLevel(ids[2]) == 0);
    // a file that goes away while a level is read: the levels there are stay
    fs::remove(assets.importedPath(ids[0], ".tex"));
    lookFrom({0, 0, 1.5f});
    settle(0.3);
    levels("without its file");

    device.waitIdle();
    scene.setTextureStreaming(off);
    for (MaterialHandle m : materials) scene.destroyMaterial(m);
    for (uint64_t id : ids) scene.invalidateAsset(id);
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.destroyShader(sh);
    scene.setAssetLoader({});
    setActiveAssets(before);
    std::error_code ec;
    fs::remove_all(root, ec);
}
