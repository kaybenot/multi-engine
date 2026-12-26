// Simplified copies of meshes (me/assets/MeshLods.h, the .mesh file, docs/design/mesh-lod.md): fewer triangles from copy to copy,
// an error that grows and is true, parts that keep meeting where they met, files that round-trip and older files that still load.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "me/assets/MeshLods.h"
#include "me/core/Math.h"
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

    // files of earlier versions: no tangents (5), no copies (4)
    MeshData plain = m;
    plain.lods.clear();
    CHECK(writeMesh(dir / "b.mesh", plain, &error));
    {
        std::ifstream in(dir / "b.mesh", std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        const std::string end(reinterpret_cast<const char*>(plain.indices.data()), plain.indices.size() * sizeof(uint32_t));
        const size_t indices = bytes.find(end), vertices = indices - plain.vertices.size() * sizeof(MeshVertex);
        CHECK(indices != std::string::npos);
        std::string old = bytes.substr(0, vertices);
        const uint32_t three = 3;
        std::memcpy(old.data() + 4, &three, sizeof(three));
        for (size_t v = 0; v < plain.vertices.size(); ++v) old += bytes.substr(vertices + v * sizeof(MeshVertex), offsetof(MeshVertex, tangent));
        old += bytes.substr(indices, bytes.size() - indices - sizeof(uint32_t));
        std::ofstream(dir / "b.mesh", std::ios::binary) << old;
    }
    CHECK(meshFileVersion(dir / "b.mesh") == 3);
    CHECK(readMesh(dir / "b.mesh", r, &error) && r.lods.empty() && r.indices == m.indices && r.vertices.size() == m.vertices.size());
    for (size_t v = 0; v < std::min(r.vertices.size(), m.vertices.size()); ++v)
        CHECK(r.vertices[v].tangent == 0 && std::memcmp(&r.vertices[v], &m.vertices[v], offsetof(MeshVertex, tangent)) == 0);

    // cut off or pointing outside the vertices: an error, not a crash
    std::filesystem::resize_file(dir / "a.mesh", std::filesystem::file_size(dir / "a.mesh") - 40);
    CHECK(!readMesh(dir / "a.mesh", r, &error));
    MeshData bad = m;
    bad.lods.back().indices.back() = static_cast<uint32_t>(bad.vertices.size());
    CHECK(writeMesh(dir / "c.mesh", bad, &error) && !readMesh(dir / "c.mesh", r, &error));
    std::filesystem::remove_all(dir);
}

