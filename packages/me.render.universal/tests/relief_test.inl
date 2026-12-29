// Reliefs from height maps (docs/design/parallax-relief.md): a flat mesh with the graph Standard Relief must look like a mesh that
// really has the bumps, from every side: where each texel is seen, the outline against the sky, and in shadow. Forward and
// deferred, with silhouettes and without. Included by RenderTests.cpp, inside its anonymous namespace, after material_types_test.inl.

namespace relief {
constexpr uint64_t kStones = 0x7265'0001ull, kBricks = 0x7265'0002ull, kRampU = 0x7265'0003ull, kRampV = 0x7265'0004ull, kStonesColor = 0x7265'0005ull,
                   kBricksColor = 0x7265'0006ull, kStonesNormal = 0x7265'0007ull, kBricksNormal = 0x7265'0008ull;
constexpr int kSize = 512;
constexpr float kDepth = 0.06f;

float smooth(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Round stones (gentle slopes), 5 x 5 on a tile.
float stones(float u, float v) {
    float nearest = 1e9f, second = 1e9f;
    const float x = u * 5.0f, y = v * 5.0f;
    for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
            const int cx = static_cast<int>(std::floor(x)) + i, cy = static_cast<int>(std::floor(y)) + j;
            const int wx = ((cx % 5) + 5) % 5, wy = ((cy % 5) + 5) % 5;
            const float ox = 0.5f + 0.3f * std::sin(static_cast<float>(wx * 13 + wy * 7)), oy = 0.5f + 0.3f * std::sin(static_cast<float>(wx * 5 + wy * 17 + 2));
            const float d = std::hypot(static_cast<float>(cx) + ox - x, static_cast<float>(cy) + oy - y);
            if (d < nearest) second = nearest, nearest = d;
            else second = std::min(second, d);
        }
    const float edge = second - nearest;  // 0 between two stones
    return smooth(0.02f, 0.55f, edge);
}

// Bricks with steep sides, 4 x 8 on a tile.
float bricks(float u, float v) {
    const float y = v * 8.0f, row = std::floor(y);
    const float x = u * 4.0f + (static_cast<int>(row) % 2 ? 0.5f : 0.0f);
    const float fx = x - std::floor(x), fy = y - row;
    const float side = std::min(std::min(fx, 1.0f - fx) * 0.25f, std::min(fy, 1.0f - fy) * 0.125f);  // tiles from the edge
    return smooth(0.006f, 0.014f, side);
}

float heightOf(uint64_t map, float u, float v) {
    u -= std::floor(u), v -= std::floor(v);
    return map == kStones ? stones(u, v) : bricks(u, v);
}
float ramp(float t) {  // up and down over a tile: no jump
    t -= std::floor(t);
    return t < 0.5f ? t * 2.0f : 2.0f - t * 2.0f;
}

bool texture(uint64_t id, TextureData& out) {
    if (id < kStones || id > kBricksNormal) return false;
    std::vector<float> level(kSize * kSize * 3);
    for (int y = 0; y < kSize; ++y)
        for (int x = 0; x < kSize; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / kSize, v = (static_cast<float>(y) + 0.5f) / kSize;
            std::array<float, 3> c{};
            const uint64_t map = id == kStonesColor || id == kStonesNormal ? kStones : kBricks;
            switch (id) {
                case kStones:
                case kBricks: c.fill(heightOf(id, u, v)); break;
                case kRampU: c.fill(ramp(u)); break;
                case kRampV: c.fill(ramp(v)); break;
                case kStonesColor:
                case kBricksColor: {
                    const float h = heightOf(map, u, v), grain = 0.9f + 0.1f * std::sin(u * 190.0f) * std::sin(v * 170.0f);
                    const std::array<float, 3> low{0.32f, 0.3f, 0.28f}, high = map == kStones ? std::array<float, 3>{0.6f, 0.58f, 0.54f} : std::array<float, 3>{0.62f, 0.3f, 0.2f};
                    for (size_t k = 0; k < 3; ++k) c[k] = (low[k] + (high[k] - low[k]) * smooth(0.2f, 0.6f, h)) * grain;
                    break;
                }
                default: {
                    const float e = 1.0f / kSize;  // (a tile is 1 m; green up, against V)
                    const float dx = (heightOf(map, u + e, v) - heightOf(map, u - e, v)) * kDepth / (2.0f * e), dy = (heightOf(map, u, v + e) - heightOf(map, u, v - e)) * kDepth / (2.0f * e);
                    const Vec3 n = normalize(Vec3{-dx, dy, 1.0f});
                    c = {n.x * 0.5f + 0.5f, n.y * 0.5f + 0.5f, n.z * 0.5f + 0.5f};
                }
            }
            for (int k = 0; k < 3; ++k) level[static_cast<size_t>((y * kSize + x) * 3 + k)] = c[static_cast<size_t>(k)];
        }
    out.width = out.height = kSize;
    out.srgb = id == kStonesColor || id == kBricksColor;
    out.mips.clear();
    for (int size = kSize;; size /= 2) {
        std::vector<uint8_t>& bytes = out.mips.emplace_back();
        for (int i = 0; i < size * size; ++i) {
            for (int k = 0; k < 3; ++k) bytes.push_back(static_cast<uint8_t>(std::lround(std::clamp(level[static_cast<size_t>(i * 3 + k)], 0.0f, 1.0f) * 255.0f)));
            bytes.push_back(255);
        }
        if (size == 1) break;
        std::vector<float> next(static_cast<size_t>(size / 2 * (size / 2) * 3));
        for (int y = 0; y < size / 2; ++y)
            for (int x = 0; x < size / 2; ++x)
                for (int k = 0; k < 3; ++k) {
                    const auto at = [&](int a, int b) { return level[static_cast<size_t>((b * size + a) * 3 + k)]; };
                    next[static_cast<size_t>((y * (size / 2) + x) * 3 + k)] = (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) * 0.25f;
                }
        level = std::move(next);
    }
    return true;
}

// A wall of 2 x 2 m (z = 0, seen from +z) or a pillar of radius 0.5 m (y up), 1 m a tile. `real`: with the bumps of this map.
MeshData surface(bool pillar, uint64_t real, int across, int up) {
    MeshData m;
    constexpr float kRadius = 0.5f;
    const float tilesU = pillar ? 3.0f : 2.0f;  // (the pillar is 3.14 m around: 3 tiles)
    for (int y = 0; y <= up; ++y)
        for (int x = 0; x <= across; ++x) {
            const float a = static_cast<float>(x) / static_cast<float>(across), b = static_cast<float>(y) / static_cast<float>(up);
            const float u = a * tilesU, v = (1.0f - b) * 2.0f, angle = a * 2.0f * kPi;
            const Vec3 n = pillar ? Vec3{std::sin(angle), 0, std::cos(angle)} : Vec3{0, 0, 1};
            Vec3 p = pillar ? n * kRadius : Vec3{a * 2.0f - 1.0f, 0, 0};
            p.y = b * 2.0f - 1.0f;
            if (real) p = p - n * ((1.0f - heightOf(real, u, v)) * kDepth);
            MeshVertex vertex{};
            vertex.position[0] = p.x, vertex.position[1] = p.y, vertex.position[2] = p.z;
            vertex.normal[0] = n.x, vertex.normal[1] = n.y, vertex.normal[2] = n.z;
            vertex.color = 0xffffffffu;
            vertex.uv[0] = u, vertex.uv[1] = v;
            m.vertices.push_back(vertex);
        }
    for (int y = 0; y < up; ++y)
        for (int x = 0; x < across; ++x) {
            const uint32_t i = static_cast<uint32_t>(y * (across + 1) + x), j = i + static_cast<uint32_t>(across) + 1;
            for (const uint32_t k : {i, i + 1, j, i + 1, j + 1, j}) m.indices.push_back(k);
        }
    buildMeshTangents(m);
    computeBounds(m);
    return m;
}
}  // namespace relief

