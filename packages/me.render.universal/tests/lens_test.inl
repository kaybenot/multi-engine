// Light shafts and lens flares (docs/design/lens-flares.md): they show with the light in view, not behind something or in
// volumetric fog, are the same in every frame, and a look of a game's own is drawn where it says. Included by
// RenderTests.cpp, inside its anonymous namespace.

void testLensGhosts() {
    std::printf("lens ghosts\n");
    // one glass ball of 20 mm (n = 1.5) and an opening in front of it: the focal length of a ball is n r / (2 (n - 1))
    LensDesign ball;
    ball.surfaces = {{0, 1, 1, 0}, {10, 20, 1.5f, 0}, {-10, 0, 1, 0}};
    ball.aperture = 0;
    CHECK(std::abs(lensFocalLength(ball) - 15.0f) < 0.05f);
    const std::vector<LensFlareElement> two = lensGhosts(ball);
    CHECK(two.size() == 1);  // its two sides mirror into each other once
    if (two.size() == 1) CHECK(two[0].colorPosition == 0.0f && two[0].color[0] == 1.0f && two[0].color[2] == 1.0f);  // glass without dispersion or coating
    CHECK(lensGhosts(LensDesign{}).empty());
    const std::vector<LensFlarePreset>& presets = lensFlarePresets();
    CHECK(presets.size() >= 4);
    for (const LensFlarePreset& p : presets) {
        size_t ghosts = 0;
        for (const LensFlareElement& e : p.look.elements) {
            ghosts += e.shape == static_cast<int32_t>(LensFlareShape::Ghost);
            const float values[] = {e.position, e.size, e.intensity, e.color[0], e.color[1], e.color[2], e.colorPosition, e.colorSize, e.clipPosition, e.clipSize};
            for (const float v : values) CHECK(std::isfinite(v));
            CHECK(e.size > 0.0f && e.intensity > 0.0f);
        }
        std::printf("  %s: %zu elements, %zu ghosts\n", p.label, p.look.elements.size(), ghosts);
        // saved and read again: the same
        LensFlareLook again;
        std::vector<std::string> warnings;
        again.read(p.look.write(), &warnings);
        CHECK(warnings.empty() && again.elements.size() == p.look.elements.size() && again.write() == p.look.write());
    }
    LensFlareLook odd;
    std::vector<std::string> warnings;
    odd.read(nlohmann::json::parse(R"({"blades": 5, "elements": [{"shape": "Donut"}, {"shape": "Ring", "size": 2}, 7]})"), &warnings);
    CHECK(warnings.size() == 1 && odd.blades == 5 && odd.elements.size() == 1 && odd.elements[0].size == 2.0f);
}

// Film grain is as strong on a dark surface as on a grey one, as far as the eye and a stored picture go. (Added to linear light it was
// seven times stronger on a dark window than on the wall around it.)
void testFilmGrain(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("film grain\n");
    const uint32_t W = 160, H = 90;
    SceneView view;
    view.cameraPosition = {0, 0, 5};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 1, 0});
    view.fovY = 0.5f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 1000.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 4.5f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.filmGrain.response = 0.0f;
    const QualityLevel qualityBefore = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    const std::vector<DrawItem> items = {box({-2, -2, 0}, {4, 4, 0.1f}, 0.01f, 0.01f, 0.01f), box({2, -2, 0}, {4, 4, 0.1f}, 0.25f, 0.25f, 0.25f)};
    double spread[2] = {}, mean[2] = {}, clean[2] = {};
    for (const bool grain : {false, true}) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        view.environment.filmGrain.intensity = grain ? 0.1f : 0.0f;
        for (int f = 0; f < 2; ++f) {
            view.cut = f == 0;
            view.deltaTime = 1.0f / 60.0f;
            app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        }
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        img.writePpm(outPrefix + (grain ? "_film_grain.ppm" : "_film_grain_off.ppm"));
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        for (int side = 0; side < 2; ++side) {
            double sum = 0, squares = 0;
            for (uint32_t y = 10; y < 80; ++y)
                for (uint32_t x = 0; x < 60; ++x) {
                    const double v = img.rgba[(size_t{y} * W + (side ? 90 + x : 10 + x)) * 4 + 1];
                    sum += v / 4200.0, squares += v * v / 4200.0;
                }
            if (!grain) clean[side] = sum;
            mean[side] = sum;
            spread[side] = std::sqrt(std::max(squares - sum * sum, 0.0));
        }
    }
    std::printf("  dark %.1f of 255 (%.1f without), spread %.1f; grey %.1f (%.1f), spread %.1f\n", mean[0], clean[0], spread[0], mean[1], clean[1], spread[1]);
    CHECK(clean[0] > 10.0 && clean[0] < 70.0 && clean[1] > 90.0 && clean[1] < 200.0);
    CHECK(spread[1] > 2.0);
    CHECK(spread[0] < 1.3 * spread[1] && spread[0] > 0.7 * spread[1]);
    CHECK(std::abs(mean[0] - clean[0]) < 1.0 && std::abs(mean[1] - clean[1]) < 1.0);
    scene.setQuality(qualityBefore);
}

