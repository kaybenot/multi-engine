#pragma once
// Meshes whose vertices something else moves on the CPU (cloth, ropes, jelly: package me.softbody). Like SkinnedPose.h: the
// renderer knows nothing about them, it asks the source for the vertices of each entity it draws this frame. Without a
// source (or for an entity it does not move) the model is drawn as its mesh is stored.
#include <cstdint>

#include "me/assets/Mesh.h"
#include "me/core/Types.h"
#include "me/world/World.h"

namespace me {

struct DeformedMesh {
    // The mesh that gives the indices, the materials and how many vertices there are: 0 = the entity's Model.mesh, else
    // this one in its place (a generated grid or tube: gridMeshId, tubeMeshId).
    uint64_t mesh = 0;
    // Every vertex of that mesh in its order, in model space (before the entity's Transform). Valid until the world changes
    // or the next frame. Null: only `mesh` is replaced, drawn as it is stored.
    const MeshVertex* vertices = nullptr;
    uint32_t vertexCount = 0;
    Vec3 boundsMin, boundsMax;  // of `vertices`
};

class DeformedMeshSource {
public:
    virtual ~DeformedMeshSource() = default;
    // The mesh of an entity with a Model in this world, false = nothing of this source.
    virtual bool deformed(const World& world, EntityId entity, DeformedMesh& out) const = 0;
};

// The process-wide source (nullptr = none). Set by me.softbody while it is loaded.
DeformedMeshSource* deformedMeshSource();
void setDeformedMeshSource(DeformedMeshSource* source);

}  // namespace me
