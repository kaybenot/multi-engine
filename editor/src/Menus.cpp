// Menu bar (File, Edit, Assets, Entity, Component, Window, Tools, Help), play
// controls, status, keyboard shortcuts, the default window layout, Preferences and About.
#include <algorithm>
#include <cctype>
#include <cstring>
#include <format>
#include <map>

#include <imgui_internal.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "me/assets/Mesh.h"
#include "ComponentTree.h"
#include "EditorApp.h"
#include "me/core/EngineVersion.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Widgets.h"
#include "me/core/Log.h"
#include "me/netcode/NetComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

std::string_view shortName(std::string_view full) {
    size_t dot = full.rfind('.');
    return dot == std::string_view::npos ? full : full.substr(dot + 1);
}

// "Game.Shared.Health" -> "Game.Shared"
std::string_view namespaceOf(std::string_view full) {
    size_t dot = full.rfind('.');
    return dot == std::string_view::npos ? std::string_view() : full.substr(0, dot);
}

bool keyChord(ImGuiKeyChord chord) { return ImGui::IsKeyChordPressed(chord); }

}  // namespace

// ============================================================================ menu bar

void EditorApp::drawMainMenu() {
    if (!ImGui::BeginMainMenuBar()) return;
    if (!projectOpen_) {
        drawStartMenu();
        ImGui::EndMainMenuBar();
        return;
    }
    const bool editing = !play_.running();

    // ---- File: scenes, projects, building
    if (ImGui::BeginMenu(tr("File"))) {
        if (ImGui::MenuItem(tr("New Scene"), "Ctrl+N", false, editing)) scenes_.runOrAskToSave([this] { scenes_.newScene(); });
        if (ImGui::MenuItem(tr("Open Scene..."), "Ctrl+O", false, editing)) showOpenDialog(DialogKind::OpenScene);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Save"), "Ctrl+S", false, editing)) scenes_.save();
        if (ImGui::MenuItem(tr("Save As..."), "Ctrl+Shift+S", false, editing)) {
            std::strncpy(nameBuffer_, scenes_.displayName().c_str(), sizeof(nameBuffer_) - 1);
            openModal(Modal::SaveSceneAs);
        }
        if (ImGui::MenuItem(tr("Set as Startup Scene"), nullptr, false, editing && !edit_.file().empty()))
            setStartupScene(relativePath(edit_.file()));  // the default map's first scene
        ImGui::Separator();
        if (ImGui::MenuItem(tr("New Project..."))) scenes_.runOrAskToSave([this] { openModal(Modal::NewProject); });
        if (ImGui::MenuItem(tr("Open Project..."))) showOpenDialog(DialogKind::OpenProject);
        if (ImGui::MenuItem(tr("Clone Project from Git..."))) scenes_.runOrAskToSave([this] { openModal(Modal::CloneProject); });
        if (ImGui::BeginMenu(tr("Recent Projects"), settings_.recentProjects.size() > 1)) {
            for (const auto& p : settings_.recentProjects) {
                if (pathFromUtf8(p) == project_.root) continue;
                if (ImGui::MenuItem(p.c_str())) {
                    fs::path folder = pathFromUtf8(p);
                    runOrAskToSaveAll([this, folder] { openProject(folder); });
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Close Project"))) runOrAskToSaveAll([this] { closeProject(); });
        ImGui::Separator();
        const bool idle = !build_.game.job.running();
        if (ImGui::MenuItem(tr("Build Settings..."), "Ctrl+Shift+B")) focusWindow("BuildSettings");
        if (ImGui::MenuItem(tr("Build And Run"), "Ctrl+B", false, idle)) startGameBuild(true);
        forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::File); });
        drawManagedMenuItems("File");
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Exit"), "Alt+F4")) requestQuit();
        ImGui::EndMenu();
    }

    // ---- Edit: undo, selection, play mode, settings
    if (ImGui::BeginMenu(tr("Edit"))) {
        drawUndoMenuItems();  // of the focused window: the scene, a document, the settings, ...
        ImGui::Separator();
        const bool hasEntity = editing && selection_.hasEntity();
        if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D", false, hasEntity)) selection_.setPrimary(edit_.duplicate(selection_.primary()));
        if (ImGui::MenuItem(tr("Delete"), "Del", false, hasEntity)) {
            edit_.destroy(selection_.primary());
            selection_.dropPrimary();
        }
        if (ImGui::MenuItem(tr("Frame Selected"), "F", false, selection_.primary() != kInvalidEntity)) focusRequested_ = true;
        if (ImGui::MenuItem(tr("Rename"), "F2", false, hasEntity)) renameEntityRequested_ = true;
        ImGui::Separator();
        if (ImGui::MenuItem(play_.running() ? tr("Stop") : tr("Play"), "Ctrl+P")) play_.running() ? stopPlay() : startPlay();
        if (ImGui::MenuItem(tr("Pause"), "Ctrl+Shift+P", play_.paused(), play_.running())) play_.togglePause();
        if (ImGui::MenuItem(tr("Step"), "Ctrl+Alt+P", false, play_.running() && play_.paused())) play_.stepOnce();
        forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Edit); });
        drawManagedMenuItems("Edit");
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Project Settings..."))) focusWindow("ProjectSettings");
        if (ImGui::MenuItem(tr("Preferences..."))) focusWindow("Preferences");
        ImGui::EndMenu();
    }

    if (ImGui::BeginMenu(tr("Assets"))) {
        drawAssetsMenu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Entity"))) {
        drawEntityMenu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Component"))) {
        drawComponentMenu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Window"))) {
        drawWindowMenu();
        ImGui::EndMenu();
    }

    // ---- Tools: engine-level actions (modules can add their own)
    if (ImGui::BeginMenu(tr("Tools"))) {
        if (ImGui::MenuItem(tr("Package Manager"))) focusWindow("PackageManager");
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Build Scripts"), "Ctrl+R", false, !build_.scripts.job.running())) startScriptBuild();
        if (ImGui::MenuItem(tr("Open C# Project"))) openInScriptEditor(settings_.scriptEditor, project_.root, project_.solution());
        if (ImGui::MenuItem(tr("Check Project Layout..."))) {
            layoutIssues_ = checkProjectLayout(project_);
            focusWindow("ProjectLayout");
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Build Tools..."))) openModal(Modal::BuildTools);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The compiler found on this computer, rebuilding the engine with a restart, C++ of the project's packages."));
        // An installed engine (deploy.bat) has no sources to rebuild from.
        if (installedEngineDir().empty()) {
            if (ImGui::MenuItem(tr("Rebuild Editor from Source"))) runOrAskToSaveAll([this] { rebuildEditorFromSource(); });
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Closes the editor, compiles the engine and the editor (build.bat) and starts it again."));
        }
        forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Tools); });
        drawManagedMenuItems("Tools");
        ImGui::EndMenu();
    }

    // menus of C# editor extensions ([MenuItem("MyGame/...")])
    for (const std::string& top : managedTopMenus())
        if (ImGui::BeginMenu(top.c_str())) {
            drawManagedMenuItems(top.c_str());
            ImGui::EndMenu();
        }

    if (ImGui::BeginMenu(tr("Help"))) {
        if (ImGui::MenuItem(tr("Documentation"))) openDocumentation();
        if (ImGui::MenuItem(tr("Tutorials (first steps)"))) openDocumentation("tutorials/start.html");
        if (ImGui::MenuItem(tr("C# API Reference"))) openDocumentation("api/index.html");
        if (ImGui::MenuItem(tr("Scripting Guide"))) openDocumentation("manual/scripting.html");
        if (ImGui::MenuItem(tr("Packages"))) openDocumentation("manual/packages.html");
        if (ImGui::MenuItem(tr("AI Assistants (MCP)"))) openDocumentation("manual/ai-assistants.html");
        if (ImGui::MenuItem(tr("Engine Guide"))) openScript(options_.engineDir / "docs" / "engine-guide.md");
        ImGui::Separator();
        if (ImGui::MenuItem(tr("About Multi Engine"))) openModal(Modal::About);
        if (ImGui::MenuItem(tr("Show Engine Folder"))) revealInFileManager(options_.engineDir);
        if (ImGui::MenuItem(tr("Show Editor Logs and Crash Reports"))) revealInFileManager(options_.userDir);
        forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Help); });
        drawManagedMenuItems("Help");
        ImGui::Separator();
        ImGui::MenuItem(tr("ImGui Demo (UI reference)"), nullptr, &showDemo_);
        ImGui::EndMenu();
    }

    drawPlayControls();
    drawStatus();
    ImGui::EndMainMenuBar();
}

