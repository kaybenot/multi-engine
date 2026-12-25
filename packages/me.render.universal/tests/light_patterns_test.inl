// Patterns cast by lights (docs/design/light-patterns.md): pictures and light profiles of spot, point and directional lights,
// which way they are turned, and that both render paths and the fog show the same ones. Included by RenderTests.cpp, inside
// its anonymous namespace.

// A lamp measured in one plane: bright to 30 degrees, dark past 40.
const char* const kNarrowLamp =
    "IESNA:LM-63-2002\r\n[TEST] none\r\nTILT=NONE\r\n1 1000 1 5 1 1 2 0 0 0\r\n1 1 10\r\n0 30 40 90 180\r\n0\r\n500 500 0 0 0\r\n";
// One that shines to one side: four planes, all around.
const char* const kSideLamp =
    "IESNA91\nTILT=INCLUDE\n1\n2\n0 90\n1.0 0.5\n1 1000 1.0 3 5 1 1 0.1, 0.1, 0\n1 1 50\n0 90 180\n0 90 180 270 360\n"
    "100 100 100\n10 10 10\n10 10 10\n10 10 10\n100 100 100\n";

void testLightPatterns(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("patterns of lights\n");
    constexpr uint64_t kQuarters = 0x6c70'0001ull, kNarrow = 0x6c70'0002ull, kSide = 0x6c70'0003ull, kStripe = 0x6c70'0004ull, kMissing = 0x6c70'00ffull;
    constexpr uint64_t kMany = 0x6c70'1000ull;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id == kNarrow || id == kSide) {
            me::LightProfile p;
            if (!me::readLightProfile(id == kNarrow ? kNarrowLamp : kSideLamp, p)) return false;
            out = me::lightProfileTexture(p);
            generateMips(out);
            return true;
        }
        const bool one = id >= kMany && id < kMany + 64;
        if (id != kQuarters && id != kStripe && !one) return false;
        out.width = out.height = 64;
        out.srgb = false;
        out.mips.assign(1, {});
        for (int i = 0; i < 64 * 64; ++i) {
            const bool left = i % 64 < 32, top = i / 64 < 32;
            uint8_t c[3] = {};
            if (id == kStripe) c[0] = c[1] = c[2] = left ? 255 : 0;
            else if (one) c[(id - kMany) % 3] = 255;
            // red | green over blue | black
            else c[0] = top && left ? 255 : 0, c[1] = top && !left ? 255 : 0, c[2] = !top && left ? 255 : 0;
            for (const uint8_t v : c) out.mips[0].push_back(v);
            out.mips[0].push_back(255);
        }
        generateMips(out);
        return true;
    };
    scene.setAssetLoader(loader);

    const uint32_t W = 480, H = 480;
    SceneView view;
    // from above onto a floor: x to the right, -z up in the picture, 10 m across
    view.cameraPosition = {0, 12, 0};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 0, -1});
    view.fovY = 2.0f * std::atan(5.0f / 12.0f);
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, 1.0f, view.nearPlane, view.farPlane);
    view.drawGrid = false;
    const QualityLevel before = scene.quality();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    scene.setQuality(quality);
    for (float* c : {view.lighting.ambientSky, view.lighting.ambientEquator, view.lighting.ambientGround}) c[0] = c[1] = c[2] = 0.0f;
    view.lighting.ambientIntensity = 0;
    view.lighting.sunIntensity = 0;
    DrawItem ground = box({0, -1, 0}, {40, 1, 40}, 1, 1, 1);
    ground.entity = 1;
    const std::vector<DrawItem> items{ground};

    // (a browser's 16 textures: the lighting pass of the deferred path brings 5 of its own, decals and patterns give way there, me_tier.slang)
    const bool deferredHasPatterns = app.device().caps().backend != rhi::Backend::WebGPU;
    const auto picture = [&](const char* name = nullptr, RenderPath path = RenderPath::ClusteredForward) {
        scene.setRenderPath(path);
        const SceneRenderer::TargetHandle target = scene.createTarget();
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        Image image = readback(app.device(), scene.colorImage(), W, H);
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(target);
        scene.setRenderPath(RenderPath::ClusteredForward);
        if (name) image.writePpm(outPrefix + "_patterns_" + name + ".ppm");
        return image;
    };
    using Color = std::array<int, 3>;
    const auto at = [&](const Image& p, float x, float z) {  // of the floor, in meters
        const auto px = static_cast<size_t>((x / 10.0f + 0.5f) * static_cast<float>(W)), py = static_cast<size_t>((z / 10.0f + 0.5f) * static_cast<float>(H));
        const uint8_t* c = &p.rgba[(py * W + px) * 4];
        return Color{c[0], c[1], c[2]};
    };
    const auto say = [](const char* what, std::initializer_list<Color> colors) {
        std::printf("  %s:", what);
        for (const Color& c : colors) std::printf(" (%d %d %d)", c[0], c[1], c[2]);
        std::printf("\n");
    };
    const auto isOnly = [](const Color& c, size_t channel) {  // (tone mapping lets a little of a strong color into the others)
        return c[channel] > 60 && c[(channel + 1) % 3] < c[channel] / 2 && c[(channel + 2) % 3] < c[channel] / 2;
    };
    const auto dark = [](const Color& c) { return c[0] < 12 && c[1] < 12 && c[2] < 12; };
    const auto lit = [](const Color& c) { return c[0] > 60 && c[1] > 60 && c[2] > 60; };

    SceneLight lamp;  // over the floor, down
    lamp.id = 7;
    lamp.type = LightType::Spot;
    lamp.position = {0, 5, 0};
    lamp.direction = {0, -1, 0};
    lamp.right = {1, 0, 0};
    lamp.up = {0, 0, -1};
    lamp.range = 30.0f;
    lamp.innerAngle = 0.7f;
    lamp.outerAngle = 0.75f;  // 4.7 m around the middle of the floor
    lamp.intensity = 4.0e6f;

    // ---- a picture: upright as the lamp is, sharp, in color
    lamp.cookie = kQuarters;
    view.lighting.lights = {lamp};
    const Image spot = picture("spot");
    say("a picture in front of a spot light", {at(spot, -1.5f, -1.5f), at(spot, 1.5f, -1.5f), at(spot, -1.5f, 1.5f), at(spot, 1.5f, 1.5f)});
    CHECK(isOnly(at(spot, -1.5f, -1.5f), 0) && isOnly(at(spot, 1.5f, -1.5f), 1) && isOnly(at(spot, -1.5f, 1.5f), 2) && dark(at(spot, 1.5f, 1.5f)));
    CHECK(isOnly(at(spot, -0.15f, -0.15f), 0) && isOnly(at(spot, 0.15f, -0.15f), 1));  // the edge between them: within 0.15 m
    {
        SceneLight turned = lamp;
        turned.right = {0, 0, -1};
        turned.up = {-1, 0, 0};
        view.lighting.lights = {turned};
        const Image p = picture();
        CHECK(isOnly(at(p, -1.5f, 1.5f), 0) && isOnly(at(p, -1.5f, -1.5f), 1) && isOnly(at(p, 1.5f, 1.5f), 2) && dark(at(p, 1.5f, -1.5f)));
        view.lighting.lights = {lamp};
    }
    if (deferredHasPatterns) {
        const Image deferred = picture(nullptr, RenderPath::Deferred);
        int most = 0;
        const uint32_t off = differingPixels(spot, deferred, most);
        std::printf("  deferred: %u pixels differ, by at most %d\n", off, most);
        CHECK(most <= 3 || off < W * H / 500);
    }
    // ---- none, one that is missing: the plain lamp; coarser ones
    {
        view.lighting.lights[0].cookie = 0;
        const Image plain = picture();
        CHECK(lit(at(plain, 1.5f, 1.5f)) && lit(at(plain, -1.5f, -1.5f)));
        int most = 0;
        view.lighting.lights[0].cookie = kMissing;
        CHECK(differingPixels(plain, picture(), most) == 0);
        view.lighting.lights[0].cookie = kQuarters;
        quality.decalResolution = 64;
        scene.setQuality(quality);
        const Image coarse = picture();
        CHECK(isOnly(at(coarse, -1.5f, -1.5f), 0) && dark(at(coarse, 1.5f, 1.5f)));
        quality.decalResolution = 512;
        scene.setQuality(quality);
    }
    // ---- a light profile: around the axis of a spot light, down from a point light
    {
        view.lighting.lights[0].cookie = kNarrow;
        const Image down = picture("spot_profile");
        SceneLight point = lamp;
        point.type = LightType::Point;
        point.direction = {0, 0, -1};
        point.up = {0, 1, 0};
        point.cookie = kNarrow;
        point.intensity = 3.0e7f;
        view.lighting.lights = {point};
        const Image bulb = picture("point_profile");
        say("a lamp that is bright to 30 degrees (2.9 m), dark past 40 (4.2 m), at 0, 2.3 and 4.4 m; spot", {at(down, 0, 0), at(down, 2.3f, 0), at(down, 0, -4.4f)});
        say("point", {at(bulb, 0, 0), at(bulb, 2.3f, 0), at(bulb, 0, -4.4f)});
        for (const Image* p : {&down, &bulb})
            for (const auto& [x, z] : {std::pair{1.0f, 0.0f}, {0.0f, 1.0f}, {-1.0f, 0.0f}, {0.0f, -1.0f}})
                CHECK(lit(at(*p, x * 2.3f, z * 2.3f)) && dark(at(*p, x * 4.4f, z * 4.4f)));
        // one that shines to its front side (0 degrees: the entity's forward, -z)
        view.lighting.lights[0].cookie = kSide;
        const Image side = picture("point_side");
        const Color front = at(side, 0, -2), back = at(side, 0, 2), left = at(side, -2, 0), right = at(side, 2, 0);
        say("a lamp that shines to the front: front, back, left, right", {front, back, left, right});
        CHECK(front[1] > back[1] * 1.8 && std::abs(left[1] - right[1]) <= 3 && left[1] < front[1] / 1.8);
        // a picture around a point light: its lower half reaches the floor. In front of the lamp is its middle.
        view.lighting.lights[0].cookie = kQuarters;
        const Image around = picture();
        CHECK(isOnly(at(around, -2, -2), 2) && dark(at(around, 2, -2)));
    }
    // ---- a render texture: what a camera draws into it, as it changes
    {
        constexpr uint64_t kScreen = 0x6c70'0005ull;
        scene.defineRenderTexture(kScreen, W, H);
        for (const uint64_t shown : {kMany, kMany + 1}) {
            view.lighting.lights = {lamp};
            view.lighting.lights[0].cookie = shown;
            view.lighting.lights[0].intensity = 4.0e7f;
            app.device().immediate([&](rhi::CommandList& cmd) {
                scene.ensureTarget(W, H);
                scene.render(cmd, 0, view, items);
                scene.copyToRenderTexture(cmd, kScreen);
            });
            view.lighting.lights[0].cookie = kScreen;
            const Image projected = picture();
            CHECK(isOnly(at(projected, 0, 0), static_cast<size_t>(shown - kMany)));
        }
    }
    // ---- directional: the second one and the main one, repeating, from the entity's place
    {
        SceneLight sun;
        sun.id = 9;
        sun.type = LightType::Directional;
        sun.direction = {0, -1, 0};
        sun.position = {0.5f, 0, 0};
        sun.right = {1, 0, 0};
        sun.up = {0, 0, -1};
        sun.cookie = kStripe;
        sun.cookieSize = 4.0f;  // lit over the left half of every 4 m, whose middle is at x = 0.5
        sun.intensity = 60000.0f;
        view.lighting.lights = {sun};
        const Image second = picture("directional");
        view.lighting.lights.clear();
        view.lighting.sunDirection = {0, 1, 0};
        view.lighting.sunIntensity = 60000.0f;
        for (float& c : view.lighting.sunColor) c = 1.0f;
        view.lighting.sunCookie = kStripe;
        view.lighting.sunCookieSize = 4.0f;
        view.lighting.sunPosition = {0.5f, 0, 0};
        view.lighting.sunRight = {1, 0, 0};
        view.lighting.sunUp = {0, 0, -1};
        const Image main = picture("sun");
        const Image mainDeferred = picture(nullptr, deferredHasPatterns ? RenderPath::Deferred : RenderPath::ClusteredForward);
        // an entity a long way off (a whole number of patterns): the same picture
        view.lighting.sunPosition = WorldPosition::at(0.5 + 4.0 * 250000.0, 0, 0);
        const Image far = picture();
        say("stripes of the sun, dark and lit by turns", {at(main, -4.5f, 0), at(main, -2.5f, 0), at(main, -0.5f, 0), at(main, 1.5f, 0), at(main, 3.5f, 0)});
        for (const Image* p : {&second, &main, &mainDeferred, &far}) {
            for (const float x : {-4.5f, -0.5f, 3.5f}) CHECK(lit(at(*p, x, 1)));
            for (const float x : {-2.5f, 1.5f}) CHECK(dark(at(*p, x, 1)));
        }
        // a light profile has no place on the sun: ignored
        view.lighting.sunCookie = kNarrow;
        const Image ignored = picture();
        CHECK(lit(at(ignored, 1.5f, 1)) && lit(at(ignored, -0.5f, 1)));
        view.lighting.sunIntensity = 0;
        view.lighting.sunCookie = 0;
    }
    // ---- more lights than the array starts with: it grows, everyone keeps their own
    {
        view.lighting.lights.clear();
        for (int i = 0; i < 25; ++i) {
            SceneLight l = lamp;
            l.id = static_cast<uint64_t>(100 + i);
            l.position = {static_cast<float>(i % 5 - 2) * 2.0f, 2, static_cast<float>(i / 5 - 2) * 2.0f};
            l.innerAngle = 0.35f;
            l.outerAngle = 0.4f;
            l.intensity = 4.0e5f;
            l.cookie = kMany + static_cast<uint64_t>(i);
            view.lighting.lights.push_back(l);
        }
        const Image many = picture("many");
        for (int i = 0; i < 25; ++i) CHECK(isOnly(at(many, static_cast<float>(i % 5 - 2) * 2.0f, static_cast<float>(i / 5 - 2) * 2.0f), static_cast<size_t>(i % 3)));
    }
    // ---- fog shows the beam in the picture's colors
    {
        view.lighting.lights = {lamp};
        view.lighting.lights[0].intensity = 4.0e7f;
        FogSettings& fog = view.environment.fog;
        fog.enabled = 1;
        fog.volumetric = 1;
        quality.volumetricFog = 2;
        scene.setQuality(quality);
        view.cameraPosition = {0, 3, 9};
        view.view = lookAt(view.cameraPosition, {0, 3, 0}, {0, 1, 0});
        const Image beam = picture("fog");
        Color left{}, right{};
        for (int y = 150; y < 250; ++y)
            for (int x = 0; x < 40; ++x)
                for (size_t c = 0; c < 3; ++c) {
                    left[c] += beam.rgba[(static_cast<size_t>(y) * W + static_cast<size_t>(195 + x)) * 4 + c];
                    right[c] += beam.rgba[(static_cast<size_t>(y) * W + static_cast<size_t>(245 + x)) * 4 + c];
                }
        for (Color* c : {&left, &right})
            for (int& v : *c) v /= 4000;
        say("the beam in fog, left and right", {left, right});
        CHECK(left[0] > left[1] + 2 && left[2] > left[1] + 5 && right[1] > right[0] + 2 && right[1] > right[2] + 2);
        view.environment.fog = {};
    }
    scene.setQuality(before);
    scene.setAssetLoader({});
}
