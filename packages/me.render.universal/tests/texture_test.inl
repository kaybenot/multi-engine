// Compressed and HDR textures on the GPU (docs/design/texture-compression.md): included by RenderTests.cpp.

// 96 x 64 (every block is whole) or 90 x 62: gradients with edges.
TextureData testPicture(uint32_t w, uint32_t h, uint32_t seed) {
    TextureData t;
    t.width = w;
    t.height = h;
    t.mips.emplace_back();
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const bool on = (x / 16 + y / 16 + seed) % 2 == 0;
            for (uint32_t c : {40 + x * 2, 200 - y * 2, on ? 180u : 60u, 255u}) t.mips[0].push_back(static_cast<uint8_t>(std::min(c, 255u)));
        }
    return t;
}

// The same values as linear half floats.
TextureData asHalf(const TextureData& t) {
    TextureData out = t;
    out.format = TextureFormat::RGBA16F;
    out.srgb = false;
    out.mips[0].resize(t.mips[0].size() * 2);
    for (size_t i = 0; i < t.mips[0].size(); ++i) {
        float v = static_cast<float>(t.mips[0][i]) / 255.0f;
        if (i % 4 != 3) v = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        const uint16_t h = floatToHalf(v);
        std::memcpy(&out.mips[0][i * 2], &h, 2);
    }
    return out;
}

