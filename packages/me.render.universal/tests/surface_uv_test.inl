// The CPU's answer to "which part of the texture is here" (MaterialSystem::surfaceUv) against the picture: a texture whose
// colors are its UVs on a turned plane, through materials that move the UVs. Included inside an anonymous namespace after
// compile_graph.inl.
void testSurfaceUv(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("UVs of materials on the CPU\n");
    using namespace me::shadergraph;
    constexpr uint64_t kTexture = 0x7576'0001ull, kOther = 0x7576'0002ull;
    constexpr uint32_t kTexels = 32;
    AssetLoader loader;
    loader.texture = [&](uint64_t id, TextureData& out) {
        if (id != kTexture && id != kOther) return false;
        out.width = out.height = kTexels;
        out.mips.assign(1, std::vector<uint8_t>(kTexels * kTexels * 4, id == kTexture ? 255 : 188));  // (188: half in linear light)
        for (uint32_t i = 0; id == kTexture && i < kTexels * kTexels; ++i) {
            out.mips[0][i * 4] = static_cast<uint8_t>(i % kTexels * 6 + 2);
            out.mips[0][i * 4 + 1] = static_cast<uint8_t>(i / kTexels * 6 + 2);
            out.mips[0][i * 4 + 2] = 128;
        }
        return true;
    };
    scene.setAssetLoader(loader);

    struct Case {
        const char* name;
        MaterialModel model = MaterialModel::Unlit;
        int wrap = 0;  // SamplerWrap
        std::function<void(Graph&, NodeId sample)> build;  // what feeds the sample's UV
        bool values = false;     // with the entity's own _Move
        bool world = false;      // UVs from the place in the world
        float border = 0.03f;    // how close to a texel's border (in texels) the picture may show the next one
    };
    const auto property = [](Graph& g, const char* reference, ShaderPropertyType type, std::array<float, 4> value) {
        Property p;
        p.id = g.newPropertyId();
        p.name = p.reference = reference;
        p.type = type;
        p.value = value;
        g.properties.push_back(p);
        const NodeId n = g.add("property", 0, 0);
        g.find(n)->texts["Property"] = p.id;
        return n;
    };
    // UV x tiling + _Move x time, turned
    const auto scroll = [&](Graph& g, NodeId sample) {
        const NodeId move = property(g, "_Move", ShaderPropertyType::Vector2, {0.11f, -0.07f, 0, 0}), time = g.add("input.time", 0, 0);
        const NodeId by = g.add("math.multiply", 0, 0), tiling = g.add("uv.tilingoffset", 0, 0), rotate = g.add("uv.rotate", 0, 0);
        CHECK(g.connect(move, 0, by, 0) && g.connect(time, 0, by, 1) && g.connect(by, 0, tiling, 2) && g.connect(tiling, 0, rotate, 0));
        g.find(tiling)->values[1] = {1.6f, 0.8f, 0, 0};
        g.find(rotate)->values[2] = {0.4f, 0, 0, 0};
        CHECK(g.connect(rotate, 0, sample, 1));
    };
    const std::vector<Case> cases = {
        {"plain", MaterialModel::Unlit, 0, [](Graph&, NodeId) {}},
        {"scrolled and turned", MaterialModel::Unlit, 0, scroll},
        {"an entity's own scrolling", MaterialModel::Unlit, 2, scroll, true},
        {"twirl and fisheye", MaterialModel::Lit, 1,
         [](Graph& g, NodeId sample) {
             const NodeId twirl = g.add("uv.twirl", 0, 0), sphere = g.add("uv.spherize", 0, 0);
             g.find(twirl)->values[2] = {1.5f, 0, 0, 0};
             g.find(sphere)->values[2] = {1.2f, 1.2f, 0, 0};
             CHECK(g.connect(twirl, 0, sphere, 0) && g.connect(sphere, 0, sample, 1));
         }},
        {"code with a loop, moved by another texture", MaterialModel::Unlit, 0,
         [](Graph& g, NodeId sample) {
             const NodeId custom = g.add("util.custom", 0, 0), other = g.add("texture.sample", 0, 0);
             g.find(other)->textures[0] = kOther;
             Node& n = *g.find(custom);
             n.texts["Name"] = "Curve";
             n.texts["Inputs"] = "float2 Uv, float Push";
             n.texts["Outputs"] = "float2 Out";
             n.texts["Body"] = "float2 c = Uv * 2.0 - 1.0;\nfor (int i = 0; i < 3; ++i)\n{\n    if (i == 1) continue;\n    c *= 1.0 + 0.06 * dot(c, c);\n}\n"
                               "Out = select(abs(c) > 0.9, c * 0.5, c * 0.5 + 0.5) + (Push - 0.5) * 0.3;";
             const NodeId uv = g.add("input.uv", 0, 0);
             CHECK(g.connect(uv, 0, custom, 0) && g.connect(other, 1, custom, 1) && g.connect(custom, 0, sample, 1));
         },
         false, false, 0.08f},  // (graphics cards decode sRGB a little differently: 0.04 texels on an RTX 3070)
        {"from the world, a sheet of pictures", MaterialModel::Lit, 0,
         [](Graph& g, NodeId sample) {
             const NodeId position = g.add("input.position", 0, 0), swizzle = g.add("channel.swizzle", 0, 0), book = g.add("uv.flipbook", 0, 0), time = g.add("input.time", 0, 0);
             g.find(swizzle)->texts["Mask"] = "xz";
             g.find(position)->choices["Space"] = 4;  // Absolute World
             g.find(book)->values[1] = {3, 0, 0, 0};
             g.find(book)->values[2] = {2, 0, 0, 0};
             CHECK(g.connect(position, 0, swizzle, 0) && g.connect(swizzle, 0, book, 0) && g.connect(time, 0, book, 3) && g.connect(book, 0, sample, 1));
         },
         false, true, 0.1f},
    };

    const uint32_t W = 320, H = 240;
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    // far from the world's center, so that the render space is another one
    const Vec3 place{3210.0f, 4.0f, -1780.0f};
    SceneView view;
    view.cameraPosition = place + Vec3{0.4f, 3.0f, 1.6f};
    view.view = lookAt(view.cameraPosition, place, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.time = 3.7f;
    view.drawGrid = false;
    view.lighting.sunIntensity = view.lighting.ambientIntensity = 0.0f;  // only the texture is seen
    const QualityLevel before = scene.quality();
    QualityLevel plain = before;
    plain.antiAliasing = AntiAliasing::None;  // (one sample a pixel, in its middle)
    scene.setQuality(plain);
    const Quat rotation = quatFromYawPitchRoll(0.5f, 0.2f, -0.15f);
    const Vec3 scale{3.0f, 1.0f, 2.2f};
    MeshData plane;
    CHECK(builtinMesh(static_cast<uint64_t>(BuiltinMesh::Plane), plane));
    const MeshHandle mesh = scene.addMesh(plane);
    MaterialValues own;
    std::strcpy(own.property2, "_Move");
    own.value2[0] = -0.31f, own.value2[1] = 0.23f;

    int index = 0;
    for (const Case& c : cases) {
        Graph g = makeDefaultGraph(c.model);
        const NodeId texture = property(g, "_Screen", ShaderPropertyType::Texture2D, {});
        g.properties.back().filter = SamplerFilter::Point;
        g.properties.back().wrap = static_cast<SamplerWrap>(c.wrap);
        const NodeId sample = g.add("texture.sample", 0, 0);
        CHECK(g.connect(texture, 0, sample, 0));
        c.build(g, sample);
        CHECK(g.connect(sample, 0, g.master(false), c.model == MaterialModel::Lit ? 4 : 0));  // Emission, or Base Color
        const std::string name = "surface_uv_" + std::to_string(index++);
        CompiledShader shader = compileGraph(app.device().caps(), g, name);
        rhi::Caps compat = app.device().caps();  // what the CPU runs, whatever draws
        compat.backend = rhi::Backend::Vulkan;
        compat.tier = rhi::Tier::Compat;
        compat.resourceTables = 0;
        shader.compatFragmentSpirv = compileGraph(compat, g, name + "_compat").fragmentSpirv;
        if (app.device().caps().backend == rhi::Backend::Vulkan && app.device().caps().tier == rhi::Tier::Compat) shader.fragmentSpirv = shader.compatFragmentSpirv;
        const ShaderHandle sh = scene.createShader(shader);
        MaterialFile file;
        file.textures["_Screen"] = kTexture;
        const MaterialHandle material = scene.createMaterial(sh, file);
        CHECK(sh && material);

        DrawItem item = box(place, scale, 1, 1, 1);
        if (c.model == MaterialModel::Lit) item.instance.color[0] = item.instance.color[1] = item.instance.color[2] = 0.0f;  // only what it emits
        toYawPitchRoll(rotation, item.instance.yaw, item.instance.pitch, item.instance.roll);
        item.mesh = mesh;
        item.material = material;
        if (c.values) item.values = &own;
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, std::span<const DrawItem>(&item, 1)); });
        const Image img = readback(app.device(), scene.colorImage(), W, H);
        img.writePpm(outPrefix + "_" + name + ".ppm");

        CHECK(!scene.surfaceUv(material, kOther + 5, item.instance));
        const std::shared_ptr<const SurfaceUv> shown = scene.surfaceUv(material, kTexture, item.instance, item.values);
        CHECK(shown != nullptr);
        const SurfaceCamera camera(view, W, H);
        const Mat4 inverseVp = inverse(view.viewProjFromCamera());  // (exact this far out)
        int compared = 0, same = 0, moved = 0;
        for (int y = 3; y < static_cast<int>(H) && shown; y += 7)
            for (int x = 3; x < static_cast<int>(W); x += 7) {
                // the pixel's ray to the plane
                const auto at = [&](float z) {
                    const float px = (static_cast<float>(x) + 0.5f) / static_cast<float>(W) * 2.0f - 1.0f, py = (static_cast<float>(y) + 0.5f) / static_cast<float>(H) * 2.0f - 1.0f;
                    float r[4];
                    for (int k = 0; k < 4; ++k) r[k] = inverseVp.m[0][k] * px + inverseVp.m[1][k] * py + inverseVp.m[2][k] * z + inverseVp.m[3][k];
                    return Vec3{r[0] / r[3], r[1] / r[3], r[2] / r[3]};
                };
                const Vec3 eye = view.cameraPosition, along = normalize(at(0.5f)), up = rotate(rotation, {0, 1, 0});
                const Vec3 hit = eye + along * (dot(place - eye, up) / dot(along, up));
                const Vec3 local = rotate(conjugate(rotation), hit - place);
                SurfacePoint p;
                p.position = hit;
                p.objectPosition = p.bindPosition = {local.x / scale.x, 0.0f, local.z / scale.z};
                p.uv[0] = p.objectPosition.x + 0.5f;
                p.uv[1] = p.objectPosition.z + 0.5f;
                if (std::min(p.uv[0], p.uv[1]) < 0.02f || std::max(p.uv[0], p.uv[1]) > 0.98f) continue;
                float uv[2] = {};
                SamplerWrap wrap{};
                if (!shown->at(camera, p, uv, &wrap)) {
                    ++compared;
                    continue;
                }
                CHECK(static_cast<int>(wrap) == c.wrap);
                if (std::abs(uv[0] - p.uv[0]) + std::abs(uv[1] - p.uv[1]) > 0.02f) ++moved;
                int texel[2];
                bool border = false;
                for (int k = 0; k < 2; ++k) {
                    float t = uv[k];
                    if (wrap == SamplerWrap::Repeat) t -= std::floor(t);
                    if (wrap == SamplerWrap::Mirror) t = std::abs(t - 2.0f * std::floor(t * 0.5f + 0.5f));
                    t = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(kTexels);
                    // (rounding decides at the texels' borders, more so for places 3 km out)
                    border |= std::abs(t - std::round(t)) < c.border && t > 0.0f && t < static_cast<float>(kTexels);
                    texel[k] = std::min(static_cast<int>(t), static_cast<int>(kTexels) - 1);
                }
                if (border) continue;
                ++compared;
                const uint8_t* pixel = &img.rgba[(static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4];
                if (std::abs(pixel[0] - (texel[0] * 6 + 2)) <= 2 && std::abs(pixel[1] - (texel[1] * 6 + 2)) <= 2) ++same;
                else if (compared - same < 4) std::printf("    (%d, %d): uv %.4f %.4f, texel %d %d, drawn %d %d %d\n", x, y, uv[0], uv[1], texel[0], texel[1], pixel[0], pixel[1], pixel[2]);
            }
        std::printf("  %s: %d of %d points as drawn, %d with other UVs than the mesh\n", c.name, same, compared, moved);
        CHECK(compared > 100 && same == compared);
        CHECK((moved > 100) == (index > 1));
        app.device().waitIdle();
        scene.destroyMaterial(material);
        scene.destroyShader(sh);
    }
    scene.setQuality(before);
    scene.setTarget(0);
    scene.destroyTarget(target);
    scene.setAssetLoader({});
}
