#pragma once
// Meshes that game code makes while it runs (docs/design/runtime-meshes.md): a road, a cave, a piece of ground. They have an
// id like every asset, worked out from a name, so a server and its clients that make the same mesh from the same seed agree on
// the id without sending it, and it fits into every component that names a model (Model.mesh, Collider.mesh, ...).
//
// Their content is what an importer would have written (.mesh to draw, .col to collide), kept in memory instead of
// Library/Imported: AssetDatabase::importedPath() of such an id is a path me::vfs answers from here. Whatever loads
// models by id loads these too, on background jobs where it does so for files.
//
// A mesh belongs to its owners (the worlds that made it) and is gone when the last one lets go. When it changes, the
// AssetManager forgets what it had loaded and revision() grows: code that keeps things made from a mesh compares it.
//
// Any thread.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace me {

using RuntimeMeshBytes = std::shared_ptr<const std::string>;

// Ids: 0x4D4552 and 40 bits made of the name.
inline constexpr uint64_t kRuntimeMeshIds = 0x4D4552ull << 40;
inline bool isRuntimeMesh(uint64_t id) { return (id >> 40) == 0x4D4552ull; }

class RuntimeMeshes {
public:
    static RuntimeMeshes& instance();

    static uint64_t idOf(std::string_view name);
    // An owner of its own (a world).
    static uint64_t newOwner();

    // Makes the mesh or replaces it: `drawn` is a .mesh file, `collision` a .col file, null: this owner has none. Owners that
    // made the same name share it; the newest content counts, and the same content again changes nothing. 0 with `error`:
    // no name, nothing in it, or a name whose id another one has.
    uint64_t set(uint64_t owner, std::string_view name, RuntimeMeshBytes drawn, RuntimeMeshBytes collision, std::string* error = nullptr);
    // This owner does not need it any more. False: it did not have it.
    bool remove(uint64_t owner, uint64_t id);
    void removeAll(uint64_t owner);

    bool contains(uint64_t id) const;
    // Changes with the content, never the same twice; 0: there is no such mesh (or not that part of it).
    uint64_t revision(uint64_t id) const;
    uint64_t drawnRevision(uint64_t id) const;
    uint64_t collisionRevision(uint64_t id) const;
    // Grows with every change of any mesh: nothing to compare while it stays the same.
    uint64_t generation() const;
    void touch();  // for meshes kept elsewhere that a renderer watches the same way (addRuntimeMesh, me/assets/Mesh.h)
    std::string name(uint64_t id) const;  // "" when there is none
    struct Stats {
        size_t meshes = 0;
        uint64_t bytes = 0;
    };
    Stats stats() const;

    // ---- for AssetDatabase and me::vfs
    // Where a file of an id is; also when there is no such mesh (yet).
    static std::filesystem::path file(uint64_t id, const char* extension);
    // The content of such a path; null: another path, or not there. `revision`: of the content.
    RuntimeMeshBytes find(const std::filesystem::path& file, uint64_t* revision = nullptr) const;
    static bool isFile(const std::filesystem::path& file);  // a path file() makes

private:
    RuntimeMeshes();
    ~RuntimeMeshes();
    RuntimeMeshes(const RuntimeMeshes&) = delete;
    RuntimeMeshes& operator=(const RuntimeMeshes&) = delete;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me