void EditorApp::drawStartMenu() {  // no project open
    if (ImGui::BeginMenu(tr("File"))) {
        if (ImGui::MenuItem(tr("New Project..."))) openModal(Modal::NewProject);
        if (ImGui::MenuItem(tr("Open Project..."))) showOpenDialog(DialogKind::OpenProject);
        if (ImGui::MenuItem(tr("Clone Project from Git..."))) openModal(Modal::CloneProject);
        if (ImGui::BeginMenu(tr("Recent Projects"), !settings_.recentProjects.empty())) {
            for (const auto& p : settings_.recentProjects)
                if (ImGui::MenuItem(p.c_str())) openProject(pathFromUtf8(p));
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Exit"), "Alt+F4")) requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Edit"))) {
        if (ImGui::MenuItem(tr("Preferences..."))) focusWindow("Preferences");
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Tools"))) {
        if (ImGui::MenuItem(tr("AI Assistants (MCP)"))) focusWindow("AiAssistants");
        if (ImGui::MenuItem(tr("Build Tools..."))) openModal(Modal::BuildTools);
        if (installedEngineDir().empty() && ImGui::MenuItem(tr("Rebuild Editor from Source"))) rebuildEditorFromSource();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Help"))) {
        if (ImGui::MenuItem(tr("Documentation"))) openDocumentation();
        if (ImGui::MenuItem(tr("Tutorials (first steps)"))) openDocumentation("tutorials/start.html");
        if (ImGui::MenuItem(tr("About Multi Engine"))) openModal(Modal::About);
        if (ImGui::MenuItem(tr("Show Engine Folder"))) revealInFileManager(options_.engineDir);
        ImGui::EndMenu();
    }
}