void testRelief(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool measure) {
    std::printf("reliefs from height maps\n");
    AssetLoader loader;
    loader.texture = relief::texture;
    scene.setAssetLoader(loader);
    std::string error;
    using me::shadergraph::Graph;
    const auto graphOf = [&](bool lit) {
        nlohmann::json j = me::editor::reliefGraph();
        if (!lit) j["settings"]["model"] = "unlit";
        Graph graph;
        CHECK(me::shadergraph::fromJson(j, graph, &error));
        return graph;
    };
    const CompiledShader litCode = compileGraph(app.device().caps(), graphOf(true), "standard_relief"), plainCode = compileGraph(app.device().caps(), graphOf(false), "relief_unlit");
    CHECK(litCode.state.silhouettes && !litCode.state.alphaClip && !litCode.shadowSpirv.empty());
    const ShaderHandle lit = scene.createShader(litCode, &error), plain = scene.createShader(plainCode, &error);
    CHECK(lit != 0 && plain != 0);
    std::vector<MaterialHandle> made;
    const auto number = [](float v) { return std::array<float, 4>{v, 0, 0, 0}; };
    const auto material = [&](ShaderHandle shader, std::map<std::string, std::array<float, 4>> values, std::map<std::string, AssetId> textures) {
        MaterialFile file;
        file.values = std::move(values);
        file.textures = std::move(textures);
        made.push_back(scene.createMaterial(shader, file));
        CHECK(made.back() != 0);
        return made.back();
    };

    const uint32_t W = 640, H = 480;
    SceneView view;
    view.fovY = 0.8f;
    view.nearPlane = 0.05f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.75f, 0.5f, 0.45f});
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 9000.0f;
    const auto look = [&](Vec3 from, Vec3 to) {
        view.cameraPosition = from;
        view.view = lookAt(from, to, {0, 1, 0});
    };
    const QualityLevel before = scene.quality();
    const ShadowSettings shadowsBefore = scene.shadowSettings();
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;
    quality.contactShadowSteps = 0;
    quality.ambientOcclusion = quality.screenSpaceReflections = false;
    scene.setQuality(quality);
    ShadowSettings noShadows;
    noShadows.enabled = false;
    scene.setShadowSettings(noShadows);
    const SceneRenderer::TargetHandle target = scene.createTarget();
    const auto picture = [&](RenderPath path, const std::vector<DrawItem>& items) {
        scene.setRenderPath(path);
        scene.setTarget(target);
        scene.ensureTarget(W, H);
        for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        const Image image = readback(app.device(), scene.colorImage(), W, H);
        scene.setTarget(0);
        return image;
    };
    const auto item = [&](MeshHandle mesh, MaterialHandle mat, Vec3 at = {0, 0, 0}) {
        DrawItem d = box(at, {1, 1, 1}, 1, 1, 1);
        d.entity = mesh;
        d.mesh = mesh;
        d.material = mat;
        return d;
    };
    const MeshHandle wall = scene.addMesh(relief::surface(false, 0, 8, 8)), pillar = scene.addMesh(relief::surface(true, 0, 96, 8));

    // ---- where each texel is seen: a picture whose gray is the UV, against the mesh with the real bumps
    struct Side {
        const char* name;
        bool pillar;
        Vec3 from;
    };
    const auto around = [](float degrees, float distance) { const float a = degrees * kPi / 180.0f; return Vec3{std::cos(a) * distance, 0.1f, std::sin(a) * distance}; };  // from the wall's plane
    const std::vector<Side> sides = {{"wall, straight", false, around(80, 2.6f)}, {"wall, 40 degrees", false, around(40, 2.2f)}, {"wall, 20 degrees", false, around(20, 2.2f)},
                                     {"wall, 10 degrees", false, around(10, 2.0f)}, {"pillar", true, {0.4f, 0.5f, 2.2f}}, {"pillar, close", true, {0.55f, 0.4f, 0.85f}}};
    // gray -> UV: the ramp on the bare wall
    std::array<float, 256> grayToRamp{};
    {
        const MaterialHandle bare = material(plain, {}, {{"_BaseMap", relief::kRampU}});
        look({0.0f, 0.0f, 2.0f}, {0, 0, 0});
        const Image image = picture(RenderPath::ClusteredForward, {item(wall, bare)});
        std::array<int, 256> count{};
        const float half = std::tan(view.fovY * 0.5f) * 2.0f, aspect = static_cast<float>(W) / static_cast<float>(H);
        for (uint32_t x = 0; x < W; ++x) {
            const float at = ((static_cast<float>(x) + 0.5f) / static_cast<float>(W) * 2.0f - 1.0f) * half * aspect;
            if (std::fabs(at) > 0.99f) continue;
            const uint8_t gray = image.rgba[(H / 2 * W + x) * 4];
            grayToRamp[gray] += relief::ramp(at + 1.0f);
            ++count[gray];
        }
        float last = 0.0f;
        for (size_t g = 0; g < 256; ++g) last = grayToRamp[g] = count[g] ? grayToRamp[g] / static_cast<float>(count[g]) : last;
    }
    struct Result {
        float median = 0, p95 = 0, p99 = 0;  // how far off, in mm of the surface
        float shift = 0;                     // of the whole surface (the mean), in mm: when it changes as the camera moves, the relief swims
        float wrong = 0;                     // pixels (%) more than 10 mm off from everything the real bumps show within a pixel of them
        uint32_t outline = 0;                // pixels that are sky in one picture only, and not at a pixel of the other's edge
        uint32_t covered = 0;
    };
    const auto compare = [&](const std::array<Image, 2>& a, const std::array<Image, 2>& b, const Image& maskA, const Image& maskB) {
        std::vector<float> off;
        Result r;
        const auto offBy = [&](size_t i, size_t j) {
            const float du = (grayToRamp[a[0].rgba[i]] - grayToRamp[b[0].rgba[j]]) * 0.5f, dv = (grayToRamp[a[1].rgba[i]] - grayToRamp[b[1].rgba[j]]) * 0.5f;
            return std::array<float, 2>{du * 1000.0f, dv * 1000.0f};
        };
        std::array<double, 2> sum{};
        uint32_t wrong = 0;
        for (size_t y = 1; y + 1 < H; ++y)
            for (size_t x = 1; x + 1 < W; ++x) {
                const size_t i = (y * W + x) * 4;
                const bool inA = maskA.rgba[i] > 100, inB = maskB.rgba[i] > 100;
                bool edge = false;
                float nearest = 1e9f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const size_t j = i + (static_cast<size_t>(dy * static_cast<int>(W) + dx)) * 4;
                        if ((maskB.rgba[j] > 100) == inA) edge = true;
                        if (inA && maskB.rgba[j] > 100) {
                            const auto d = offBy(i, j);
                            nearest = std::min(nearest, std::hypot(d[0], d[1]));
                        }
                    }
                if (inA != inB && !edge) ++r.outline;
                if (!inA || !inB) continue;
                const auto d = offBy(i, i);
                off.push_back(std::hypot(d[0], d[1]));
                sum[0] += d[0], sum[1] += d[1];
                if (nearest > 10.0f) ++wrong;
            }
        if (!off.empty()) {
            const double n = static_cast<double>(off.size());
            r.shift = static_cast<float>(std::hypot(sum[0] / n, sum[1] / n));
            r.wrong = 100.0f * static_cast<float>(wrong) / static_cast<float>(n);
        }
        std::sort(off.begin(), off.end());
        r.covered = static_cast<uint32_t>(off.size());
        const auto part = [&](float p) { return off.empty() ? 0.0f : off[std::min(off.size() - 1, static_cast<size_t>(p * static_cast<float>(off.size())))]; };
        r.median = part(0.5f), r.p95 = part(0.95f), r.p99 = part(0.99f);
        return r;
    };
    for (const uint64_t map : {relief::kStones, relief::kBricks}) {
        const MeshHandle realWall = scene.addMesh(relief::surface(false, map, 700, 700)), realPillar = scene.addMesh(relief::surface(true, map, 1000, 700));
        const auto textured = [&](bool bumps, AssetId color, bool closed) {
            std::map<std::string, std::array<float, 4>> values;
            values["_ReliefDepth"] = number(bumps ? relief::kDepth : 0.0f);
            values["_CutEdges"] = number(1);
            values["_Edges"] = closed ? std::array<float, 4>{-10, 0, 10, 2} : std::array<float, 4>{0, 0, 2, 2};
            std::map<std::string, AssetId> textures{{"_BaseMap", color}};
            if (bumps) textures["_HeightMap"] = map;
            return material(plain, values, textures);
        };
        // [seen on the pillar][with the relief][what]: a pillar is closed around, so its relief ends at the top and the bottom only
        std::array<std::array<std::array<MaterialHandle, 3>, 2>, 2> looks{};
        for (const bool onPillar : {false, true})
            for (const bool bumps : {false, true})
                for (size_t what = 0; what < 3; ++what)
                    looks[onPillar][bumps][what] = textured(bumps, std::array<AssetId, 3>{relief::kRampU, relief::kRampV, 0}[what], onPillar);
        const char* name = map == relief::kStones ? "stones" : "bricks";
        const std::vector<uint32_t> steps = measure ? std::vector<uint32_t>{8, 16, 32, 64} : std::vector<uint32_t>{32};
        for (const Side& side : sides) {
            look(side.from, side.pillar ? Vec3{0.0f, 0.1f, 0} : Vec3{0, 0, 0});
            const MeshHandle bare = side.pillar ? pillar : wall, bumpy = side.pillar ? realPillar : realWall;
            const auto draw = [&](MeshHandle mesh, MaterialHandle m) { return picture(RenderPath::ClusteredForward, {item(mesh, m)}); };
            const auto& [flat, bumps] = looks[side.pillar];
            const std::array<Image, 2> truth{draw(bumpy, flat[0]), draw(bumpy, flat[1])};
            const Image truthMask = draw(bumpy, flat[2]);
            const Result none = compare({draw(bare, flat[0]), draw(bare, flat[1])}, truth, draw(bare, flat[2]), truthMask);
            std::printf("  %s, %-16s  without: median %5.1f  95%% %5.1f  99%% %5.1f mm  shift %5.1f mm  wrong %5.2f%%  outline %5u px\n", name, side.name, none.median, none.p95, none.p99,
                        none.shift, none.wrong, none.outline);
            for (const uint32_t n : steps) {
                quality.reliefSteps = n;
                scene.setQuality(quality);
                const std::array<Image, 2> seen{draw(bare, bumps[0]), draw(bare, bumps[1])};
                const Image mask = draw(bare, bumps[2]);
                const Result r = compare(seen, truth, mask, truthMask);
                std::printf("      %3u steps: median %5.1f  95%% %5.1f  99%% %5.1f mm  shift %5.1f mm  wrong %5.2f%%  outline %5u px  (%u px)\n", n, r.median, r.p95, r.p99, r.shift, r.wrong,
                            r.outline, r.covered);
                if (n >= 32) {  // a tenth of what the plain surface is off, the outline within a pixel (a real wall sticks out on the near side: only there)
                    CHECK(r.median < 0.5f && r.shift < 1.5f);
                    CHECK(r.wrong < std::max(none.wrong * 0.1f, 0.1f));
                    CHECK(!side.pillar || r.outline < 400);
                }
                if (measure) {
                    const std::string file = outPrefix + "_relief_" + name + "_" + std::to_string(&side - sides.data()) + "_" + std::to_string(n);
                    seen[0].writePpm(file + "_u.ppm");
                    mask.writePpm(file + "_mask.ppm");
                    truth[0].writePpm(outPrefix + "_relief_" + name + "_" + std::to_string(&side - sides.data()) + "_real_u.ppm");
                    truthMask.writePpm(outPrefix + "_relief_" + name + "_" + std::to_string(&side - sides.data()) + "_real_mask.ppm");
                }
            }
        }
        quality.reliefSteps = 32;
        scene.setQuality(quality);

        // ---- in motion: what moves the relief against the surface from one picture to the next is the camera's, not the relief's
        if (measure) {
            const auto& [flat, bumps] = looks[false];
            float least = 1e9f, most = 0.0f, worst = 0.0f;
            for (int f = 0; f < 8; ++f) {
                const float t = static_cast<float>(f) / 7.0f;
                look(around(75.0f - 63.0f * t, 2.4f - 0.6f * t), {0, 0, 0});
                const auto draw = [&](MeshHandle mesh, MaterialHandle m) { return picture(RenderPath::ClusteredForward, {item(mesh, m)}); };
                const Result r = compare({draw(wall, bumps[0]), draw(wall, bumps[1])}, {draw(realWall, flat[0]), draw(realWall, flat[1])}, draw(wall, bumps[2]), draw(realWall, flat[2]));
                std::printf("      from %4.1f degrees: median %4.1f mm  shift %4.2f mm  wrong %5.2f%%  outline %u px\n", 75.0f - 63.0f * t, r.median, r.shift, r.wrong, r.outline);
                least = std::min(least, r.shift), most = std::max(most, r.shift), worst = std::max(worst, r.wrong);
            }
            std::printf("  %s in motion: shift %.2f to %.2f mm, wrong at most %.2f%%\n", name, least, most, worst);
            CHECK(most - least < 0.5f && worst < 2.0f);
        }
    }

    // ---- lit: the relief's own shadow, the shadow it casts, both lighting paths, and what the settings turn off
    {
        ShadowSettings shadows;
        shadows.distance = 12.0f;
        scene.setShadowSettings(shadows);
        const auto stones = [&](std::map<std::string, std::array<float, 4>> values, bool bumps = true) {
            values["_ReliefDepth"] = number(bumps ? relief::kDepth : 0.0f);
            values["_CutEdges"] = number(1);
            values["_Edges"] = {-10, 0, 10, 2};
            values["_Smoothness"] = number(0.2f);
            return material(lit, values, {{"_BaseMap", relief::kStonesColor}, {"_BumpMap", relief::kStonesNormal}, {"_HeightMap", relief::kStones}});
        };
        const MaterialHandle flat = stones({}, false), full = stones({}), noOutline = stones({{"_Silhouettes", number(0)}}), noShadow = stones({{"_ReliefShadows", number(0)}});
        const MaterialHandle litGround = material(lit, {{"_BaseColor", {0.5f, 0.5f, 0.5f, 1}}}, {});
        const MeshHandle realPillar = scene.addMesh(relief::surface(true, relief::kStones, 1000, 700));
        view.lighting.sunDirection = normalize(Vec3{0.8f, 0.55f, 0.35f});
        look({-0.6f, 0.7f, 2.6f}, {-0.3f, -0.2f, 0});
        const auto shot = [&](RenderPath path, MeshHandle mesh, MaterialHandle m, const char* name) {
            DrawItem floor = box({0, -1.1f, 0}, {8, 0.1f, 8}, 1, 1, 1);
            floor.entity = 77;
            floor.material = litGround;
            Image image = picture(path, {item(mesh, m), floor});
            image.writePpm(outPrefix + "_relief_lit_" + name + ".ppm");
            return image;
        };
        const auto apart = [&](const Image& a, const Image& b) {  // mean of the difference in steps of 255
            uint64_t sum = 0;
            for (size_t i = 0; i < a.rgba.size(); ++i) sum += static_cast<uint64_t>(std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i])));
            return static_cast<float>(sum) / static_cast<float>(a.rgba.size() / 4 * 3);
        };
        const RenderPath fwd = RenderPath::ClusteredForward, def = RenderPath::Deferred;
        const Image real = shot(fwd, realPillar, flat, "real"), without = shot(fwd, pillar, flat, "flat"), seen = shot(fwd, pillar, full, "relief");
        const Image realDeferred = shot(def, realPillar, flat, "real_deferred"), deferred = shot(def, pillar, full, "relief_deferred");
        const Image bare = shot(fwd, pillar, noOutline, "no_outline"), unshaded = shot(fwd, pillar, noShadow, "no_shadow");
        std::printf("  lit, against real bumps: without %.2f, relief %.2f, deferred %.2f; without outlines %.2f, without its own shadow %.2f\n", apart(without, real), apart(seen, real),
                    apart(deferred, realDeferred), apart(bare, real), apart(unshaded, real));
        CHECK(apart(seen, real) < apart(without, real) * 0.5f);
        CHECK(apart(deferred, realDeferred) < apart(without, real) * 0.5f);
        CHECK(apart(unshaded, real) > apart(seen, real) && apart(bare, real) > apart(seen, real));
        // off in the graphics settings is the same picture as off in the material
        for (const RenderPath path : {fwd, def}) {
            const Image offInMaterial = shot(path, pillar, noOutline, "off_material");
            quality.reliefSilhouettes = false;
            scene.setQuality(quality);
            const Image offInSettings = shot(path, pillar, full, "off_settings");
            quality.reliefSilhouettes = true;
            scene.setQuality(quality);
            const Image back = shot(path, pillar, full, "on_again");
            std::printf("  silhouettes off in the settings against off in the material: %.4f, on again: %.4f\n", apart(offInMaterial, offInSettings), apart(back, path == def ? deferred : seen));
            CHECK(apart(offInMaterial, offInSettings) < 0.01f && apart(back, path == def ? deferred : seen) < 0.01f);
        }
        quality.reliefShadows = false;
        scene.setQuality(quality);
        CHECK(apart(shot(fwd, pillar, full, "no_shadow_settings"), unshaded) < 0.01f);
        quality.reliefShadows = true;
        quality.reliefSteps = 0;  // no relief at all
        scene.setQuality(quality);
        const Image none = shot(fwd, pillar, full, "no_steps");
        std::printf("  without steps against without a relief: %.4f\n", apart(none, without));
        CHECK(apart(none, without) < 0.01f);
        quality.reliefSteps = 32;
        scene.setQuality(quality);
    }

    app.device().waitIdle();
    scene.destroyTarget(target);
    for (const MaterialHandle m : made) scene.destroyMaterial(m);
    scene.destroyShader(lit);
    scene.destroyShader(plain);
    scene.setAssetLoader({});
    scene.setQuality(before);
    scene.setShadowSettings(shadowsBefore);
    scene.setRenderPath(RenderPath::ClusteredForward);
}

