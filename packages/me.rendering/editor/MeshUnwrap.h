#pragma once
// Places in a lightmap for the triangles of a mesh (MeshVertex::lightUv): an import step, run by every importer that writes
// .mesh files, when the model's settings ask for it. docs/design/lightmaps.md
#include <cstdint>
#include <filesystem>
#include <string>

#include <nlohmann/json_fwd.hpp>

#include "me/assets/Mesh.h"

namespace me {

// "lightmap" in the model's .meta file; only what differs from the defaults is written.
struct UnwrapSettings {
    bool enabled = false;         // "uvs". Costs vertices (seams) and import time, so only models that get a lightmap have them
    float texelsPerMeter = 10.0f; // "texelsPerMeter": the detail the gaps between the pieces are made for. A bake may use any other
    uint32_t gap = 2;             // "gap": texels between two pieces, at that detail
    float maxStretch = 2.0f;      // "maxStretch": how uneven a piece may be before it is cut; less = more pieces, more even texels
};
UnwrapSettings readUnwrapSettings(const nlohmann::json& meta);
UnwrapSettings readUnwrapSettings(const std::filesystem::path& modelFile);  // from its .meta
void writeUnwrapSettings(nlohmann::json& meta, const UnwrapSettings& settings);
/// Turns the places on in the .meta of a model that has them off; true when the file changed (it then needs importing again).
bool enableLightUvs(const std::filesystem::path& modelFile);

/// Cuts the surface into pieces, lays them flat beside each other and stores where every vertex ends up. Vertices at cuts
/// are split (all their other data is copied), triangles keep their order. Replaces places the mesh has; does nothing
/// when they are off. Skinned meshes get none. Call it before buildMeshTangents and buildMeshLods.
bool unwrapMesh(MeshData& mesh, const UnwrapSettings& settings, std::string* error = nullptr);

}  // namespace me
