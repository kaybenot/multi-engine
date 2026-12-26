// Blend shapes on the GPU (docs/design/blend-shapes.md) against the same mesh with the shapes applied on the CPU: plain and with
// bones, forward and deferred, culled on the CPU and the GPU, with shadows of the sun and of a lamp. Then motion vectors, and that
// what has no shape at work costs nothing. Included by RenderTests.cpp, inside its anonymous namespace.

// A ball with a nose that grows, a belly that swells, a wave over all of it, and one that moves it as a whole. The changes of the
// normals come from buildShapeNormals().
MeshData shapedBall(bool bones) {
    MeshData mesh = makeSphereMesh(0.7f, 48, 32);
    const auto add = [&](const char* name, auto&& by) {
        BlendShape shape;
        shape.name = name;
        for (uint32_t v = 0; v < mesh.vertices.size(); ++v) {
            const float* p = mesh.vertices[v].position;
            const Vec3 d = by(Vec3{p[0], p[1], p[2]});
            if (lengthSq(d) < 1e-10f) continue;
            BlendShapeDelta delta;
            delta.vertex = v;
            delta.position[0] = d.x, delta.position[1] = d.y, delta.position[2] = d.z;
            shape.deltas.push_back(delta);
        }
        mesh.shapes.push_back(std::move(shape));
    };
    add("nose", [](Vec3 p) { return Vec3{0, 0, std::max(0.0f, 1.0f - lengthSq(Vec3{p.x, p.y - 0.1f, p.z - 0.7f}) * 12.0f) * 0.5f}; });
    add("belly", [](Vec3 p) { return Vec3{p.x, 0, p.z} * (std::max(0.0f, 0.3f - std::fabs(p.y + 0.2f)) * 2.0f); });
    add("wave", [](Vec3 p) { return Vec3{0.12f * std::sin(p.y * 14.0f), 0, 0}; });
    buildShapeNormals(mesh);
    add("slide", [](Vec3) { return Vec3{1.0f, 0.25f, 0}; });
    if (bones) {  // two bones by height
        mesh.boneCount = 2;
        for (const MeshVertex& v : mesh.vertices) {
            const uint16_t upper = static_cast<uint16_t>(std::clamp((v.position[1] + 0.4f) / 0.8f, 0.0f, 1.0f) * 65535.0f);
            mesh.skin.push_back(SkinVertex{{0, 1, 0, 0}, {static_cast<uint16_t>(65535 - upper), upper, 0, 0}});
        }
    }
    return mesh;
}

