// Content browser: the project's files (Assets/ and Scripts/).
// Create / rename / move / duplicate / delete files, drag models and prefabs into the scene or
// onto asset fields, drop files from Explorer to import them.
#include <algorithm>
#include <chrono>
#include <future>
#include <cctype>
#include <cstring>
#include <map>

#include <imgui_internal.h>

#include "EditorApp.h"
#include "EditorHelpers.h"
#include "ProjectLayout.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/Platform.h"
#include "me/core/Log.h"
#include "me/rendering/RenderComponents.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool hiddenEntry(const fs::path& p) {
    const std::string name = p.filename().string();
    return name.empty() || name[0] == '.' || p.extension() == ".meta" || name == "bin" || name == "obj";
}

struct TypeStyle {
    std::string tag;
};

TypeStyle styleFor(const fs::path& p, bool directory) {
    if (directory) return {""};
    std::string ext = lower(p.extension().string());
    if (ext == ".cs") return {"C#"};
    if (ext == ".csproj" || ext == ".props" || ext == ".sln") return {"PROJ"};
    switch (AssetDatabase::typeFromExtension(p)) {
        case AssetType::Model: return {"3D"};
        case AssetType::Prefab: return {"PREFAB"};
        case AssetType::Scene: return {"SCENE"};
        case AssetType::Texture: return {"IMG"};
        case AssetType::Audio: return {"SND"};
        case AssetType::Text: return {"TXT"};
        case AssetType::Script: return {"CODE"};
        case AssetType::ShaderGraph: return {"SHADER"};
        case AssetType::Material: return {"MAT"};
        case AssetType::Animation: return {"ANIM"};
        case AssetType::AudioEvent: return {"EVENT"};
        case AssetType::UiDocument: return {"UI"};
        case AssetType::UiStyleSheet: return {"STYLE"};
        case AssetType::Font: return {"FONT"};
        case AssetType::VolumeProfile: return {"VOLUME"};
        case AssetType::VisualEffect: return {"VFX"};
        case AssetType::Terrain: return {"TERRAIN"};
        case AssetType::TerrainMaterial: return {"LAYERS"};
        case AssetType::Map: return {"MAP"};
        case AssetType::Foliage: return {"FOLIAGE"};
        case AssetType::Action: return {"ACTION"};
        case AssetType::RenderTexture: return {"RT"};
        case AssetType::SoftBody: return {"SB"};
        case AssetType::Vegetation: return {"PLANTS"};
        case AssetType::VegetationMap: return {"PLANTMAP"};
        default: {  // unknown: show the extension (MTL, PDF, ...)
            std::string tag = ext.size() > 1 ? ext.substr(1, 5) : std::string("FILE");
            for (char& c : tag) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return {tag};
        }
    }
}

// What is on disk is read when it changed, not every frame (reading the folders of the tree and the grid
// every frame was most of the Project window's cost): right after the editor's own file operations
// (invalidateFolderListings()), and after a file or folder was added, removed or renamed in the project's
// folder by anything else (g_projectWatch: the file system tells, no folder is read to find out). Where
// the file system does not tell (FolderWatch::watching() is false), at most every two seconds per folder.
struct FolderListing {
    std::vector<fs::path> entries;  // folders first, then files, each by name
    std::vector<char> isDir;        // per entry
    bool subfolders = false;
    std::chrono::steady_clock::time_point read;
    uint64_t generation = 0;
};
constexpr auto kListingMaxAge = std::chrono::seconds(2);
// Folders past that age are read again a few per frame, not all in the same frame (a stall).
constexpr int kRefreshesPerFrame = 2;
int g_refreshFrame = -1, g_refreshes = 0;
std::map<fs::path, FolderListing> g_listings;
uint64_t g_listingGeneration = 1;

FolderWatch g_projectWatch;
std::chrono::steady_clock::time_point g_diskChanged = std::chrono::steady_clock::now();  // the last change the watch told

// Once a frame, before the window lists anything: what was read before a change on disk is old.
void pollProjectFolder(const fs::path& root) {
    g_projectWatch.watch(root);
    if (g_projectWatch.changed()) g_diskChanged = std::chrono::steady_clock::now();
}

bool listingFresh(std::chrono::steady_clock::time_point read, uint64_t generation) {
    if (generation != g_listingGeneration) return false;
    if (g_projectWatch.watching()) return read > g_diskChanged;
    return std::chrono::steady_clock::now() - read < kListingMaxAge;
}

// fs::is_directory for the few paths the window asks about every frame, asked again like the listings.
bool isDirectoryCached(const fs::path& path) {
    struct Entry {
        bool directory = false;
        std::chrono::steady_clock::time_point read;
        uint64_t generation = 0;
    };
    static std::map<fs::path, Entry> cache;
    if (cache.size() > 64 && !cache.count(path)) cache.clear();  // (the selected file changes: not kept forever)
    Entry& e = cache[path];
    if (!listingFresh(e.read, e.generation)) {
        std::error_code ec;
        e.directory = fs::is_directory(path, ec);
        e.read = std::chrono::steady_clock::now();
        e.generation = g_listingGeneration;
    }
    return e.directory;
}

