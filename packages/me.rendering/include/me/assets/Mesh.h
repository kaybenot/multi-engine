#pragma once
// The engine's own mesh format (.mesh). Models are imported once in the editor (assimp) and
// stored like this in Library/Imported; the game and the renderer only ever read .mesh files:
// no FBX/glTF parsing at run time, no importer in shipped builds.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Types.h"

namespace me {

struct MeshVertex {
    float position[3];
    float normal[3];
    uint32_t color;  // RGBA8 (material base color baked per vertex for now)
    float uv[2];
    uint32_t tangent;  // packTangent(): where the texture's U grows, for normal maps. 0: none, shaders work it out per pixel
    uint16_t lightUv[2];  // its place in the object's lightmap, 0..65535 = 0..1: no two triangles share one. All 0 in a mesh without
};
static_assert(sizeof(MeshVertex) == 44);

// Skinned meshes: which bones move a vertex and how much (parallel to MeshData::vertices).
// Up to four influences; weights are unorm16 and add up to 65535. Bone indices point into the
// model's skeleton (Library/Imported/<id>.skel, package me.animation), parents before children.
struct SkinVertex {
    uint16_t joints[4];
    uint16_t weights[4];
};
static_assert(sizeof(SkinVertex) == 16);

// A part of a mesh drawn with its own material (a model file's materials: skin, armor, hair...).
struct SubMesh {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint64_t material = 0;  // AssetId of the .mat made by the importer (0 = the engine's default material)
};
static_assert(sizeof(SubMesh) == 16);

// A copy of the mesh with fewer triangles, drawn when it is far away: its triangles use the same vertices. Made by the
// importers and for meshes made in code (me/assets/MeshLods.h, docs/design/mesh-lod.md).
struct MeshLod {
    float error = 0.0f;             // m, how far its surface is from the full mesh's at most
    std::vector<uint32_t> indices;
    std::vector<SubMesh> parts;     // one for each part of the mesh (one when it has no parts), ranges of `indices`
};

// A blend shape (morph target): how far each vertex it moves goes when its weight is 1, relative to the stored mesh. Only
// those vertices are listed. Weights are the entity's (me/rendering/BlendShapes.h); docs/design/blend-shapes.md.
struct BlendShapeDelta {
    uint32_t vertex = 0;
    float position[3] = {};              // m, model space (the bind pose of skinned meshes)
    int16_t normal[3] = {};              // packShapeDirection(): the change of the unit vector (tangents follow the normal)
    uint16_t unused = 0;
};
static_assert(sizeof(BlendShapeDelta) == 24);
struct BlendShape {
    std::string name;      // as in the model file; the same in every mesh of the file is one shape
    float weight = 0.0f;   // what it has when nothing sets it
    std::vector<BlendShapeDelta> deltas;  // by vertex, each at most once
};

struct MeshData {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    Vec3 boundsMin;   // of the vertices as stored (the bind pose for skinned meshes)
    Vec3 boundsMax;
    // Skinned meshes only (empty otherwise): one entry per vertex, and the skeleton's bone count.
    std::vector<SkinVertex> skin;
    uint32_t boneCount = 0;
    // Parts with their own materials, covering the indices in order (empty: one part, all indices,
    // the default material). A Model with a material of its own draws every part with it.
    std::vector<SubMesh> submeshes;
    // Simplified copies, from the most detailed to the simplest (empty: always drawn whole). `indices` is the full mesh:
    // physics, navigation and sound use that one.
    std::vector<MeshLod> lods;
    // Vertices only the simplified copies use (leaves that grew because others went): index vertices.size() is the first of
    // them. Never in skinned meshes and those with blend shapes.
    std::vector<MeshVertex> lodVertices;
    std::vector<BlendShape> shapes;  // empty for most meshes

