// Blend shapes (docs/design/blend-shapes.md): in .mesh files, through everything that makes a mesh's vertices again, applied on the
// CPU (what the GPU is compared with in render_tests), and who decides the weights of an entity.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/assets/MeshLods.h"
#include "me/rendering/BlendShapes.h"
#include "me/rendering/RenderComponents.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

using namespace me;
namespace fs = std::filesystem;

namespace {

bool near(float a, float b, float tolerance = 1e-4f) { return std::fabs(a - b) <= tolerance; }

BlendShapeDelta delta(uint32_t vertex, Vec3 by) {
    BlendShapeDelta d;
    d.vertex = vertex;
    d.position[0] = by.x;
    d.position[1] = by.y;
    d.position[2] = by.z;
    return d;
}

// A flat square of n x n squares with a shape that lifts its middle and one that slides its first corner.
MeshData sheet(uint32_t n) {
    MeshData m;
    for (uint32_t z = 0; z <= n; ++z)
        for (uint32_t x = 0; x <= n; ++x) {
            MeshVertex v{};
            v.position[0] = static_cast<float>(x) / static_cast<float>(n);
            v.position[2] = static_cast<float>(z) / static_cast<float>(n);
            v.normal[1] = 1.0f;
            v.uv[0] = v.position[0];
            v.uv[1] = v.position[2];
            m.vertices.push_back(v);
        }
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const uint32_t a = z * (n + 1) + x, b = a + 1, c = a + n + 1, d = c + 1;
            for (uint32_t i : {a, c, b, b, c, d}) m.indices.push_back(i);
        }
    BlendShape lift, slide;
    lift.name = "lift";
    slide.name = "slide";
    slide.weight = 0.25f;
    for (uint32_t v = 0; v < m.vertices.size(); ++v) {
        const float x = m.vertices[v].position[0] - 0.5f, z = m.vertices[v].position[2] - 0.5f;
        const float h = 0.25f - x * x - z * z;
        if (h > 0.0f) lift.deltas.push_back(delta(v, {0, h, 0}));
    }
    slide.deltas.push_back(delta(0, {-0.5f, 0, 0}));
    m.shapes = {lift, slide};
    computeBounds(m);
    return m;
}

const BlendShapeDelta* deltaOf(const BlendShape& s, uint32_t vertex) {
    for (const BlendShapeDelta& d : s.deltas)
        if (d.vertex == vertex) return &d;
    return nullptr;
}

// Every vertex moves as the sheet says for the place it is at.
void checkLift(const MeshData& m) {
    CHECK(m.shapes.size() == 2);
    size_t moved = 0;
    for (uint32_t v = 0; v < m.vertices.size(); ++v) {
        const float x = m.vertices[v].position[0] - 0.5f, z = m.vertices[v].position[2] - 0.5f;
        const float h = std::max(0.0f, 0.25f - x * x - z * z);
        const BlendShapeDelta* d = deltaOf(m.shapes[0], v);
        CHECK(near(d ? d->position[1] : 0.0f, h, 1e-5f));
        moved += h > 0.0f;
    }
    CHECK(moved > 0);
    for (const BlendShape& s : m.shapes)
        for (size_t i = 1; i < s.deltas.size(); ++i) CHECK(s.deltas[i - 1].vertex < s.deltas[i].vertex);
}