void testBlendShapes(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("blend shapes\n");
    constexpr int kBalls = 10;
    const uint32_t W = 480, H = 270;
    // what each of them has: some shapes, others none
    const auto weightsOf = [](int k) {
        const float a = static_cast<float>(k);
        return std::vector<float>{k % 5 == 4 ? 0.0f : 0.25f * static_cast<float>(1 + k % 4), k % 5 == 4 || k % 2 ? 0.0f : 0.8f, k % 5 == 4 || k % 3 ? 0.0f : -0.5f + 0.1f * a, 0.0f};
    };
    const float bent[24] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.8f, -0.6f, 0, 0.1f, 0.6f, 0.8f, 0, 0, 0, 0, 1, 0.15f};

    SceneView view;
    view.cameraPosition = {0, 4, 8};
    view.view = lookAt(view.cameraPosition, {0, 0.5f, 0}, {0, 1, 0});
    view.fovY = 1.0f;
    view.nearPlane = 0.1f;
    view.farPlane = 200.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 15000.0f;
    SceneLight lamp;
    lamp.id = 7001;
    lamp.type = LightType::Spot;
    lamp.position = {-4, 5, 4};
    lamp.direction = normalize(Vec3{1, -1.2f, -1});
    lamp.intensity = 4.0e6f;
    lamp.range = 16;
    lamp.castShadows = true;
    view.lighting.lights.push_back(lamp);
    ShadowSettings shadows;
    shadows.cascadeUpdate = CascadeUpdate::EveryFrame;
    shadows.fitToDepth = false;
    scene.setShadowSettings(shadows);
    const auto freshTarget = [&] {
        const SceneRenderer::TargetHandle t = scene.createTarget();
        scene.setTarget(t);
        scene.ensureTarget(W, H);
        return t;
    };
    const auto dropTarget = [&](SceneRenderer::TargetHandle t) {
        app.device().waitIdle();
        scene.setTarget(0);
        scene.destroyTarget(t);
    };
    const DrawItem floor = box({0, -0.1f, 0}, {40, 0.1f, 40}, 0.8f, 0.8f, 0.8f);

    enum class Mode { Applied, Shaped, Stored };
    for (const bool bones : {false, true}) {
        const MeshData ball = shapedBall(bones);
        MeshData plain = ball;
        plain.shapes.clear();
        const MeshHandle shaped = scene.addMesh(ball), without = scene.addMesh(plain);
        CHECK(scene.meshShapes(shaped) && scene.meshShapes(shaped)->set->names.size() == 4 && !scene.meshShapes(without));
        std::vector<MeshHandle> applied;
        for (int k = 0; k < kBalls; ++k) {
            MeshData m = ball;
            applyShapes(m, weightsOf(k));
            m.shapes.clear();
            applied.push_back(scene.addMesh(m));
        }
        const auto itemsOf = [&](Mode mode) {
            std::vector<DrawItem> items = {floor};
            for (int k = 0; k < kBalls; ++k) {
                DrawItem item = box({(static_cast<float>(k % 5) - 2.0f) * 2.1f, 0.9f, static_cast<float>(k / 5) * 2.4f - 1.4f}, {1, 1, 1}, 0.9f, 0.5f + 0.04f * static_cast<float>(k), 0.4f);
                item.instance.yaw = 0.3f * static_cast<float>(k);
                item.entity = static_cast<uint32_t>(100 + k);
                item.mesh = mode == Mode::Applied ? applied[static_cast<size_t>(k)] : mode == Mode::Shaped ? shaped : without;
                item.boundsMin = {-1, -1, -1}, item.boundsMax = {1, 1, 1};
                if (bones) item.bones = bent, item.boneCount = 2;
                if (mode == Mode::Shaped) {
                    std::vector<ActiveBlendShape> active;
                    const std::vector<float> weights = weightsOf(k);
                    for (uint32_t s = 0; s < weights.size(); ++s)
                        if (weights[s] != 0.0f) active.push_back({s, weights[s]});
                    CHECK((scene.setBlendShapes(item, active) != nullptr) == !active.empty());
                }
                items.push_back(item);
            }
            return items;
        };
        for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
            QualityLevel quality;
            quality.antiAliasing = AntiAliasing::None;
            scene.setRenderPath(path);
            scene.setQuality(quality);
            const SceneRenderer::TargetHandle target = freshTarget();
            RenderStats stats;
            const auto run = [&](Mode mode, GpuWork culling) {
                scene.setGpuCulling(culling);
                const std::vector<DrawItem> items = itemsOf(mode);
                for (int f = 0; f < 3; ++f) app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
                stats = scene.stats();
                return readback(app.device(), scene.colorImage(), W, H);
            };
            run(Mode::Applied, GpuWork::Off);
            const Image reference = run(Mode::Applied, GpuWork::Off);
            const std::string name = std::string(bones ? "bones" : "plain") + (path == RenderPath::Deferred ? "_deferred" : "_forward");
            reference.writePpm(outPrefix + "_shapes_" + name + "_reference.ppm");
            int most = 0;
            const uint32_t visible = differingPixels(reference, run(Mode::Stored, GpuWork::Off), most);
            CHECK(visible > W * H / 50);  // it is something one sees
            const RenderStats storedStats = stats;
            // (they share a palette: posed once)
            CHECK(stats.shapedMeshes == 0 && stats.activeShapes == 0 && stats.skinnedMeshes == (bones ? 1u : 0u));
            for (const GpuWork culling : {GpuWork::Off, GpuWork::On}) {
                const Image image = run(Mode::Shaped, culling);
                image.writePpm(outPrefix + "_shapes_" + name + (culling == GpuWork::On ? "_gpu.ppm" : "_cpu.ppm"));
                const uint32_t off = differingPixels(reference, image, most);
                std::printf("  %s, GPU culling %s: %u of %u pixels differ (max %d); %u with shapes, %u shapes\n", name.c_str(), culling == GpuWork::On ? "on" : "off", off, visible, most,
                            stats.shapedMeshes, stats.activeShapes);
                CHECK(off < W * H / 500);
                CHECK(stats.shapedMeshes == 8 && stats.activeShapes > 8);  // two of ten have none at work
                CHECK(stats.skinnedMeshes == (bones ? 9u : 8u) && stats.triangles == storedStats.triangles);
            }
            dropTarget(target);
        }
    }

    scene.setRenderPath(RenderPath::ClusteredForward);

    // Motion vectors: a shape that moves all of a mesh looks in TAA and motion blur like an object that moves.
    {
        const MeshData ball = shapedBall(false);
        MeshData plain = ball;
        plain.shapes.clear();
        const MeshHandle shaped = scene.addMesh(ball), without = scene.addMesh(plain);
        QualityLevel quality;
        quality.antiAliasing = AntiAliasing::TAA;
        scene.setQuality(quality);
        scene.setGpuCulling(GpuWork::Off);
        view.environment.motionBlur.intensity = 1.0f;
        enum class Motion { Object, Shape, None };
        const auto run = [&](Motion motion) {
            const SceneRenderer::TargetHandle target = freshTarget();
            for (int f = 0; f < 12; ++f) {
                const float w = -1.0f + 0.12f * static_cast<float>(f);
                std::vector<DrawItem> items = {floor};
                DrawItem item = box({0, 1.0f, 2.0f}, {1.5f, 1.5f, 1.5f}, 0.9f, 0.5f, 0.4f);
                item.entity = 100;
                if (motion == Motion::Object) {
                    item.mesh = without;
                    item.instance.position[0] = 1.5f * w;
                    item.instance.position[1] = 1.0f + 0.25f * 1.5f * w;
                } else {
                    item.mesh = shaped;
                    if (motion == Motion::None) item.entity = 0;  // (no entity: no motion vectors)
                    const ActiveBlendShape active{3, w};
                    scene.setBlendShapes(item, std::span(&active, 1));
                }
                items.push_back(item);
                app.device().immediate([&](rhi::CommandList& cmd) { scene.render(cmd, static_cast<uint32_t>(f % 2), view, items); });
            }
            const Image image = readback(app.device(), scene.colorImage(), W, H);
            dropTarget(target);
            return image;
        };
        const Image object = run(Motion::Object), shape = run(Motion::Shape), none = run(Motion::None);
        object.writePpm(outPrefix + "_shapes_motion_object.ppm");
        shape.writePpm(outPrefix + "_shapes_motion_shape.ppm");
        none.writePpm(outPrefix + "_shapes_motion_none.ppm");
        int most = 0;
        const uint32_t off = differingPixels(object, shape, most);
        int mostNone = 0;
        const uint32_t missing = differingPixels(object, none, mostNone);
        std::printf("  motion: %u pixels differ from an object that moves (max %d), %u without motion vectors (max %d)\n", off, most, missing, mostNone);
        CHECK(off < W * H / 500 && missing > off * 4 + 200);
    }
    scene.setShadowSettings(ShadowSettings{});
    scene.setQuality(QualityLevel{});
    scene.setGpuCulling(GpuWork::Auto);
}