    /// It can have a lightmap: its vertices have places in one (MeshVertex::lightUv).
    bool hasLightUvs() const;
    bool skinned() const { return boneCount > 0 && skin.size() == vertices.size() && !vertices.empty(); }
};

bool writeMesh(const std::filesystem::path& path, const MeshData& mesh, std::string* error = nullptr);
// What writeMesh() writes. `simplifyWhenRead`: without the mesh's own simplified copies; readMesh() makes them, so whoever draws
// the mesh pays for them, on the job that loads it (for meshes in memory only, not for files).
std::string meshBytes(const MeshData& mesh, bool simplifyWhenRead = false);
bool readMesh(const std::filesystem::path& path, MeshData& mesh, std::string* error = nullptr);
void computeBounds(MeshData& mesh);
void computeNormals(MeshData& mesh);  // smooth: each vertex between the triangles that share it
// Format version of a .mesh file (0 if it is not one): importers redo older files.
uint32_t meshFileVersion(const std::filesystem::path& path);
inline constexpr uint32_t kMeshFileVersion = 8;  // 2: skin, 3: submeshes, 4: simplified copies, 5: tangents, 6: places in a lightmap, 7: blend shapes, 8: vertices of the simplified copies

// ---- blend shapes
// The vertices [from] copied to the end of the mesh move with every shape as the originals do. Whoever adds copies of vertices
// calls it once for all of them: sources[i] is what vertex mesh.vertices.size() - sources.size() + i was copied from.
void copyShapeDeltas(MeshData& mesh, const std::vector<uint32_t>& sources);
// The mesh's vertices were made again from old ones: sources[v] is what vertex v was.
void remapShapeDeltas(MeshData& mesh, const std::vector<uint32_t>& sources);
// Vertices that are the same in everything, their shapes included, become one, and the triangles are put in an order that is quick
// to draw. For importers: lips that touch in the file stay two vertices, they move apart.
void weldVertices(MeshData& mesh);
// Shapes without a change of the normals (files often leave it out) get one from how the surface bends.
void buildShapeNormals(MeshData& mesh);
// The mesh with its shapes at these weights (one each; missing ones: 0), bounds included; what the GPU does every frame.
void applyShapes(MeshData& mesh, const std::vector<float>& weights);

// Placeholder: unit cube standing on the ground (y from 0 to 1), white.
MeshData makeCubeMesh();
// Previews (material / shader graph): a UV sphere around the origin and a flat square (+Y up).
MeshData makeSphereMesh(float radius = 0.5f, int segments = 48, int rings = 24);
MeshData makePlaneMesh(float size = 1.0f);

// Built-in meshes (Entity > 3D Object): reserved asset ids, made on the fly (never files), standing
// on the ground: a 1 m cube (what a new Model shows), a sphere and a cylinder 1 m wide and high, a
// 1 x 1 m plane, a capsule 1 m wide and 2 m high. A Model's mesh may name them like any imported model.
enum class BuiltinMesh : uint64_t {
    Sphere = 0x4D45'0000'0000'0001ull,
    Plane = 0x4D45'0000'0000'0002ull,
    Cylinder = 0x4D45'0000'0000'0003ull,
    Capsule = 0x4D45'0000'0000'0004ull,
    Cube = 0x4D45'0000'0000'0005ull,
};
// False when `assetId` is not a built-in mesh.
bool builtinMesh(uint64_t assetId, MeshData& out);
const char* builtinMeshName(uint64_t assetId);  // "Sphere", ...; nullptr when it is not one

// Generated meshes: made on the fly from their id like the built-in ones. They are what cloth and ropes are drawn with
// (package me.softbody moves their vertices, me/rendering/DeformedMesh.h).
//  - A grid of columns x rows squares, 1 x 1 m around the origin, facing +Z, (columns + 1) * (rows + 1) vertices row by row from
//    the top left. Unless it is one-sided the same vertices follow once more, facing -Z.
//  - A tube 1 m long around the Y axis from y = 0 down, 1 m wide: segments + 1 rings of sides + 1 vertices, then the two
//    ends (each: its center, then sides + 1 vertices around).
uint64_t gridMeshId(uint32_t columns, uint32_t rows, bool oneSided = false);
uint64_t tubeMeshId(uint32_t segments, uint32_t sides);

// Meshes made while running, which are no file and follow from no id: a guard rail bent along a curve (package me.splines).
// The id works wherever builtinMesh() is asked, a Model's mesh included, until it is removed: renderers that have drawn it
// notice and free their copies. Any thread.
uint64_t addRuntimeMesh(std::shared_ptr<const MeshData> mesh);
void removeRuntimeMesh(uint64_t id);
bool hasRuntimeMesh(uint64_t id);

// The same for game code (C#: RuntimeMeshes.Set), under a name both ends of a network game work the id out from, with
// collision, and used like an imported model: me/assets/RuntimeMeshes.h says what an owner is and when it goes. Bounds and
// normals must be there (computeBounds, computeNormals). `simplify`: who draws it makes the simplified copies for the distance
// (meshBytes) unless mesh.lods has some. 0 with `error` when it is no usable mesh. Any thread.
uint64_t setRuntimeMesh(uint64_t owner, std::string_view name, const MeshData& mesh, bool draw, bool collide, std::string* error = nullptr, bool simplify = false);

inline uint32_t packColor(float r, float g, float b, float a = 1.0f) {
    auto c = [](float v) { return static_cast<uint32_t>(v <= 0 ? 0 : v >= 1 ? 255 : v * 255.0f + 0.5f); };
    return c(r) | (c(g) << 8) | (c(b) << 16) | (c(a) << 24);
}

// MeshVertex::tangent, RGBA8 snorm: a unit vector and in the last byte which way the bitangent goes. The bitangent is
// cross(normal, tangent) * sign and points to the top of the image (normal maps with green up, as in glTF).
inline uint32_t packTangent(Vec3 t, bool mirrored) {
    auto c = [](float v) {
        const float s = (v <= -1 ? -1.0f : v >= 1 ? 1.0f : v) * 127.0f;
        return static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(s < 0 ? s - 0.5f : s + 0.5f)));
    };
    return c(t.x) | (c(t.y) << 8) | (c(t.z) << 16) | (c(mirrored ? -1.0f : 1.0f) << 24);
}
// The vector (about unit length) and whether it is mirrored; false when the vertex has none.
inline bool unpackTangent(uint32_t packed, Vec3& t, bool& mirrored) {
    if (packed == 0) return false;
    auto c = [packed](int shift) { return static_cast<float>(static_cast<int8_t>(static_cast<uint8_t>(packed >> shift))) / 127.0f; };
    t = {c(0), c(8), c(16)};
    mirrored = c(24) < 0;
    return true;
}

// BlendShapeDelta::normal: a unit vector changes by -2..2 along an axis.
inline int16_t packShapeDirection(float v) {
    const float s = (v <= -2 ? -1.0f : v >= 2 ? 1.0f : v * 0.5f) * 32767.0f;
    return static_cast<int16_t>(s < 0 ? s - 0.5f : s + 0.5f);
}
inline float unpackShapeDirection(int16_t v) { return static_cast<float>(v) / 32767.0f * 2.0f; }

// MeshVertex::lightUv of a place in the lightmap (0..1).
inline uint16_t packLightUv(float v) { return static_cast<uint16_t>(v <= 0 ? 0 : v >= 1 ? 65535 : v * 65535.0f + 0.5f); }

}  // namespace me