void EditorApp::drawAssetsMenu() {
    const fs::path folder = inAssets(contentFolder_) || contentFolder_ == project_.assetsDir() || contentFolder_.string().rfind(project_.scriptsDir().string(), 0) == 0
                                ? contentFolder_
                                : project_.assetsDir();
    if (ImGui::BeginMenu(tr("Create"))) {
        drawCreateMenuItems(folder);
        ImGui::EndMenu();
    }
    const bool hasFile = selection_.hasFile();
    if (ImGui::MenuItem(tr("Show in Explorer"), nullptr, false, hasFile)) revealInFileManager(selection_.file());
    if (ImGui::MenuItem(tr("Open"), nullptr, false, hasFile)) openPath(selection_.file());
    if (ImGui::MenuItem(tr("Delete"), nullptr, false, hasFile)) {
        deleteTarget_ = selection_.file();
        openModal(Modal::Delete);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Import New Asset..."))) showOpenDialog(DialogKind::ImportFiles);
    if (ImGui::MenuItem(tr("Refresh"), "Ctrl+R")) {
        refreshAssets();
        startScriptBuild();
    }
    if (ImGui::MenuItem(tr("Reimport All"))) {
        forEachPackage("importAssets", [this](EditorPackage& m) {
            for (AssetId id : m.importAssets(assets_, true)) assetChanged(id);
        });
    }
    if (ImGui::MenuItem(tr("Update Prefab Instances"), nullptr, false, !play_.running())) updateAllPrefabInstances();
    forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Assets); });
    drawManagedMenuItems("Assets");
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Open C# Project"))) openInScriptEditor(settings_.scriptEditor, project_.root, project_.solution());
    if (ImGui::MenuItem(tr("Show Project Folder"))) revealInFileManager(project_.root);
}

// What can be created: one list for the Entity menu, the Hierarchy's "+" button and its
// right-click menu (packages and C# [MenuItem("Entity/...")] add to it).
void EditorApp::drawCreateEntityItems() {
    if (ImGui::MenuItem(tr("Create Empty"), "Ctrl+Shift+N")) createEntity("Entity");
    if (ImGui::BeginMenu(tr("3D Object"))) {
        if (ImGui::MenuItem(tr("Cube"))) {
            EntityId e = createEntity("Cube");
            edit_.world().add<Model>(e);
        }
        // built-in meshes (me/assets/Mesh.h): no files, the renderer makes them
        static const std::pair<BuiltinMesh, const char*> kBuiltin[] = {{BuiltinMesh::Sphere, TR_NOOP("Sphere")}, {BuiltinMesh::Plane, TR_NOOP("Plane")},
                                                                   {BuiltinMesh::Cylinder, TR_NOOP("Cylinder")}, {BuiltinMesh::Capsule, TR_NOOP("Capsule")}};
        for (const auto& [mesh, name] : kBuiltin)
            if (ImGui::MenuItem(tr(name))) {
                EntityId e = createEntity(name);
                edit_.world().add<Model>(e)->mesh = static_cast<uint64_t>(mesh);
            }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Light"))) {
        if (ImGui::MenuItem(tr("Directional Light (sun)"))) {
            EntityId e = createEntity("Sun");
            if (Transform* t = edit_.world().get<Transform>(e)) {
                t->position.y += 10.0f;
                t->rotation = quatFromYawPitchRoll(0.6f, -0.9f);  // from the side and above, like late morning
            }
            edit_.world().add<DirectionalLight>(e);
        }
        if (ImGui::MenuItem(tr("Ambient Light (sky)"))) {
            EntityId e = createEntity("Ambient");
            edit_.world().add<AmbientLight>(e);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Point Light"))) {
            EntityId e = createEntity("Point Light");
            if (Transform* t = edit_.world().get<Transform>(e)) t->position.y += 2.0f;
            edit_.world().add<PointLight>(e);
        }
        if (ImGui::MenuItem(tr("Spot Light"))) {
            EntityId e = createEntity("Spot Light");
            if (Transform* t = edit_.world().get<Transform>(e)) {
                t->position.y += 4.0f;
                t->rotation = quatFromYawPitchRoll(0.0f, -1.5708f);  // shines down (lights point along the entity's forward axis, -Z)
            }
            edit_.world().add<SpotLight>(e);
        }
        if (ImGui::MenuItem(tr("Area Light"))) {
            EntityId e = createEntity("Area Light");
            if (Transform* t = edit_.world().get<Transform>(e)) {
                t->position.y += 3.0f;
                t->rotation = quatFromYawPitchRoll(0.0f, -1.5708f);
            }
            edit_.world().add<AreaLight>(e);
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem(tr("Camera"))) selectEntity(createCamera());
    if (ImGui::MenuItem(tr("Server-only Marker (spawner, start point, ...)"))) {
        EntityId e = createEntity("Marker");
        edit_.world().add(edit_.registry().idOf(kServerOnlyName), e);
    }
    forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Entity); });
    drawManagedMenuItems("Entity");
}

