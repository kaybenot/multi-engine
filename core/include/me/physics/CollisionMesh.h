#pragma once
// Collision meshes (.col): the triangles a Mesh collider collides with, without anything the
// renderer needs (normals, colors, UVs). Importers write one next to a model's .mesh
// (Library/Imported/<id>.col); the dedicated server only gets these, never the .mesh files.
//
// Header only, so importers (editor libraries) can write them without linking physics.
//
//   "MECOL" + version byte, uint32 vertex count, uint32 index count, float x/y/z per vertex,
//   uint32 per index (three per triangle). Little endian.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "me/core/Types.h"
#include "me/core/VirtualFiles.h"

namespace me {

struct CollisionMesh {
    std::vector<Vec3> vertices;
    std::vector<uint32_t> indices;  // triangles
};

inline constexpr uint8_t kCollisionMeshVersion = 1;

// The file's content.
inline std::string collisionMeshBytes(const CollisionMesh& mesh) {
    static_assert(sizeof(Vec3) == 3 * sizeof(float));
    const char magic[6] = {'M', 'E', 'C', 'O', 'L', static_cast<char>(kCollisionMeshVersion)};
    const auto vc = static_cast<uint32_t>(mesh.vertices.size()), ic = static_cast<uint32_t>(mesh.indices.size());
    std::string out;
    out.reserve(sizeof(magic) + 8 + vc * sizeof(Vec3) + ic * sizeof(uint32_t));
    out.append(magic, sizeof(magic));
    out.append(reinterpret_cast<const char*>(&vc), 4);
    out.append(reinterpret_cast<const char*>(&ic), 4);
    if (vc) out.append(reinterpret_cast<const char*>(mesh.vertices.data()), vc * sizeof(Vec3));
    if (ic) out.append(reinterpret_cast<const char*>(mesh.indices.data()), ic * sizeof(uint32_t));
    return out;
}

inline bool writeCollisionMesh(const std::filesystem::path& path, const CollisionMesh& mesh, std::string* error = nullptr) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    const std::string bytes = collisionMeshBytes(mesh);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) {
        if (error) *error = "cannot write " + path.string();
        return false;
    }
    return true;
}

inline bool readCollisionMesh(const std::filesystem::path& path, CollisionMesh& mesh, std::string* error = nullptr) {
    vfs::IStream in(path);  // loose, or in a game build's content package
    if (!in) {
        if (error) *error = "cannot open " + path.string();
        return false;
    }
    char magic[6] = {};
    uint32_t vc = 0, ic = 0;
    in.read(magic, 6);
    in.read(reinterpret_cast<char*>(&vc), 4);
    in.read(reinterpret_cast<char*>(&ic), 4);
    if (!in || std::memcmp(magic, "MECOL", 5) != 0 || static_cast<uint8_t>(magic[5]) != kCollisionMeshVersion || ic % 3 != 0 ||
        vc > (1u << 26) || ic > (1u << 28)) {
        if (error) *error = path.string() + ": not a collision mesh";
        return false;
    }
    mesh.vertices.resize(vc);
    mesh.indices.resize(ic);
    static_assert(sizeof(Vec3) == 3 * sizeof(float));
    if (vc) in.read(reinterpret_cast<char*>(mesh.vertices.data()), static_cast<std::streamsize>(vc * sizeof(Vec3)));
    if (ic) in.read(reinterpret_cast<char*>(mesh.indices.data()), static_cast<std::streamsize>(ic * sizeof(uint32_t)));
    if (!in) {
        if (error) *error = path.string() + ": truncated";
        return false;
    }
    for (uint32_t i : mesh.indices)
        if (i >= vc) {
            if (error) *error = path.string() + ": index out of range";
            return false;
        }
    return true;
}

}  // namespace me
