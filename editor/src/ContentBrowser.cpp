// Content browser: the project's files (Assets/ and Scripts/), like Unity's Project window.
// Create / rename / move / duplicate / delete files, drag models and prefabs into the scene or
// onto asset fields, drop files from Explorer to import them.
#include <algorithm>
#include <cctype>
#include <cstring>

#include <imgui_internal.h>

#include "EditorApp.h"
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
    ImU32 color;
};

TypeStyle styleFor(const fs::path& p, bool directory) {
    if (directory) return {"", IM_COL32(214, 170, 82, 255)};
    std::string ext = lower(p.extension().string());
    if (ext == ".cs") return {"C#", IM_COL32(110, 160, 90, 255)};
    if (ext == ".csproj" || ext == ".props" || ext == ".sln") return {"PROJ", IM_COL32(120, 110, 160, 255)};
    switch (AssetDatabase::typeFromExtension(p)) {
        case AssetType::Model: return {"3D", IM_COL32(70, 140, 200, 255)};
        case AssetType::Prefab: return {"PREFAB", IM_COL32(60, 170, 190, 255)};
        case AssetType::Scene: return {"SCENE", IM_COL32(200, 120, 60, 255)};
        case AssetType::Texture: return {"IMG", IM_COL32(170, 90, 170, 255)};
        case AssetType::Audio: return {"SND", IM_COL32(200, 90, 110, 255)};
        case AssetType::Text: return {"TXT", IM_COL32(130, 130, 130, 255)};
        case AssetType::Script: return {"CODE", IM_COL32(110, 160, 90, 255)};
        case AssetType::ShaderGraph: return {"SHADER", IM_COL32(70, 170, 120, 255)};
        case AssetType::Material: return {"MAT", IM_COL32(200, 160, 60, 255)};
        case AssetType::Animation: return {"ANIM", IM_COL32(220, 110, 160, 255)};
        default: {  // unknown: show the extension (MTL, PDF, ...)
            std::string tag = ext.size() > 1 ? ext.substr(1, 5) : std::string("FILE");
            for (char& c : tag) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return {tag, IM_COL32(100, 100, 105, 255)};
        }
    }
}

std::vector<fs::path> listFolder(const fs::path& folder) {
    std::vector<fs::path> dirs, files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        if (hiddenEntry(entry.path())) continue;
        (entry.is_directory(ec) ? dirs : files).push_back(entry.path());
    }
    auto byName = [](const fs::path& a, const fs::path& b) { return lower(pathToUtf8(a.filename())) < lower(pathToUtf8(b.filename())); };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    dirs.insert(dirs.end(), files.begin(), files.end());
    return dirs;
}

bool hasSubfolders(const fs::path& folder) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec))
        if (entry.is_directory(ec) && !hiddenEntry(entry.path())) return true;
    return false;
}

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
        if (!session_ && inAssets(targetFolder / "x")) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY"))
                done = createPrefabFromEntity(*static_cast<const EntityId*>(p->Data), targetFolder);
        }
        ImGui::EndDragDropTarget();
    }
    return done;
}

