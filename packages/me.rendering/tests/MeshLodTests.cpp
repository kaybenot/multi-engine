// Simplified copies of meshes (me/assets/MeshLods.h, the .mesh file, docs/design/mesh-lod.md): fewer triangles from copy to copy,
// an error that grows and is true, parts that keep meeting where they met, files that round-trip and older files that still load.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <tuple>

#include "me/assets/MeshLods.h"
#include "me/testing/Check.h"

using namespace me;

namespace {

using Place = std::tuple<float, float, float>;
Place placeOf(const MeshData& m, uint32_t v) { return {m.vertices[v].position[0], m.vertices[v].position[1], m.vertices[v].position[2]}; }

// The edges of a range of triangles that only one triangle has.
std::set<std::pair<Place, Place>> border(const MeshData& m, const std::vector<uint32_t>& indices, const SubMesh& part) {
    std::set<std::pair<Place, Place>> open;
    for (uint32_t t = part.firstIndex; t < part.firstIndex + part.indexCount; t += 3)
        for (uint32_t k = 0; k < 3; ++k) {
            const Place a = placeOf(m, indices[t + k]), b = placeOf(m, indices[t + (k + 1) % 3]);
            if (!open.erase({b, a})) open.insert({a, b});
        }
    return open;
}

void testSphere() {
    MeshData m = makeSphereMesh(1.0f, 96, 48);
    buildMeshLods(m);
    CHECK(m.lods.size() >= 4);
    size_t triangles = m.indices.size() / 3;
    float error = 0.0f;
    for (const MeshLod& lod : m.lods) {
        CHECK(lod.indices.size() / 3 < triangles && !lod.indices.empty());
        CHECK(lod.error >= error);
        CHECK(lod.parts.size() == 1 && lod.parts[0].indexCount == lod.indices.size());
        // how far a triangle's middle is from the sphere: about what the copy says
        float worst = 0.0f;
        for (size_t t = 0; t + 2 < lod.indices.size(); t += 3) {
            Vec3 c;
            for (size_t k = 0; k < 3; ++k) {
                const float* p = m.vertices[lod.indices[t + k]].position;
                c = c + Vec3{p[0], p[1], p[2]} * (1.0f / 3.0f);
            }
            worst = std::max(worst, std::abs(std::sqrt(lengthSq(c)) - 1.0f));
        }
        std::printf("  sphere: %zu triangles, error %.4f m, measured %.4f m\n", lod.indices.size() / 3, lod.error, worst);
        CHECK(worst <= lod.error * 3.0f + 0.002f);
        triangles = lod.indices.size() / 3;
        error = lod.error;
    }
}

// Two halves of a bumpy sheet, each with its own material: the line where they meet stays closed in every copy.
void testParts() {
    constexpr uint32_t n = 65;
    MeshData m;
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const float fx = static_cast<float>(x) * 0.1f, fz = static_cast<float>(z) * 0.1f;
            m.vertices.push_back({{fx, 0.1f * std::sin(fx * 2.0f) * std::cos(fz * 3.0f), fz}, {0, 1, 0}, 0xFFFFFFFFu, {fx, fz}});
        }
    for (uint32_t half = 0; half < 2; ++half) {
        SubMesh part{static_cast<uint32_t>(m.indices.size()), 0, half + 1};
        for (uint32_t z = 0; z + 1 < n; ++z)
            for (uint32_t x = half * (n / 2); x < (half + 1) * (n / 2); ++x) {
                const uint32_t a = z * n + x, b = a + 1, c = a + n, d = c + 1;
                m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
            }
        part.indexCount = static_cast<uint32_t>(m.indices.size()) - part.firstIndex;
        m.submeshes.push_back(part);
    }
    computeBounds(m);
    buildMeshLods(m);
    CHECK(m.lods.size() >= 3);
    const float seam = static_cast<float>(n / 2) * 0.1f;
    for (const MeshLod& lod : m.lods) {
        CHECK(lod.parts.size() == 2 && lod.parts[0].material == 1 && lod.parts[1].material == 2);
        std::set<std::pair<Place, Place>> left, right;
        for (const auto& e : border(m, lod.indices, lod.parts[0]))
            if (std::abs(std::get<0>(e.first) - seam) < 1e-4f && std::abs(std::get<0>(e.second) - seam) < 1e-4f) left.insert(e);
        for (const auto& [a, b] : border(m, lod.indices, lod.parts[1]))
            if (std::abs(std::get<0>(a) - seam) < 1e-4f && std::abs(std::get<0>(b) - seam) < 1e-4f) right.insert({b, a});
        CHECK(!left.empty() && left == right);
    }
}

// What has no use for copies gets none.
void testSmall() {
    MeshData cube = makeCubeMesh();
    buildMeshLods(cube);
    CHECK(cube.lods.empty());
    MeshData sphere = makeSphereMesh();
    MeshLodSettings off;
    off.enabled = false;
    buildMeshLods(sphere, off);
    CHECK(sphere.lods.empty());
    MeshLodSettings two;
    two.count = 2;
    buildMeshLods(sphere, two);
    CHECK(sphere.lods.size() == 2);
}

void testFiles() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "me_mesh_lod_tests";
    std::filesystem::remove_all(dir);
    MeshData m = makeSphereMesh();
    buildMeshLods(m);
    CHECK(!m.lods.empty());
    std::string error;
    CHECK(writeMesh(dir / "a.mesh", m, &error));
    MeshData r;
    CHECK(readMesh(dir / "a.mesh", r, &error));
    CHECK(r.lods.size() == m.lods.size());
    for (size_t i = 0; i < std::min(r.lods.size(), m.lods.size()); ++i)
        CHECK(r.lods[i].error == m.lods[i].error && r.lods[i].indices == m.lods[i].indices && r.lods[i].parts.size() == m.lods[i].parts.size());

    // a file of version 3 has no copies: everything before them, with the older number
    MeshData plain = m;
    plain.lods.clear();
    CHECK(writeMesh(dir / "b.mesh", plain, &error));
    std::filesystem::resize_file(dir / "b.mesh", std::filesystem::file_size(dir / "b.mesh") - sizeof(uint32_t));
    {
        std::fstream f(dir / "b.mesh", std::ios::binary | std::ios::in | std::ios::out);
        const uint32_t three = 3;
        f.seekp(4);
        f.write(reinterpret_cast<const char*>(&three), sizeof(three));
    }
    CHECK(readMesh(dir / "b.mesh", r, &error) && r.lods.empty() && r.indices == m.indices);

    // cut off or pointing outside the vertices: an error, not a crash
    std::filesystem::resize_file(dir / "a.mesh", std::filesystem::file_size(dir / "a.mesh") - 40);
    CHECK(!readMesh(dir / "a.mesh", r, &error));
    MeshData bad = m;
    bad.lods.back().indices.back() = static_cast<uint32_t>(bad.vertices.size());
    CHECK(writeMesh(dir / "c.mesh", bad, &error) && !readMesh(dir / "c.mesh", r, &error));
    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
    testSphere();
    testParts();
    testSmall();
    testFiles();
    return me::testing::report("mesh_lod_tests");
}