// A flat strip of two quads side by side, facing up. The texture runs along +X on the first, and back on the second when
// `mirrored`; its top is at -Z.
MeshData strip(bool mirrored) {
    MeshData m;
    const float u[3] = {0.0f, 1.0f, mirrored ? 0.0f : 2.0f};
    for (int x = 0; x < 3; ++x)
        for (int z = 0; z < 2; ++z) {
            MeshVertex v{};
            v.position[0] = static_cast<float>(x);
            v.position[2] = static_cast<float>(z);
            v.normal[1] = 1.0f;
            v.color = 0xffffffffu;
            v.uv[0] = u[x];
            v.uv[1] = static_cast<float>(z);
            m.vertices.push_back(v);
        }
    m.indices = {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
    return m;
}

void testTangents() {
    Vec3 t;
    bool mirrored = false;
    CHECK(!unpackTangent(0, t, mirrored));
    for (const Vec3 d : {Vec3{1, 0, 0}, Vec3{0, -1, 0}, normalize(Vec3{0.3f, -0.5f, 0.8f})})
        for (const bool side : {false, true}) {
            CHECK(unpackTangent(packTangent(d, side), t, mirrored) && mirrored == side);
            CHECK(lengthSq(t - d) < 1e-4f);
        }

    MeshData plain = strip(false);
    buildMeshTangents(plain);
    CHECK(plain.vertices.size() == 6);
    for (const MeshVertex& v : plain.vertices) {
        CHECK(unpackTangent(v.tangent, t, mirrored) && t.x > 0.99f && !mirrored);
        CHECK((cross(Vec3{0, 1, 0}, t) * (mirrored ? -1.0f : 1.0f)).z < -0.99f);  // to the top of the image
    }

    MeshData insideOut = strip(false);  // the triangles the other way round than the normals: the same
    for (size_t i = 0; i < insideOut.indices.size(); i += 3) std::swap(insideOut.indices[i + 1], insideOut.indices[i + 2]);
    buildMeshTangents(insideOut);
    CHECK(insideOut.vertices.size() == 6);
    for (size_t v = 0; v < 6; ++v) CHECK(insideOut.vertices[v].tangent == plain.vertices[v].tangent);

    // where a mirrored texture turns around the two sides cannot share a vertex; weights go along
    MeshData both = strip(true);
    both.boneCount = 2;
    for (uint16_t v = 0; v < 6; ++v) both.skin.push_back({{static_cast<uint16_t>(v / 2 == 1), 0, 0, 0}, {65535, 0, 0, 0}});
    buildMeshTangents(both);
    CHECK(both.vertices.size() == 8 && both.skin.size() == 8 && both.indices.size() == 12);
    for (size_t i = 0; i < both.indices.size(); ++i) {
        const MeshVertex& v = both.vertices[both.indices[i]];
        CHECK(unpackTangent(v.tangent, t, mirrored) && mirrored == (i >= 6) && (i < 6 ? t.x > 0.99f : t.x < -0.99f));
        CHECK((cross(Vec3{0, 1, 0}, t) * (mirrored ? -1.0f : 1.0f)).z < -0.99f);
        CHECK(both.skin[both.indices[i]].joints[0] == (v.position[0] == 1.0f ? 1 : 0));
    }
    const std::vector<uint32_t> indices = both.indices;
    buildMeshTangents(both);  // done already
    CHECK(both.vertices.size() == 8 && both.indices == indices);

    // the file's own stay; no texture coordinates: none
    MeshData own = strip(false);
    for (MeshVertex& v : own.vertices) v.tangent = packTangent({0, 0, 1}, true);
    buildMeshTangents(own);
    for (const MeshVertex& v : own.vertices) CHECK(v.tangent == packTangent({0, 0, 1}, true));
    MeshData bare = strip(false);
    for (MeshVertex& v : bare.vertices) v.uv[0] = v.uv[1] = 0.0f;
    buildMeshTangents(bare);
    for (const MeshVertex& v : bare.vertices) CHECK(v.tangent == 0);
    MeshData empty;
    buildMeshTangents(empty);

    // copies made afterwards and the file keep them
    MeshData sphere = makeSphereMesh(1.0f, 96, 48);
    buildMeshTangents(sphere);
    buildMeshLods(sphere);
    CHECK(sphere.lods.size() >= 3);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_mesh_tangent_test.mesh";
    std::string error;
    MeshData read;
    CHECK(writeMesh(file, sphere, &error) && meshFileVersion(file) == kMeshFileVersion && readMesh(file, read, &error) && read.vertices.size() == sphere.vertices.size());
    size_t without = 0;
    for (size_t v = 0; v < read.vertices.size(); ++v) {
        CHECK(read.vertices[v].tangent == sphere.vertices[v].tangent);
        without += read.vertices[v].tangent == 0;
    }
    std::printf("  sphere: %zu of %zu vertices without a tangent\n", without, read.vertices.size());
    CHECK(without <= 2 * 97);  // (corners at the poles that no triangle uses)
    std::filesystem::remove(file);
}

float areaOf(const MeshData& m, const std::vector<uint32_t>& indices) {
    float area = 0.0f;
    const auto at = [&](uint32_t i) {
        const float* p = (i < m.vertices.size() ? m.vertices[i] : m.lodVertices[i - m.vertices.size()]).position;
        return Vec3{p[0], p[1], p[2]};
    };
    for (size_t t = 0; t + 2 < indices.size(); t += 3) area += 0.5f * std::sqrt(lengthSq(cross(at(indices[t + 1]) - at(indices[t]), at(indices[t + 2]) - at(indices[t]))));
    return area;
}

// A ball of `count` loose pieces, 2 m wide, each turned another way: bent leaves of 8 triangles, or stems (tubes of 6 sides).
MeshData plant(uint32_t count, bool stems) {
    MeshData m;
    uint32_t seed = 1;
    const auto random = [&] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / 16777216.0f * 2.0f - 1.0f;
    };
    while (count > 0) {
        const Vec3 at{random(), random(), random()}, along = normalize(Vec3{random(), random(), random()});
        if (lengthSq(at) > 1.0f) continue;
        --count;
        const Vec3 side = normalize(cross(along, std::abs(along.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0})), up = cross(side, along);
        const auto base = static_cast<uint32_t>(m.vertices.size());
        const uint32_t rows = 5, columns = stems ? 6u : 2u;
        for (uint32_t r = 0; r < rows; ++r)
            for (uint32_t c = 0; c < columns; ++c) {
                const float t = static_cast<float>(r) / (rows - 1) - 0.5f, a = static_cast<float>(c) * 6.2831853f / 6.0f;
                const Vec3 out = side * std::cos(a) + up * std::sin(a);
                const Vec3 p = stems ? at + along * (t * 0.3f) + up * (0.02f * t * t) + out * 0.003f : at + along * (t * 0.06f) + side * ((static_cast<float>(c) - 0.5f) * 0.03f) + up * (0.015f * t * t);
                const Vec3 n = stems ? out : up;
                m.vertices.push_back({{p.x, p.y, p.z}, {n.x, n.y, n.z}, 0xFFFFFFFFu, {static_cast<float>(c), t}});
            }
        for (uint32_t r = 0; r + 1 < rows; ++r)
            for (uint32_t c = 0; c < (stems ? columns : 1u); ++c) {
                const uint32_t a = base + r * columns + c, b = base + r * columns + (c + 1) % columns, d = a + columns, e = b + columns;
                m.indices.insert(m.indices.end(), {a, b, d, d, b, e});
            }
    }
    computeBounds(m);
    return m;
}

