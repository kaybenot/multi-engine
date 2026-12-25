// What a view keeps of its last frame (bounds, drawing order, last transforms: docs/design/still-objects.md) never shows:
// after any change to the scene the items are drawn in the order, and give the picture, of a renderer that has drawn
// nothing before. Included by RenderTests.cpp, inside its anonymous namespace.

struct StillProbe : SceneRenderer {
    const std::vector<uint32_t>& moving() const { return movingItems_; }
};

void testStillObjects(AppWindow& app, SceneRenderer& shared, const std::string& outPrefix) {
    std::printf("still objects\n");
    (void)shared;
    const uint32_t W = 320, H = 180;
    StillProbe kept, fresh;
    std::string error;
    CHECK(kept.init(app.device(), ME_SHADER_DIR, &error));
    CHECK(fresh.init(app.device(), ME_SHADER_DIR, &error));

    MeshData ball = makeSphereMesh(0.5f, 24, 16);
    ball.lods.push_back({0.02f, makeSphereMesh(0.5f, 12, 8).indices, {}});
    ball.lods.back().parts.push_back({0, static_cast<uint32_t>(ball.lods.back().indices.size()), 0});
    MeshData bent = makeSphereMesh(0.4f, 20, 10);
    std::vector<MeshHandle> meshes = {0};
    std::vector<MaterialHandle> materials = {0};
    for (StillProbe* r : {&kept, &fresh}) {  // (the same handles in both)
        meshes.resize(1);
        materials.resize(1);
        for (const MeshData& m : {ball, makeSphereMesh(0.6f, 10, 6), bent}) meshes.push_back(r->addMesh(m));
        for (int i = 0; i < 3; ++i) materials.push_back(r->createMaterial(0, MaterialFile{}));
        materials.push_back(r->ghostMaterial());  // transparent: sorted by distance
        ShadowSettings shadows;
        shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
        shadows.fitToDepth = false;
        shadows.cacheLocalShadows = r == &kept;
        r->setShadowSettings(shadows);
    }
    const SceneRenderer::TargetHandle mirror = kept.createTarget();
    for (const SceneRenderer::TargetHandle t : {SceneRenderer::TargetHandle{0}, mirror}) {
        kept.setTarget(t);
        kept.ensureTarget(W, H);
    }

    uint32_t seed = 12345;  // (the same scene on every run)
    auto random = [&seed](float a, float b) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return a + (b - a) * static_cast<float>(seed & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    };
    auto pick = [&](size_t n) { return std::min(static_cast<size_t>(random(0, 1) * static_cast<float>(n)), n - 1); };
    uint32_t nextEntity = 1;
    auto make = [&] {
        const float size = random(0.4f, 1.6f);
        DrawItem item = box({random(-14, 14), random(0, 1.5f), random(-30, 4)}, {size, size, size}, random(0, 1), random(0, 1), random(0, 1));
        item.mesh = meshes[pick(3)];
        item.material = materials[pick(materials.size())];
        item.instance.yaw = random(0, 6);
        item.entity = nextEntity++;
        return item;
    };
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {80, 0.1f, 80}, 0.7f, 0.7f, 0.7f)};
    for (int i = 0; i < 300; ++i) items.push_back(make());

    float time = 0.0f;
    auto viewAt = [&](bool back) {
        SceneView view;
        view.cameraPosition = {2.0f * std::sin(time), 3, 8 - time};
        view.view = lookAt(view.cameraPosition, view.cameraPosition + Vec3{0.2f, -0.3f, back ? 1.0f : -1.0f}, {0, 1, 0});
        view.fovY = 1.0f;
        view.nearPlane = 0.1f;
        view.farPlane = 200.0f;
        view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
        view.drawGrid = false;
        view.time = time;
        view.deltaTime = 1.0f / 60.0f;
        view.lighting.sunIntensity = 50000.0f;
        view.lighting.ambientIntensity = 20000.0f;
        for (int i = 0; i < 2; ++i) {
            SceneLight l;
            l.id = static_cast<uint64_t>(i + 1);
            l.type = LightType::Point;
            l.position = {i ? 4.0f : -4.0f, 4.0f, -6.0f};
            l.intensity = 2000000.0f;
            l.range = 14.0f;
            l.castShadows = true;
            view.lighting.lights.push_back(l);
        }
        return view;
    };
    // One thing after another happens to the scene, in some steps nothing.
    auto change = [&](int step) {
        time += 0.05f;
        const size_t i = 1 + pick(items.size() - 1);
        switch (step % 11) {
            case 0: items.insert(items.begin() + static_cast<std::ptrdiff_t>(i), make()); break;
            case 1: items.erase(items.begin() + static_cast<std::ptrdiff_t>(i)); break;
            case 2: items[i].mesh = meshes[pick(3)]; break;
            case 3: items[i].material = materials[pick(materials.size())]; break;
            case 4:
                for (int k = 0; k < 20; ++k) items[1 + pick(items.size() - 1)].instance.position[0] += 0.3f;
                break;
            case 5: std::swap(items[i], items[1 + pick(items.size() - 1)]); break;
            case 6: break;
            case 7:  // vertices of its own, for some steps
                items[i].mesh = meshes[3];
                items[i].vertices = bent.vertices.data();
                items[i].vertexCount = static_cast<uint32_t>(bent.vertices.size());
                items[i].boundsMin = bent.boundsMin;
                items[i].boundsMax = bent.boundsMax;
                break;
            case 8:
                items[i].instance.tint = packTint(1.0f, random(0, 1), 1.0f);
                items[i].castShadows = !items[i].castShadows;
                items[i].instance.scale[1] *= 1.2f;
                break;
            case 9:  // a part of the world goes, another comes
                items.erase(items.begin() + 40, items.begin() + 70);
                for (int k = 0; k < 30; ++k) items.push_back(make());
                break;
            default:
                for (DrawItem& item : items) item.vertices = nullptr, item.vertexCount = 0;
                break;
        }
    };
    auto draw = [&](SceneRenderer& r, const SceneView& view) { app.device().immediate([&](rhi::CommandList& cmd) { r.render(cmd, 0, view, items); }); };
    auto sameItems = [&] {
        const std::span<const DrawItem> a = kept.frameItems(), b = fresh.frameItems();
        if (a.size() != b.size() || a.size() != items.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].entity != b[i].entity || a[i].mesh != b[i].mesh || a[i].material != b[i].material || a[i].lod != b[i].lod ||
                std::memcmp(&a[i].instance, &b[i].instance, offsetof(SceneInstance, highlight)) != 0)
                return false;
        return true;
    };

    QualityLevel quality;
    quality.antiAliasing = AntiAliasing::None;  // (no history, no jitter)
    kept.setQuality(quality);
    fresh.setQuality(quality);
    int step = 0;
    for (const GpuWork culling : {GpuWork::Off, GpuWork::On})
        for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
            for (StillProbe* r : {&kept, &fresh}) {
                r->setGpuCulling(culling);
                r->setOcclusionCulling(culling);
                r->setRenderPath(path);
            }
            uint32_t off = 0, orders = 0;
            int maxDiff = 0;
            for (int k = 0; k < 11; ++k) {
                change(step++);
                for (const bool back : {true, false}) {
                    const SceneView view = viewAt(back);
                    kept.setTarget(back ? mirror : 0);
                    draw(kept, view);
                    const SceneRenderer::TargetHandle target = fresh.createTarget();
                    fresh.setTarget(target);
                    fresh.ensureTarget(W, H);
                    draw(fresh, view);
                    if (!sameItems()) ++orders;
                    const Image a = readback(app.device(), kept.colorImage(), W, H), b = readback(app.device(), fresh.colorImage(), W, H);
                    const uint32_t differs = differingPixels(a, b, maxDiff);
                    if (differs && !off) {
                        a.writePpm(outPrefix + "_still_kept.ppm");
                        b.writePpm(outPrefix + "_still_fresh.ppm");
                    }
                    off += differs;
                    app.device().waitIdle();
                    fresh.setTarget(0);
                    fresh.destroyTarget(target);
                }
            }
            std::printf("  GPU culling %s, %s: %u pixels differ, %u of 22 drawing orders\n", culling == GpuWork::On ? "on" : "off",
                        path == RenderPath::Deferred ? "deferred" : "forward", off, orders);
            CHECK(off == 0);
            CHECK(orders == 0);
        }

    // motion vectors: exactly the entities whose transform is not the last frame's, in drawing order
    quality.antiAliasing = AntiAliasing::TAA;
    kept.setQuality(quality);
    kept.setTarget(0);
    draw(kept, viewAt(false));
    uint32_t wrong = 0;
    size_t moved = 0;
    for (int k = 0; k < 22; ++k) {
        std::map<uint32_t, std::pair<MeshHandle, SceneInstance>> last;
        for (const DrawItem& item : items) last[item.entity] = {item.mesh, item.instance};
        change(step++);
        draw(kept, viewAt(false));
        std::vector<uint32_t> expected;
        const std::span<const DrawItem> drawn = kept.frameItems();
        for (uint32_t i = 0; i < drawn.size(); ++i) {
            const auto it = last.find(drawn[i].entity);
            if (!drawn[i].entity || it == last.end() || it->second.first != drawn[i].mesh) continue;
            const SceneInstance &a = it->second.second, &b = drawn[i].instance;
            if (std::memcmp(a.position, b.position, sizeof(a.position)) != 0 || std::memcmp(a.scale, b.scale, sizeof(a.scale)) != 0) expected.push_back(i);
        }
        moved += expected.size();
        if (expected != kept.moving()) ++wrong;
    }
    std::printf("  %zu objects moved, wrong in %u of 22 frames\n", moved, wrong);
    CHECK(moved > 0);
    CHECK(wrong == 0);
    app.device().waitIdle();
    kept.shutdown();
    fresh.shutdown();
}
