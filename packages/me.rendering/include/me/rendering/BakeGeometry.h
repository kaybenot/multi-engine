#pragma once
// What packages add to a bake of the scene's light besides the models of entities (terrains). Like DeformedMesh.h: the baker
// (package me.lightbaking) knows nothing about them, it asks every source that is registered. Without a baker nothing happens.
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/core/Types.h"
#include "me/world/World.h"

namespace me {

// What is asked for.
struct BakeRegion {
    WorldPosition origin;     // the geometry given back counts from here
    float range = 0.0f;       // m around it on the ground; 0: everything
    float groundCell = 2.0f;  // m: large surfaces need no finer triangles than this
    uint32_t colorSize = 256;  // texels a side of the pictures of their color, about (0: none wanted)
    // A running game asks several times a second and may not wait: large surfaces come in pieces, each with a stamp and its
    // slow part put off (BakeGeometry::make), and what is not in memory yet is left out (`missing` is set).
    bool pieces = false;
    // With pieces: true for the stamp of a piece whose mesh and color the caller has: only its place is wanted.
    std::function<bool(uint64_t stamp)> known;
    bool* missing = nullptr;
    // False: nothing of the landscape (terrains and what grows on them), only what belongs to entities: a prefab on its own.
    bool landscape = true;
};

// One copy of a model. Its position counts from the group's transform.
struct BakePlace {
    Vec3 position;
    Quat rotation;
    Vec3 scale{1.0f, 1.0f, 1.0f};
    uint32_t tint = 0xFFFFFFFFu;  // sRGB RGBA8, times the material's color
};

// One of three: a mesh with a picture of its color (terrains), a mesh with materials (something bent), or a model at many
// places (plants): the bake then has its mesh and materials once.
struct BakeGeometry {
    EntityId entity = kInvalidEntity;  // whose it is
    // Whether its entity has to be Static, as one with a Model has. False: it never moves.
    bool needsStatic = false;
    std::shared_ptr<const MeshData> mesh;
    Mat4 transform = Mat4::identity();  // of the mesh or the places, into the region's space
    // The color of its surface (a mesh without materials of its own): RGBA8, sRGB, over UV 0..1; alpha 0: a hole.
    uint32_t colorWidth = 0, colorHeight = 0;
    std::vector<uint8_t> color;
    // Instead of the picture: what a Model with this mesh and material shows. BuiltinMaterial::DefaultLit: the mesh's own ones.
    uint64_t material = 0;
    // Instead of a mesh: the AssetId of a model (or a BuiltinMesh), and where it stands. `material` as above (0: the model's own).
    uint64_t model = 0;
    std::vector<BakePlace> places;
    // With BakeRegion::pieces. The same stamp: the same mesh, color and places (never 0).
    uint64_t stamp = 0;
    // Fills in mesh and color, on any thread; empty: they are there, or known.
    std::function<void(BakeGeometry&)> make;
    // Only entities a bake may use (lightBakingOf) belong here, but the source need not look: the baker leaves the others out.
};

using BakeGeometrySource = void (*)(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out);

// Called on the thread that owns the world. The same function twice counts once.
void addBakeGeometrySource(BakeGeometrySource source);
void removeBakeGeometrySource(BakeGeometrySource source);
void collectBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out);

}  // namespace me
