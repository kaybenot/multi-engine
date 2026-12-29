// Included by RenderTests.cpp (needs its Image, readback, box and CHECK).
// Screen-space reflections on a wet road at night (docs/design/reflections.md, section 8): a bar with neon signs, many times brighter than
// white, in a road half as smooth as glass with puddles in it.
void testReflectionsOnWetRoad(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    if (app.device().caps().tier != rhi::Tier::Full) return;  // (no SSR)
    std::printf("reflections on a wet road at night\n");
    using namespace me::shadergraph;
    std::vector<std::pair<ShaderHandle, MaterialHandle>> made;
    auto material = [&](const char* name, float smoothness, Vec3 glow, bool rain = false) -> MaterialHandle {
        Graph graph = makeDefaultGraph(MaterialModel::Lit);
        graph.find(graph.master(false))->values[3] = {smoothness, 0, 0, 0};
        const NodeId light = graph.add("input.vector3", 0, 0);
        graph.find(light)->values[0] = {glow.x, 0, 0, 0};
        graph.find(light)->values[1] = {glow.y, 0, 0, 0};
        graph.find(light)->values[2] = {glow.z, 0, 0, 0};
        CHECK(graph.connect(light, 0, graph.master(false), 4));
        if (rain) {  // rings around falling drops, each a few centimetres wide: finer than the pixels of a puddle some way off
            const NodeId rings = graph.add("util.custom", 0, 0), position = graph.add("input.position", 0, 0), time = graph.add("input.time", 0, 0);
            graph.find(position)->choices["Space"] = 4;  // Absolute World
            Node& n = *graph.find(rings);
            n.texts["Name"] = "Rings";
            n.texts["Inputs"] = "float3 P, float Time";
            n.texts["Outputs"] = "float3 Out";
            n.texts["Body"] = "float2 slope = 0.0;\nfor (int i = 0; i < 2; ++i)\n{\n    float2 at = P.xz * 3.0 + i * 0.5, cell = floor(at), from = (frac(at) - 0.5) / 3.0;\n"
                              "    float t = frac(Time * 1.3 + frac(sin(dot(cell, float2(12.99, 78.23)) + i) * 43758.5)), away = length(from) + 1e-4, wave = away - 0.42 * t;\n"
                              "    slope += from / away * sin(wave * 55.0) * exp(-wave * wave * 420.0) * (1.0 - t);\n}\nOut = normalize(float3(slope * 0.3, 1.0));";
            CHECK(graph.connect(position, 0, rings, 0) && graph.connect(time, 0, rings, 1) && graph.connect(rings, 0, graph.master(false), 1));
        }
        const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, std::string("wet_road_") + name));
        const MaterialHandle m = shader ? scene.createMaterial(shader, MaterialFile{}) : 0;
        CHECK(m != 0);
        made.push_back({shader, m});
        return m;
    };
    const MaterialHandle asphalt = material("asphalt", 0.62f, {}), water = material("water", 0.95f, {}), plaster = material("plaster", 0.18f, {}),
                         amber = material("amber", 0.18f, {60, 42, 18}), neon = material("neon", 0.18f, {60, 1.2f, 2.2f}), white = material("white", 0.18f, {60, 60, 60}),
                         rain = material("rain", 0.95f, {}, true);
    std::vector<DrawItem> items;
    auto add = [&](Vec3 at, Vec3 size, Vec3 color, MaterialHandle m) {  // at: the middle of it
        DrawItem item = box({at.x, at.y - size.y * 0.5f, at.z}, size, color.x, color.y, color.z);
        item.material = m;
        item.entity = static_cast<uint32_t>(items.size() + 1);
        items.push_back(item);
    };
    const Vec3 wine{0.29f, 0.055f, 0.08f}, soot{0.05f, 0.05f, 0.05f}, stone{0.25f, 0.24f, 0.22f};
    add({0, -0.10f, 0}, {80, 0.1f, 80}, {0.03f, 0.03f, 0.032f}, asphalt);
    add({0, 0.0f, 3.0f}, {80, 0.1f, 8}, stone, plaster);  // the pavement
    add({0, 1.7f, 0}, {12, 3.4f, 8}, wine, plaster);
    add({0, 3.75f, 0.57f}, {12.8f, 0.26f, 9.8f}, soot, plaster);  // the canopy
    add({0, 4.55f, 4.9f}, {11.9f, 1.55f, 0.29f}, wine, plaster);
    for (int i = 0; i < 3; ++i) {  // letters: strokes
        add({-5.0f + 1.15f * static_cast<float>(i), 4.55f, 5.1f}, {0.16f, 1.0f, 0.08f}, soot, amber);
        add({-4.6f + 1.15f * static_cast<float>(i), 4.95f, 5.1f}, {0.7f, 0.14f, 0.08f}, soot, amber);
        add({-4.6f + 1.15f * static_cast<float>(i), 4.5f, 5.1f}, {0.7f, 0.14f, 0.08f}, soot, amber);
    }
    for (int i = 0; i < 6; ++i) {
        add({0.0f + 0.8f * static_cast<float>(i), 4.55f, 5.1f}, {0.14f, 1.0f, 0.08f}, soot, neon);
        add({0.25f + 0.8f * static_cast<float>(i), 4.55f, 5.1f}, {0.45f, 0.14f, 0.08f}, soot, neon);
    }
    for (int i = -14; i <= 14; ++i) add({static_cast<float>(i) * 0.43f, 3.74f, 5.49f}, {0.12f, 0.12f, 0.09f}, soot, amber);
    for (const float side : {-1.0f, 1.0f}) add({side * 0.97f, 1.55f, 4.07f}, {0.08f, 2.42f, 0.1f}, soot, neon);
    for (const float x : {8.5f, 15.0f}) {  // lanterns
        add({x, 2.1f, 6.2f}, {0.1f, 4.2f, 0.1f}, soot, plaster);
        add({x, 4.3f, 6.2f}, {0.3f, 0.3f, 0.3f}, soot, white);
    }
    for (int i = 0; i < 6; ++i) add({3.0f, -0.095f, 7.8f + 1.1f * static_cast<float>(i)}, {4.5f, 0.1f, 0.5f}, {0.55f, 0.55f, 0.5f}, asphalt);  // the crossing
    add({-3.5f, -0.094f, 9.5f}, {3.0f, 0.1f, 1.4f}, {0.015f, 0.015f, 0.016f}, water);
    add({1.0f, -0.094f, 8.4f}, {2.2f, 0.1f, 0.9f}, {0.015f, 0.015f, 0.016f}, water);

    const uint32_t W = 960, H = 540;
    SceneView view;
    view.cameraPosition = {-7.0f, 1.7f, 15.5f};
    view.view = lookAt(view.cameraPosition, {2.0f, 0.6f, 4.0f}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.05f;
    view.farPlane = 1000.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 0.0f;
    view.lighting.ambientIntensity = 0.15f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 1.6f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    const RenderPath pathBefore = scene.renderPath();
    const QualityLevel qualityBefore = scene.quality();
    // The light the road reflects, frame by frame: linear, without what it has by itself.
    using Light = std::vector<float>;
    const int top = static_cast<int>(H * 0.47f);
    auto linear = [&](const Image& img) {
        Light light(W * H, 0.0f);
        for (size_t i = static_cast<size_t>(top) * W; i < light.size(); ++i)
            for (size_t c = 0; c < 3; ++c) light[i] += std::pow(static_cast<float>(img.rgba[i * 4 + c]) / 255.0f, 2.2f);
        return light;
    };
    auto blurred = [&](const Light& from, int radius) {  // the average of a square around each pixel
        Light across(from.size(), 0.0f), out(from.size(), 0.0f);
        const int w = static_cast<int>(W), h = static_cast<int>(H);
        for (int y = top; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                for (int d = -radius; d <= radius; ++d) across[static_cast<size_t>(y * w + x)] += from[static_cast<size_t>(y * w + std::clamp(x + d, 0, w - 1))];
            }
        for (int y = top; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                for (int d = -radius; d <= radius; ++d) out[static_cast<size_t>(y * w + x)] += across[static_cast<size_t>(std::clamp(y + d, top, h - 1) * w + x)];
                out[static_cast<size_t>(y * w + x)] /= static_cast<float>((2 * radius + 1) * (2 * radius + 1));
            }
        return out;
    };
    struct Seen {
        Light mean;           // over the last frames
        float grain = 0.0f;   // how much single pixels stand out from those around them where little light is reflected, as a share of it
        float pulse = 0.0f;   // how much the light of larger places comes and goes where much is
        float dots = 0.0f;    // pixels a frame that shine alone, brighter than all those a little way off
    };
    auto look = [&](RenderPath path, uint32_t level, const char* more = "") {
        QualityLevel quality = qualityBefore;
        quality.antiAliasing = AntiAliasing::TAA;
        quality.screenSpaceReflections = true;
        quality.ssrQuality = level;
        scene.setQuality(quality);
        scene.setRenderPath(path);
        const std::string name = std::string(path == RenderPath::Deferred ? "deferred" : "forward") + "_" + std::to_string(level) + more;
        std::vector<Light> frames;
        Light own;
        for (const bool reflections : {false, true}) {
            const SceneRenderer::TargetHandle target = scene.createTarget();
            scene.setTarget(target);
            scene.ensureTarget(W, H);
            view.environment.ssr.enabled = reflections ? 1 : 0;
            view.cut = true;
            const int count = reflections ? 48 : 6;
            for (int f = 0; f < count; ++f) {
                view.time += 1.0f / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
                view.cut = false;
                if (reflections && f >= count - 16 && f % 3 == 2) {
                    frames.push_back(linear(readback(app.device(), scene.colorImage(), W, H)));
                    for (size_t i = 0; i < own.size(); ++i) frames.back()[i] = std::max(frames.back()[i] - own[i], 0.0f);
                }
            }
            const Image img = readback(app.device(), scene.colorImage(), W, H);
            if (reflections) img.writePpm(outPrefix + "_wet_" + name + ".ppm");
            else own = linear(img);
            app.device().waitIdle();
            scene.setTarget(0);
            scene.destroyTarget(target);
        }
        Seen seen;
        seen.mean.assign(own.size(), 0.0f);
        for (const Light& f : frames)
            for (size_t i = 0; i < f.size(); ++i) seen.mean[i] += f[i] / static_cast<float>(frames.size());
        const Light around = blurred(seen.mean, 8), last = blurred(frames.back(), 3);
        std::vector<Light> places;
        for (const Light& f : frames) places.push_back(blurred(f, 5));
        double grain = 0, faint = 0, pulse = 0, bright = 0;
        for (size_t i = static_cast<size_t>(top) * W; i < around.size(); ++i) {
            if (around[i] > 0.004f && around[i] <= 0.04f) {
                grain += std::abs(frames.back()[i] - last[i]);
                faint += seen.mean[i];
            }
            else if (around[i] > 0.04f) {
                float least = 1e9f, most = 0.0f;
                for (const Light& f : places) least = std::min(least, f[i]), most = std::max(most, f[i]);
                pulse += most - least;
                bright += seen.mean[i];
            }
        }
        seen.grain = static_cast<float>(grain / std::max(faint, 1e-6)), seen.pulse = static_cast<float>(pulse / std::max(bright, 1e-6));
        for (const Light& f : frames)
            for (int y = top + 5; y < static_cast<int>(H) - 5; ++y)
                for (int x = 5; x < static_cast<int>(W) - 5; ++x) {
                    const size_t i = static_cast<size_t>(y) * W + static_cast<size_t>(x);
                    float around5 = 0.0f;
                    for (int k = 0; k < 16; ++k) {
                        const float angle = 0.3926991f * static_cast<float>(k);
                        around5 = std::max(around5, f[i + static_cast<size_t>(static_cast<ptrdiff_t>(std::lround(5.0f * std::sin(angle))) * static_cast<ptrdiff_t>(W) + std::lround(5.0f * std::cos(angle)))]);
                    }
                    if (f[i] > around5 + 0.15f) seen.dots += 1.0f / static_cast<float>(frames.size());
                }
        std::printf("  %s: grain %.3f, pulse %.3f, %.1f pixels in dots\n", name.c_str(), seen.grain, seen.pulse, seen.dots);
        return seen;
    };
    // Few rays find a sign many times brighter than white. The road around it is an even blur, not dots that come and go, and Forward, which
    // knows the surfaces only from its last frame, shows the same as Deferred. (One mirror ray per pixel left a patch with hard edges there.)
    const Seen forward = look(RenderPath::ClusteredForward, 3), deferred = look(RenderPath::Deferred, 3), low = look(RenderPath::ClusteredForward, 1);
    double apart = 0, apartLow = 0, all = 0;
    for (size_t i = 0; i < deferred.mean.size(); ++i) {
        apart += std::abs(forward.mean[i] - deferred.mean[i]);
        apartLow += std::abs(low.mean[i] - deferred.mean[i]);
        all += deferred.mean[i];
    }
    std::printf("  forward is %.3f from deferred, low quality %.3f\n", apart / all, apartLow / all);
    CHECK(all > 1000.0);
    CHECK(apart < 0.04 * all);
    CHECK(apartLow < 0.15 * all);
    for (const Seen* s : {&forward, &deferred, &low}) CHECK(s->grain < 0.17f);
    CHECK(forward.pulse < 0.025f && deferred.pulse < 0.025f && low.pulse < 0.06f);
    // Rain draws rings into the puddles. Only Deferred knows their normals before the reflections: single rays then find a neon tube from
    // anywhere in the puddle, and stood in it as dots.
    for (DrawItem& item : items)
        if (item.material == water) item.material = rain;
    const Seen rings = look(RenderPath::Deferred, 3, "_rain");
    CHECK(rings.dots < 8.0f);  // (3; 25 without rpRoughness, 2 in puddles that lie still)
    scene.setRenderPath(pathBefore);
    scene.setQuality(qualityBefore);
    for (const auto& [shader, m] : made) {
        if (m) scene.destroyMaterial(m);
        if (shader) scene.destroyShader(shader);
    }
}