// Plants do not get thin: some leaves and stems go, the others grow and cover what all of them did.
void testPlants() {
    for (const bool stems : {false, true}) {
        MeshData m = plant(stems ? 400 : 6000, stems);
        const float area = areaOf(m, m.indices);
        MeshLodSettings all;
        all.extraVertices = 4.0f;
        buildMeshLods(m, all);
        CHECK(m.lods.size() >= 3 && !m.lodVertices.empty());
        for (const MeshLod& lod : m.lods) {
            const float share = areaOf(m, lod.indices) / area;
            std::printf("  %s: %zu of %zu triangles from %.4f m, %.0f %% of the area\n", stems ? "stems" : "leaves", lod.indices.size() / 3, m.indices.size() / 3, lod.error, share * 100.0f);
            CHECK(share > 0.8f && share < 1.35f);
            CHECK(std::all_of(lod.indices.begin(), lod.indices.end(), [&](uint32_t i) { return i < m.vertices.size() + m.lodVertices.size(); }));
        }
        // no one sees which of many leaves are drawn: an eighth of the triangles will do from where a leaf is about two pixels long
        CHECK(stems || std::any_of(m.lods.begin(), m.lods.end(), [&](const MeshLod& l) { return l.indices.size() * 8 <= m.indices.size() && l.error < 0.05f; }));
        // the same every time, whatever the threads do
        MeshData again = plant(stems ? 400 : 6000, stems);
        buildMeshLods(again, all);
        CHECK(again.lods.size() == m.lods.size() && again.lodVertices.size() == m.lodVertices.size());
        for (size_t i = 0; i < std::min(again.lods.size(), m.lods.size()); ++i) CHECK(again.lods[i].indices == m.lods[i].indices && again.lods[i].error == m.lods[i].error);

        // files keep the vertices; an index behind them is an error
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "me_mesh_plant_test.mesh";
        std::string error;
        MeshData read;
        CHECK(writeMesh(file, m, &error) && readMesh(file, read, &error) && read.lodVertices.size() == m.lodVertices.size() && read.vertices.size() == m.vertices.size());
        CHECK(!read.lodVertices.empty() && std::memcmp(read.lodVertices.data(), m.lodVertices.data(), m.lodVertices.size() * sizeof(MeshVertex)) == 0);
        MeshData bad = m;
        bad.lods.back().indices.back() = static_cast<uint32_t>(m.vertices.size() + m.lodVertices.size());
        CHECK(writeMesh(file, bad, &error) && !readMesh(file, read, &error));
        std::filesystem::remove(file);
    }

    MeshData leaves = plant(6000, false);
    MeshLodSettings little;
    little.extraVertices = 0.2f;  // the memory they may take
    buildMeshLods(leaves, little);
    CHECK(!leaves.lods.empty() && leaves.lodVertices.size() <= leaves.vertices.size() / 5);
    little.extraVertices = 0.0f;
    buildMeshLods(leaves, little);
    CHECK(leaves.lodVertices.empty());
    MeshLodSettings off;
    off.thinLeaves = false;
    buildMeshLods(leaves, off);
    CHECK(leaves.lodVertices.empty());
    // vertices that bones move are the mesh's own
    MeshData skinned = plant(6000, false);
    skinned.boneCount = 1;
    skinned.skin.assign(skinned.vertices.size(), {{0, 0, 0, 0}, {65535, 0, 0, 0}});
    buildMeshLods(skinned);
    CHECK(skinned.lodVertices.empty());
}

// A stem on a pot is thin enough for its loss to be a small error of the shape; whoever looks sees that it is gone.
void testVanishing() {
    MeshData m = plant(12, true);  // (too few pieces to be a plant)
    const float area = areaOf(m, m.indices);
    buildMeshLods(m);
    for (const MeshLod& lod : m.lods) CHECK(areaOf(m, lod.indices) > 0.7f * area);
    MeshLodSettings blind;
    blind.checkPictures = false;
    MeshData lost = plant(12, true);
    buildMeshLods(lost, blind);
    CHECK(!lost.lods.empty() && areaOf(lost, lost.lods.back().indices) < 0.7f * area);
}

}  // namespace

int main() {
    testTangents();
    testSphere();
    testParts();
    testPlants();
    testVanishing();
    testSmall();
    testFiles();
    return me::testing::report("mesh_lod_tests");
}
