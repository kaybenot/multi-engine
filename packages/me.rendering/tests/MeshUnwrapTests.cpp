// Places in a lightmap (editor/MeshUnwrap.h, the built-in meshes, the .mesh file; docs/design/lightmaps.md): no two triangles
// share a texel, texels are about as large everywhere, nothing else of the mesh changes, settings and files round-trip.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "MeshUnwrap.h"
#include "me/assets/MeshLods.h"
#include "me/core/Math.h"
#include "me/testing/Check.h"

using namespace me;

namespace {

Vec3 at(const MeshData& m, uint32_t v) { return {m.vertices[v].position[0], m.vertices[v].position[1], m.vertices[v].position[2]}; }

struct Coverage {
    int shared = 0;       // texels of a size x size picture whose middle lies in more than one triangle
    int covered = 0;
    float smallest = 1e30f, largest = 0.0f;  // surface per picture area, over the triangles
};
Coverage cover(const MeshData& m, int size) {
    Coverage c;
    std::vector<uint8_t> count(static_cast<size_t>(size) * static_cast<size_t>(size), 0);
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        double x[3], y[3];
        for (size_t k = 0; k < 3; ++k) {
            x[k] = m.vertices[m.indices[t + k]].lightUv[0] / 65535.0 * size;
            y[k] = m.vertices[m.indices[t + k]].lightUv[1] / 65535.0 * size;
        }
        const double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        const float surface = std::sqrt(lengthSq(cross(at(m, m.indices[t + 1]) - at(m, m.indices[t]), at(m, m.indices[t + 2]) - at(m, m.indices[t]))));
        if (std::abs(area) < 1e-3 || surface < 1e-6f) continue;
        c.smallest = std::min(c.smallest, surface / static_cast<float>(std::abs(area)));
        c.largest = std::max(c.largest, surface / static_cast<float>(std::abs(area)));
        const int x0 = std::max(0, static_cast<int>(std::min({x[0], x[1], x[2]}))), x1 = std::min(size - 1, static_cast<int>(std::max({x[0], x[1], x[2]})));
        const int y0 = std::max(0, static_cast<int>(std::min({y[0], y[1], y[2]}))), y1 = std::min(size - 1, static_cast<int>(std::max({y[0], y[1], y[2]})));
        for (int py = y0; py <= y1; ++py)
            for (int px = x0; px <= x1; ++px) {
                bool inside = true;
                for (int k = 0; k < 3; ++k) {
                    const int n = (k + 1) % 3;
                    const double e = (x[n] - x[k]) * (py + 0.5 - y[k]) - (y[n] - y[k]) * (px + 0.5 - x[k]);
                    // (a little inside: triangles share edges)
                    inside = inside && (area > 0 ? e : -e) > 0.02 * std::hypot(x[n] - x[k], y[n] - y[k]);
                }
                if (!inside) continue;
                uint8_t& n = count[static_cast<size_t>(py) * static_cast<size_t>(size) + static_cast<size_t>(px)];
                ++c.covered;
                if (++n == 2) ++c.shared;
            }
    }
    return c;
}

// Boxes beside and on top of each other, with vertices shared by sides: a house a beginner would model.
MeshData blocks() {
    MeshData out;
    for (int i = 0; i < 12; ++i) {
        const MeshData cube = makeCubeMesh();
        const uint32_t first = static_cast<uint32_t>(out.vertices.size());
        for (MeshVertex v : cube.vertices) {
            v.position[0] = v.position[0] * (1.0f + static_cast<float>(i % 3)) + static_cast<float>(i) * 2.0f;
            v.position[1] *= 1.0f + static_cast<float>(i % 4);
            v.lightUv[0] = v.lightUv[1] = 0;
            v.color = packColor(static_cast<float>(i) / 12.0f, 0.5f, 0.25f);
            out.vertices.push_back(v);
        }
        for (uint32_t k : cube.indices) out.indices.push_back(first + k);
    }
    computeBounds(out);
    return out;
}

void testBuiltins() {
    for (const BuiltinMesh b : {BuiltinMesh::Sphere, BuiltinMesh::Plane, BuiltinMesh::Cylinder, BuiltinMesh::Capsule, BuiltinMesh::Cube}) {
        MeshData m;
        CHECK(builtinMesh(static_cast<uint64_t>(b), m));
        CHECK(m.hasLightUvs());
        const Coverage c = cover(m, 512);
        std::printf("  %s: %d of %d texels used, %d shared\n", builtinMeshName(static_cast<uint64_t>(b)), c.covered, 512 * 512, c.shared);
        CHECK(c.shared == 0);
        CHECK(c.covered > 512 * 512 / 2);
    }
}

