// Model import module (editor only): converts model files in Assets/ into .mesh files and
// shows their import settings in the inspector.
#include <algorithm>
#include <cctype>

#include "ModelImporter.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

class ModelImportModule final : public EditorPackage {
public:
    bool importsFile(const fs::path& file) const override { return AssetDatabase::typeFromExtension(file) == AssetType::Model; }

    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override { return importOutdatedModels(assets, force); }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type != AssetType::Model) return false;
        const fs::path& path = info.path;
        ImportSettings settings = readImportSettings(path);
        ImGui::SeparatorText(tr("Import"));
        ui::dragFloat(tr("Scale"), &settings.scale, 0.01f, 0.000001f, 1000000.0f, "%.6g");
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            writeImportSettings(path, settings);
            context_->refreshAssets();  // re-imports: the .meta is newer than the mesh
        }
        if (ImGui::Button(tr("Reimport"))) {
            MeshData mesh;
            std::string error;
            if (importModel(path, settings, mesh, &error) && writeMesh(context_->assets().importedPath(info.id, ".mesh"), mesh, &error)) {
                context_->renderer().invalidateMesh(info.id);
                logInfo("{}", trf("Reimported {} ({} triangles)", pathToUtf8(path.filename()), mesh.indices.size() / 3));
            } else {
                logError("{}", trf("Import failed: {}", error));
            }
        }
        return true;
    }

    // Tool for AI assistants (MCP): import settings and the size of a model.
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "model_import",
            .title = "Import / inspect a model",
            .description =
                "Imports a model file under Assets/ (FBX, glTF/GLB, OBJ, DAE, 3DS, PLY, STL) again, optionally with a new import "
                "scale (e.g. 0.01 for models made in centimetres), and returns its size in metres (bounds), vertex and triangle "
                "counts. Use it to check that a model has a sensible size before placing it.",
            .input = ToolSchema()
                         .string("path", "The model, e.g. 'Assets/Models/Tree.fbx'", true)
                         .number("scale", "New import scale (kept in the model's .meta)"),
            .timeoutSeconds = 120,
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    fs::path path = pathFromUtf8(args.string("path"));
                    if (path.is_relative()) path = context_->project().root / path;
                    const AssetInfo* info = context_->assets().findByPath(path.lexically_normal());
                    if (!info || info->type != AssetType::Model) throw ToolError("'" + args.string("path") + "' is not a model asset (assets_list type=Model shows them).");
                    ImportSettings settings = readImportSettings(info->path);
                    if (args.has("scale")) {
                        const double scale = args.number("scale");
                        if (!(scale > 0)) throw ToolError("The scale must be greater than 0.");
                        settings.scale = static_cast<float>(scale);
                        writeImportSettings(info->path, settings);
                    }
                    MeshData mesh;
                    std::string error;
                    if (!importModel(info->path, settings, mesh, &error) || !writeMesh(context_->assets().importedPath(info->id, ".mesh"), mesh, &error))
                        throw ToolError("Import failed: " + error);
                    context_->renderer().invalidateMesh(info->id);
                    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
                    for (const MeshVertex& v : mesh.vertices)
                        for (int i = 0; i < 3; ++i) {
                            mn[i] = std::min(mn[i], v.position[i]);
                            mx[i] = std::max(mx[i], v.position[i]);
                        }
                    nlohmann::json out{{"path", info->relative},
                                       {"assetId", AssetDatabase::idToString(info->id)},
                                       {"scale", settings.scale},
                                       {"vertices", mesh.vertices.size()},
                                       {"triangles", mesh.indices.size() / 3}};
                    if (!mesh.vertices.empty())
                        out["bounds"] = {{"min", {mn[0], mn[1], mn[2]}}, {"max", {mx[0], mx[1], mx[2]}}, {"size", {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]}}};
                    return ToolResult::json(out);
                },
        });
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createModelImportEditor() { return std::make_unique<ModelImportModule>(); }

}  // namespace me::editor