void EditorApp::drawEntityMenu() {
    const bool editing = !play_.running();
    ImGui::BeginDisabled(!editing);
    drawCreateEntityItems();
    ImGui::Separator();
    const bool hasEntity = editing && selection_.hasEntity() && edit_.world().alive(selection_.primary());
    if (ImGui::MenuItem(tr("Move to View"), "Ctrl+Alt+F", false, hasEntity)) {
        if (Transform* t = edit_.world().get<Transform>(selection_.primary())) {
            t->position = placementPoint();
            edit_.markChanged();
        }
    }
    if (ImGui::MenuItem(tr("Create Prefab from Entity"), nullptr, false, hasEntity)) createPrefabFromEntity(selection_.primary(), project_.assetsDir() / "Prefabs");
    ImGui::EndDisabled();
}

void EditorApp::drawComponentMenu() {
    // Adds a component to the selected entity: engine components, module components, C# by namespace.
    const bool canAdd = !play_.running() && selection_.hasEntity() && edit_.world().alive(selection_.primary());
    if (!canAdd) ImGui::TextDisabled("%s", tr("Select an entity first."));
    ImGui::BeginDisabled(!canAdd);
    World& world = edit_.world();
    const ComponentRegistry& reg = edit_.registry();
    // the same groups as Inspector > Add Component (ComponentTree.h), as submenus
    const ComponentTreeNode tree = componentTree(reg, [](const ComponentDesc& d) { return d.name != kNameName; });
    std::function<void(const ComponentTreeNode&)> menu = [&](const ComponentTreeNode& node) {
        for (const ComponentTreeNode& g : node.groups) {
            const std::string label = componentGroupLabel(g) + "###" + g.key;
            if (!ImGui::BeginMenu(label.c_str())) continue;
            menu(g);
            ImGui::EndMenu();
        }
        for (const ComponentDesc* d : node.items) {
            const bool has = canAdd && world.has(d->id, selection_.primary());
            if (ImGui::MenuItem(std::string(shortName(d->name)).c_str(), nullptr, has, canAdd && !has)) {
                world.add(d->id, selection_.primary());
                edit_.markChanged();
            }
        }
    };
    menu(tree);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("New C# Component..."))) beginCreate(CreateKind::Script, ScriptKind::Component);
    forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Component); });
    drawManagedMenuItems("Component");
    ImGui::EndDisabled();
}