// Every format a texture file can have shows the picture it was made from, on a material; an HDR panorama lights the scene with
// all of its brightness, also when most of it comes from a few texels.
void testTextureFormats(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("texture formats\n");
    rhi::Device& device = app.device();
    std::printf("  compressed textures: %s\n", !device.caps().textureCompressionBC ? "no" : device.caps().compressedSizesInBlocks ? "sides in multiples of 4" : "yes");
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
    const ShaderHandle sh = scene.createShader(compileGraph(device.caps(), g, "texture_formats"), &error);
    CHECK(sh != 0);
    if (!sh) return;

    struct Case {
        TextureFormat format;
        uint32_t width, height;
    };
    const Case cases[] = {{TextureFormat::BC1, 96, 64},  {TextureFormat::BC7, 96, 64},     {TextureFormat::BC7, 90, 62},
                          {TextureFormat::BC6H, 96, 64}, {TextureFormat::RGB9E5, 96, 64}, {TextureFormat::RGBA16F, 96, 64}};
    constexpr uint64_t kFirst = 0x7465'7874'2000ull, kSky = kFirst + 100;
    bool plain = true;
    TextureData sky;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id == kSky) {
            out = sky;
            return true;
        }
        if (id < kFirst || id >= kFirst + std::size(cases)) return false;
        const Case& c = cases[id - kFirst];
        out = testPicture(c.width, c.height, static_cast<uint32_t>(id - kFirst));
        if (plain) {
            generateMips(out);
            return true;
        }
        if (isHdr(c.format)) out = asHalf(out);
        generateMips(out);
        if (c.format == TextureFormat::RGB9E5) return packHdr(out);
        return c.format == TextureFormat::RGBA16F || compressTexture(out, c.format);
    };
    scene.setAssetLoader(loader);

    const uint32_t W = 384, H = 216;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    SceneView view;
    view.cameraPosition = {0, 0.5f, 5};
    view.view = lookAt(view.cameraPosition, {0, 0.5f, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane = 0.1f, view.farPlane = 100.0f);
    view.drawGrid = false;
    std::vector<DrawItem> items;
    std::vector<MaterialHandle> materials;
    for (size_t i = 0; i < std::size(cases); ++i) {
        MaterialFile file;
        file.textures["_Texture"] = kFirst + i;
        materials.push_back(scene.createMaterial(sh, file));
        items.push_back(box({(static_cast<float>(i % 3) - 1.0f) * 2.2f, i < 3 ? 0.6f : -1.5f, 0}, {2.0f, 1.8f, 0.1f}, 1, 1, 1));
        items.back().material = materials.back();
    }
    auto frame = [&] {
        for (int i = 0; i < 3; ++i) device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(device, scene.colorImage(), W, H);
    };
    const Image original = frame();
    plain = false;
    for (size_t i = 0; i < std::size(cases); ++i) scene.invalidateAsset(kFirst + i);
    for (size_t i = 0; i < materials.size(); ++i) {
        MaterialFile file;
        file.textures["_Texture"] = kFirst + i;
        scene.updateMaterial(materials[i], file);
    }
    const Image stored = frame();
    original.writePpm(outPrefix + "_textures_plain.ppm");
    stored.writePpm(outPrefix + "_textures_stored.ppm");
    for (size_t i = 0; i < std::size(cases); ++i) {
        double sum = 0.0, spread = 0.0;
        const uint32_t x0 = static_cast<uint32_t>(i % 3) * 128, y0 = i < 3 ? 0 : 108;
        uint8_t low = 255, high = 0;
        for (uint32_t y = y0 + 20; y < y0 + 88; ++y)
            for (uint32_t x = x0 + 20; x < x0 + 108; ++x)
                for (size_t c = 0; c < 3; ++c) {
                    const size_t at = (size_t{y} * W + x) * 4 + c;
                    sum += std::abs(double(original.rgba[at]) - stored.rgba[at]);
                    low = std::min(low, original.rgba[at]);
                    high = std::max(high, original.rgba[at]);
                }
        sum /= 68.0 * 88.0 * 3.0;
        spread = high - low;
        std::printf("  %s %ux%u: %.2f of 255 from the original\n", textureFormatName(cases[i].format), cases[i].width, cases[i].height, sum);
        CHECK(sum < 3.0);
        CHECK(spread > 60.0);  // (the picture is there)
    }
    for (MaterialHandle m : materials) scene.destroyMaterial(m);

    // layers and cubes: made for lightmaps and reflection probes, never for materials
    for (const bool cube : {false, true}) {
        TextureData t = asHalf(testPicture(32, 32, 0));
        t.cube = cube;
        t.layers = cube ? 6 : 3;
        const std::vector<uint8_t> one = t.mips[0];
        for (uint32_t l = 1; l < t.layers; ++l) t.mips[0].insert(t.mips[0].end(), one.begin(), one.end());
        generateMips(t);
        CHECK(compressTexture(t, TextureFormat::BC6H));
        const rhi::Texture texture = createTexture(device, t, cube ? "Test cube" : "Test layers");
        CHECK(static_cast<bool>(texture));
        rhi::ViewDesc vd;
        vd.type = cube ? rhi::ViewType::Cube : rhi::ViewType::Tex2DArray;
        const rhi::TextureView v = device.createView(texture, vd);
        CHECK(static_cast<bool>(v));
        device.destroyView(v);
        device.destroyTexture(texture);
        t.mips.back().pop_back();
        CHECK(!createTexture(device, t, "Broken on purpose"));
    }

    // ---- a panorama of brightness 1 with a sun of 9 x 9 texels, 45 degrees up: a white floor in its light
    items = {box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.5f, 0.5f, 0.5f)};
    view.cameraPosition = {0, 3, 0};
    view.view = lookAt(view.cameraPosition, {0, 0, -0.01f}, {0, 0, -1});
    view.lighting.sunIntensity = 0.0f;
    view.environment.sky.type = static_cast<int32_t>(SkyType::Cubemap);
    view.environment.sky.ambientFromSky = 1;
    view.environment.cubemapSky.texture = kSky;
    view.environment.cubemapSky.intensity = 15000.0f;
    constexpr float kSun = 3000.0f;  // (x the intensity: below what the sky's cube can hold, 6e7 nits)
    auto floorLight = [&](float sun, uint32_t sunX, TextureFormat format) {
        sky = TextureData{};
        sky.width = 1024;
        sky.height = 512;
        sky.format = TextureFormat::RGBA16F;
        sky.srgb = false;
        sky.mips.emplace_back(size_t{1024} * 512 * 8);
        const uint16_t one = floatToHalf(1.0f), bright = floatToHalf(sun);
        for (size_t i = 0; i < sky.mips[0].size(); i += 2) std::memcpy(&sky.mips[0][i], &one, 2);
        for (size_t y = 124; y < 133; ++y)
            for (size_t x = sunX; x < sunX + 9; ++x)
                for (size_t c = 0; c < 3; ++c) std::memcpy(&sky.mips[0][(y * 1024 + x) * 8 + c * 2], &bright, 2);
        generateMips(sky);
        if (format == TextureFormat::RGB9E5) packHdr(sky);
        else CHECK(compressTexture(sky, format));
        scene.invalidateAsset(kSky);
        for (int i = 0; i < 8; ++i) device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        const float v = readback(device, scene.colorImage(), W, H).luminance(static_cast<int>(W) / 2, static_cast<int>(H) / 2);
        return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    const float none = floorLight(1.0f, 400, TextureFormat::BC6H), sun = floorLight(kSun, 400, TextureFormat::BC6H);
    // irradiance: pi from the even sky, the sun's texels x their solid angle x the cosine
    const float texel = 2.0f * 3.14159265f / 1024.0f;
    const float expected = 1.0f + kSun * 81.0f * texel * texel * 0.7071f * 0.7071f / 3.14159265f;
    std::printf("  a sky of 1: floor %.3f; with a sun of %.0f in 81 texels: %.3f, x %.3f (irradiance: x %.3f)\n", none, kSun, sun, sun / none, expected);
    CHECK(none > 0.02f && sun < 0.95f);
    CHECK(std::abs(sun / none / expected - 1.0f) < 0.12f);
    float least = sun, most = sun;
    for (uint32_t x : {401u, 403u, 406u}) {  // wherever its texels lie
        const float v = floorLight(kSun, x, TextureFormat::BC6H);
        least = std::min(least, v);
        most = std::max(most, v);
    }
    const float unpacked = floorLight(kSun, 400, TextureFormat::RGB9E5);
    std::printf("  the sun a few texels on: %.3f to %.3f; uncompressed %.3f\n", least, most, unpacked);
    CHECK(most / least < 1.06f);
    CHECK(std::abs(unpacked / sun - 1.0f) < 0.03f);

    device.waitIdle();
    scene.setAssetLoader({});
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.destroyShader(sh);
}
