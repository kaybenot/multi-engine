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
};

}  // namespace

std::unique_ptr<EditorPackage> createModelImportEditor() { return std::make_unique<ModelImportModule>(); }

}  // namespace me::editor