// Stays valid while other folders are listed (a std::map node), until this folder is read again.
const FolderListing& listFolder(const fs::path& folder) {
    FolderListing& cached = g_listings[folder];
    if (listingFresh(cached.read, cached.generation)) return cached;
    if (cached.generation == g_listingGeneration) {  // only old (not changed by the editor)
        if (ImGui::GetFrameCount() != g_refreshFrame) {
            g_refreshFrame = ImGui::GetFrameCount();
            g_refreshes = 0;
        }
        if (g_refreshes >= kRefreshesPerFrame) return cached;
        ++g_refreshes;
    }
    std::vector<fs::path> dirs, files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        if (hiddenEntry(entry.path())) continue;
        (entry.is_directory(ec) ? dirs : files).push_back(entry.path());
    }
    auto byName = [](const fs::path& a, const fs::path& b) { return lower(pathToUtf8(a.filename())) < lower(pathToUtf8(b.filename())); };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    FolderListing out;
    out.subfolders = !dirs.empty();
    out.isDir.assign(dirs.size(), 1);
    out.isDir.resize(dirs.size() + files.size(), 0);
    out.entries = std::move(dirs);
    out.entries.insert(out.entries.end(), files.begin(), files.end());
    out.read = std::chrono::steady_clock::now();
    out.generation = g_listingGeneration;
    cached = std::move(out);
    return cached;
}

// Search results (file name filter and / or kind), cached the same way.
struct SearchListing {
    std::string filter;
    int kind = -1;
    std::vector<fs::path> roots;
    std::vector<fs::path> items;
    std::vector<char> isDir;
    std::chrono::steady_clock::time_point read;
    uint64_t generation = 0;
} g_search;

// Truncates text with "..." to fit a width.
std::string fitText(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::string s = text;
    while (!s.empty() && ImGui::CalcTextSize((s + "...").c_str()).x > width) {
        s.pop_back();
        while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();  // whole UTF-8 chars
    }
    return s + "...";
}

}  // namespace

void invalidateFolderListings() { ++g_listingGeneration; }

void stopWatchingProjectFolder() { g_projectWatch.stop(); }

bool EditorApp::acceptMoveDrop(const fs::path& targetFolder) {
    bool done = false;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            if (const AssetInfo* info = assets_.find(*static_cast<const AssetId*>(p->Data))) done = movePath(info->path, targetFolder);
        }
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_PATH")) {
            std::string path(static_cast<const char*>(p->Data), static_cast<size_t>(p->DataSize));
            done = movePath(pathFromUtf8(path), targetFolder);
        }
        if (!play_.running() && inAssets(targetFolder / "x")) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY"))
                done = createPrefabFromEntity(*static_cast<const EntityId*>(p->Data), targetFolder);
        }
        ImGui::EndDragDropTarget();
    }
    return done;
}

void EditorApp::drawFolderTree(const fs::path& folder, const char* label) {
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_FramePadding;
    if (contentFolder_ == folder) flags |= ImGuiTreeNodeFlags_Selected;
    const FolderListing& listing = listFolder(folder);
    if (!listing.subfolders) flags |= ImGuiTreeNodeFlags_Leaf;
    if (label) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    // keep the path to the current folder expanded
    auto rel = contentFolder_.lexically_relative(folder);
    if (!rel.empty() && *rel.begin() != ".." && rel != ".") ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    const std::string text = label ? std::string(label) : pathToUtf8(folder.filename());
    // what compiles where: a note next to the Scripts/ areas
    const char* note = nullptr;
    if (folder.parent_path() == project_.scriptsDir()) {
        const std::string n = pathToUtf8(folder.filename());
        note = n == "Shared" ? tr("server + client") : n == "Server" ? tr("server") : n == "Client" ? tr("client") : n == "Editor" ? tr("editor only") : nullptr;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 2.0f));
    const bool open = ImGui::TreeNodeEx(pathToUtf8(folder).c_str(), flags, "%s", "");
    ImGui::PopStyleVar();
    {
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        const float fs = ImGui::GetFontSize();
        ImDrawList* d = ImGui::GetWindowDrawList();
        float x = min.x + ImGui::GetTreeNodeToLabelSpacing();
        const float cy = (min.y + max.y) * 0.5f;
        const ui::Icon icon = folder == project_.scriptsDir() ? ui::Icon::Script : folder == project_.packagesDir() ? ui::Icon::Package
                              : open && !(flags & ImGuiTreeNodeFlags_Leaf)                                       ? ui::Icon::FolderOpen
                                                                                                                  : ui::Icon::Folder;
        ui::drawIcon(d, icon, ImVec2(x + fs * 0.5f, cy), fs * 0.85f, icon == ui::Icon::Script ? ui::assetColor(6) : ui::assetColor(1));
        x += fs * 1.3f;
        d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
        if (note) d->AddText(ImVec2(x + ImGui::CalcTextSize(text.c_str()).x + fs * 0.5f, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), note);
    }
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) contentFolder_ = folder;
    acceptMoveDrop(folder);
    if (ImGui::BeginPopupContextItem("folderMenu")) {
        drawItemContextMenu(folder);
        ImGui::EndPopup();
    }
    if (open) {
        for (size_t i = 0; i < listing.entries.size(); ++i)
            if (listing.isDir[i]) drawFolderTree(listing.entries[i], nullptr);
        ImGui::TreePop();
    }
}

