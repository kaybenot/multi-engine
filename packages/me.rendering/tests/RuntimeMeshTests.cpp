// Meshes made by game code (me/assets/RuntimeMeshes.h, setRuntimeMesh): ids, owners, what loads them. docs/design/runtime-meshes.md
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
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
    CHECK(AssetDatabase::idToString(a) == "4d45529bd9283f34");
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
    meshes().removeAll(owner);
}

}  // namespace

int main() {
    testIds();
    testOwners();
    testBadMeshes();
    testLoading();
    testNormals();
    testThreads();
    measure();
    std::printf(g_failures ? "%d checks failed\n" : "all runtime mesh tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
