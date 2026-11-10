#pragma once
// The engine's own mesh format (.mesh). Models are imported once in the editor (assimp) and
// stored like this in Library/Imported; the game and the renderer only ever read .mesh files:
// no FBX/glTF parsing at run time, no importer in shipped builds.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "me/core/Types.h"

namespace me {

struct MeshVertex {
    float position[3];
    float normal[3];
    uint32_t color;  // RGBA8 (material base color baked per vertex for now)
    float uv[2];
};
static_assert(sizeof(MeshVertex) == 36);

struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    Vec3 boundsMin;
    Vec3 boundsMax;
};

bool writeMesh(const std::filesystem::path& path, const MeshData& mesh, std::string* error = nullptr);
bool readMesh(const std::filesystem::path& path, MeshData& mesh, std::string* error = nullptr);
void computeBounds(MeshData& mesh);

// Placeholder: unit cube standing on the ground (y from 0 to 1), white.
MeshData makeCubeMesh();
// Previews (material / shader graph): a UV sphere around the origin and a flat square (+Y up).
MeshData makeSphereMesh(float radius = 0.5f, int segments = 48, int rings = 24);
MeshData makePlaneMesh(float size = 1.0f);

inline uint32_t packColor(float r, float g, float b, float a = 1.0f) {
    auto c = [](float v) { return static_cast<uint32_t>(v <= 0 ? 0 : v >= 1 ? 255 : v * 255.0f + 0.5f); };
    return c(r) | (c(g) << 8) | (c(b) << 16) | (c(a) << 24);
}

}  // namespace me