void EditorApp::drawWindowMenu() {
    // Every window by category: the editor's own, the packages' (EditorPackage::windows) and the C#
    // [EditorWindow("Window/<category>/<title>")] ones, merged by the (translated) category name.
    struct Item {
        std::string title;
        const char* shortcut = nullptr;
        bool* open = nullptr;        // a native window
        std::string managedPath;     // a C# menu item ("Window/...")
        bool enabled = true;
    };
    std::vector<std::pair<std::string, std::vector<Item>>> categories;  // in order of first appearance
    std::vector<Item> loose;  // directly in the Window menu
    auto add = [&](const std::string& category, Item item) {
        if (category.empty()) {
            loose.push_back(std::move(item));
            return;
        }
        auto it = std::find_if(categories.begin(), categories.end(), [&](const auto& c) { return c.first == category; });
        if (it == categories.end()) it = categories.insert(categories.end(), {category, {}});
        it->second.push_back(std::move(item));
    };
    auto window = [&](const char* category, const char* title, const char* shortcut, const char* id, bool openByDefault) {
        add(category ? tr(category) : std::string(), Item{tr(title), shortcut, &windowOpen(id, openByDefault)});
    };
    add(tr("General"), Item{tr("Scene"), "Ctrl+1", nullptr, {}, false});  // always open: the center of the layout
    window("General", "Game", "Ctrl+6", "Game", true);
    window("General", "Code Editor", "Ctrl+2", "CodeEditor", false);
    window("General", "Inspector", "Ctrl+3", "Inspector", true);
    window("General", "Hierarchy", "Ctrl+4", "Hierarchy", true);
    window("General", "Project", "Ctrl+5", "Content", true);
    window("General", "Console", "Ctrl+Shift+C", "Console", true);
    window("General", "Input Actions", nullptr, "InputActions", false);
    window("General", "History", nullptr, "UndoHistory", false);
    window("Multiplayer", "Play Settings", nullptr, "PlaySettings", true);
    window("Multiplayer", "Network", nullptr, "Network", true);
    window("Server", "Maps", nullptr, "Maps", false);
    window("Server", "Instances", nullptr, "Instances", false);
    window("Analysis", "Events", "Ctrl+8", "Events", false);
    window("Analysis", "Prefs", nullptr, "Prefs", false);
    window(nullptr, "Package Manager", nullptr, "PackageManager", false);
    window(nullptr, "Build Settings", "Ctrl+Shift+B", "BuildSettings", false);
    window(nullptr, "Project Settings", nullptr, "ProjectSettings", false);
    window(nullptr, "AI Assistants (MCP)", nullptr, "AiAssistants", false);
    std::vector<WindowEntry> entries;
    forEachPackage("windows", [&](EditorPackage& m) { m.windows(entries); });
    for (const WindowEntry& w : entries) add(w.category, Item{w.title, w.shortcut, &windowOpen(w.id, w.openByDefault)});
    for (const ManagedMenuItem& m : managedMenus_) {  // "Window/Level/Waves": category Level
        if (m.path.rfind("Window/", 0) != 0) continue;
        const std::string rest = m.path.substr(7);
        const size_t slash = rest.find('/');
        add(slash == std::string::npos ? std::string() : tr(rest.substr(0, slash).c_str()),
            Item{slash == std::string::npos ? rest : rest.substr(slash + 1), nullptr, nullptr, m.path, !(m.editModeOnly && play_.running())});
    }
    auto draw = [&](const Item& item) {
        if (item.open) {
            ImGui::MenuItem(item.title.c_str(), item.shortcut, item.open, item.enabled);
        } else if (!item.managedPath.empty()) {
            if (ImGui::MenuItem(item.title.c_str(), nullptr, false, item.enabled)) runManagedMenuItem(item.managedPath);
        } else {
            ImGui::MenuItem(item.title.c_str(), item.shortcut, true, false);
        }
    };
    for (const auto& [category, items] : categories) {
        if (!ImGui::BeginMenu(category.c_str())) continue;
        for (const Item& item : items) draw(item);
        ImGui::EndMenu();
    }
    for (const Item& item : loose) draw(item);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Reset Window Layout"))) {
        layoutBuilt_ = false;
        forceLayout_ = true;
        for (const char* id : {"Inspector", "Hierarchy", "Content", "Console", "PlaySettings", "Network"}) windowOpen(id, true) = true;
    }
}

// ============================================================================ play controls + status

void EditorApp::drawPlayControls() {
    const float width = 300.0f;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX() + 20.0f, (ImGui::GetWindowWidth() - width) * 0.5f));
    if (!play_.running()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Good));
        if (ImGui::MenuItem(build_.scripts.playAfter ? tr("> Play (waiting for build)") : tr("> Play"))) startPlay();
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Ctrl+P or F5: server + clients in the editor"));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
        if (ImGui::MenuItem(tr("[] Stop"))) stopPlay();
        ImGui::PopStyleColor();
        if (ImGui::MenuItem(play_.paused() ? tr("|> Resume") : tr("|| Pause"))) play_.togglePause();
        if (play_.paused() && ImGui::MenuItem(tr(">| Step"))) play_.stepOnce();
    }
}

