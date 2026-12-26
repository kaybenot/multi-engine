#pragma once
// Makes the simplified copies of a mesh (MeshData::lods): an import step, run by every importer that writes .mesh files, and
// for the meshes a game makes while it runs (in a background job: about 30 ms for 10 000 triangles).
// Each copy uses the vertices of the full mesh and only has fewer triangles, so skin weights, colors and texture
// coordinates stay what they were. Only leaves and other loose pieces that grow, because some of them go, have vertices of
// their own (MeshData::lodVertices). docs/design/mesh-lod.md
// Also the tangents normal maps are applied with (docs/design/material-maps.md).
#include <cstdint>

#include "me/assets/Mesh.h"

namespace me {

struct MeshLodSettings {
    bool enabled = true;
    uint32_t count = 6;           // most simplified copies (the full mesh is not counted)
    float reduction = 0.5f;       // triangles of a copy, as a share of the one before it
    uint32_t minTriangles = 64;   // a mesh or copy with fewer is not simplified further
    float maxError = 0.1f;        // the largest error a copy may have, as a share of the mesh's size
    bool keepEdges = false;       // open edges stay as they are: pieces of ground next to each other show no gap
    bool thinLeaves = true;       // of many loose pieces (leaves, stems, blades) some go and the others grow: plants do not get thin
    float extraVertices = 1.0f;   // most vertices grown pieces may add for all copies together, as a share of the mesh's: memory
    bool checkPictures = true;    // compares pictures of each copy and the full mesh: it is drawn from where they look the same on
};

/// Fills mesh.lods (replacing what is there). Leaves it empty when the mesh is small or cannot be simplified.
void buildMeshLods(MeshData& mesh, const MeshLodSettings& settings = {});

/// Gives the vertices that have none a tangent (MeshVertex::tangent), as MikkTSpace makes them: what programs that bake
/// normal maps use. A vertex whose triangles need different tangents (where a mirrored texture meets itself) is split, so
/// call it before buildMeshLods. Leaves alone triangles whose vertices all have one, and those without texture coordinates.
void buildMeshTangents(MeshData& mesh);

}  // namespace me