void EditorApp::drawFolderTree(const fs::path& folder, const char* label) {
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (contentFolder_ == folder) flags |= ImGuiTreeNodeFlags_Selected;
    if (!hasSubfolders(folder)) flags |= ImGuiTreeNodeFlags_Leaf;
    if (label) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    // keep the path to the current folder expanded
    auto rel = contentFolder_.lexically_relative(folder);
    if (!rel.empty() && *rel.begin() != ".." && rel != ".") ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    std::string text = label ? std::string(label) : pathToUtf8(folder.filename());
    bool open = ImGui::TreeNodeEx(pathToUtf8(folder).c_str(), flags, "%s", text.c_str());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) contentFolder_ = folder;
    acceptMoveDrop(folder);
    if (open) {
        std::error_code ec;
        for (const fs::path& child : listFolder(folder))
            if (fs::is_directory(child, ec)) drawFolderTree(child, nullptr);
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
    // modules: shader graphs, materials, ...
    const fs::path target = inAssets(folder / "x") ? folder : project_.assetsDir();
    forEachPackage("drawCreateMenu", [&](EditorPackage& m) { m.drawCreateMenu(target); });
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
        if (ImGui::MenuItem(tr("Place in scene"), nullptr, false, !session_)) placeAsset(info->id, placementPoint());
        if (ImGui::MenuItem(tr("Create prefab"))) createPrefabFromModel(info->id, project_.assetsDir() / "Prefabs");
        if (ImGui::MenuItem(tr("Reimport"))) {
            fs::path mesh = assets_.importedPath(info->id, ".mesh");
            fs::remove(mesh, ec);  // forces the import
            refreshAssets();
            assetChanged(info->id);
        }
    }
    if (info) forEachPackage("drawFileContextMenu", [&](EditorPackage& m) { m.drawFileContextMenu(*info); });
    if (type == AssetType::Prefab && info && ImGui::MenuItem(tr("Place in scene"), nullptr, false, !session_))
        placeAsset(info->id, placementPoint());
    if (type == AssetType::Scene && ImGui::MenuItem(tr("Set as startup scene"))) {
        project_.startupScene = pathToUtf8(path.lexically_relative(project_.root).generic_u8string());
        std::string error;
        if (!project_.save(&error)) logError("{}", error);
    }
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
    std::error_code ec;
    if (contentFolder_.empty() || !fs::is_directory(contentFolder_, ec)) contentFolder_ = project_.assetsDir();

    // ---- toolbar
    if (ImGui::Button(tr("+ Create"))) ImGui::OpenPopup("createMenu");
    if (ImGui::BeginPopup("createMenu")) {
        drawContentContextMenu(contentFolder_);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Import..."))) showOpenDialog(DialogKind::ImportFiles);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("You can also drag files from Explorer into the editor window."));
    ImGui::SameLine();
    if (ImGui::Button(tr("Refresh"))) refreshAssets();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##filter", tr("search in project"), contentFilter_, sizeof(contentFilter_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::SliderFloat("##size", &tileSize_, 56.0f, 160.0f, "%.0f px");

    // breadcrumbs: Project / Assets / Models
    {
        fs::path rel = contentFolder_.lexically_relative(project_.root);
        fs::path walk = project_.root;
        bool first = true;
        for (const auto& part : rel) {
            walk /= part;
            if (!first) {
                ImGui::SameLine(0, 2);
                ImGui::TextDisabled("/");
                ImGui::SameLine(0, 2);
            }
            first = false;
            ImGui::PushID(pathToUtf8(walk).c_str());
            if (ImGui::SmallButton(pathToUtf8(part).c_str())) contentFolder_ = walk;
            acceptMoveDrop(walk);
            ImGui::PopID();
        }
    }

    // ---- folder tree
    const float treeWidth = std::max(160.0f, ImGui::GetContentRegionAvail().x * 0.18f);
    if (ImGui::BeginChild("tree", ImVec2(treeWidth, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) {
        drawFolderTree(project_.assetsDir(), "Assets");
        drawFolderTree(project_.scriptsDir(), tr("Scripts (C#)"));
    }
    ImGui::EndChild();
    ImGui::SameLine();

    // ---- grid
    drawContentGrid();
    ImGui::End();
}

void EditorApp::drawContentGrid() {
    if (!ImGui::BeginChild("grid", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        ImGui::EndChild();
        return;
    }
    std::error_code ec;
    const bool inScripts = !inAssets(contentFolder_ / "x");

    // items: the current folder, or search results across Assets + Scripts
    std::vector<fs::path> items;
    const std::string filter = lower(contentFilter_);
    if (filter.empty()) {
        items = listFolder(contentFolder_);
    } else {
        for (const fs::path& root : {project_.assetsDir(), project_.scriptsDir()}) {
            for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (hiddenEntry(it->path())) {
                    if (it->is_directory(ec)) it.disable_recursion_pending();
                    continue;
                }
                if (lower(pathToUtf8(it->path().filename())).find(filter) != std::string::npos) items.push_back(it->path());
                if (items.size() >= 500) break;
            }
        }
    }

    if (items.empty()) {
        ImGui::TextDisabled("%s", filter.empty() ? (inScripts ? tr("Empty. Right-click: Create > C# Component / System.")
                                                              : tr("Empty. Drop files here from Explorer, or right-click > Create."))
                                                 : tr("Nothing found."));
    }

    const float tile = tileSize_;
    const float lineHeight = ImGui::GetTextLineHeight();
    const ImVec2 cell(tile + 12.0f, tile + lineHeight + 14.0f);
    const int columns = std::max(1, static_cast<int>((ImGui::GetContentRegionAvail().x + 6.0f) / (cell.x + 6.0f)));
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const bool gridFocused = ImGui::IsWindowFocused();
    fs::path open;

    for (size_t i = 0; i < items.size(); ++i) {
        const fs::path& path = items[i];
        const bool isDir = fs::is_directory(path, ec);
        const AssetInfo* info = assets_.findByPath(path);
        if (i % columns) ImGui::SameLine(0, 6.0f);
        ImGui::PushID(pathToUtf8(path).c_str());
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("tile", cell);
        const bool hovered = ImGui::IsItemHovered();
        const bool selected = inspectAsset_ && selectedAsset_ == path;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) selectAsset(path);
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) open = path;

        // drag: assets by id (to the view / asset fields / folders), scripts by path (to folders)
        if (ImGui::BeginDragDropSource()) {
            if (info) ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            else {
                std::string s = pathToUtf8(path);
                ImGui::SetDragDropPayload("ME_PATH", s.data(), s.size());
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

        // tile background + icon
        if (selected || hovered)
            draw->AddRectFilled(p, ImVec2(p.x + cell.x, p.y + cell.y), selected ? IM_COL32(60, 95, 140, 200) : IM_COL32(255, 255, 255, 22), 4.0f);
        const TypeStyle style = styleFor(path, isDir);
        ImVec2 uv0, uv1;
        ImVec2 a(p.x + 6.0f + tile * 0.12f, p.y + 6.0f + tile * 0.12f);
        ImVec2 b(p.x + 6.0f + tile * 0.88f, p.y + 6.0f + tile * 0.88f);
        if (isDir) {  // folder shape
            draw->AddRectFilled(ImVec2(a.x, a.y + tile * 0.08f), ImVec2(a.x + tile * 0.32f, a.y + tile * 0.2f), style.color, 3.0f);
            draw->AddRectFilled(ImVec2(a.x, a.y + tile * 0.16f), b, style.color, 4.0f);
        } else if (ImTextureRef picture; info && thumbnails_ && thumbnails_->get(*info, picture, uv0, uv1)) {
            // what the asset looks like, with its type as a small tag in the corner
            const ImVec2 pa(p.x + 6.0f, p.y + 6.0f), pb(p.x + 6.0f + tile, p.y + 6.0f + tile);
            draw->AddImageRounded(picture, pa, pb, uv0, uv1, IM_COL32_WHITE, 6.0f);
            const ImVec2 ts = ImGui::CalcTextSize(style.tag.c_str());
            const ImVec2 tagMin(pa.x + 3.0f, pb.y - ts.y - 5.0f);
            draw->AddRectFilled(tagMin, ImVec2(tagMin.x + ts.x + 6.0f, pb.y - 2.0f), (style.color & 0x00FFFFFFu) | 0xE0000000u, 3.0f);
            draw->AddText(ImVec2(tagMin.x + 3.0f, tagMin.y + 1.0f), IM_COL32(255, 255, 255, 240), style.tag.c_str());
        } else {
            draw->AddRectFilled(a, b, style.color, 6.0f);
            draw->AddRectFilled(a, ImVec2(b.x, a.y + (b.y - a.y) * 0.18f), IM_COL32(255, 255, 255, 40), 6.0f, ImDrawFlags_RoundTop);
            ImVec2 ts = ImGui::CalcTextSize(style.tag.c_str());
            draw->AddText(ImVec2((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f), IM_COL32(255, 255, 255, 235), style.tag.c_str());
        }

        // badges from modules (version control: changed since the last commit, new, conflict)
        for (const ActivePackage& m : editorPackages_) {
            if (m.faulted || !m.module) continue;
            ImU32 c = 0;
            const char* tip = nullptr;
            if (!m.module->fileBadge(path, c, tip)) continue;
            draw->AddCircleFilled(ImVec2(b.x - 2.0f, a.y + 2.0f), 4.5f, c);
            if (hovered && tip && !ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                ImGui::SetTooltip("%s\n%s", pathToUtf8(path.lexically_relative(project_.root).generic_u8string()).c_str(), tip);
            break;
        }

        // name (or inline rename)
        ImVec2 labelPos(p.x + 4.0f, p.y + tile + 8.0f);
        if (renaming_ == path) {
            ImGui::SetCursorScreenPos(labelPos);
            ImGui::SetNextItemWidth(cell.x - 8.0f);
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
            const bool known = isDir || AssetDatabase::typeFromExtension(path) != AssetType::Unknown || path.extension() == ".cs";
            std::string name = fitText(pathToUtf8(known ? (isDir ? path.filename() : path.stem()) : path.filename()), cell.x - 8.0f);
            ImVec2 ns = ImGui::CalcTextSize(name.c_str());
            draw->AddText(ImVec2(p.x + (cell.x - ns.x) * 0.5f, labelPos.y), IM_COL32(225, 225, 225, 255), name.c_str());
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
                if (!session_) createPrefabFromEntity(*static_cast<const EntityId*>(p->Data), inAssets(contentFolder_ / "x") ? contentFolder_ : project_.assetsDir() / "Prefabs");
            }
            ImGui::EndDragDropTarget();
        }
    }

    if (gridFocused && !ImGui::GetIO().WantTextInput && renaming_.empty()) {
        ImGuiIO& io = ImGui::GetIO();
        const bool hasSelection = inspectAsset_ && !selectedAsset_.empty();
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_Delete)) {
            deleteTarget_ = selectedAsset_;
            openModal(Modal::Delete);
        }
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_F2)) {
            renaming_ = selectedAsset_;
            std::strncpy(renameBuffer_, pathToUtf8(fs::is_directory(selectedAsset_, ec) ? selectedAsset_.filename() : selectedAsset_.stem()).c_str(),
                         sizeof(renameBuffer_) - 1);
            renameFocus_ = true;
        }
        if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_Enter)) open = selectedAsset_;
        if (hasSelection && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicatePath(selectedAsset_);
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
