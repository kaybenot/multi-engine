// Meshes made by game code (me/assets/RuntimeMeshes.h, setRuntimeMesh): ids, owners, what loads them. docs/design/runtime-meshes.md
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
#include "me/assets/MeshLods.h"
#include "me/assets/RuntimeMeshes.h"
#include "me/core/JobSystem.h"
#include "me/core/VirtualFiles.h"
#include "me/physics/CollisionMesh.h"
#include "me/rendering/RenderingAssets.h"

using namespace me;

static int g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

namespace {

RuntimeMeshes& meshes() { return RuntimeMeshes::instance(); }

void testIds() {
    const uint64_t a = RuntimeMeshes::idOf("road/1");
    // written down: a server and a client of different builds must agree
    CHECK(a == RuntimeMeshes::idOf("road/1") && a != RuntimeMeshes::idOf("road/2") && a != RuntimeMeshes::idOf("Road/1"));
    CHECK(AssetDatabase::idToString(a) == "4d4552a98c4ee857");
    // names that differ in the last digits only (pieces of a world) used to meet on one id
    CHECK(RuntimeMeshes::idOf("crops/2/944375/3/-6/-27") != RuntimeMeshes::idOf("crops/2/944375/3/-6/-23"));
    std::unordered_set<uint64_t> ids;
    for (int x = -150; x < 150; ++x)
        for (int z = -500; z < 500; ++z) ids.insert(RuntimeMeshes::idOf("ground/944375/3/" + std::to_string(x) + "/" + std::to_string(z)));
    CHECK(ids.size() == 300'000);
    CHECK(isRuntimeMesh(a) && !isBuiltinAsset(a) && !isRuntimeMesh(static_cast<uint64_t>(BuiltinMesh::Cube)) && !isRuntimeMesh(gridMeshId(3, 3)) && !isRuntimeMesh(0));
}

void testOwners() {
    const uint64_t server = RuntimeMeshes::newOwner(), client = RuntimeMeshes::newOwner();
    const MeshData cube = makeCubeMesh(), sphere = makeSphereMesh(0.5f, 8, 4);
    const uint64_t id = setRuntimeMesh(server, "piece", cube, true, true);
    CHECK(id == RuntimeMeshes::idOf("piece") && meshes().contains(id) && meshes().name(id) == "piece");
    const uint64_t first = meshes().revision(id), generation = meshes().generation();
    CHECK(first != 0 && meshes().drawnRevision(id) != 0 && meshes().collisionRevision(id) != 0);
    // the same from the client's world: one mesh, nothing changed
    CHECK(setRuntimeMesh(client, "piece", cube, true, true) == id && meshes().revision(id) == first && meshes().generation() == generation);
    CHECK(meshes().stats().meshes == 1);
    // one of them lets go: it stays; twice is no second time
    CHECK(meshes().remove(server, id) && !meshes().remove(server, id) && meshes().revision(id) == first && meshes().generation() == generation);
    // another content
    CHECK(setRuntimeMesh(client, "piece", sphere, true, true) == id && meshes().revision(id) > first && meshes().generation() > generation);
    // no longer collides, still drawn
    const uint64_t drawn = meshes().drawnRevision(id);
    CHECK(setRuntimeMesh(client, "piece", sphere, true, false) == id && meshes().drawnRevision(id) == drawn && meshes().collisionRevision(id) == 0);
    // the server's part goes with the server
    setRuntimeMesh(server, "piece", cube, false, true);
    CHECK(meshes().collisionRevision(id) != 0 && meshes().drawnRevision(id) == drawn);
    meshes().removeAll(server);
    CHECK(meshes().collisionRevision(id) == 0 && meshes().drawnRevision(id) == drawn);
    meshes().removeAll(client);
    CHECK(!meshes().contains(id) && meshes().stats().meshes == 0 && meshes().stats().bytes == 0 && meshes().name(id).empty());
    // made again: never a revision that was there before
    setRuntimeMesh(client, "piece", cube, true, true);
    CHECK(meshes().revision(id) > drawn);
    meshes().removeAll(client);
}

void testBadMeshes() {
    const uint64_t owner = RuntimeMeshes::newOwner();
    const auto refused = [&](MeshData mesh, const char* name = "bad") {
        std::string error;
        return setRuntimeMesh(owner, name, mesh, true, true, &error) == 0 && !error.empty();
    };
    const MeshData cube = makeCubeMesh();
    CHECK(refused({}));
    CHECK(refused(cube, ""));
    MeshData m = cube;
    m.indices.pop_back();
    CHECK(refused(m));
    m = cube;
    m.indices[4] = 24;
    CHECK(refused(m));
    m = cube;
    m.vertices[3].position[1] = std::numeric_limits<float>::quiet_NaN();
    CHECK(refused(m));
    m = cube;
    m.submeshes = {{30, 9, 0}};
    CHECK(refused(m));
    std::string error;
    CHECK(setRuntimeMesh(owner, "bad", cube, false, false, &error) == 0 && !error.empty());
    CHECK(meshes().stats().meshes == 0);
}

// Everything that loads models by id finds them, without a project or a folder.
void testLoading() {
    const uint64_t owner = RuntimeMeshes::newOwner();
    AssetManager& manager = AssetManager::instance();
    registerRenderingAssetLoaders();
    const uint64_t id = RuntimeMeshes::idOf("loaded");
    CHECK(manager.get<MeshData>(id) == nullptr);  // asked for too early
    MeshData cube = makeCubeMesh();
    cube.submeshes = {{0, 18, 5}, {18, 18, 6}};
    MeshLod lod;
    lod.error = 0.25f;
    lod.indices = {0, 1, 2};
    lod.parts = {{0, 3, 5}, {3, 0, 6}};
    cube.lods = {lod};
    setRuntimeMesh(owner, "loaded", cube, true, true);
    const auto loaded = manager.get<MeshData>(id);  // there now, with everything in it
    CHECK(loaded && loaded->vertices.size() == 24 && loaded->submeshes.size() == 2 && loaded->submeshes[1].material == 6 && loaded->lods.size() == 1);
    CHECK(loaded && loaded->boundsMax.y == 1.0f);

    AssetDatabase database;
    const auto file = database.importedPath(id, ".col");
    CollisionMesh collision;
    CHECK(vfs::isFile(file) && vfs::exists(file) && readCollisionMesh(file, collision) && collision.vertices.size() == 24 && collision.indices == cube.indices);
    uint64_t size = 0;
    const auto open = vfs::open(file);
    CHECK(vfs::fileSize(file, size) && size == 14 + 24 * 12 + 36 * 4 && open && open->size() == size);
    CHECK(!vfs::exists(database.importedPath(id, ".skel")));

    // replaced: also by whoever holds the old one a new one is found, on a job too
    manager.setHotReload(false);  // (as in a built game)
    setRuntimeMesh(owner, "loaded", makePlaneMesh(), true, true);
    CHECK(loaded && loaded->vertices.size() == 24);
    const AssetRef<MeshData> later = manager.load<MeshData>(id);
    manager.waitIdle();
    CHECK(later.get() && later.get()->vertices.size() == 4);
    meshes().removeAll(owner);
    CHECK(manager.get<MeshData>(id) == nullptr && !vfs::exists(file));
    manager.setHotReload(true);
}

// Pieces of ground with simplified copies: made by who reads the mesh, and no gap opens between two pieces.
void testSimplified() {
    const uint64_t owner = RuntimeMeshes::newOwner();
    constexpr uint32_t n = 33;
    const auto piece = [&](float x0) {
        MeshData m;
        for (uint32_t z = 0; z < n; ++z)
            for (uint32_t x = 0; x < n; ++x) {
                const float fx = x0 + static_cast<float>(x), fz = static_cast<float>(z);
                m.vertices.push_back({{fx, 0.4f * std::sin(fx * 0.3f) * std::cos(fz * 0.4f), fz}, {0, 1, 0}, 0xFFFFFFFFu, {fx, fz}});
            }
        for (uint32_t z = 0; z + 1 < n; ++z)
            for (uint32_t x = 0; x + 1 < n; ++x) {
                const uint32_t a = z * n + x, b = a + 1, c = a + n, d = c + 1;
                m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
            }
        computeBounds(m);
        computeNormals(m);
        return m;
    };
    // the edges only one triangle has
    const auto edges = [](const std::vector<uint32_t>& indices) {
        std::map<std::pair<uint32_t, uint32_t>, int> count;
        for (size_t t = 0; t + 2 < indices.size(); t += 3)
            for (size_t k = 0; k < 3; ++k) {
                const uint32_t a = indices[t + k], b = indices[t + (k + 1) % 3];
                ++count[{std::min(a, b), std::max(a, b)}];
            }
        std::erase_if(count, [](const auto& e) { return e.second != 1; });
        return count;
    };
    AssetManager& manager = AssetManager::instance();
    const MeshData ground = piece(0.0f);
    const uint64_t id = setRuntimeMesh(owner, "ground", ground, true, true, nullptr, true);
    const uint64_t revision = meshes().revision(id);
    const auto read = manager.get<MeshData>(id);
    CHECK(read && read->indices == ground.indices && read->lods.size() >= 2);
    if (read) {
        CHECK(!read->lods.empty() && read->lods.back().indices.size() < ground.indices.size() / 2);
        for (const MeshLod& lod : read->lods) CHECK(lod.indices.size() < ground.indices.size() && edges(lod.indices) == edges(ground.indices));
        std::printf("  ground of %zu triangles: %zu simplified copies, the last with %zu\n", ground.indices.size() / 3, read->lods.size(),
                    read->lods.empty() ? size_t{0} : read->lods.back().indices.size() / 3);
    }
    const uint64_t other = RuntimeMeshes::newOwner();
    // the other world makes the same: nothing changes
    CHECK(setRuntimeMesh(other, "ground", ground, true, true, nullptr, true) == id && meshes().revision(id) == revision);
    // not asked for, or copies of its own
    CHECK(setRuntimeMesh(owner, "whole", ground, true, false) != 0);
    CHECK(manager.get<MeshData>(RuntimeMeshes::idOf("whole")) && manager.get<MeshData>(RuntimeMeshes::idOf("whole"))->lods.empty());
    MeshData own = ground;
    own.lods.push_back({0.5f, {0, 1, 2}, {{0, 3, 0}}});
    CHECK(setRuntimeMesh(owner, "own", own, true, false, nullptr, true) != 0);
    const auto kept = manager.get<MeshData>(RuntimeMeshes::idOf("own"));
    CHECK(kept && kept->lods.size() == 1 && kept->lods[0].indices.size() == 3);
    // too small to be worth it
    CHECK(setRuntimeMesh(owner, "small", makeCubeMesh(), true, false, nullptr, true) != 0);
    CHECK(manager.get<MeshData>(RuntimeMeshes::idOf("small")) && manager.get<MeshData>(RuntimeMeshes::idOf("small"))->lods.empty());
    meshes().removeAll(owner);
    meshes().removeAll(other);
}

void testNormals() {
    MeshData m = makePlaneMesh();
    for (MeshVertex& v : m.vertices) v.normal[1] = 0.0f;
    m.vertices.push_back(m.vertices[0]);  // in no triangle
    computeNormals(m);
    for (const MeshVertex& v : m.vertices) CHECK(std::abs(v.normal[1] - 1.0f) < 1e-5f);
}

// Worlds on several threads make, read and drop the same names.
void testThreads() {
    std::atomic<int> wrong{0};
    const MeshData a = makeCubeMesh(), b = makePlaneMesh();
    JobSystem::instance().parallelFor(8, 1, [&](size_t begin, size_t end, unsigned) {
        for (size_t t = begin; t < end; ++t) {
            const uint64_t owner = RuntimeMeshes::newOwner();
            for (int i = 0; i < 200; ++i) {
                const std::string name = "shared/" + std::to_string(i % 7);
                const uint64_t id = setRuntimeMesh(owner, name, (t + static_cast<size_t>(i)) % 2 ? a : b, true, true);
                MeshData read;
                std::string error;
                if (!id || !readMesh(RuntimeMeshes::file(id, ".mesh"), read, &error) || (read.vertices.size() != 24 && read.vertices.size() != 4)) ++wrong;
                if (i % 3 == 0) meshes().remove(owner, id);
            }
            meshes().removeAll(owner);
        }
    });
    CHECK(wrong == 0 && meshes().stats().meshes == 0);
}

// What a game pays on its own thread for a piece of ground.
void measure() {
    const uint64_t owner = RuntimeMeshes::newOwner();
    MeshData ground;
    if (!builtinMesh(gridMeshId(100, 100, true), ground)) return;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) setRuntimeMesh(owner, "ground/" + std::to_string(i), ground, true, true);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 20;
    std::printf("  a mesh of %zu triangles: %.2f ms\n", ground.indices.size() / 3, ms);
    // and what the job that loads it pays for its simplified copies
    setRuntimeMesh(owner, "ground/0", ground, true, true, nullptr, true);
    MeshData read;
    const auto reading = std::chrono::steady_clock::now();
    readMesh(RuntimeMeshes::file(RuntimeMeshes::idOf("ground/0"), ".mesh"), read);
    std::printf("  its %zu simplified copies, on the job that loads it: %.1f ms\n", read.lods.size(),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - reading).count());
    meshes().removeAll(owner);
}

}  // namespace

int main() {
    testIds();
    testOwners();
    testBadMeshes();
    testLoading();
    testSimplified();
    testNormals();
    testThreads();
    measure();
    std::printf(g_failures ? "%d checks failed\n" : "all runtime mesh tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