void EditorApp::drawStatus() {
    std::string build;
    ImVec4 buildColor = ui::colorVec(ui::Role::TextDim);
    if (build_.scripts.job.running()) {
        build = tr("C#: building...");
        buildColor = ui::colorVec(ui::Role::Warn);
    } else if (build_.scripts.lastFailed) {
        build = tr("C#: errors");
        buildColor = ui::colorVec(ui::Role::Bad);
    }
    if (build_.game.job.running()) {
        build = tr("building game...");
        buildColor = ui::colorVec(ui::Role::Warn);
    }
    std::string right = std::format("{} | {:.0f} FPS | {}", play_.running() ? (play_.paused() ? tr("paused") : tr("playing")) : tr("editing"), fps_, ctx_->caps().adapterName);
    for (const ActivePackage& m : editorPackages_) {
        if (m.faulted || !m.module) continue;
        std::string text;
        guard("Status", [&] { text = m.module->statusText(); });
        if (!text.empty()) right = text + " | " + right;
    }
    // an AI assistant just used a tool: show which (click: the AI window)
    std::string ai;
    {
        const auto calls = tools_.recentCalls();
        if (!calls.empty() && std::chrono::system_clock::now() - calls.back().when < std::chrono::seconds(3)) ai = "AI: " + calls.back().tool;
    }
    if (!ai.empty()) {
        build = build.empty() ? ai : ai + "  " + build;
        if (!build_.scripts.job.running() && !build_.game.job.running() && !build_.scripts.lastFailed) buildColor = ui::colorVec(ui::Role::Info);
    }
    float buildWidth = build.empty() ? 0.0f : ImGui::CalcTextSize(build.c_str()).x + 16.0f;
    float textWidth = ImGui::CalcTextSize(right.c_str()).x;
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - textWidth - buildWidth - 16.0f));
    if (!build.empty()) {
        ImGui::TextColored(buildColor, "%s", build.c_str());
        if (ImGui::IsItemClicked()) focusWindow(ai.empty() ? "Console" : "AiAssistants");
        ImGui::SameLine(0, 16.0f);
    }
    ImGui::TextDisabled("%s", right.c_str());
}

// ============================================================================ shortcuts

void EditorApp::handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    // Ctrl+Z / Ctrl+Y / Ctrl+Shift+Z: only here, for every window (the focused window's undo stack, else the
    // scene's; an active text field keeps its own undo of the text)
    undoService().handleShortcuts();
    // The code editor wants text input too, but play / build / window keys still work there;
    // its own Ctrl+S, Ctrl+Z, F2, ... are its own.
    const bool codeEditor = codeEditor_.wantsShortcuts();
    if ((io.WantTextInput && !codeEditor) || !projectOpen_) return;
    // play mode (F5 / F6 kept for muscle memory)
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_P) || ImGui::IsKeyPressed(ImGuiKey_F5, false)) play_.running() ? stopPlay() : startPlay();
    if ((keyChord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_P) || ImGui::IsKeyPressed(ImGuiKey_F6, false)) && play_.running()) play_.togglePause();
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_P) && play_.running() && play_.paused()) play_.stepOnce();
    // building
    if ((keyChord(ImGuiMod_Ctrl | ImGuiKey_B) || ImGui::IsKeyPressed(ImGuiKey_F7, false)) && !build_.game.job.running()) startGameBuild(true);
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_B)) focusWindow("BuildSettings");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_R)) {
        refreshAssets();
        startScriptBuild();
    }
    // windows
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_1)) focusWindow("Viewport");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_2)) focusWindow("CodeEditor");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_3)) focusWindow("Inspector");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_4)) focusWindow("Hierarchy");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_5)) focusWindow("Content");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_6)) focusWindow("Game");
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_8)) focusWindow("Events");
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_C)) focusWindow("Console");
    // a module window with its own editing keys is focused (shader graph: Ctrl+S/Z/Y are its own)
    bool moduleKeys = false;
    forEachPackage("wantsShortcuts", [&](EditorPackage& m) { moduleKeys = moduleKeys || m.wantsShortcuts(); });
    if (moduleKeys || play_.running() || codeEditor) return;
    // scene editing
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_S)) scenes_.save();
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S)) {
        std::strncpy(nameBuffer_, scenes_.displayName().c_str(), sizeof(nameBuffer_) - 1);
        openModal(Modal::SaveSceneAs);
    }
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_N)) scenes_.runOrAskToSave([this] { scenes_.newScene(); });
    if (keyChord(ImGuiMod_Ctrl | ImGuiKey_O)) showOpenDialog(DialogKind::OpenScene);
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_N)) createEntity("Entity");
    if (keyChord(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F) && selection_.hasEntity())
        if (Transform* t = edit_.world().get<Transform>(selection_.primary())) {
            t->position = placementPoint();
            edit_.markChanged();
        }
    if (ImGui::IsKeyPressed(ImGuiKey_F2, false) && selection_.hasEntity()) renameEntityRequested_ = true;
}

// ============================================================================ layout

