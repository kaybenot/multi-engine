// Included by RenderTests.cpp (needs its Image, readback, compileGraph and CHECK).
// The sun's shadows against rays: small scenes that are hard for a shadow map, each drawn with and without shadows. Their ratio
// is how much of the sun the renderer lets through at a pixel; rays from the same place through the same triangles say how
// much it is. Two kinds of errors: light where there is none ("leak": behind a thin door, along its frame) and shadow on what
// is lit ("acne": ground under a low sun, round things, bumps).
namespace {
struct SunScene {
    const char* name;
    MeshData mesh;
    Vec3 eye, target, sun;
    float leak;  // at most so much of the light that shadows should keep out comes through
    float acne;  // at most so much of the light that is there is missing
    bool bumpy = false;
    uint32_t resolution = 2048;
};

void sunBox(MeshData& m, Vec3 lo, Vec3 hi) {
    const Vec3 size{hi.x - lo.x, hi.y - lo.y, hi.z - lo.z};
    const MeshData cube = makeCubeMesh();
    Vec3 a{1e9f, 1e9f, 1e9f}, b{-1e9f, -1e9f, -1e9f};
    for (const MeshVertex& v : cube.vertices) {
        a = {std::min(a.x, v.position[0]), std::min(a.y, v.position[1]), std::min(a.z, v.position[2])};
        b = {std::max(b.x, v.position[0]), std::max(b.y, v.position[1]), std::max(b.z, v.position[2])};
    }
    const uint32_t first = static_cast<uint32_t>(m.vertices.size());
    for (MeshVertex v : cube.vertices) {
        v.position[0] = lo.x + (v.position[0] - a.x) / (b.x - a.x) * size.x;
        v.position[1] = lo.y + (v.position[1] - a.y) / (b.y - a.y) * size.y;
        v.position[2] = lo.z + (v.position[2] - a.z) / (b.z - a.z) * size.z;
        m.vertices.push_back(v);
    }
    for (uint32_t i : cube.indices) m.indices.push_back(first + i);
}

// Ground with smooth hills, its normals smooth as well.
void sunHills(MeshData& m, float half, int cells, float height, float wave) {
    const uint32_t first = static_cast<uint32_t>(m.vertices.size());
    for (int z = 0; z <= cells; ++z)
        for (int x = 0; x <= cells; ++x) {
            const float px = half * (2.0f * float(x) / float(cells) - 1.0f), pz = half * (2.0f * float(z) / float(cells) - 1.0f);
            MeshVertex v{};
            v.position[0] = px;
            v.position[1] = height * std::sin(px * wave) * std::cos(pz * wave * 0.8f);
            v.position[2] = pz;
            const Vec3 n = normalize(Vec3{-height * wave * std::cos(px * wave) * std::cos(pz * wave * 0.8f), 1.0f, height * wave * 0.8f * std::sin(px * wave) * std::sin(pz * wave * 0.8f)});
            v.normal[0] = n.x;
            v.normal[1] = n.y;
            v.normal[2] = n.z;
            v.color = 0xFFFFFFFF;
            m.vertices.push_back(v);
        }
    const uint32_t row = static_cast<uint32_t>(cells + 1);
    for (uint32_t z = 0; z < static_cast<uint32_t>(cells); ++z)
        for (uint32_t x = 0; x < static_cast<uint32_t>(cells); ++x) {
            const uint32_t a = first + z * row + x, b = a + row;
            for (uint32_t i : {a, b, a + 1, a + 1, b, b + 1}) m.indices.push_back(i);
        }
}

struct SunTriangles {
    struct T {
        Vec3 a, e, f;
    };
    std::vector<T> triangles;
    explicit SunTriangles(const MeshData& m) {
        auto at = [&](uint32_t i) { return Vec3{m.vertices[i].position[0], m.vertices[i].position[1], m.vertices[i].position[2]}; };
        for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
            const Vec3 a = at(m.indices[i]), b = at(m.indices[i + 1]), c = at(m.indices[i + 2]);
            triangles.push_back({a, b - a, c - a});
        }
    }
    // The nearest hit along o + t d after `from` (any: the first found), or a negative number.
    float hit(Vec3 o, Vec3 d, float from, bool any, size_t* which = nullptr) const {
        float best = -1.0f;
        for (size_t i = 0; i < triangles.size(); ++i) {
            const T& t = triangles[i];
            const Vec3 p = cross(d, t.f);
            const float det = dot(t.e, p);
            if (std::abs(det) < 1e-12f) continue;
            const Vec3 s = o - t.a;
            const float u = dot(s, p) / det;
            if (u < 0.0f || u > 1.0f) continue;
            const Vec3 q = cross(s, t.e);
            const float v = dot(d, q) / det;
            if (v < 0.0f || u + v > 1.0f) continue;
            const float at = dot(t.f, q) / det;
            if (at <= from || (best >= 0.0f && at >= best)) continue;
            best = at;
            if (which) *which = i;
            if (any) return best;
        }
        return best;
    }
};
}  // namespace