// --relief-film=flat|bumps|relief|real[:first:end]: a camera around a pillar, a wall and a ground of stones, picture by picture, for judging
// by eye what numbers do not show (flicker, swimming): without a relief, with one without outlines, with outlines, the real bumps.
void filmRelief(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, const std::string& what) {
    constexpr int kFrames = 270;
    const std::string kind = what.substr(0, what.find(':'));
    int first = 0, end = kFrames;
    if (kind.size() < what.size()) std::sscanf(what.c_str() + kind.size(), ":%d:%d", &first, &end);
    AssetLoader loader;
    loader.texture = relief::texture;
    scene.setAssetLoader(loader);
    std::string error;
    me::shadergraph::Graph graph;
    CHECK(me::shadergraph::fromJson(me::editor::reliefGraph(), graph, &error));
    const ShaderHandle shader = scene.createShader(compileGraph(app.device().caps(), graph, "standard_relief"), &error);
    CHECK(shader != 0);
    const bool real = kind == "real", bumps = kind == "bumps" || kind == "relief";
    const auto material = [&](uint64_t map, bool cut, std::array<float, 4> edges) {
        MaterialFile file;
        const bool stones = map == relief::kStones;
        file.textures = {{"_BaseMap", stones ? relief::kStonesColor : relief::kBricksColor}, {"_BumpMap", stones ? relief::kStonesNormal : relief::kBricksNormal}, {"_HeightMap", map}};
        file.values = {{"_ReliefDepth", {bumps ? relief::kDepth : 0.0f, 0, 0, 0}}, {"_Silhouettes", {kind == "relief" ? 1.0f : 0.0f, 0, 0, 0}},
                       {"_CutEdges", {cut ? 1.0f : 0.0f, 0, 0, 0}}, {"_Edges", edges}, {"_Smoothness", {0.25f, 0, 0, 0}}};
        return scene.createMaterial(shader, file);
    };
    const MaterialHandle materials[] = {material(relief::kStones, true, {-10, 0, 10, 2}), material(relief::kBricks, true, {0, 0, 2, 2}), material(relief::kStones, false, {0, 0, 1, 1})};
    MeshData ground = relief::surface(false, real ? relief::kStones : 0, real ? 300 : 8, real ? 300 : 8);
    for (MeshVertex& v : ground.vertices) {  // laid down: up becomes away
        for (float* p : {v.position, v.normal}) {
            const float y = p[1], z = p[2];
            p[1] = z, p[2] = -y;
        }
    }
    buildMeshTangents(ground);
    computeBounds(ground);
    const MeshHandle meshes[] = {scene.addMesh(relief::surface(true, real ? relief::kStones : 0, real ? 700 : 96, real ? 450 : 8)),
                                 scene.addMesh(relief::surface(false, real ? relief::kBricks : 0, real ? 600 : 8, real ? 600 : 8)), scene.addMesh(ground)};
    std::vector<DrawItem> items;
    const auto put = [&](int what, Vec3 at) {
        DrawItem item = box(at, {1, 1, 1}, 1, 1, 1);
        item.entity = static_cast<uint32_t>(items.size()) + 1;
        item.mesh = meshes[what];
        item.material = materials[what];
        items.push_back(item);
    };
    put(0, {0, 1, 0});
    put(1, {-1.9f, 1, -0.7f});
    for (int z = -1; z <= 1; ++z)
        for (int x = -2; x <= 1; ++x) put(2, {static_cast<float>(x) * 2.0f + 0.6f, 0, static_cast<float>(z) * 2.0f});

    const uint32_t W = 640, H = 360;
    SceneView view;
    view.fovY = 0.85f;
    view.nearPlane = 0.05f;
    view.farPlane = 100.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunDirection = normalize(Vec3{0.55f, 0.6f, 0.75f});
    view.lighting.sunIntensity = 110000.0f;
    view.lighting.ambientIntensity = 22000.0f;
    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::TAA;
    scene.setQuality(quality);
    ShadowSettings shadows;
    shadows.distance = 15.0f;
    scene.setShadowSettings(shadows);
    scene.setRenderPath(RenderPath::Deferred);
    const SceneRenderer::TargetHandle target = scene.createTarget();
    scene.setTarget(target);
    scene.ensureTarget(W, H);
    for (int f = first - 8; f < end; ++f) {
        // around the pillar at eye level, along the wall at a flat angle, then low over the ground
        const float t = static_cast<float>(std::max(f, 0)) / static_cast<float>(kFrames - 1), low = relief::smooth(0.55f, 1.0f, t);
        const float angle = 1.35f - 2.1f * relief::smooth(0.0f, 1.0f, t);
        const Vec3 from{std::sin(angle) * 2.5f, 1.45f - 1.0f * low, std::cos(angle) * 2.5f}, to{-0.7f + 0.4f * low, 0.8f - 0.35f * low, -0.2f};
        view.cameraPosition = from;
        view.view = lookAt(from, to, {0, 1, 0});
        app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        if (f < first) continue;
        char name[32];
        std::snprintf(name, sizeof(name), "_%s_%04d.ppm", kind.c_str(), f);
        readback(app.device(), scene.colorImage(), W, H).writePpm(outPrefix + name);
    }
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(target);
    for (const MaterialHandle m : materials) scene.destroyMaterial(m);
    scene.destroyShader(shader);
    scene.setAssetLoader({});
}