void EditorApp::drawDockLayout() {
    ImGuiID dockspace = ImGui::DockSpaceOverViewport(ImGui::GetID("MainDock"), ImGui::GetMainViewport());
    if (layoutBuilt_) return;
    layoutBuilt_ = true;
    // Default layout only when there is no saved one (layout.ini), or on "Reset Window Layout".
    ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace);
    if (!forceLayout_ && node && node->IsSplitNode()) return;
    forceLayout_ = false;

    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);
    ImGuiID center = dockspace;
    ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.19f, nullptr, &center);
    ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.27f, nullptr, &center);
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.32f, nullptr, &center);
    ImGuiID leftBottom = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.42f, nullptr, &left);
    ImGui::DockBuilderDockWindow("###Hierarchy", left);
    ImGui::DockBuilderDockWindow("###PlaySettings", leftBottom);
    ImGui::DockBuilderDockWindow("###Inspector", right);
    ImGui::DockBuilderDockWindow("###Git", right);
    ImGui::DockBuilderDockWindow("###Game", center);  // a tab next to the Scene view
    ImGui::DockBuilderDockWindow("###Viewport", center);
    ImGui::DockBuilderDockWindow("###Content", bottom);
    ImGui::DockBuilderDockWindow("###Console", bottom);
    ImGui::DockBuilderDockWindow("###Network", bottom);
    ImGui::DockBuilderDockWindow("###Profiler", bottom);
    ImGui::DockBuilderDockWindow("###Events", bottom);
    ImGui::DockBuilderFinish(dockspace);
}

// ============================================================================ preferences

