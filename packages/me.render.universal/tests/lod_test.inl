// Simplified copies of meshes (docs/design/mesh-lod.md): the picture stays, the triangles go. Included by RenderTests.cpp,
// inside its anonymous namespace.

// The simplifier is part of the editor: this makes the copies of a sphere from coarser spheres.
MeshData sphereWithLods() {
    MeshData m = makeSphereMesh(0.5f, 96, 64);
    for (const int divisor : {2, 4, 8}) {
        const MeshData coarse = makeSphereMesh(0.5f, 96 / divisor, 64 / divisor);
        MeshLod lod;
        if (divisor > 2) {  // with vertices of its own, as the leaves of plants have them
            for (const uint32_t i : coarse.indices) lod.indices.push_back(static_cast<uint32_t>(m.vertices.size() + m.lodVertices.size()) + i);
            m.lodVertices.insert(m.lodVertices.end(), coarse.vertices.begin(), coarse.vertices.end());
        }
        // (the first uses the mesh's own: the nearest one to each of the coarser sphere's)
        for (const uint32_t i : divisor > 2 ? std::vector<uint32_t>{} : coarse.indices) {
            const float* p = coarse.vertices[i].position;
            const float u = coarse.vertices[i].uv[0], v = coarse.vertices[i].uv[1];
            uint32_t best = 0;
            float bestDistance = 1e9f;
            for (uint32_t k = 0; k < m.vertices.size(); ++k) {
                const float* q = m.vertices[k].position;
                const float d = (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]) +
                                1e-3f * (std::abs(u - m.vertices[k].uv[0]) + std::abs(v - m.vertices[k].uv[1]));
                if (d < bestDistance) bestDistance = d, best = k;
            }
            lod.indices.push_back(best);
        }
        lod.parts.push_back({0, static_cast<uint32_t>(lod.indices.size()), 0});
        const float angle = 3.14159265f / static_cast<float>(64 / divisor);
        lod.error = 0.5f * (1.0f - std::cos(angle));
        m.lods.push_back(std::move(lod));
    }
    return m;
}

void testMeshLods(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("simplified copies of meshes\n");
    const uint32_t W = 640, H = 360;
    const MeshHandle sphere = scene.addMesh(sphereWithLods());
    std::vector<DrawItem> items = {box({0, -0.1f, 0}, {400, 0.1f, 400}, 0.7f, 0.7f, 0.7f)};
    for (int z = 0; z < 40; ++z)
        for (int x = 0; x < 20; ++x) {
            DrawItem item = box({(static_cast<float>(x) - 9.5f) * 1.6f, 0.5f, -3.0f - static_cast<float>(z) * 2.5f}, {1, 1, 1}, 0.9f, 0.5f, 0.2f);
            item.mesh = sphere;
            items.push_back(item);
        }
    SceneView view;
    view.cameraPosition = {0, 3, 4};
    view.view = lookAt(view.cameraPosition, {0, 0, -20}, {0, 1, 0});
    view.nearPlane = 0.1f;
    view.farPlane = 300.0f;
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.lighting.sunIntensity = 60000.0f;
    view.lighting.ambientIntensity = 20000.0f;
    view.cut = true;
    scene.ensureTarget(W, H);
    for (const GpuWork gpu : {GpuWork::Off, GpuWork::On})
        for (const RenderPath path : {RenderPath::ClusteredForward, RenderPath::Deferred}) {
            scene.setGpuCulling(gpu);
            scene.setRenderPath(path);
            const std::string name = std::string(gpu == GpuWork::On ? "gpu" : "cpu") + (path == RenderPath::Deferred ? "_deferred" : "_forward");
            Image pictures[3];
            uint64_t triangles[3] = {}, shadowTriangles[3] = {};
            const float allowed[3] = {0.0f, 1.0f, 50.0f};
            for (int i = 0; i < 3; ++i) {
                QualityLevel quality;
                quality.antiAliasing = AntiAliasing::None;
                quality.lodPixelError = allowed[i];
                scene.setQuality(quality);
                for (int f = 0; f < 2; ++f) windowFrame(app, [&](rhi::CommandList& cmd, uint32_t frameIndex) { scene.render(cmd, frameIndex, view, items); });
                pictures[i] = readback(app.device(), scene.colorImage(), W, H);
                triangles[i] = scene.stats().triangles;
                shadowTriangles[i] = scene.stats().shadowTriangles;
                pictures[i].writePpm(outPrefix + "_lod_" + name + "_" + std::to_string(i) + ".ppm");
            }
            // pixels that look different (edges of the spheres may move by a part of a pixel)
            auto visible = [&](const Image& a, const Image& b) {
                uint32_t n = 0;
                for (size_t p = 0; p < a.rgba.size(); p += 4)
                    n += std::abs(a.rgba[p] - b.rgba[p]) + std::abs(a.rgba[p + 1] - b.rgba[p + 1]) + std::abs(a.rgba[p + 2] - b.rgba[p + 2]) > 60;
                return n;
            };
            const uint32_t off = visible(pictures[0], pictures[1]), coarse = visible(pictures[0], pictures[2]);
            std::printf("  %-14s triangles %llu -> %llu, in shadows %llu -> %llu; %u of %u pixels look different (%u with coarse copies everywhere)\n", name.c_str(),
                        static_cast<unsigned long long>(triangles[0]), static_cast<unsigned long long>(triangles[1]), static_cast<unsigned long long>(shadowTriangles[0]),
                        static_cast<unsigned long long>(shadowTriangles[1]), off, W * H, coarse);
            CHECK(triangles[1] * 4 < triangles[0] && triangles[2] < triangles[1]);
            CHECK(off < W * H / 200);
            CHECK(coarse > off);
        }
    scene.setGpuCulling(GpuWork::Auto);
    scene.setRenderPath(RenderPath::ClusteredForward);
    scene.setQuality(QualityLevel{});
}