void testFile() {
    const fs::path dir = fs::temp_directory_path() / "me_blend_shape_tests";
    fs::create_directories(dir);
    const fs::path file = dir / "sheet.mesh";
    MeshData m = sheet(8);
    buildShapeNormals(m);
    std::string error;
    CHECK(writeMesh(file, m, &error));
    CHECK(meshFileVersion(file) == kMeshFileVersion);
    MeshData back;
    CHECK(readMesh(file, back, &error));
    CHECK(back.shapes.size() == 2 && back.shapes[0].name == "lift" && back.shapes[1].name == "slide");
    CHECK(back.shapes[0].weight == 0.0f && back.shapes[1].weight == 0.25f);
    for (size_t s = 0; s < 2; ++s) {
        CHECK(back.shapes[s].deltas.size() == m.shapes[s].deltas.size());
        CHECK(std::memcmp(back.shapes[s].deltas.data(), m.shapes[s].deltas.data(), m.shapes[s].deltas.size() * sizeof(BlendShapeDelta)) == 0);
    }

    // cut short anywhere, or with a delta of a vertex that does not exist: refused, never a crash
    std::ifstream in(file, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const fs::path broken = dir / "broken.mesh";
    for (const size_t cut : {size_t{1}, size_t{5}, size_t{30}, m.shapes[1].deltas.size() * sizeof(BlendShapeDelta) + 3}) {
        std::ofstream(broken, std::ios::binary | std::ios::trunc).write(bytes.data(), static_cast<std::streamsize>(bytes.size() - cut));
        MeshData damaged;
        CHECK(!readMesh(broken, damaged, &error));
    }
    std::string wild = bytes;
    const uint32_t far = 1u << 30;
    std::memcpy(wild.data() + wild.size() - sizeof(BlendShapeDelta), &far, sizeof(far));  // the last delta's vertex
    std::ofstream(broken, std::ios::binary | std::ios::trunc).write(wild.data(), static_cast<std::streamsize>(wild.size()));
    MeshData damaged;
    CHECK(!readMesh(broken, damaged, &error));

    MeshData plain = sheet(4);  // no shapes: read as none
    plain.shapes.clear();
    CHECK(writeMesh(file, plain, &error) && readMesh(file, back, &error) && back.shapes.empty());
    fs::remove_all(dir);
}

void testRebuilt() {
    // tangents: vertices where the picture is mirrored are doubled, copies move along
    MeshData m = sheet(8);
    for (MeshVertex& v : m.vertices) v.uv[0] = std::fabs(v.position[0] - 0.5f);
    const size_t before = m.vertices.size();
    buildMeshTangents(m);
    CHECK(m.vertices.size() > before);
    checkLift(m);

    // welded: every triangle with its own three vertices becomes the sheet again
    const MeshData whole = sheet(8);
    MeshData soup = whole;
    std::vector<uint32_t> sources = whole.indices;
    soup.vertices.clear();
    for (uint32_t i : sources) soup.vertices.push_back(whole.vertices[i]);
    for (uint32_t i = 0; i < soup.indices.size(); ++i) soup.indices[i] = i;
    remapShapeDeltas(soup, sources);
    checkLift(soup);
    weldVertices(soup);
    CHECK(soup.vertices.size() == whole.vertices.size() && soup.indices.size() == whole.indices.size());
    checkLift(soup);

    // lips that touch: the same place, normal and picture, but one goes up and the other down
    MeshData lips;
    MeshVertex v{};
    v.normal[2] = 1.0f;
    lips.vertices.assign(6, v);
    lips.vertices[1].position[0] = lips.vertices[4].position[0] = 1.0f;
    lips.vertices[2].position[1] = 1.0f;
    lips.vertices[5].position[1] = -1.0f;
    lips.indices = {0, 1, 2, 4, 3, 5};
    BlendShape open;
    open.name = "open";
    open.deltas = {delta(0, {0, 0.1f, 0}), delta(1, {0, 0.1f, 0}), delta(3, {0, -0.1f, 0}), delta(4, {0, -0.1f, 0})};
    lips.shapes = {open};
    weldVertices(lips);
    CHECK(lips.vertices.size() == 6);
    lips.shapes.clear();
    weldVertices(lips);
    CHECK(lips.vertices.size() == 4);
}

void testNormals() {
    MeshData m = sheet(32);
    buildShapeNormals(m);
    std::vector<float> weights{1.0f, 0.0f};
    applyShapes(m, weights);
    CHECK(near(m.boundsMax.y, 0.25f));
    // y = 0.25 - r²: the slope is known (inside of the edge where it begins)
    for (const MeshVertex& v : m.vertices) {
        const float x = v.position[0] - 0.5f, z = v.position[2] - 0.5f;
        if (x * x + z * z > 0.18f) continue;
        const float length = std::sqrt(4 * x * x + 1 + 4 * z * z);
        CHECK(near(v.normal[0], 2 * x / length, 0.03f) && near(v.normal[1], 1 / length, 0.03f) && near(v.normal[2], 2 * z / length, 0.03f));
    }
    // half of a shape is half of the way, and shapes add up
    MeshData both = sheet(8);
    applyShapes(both, {0.5f, 2.0f});
    CHECK(near(both.vertices[40].position[1], 0.125f) && near(both.vertices[0].position[0], -1.0f));
    CHECK(near(both.boundsMin.x, -1.0f));
    MeshData none = sheet(8);
    applyShapes(none, {});
    CHECK(std::memcmp(none.vertices.data(), sheet(8).vertices.data(), none.vertices.size() * sizeof(MeshVertex)) == 0);
}

void testWeights() {
    CHECK(blendShapeHash("") == 2166136261u && blendShapeHash("a") == 0xE40C292Cu);  // (FNV-1a, as C# BlendShapes.Hash)
    BlendShapes own;
    const uint32_t lift = blendShapeHash("lift"), slide = blendShapeHash("slide"), other = blendShapeHash("other");
    CHECK(own.set(lift, 0.5f) && own.set(other, 1.0f) && own.set(lift, 0.6f));
    CHECK(own.find(lift) && *own.find(lift) == 0.6f && !own.find(slide));
    own.clear(other);
    CHECK(!own.find(other) && !own.set(0, 1.0f));
    BlendShapes full;
    for (uint32_t i = 1; i <= BlendShapes::kSlots; ++i) CHECK(full.set(i, 1.0f));
    CHECK(!full.set(5000, 1.0f) && full.set(7, 0.5f));

    ComponentRegistry registry;
    registerBuiltins(registry);
    registry.finalize();
    World world(registry);
    const EntityId e = world.create();
    const BlendShapeSet set(sheet(4));
    BlendShapeWeights& store = BlendShapeWeights::instance();
    std::vector<ActiveBlendShape> active;
    store.active(&world, e, set, nullptr, active);
    CHECK(active.size() == 1 && active[0].shape == 1 && active[0].weight == 0.25f);  // the file's
    own.set(slide, 0.0f);
    store.active(&world, e, set, &own, active);
    CHECK(active.size() == 1 && active[0].shape == 0 && active[0].weight == 0.6f);  // the component's, 0 too
    store.setClip(&world, e, lift, 1.0f, 0.5f);
    CHECK(near(store.weightOf(&world, e, set, &own, lift), 0.8f));  // a clip halfway in
    store.set(&world, e, lift, 0.1f);
    store.set(&world, e, other, 0.9f);  // not of this mesh
    store.active(&world, e, set, &own, active);
    CHECK(active.size() == 1 && near(active[0].weight, 0.1f));  // code
    float weight = 0;
    CHECK(store.get(&world, e, lift, weight) && weight == 0.1f && !store.get(&world, e, slide, weight));
    store.clear(&world, e, lift);
    CHECK(near(store.weightOf(&world, e, set, &own, lift), 0.8f));
    store.setClip(&world, e, lift, 1.0f, 0.0f);
    CHECK(near(store.weightOf(&world, e, set, &own, lift), 0.6f));
    CHECK(store.get(&world, e, other, weight));
    world.destroy(e);
    store.prune(world);
    CHECK(!store.get(&world, e, other, weight));

    publishBlendShapes(77, std::make_shared<const BlendShapeSet>(sheet(4)));
    CHECK(blendShapesOf(77) && blendShapesOf(77)->names.size() == 2);
    publishBlendShapes(77, nullptr);
    CHECK(!blendShapesOf(77));
}

}  // namespace

int main() {
    testFile();
    testRebuilt();
    testNormals();
    testWeights();
    return me::testing::report("blend_shape_tests");
}
