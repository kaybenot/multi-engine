// What the panels that are classes of their own (PanelContext.h) ask the editor to do.
#include <algorithm>

#include "EditorApp.h"

namespace me::editor {

namespace fs = std::filesystem;

void EditorApp::setupPanels() {
    panels_.project = [this]() -> const Project* { return projectOpen_ ? &project_ : nullptr; };
    panels_.openScript = [this](const fs::path& file, int line, int column) { openScript(file, line, column); };
    panels_.componentFields = [this](const ComponentDesc& desc, uint8_t* data, bool readOnly) {
        return inspector_.drawFields(desc, data, nullptr, readOnly, false);
    };
    panels_.showProjectSettings = [this](const std::string& page) { projectSettings_.show(page); };
    panels_.forEachPackage = [this](const char* what, const std::function<void(EditorPackage&)>& fn) { forEachPackage(what, fn); };

    panels_.toolbarItems = [this](const char* toolbar) { drawManagedToolbarItems(toolbar); };
    panels_.time = [this] { return editorTime_; };

    game_.setHost({
        .window = [this] { return window_; },
        .sceneDock = [this] { return sceneView_.dockId(); },
        .warmup = [this] { return playWarmup_.get(); },
        .guard = [this](const char* what, const std::function<void()>& fn) { guard(what, fn); },
    });
    sceneView_.setHost({
        .playWorldItems = [this] { drawPlayWorldItems(); },
        .placeAsset = [this](AssetId asset, Vec3 position) { placeAsset(asset, position); },
        .gameAspect = [this] { return game_.aspect(); },
    });
    hierarchy_.setHost({
        .createEntityItems = [this] { drawCreateEntityItems(); },
        .playWorldItems = [this] { drawPlayWorldItems(); },
        .createPrefab = [this](EntityId e) { createPrefabFromEntity(e, inAssets(content_.folder()) ? content_.folder() : project_.assetsDir() / "Prefabs"); },
        .placeAsset = [this](AssetId asset) { placeAsset(asset, sceneView_.placementPoint()); },
    });
    inspector_.setHost({
        .customizeField =
            [this](const ComponentDesc& desc, const FieldDesc& field, const uint8_t* data, FieldWidget& widget) {
                for (const ActivePackage& m : editorPackages_)
                    if (!m.faulted && m.module && m.module->customizeField(desc, field, data, widget)) break;
            },
        .managedFieldHints = [this](const ComponentDesc& desc, const FieldDesc& field, FieldWidget& widget) { applyManagedFieldHints(desc, field, widget); },
        .managedInspector = [this](World& world, EntityId e, const ComponentDesc& desc, bool& replaced) { return drawManagedInspector(world, e, desc, replaced); },
        .fileUndo = [this](const fs::path& file) -> UndoStack& { return assetUndo(file); },
        .newComponent =
            [this] {
                createKind_ = CreateKind::Script;
                createScriptKind_ = ScriptKind::Component;
                createFolder_ = project_.scriptsDir() / "Shared";
                nameBuffer_[0] = 0;
                openModal(Modal::CreateItem);
            },
        .placeAsset = [this](AssetId asset) { placeAsset(asset, sceneView_.placementPoint()); },
        .prefabFromModel = [this](AssetId model) { createPrefabFromModel(model, project_.assetsDir() / "Prefabs"); },
        .openPrefab = [this](const fs::path& file) { openPrefab(file); },
        .showFolder = [this](const fs::path& folder) { content_.showFolder(folder); },
        .showMap =
            [this](const std::string& map) {
                if (!map.empty()) mapsPanel_.select(map);
                projectSettings_.show("Maps");
            },
    });
    prefabs_.setHost({
        .project = [this]() -> const Project* { return projectOpen_ ? &project_ : nullptr; },
        .fileWritten =
            [this](const fs::path& file) {
                if (inspector_.prefabFile() == file) inspector_.reloadPrefabFile();
            },
    });
    maps_.setHost({
        .saveProjectSettings = [this] { saveProjectSettings(); },
        .sceneOpened = [this] { forEachPackage("onEvent", [](EditorPackage& m) { m.onEvent(EditorEvent::SceneOpened); }); },
    });
    mapsPanel_.setHost({
        .runOrAskToSave = [this](std::function<void()> action) { runOrAskToSaveAll(std::move(action)); },
        .placementPoint = [this] { return sceneView_.placementPoint(); },
    });
    aiAssistants_.setHost({
        .hideWindow = [this] { app_->hide(); },
        .refreshAiFiles = [this] { refreshAiFiles(); },
        .buildConfig = buildConfig(),
    });
    assetPicker_.setHost({
        .thumbnails = [this] { return thumbnails_.get(); },
        .showFolder = [this](const fs::path& folder) { content_.showFolder(folder); },
    });
    content_.setHost({
        .createItems = [this](const fs::path& folder) { drawCreateMenuItems(folder); },
        .importFiles = [this] { showOpenDialog(DialogKind::ImportFiles); },
        .askDelete =
            [this](const fs::path& path) {
                deleteTarget_ = path;
                openModal(Modal::Delete);
            },
        .move = [this](const fs::path& from, const fs::path& toFolder) { return movePath(from, toFolder); },
        .rename = [this](const fs::path& from, const std::string& newName) { return renamePath(from, newName); },
        .duplicate = [this](const fs::path& path) { duplicatePath(path); },
        .openPrefab = [this](const fs::path& file) { openPrefab(file); },
        .placeAsset = [this](AssetId asset) { placeAsset(asset, sceneView_.placementPoint()); },
        .prefabFromEntity = [this](EntityId e, const fs::path& folder) { return createPrefabFromEntity(e, folder); },
        .prefabFromModel = [this](AssetId model, const fs::path& folder) { createPrefabFromModel(model, folder); },
        .assetChanged = [this](AssetId id) { assetChanged(id); },
        .thumbnails = [this] { return thumbnails_.get(); },
        .fileBadge =
            [this](const fs::path& path, uint32_t& color, const char*& tooltip) {
                for (const ActivePackage& m : editorPackages_)
                    if (!m.faulted && m.module && m.module->fileBadge(path, color, tooltip)) return true;
                return false;
            },
    });
    buildSettings_.setHost({
        .buildGame = [this](bool runAfter) { startGameBuild(runAfter); },
        .runServer = [this] { runServer(); },
        .runWebGame = [this] { runWebGame(); },
        .runClient = [this](const std::string& graphics) { runClient(graphics); },
    });
    preferences_.setHost({
        .askFontFile = [this](render::UiFont which) { showOpenDialog(which == render::UiFont::Interface ? DialogKind::InterfaceFont : DialogKind::CodeFont); },
        .mcpChanged =
            [this](bool restart) {
                if (restart) aiAssistants_.startServer();
                else aiAssistants_.applyOptions();
            },
    });
    projectSettings_.setHost({
        .reloadPackages = [this] { reloadPackages(); },
        .gameTypeChanged =
            [this] {
                play_.defaultsFor(project_.settings.player.gameType);
                aiFilesDirty_ = true;  // AGENTS.md names the game type (written after the settings are saved)
            },
        .startModeChanged = [this] { aiFilesDirty_ = true; },
        .managedPages = [this]() -> const std::vector<ProjectSettingsPanel::ManagedPage>& { return managedSettingsPages_; },
        .drawManagedPage = [this](const std::string& page, ProjectSettings& settings) { return drawManagedSettingsPage(page, settings); },
    });
    packageManager_.setHost({
        .askUrl = [this] { openModal(Modal::AddPackage); },
        .askFolder = [this] { showOpenDialog(DialogKind::PackageFolder); },
        .setEnabled = [this](const std::string& id, bool enabled) {
            if (enabled) setPackageEnabled(id, true);
            else runOrAskToSaveDocuments([this, id] { setPackageEnabled(id, false); });  // its windows close with it
        },
        .closeWindows = [this](std::function<void()> then) { runOrAskToSaveDocuments(std::move(then)); },
        .reload = [this] { reloadPackages(); },
        .reloadLater = [this] { packagesDirty_ = true; },
        .reloadAndBuildLater = [this] { packagesDirty_ = scriptsAfterReload_ = true; },
        .openDocumentation = [this](const std::string& page) { openDocumentation(page); },
        .showFolder = [this](const fs::path& folder) { content_.showFolder(folder); },
        .hasNativeSource = hasNativeSource,
        .outdated = [this](const PackageManifest& m) { return nativePackageOutdated(m); },
        .build = [this](const std::vector<std::string>& ids) { startPackageBuild(ids); },
        .buildOutdated = [this] { buildOutdatedPackages(); },
        .clearBuild = [this](const std::string& folder) { clearPackageBuild(folder); },
    });
}

}  // namespace me::editor