void testLampLight() {
    std::printf("light that reaches the lens\n");
    SceneLight l;
    l.intensity = 1256.637f;  // 100 cd all around
    CHECK(std::abs(lampIlluminance(l, {0, 0, 2}) - 25.0f) < 0.01f);
    l.type = LightType::Spot;
    l.direction = {0, 0, -1};
    CHECK(lampIlluminance(l, {0, 0, 2}) == 0.0f && std::abs(lampIlluminance(l, {0, 0, -2}) - 25.0f) < 0.01f);
    l.type = LightType::Rect;
    CHECK(lampIlluminance(l, {0, 0, 2}) == 0.0f && lampIlluminance(l, {2, 0, 0}) < 0.01f);
    CHECK(std::abs(lampIlluminance(l, {0, 0, -2}) - 100.0f) < 0.05f);  // (it shines to one half, most of it ahead)
    FogSettings fog;
    CHECK(fogTransmittance(fog, {0, 5, 0}, {0, 0, 1}, 100) == 1.0f);
    fog.enabled = 1;
    fog.meanFreePath = 100;
    fog.baseHeight = 10;
    fog.maxHeight = 20;
    CHECK(std::abs(fogTransmittance(fog, {0, 5, 0}, {0, 0, 1}, 100) - std::exp(-1.0f)) < 1e-4f);
    // the same way there and back; upwards it thins out: 5 m below the base height, then 10 m worth of it
    const float up = fogTransmittance(fog, {0, 5, 0}, {0, 1, 0}, 200), down = fogTransmittance(fog, {0, 205, 0}, {0, -1, 0}, 200);
    CHECK(std::abs(up - down) < 1e-4f && std::abs(up - std::exp(-0.15f)) < 1e-3f);
}

// The lights' own switch: on in new lights and in scenes saved without it; off, no flare whatever a LensFlare component says.
void testLightsWithoutFlare() {
    std::printf("lights without a lens flare\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    const auto entity = [&] {
        const EntityId e = world.create();
        world.add<Transform>(e);
        return e;
    };
    const EntityId sun = entity(), second = entity(), point = entity(), spot = entity(), area = entity();
    world.add<DirectionalLight>(sun);
    world.add<DirectionalLight>(second);
    world.add<PointLight>(point);
    world.add<SpotLight>(spot);
    world.add<AreaLight>(area);
    SceneLighting l;
    const auto flares = [&](bool sunShows, bool othersShow) {
        collectLighting(world, l, nullptr);
        const auto shows = [](const LightFlare& f) { return !f.set || f.intensity > 0.0f; };
        CHECK(shows(l.sunFlare) == sunShows && l.lights.size() == 4);
        for (const SceneLight& light : l.lights) CHECK(shows(light.flare) == othersShow);
    };
    flares(true, true);
    world.get<PointLight>(point)->lensFlare = 0;
    world.get<SpotLight>(spot)->lensFlare = 0;
    world.get<AreaLight>(area)->lensFlare = 0;
    world.get<DirectionalLight>(second)->lensFlare = 0;
    flares(true, false);
    world.add<LensFlare>(point)->intensity = 2.0f;
    flares(true, false);
    world.get<DirectionalLight>(sun)->lensFlare = 0;
    flares(false, false);

    // how strongly the fog shows them: 1 in new lights, and any number arrives in the shaders' record beside the type
    CHECK(l.sunFogIntensity == 1.0f);
    for (const SceneLight& light : l.lights) CHECK(light.fogIntensity == 1.0f);
    world.get<PointLight>(point)->fogIntensity = 0.25f;
    world.get<SpotLight>(spot)->fogIntensity = 0.25f;
    world.get<AreaLight>(area)->fogIntensity = 0.25f;
    world.get<DirectionalLight>(second)->fogIntensity = 0.25f;
    world.get<DirectionalLight>(sun)->fogIntensity = 0.0f;
    collectLighting(world, l, nullptr);
    CHECK(l.sunFogIntensity == 0.0f);
    for (SceneLight light : l.lights) {
        CHECK(light.fogIntensity == 0.25f);
        for (const float strength : {0.0f, 0.25f, 1.0f, 40.0f}) {
            light.fogIntensity = strength;
            const float type = packLight(light).colorType[3], part = type - std::floor(type);
            CHECK(static_cast<int>(type) == static_cast<int>(light.type) && std::abs(part / (1.0f - part) - strength) <= 1e-3f * strength);
        }
    }
}