void testUnwrap(const char* name, const MeshData& source) {
    MeshData m = source;
    std::string error;
    CHECK(unwrapMesh(m, {}, &error));  // off: untouched
    CHECK(m.vertices.size() == source.vertices.size());
    UnwrapSettings on;
    on.enabled = true;
    CHECK(unwrapMesh(m, on, &error));
    CHECK(error.empty() && m.hasLightUvs());
    CHECK(m.indices.size() == source.indices.size());
    for (size_t i = 0; i < m.indices.size(); ++i) {  // the same corners with the same data
        const MeshVertex &a = m.vertices[m.indices[i]], &b = source.vertices[source.indices[i]];
        CHECK(std::equal(a.position, a.position + 3, b.position) && std::equal(a.normal, a.normal + 3, b.normal) && a.color == b.color && a.uv[0] == b.uv[0]);
    }
    const Coverage c = cover(m, 1024);
    std::printf("  %s: %zu -> %zu vertices, %d of %d texels used, %d shared, texels %.1f times as large at most\n", name, source.vertices.size(), m.vertices.size(),
                c.covered, 1024 * 1024, c.shared, std::sqrt(c.largest / c.smallest));
    CHECK(c.shared == 0);
    CHECK(c.covered > 1024 * 1024 / 3);
    CHECK(c.largest / c.smallest < 9.0f);

    // what follows at import keeps the places
    buildMeshTangents(m);
    buildMeshLods(m);
    CHECK(cover(m, 1024).shared == 0);
}

void testFiles() {
    const auto dir = std::filesystem::temp_directory_path() / "me_mesh_unwrap_tests";
    std::filesystem::create_directories(dir);
    const MeshData cube = makeCubeMesh();
    MeshData back;
    CHECK(writeMesh(dir / "a.mesh", cube) && readMesh(dir / "a.mesh", back));
    CHECK(back.vertices.size() == cube.vertices.size() && back.hasLightUvs());
    CHECK(back.vertices[7].lightUv[0] == cube.vertices[7].lightUv[0] && back.vertices[7].lightUv[1] == cube.vertices[7].lightUv[1]);

    // version 5: the same file with 40 bytes per vertex
    std::ifstream in(dir / "a.mesh", std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), {});
    constexpr size_t kHeader = 48;
    std::string old = bytes.substr(0, kHeader);
    old[4] = 5;
    for (size_t v = 0; v < cube.vertices.size(); ++v) old += bytes.substr(kHeader + v * sizeof(MeshVertex), offsetof(MeshVertex, lightUv));
    old += bytes.substr(kHeader + cube.vertices.size() * sizeof(MeshVertex));
    std::ofstream(dir / "old.mesh", std::ios::binary) << old;
    std::string error;
    CHECK(readMesh(dir / "old.mesh", back, &error));
    CHECK(!back.hasLightUvs() && back.indices == cube.indices);
    CHECK(back.vertices[9].position[1] == cube.vertices[9].position[1] && back.vertices[9].uv[1] == cube.vertices[9].uv[1]);

    // the settings in a .meta: nothing written for the defaults, the rest of the file stays
    nlohmann::json meta{{"guid", "abc"}};
    writeUnwrapSettings(meta, {});
    CHECK(!meta.contains("lightmap"));
    std::ofstream(dir / "model.fbx.meta") << meta.dump();
    CHECK(!readUnwrapSettings(dir / "model.fbx").enabled);
    CHECK(enableLightUvs(dir / "model.fbx"));
    CHECK(!enableLightUvs(dir / "model.fbx"));  // on already
    CHECK(readUnwrapSettings(dir / "model.fbx").enabled);
    std::ifstream changed(dir / "model.fbx.meta");
    CHECK(nlohmann::json::parse(changed)["guid"] == "abc");
    std::error_code ec;
    in.close();
    changed.close();
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    testBuiltins();
    testUnwrap("blocks", blocks());
    MeshData sphere = makeSphereMesh(3.0f, 48, 24);
    for (MeshVertex& v : sphere.vertices) v.lightUv[0] = v.lightUv[1] = 0;
    testUnwrap("sphere", sphere);
    testFiles();
    MeshData flat = makePlaneMesh();
    for (MeshVertex& v : flat.vertices) v.position[0] = v.position[2] = 0.0f;
    std::string error;
    UnwrapSettings on;
    on.enabled = true;
    CHECK(!unwrapMesh(flat, on, &error) && !error.empty());
    return me::testing::report("mesh_unwrap_tests");
}