void EditorApp::beginCreate(CreateKind kind, ScriptKind script) {
    const fs::path folder = contentFolder_.empty() ? project_.assetsDir() : contentFolder_;
    createKind_ = kind;
    createScriptKind_ = script;
    createFolder_ = folder;
    if (kind != CreateKind::Script && kind != CreateKind::Folder && !inAssets(folder / "x")) createFolder_ = project_.assetsDir();
    const char* name = "NewComponent";
    switch (kind) {
        case CreateKind::Folder: name = "New Folder"; break;
        case CreateKind::Scene: name = "NewScene"; break;
        case CreateKind::Prefab: name = "NewPrefab"; break;
        case CreateKind::Script:
            name = script == ScriptKind::ServerSystem ? "NewServerSystem"
                   : script == ScriptKind::ClientSystem ? "NewClientSystem"
                   : script == ScriptKind::Message      ? "NewMessage"
                   : script == ScriptKind::Event        ? "NewEvent"
                   : script == ScriptKind::EditorWindow ? "NewEditorWindow"
                   : script == ScriptKind::Inspector    ? "NewInspector"
                                                        : "NewComponent";
            break;
    }
    std::strncpy(nameBuffer_, name, sizeof(nameBuffer_) - 1);
    openModal(Modal::CreateItem);
}

void EditorApp::drawCreateMenuItems(const fs::path& folder) {
    auto create = [&](CreateKind kind, ScriptKind scriptKind) {
        contentFolder_ = folder;
        beginCreate(kind, scriptKind);
    };
    if (ImGui::MenuItem(tr("Folder"))) create(CreateKind::Folder, ScriptKind::Component);
    if (ImGui::MenuItem(tr("Scene"))) create(CreateKind::Scene, ScriptKind::Component);
    if (ImGui::MenuItem(tr("Prefab"))) create(CreateKind::Prefab, ScriptKind::Component);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("C# Component"))) create(CreateKind::Script, ScriptKind::Component);
    if (ImGui::MenuItem(tr("C# Server System"))) create(CreateKind::Script, ScriptKind::ServerSystem);
    if (ImGui::MenuItem(tr("C# Client System"))) create(CreateKind::Script, ScriptKind::ClientSystem);
    if (ImGui::MenuItem(tr("C# Message (RPC)"))) create(CreateKind::Script, ScriptKind::Message);
    if (ImGui::MenuItem(tr("C# Event"))) create(CreateKind::Script, ScriptKind::Event);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("C# Editor Window"))) create(CreateKind::Script, ScriptKind::EditorWindow);
    if (ImGui::MenuItem(tr("C# Component Inspector"))) create(CreateKind::Script, ScriptKind::Inspector);
    // modules: shader graphs, materials, audio events, ...
    const fs::path target = inContent(folder / "x") ? folder : project_.assetsDir();
    // what a package creates is an undo step of the Project window too: the new files of the folder
    std::vector<fs::path> before;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(target, ec)) before.push_back(entry.path());
    forEachPackage("drawCreateMenu", [&](EditorPackage& m) { m.drawCreateMenu(target); });
    recordFilesCreatedIn(target, before);
}

void EditorApp::drawContentContextMenu(const fs::path& folder) {
    if (ImGui::BeginMenu(tr("Create"))) {
        drawCreateMenuItems(folder);
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem(tr("Import files..."))) showOpenDialog(DialogKind::ImportFiles);
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Show in Explorer"))) revealInFileManager(folder);
    if (ImGui::MenuItem(tr("Refresh"))) refreshAssets();
}

