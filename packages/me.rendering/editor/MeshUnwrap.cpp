#include "MeshUnwrap.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include <nlohmann/json.hpp>
#include <xatlas.h>

#include "me/assets/Scene.h"
#include "me/core/Math.h"

namespace me {
namespace {

std::filesystem::path metaOf(const std::filesystem::path& file) {
    std::filesystem::path meta = file;
    meta += ".meta";
    return meta;
}

double surfaceOf(const MeshData& mesh) {
    double area = 0.0;
    for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const auto at = [&](size_t k) {
            const float* p = mesh.vertices[mesh.indices[t + k]].position;
            return Vec3{p[0], p[1], p[2]};
        };
        area += 0.5 * static_cast<double>(std::sqrt(lengthSq(cross(at(1) - at(0), at(2) - at(0)))));
    }
    return area;
}

}  // namespace

UnwrapSettings readUnwrapSettings(const nlohmann::json& meta) {
    UnwrapSettings s;
    const auto it = meta.find("lightmap");
    if (it == meta.end() || !it->is_object()) return s;
    s.enabled = it->value("uvs", s.enabled);
    s.texelsPerMeter = std::max(it->value("texelsPerMeter", s.texelsPerMeter), 1e-4f);
    s.gap = std::max(it->value("gap", s.gap), 1u);
    s.maxStretch = std::max(it->value("maxStretch", s.maxStretch), 0.01f);
    return s;
}

UnwrapSettings readUnwrapSettings(const std::filesystem::path& modelFile) {
    nlohmann::json meta;
    return scene::readJson(metaOf(modelFile), meta) && meta.is_object() ? readUnwrapSettings(meta) : UnwrapSettings{};
}

void writeUnwrapSettings(nlohmann::json& meta, const UnwrapSettings& settings) {
    const UnwrapSettings usual;
    nlohmann::json j = nlohmann::json::object();
    if (settings.enabled != usual.enabled) j["uvs"] = settings.enabled;
    if (settings.texelsPerMeter != usual.texelsPerMeter) j["texelsPerMeter"] = settings.texelsPerMeter;
    if (settings.gap != usual.gap) j["gap"] = settings.gap;
    if (settings.maxStretch != usual.maxStretch) j["maxStretch"] = settings.maxStretch;
    if (j.empty()) meta.erase("lightmap");
    else meta["lightmap"] = std::move(j);
}

bool enableLightUvs(const std::filesystem::path& modelFile) {
    nlohmann::json meta;
    if (!scene::readJson(metaOf(modelFile), meta) || !meta.is_object()) return false;  // (no .meta: no asset)
    UnwrapSettings settings = readUnwrapSettings(meta);
    if (settings.enabled) return false;
    settings.enabled = true;
    writeUnwrapSettings(meta, settings);
    return scene::writeJson(metaOf(modelFile), meta);
}

bool unwrapMesh(MeshData& mesh, const UnwrapSettings& settings, std::string* error) {
    if (!settings.enabled || mesh.vertices.empty() || mesh.indices.empty() || mesh.skinned()) return true;
    const auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };
    const double area = surfaceOf(mesh);
    if (!(area > 0.0) || !std::isfinite(area)) return fail("its triangles have no area");

    const std::unique_ptr<xatlas::Atlas, void (*)(xatlas::Atlas*)> atlas(xatlas::Create(), xatlas::Destroy);
    xatlas::MeshDecl in;
    in.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
    in.vertexPositionData = mesh.vertices[0].position;
    in.vertexPositionStride = sizeof(MeshVertex);
    in.vertexNormalData = mesh.vertices[0].normal;
    in.vertexNormalStride = sizeof(MeshVertex);
    in.indexCount = static_cast<uint32_t>(mesh.indices.size());
    in.indexData = mesh.indices.data();
    in.indexFormat = xatlas::IndexFormat::UInt32;
    if (xatlas::AddMesh(atlas.get(), in) != xatlas::AddMeshError::Success) return fail("the triangles cannot be used");

    xatlas::ChartOptions charts;
    charts.maxCost = settings.maxStretch;
    xatlas::PackOptions pack;
    pack.padding = settings.gap;
    // the size the gaps are made for: a pebble still gets 64 texels a side, a mountain no more than 2048 (its bake has fewer
    // texels per meter)
    const double side = std::sqrt(area);
    pack.texelsPerUnit = static_cast<float>(std::clamp(side * static_cast<double>(settings.texelsPerMeter), 64.0, 2048.0) / side);
    xatlas::Generate(atlas.get(), charts, pack);
    if (atlas->meshCount != 1 || atlas->width == 0 || atlas->height == 0 || atlas->meshes[0].indexCount != mesh.indices.size())
        return fail("its surface cannot be laid flat");

    const xatlas::Mesh& flat = atlas->meshes[0];
    std::vector<MeshVertex> vertices(flat.vertexCount);
    std::vector<uint32_t> sources(flat.vertexCount);
    for (uint32_t v = 0; v < flat.vertexCount; ++v) {
        const xatlas::Vertex& from = flat.vertexArray[v];
        vertices[v] = mesh.vertices[from.xref];
        sources[v] = from.xref;
        // (without a piece: triangles without area)
        vertices[v].lightUv[0] = from.atlasIndex < 0 ? uint16_t{0} : packLightUv(from.uv[0] / static_cast<float>(atlas->width));
        vertices[v].lightUv[1] = from.atlasIndex < 0 ? uint16_t{0} : packLightUv(from.uv[1] / static_cast<float>(atlas->height));
    }
    remapShapeDeltas(mesh, sources);
    mesh.vertices = std::move(vertices);
    mesh.indices.assign(flat.indexArray, flat.indexArray + flat.indexCount);
    return true;
}

}  // namespace me