void testLensLight(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("light shafts and lens flares\n");
    constexpr uint64_t kDot = 0x1e45'0001ull, kOwnLook = 0x1e45'0002ull;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id != kDot) return false;
        out.width = out.height = 32;
        out.srgb = false;
        out.mips.assign(1, {});
        for (int i = 0; i < 32 * 32; ++i) out.mips[0].insert(out.mips[0].end(), {0, 255, 0, 255});
        generateMips(out);
        return true;
    };
    scene.setAssetLoader(loader);
    const uint32_t W = 960, H = 540;
    const QualityLevel before = scene.quality();
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    ShadowSettings shadows;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);

    // trunks under a low sun (a box stands on its position)
    SceneView view;
    view.cameraPosition = {0, 1.7f, 0};
    view.view = lookAt(view.cameraPosition, {0, 4.0f, -20}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 500.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    const Vec3 sun = normalize(Vec3{-6.0f, 7.0f, -20.0f});
    view.lighting.sunDirection = sun;
    view.environment.exposure.mode = static_cast<int32_t>(ExposureMode::Fixed);
    view.environment.exposure.fixedEV = 14.5f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Physical);
    std::vector<DrawItem> items{box({0, -1, -50}, {200, 1, 200}, 0.35f, 0.4f, 0.25f)};
    for (int i = 0; i < 40; ++i) {
        const float x = static_cast<float>((i * 37) % 41) - 20.0f, z = -8.0f - static_cast<float>((i * 23) % 40);
        items.push_back(box({x + (x > -5.5f && x < -1.0f ? 5.0f : 0.0f), 0, z}, {0.5f, 14, 0.5f}, 0.3f, 0.25f, 0.2f));
        if (z * 1.1f < -22.0f && std::abs(x * 1.3f + 10.0f) < 6.0f) continue;  // (the sun looks through there)
        items.push_back(box({x * 1.3f, 12, z * 1.1f}, {5, 3, 5}, 0.15f, 0.3f, 0.1f));
    }
    for (size_t i = 0; i < items.size(); ++i) items[i].entity = static_cast<uint32_t>(i + 1);
    std::vector<DrawItem> drawn = items;
    float sunU = 0, sunV = 0, depth = 0;
    CHECK(projectToScreen(view.projection * view.view, view.cameraPosition + sun * 100.0f, sunU, sunV, depth));

    std::vector<std::string> passes;
    const auto picture = [&](const char* name = nullptr, int frames = 2) {
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < frames; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, drawn); });
        passes.clear();
        for (const RGPassInfo& p : scene.graph().currentFrame().back().passes)
            if (!p.culled) passes.push_back(p.name);
        Image image = readback(app.device(), scene.colorImage(), W, H);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        if (name) image.writePpm(outPrefix + "_lens_" + name + ".ppm");
        return image;
    };
    const auto has = [&](const char* pass) { return std::find(passes.begin(), passes.end(), pass) != passes.end(); };
    // how much brighter a picture is on average (of 255), and how many pixels are darker
    const auto added = [](const Image& a, const Image& b, size_t* darker = nullptr) {
        double sum = 0;
        size_t less = 0;
        for (size_t i = 0; i < a.rgba.size(); ++i) {
            if (i % 4 == 3) continue;
            const int d = int{b.rgba[i]} - int{a.rgba[i]};
            sum += d;
            less += d < -2;
        }
        if (darker) *darker = less;
        return sum / (static_cast<double>(a.rgba.size()) * 0.75);
    };
    LightShaftsSettings& shafts = view.environment.lightShafts;
    LensFlareSettings& flare = view.environment.lensFlare;
    size_t darker = 0;
    const DrawItem board = box(view.cameraPosition + sun * 12.0f - Vec3{0, 2, 0}, {4, 4, 0.2f}, 0.2f, 0.2f, 0.2f);

    // ---- off by default
    const Image plain = picture("plain");
    CHECK(!has("Light Shafts") && !has("Lens Flares"));
    // ---- shafts
    shafts.intensity = 1.0f;
    const Image rays = picture("shafts");
    std::printf("  shafts: %.2f brighter\n", added(plain, rays, &darker));
    CHECK(has("Light Shafts") && added(plain, rays) > 1.0 && darker == 0);
    {
        // volumetric fog has its own: never both. Without its volume (weak cards) these stay
        view.environment.fog.enabled = 1;
        view.environment.fog.volumetric = 1;
        (void)picture();
        CHECK(!has("Light Shafts"));
        quality.volumetricFog = false;
        scene.setQuality(quality);
        (void)picture();
        CHECK(has("Light Shafts"));
        quality.volumetricFog = true;
        scene.setQuality(quality);
        view.environment.fog.enabled = 0;
        // the whole sky is covered: no light
        drawn.push_back(box(view.cameraPosition + Vec3{0, -20, -5}, {40, 40, 0.1f}, 0.2f, 0.2f, 0.2f));
        shafts.intensity = 0.0f;
        const Image wall = picture();
        shafts.intensity = 1.0f;
        int most = 0;
        differingPixels(wall, picture(), most);
        CHECK(most <= 1);
        drawn = items;
        // the sun behind the camera, the camera's effects off
        view.lighting.sunDirection = sun * -1.0f;
        (void)picture();
        CHECK(!has("Light Shafts"));
        view.lighting.sunDirection = sun;
        quality.postProcessing = false;
        scene.setQuality(quality);
        flare.intensity = 1.0f;
        (void)picture();
        CHECK(!has("Light Shafts") && !has("Lens Flares"));
        flare.intensity = 0.0f;
        quality.postProcessing = true;
        scene.setQuality(quality);
    }
    shafts.intensity = 0.0f;
    // ---- the sun's flare
    flare.intensity = 1.0f;
    const Image flared = picture("flare");
    std::printf("  flare: %.2f brighter\n", added(plain, flared, &darker));
    CHECK(has("Lens Flares") && added(plain, flared) > 0.3 && darker == 0);
    {
        // behind a board: the same picture as without
        drawn.push_back(board);
        const Image hidden = picture("flare_hidden");
        flare.intensity = 0.0f;
        const Image without = picture();
        flare.intensity = 1.0f;
        int most = 0;
        differingPixels(without, hidden, most);
        std::printf("  behind a board: at most %d different\n", most);
        CHECK(most <= 1);  // (one step of 255: WebGPU rounds the sum in the half floats differently)
        // its edge across the sun: weaker, not gone
        drawn.back().instance.position[0] -= 2.0f;
        flare.intensity = 0.0f;
        const Image edge = picture();
        flare.intensity = 1.0f;
        const double part = added(edge, picture()) / added(plain, flared);
        std::printf("  half behind it: %.2f of the flare\n", part);
        CHECK(part > 0.2 && part < 0.9);
        drawn = items;
    }
    // ---- the engine's looks
    for (size_t i = 1; i < lensFlarePresets().size(); ++i) {
        const LensFlarePreset& preset = lensFlarePresets()[i];
        AssetManager::instance().put(kOwnLook + 1 + i, std::make_shared<LensFlareLook>(preset.look));
        flare.look = kOwnLook + 1 + i;
        CHECK(added(plain, picture(preset.id)) > 0.3);
        flare.look = 0;
    }
    // ---- a look of the game's own: one green square opposite the sun, which only it draws
    {
        LensFlareLook look;
        LensFlareElement e;
        e.shape = static_cast<int32_t>(LensFlareShape::Texture);
        e.texture = kDot;
        e.position = 2.0f;
        e.size = 0.05f;
        e.intensity = 1.0f;
        look.elements = {e};
        AssetManager::instance().put(kOwnLook, std::make_shared<LensFlareLook>(look));
        flare.look = kOwnLook;
        const Image own = picture("own", 3);
        const int x = static_cast<int>((1.0f - sunU) * static_cast<float>(W)), y = static_cast<int>((1.0f - sunV) * static_cast<float>(H));
        const std::array<float, 3> was = plain.color(x, y), is = own.color(x, y), beside = own.color(x + 40, y), besideWas = plain.color(x + 40, y);
        std::printf("  own look at %d %d: %.2f %.2f %.2f, was %.2f %.2f %.2f\n", x, y, is[0], is[1], is[2], was[0], was[1], was[2]);
        CHECK(is[1] > was[1] + 0.1f && std::abs(beside[1] - besideWas[1]) < 0.02f);
        // the same from a component on the sun, with the effect set to lights that have one
        flare.look = 0;
        flare.lights = 1;
        (void)picture();
        CHECK(!has("Lens Flares"));
        view.lighting.sunFlare = {true, 1.0f, 0.1f, kOwnLook};
        int most = 0;
        differingPixels(own, picture(nullptr, 3), most);
        CHECK(most == 0);
        view.lighting.sunFlare.intensity = 0.0f;  // a light that shows none
        flare.lights = 0;
        (void)picture();
        CHECK(!has("Lens Flares"));
        view.lighting.sunFlare = {};
    }
    // ---- temporal anti-aliasing: nothing adds up from frame to frame
    {
        quality.antiAliasing = AntiAliasing::TAA;
        scene.setQuality(quality);
        shafts.intensity = 1.0f;
        const Image few = picture(nullptr, 4), many = picture("taa", 16);
        std::printf("  4 and 16 frames: %.3f\n", added(few, many));
        CHECK(std::abs(added(few, many)) < 0.3);
        shafts.intensity = 0.0f;
        quality.antiAliasing = AntiAliasing::None;
        scene.setQuality(quality);
    }
    // ---- lamps at night: in front of a wall, behind it, more of them than wanted
    {
        view.lighting.sunIntensity = 0;
        view.environment.sky.type = static_cast<int32_t>(SkyType::None);
        view.lighting.ambientIntensity = 0;
        view.environment.exposure.fixedEV = 1.0f;
        SceneLight lamp;
        lamp.id = 1;
        lamp.position = {-3, 5, -10};
        lamp.intensity = 5000.0f;
        lamp.range = 20.0f;
        view.lighting.lights = {lamp};
        flare.intensity = 0.0f;
        const Image night = picture();
        flare.intensity = 1.0f;
        const Image lit = picture("lamp");
        std::printf("  a lamp: %.2f brighter\n", added(night, lit, &darker));
        CHECK(has("Lens Flares") && added(night, lit) > 0.1 && darker == 0);
        drawn.push_back(box({-3, 3.5f, -9}, {3, 3, 0.2f}, 0.2f, 0.2f, 0.2f));
        flare.intensity = 0.0f;
        const Image wall = picture();
        flare.intensity = 1.0f;
        int most = 0;
        differingPixels(wall, picture(), most);
        CHECK(most <= 1);
        drawn = items;
        // a hundred lamps, one flare: the brightest one's
        for (int i = 0; i < 100; ++i) {
            SceneLight l = lamp;
            l.id = static_cast<uint64_t>(i + 2);
            l.position = {static_cast<float>(i % 10) * 2.0f - 9.0f, 4.0f + static_cast<float>(i / 10) * 0.4f, -30.0f};
            view.lighting.lights.push_back(l);
        }
        const Image all = picture("lamps");
        flare.maxLights = 1;
        const Image one = picture();
        CHECK(added(one, all) > 0.0);
        flare.maxLights = 0;
        (void)picture();
        CHECK(!has("Lens Flares"));
        flare.maxLights = 16;
    }
    scene.setShadowSettings(shadowsBefore);
    scene.setQuality(before);
}