void EditorApp::drawPreferences() {
    ImGui::SetNextWindowSize(ImVec2(620, 680), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Preferences", "Preferences").c_str(), &windowOpen("Preferences"), ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    undoService().bind(*preferencesUndo_);
    bool changed = false;

    drawAppearancePreferences();

    ImGui::SeparatorText(tr("Language"));
    const auto& langs = languages();
    const LanguageInfo* current = &langs.front();
    for (const LanguageInfo& l : langs)
        if (l.code == language()) current = &l;
    if (ImGui::BeginCombo(tr("Language"), current->name.c_str())) {
        for (const LanguageInfo& l : langs) {
            std::string label = l.code == "en" ? l.name : std::format("{} ({})", l.name, l.englishName);
            if (ImGui::Selectable(label.c_str(), l.code == language())) {
                setLanguage(l.code);
                settings_.language = l.code;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    // Adding a language: write a file with every text of the editor (translations kept).
    if (ImGui::TreeNode(tr("Add or complete a translation"))) {
        ImGui::TextWrapped("%s", tr("Creates <code>.json with every text in editor/locales and, for each package, in packages/<id>/locales. Fill in the empty values, then restart the editor (or switch the language)."));
        static char code[16] = {};
        static char name[64] = {};
        ImGui::SetNextItemWidth(80);
        ImGui::InputTextWithHint(tr("Code"), "de", code, sizeof(code));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(200);
        ImGui::InputTextWithHint(tr("Name"), "Deutsch", name, sizeof(name));
        ImGui::BeginDisabled(code[0] == 0);
        if (ui::button(tr("Create / update file"))) {
            // every domain to its own file: the editor's sources, then each package's editor sources
            std::vector<std::pair<fs::path, fs::path>> domains = {{options_.engineDir / "editor", options_.engineDir / "editor" / "locales"}};
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(options_.engineDir / "packages", ec))
                if (fs::is_directory(entry.path() / "editor", ec)) domains.push_back({entry.path() / "editor", entry.path() / "locales"});
            std::string lower = code;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            size_t total = 0, missing = 0;
            for (const auto& [sources, locales] : domains) {
                std::vector<std::string> keys = collectSourceStrings({sources});
                if (keys.empty()) continue;
                std::string error;
                missing += writeLanguageTemplate(locales, lower, name[0] ? name : lower, name[0] ? name : lower, keys, &error);
                total += keys.size();
                if (!error.empty()) logError("{}", error);
            }
            logInfo("{}", trf("Translation files written: {} texts, {} still to translate.", total, missing));
            revealInFileManager(options_.engineDir / "editor" / "locales" / (lower + ".json"));
        }
        ImGui::EndDisabled();
        ImGui::TreePop();
    }

    ImGui::SeparatorText(tr("Projects"));
    changed |= ImGui::Checkbox(tr("Open the last project at start"), &settings_.openLastProject);
    changed |= ImGui::Checkbox(tr("Sort files dropped on Assets/ into folders by kind"), &settings_.sortImportedFiles);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A model goes to Assets/Models, a texture to Assets/Textures, ... (dropping on a subfolder keeps it there)."));
    ImGui::SetNextItemWidth(120);
    changed |= ui::sliderInt(tr("Recovery copy of unsaved scenes"), &settings_.autosaveSeconds, 0, 600, settings_.autosaveSeconds ? "%d s" : tr("off"), 0, 86400);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A copy of the open scene with unsaved changes is written to Library/Recovery.\nAfter a crash the editor offers to restore it."));

    ImGui::SeparatorText(tr("Scripts"));
    changed |= ImGui::Checkbox(tr("Open scripts in the built-in code editor"), &settings_.builtinCodeEditor);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Window > General > Code Editor (Ctrl+2). Off: scripts open in the external editor below."));
    bool server = codeEditor_.serverEnabled();
    if (ImGui::Checkbox(tr("C# completion and live errors (language server)"), &server)) {
        codeEditor_.setServerEnabled(server);
        settings_.modules["codeEditor"] = codeEditor_.settings();
        changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", codeEditor_.serverStatus().c_str());
    const char* presets[] = {"code", "cursor", "rider", ""};
    const char* presetNames[] = {"Visual Studio Code", "Cursor", "JetBrains Rider", tr("System default app")};
    int preset = -1;
    for (int i = 0; i < 4; ++i)
        if (settings_.scriptEditor == presets[i]) preset = i;
    if (ImGui::BeginCombo(tr("External code editor"), preset >= 0 ? presetNames[preset] : settings_.scriptEditor.c_str())) {
        for (int i = 0; i < 4; ++i)
            if (ImGui::Selectable(presetNames[i], preset == i)) {
                settings_.scriptEditor = presets[i];
                changed = true;
            }
        ImGui::EndCombo();
    }
    char command[256];
    std::strncpy(command, settings_.scriptEditor.c_str(), sizeof(command) - 1);
    command[sizeof(command) - 1] = 0;
    if (ImGui::InputText(tr("Command"), command, sizeof(command))) {
        settings_.scriptEditor = command;
        changed = true;
    }
    ui::hint(tr("Opened as: <command> <project folder> -g <file>:<line>"));
    changed |= ImGui::Checkbox(tr("Build scripts automatically when they change"), &settings_.autoBuildScripts);

    ImGui::SeparatorText(tr("Scene view"));
    changed |= ImGui::Checkbox(tr("Show server-only markers"), &settings_.showServerMarkers);
    changed |= ImGui::Checkbox(tr("Show entity icons"), &settings_.showEntityIcons);
    ui::hint(tr("Entities that nothing renders (no Model: sounds, effects, volumes, empty entities) are an icon in the Scene view, clickable like lights."));
    ui::hint(tr("More options: the Gizmos menu in the scene view."));

    ImGui::SeparatorText(tr("Graphics"));
    {
        const rhi::Caps& caps = ctx_->caps();
        ImGui::TextUnformatted(trf("Drawing with: {}, tier {}", caps.apiVersion, rhi::tierName(caps.tier)).c_str());
        ui::hint(caps.tierReason.c_str());
    }
    changed |= ImGui::Checkbox(tr("Compat tier preview"), &settings_.compatPreview);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The editor draws the scene and the game view the way devices of the Compat tier do (Vulkan 1.1, WebGPU):\n"
                                   "simpler clouds, water and fog, no ambient occlusion or screen-space reflections, at most 2 shadow cascades."));
    if ((ctx_->caps().tier == rhi::Tier::Compat) != settings_.compatPreview) ui::hint(tr("Takes effect after the editor restarts."));
    // the packages' own preferences (each under its heading)
    forEachPackage("drawPreferences", [](EditorPackage& m) { m.drawPreferences(); });
    if (changed) saveSettings();
    ImGui::End();
}

// ============================================================================ about

void EditorApp::drawAbout() {
    ImGui::Text("Multi Engine %s", kEngineVersion);
    ui::hint(tr("Server-authoritative multiplayer engine: C++ core, Vulkan, C# gameplay."));
    ImGui::Separator();
    ImGui::TextUnformatted(trf("Engine: {}", pathToUtf8(options_.engineDir)).c_str());
    ImGui::TextUnformatted(trf("Build: {}", buildConfig()).c_str());
    ImGui::TextUnformatted(trf("GPU: {}", ctx_->caps().adapterName).c_str());
    ImGui::TextUnformatted(trf("Graphics: {}, tier {}", ctx_->caps().apiVersion, rhi::tierName(ctx_->caps().tier)).c_str());
    ImGui::TextUnformatted(trf("Language: {}", language()).c_str());
    ImGui::SeparatorText(tr("Packages"));
    for (const PackageManifest& m : PackageCatalog::instance().packages()) {
        const bool on = projectOpen_ && packages_.enabled(m.id);
        ImGui::TextColored(on ? ui::colorVec(ui::Role::Good) : ui::colorVec(ui::Role::TextDim), "%s %s", on ? "*" : "-", m.displayName.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s %s", m.id.c_str(), m.version.c_str());
    }
}

}  // namespace me::editor