void testSunShadows(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix, bool compat) {
    std::printf("the sun's shadows against rays\n");
    const int W = 320, H = 180;
    scene.ensureTarget(static_cast<uint32_t>(W), static_cast<uint32_t>(H));
    std::string error;
    MaterialHandle plain = 0, bumps = 0;
    {
        using namespace me::shadergraph;
        Graph g = makeDefaultGraph(MaterialModel::Lit);
        g.find(g.master(false))->values[3] = {0.0f, 0, 0, 0};
        plain = scene.createMaterial(scene.createShader(compileGraph(app.device().caps(), g, "sun_plain"), &error), MaterialFile{});
        const NodeId noise = g.add("proc.simplenoise", 0, 0), normal = g.add("art.normalfromheight", 0, 0);
        g.find(normal)->values[1] = {0.06f, 0, 0, 0};
        CHECK(g.connect(noise, 0, normal, 0));
        CHECK(g.connect(normal, 0, g.master(false), 1));
        bumps = scene.createMaterial(scene.createShader(compileGraph(app.device().caps(), g, "sun_bumps"), &error), MaterialFile{});
        CHECK(plain != 0 && bumps != 0);
    }
    auto sunAt = [](float height, float compass) {  // degrees
        const float h = height * 3.14159265f / 180.0f, c = compass * 3.14159265f / 180.0f;
        return Vec3{std::cos(h) * std::sin(c), std::sin(h), std::cos(h) * std::cos(c)};
    };
    std::vector<SunScene> scenes;
    {
        // a thick wall with a row of doorways, a thin door in each near the outer side; the sun outside, behind the wall,
        // almost along the wall's openings: their sides take it at a grazing angle, and only the doors keep it out
        MeshData m;
        sunBox(m, {-12, -0.2f, -8}, {12, 0, 30});
        sunBox(m, {-12, 2.4f, -0.8f}, {12, 5, 0});
        for (int i = -5; i <= 6; ++i) sunBox(m, {float(i) * 2.0f - 1.3f, 0, -0.8f}, {float(i) * 2.0f - 0.7f, 2.4f, 0});
        sunBox(m, {-12, 0, -0.62f}, {12, 2.41f, -0.57f});  // the doors
        scenes.push_back({"thin doors, near", m, {1.2f, 1.4f, 1.6f}, {-0.6f, 1.2f, -0.5f}, sunAt(55, 168), 0.002f, 0.002f});
        scenes.push_back({"thin doors, a coarse map", m, {7, 1.6f, 6}, {1, 1.2f, -0.5f}, sunAt(55, 168), 0.004f, 0.002f, false, 512});
    }
    {
        // posts and thin walls on flat ground
        MeshData m;
        sunBox(m, {-80, -0.2f, -80}, {80, 0, 80});
        for (int i = -3; i <= 3; ++i) sunBox(m, {float(i) * 3.0f - 0.1f, 0, -0.1f}, {float(i) * 3.0f + 0.1f, 2, 0.1f});
        for (int i = -2; i <= 2; ++i) sunBox(m, {float(i) * 4.0f, 0, -8}, {float(i) * 4.0f + 0.04f, 1.5f, -4});
        scenes.push_back({"flat ground, sun at 4 degrees", m, {2, 1.7f, 14}, {0, 0.5f, 0}, sunAt(4, 60), 0.002f, 0.012f});
        scenes.push_back({"flat ground, sun at 15 degrees", m, {2, 1.7f, 14}, {0, 0.5f, 0}, sunAt(15, 60), 0.002f, 0.002f, false, 512});
        scenes.push_back({"flat ground, bumps in its normals", m, {2, 1.7f, 14}, {0, 0.5f, 0}, sunAt(15, 60), 0.002f, 0.002f, true});
    }
    {
        MeshData m;
        sunHills(m, 40, 28, 1.2f, 0.35f);
        scenes.push_back({"hills, sun at 8 degrees", m, {0, 4, 24}, {0, 0, 0}, sunAt(8, 70), 0.025f, 0.002f});
        scenes.push_back({"hills, sun at 25 degrees", m, {0, 4, 24}, {0, 0, 0}, sunAt(25, 70), 0.002f, 0.002f, false, 512});
    }
    {
        MeshData m;
        sunBox(m, {-20, -1.2f, -20}, {20, -1, 20});
        const MeshData ball = makeSphereMesh(1.0f, 20, 10);
        for (int k = 0; k < 2; ++k) {
            const uint32_t first = static_cast<uint32_t>(m.vertices.size());
            for (MeshVertex v : ball.vertices) {
                v.position[0] += k ? 1.7f : -0.8f;
                v.position[2] += k ? -1.5f : 0.0f;
                m.vertices.push_back(v);
            }
            for (uint32_t i : ball.indices) m.indices.push_back(first + i);
        }
        scenes.push_back({"balls with few sides", m, {1, 1, 5}, {0, -0.2f, 0}, sunAt(30, 100), 0.003f, 0.003f, false, 512});
    }

    {
        // a bush: leaves a few millimeters thick, turned every way
        MeshData m;
        sunBox(m, {-20, -0.2f, -20}, {20, 0, 20});
        uint32_t seed = 7;
        auto random = [&] { return float((seed = seed * 1664525u + 1013904223u) >> 8) / float(1u << 24); };
        for (int i = 0; i < 260; ++i) {
            MeshData leaf;
            sunBox(leaf, {-0.09f, -0.002f, -0.05f}, {0.09f, 0.002f, 0.05f});
            const float a = random() * 6.283f, height = random() * 2.0f - 1.0f;
            const Vec3 n{std::sqrt(1.0f - height * height) * std::cos(a), height, std::sqrt(1.0f - height * height) * std::sin(a)};
            const Vec3 t = normalize(cross(n, {0.31f, 0.2f, 0.93f})), b = cross(t, n);
            const Vec3 at{random() * 1.6f - 0.8f, 0.1f + random() * 1.5f, random() * 1.6f - 0.8f};
            const uint32_t first = static_cast<uint32_t>(m.vertices.size());
            for (MeshVertex v : leaf.vertices) {
                const Vec3 p = at + t * v.position[0] + n * v.position[1] + b * v.position[2], o = t * v.normal[0] + n * v.normal[1] + b * v.normal[2];
                v.position[0] = p.x, v.position[1] = p.y, v.position[2] = p.z;
                v.normal[0] = o.x, v.normal[1] = o.y, v.normal[2] = o.z;
                m.vertices.push_back(v);
            }
            for (uint32_t i2 : leaf.indices) m.indices.push_back(first + i2);
        }
        scenes.push_back({"leaves", m, {1.2f, 1.3f, 2.6f}, {0, 0.8f, 0}, sunAt(35, 110), 0.003f, 0.002f});
    }

    SceneView view;
    view.fovY = 1.0472f;
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, float(W) / float(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 100000.0f;
    view.lighting.ambientIntensity = 0.0f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 14.5f;
    QualityLevel q;
    q.antiAliasing = AntiAliasing::None;
    scene.setQuality(q);
    auto linear = [](uint8_t v) {
        const float s = float(v) / 255.0f;
        return s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
    };
    struct Filter {
        const char* name;
        ShadowFilter filter;
        float angle;
    };
    float leaks[3] = {}, acnes[3] = {};
    const Filter filters[] = {{"PCF", ShadowFilter::HardwarePCF, 0.53f}, {"PCSS", ShadowFilter::PCSS, 0.53f}, {"PCSS, 2 degrees", ShadowFilter::PCSS, 2.0f}};
    for (SunScene& s : scenes) {
        computeBounds(s.mesh);
        const MeshHandle mesh = scene.addMesh(s.mesh);
        DrawItem item;
        item.instance.scale[0] = item.instance.scale[1] = item.instance.scale[2] = 1.0f;
        item.instance.tint = packTint(0.8f, 0.8f, 0.8f);
        item.mesh = mesh;
        item.material = s.bumpy ? bumps : plain;
        const std::vector<DrawItem> items = {item};
        view.cameraPosition = s.eye;
        view.view = lookAt(s.eye, s.target, {0, 1, 0});
        view.lighting.sunDirection = normalize(s.sun);
        auto picture = [&](const ShadowSettings& shadows) {
            scene.setShadowSettings(shadows);
            view.cut = true;
            for (int i = 0; i < 8; ++i) {  // (the cascades follow what the camera sees)
                view.time += 1.0f / 60.0f;
                view.deltaTime = 1.0f / 60.0f;
                app.pollEvents({});
                app.beginUi();
                app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
                view.cut = false;
            }
            return readback(app.device(), scene.colorImage(), static_cast<uint32_t>(W), static_cast<uint32_t>(H));
        };
        ShadowSettings off;
        off.enabled = false;
        const Image open = picture(off);

        // rays: the sun's visibility in every pixel, from the middle of the pixel to 8 places on its disc
        const SunTriangles soup(s.mesh);
        const Vec3 f = normalize(s.target - s.eye), r = normalize(cross(f, {0, 1, 0})), u = cross(r, f);
        const Vec3 sun = normalize(s.sun), side = normalize(cross(sun, {0.3f, 0.1f, 0.9f})), up = cross(side, sun);
        std::vector<float> truth[3];
        for (int k = 0; k < 3; ++k) truth[k].assign(size_t(W) * size_t(H), -1.0f);
        auto rows = [&](int from) {
            const float tangent = std::tan(view.fovY * 0.5f);
            for (int y = from; y < H; y += 4)
                for (int x = 0; x < W; ++x) {
                    const float sx = (2.0f * (float(x) + 0.5f) / float(W) - 1.0f) * tangent * float(W) / float(H), sy = (1.0f - 2.0f * (float(y) + 0.5f) / float(H)) * tangent;
                    const Vec3 d = normalize(f + r * sx + u * sy);
                    size_t which = 0;
                    const float t = soup.hit(s.eye, d, 0.05f, false, &which);
                    if (t < 0.0f || t > 60.0f) continue;
                    Vec3 n = normalize(cross(soup.triangles[which].e, soup.triangles[which].f));
                    if (dot(n, d) > 0.0f) n = n * -1.0f;
                    if (dot(n, sun) < 0.03f) continue;  // (turned away: no light with or without a shadow)
                    const Vec3 p = s.eye + d * t + n * 0.002f;
                    const size_t at = size_t(y) * size_t(W) + size_t(x);
                    for (int k = 0; k < 3; k += 2) {
                        const float radius = std::tan(filters[k].angle * 0.5f * 3.14159265f / 180.0f);
                        float seen = 0.0f;
                        for (int i = 0; i < 8; ++i) {
                            const float a = 2.399963f * float(i), w = radius * std::sqrt((float(i) + 0.5f) / 8.0f);
                            if (soup.hit(p, normalize(sun + side * (std::cos(a) * w) + up * (std::sin(a) * w)), 0.0f, true) < 0.0f) seen += 0.125f;
                        }
                        truth[k][at] = seen;
                    }
                    truth[1][at] = truth[0][at];
                }
        };
        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i) threads.emplace_back(rows, i);
        for (std::thread& t : threads) t.join();

        for (int k = 0; k < 3; ++k) {
            ShadowSettings on;
            on.filter = filters[k].filter;
            on.sunAngle = filters[k].angle;
            on.cascadeResolution = s.resolution;
            const Image img = picture(on);
            double leak = 0, acne = 0, light = 0, shade = 0;
            Image errors = img;
            for (int y = 2; y < H - 2; ++y)
                for (int x = 2; x < W - 2; ++x) {
                    const size_t at = size_t(y) * size_t(W) + size_t(x);
                    if (truth[k][at] < 0.0f) continue;
                    // (what the pixels around have is no error: edges a little off)
                    float lo = 1.0f, hi = 0.0f;
                    for (int j = -2; j <= 2; ++j)
                        for (int i = -2; i <= 2; ++i) {
                            const float v = truth[k][at + size_t(j * W + i)];
                            if (v < 0.0f) continue;
                            lo = std::min(lo, v);
                            hi = std::max(hi, v);
                        }
                    const float full = linear(open.rgba[at * 4 + 1]);
                    if (full < 0.004f) continue;
                    const float through = std::min(linear(img.rgba[at * 4 + 1]) / full, 1.0f);
                    float tooBright = std::max(through - hi, 0.0f), tooDark = std::max(lo - through, 0.0f);
                    if (tooBright < 0.03f) tooBright = 0.0f;  // (8 bits a channel)
                    if (tooDark < 0.03f) tooDark = 0.0f;
                    leak += tooBright * full;  // (as bright as it is seen)
                    acne += tooDark * full;
                    light += truth[k][at] * full;
                    shade += (1.0f - truth[k][at]) * full;
                    errors.rgba[at * 4] = static_cast<uint8_t>(255.0f * tooBright);
                    errors.rgba[at * 4 + 1] = static_cast<uint8_t>(60.0f * truth[k][at]);
                    errors.rgba[at * 4 + 2] = static_cast<uint8_t>(255.0f * tooDark);
                }
            leak /= std::max(shade, 1e-6);
            acne /= std::max(light, 1e-6);
            std::printf("  %-36s %-16s leaks %.4f, dark on what is lit %.4f\n", s.name, filters[k].name, leak, acne);
            std::string file = outPrefix + "_sun_" + std::to_string(&s - scenes.data()) + "_" + std::to_string(k);
            img.writePpm(file + ".ppm");
            errors.writePpm(file + "_errors.ppm");
            CHECK(leak < s.leak * (compat ? 3.0f : 1.0f));  // (two cascades in place of four)
            CHECK(acne < s.acne * (compat ? 3.0f : 1.0f));
            leaks[k] += float(leak);
            acnes[k] += float(acne);
        }
    }
    for (int k = 0; k < 3; ++k) std::printf("  all: %-16s leaks %.4f, dark on what is lit %.4f\n", filters[k].name, leaks[k] / float(scenes.size()), acnes[k] / float(scenes.size()));
    scene.setShadowSettings(ShadowSettings{});
    scene.destroyMaterial(plain);
    scene.destroyMaterial(bumps);
}