// Through a world: a volume turns flares on, a LensFlare component on the lamp, two cameras that share the screen (one sees the
// lamp, one looks away) and a camera that draws into a render texture.
void testLensCameras(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("lens flares: split screen and render textures\n");
    ComponentRegistry reg;
    registerBuiltins(reg);
    registerNetComponents(reg);
    registerRenderComponents(reg);
    reg.finalize();
    World world(reg);
    constexpr uint64_t kMonitor = 0x1e45'0003ull, kProfile = 0x1e45'0004ull;
    const uint32_t W = 640, H = 240, S = 200;
    scene.defineRenderTexture(kMonitor, S, S);
    VolumeProfile profile;
    std::vector<std::string> warnings;
    profile.read(nlohmann::json::parse(R"({"version": 1, "effects": {"exposure": {"mode": "Fixed", "fixedEV": 1.0},
        "lensFlare": {"intensity": 1.0, "lights": "With Component"}}})"), &warnings);
    CHECK(warnings.empty() && profile.overrides.size() == 4);
    VolumeProfileCache::instance().put(kProfile, profile);
    world.add<Volume>(world.create())->profile = kProfile;
    const EntityId lamp = world.create();
    world.add<Transform>(lamp)->position = {0, 2, -5};
    world.add<PointLight>(lamp)->intensity = 5000.0f;
    const auto camera = [&](float x, float yaw, uint64_t texture) {
        const EntityId e = world.create();
        Transform* t = world.add<Transform>(e);
        t->position = {0, 1, 0};
        t->rotation = quatFromYawPitchRoll(yaw, 0.0f, 0.0f);
        Camera* c = world.add<Camera>(e);
        c->viewportX = x;
        c->viewportWidth = texture ? 1.0f : 0.5f;
        c->targetTexture = texture;
    };
    camera(0.0f, 0.0f, 0);
    camera(0.5f, 3.14159f, 0);
    camera(0.0f, 0.0f, kMonitor);
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    ClientFrame frame;
    frame.configure({&scene, nullptr, "render_tests", false});
    const auto draw = [&](Image& monitor) {
        for (int f = 0; f < 3; ++f) {
            frame.begin();
            ClientFrame::GameViewInput in;
            in.world = &world;
            in.aspect = static_cast<float>(W) / static_cast<float>(H);
            CHECK(frame.prepareGameView(in));
            app.device().immediate([&](rhi::CommandList& cmd) { frame.renderGameView(cmd, 0); });
        }
        monitor = readback(app.device(), scene.textureImage(kMonitor), S, S);
        return readback(app.device(), scene.colorImage(), W, H);
    };
    const auto added = [](const Image& a, const Image& b, uint32_t x0, uint32_t x1) {
        double sum = 0;
        for (uint32_t y = 0; y < a.height; ++y)
            for (uint32_t x = x0; x < x1; ++x) sum += int{b.rgba[(y * a.width + x) * 4 + 1]} - int{a.rgba[(y * a.width + x) * 4 + 1]};
        return sum / (static_cast<double>(x1 - x0) * a.height);
    };
    Image monitorBefore, monitor;
    const Image before = draw(monitorBefore);  // no component: no flare
    world.add<LensFlare>(lamp);
    const Image after = draw(monitor);
    after.writePpm(outPrefix + "_lens_split.ppm");
    monitor.writePpm(outPrefix + "_lens_texture.ppm");
    const double left = added(before, after, 0, W / 2), right = added(before, after, W / 2, W), texture = added(monitorBefore, monitor, 0, S);
    std::printf("  brighter: %.2f where the lamp is seen, %.2f where it is not, %.2f in the render texture\n", left, right, texture);
    CHECK(left > 0.5 && std::abs(right) < 0.01 && texture > 0.5);
    world.get<LensFlare>(lamp)->intensity = 0.0f;
    CHECK(std::abs(added(before, draw(monitor), 0, W)) < 0.01);
    // the light's own switch: none, though the component wants one
    world.get<LensFlare>(lamp)->intensity = 1.0f;
    CHECK(added(before, draw(monitor), 0, W / 2) > 0.5);
    world.get<PointLight>(lamp)->lensFlare = 0;
    CHECK(std::abs(added(before, draw(monitor), 0, W)) < 0.01);
    app.device().waitIdle();
    frame.dropGameView();
    VolumeProfileCache::instance().invalidate(kProfile);
    scene.setTarget(0);
    scene.destroyTarget(output);
}