void EditorApp::drawItemContextMenu(const fs::path& path) {
    std::error_code ec;
    const bool isDir = fs::is_directory(path, ec);
    const AssetInfo* info = assets_.findByPath(path);
    const AssetType type = isDir ? AssetType::Folder : AssetDatabase::typeFromExtension(path);

    if (ImGui::MenuItem(tr("Open"), "Enter")) openPath(path);
    if (type == AssetType::Model && info) {
        if (ImGui::MenuItem(tr("Place in scene"), nullptr, false, !play_.running())) placeAsset(info->id, placementPoint());
        if (ImGui::MenuItem(tr("Create prefab"))) createPrefabFromModel(info->id, project_.assetsDir() / "Prefabs");
        if (ImGui::MenuItem(tr("Reimport"))) {
            fs::path mesh = assets_.importedPath(info->id, ".mesh");
            fs::remove(mesh, ec);  // forces the import
            refreshAssets();
            assetChanged(info->id);
        }
    }
    if (info) forEachPackage("drawFileContextMenu", [&](EditorPackage& m) { m.drawFileContextMenu(*info); });
    if (type == AssetType::Prefab && info && ImGui::MenuItem(tr("Place in scene"), nullptr, false, !play_.running()))
        placeAsset(info->id, placementPoint());
    if (type == AssetType::Prefab && ImGui::MenuItem(tr("Open in Scene view"))) openPrefab(path);
    if (type == AssetType::Scene && ImGui::MenuItem(tr("Set as startup scene")))
        setStartupScene(pathToUtf8(path.lexically_relative(project_.root).generic_u8string()));  // the default map's first scene
    if (path.extension() == ".cs" && ImGui::MenuItem(tr("Open in code editor"))) openScript(path);
    if (path.extension() == ".cs" && ImGui::MenuItem(tr("Open in external editor"))) openInScriptEditor(settings_.scriptEditor, project_.root, path);
    if (isDir) {
        ImGui::Separator();
        drawContentContextMenu(path);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Rename"), "F2")) {
        renaming_ = path;
        std::strncpy(renameBuffer_, pathToUtf8(isDir ? path.filename() : path.stem()).c_str(), sizeof(renameBuffer_) - 1);
        renameFocus_ = true;
    }
    if (!isDir && ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicatePath(path);
    if (ImGui::MenuItem(tr("Delete"), "Del")) {
        deleteTarget_ = path;
        openModal(Modal::Delete);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Show in Explorer"))) revealInFileManager(path);
    if (ImGui::MenuItem(tr("Copy path"))) ImGui::SetClipboardText(pathToUtf8(path).c_str());
}

void EditorApp::drawContentBrowser() {
    if (!ImGui::Begin(windowTitle("Project", "Content").c_str())) {
        ImGui::End();
        return;
    }
    undoService().bind(*filesUndo_);  // renames, moves, new files, deletions
    std::error_code ec;
    pollProjectFolder(project_.root);
    if (contentFolder_.empty() || !isDirectoryCached(contentFolder_)) contentFolder_ = project_.assetsDir();
    using ui::Icon;

    // ---- toolbar: create, import | path | search, kind, view
    static const std::pair<int, const char*> kKinds[] = {
        {-1, TR_NOOP("All files")},  {static_cast<int>(AssetType::Scene), TR_NOOP("Scenes")},  {static_cast<int>(AssetType::Prefab), TR_NOOP("Prefabs")},
        {static_cast<int>(AssetType::Model), TR_NOOP("Models")}, {static_cast<int>(AssetType::Texture), TR_NOOP("Textures")},
        {static_cast<int>(AssetType::Material), TR_NOOP("Materials")}, {static_cast<int>(AssetType::ShaderGraph), TR_NOOP("Shader graphs")},
        {static_cast<int>(AssetType::Animation), TR_NOOP("Animations")}, {static_cast<int>(AssetType::Audio), TR_NOOP("Sounds")},
        {static_cast<int>(AssetType::AudioEvent), TR_NOOP("Audio events")},
        {static_cast<int>(AssetType::UiDocument), TR_NOOP("UI documents")}, {static_cast<int>(AssetType::UiStyleSheet), TR_NOOP("UI style sheets")},
        {static_cast<int>(AssetType::Font), TR_NOOP("Fonts")}, {static_cast<int>(AssetType::VolumeProfile), TR_NOOP("Volume profiles")},
        {static_cast<int>(AssetType::VisualEffect), TR_NOOP("Visual effects")},
        {static_cast<int>(AssetType::Terrain), TR_NOOP("Terrains")}, {static_cast<int>(AssetType::TerrainMaterial), TR_NOOP("Terrain materials")},
        {static_cast<int>(AssetType::Map), TR_NOOP("Maps")}, {static_cast<int>(AssetType::Foliage), TR_NOOP("Foliage")},
        {static_cast<int>(AssetType::Action), TR_NOOP("Actions")}, {static_cast<int>(AssetType::RenderTexture), TR_NOOP("Render textures")},
        {static_cast<int>(AssetType::SoftBody), TR_NOOP("Soft bodies")},
        {static_cast<int>(AssetType::Vegetation), TR_NOOP("Vegetation")}, {static_cast<int>(AssetType::VegetationMap), TR_NOOP("Vegetation maps")},
        {static_cast<int>(AssetType::Script), TR_NOOP("C# scripts")}, {static_cast<int>(AssetType::Text), TR_NOOP("Text and data")},
    };
    const char* kindName = tr("All files");
    for (const auto& [k, n] : kKinds)
        if (k == contentKind_) kindName = tr(n);
    if (ui::beginToolbar("##projectToolbar")) {
        if (ui::toolbarDropdown("create", Icon::Plus, tr("Create"), tr("Create a file or folder here"))) ImGui::OpenPopup("createMenu");
        if (ImGui::BeginPopup("createMenu")) {
            drawCreateMenuItems(contentFolder_);
            ImGui::EndPopup();
        }
        if (ui::toolbarButton("import", Icon::Up, tr("Import"), tr("Import files (or drag them from Explorer into the editor)")))
            showOpenDialog(DialogKind::ImportFiles);
        ui::toolbarSeparator();
        // breadcrumbs: Assets > Models > Trees
        {
            fs::path rel = contentFolder_.lexically_relative(project_.root);
            fs::path walk = project_.root;
            bool first = true;
            for (const auto& part : rel) {
                walk /= part;
                if (!first) {
                    ui::toolbarNextItem();
                    ui::icon(Icon::ChevronRight, ImGui::GetColorU32(ImGuiCol_TextDisabled), ImGui::GetFontSize() * 0.7f);
                }
                first = false;
                ImGui::PushID(pathToUtf8(walk).c_str());
                if (ui::toolbarButton("crumb", Icon::None, pathToUtf8(part).c_str())) {
                    contentFolder_ = walk;
                    contentFilter_[0] = 0;
                }
                acceptMoveDrop(walk);
                ImGui::PopID();
            }
        }
        drawManagedToolbarItems("Project");
        // right side
        const float fh = ImGui::GetFrameHeight();
        const float searchW = ImGui::GetFontSize() * 11;
        ui::toolbarAlignRight(searchW + fh * 3 + ImGui::CalcTextSize(kindName).x + ImGui::GetFontSize() * 2.5f + ImGui::GetStyle().ItemSpacing.x * 3);
        ui::toolbarNextItem();
        ImGui::SetNextItemWidth(searchW);
        {
            UndoService::Ignore notData;  // a search
            ImGui::InputTextWithHint("##filter", tr("Search the project"), contentFilter_, sizeof(contentFilter_));
        }
        if (ui::toolbarDropdown("kind", Icon::Filter, kindName, tr("Show only one kind of file"))) ImGui::OpenPopup("kind");
        if (ImGui::BeginPopup("kind")) {
            for (const auto& [k, n] : kKinds)
                if (ImGui::Selectable(tr(n), k == contentKind_)) contentKind_ = k;
            ImGui::EndPopup();
        }
        if (ui::toolbarToggle("grid", Icon::Grid, nullptr, !contentListView_, tr("Pictures (Ctrl+wheel: size)"))) contentListView_ = false;
        if (ui::toolbarToggle("list", Icon::List, nullptr, contentListView_, tr("List"))) contentListView_ = true;
        ui::endToolbar();
    }

    // ---- misplaced files (C# in Assets/, models outside it, ...): a note with a fix
    // (read on a worker: walking the project's folders takes a noticeable part of a frame in large projects)
    if (projectOpen_ && !layoutCheck_.valid() && ImGui::GetTime() - layoutCheckedAt_ > 3.0) {
        layoutCheckedAt_ = ImGui::GetTime();
        layoutCheck_ = std::async(std::launch::async, [project = project_] { return checkProjectLayout(project); });
    }
    if (layoutCheck_.valid() && layoutCheck_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) layoutIssues_ = layoutCheck_.get();
    const size_t misplaced = std::count_if(layoutIssues_.begin(), layoutIssues_.end(), [](const LayoutIssue& i) { return i.error; });
    if (misplaced) {
        ui::helpBox(trf("Files in the wrong place: {}. C# compiles only in Scripts/Shared, Server, Client or Editor; content belongs in Assets/, sounds in Audio/.", misplaced).c_str(), 1);
        if (ui::button(tr("Review and fix..."), Icon::Tool)) focusWindow("ProjectLayout");
    }

    // ---- folder tree | files
    const float treeWidth = std::max(ImGui::GetFontSize() * 11, ImGui::GetContentRegionAvail().x * 0.2f);
    const float statusH = ImGui::GetFrameHeight();
    if (ImGui::BeginChild("tree", ImVec2(treeWidth, -statusH), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        drawFolderTree(project_.assetsDir(), "Assets");
        if (isDirectoryCached(project_.audioDir())) drawFolderTree(project_.audioDir(), tr("Audio"));
        drawFolderTree(project_.scriptsDir(), tr("Scripts (C#)"));
        if (isDirectoryCached(project_.packagesDir())) drawFolderTree(project_.packagesDir(), tr("Packages"));
    }
    ImGui::EndChild();
    ImGui::SameLine();
    drawContentGrid();

    // ---- status: the selected file, or the folder
    {
        const fs::path& shown = selection_.hasFile() ? selection_.file() : contentFolder_;
        const std::string rel = pathToUtf8(shown.lexically_relative(project_.root).generic_u8string());
        const AssetType type = isDirectoryCached(shown) ? AssetType::Folder : AssetDatabase::typeFromExtension(shown);
        ui::icon(ui::assetIcon(static_cast<int>(type)), ui::assetColor(static_cast<int>(type)), ImGui::GetFontSize() * 0.9f);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", rel.c_str());
        if (const AssetInfo* info = assets_.findByPath(shown); info && type != AssetType::Folder) {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s  %s", assetTypeName(info->type), AssetDatabase::idToString(info->id).c_str());
        }
        if (!contentListView_) {
            ImGui::SameLine();
            const float w = ImGui::GetFontSize() * 7;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - w));
            ImGui::SetNextItemWidth(w);
            UndoService::Ignore notData;  // a view option
            ImGui::SliderFloat("##size", &tileSize_, 56.0f, 160.0f, "");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Picture size"));
        }
    }
    ImGui::End();
}

// Tools > Check Project Layout: misplaced files and where they belong, moved with a click.
void EditorApp::drawProjectLayoutWindow() {
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 44, ImGui::GetFontSize() * 26), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(windowTitle("Project Layout", "ProjectLayout").c_str(), &windowOpen("ProjectLayout"))) {
        ImGui::End();
        return;
    }
    undoService().bindNone();  // a check with buttons that fix what it finds
    using ui::Icon;
    ui::hint(tr("Assets/ holds content (scenes, prefabs, models, textures, materials, sounds), never C#. C# goes into Scripts/Shared (components, messages, events), Scripts/Server (server systems), Scripts/Client (client systems) or Scripts/Editor (editor extensions, never in the game). Packages keep the same areas in Packages/<id>/Scripts/."));
    if (ui::button(tr("Check again"), Icon::Refresh)) layoutIssues_ = checkProjectLayout(project_), layoutCheckedAt_ = ImGui::GetTime();
    auto fix = [this](const LayoutIssue& issue) {
        std::error_code ec;
        if (fs::exists(issue.suggested, ec)) {
            logError("{}", trf("Cannot move {}: {} exists", relativePath(issue.file), relativePath(issue.suggested)));
            return;
        }
        fs::create_directories(issue.suggested.parent_path(), ec);
        if (inContent(issue.file) && inContent(issue.suggested)) {
            std::string error;
            if (!assets_.move(issue.file, issue.suggested, &error)) logError("{}", error);
        } else {
            fs::rename(issue.file, issue.suggested, ec);  // into / out of Assets/: the .meta follows on the next refresh
            if (ec) logError("{}", trf("Cannot move {}: {}", relativePath(issue.file), ec.message()));
            fs::remove(fs::path(issue.file).concat(".meta"), ec);
        }
        logInfo("{}", trf("Moved {} to {}", relativePath(issue.file), relativePath(issue.suggested)));
    };
    std::vector<LayoutIssue> toFix;
    if (layoutIssues_.empty()) ui::emptyState(tr("Everything is in its place"), nullptr, Icon::Check);
    else if (ImGui::BeginTable("issues", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                               ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
        ImGui::TableSetupColumn(tr("File"), ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableSetupColumn(tr("Belongs in"), ImGuiTableColumnFlags_WidthStretch, 0.35f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5);
        ImGui::TableHeadersRow();
        for (const LayoutIssue& issue : layoutIssues_) {
            ImGui::PushID(pathToUtf8(issue.file).c_str());
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ui::icon(issue.error ? Icon::Warning : Icon::Info, issue.error ? ui::color(ui::Role::Warn) : ui::accentColor(), ImGui::GetFontSize() * 0.9f);
            ImGui::SameLine();
            ImGui::TextUnformatted(relativePath(issue.file).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", issue.reason.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(relativePath(issue.suggested).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", issue.reason.c_str());
            ImGui::TableSetColumnIndex(2);
            if (ui::smallButton(tr("Move"))) toFix.push_back(issue);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    const size_t errors = std::count_if(layoutIssues_.begin(), layoutIssues_.end(), [](const LayoutIssue& i) { return i.error; });
    ImGui::BeginDisabled(errors == 0);
    if (ui::button(trf("Move the {} misplaced files", errors).c_str(), Icon::Check))
        for (const LayoutIssue& issue : layoutIssues_)
            if (issue.error) toFix.push_back(issue);
    ImGui::EndDisabled();
    ImGui::SameLine();
    const size_t tips = layoutIssues_.size() - errors;
    ImGui::BeginDisabled(tips == 0);
    if (ui::button(trf("Sort {} files of Assets/ into folders", tips).c_str(), Icon::Folder))
        for (const LayoutIssue& issue : layoutIssues_)
            if (!issue.error) toFix.push_back(issue);
    ImGui::EndDisabled();
    if (!toFix.empty()) {
        for (const LayoutIssue& issue : toFix) fix(issue);
        refreshAssets();
        layoutIssues_ = checkProjectLayout(project_);
    }
    ImGui::End();
}

void EditorApp::drawContentGrid() {
    if (!ImGui::BeginChild("grid", ImVec2(0, -ImGui::GetFrameHeight()), ImGuiChildFlags_Borders)) {
        ImGui::EndChild();
        return;
    }
    std::error_code ec;
    const bool inScripts = !inContent(contentFolder_ / "x");
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsWindowHovered() && io.KeyCtrl && io.MouseWheel != 0)  // Ctrl+wheel: picture size
        tileSize_ = std::clamp(tileSize_ + io.MouseWheel * 8.0f, 56.0f, 160.0f);

    // items: the current folder, or search results across Assets + Scripts; one kind of file
    std::vector<fs::path> items;
    std::vector<char> itemIsDir;
    const std::string filter = lower(contentFilter_);
    const bool searching = !filter.empty() || contentKind_ >= 0;
    if (!searching) {
        const FolderListing& listing = listFolder(contentFolder_);
        items = listing.entries;
        itemIsDir = listing.isDir;
    } else {
        const std::vector<fs::path> roots = {project_.assetsDir(), project_.audioDir(), project_.scriptsDir(), project_.packagesDir()};
        if (g_search.filter != filter || g_search.kind != contentKind_ || g_search.roots != roots || !listingFresh(g_search.read, g_search.generation)) {
            g_search.items.clear();
            g_search.isDir.clear();
            for (const fs::path& root : roots) {
                for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                    const bool dir = it->is_directory(ec);
                    if (hiddenEntry(it->path())) {
                        if (dir) it.disable_recursion_pending();
                        continue;
                    }
                    if (!filter.empty() && lower(pathToUtf8(it->path().filename())).find(filter) == std::string::npos) continue;
                    if (contentKind_ >= 0 && (dir || static_cast<int>(AssetDatabase::typeFromExtension(it->path())) != contentKind_)) continue;
                    g_search.items.push_back(it->path());
                    g_search.isDir.push_back(dir ? 1 : 0);
                    if (g_search.items.size() >= 500) break;
                }
            }
            g_search.filter = filter;
            g_search.kind = contentKind_;
            g_search.roots = roots;
            g_search.read = std::chrono::steady_clock::now();
            g_search.generation = g_listingGeneration;
        }
        items = g_search.items;
        itemIsDir = g_search.isDir;
    }

    if (items.empty()) {
        if (searching) ui::emptyState(tr("Nothing found"), tr("Another name or kind of file?"), ui::Icon::Search);
        else if (inScripts) ui::emptyState(tr("No scripts here"), tr("Create > C# Component, Server System, Client System or Editor Window."), ui::Icon::Script);
        else ui::emptyState(tr("This folder is empty"), tr("Drop files here from Explorer, or Create (right-click)."), ui::Icon::FolderOpen);
    }

    const float fs = ImGui::GetFontSize();
    const float tile = contentListView_ ? fs * 1.3f : tileSize_;
    const ImVec2 cell = contentListView_ ? ImVec2(ImGui::GetContentRegionAvail().x, fs * 1.6f) : ImVec2(tile + 12.0f, tile + fs * 2.4f + 10.0f);
    const int columns = contentListView_ ? 1 : std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + 6.0f) / (cell.x + 6.0f)));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const bool gridFocused = ImGui::IsWindowFocused();
    fs::path open;

    for (size_t i = 0; i < items.size(); ++i) {
        const fs::path& path = items[i];
        const bool isDir = itemIsDir[i] != 0;
        const AssetInfo* info = assets_.findByPath(path);
        if (i % columns) ImGui::SameLine(0, 6.0f);
        ImGui::PushID(pathToUtf8(path).c_str());
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("tile", cell);
        ui::logItemText(pathToUtf8(path.filename()).c_str());  // the file's name for an agent's UI recording
        const bool hovered = ImGui::IsItemHovered();
        const bool selected = selection_.showsFile() && selection_.file() == path;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) selectAsset(path);
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) open = path;

        // drag: assets by id (to the view / asset fields / folders), scripts by path (to folders)
        if (ImGui::BeginDragDropSource()) {
            if (info) ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            else {
                std::string str = pathToUtf8(path);
                ImGui::SetDragDropPayload("ME_PATH", str.data(), str.size());
            }
            ImGui::TextUnformatted(pathToUtf8(path.filename()).c_str());
            ImGui::EndDragDropSource();
        }
        if (isDir) acceptMoveDrop(path);
        if (ImGui::BeginPopupContextItem("ctx")) {
            drawItemContextMenu(path);
            ImGui::EndPopup();
        }
        if (hovered && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            ImGui::SetTooltip("%s", pathToUtf8(path.lexically_relative(project_.root).generic_u8string()).c_str());

        // background
        if (selected || hovered)
            draw->AddRectFilled(p, ImVec2(p.x + cell.x, p.y + cell.y), selected ? ui::accentColor(0.35f) : ImGui::GetColorU32(ImGuiCol_HeaderHovered, 0.35f),
                                ui::rounding(ui::Shape::Card));
        const AssetType type = isDir ? AssetType::Folder : AssetDatabase::typeFromExtension(path);
        const int typeIndex = path.extension() == ".cs" ? static_cast<int>(AssetType::Script) : static_cast<int>(type);
        // picture: the thumbnail, or the kind's icon
        const ImVec2 picMin = contentListView_ ? ImVec2(p.x + 4.0f, p.y + (cell.y - tile) * 0.5f) : ImVec2(p.x + 6.0f, p.y + 6.0f);
        const ImVec2 picMax(picMin.x + tile, picMin.y + tile);
        ImTextureRef picture;
        ImVec2 uv0, uv1;
        if (!isDir && info && thumbnails_ && Thumbnails::supports(info->type) && thumbnails_->get(*info, picture, uv0, uv1)) {
            draw->AddImageRounded(picture, picMin, picMax, uv0, uv1, IM_COL32_WHITE, ui::rounding(contentListView_ ? ui::Shape::Frame : ui::Shape::Card));
            if (!contentListView_)  // the kind as a small icon in the corner
                ui::drawIcon(draw, ui::assetIcon(typeIndex), ImVec2(picMin.x + fs * 0.7f, picMax.y - fs * 0.7f), fs * 0.75f, ui::assetColor(typeIndex));
        } else {
            if (!contentListView_ && !isDir)
                draw->AddRectFilled(picMin, picMax, (ui::assetColor(typeIndex) & 0x00FFFFFF) | 0x26000000, ui::rounding(ui::Shape::Card));
            ui::drawIcon(draw, ui::assetIcon(typeIndex), ImVec2((picMin.x + picMax.x) * 0.5f, (picMin.y + picMax.y) * 0.5f),
                         tile * (contentListView_ ? 0.85f : isDir ? 0.7f : 0.5f), ui::assetColor(typeIndex));
            if (!isDir && !contentListView_ && type == AssetType::Unknown) {  // unknown kinds: the extension
                const std::string tag = styleFor(path, false).tag;
                const ImVec2 ts = ImGui::CalcTextSize(tag.c_str());
                draw->AddText(ImVec2((picMin.x + picMax.x - ts.x) * 0.5f, picMax.y - ts.y - 4.0f), ImGui::GetColorU32(ImGuiCol_TextDisabled), tag.c_str());
            }
        }

        // badges from packages (version control: changed since the last commit, new, conflict)
        for (const ActivePackage& m : editorPackages_) {
            if (m.faulted || !m.module) continue;
            ImU32 c = 0;
            const char* tip = nullptr;
            if (!m.module->fileBadge(path, c, tip)) continue;
            draw->AddCircleFilled(ImVec2(picMax.x - 2.0f, picMin.y + 2.0f), 4.5f, c);
            if (hovered && tip && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                ImGui::SetTooltip("%s\n%s", pathToUtf8(path.lexically_relative(project_.root).generic_u8string()).c_str(), tip);
            break;
        }

        // name (or inline rename)
        const ImVec2 labelPos = contentListView_ ? ImVec2(picMax.x + 8.0f, p.y + (cell.y - fs) * 0.5f) : ImVec2(p.x + 4.0f, picMax.y + 4.0f);
        if (renaming_ == path) {
            ImGui::SetCursorScreenPos(ImVec2(labelPos.x, labelPos.y - ImGui::GetStyle().FramePadding.y));
            ImGui::SetNextItemWidth(contentListView_ ? fs * 16 : cell.x - 8.0f);
            if (renameFocus_) {
                ImGui::SetKeyboardFocusHere();
                renameFocus_ = false;
            }
            bool done = ImGui::InputText("##rename", renameBuffer_, sizeof(renameBuffer_),
                                         ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (done) {
                fs::path from = renaming_;
                renaming_.clear();
                renamePath(from, renameBuffer_);
            } else if (ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                renaming_.clear();
            }
        } else {
            const bool known = isDir || type != AssetType::Unknown || path.extension() == ".cs";
            const std::string name = pathToUtf8(known ? (isDir ? path.filename() : path.stem()) : path.filename());
            if (contentListView_) {
                draw->AddText(labelPos, ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
                // kind, and where it is when searching
                const std::string extra = std::string(isDir ? tr("Folder") : assetTypeName(type)) +
                                          (searching ? "   " + pathToUtf8(path.parent_path().lexically_relative(project_.root).generic_u8string()) : std::string());
                draw->AddText(ImVec2(labelPos.x + std::max(fs * 14, ImGui::CalcTextSize(name.c_str()).x + fs), labelPos.y), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                              extra.c_str());
            } else {
                // up to two lines, centered, cut with "..."
                const float width = cell.x - 8.0f;
                std::string line1 = name, line2;
                if (ImGui::CalcTextSize(name.c_str()).x > width) {
                    const char* wrap = ImGui::GetFont()->CalcWordWrapPosition(fs, name.c_str(), name.c_str() + name.size(), width);
                    size_t cut = static_cast<size_t>(wrap - name.c_str());
                    if (cut == 0 || cut >= name.size()) cut = fitText(name, width).size() - 3;
                    line1 = name.substr(0, cut);
                    line2 = fitText(name.substr(cut), width);
                    while (!line2.empty() && line2[0] == ' ') line2.erase(0, 1);
                    line1 = fitText(line1, width);
                }
                const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
                const float w1 = ImGui::CalcTextSize(line1.c_str()).x;
                draw->AddText(ImVec2(p.x + (cell.x - w1) * 0.5f, labelPos.y), color, line1.c_str());
                if (!line2.empty()) {
                    const float w2 = ImGui::CalcTextSize(line2.c_str()).x;
                    draw->AddText(ImVec2(p.x + (cell.x - w2) * 0.5f, labelPos.y + fs), color, line2.c_str());
                }
            }
        }
        ImGui::PopID();
    }

    // background: context menu, drop target (entities -> prefabs, files -> move here), keys
    if (ImGui::BeginPopupContextWindow("bg", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        drawContentContextMenu(contentFolder_);
        ImGui::EndPopup();
    }
    ImGui::Dummy(ImVec2(1, 40));
    {
        // the whole grid accepts entities from the hierarchy (= create a prefab here)
        ImGuiWindow* w = ImGui::GetCurrentWindow();
        if (ImGui::BeginDragDropTargetCustom(w->InnerRect, w->GetID("gridDrop"))) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY")) {
                if (!play_.running()) createPrefabFromEntity(*static_cast<const EntityId*>(p->Data), inAssets(contentFolder_ / "x") ? contentFolder_ : project_.assetsDir() / "Prefabs");
            }
            ImGui::EndDragDropTarget();
        }
    }

    if (gridFocused && !ImGui::GetIO().WantTextInput && renaming_.empty()) {
        const bool hasSelection = selection_.hasFile();
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_Delete)) {
            deleteTarget_ = selection_.file();
            openModal(Modal::Delete);
        }
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_F2)) {
            renaming_ = selection_.file();
            std::strncpy(renameBuffer_, pathToUtf8(fs::is_directory(selection_.file(), ec) ? selection_.file().filename() : selection_.file().stem()).c_str(),
                         sizeof(renameBuffer_) - 1);
            renameFocus_ = true;
        }
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_Enter)) open = selection_.file();
        if (hasSelection && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicatePath(selection_.file());
        if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && contentFolder_ != project_.assetsDir() && contentFolder_ != project_.scriptsDir())
            contentFolder_ = contentFolder_.parent_path();
    }
    ImGui::EndChild();
    if (!open.empty()) {
        if (!contentFilter_[0] || !fs::is_directory(open, ec)) openPath(open);
        else {
            contentFilter_[0] = 0;
            contentFolder_ = open;
        }
    }
}

}  // namespace me::editor
