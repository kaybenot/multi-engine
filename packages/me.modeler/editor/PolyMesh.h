#pragma once
// The modeler's editable mesh (package me.modeler, editor only).
//
// A PolyMesh is a list of points and faces with any number of corners (quads, n-gons), each face
// with its own color, material, UV mapping and smoothing group: what you model with. It is
// stored as JSON in a .polymesh file under Assets/ (an AssetType::Model, so the Model component,
// prefabs and the content browser take it like any model) and compiled by the modeler into what
// the game loads: the triangles of Library/Imported/<id>.mesh (renderer) and <id>.col (Mesh
// colliders, package me.physics). Games never read .polymesh files.
//
// Conventions: Y is up, meters, the corners of a face go counter-clockwise seen from outside
// (its normal follows the right-hand rule). Shapes are built standing on y = 0 around the origin
// unless their pivot says otherwise.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"

namespace me::modeler {

struct Vec2f {
    float x = 0, y = 0;
};

// How a face's texture coordinates are made.
enum class UvMode : uint8_t {
    World,   // meters along the axes the face looks at most (box projection): textures never stretch
    Planar,  // meters in the face's own plane, starting at its first corner
    Manual,  // the face's `uv` (imported models, the UV editor)
};

struct Face {
    std::vector<uint32_t> v;         // corners (indices into PolyMesh::points), counter-clockwise from outside
    std::vector<Vec2f> uv;           // Manual: one per corner (otherwise empty)
    uint32_t color = 0xFFC2BCB9u;    // RGBA8, sRGB: the graybox colors (the default material multiplies it)
    uint64_t material = 0;           // AssetId of a .mat / .shadergraph; 0 = the Model's material
    UvMode uvMode = UvMode::World;
    float uvScale = 1.0f;            // meters per texture repeat
    float uvRotation = 0.0f;         // degrees
    Vec2f uvOffset;
    uint32_t smooth = 0;             // smoothing group: faces of the same group (not 0) share normals
};

// A shape that can still be changed through its parameters (until its geometry is edited).
enum class ShapeKind : uint8_t { Box, Cylinder, Cone, Sphere, Plane, Stairs, Ramp, Arch, Door, Pipe, Prism, Torus, Count };
enum class Pivot : uint8_t { Bottom, Center, Corner };

struct ShapeParams {
    ShapeKind kind = ShapeKind::Box;
    Vec3 size{2.0f, 2.0f, 2.0f};  // width (x), height (y), depth (z); round shapes: diameter in x / z
    int segments[3] = {1, 1, 1};  // box / plane: cuts along x, y, z
    int sides = 16;               // round shapes: around; arch: along the curve
    int rings = 8;                // sphere: from pole to pole; torus: around the tube
    int steps = 8;                // stairs: number of steps
    float thickness = 0.25f;      // pipe wall, arch, door frame (m); torus: tube radius
    Vec2f opening{1.0f, 2.1f};    // door / window: width, height of the hole
    float sill = 0.0f;            // door / window: height of the hole above the bottom (0 = a door)
    bool sideWalls = true;        // stairs: closed sides down to the floor (false: floating steps)
    bool caps = true;             // cylinder / pipe / cone: closed ends
    bool inward = false;          // normals inside (a room to stand in)
    Pivot pivot = Pivot::Bottom;
    std::vector<Vec2f> outline;   // prism: the floor plan (x, z), counter-clockwise from above
    uint32_t color = 0xFFC2BCB9u;
};

struct PolyMesh {
    std::vector<Vec3> points;
    std::vector<Face> faces;
    std::optional<ShapeParams> shape;  // still parametric: the Modeler panel can change it
    uint32_t smoothAngleDegrees = 0;   // compile: faces meeting at less than this share normals (0 = only smoothing groups)

