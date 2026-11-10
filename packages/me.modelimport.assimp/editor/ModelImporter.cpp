#include "ModelImporter.h"

#include <assimp/Importer.hpp>
#include <assimp/material.h>
#include <assimp/postprocess.h>
#include <assimp/scene.h>
#include <nlohmann/json.hpp>

#include "me/assets/Scene.h"
#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {
fs::path metaOf(const fs::path& file) {
    fs::path m = file;
    m += ".meta";
    return m;
}
}  // namespace

ImportSettings readImportSettings(const fs::path& modelFile) {
    ImportSettings s;
    nlohmann::json j;
    if (scene::readJson(metaOf(modelFile), j)) s.scale = j.value("importScale", 1.0f);
    return s;
}

void writeImportSettings(const fs::path& modelFile, const ImportSettings& settings) {
    nlohmann::json j;
    scene::readJson(metaOf(modelFile), j);  // keep the guid
    j["importScale"] = settings.scale;
    scene::writeJson(metaOf(modelFile), j);
}

bool importModel(const fs::path& source, const ImportSettings& settings, MeshData& out, std::string* error) {
    Assimp::Importer importer;
    importer.SetPropertyInteger(AI_CONFIG_PP_SBP_REMOVE, aiPrimitiveType_POINT | aiPrimitiveType_LINE);
    importer.SetPropertyBool(AI_CONFIG_FBX_CONVERT_TO_M, true);  // FBX files are often in centimeters
    const unsigned flags = aiProcess_Triangulate | aiProcess_JoinIdenticalVertices | aiProcess_GenNormals |
                           aiProcess_PreTransformVertices | aiProcess_SortByPType | aiProcess_ImproveCacheLocality |
                           aiProcess_RemoveRedundantMaterials | aiProcess_FindInvalidData | aiProcess_ValidateDataStructure;
    const std::u8string utf8 = source.u8string();
    const aiScene* scene = importer.ReadFile(reinterpret_cast<const char*>(utf8.c_str()), flags);
    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || scene->mNumMeshes == 0) {
        if (error) *error = importer.GetErrorString()[0] ? importer.GetErrorString() : "no meshes in file";
        return false;
    }

    out = MeshData{};
    for (unsigned m = 0; m < scene->mNumMeshes; ++m) {
        const aiMesh* mesh = scene->mMeshes[m];
        if (!(mesh->mPrimitiveTypes & aiPrimitiveType_TRIANGLE)) continue;

        aiColor4D base(1, 1, 1, 1);
        if (mesh->mMaterialIndex < scene->mNumMaterials) {
            const aiMaterial* mat = scene->mMaterials[mesh->mMaterialIndex];
            if (mat->Get(AI_MATKEY_BASE_COLOR, base) != AI_SUCCESS) mat->Get(AI_MATKEY_COLOR_DIFFUSE, base);
        }

        const uint32_t first = static_cast<uint32_t>(out.vertices.size());
        for (unsigned i = 0; i < mesh->mNumVertices; ++i) {
            MeshVertex v{};
            v.position[0] = mesh->mVertices[i].x * settings.scale;
            v.position[1] = mesh->mVertices[i].y * settings.scale;
            v.position[2] = mesh->mVertices[i].z * settings.scale;
            if (mesh->HasNormals()) {
                v.normal[0] = mesh->mNormals[i].x;
                v.normal[1] = mesh->mNormals[i].y;
                v.normal[2] = mesh->mNormals[i].z;
            } else {
                v.normal[1] = 1.0f;
            }
            aiColor4D c = base;
            if (mesh->HasVertexColors(0)) {
                const aiColor4D& vc = mesh->mColors[0][i];
                c = aiColor4D(c.r * vc.r, c.g * vc.g, c.b * vc.b, c.a * vc.a);
            }
            v.color = packColor(c.r, c.g, c.b, c.a);
            if (mesh->HasTextureCoords(0)) {
                v.uv[0] = mesh->mTextureCoords[0][i].x;
                v.uv[1] = mesh->mTextureCoords[0][i].y;
            }
            out.vertices.push_back(v);
        }
        for (unsigned f = 0; f < mesh->mNumFaces; ++f) {
            const aiFace& face = mesh->mFaces[f];
            if (face.mNumIndices != 3) continue;
            for (int k = 0; k < 3; ++k) out.indices.push_back(first + face.mIndices[k]);
        }
    }
    if (out.indices.empty()) {
        if (error) *error = "no triangles in file";
        return false;
    }
    computeBounds(out);
    return true;
}

std::vector<AssetId> importOutdatedModels(AssetDatabase& assets, bool force) {
    std::vector<AssetId> imported;
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::Model) continue;
        fs::path target = assets.importedPath(info->id, ".mesh");
        std::error_code ec;
        bool outdated = force || !fs::exists(target, ec);
        if (!outdated) {
            auto built = fs::last_write_time(target, ec);
            outdated = fs::last_write_time(info->path, ec) > built || fs::last_write_time(metaOf(info->path), ec) > built;
        }
        if (!outdated) continue;
        MeshData mesh;
        std::string error;
        if (importModel(info->path, readImportSettings(info->path), mesh, &error) && writeMesh(target, mesh, &error)) {
            logInfo("import: {} ({} vertices, {} triangles)", info->relative, mesh.vertices.size(), mesh.indices.size() / 3);
            imported.push_back(info->id);
        } else {
            logError("import: {}: {}", info->relative, error);
        }
    }
    return imported;
}

}  // namespace me::editor