    bool empty() const { return faces.empty(); }
};

// ---------------------------------------------------------------- helpers
using EdgeKey = uint64_t;  // two point indices, the smaller one first
inline EdgeKey edgeKey(uint32_t a, uint32_t b) {
    if (a > b) std::swap(a, b);
    return (static_cast<uint64_t>(a) << 32) | b;
}
inline uint32_t edgeA(EdgeKey k) { return static_cast<uint32_t>(k >> 32); }
inline uint32_t edgeB(EdgeKey k) { return static_cast<uint32_t>(k & 0xFFFFFFFFu); }

Vec3 faceNormal(const PolyMesh& m, const Face& f);  // unit length (Newell); zero for degenerate faces
Vec3 faceCenter(const PolyMesh& m, const Face& f);
float faceArea(const PolyMesh& m, const Face& f);
void bounds(const PolyMesh& m, Vec3& min, Vec3& max);
// Every edge with the faces using it: for each, the face and the corner the edge starts at
// (the edge goes from corner c to c + 1 of that face).
struct EdgeUse {
    uint32_t face;
    uint32_t corner;
};
struct Topology {
    std::vector<std::pair<EdgeKey, std::vector<EdgeUse>>> edges;  // sorted by key
    const std::vector<EdgeUse>* find(EdgeKey k) const;
    std::vector<std::vector<uint32_t>> facesOfPoint;               // point -> faces
    size_t boundaryEdges = 0;                                       // used by one face
    size_t nonManifoldEdges = 0;                                    // used by three or more faces, or twice the same way
};
Topology buildTopology(const PolyMesh& m);
std::vector<EdgeKey> allEdges(const PolyMesh& m);
// Triangles of one face (indices into face.v), ear clipping in the face's plane (concave faces work).
std::vector<uint32_t> triangulateFace(const PolyMesh& m, const Face& f);

// Removes points no face uses, faces with fewer than 3 different corners, repeated corners.
// Point indices change (faces are updated).
void cleanup(PolyMesh& m);
// Merges points closer than `distance` (all of them, or the given ones). Returns how many went.
size_t weld(PolyMesh& m, float distance, const std::set<uint32_t>* only = nullptr);
void translate(PolyMesh& m, Vec3 offset);
void transformPoints(PolyMesh& m, const std::set<uint32_t>& pointsToMove, const Mat4& matrix);

// ---------------------------------------------------------------- shapes
PolyMesh makeShape(const ShapeParams& params);
const char* shapeName(ShapeKind kind);  // English: "Box", "Cylinder", ...
// Regenerates a parametric mesh from its shape, keeping face colors / materials where the face count allows.
bool rebuildShape(PolyMesh& m);

// ---------------------------------------------------------------- compile / files
// Triangles for the renderer: flat or smoothed normals, colors, UVs; one submesh per material.
MeshData compile(const PolyMesh& m);
// Positions and triangles only (Mesh colliders).
void compileCollision(const PolyMesh& m, std::vector<Vec3>& points, std::vector<uint32_t>& triangles);

nlohmann::json toJson(const PolyMesh& m);
bool fromJson(const nlohmann::json& j, PolyMesh& m, std::string* error = nullptr);
bool readPolyMesh(const std::filesystem::path& file, PolyMesh& m, std::string* error = nullptr);
bool writePolyMesh(const std::filesystem::path& file, const PolyMesh& m, std::string* error = nullptr);
inline constexpr int kPolyMeshVersion = 1;

// An imported model's triangles as an editable mesh: points closer than `weldDistance` merge,
// triangles of one plane become quads / n-gons when `mergeCoplanar` (angle in degrees).
struct ConvertOptions {
    float weldDistance = 0.001f;
    bool mergeCoplanar = true;
    float coplanarDegrees = 5.0f;
    bool keepUvs = true;
    bool keepColors = true;
    bool smoothNormals = false;  // smoothing group 1 on every face (round models)
};
struct ConvertReport {
    size_t triangles = 0, faces = 0, points = 0, welded = 0, boundaryEdges = 0, nonManifoldEdges = 0;
};
PolyMesh fromMeshData(const MeshData& mesh, const ConvertOptions& options, ConvertReport* report = nullptr);

// Wavefront OBJ (positions, UVs, n-gons, a group per material color) for other tools (Blender).
bool writeObj(const std::filesystem::path& file, const PolyMesh& m, std::string* error = nullptr);

// ---------------------------------------------------------------- picking
struct RayHit {
    float distance = -1.0f;
    uint32_t face = UINT32_MAX;
    Vec3 point, normal;
    bool hit() const { return face != UINT32_MAX; }
};
// Ray in the mesh's own space. Back faces are skipped unless `twoSided`.
RayHit raycast(const PolyMesh& m, Vec3 origin, Vec3 direction, bool twoSided = false);

}  // namespace me::modeler
