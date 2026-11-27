// Hierarchy: the entities of the scene (edit mode) or of a play world.
//
// A scene of a networked game is flat (entities with components, no parent/child transforms),
// so it is organized in the editor only:
//   - folders: named, nested groups the scene file keeps under "editor" (the game never reads
//     them). Drag entities onto a folder, right-click > Move to Folder, or Ctrl+G.
//   - views (Group by): folders, by prefab (placed from), by kind (cameras, lights, server-only,
//     ...), or a flat list. The other views are built automatically, so they need no upkeep.
//   - search: a name, "#12" for an id, "c:Health" for a component (several words: all must match).
//   - eye / lock: hide an entity in the Scene view or make it unclickable there (editor only).
//   - several selected entities (Ctrl / Shift + click): delete, duplicate, move, hide together.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <unordered_map>

#include "EditorApp.h"
#include "EditorHelpers.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/netcode/NetComponents.h"
#include "me/editor/Platform.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;
using ui::Icon;

namespace {

enum class Kind { Camera, Light, Server, Client, Static, Model, Prefab, Other };

struct KindInfo {
    Kind kind;
    Icon icon;
    ImU32 color;
};

KindInfo kindOf(const World& world, EntityId e, AssetId prefab) {
    const ComponentRegistry& reg = world.registry();
    auto has = [&](const char* name) {
        const ComponentId id = reg.idOf(name);
        return id != kInvalidComponent && world.has(id, e);
    };
    if (has(kCameraName)) return {Kind::Camera, Icon::Camera, ui::hueColor(ui::Hue::Sky)};
    if (has(kDirectionalLightName) || has(kPointLightName) || has(kSpotLightName) || has(kAreaLightName) || has(kAmbientLightName))
        return {Kind::Light, Icon::Light, ui::hueColor(ui::Hue::Yellow)};
    if (has(kServerOnlyName)) return {Kind::Server, Icon::Server, ui::hueColor(ui::Hue::Violet)};
    if (prefab) return {Kind::Prefab, Icon::Prefab, ui::hueColor(ui::Hue::Blue)};
    if (has(kClientOnlyName)) return {Kind::Client, Icon::Client, ui::hueColor(ui::Hue::Teal)};
    if (has(kStaticName)) return {Kind::Static, Icon::Static, ui::hueColor(ui::Hue::Sand)};
    if (has(kModelName)) return {Kind::Model, Icon::Model, ui::hueColor(ui::Hue::Steel)};
    return {Kind::Other, Icon::Entity, ui::hueColor(ui::Hue::Gray)};
}

const char* kindTitle(Kind kind) {
    switch (kind) {
        case Kind::Camera: return tr("Cameras");
        case Kind::Light: return tr("Lights");
        case Kind::Server: return tr("Server only");
        case Kind::Client: return tr("Client only");
        case Kind::Static: return tr("Static (level)");
        case Kind::Model: return tr("Models");
        case Kind::Prefab: return tr("Prefab instances");
        default: return tr("Other");
    }
}

std::string componentList(const World& world, EntityId e, const json* missing) {
    std::string comps;
    for (ComponentId c : sortedEntityComponents(world, e)) {
        std::string_view n = componentShortName(world.registry().get(c).name);
        if (n == "Name" || n == "Transform") continue;
        if (!comps.empty()) comps += ", ";
        comps += n;
    }
    if (missing)
        for (const auto& [name, v] : missing->items()) comps += (comps.empty() ? "" : ", ") + std::string(componentShortName(name)) + "?";
    return comps;
}

// "c:health goblin" -> every word must match (c: = a component name)
bool matchesSearch(const std::string& filter, const std::string& label, const std::string& comps, EntityId e) {
    if (filter.empty()) return true;
    const std::string name = toLowerCase(label) + " #" + std::to_string(e);
    const std::string components = toLowerCase(comps);
    size_t pos = 0;
    while (pos < filter.size()) {
        size_t end = filter.find(' ', pos);
        if (end == std::string::npos) end = filter.size();
        const std::string word = filter.substr(pos, end - pos);
        pos = end + 1;
        if (word.empty()) continue;
        if (word.rfind("c:", 0) == 0 || word.rfind("t:", 0) == 0) {
            if (components.find(word.substr(2)) == std::string::npos) return false;
        } else if (name.find(word) == std::string::npos && components.find(word) == std::string::npos) {
            return false;
        }
    }
    return true;
}

std::string leafName(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string parentOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// What the rows show (name, components, kind) and their order by name, worked out when the
// scene changes instead of every frame for every entity (and every name once per comparison of
// the sort): that was most of the Hierarchy's cost. Built again when the scene changes
// (EditScene::revision()), when it is another world, and every few seconds (what changes without
// markChanged(): a model's file renamed, ...).
struct HierarchyRow {
    std::string label, comps;
    KindInfo kind;
};
struct HierarchyRows {
    const World* world = nullptr;
    uint64_t revision = 0;
    std::chrono::steady_clock::time_point built;
    std::vector<EntityId> sorted;  // by name (case-insensitive), then id
    std::unordered_map<EntityId, HierarchyRow> rows;
};
HierarchyRows g_editRows;
constexpr auto kHierarchyMaxAge = std::chrono::seconds(2);

const HierarchyRows& editRows(const World& world, const EditScene& scene) {
    HierarchyRows& c = g_editRows;
    const auto now = std::chrono::steady_clock::now();
    if (c.world == &world && c.revision == scene.revision() && now - c.built < kHierarchyMaxAge && c.rows.size() == world.entityCount()) return c;
    c.world = &world;
    c.revision = scene.revision();
    c.built = now;
    c.rows.clear();
    c.sorted.clear();
    std::vector<std::pair<std::string, EntityId>> keys;
    keys.reserve(world.entityCount());
    world.forEachEntity([&](EntityId e) {
        HierarchyRow row{entityDisplayName(world, e), componentList(world, e, scene.missing(e)), kindOf(world, e, scene.meta(e).prefab)};
        keys.emplace_back(toLowerCase(row.label), e);
        c.rows.emplace(e, std::move(row));
    });
    std::sort(keys.begin(), keys.end());
    c.sorted.reserve(keys.size());
    for (const auto& k : keys) c.sorted.push_back(k.second);
    return c;
}

}  // namespace

// ============================================================================ selection

void EditorApp::syncSelection() {
    if (session_) {
        selection_.clear();
        return;
    }
    World& world = edit_.world();
    std::erase_if(selection_, [&](EntityId e) { return !world.alive(e); });
    if (selected_ == kInvalidEntity || inspectAsset_ || !world.alive(selected_)) {
        selection_.clear();
        return;
    }
    if (std::find(selection_.begin(), selection_.end(), selected_) == selection_.end()) selection_ = {selected_};
}

bool EditorApp::isSelected(EntityId e) const {
    if (inspectAsset_ || e == kInvalidEntity) return false;
    if (e == selected_) return true;
    return std::find(selection_.begin(), selection_.end(), e) != selection_.end();
}

std::vector<EntityId> EditorApp::selectedEntities() const {
    if (inspectAsset_ || selected_ == kInvalidEntity) return {};
    if (selection_.empty()) return {selected_};
    return selection_;
}

void EditorApp::clickSelect(EntityId e, bool ctrl, bool shift, const std::vector<EntityId>* order) {
    syncSelection();
    inspectAsset_ = false;
    hierarchyFolderSelected_ = false;
    if (e == kInvalidEntity) {
        selected_ = kInvalidEntity;
        selection_.clear();
        return;
    }
    if (shift && order && selectionAnchor_ != kInvalidEntity) {
        auto a = std::find(order->begin(), order->end(), selectionAnchor_);
        auto b = std::find(order->begin(), order->end(), e);
        if (a != order->end() && b != order->end()) {
            if (a > b) std::swap(a, b);
            if (!ctrl) selection_.clear();
            for (auto it = a; it <= b; ++it)
                if (std::find(selection_.begin(), selection_.end(), *it) == selection_.end()) selection_.push_back(*it);
            selected_ = e;
            return;
        }
    }
    if (ctrl) {
        auto it = std::find(selection_.begin(), selection_.end(), e);
        if (it != selection_.end()) {
            selection_.erase(it);
            if (selected_ == e) selected_ = selection_.empty() ? kInvalidEntity : selection_.back();
        } else {
            selection_.push_back(e);
            selected_ = e;
        }
    } else {
        selection_ = {e};
        selected_ = e;
    }
    selectionAnchor_ = e;
}

void EditorApp::deleteSelection() {
    if (session_) return;
    for (EntityId e : selectedEntities()) edit_.destroy(e);
    selected_ = kInvalidEntity;
    selection_.clear();
}

void EditorApp::duplicateSelection() {
    if (session_) return;
    std::vector<EntityId> copies;
    for (EntityId e : selectedEntities()) {
        const EntityId copy = edit_.duplicate(e);
        if (copy != kInvalidEntity) copies.push_back(copy);
    }
    if (copies.empty()) return;
    selection_ = copies;
    selected_ = copies.back();
    inspectAsset_ = false;
}

void EditorApp::moveToFolder(const std::vector<EntityId>& entities, const std::string& folder) {
    for (EntityId e : entities) {
        EntityMeta m = edit_.meta(e);
        m.folder = folder;
        edit_.setMeta(e, m);
    }
    if (!folder.empty()) edit_.addFolder(folder);
}

// Entities that all show the same model, as one Foliage entity (the copies in a .foliage file).
bool EditorApp::convertToFoliage(const std::vector<EntityId>& entities) {
    World& world = edit_.world();
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName), modelId = reg.idOf(kModelName), foliageId = reg.idOf(kFoliageName);
    if (entities.size() < 2 || modelId == kInvalidComponent || foliageId == kInvalidComponent) return false;
    uint64_t mesh = 0, material = 0;
    Vec3 center;
    for (EntityId e : entities) {
        const auto* m = static_cast<const Model*>(world.get(modelId, e));
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        if (!m || !t || (mesh && m->mesh != mesh)) return false;
        mesh = m->mesh;
        material = m->material;
        center = center + t->position * (1.0f / static_cast<float>(entities.size()));
    }
    std::vector<FoliageInstance> instances;
    for (EntityId e : entities) {
        const auto* t = static_cast<const Transform*>(world.get(transformId, e));
        instances.push_back({t->position - center, yawOf(t->rotation), t->scale.y});
    }
    const std::string base = assets_.find(mesh) ? pathToUtf8(assets_.find(mesh)->path.stem()) : std::string("Foliage");
    fs::path file;
    for (int i = 1;; ++i) {
        file = project_.assetsDir() / "Foliage" / pathFromUtf8(i == 1 ? base + ".foliage" : base + " " + std::to_string(i) + ".foliage");
        std::error_code ec;
        if (!fs::exists(file, ec)) break;
    }
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::string error;
    if (!writeFoliage(file, instances, &error)) {
        logError("{}", error);
        return false;
    }
    const AssetId id = assets_.ensure(file);
    invalidateFolderListings();
    const EntityId foliage = createEntity(trf("{} (foliage)", base).c_str());
    static_cast<Transform*>(world.get(transformId, foliage))->position = center;
    auto* f = static_cast<Foliage*>(world.add(foliageId, foliage));
    f->instances = id;
    f->mesh = mesh;
    f->material = material;
    if (const ComponentId staticId = reg.idOf(kStaticName); staticId != kInvalidComponent) world.add(staticId, foliage);  // part of the level
    for (EntityId e : entities) edit_.destroy(e);
    edit_.markChanged();
    clickSelect(foliage, false, false);
    logInfo("{}", trf("{} entities -> {} ({} instances)", entities.size(), pathToUtf8(file.filename()), instances.size()));
    return true;
}

void EditorApp::setStatic(const std::vector<EntityId>& entities, bool isStatic) {
    World& world = edit_.world();
    const ComponentRegistry& reg = world.registry();
    const ComponentId staticId = reg.idOf(kStaticName);
    if (staticId == kInvalidComponent) return;  // package me.netcode is off
    const ComponentId serverOnly = reg.idOf(kServerOnlyName), clientOnly = reg.idOf(kClientOnlyName);
    bool changed = false;
    for (EntityId e : entities) {
        if (!world.alive(e) || world.has(staticId, e) == isStatic) continue;
        if (isStatic && ((serverOnly != kInvalidComponent && world.has(serverOnly, e)) || (clientOnly != kInvalidComponent && world.has(clientOnly, e)))) continue;
        if (isStatic) world.add(staticId, e);
        else world.remove(staticId, e);
        changed = true;
    }
    if (changed) edit_.markChanged();
}

std::string EditorApp::newFolderName(const std::string& parent) const {
    const std::string base = tr("New Folder");
    for (int i = 1;; ++i) {
        const std::string name = i == 1 ? base : base + " " + std::to_string(i);
        const std::string path = parent.empty() ? name : parent + "/" + name;
        const auto& folders = edit_.folders();
        if (std::find(folders.begin(), folders.end(), path) == folders.end()) return path;
    }
}

std::string EditorApp::currentCreateFolder() const {
    if (session_) return {};
    if (hierarchyFolderSelected_) return hierarchyFolder_;
    if (selected_ != kInvalidEntity && !inspectAsset_) return edit_.meta(selected_).folder;
    return {};
}

void EditorApp::putInCurrentFolder(EntityId e) {
    if (e == kInvalidEntity || session_) return;
    const std::string folder = currentCreateFolder();
    if (folder.empty()) return;
    EntityMeta m = edit_.meta(e);
    m.folder = folder;
    edit_.setMeta(e, m);
}

// ============================================================================ panel

void EditorApp::drawHierarchy() {
    if (!ImGui::Begin(windowTitle("Hierarchy", "Hierarchy").c_str())) {
        ImGui::End();
        return;
    }
    if (session_) undoService().bindNone();  // the worlds of play mode: not undone
    else undoService().bind(*sceneUndo_);
    if (session_) drawPlayHierarchy();
    else drawEditHierarchy();
    ImGui::End();
}

void EditorApp::drawEntityContextMenu(EntityId e) {
    if (!isSelected(e)) clickSelect(e, false, false);
    const std::vector<EntityId> chosen = selectedEntities();
    const bool single = chosen.size() <= 1;
    if (chosen.size() > 1) {
        ImGui::TextDisabled("%s", trf("{} entities", chosen.size()).c_str());
        ImGui::Separator();
    }
    if (ImGui::MenuItem(tr("Rename"), "F2", false, single)) renameEntityRequested_ = true;
    if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicateSelection();
    if (ImGui::BeginMenu(tr("Move to Folder"))) {
        if (ImGui::MenuItem(tr("(top level)"))) moveToFolder(chosen, "");
        const std::vector<std::string> folders = edit_.folders();
        for (const std::string& f : folders)
            if (ImGui::MenuItem(f.c_str())) moveToFolder(chosen, f);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("New Folder"), "Ctrl+G")) {
            const std::string folder = newFolderName(edit_.meta(e).folder);
            moveToFolder(chosen, folder);
            renamingFolder_ = folder;
            folderRenameFocus_ = true;
        }
        ImGui::EndMenu();
    }
    ImGui::Separator();
    const bool hidden = edit_.meta(e).hidden, locked = edit_.meta(e).locked;
    if (ImGui::MenuItem(hidden ? tr("Show in Scene view") : tr("Hide in Scene view"), "H"))
        for (EntityId x : chosen) {
            EntityMeta m = edit_.meta(x);
            m.hidden = !hidden;
            edit_.setMeta(x, m);
        }
    if (ImGui::MenuItem(locked ? tr("Unlock") : tr("Lock (not clickable in the Scene view)")))
        for (EntityId x : chosen) {
            EntityMeta m = edit_.meta(x);
            m.locked = !locked;
            edit_.setMeta(x, m);
        }
    if (chosen.size() > 1 && edit_.registry().idOf(kFoliageName) != kInvalidComponent &&
        ImGui::MenuItem(tr("Convert to Foliage (one entity, the copies in a .foliage file)")))
        if (!convertToFoliage(chosen)) logWarn("{}", tr("Foliage needs entities that all show the same model."));
    if (const ComponentId staticId = edit_.registry().idOf(kStaticName); staticId != kInvalidComponent) {
        const bool isStatic = edit_.world().has(staticId, e);
        if (ImGui::MenuItem(isStatic ? tr("Not Static (replicate it)") : tr("Mark Static (part of the level, never sent)")))
            setStatic(chosen, !isStatic);
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Create prefab"), nullptr, false, single))
        createPrefabFromEntity(e, inAssets(contentFolder_) ? contentFolder_ : project_.assetsDir() / "Prefabs");
    if (ImGui::MenuItem(tr("Show in view"), "F")) focusRequested_ = true;
    if (!session_ && edit_.world().get<Attachment>(e) && ImGui::MenuItem(tr("Detach (stop following its parent)"))) {
        for (EntityId x : chosen) edit_.world().remove(edit_.registry().idOf(kAttachmentName), x);
        edit_.markChanged();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelection();
}

void EditorApp::attachEntities(const std::vector<EntityId>& entities, EntityId parent) {
    World& world = edit_.world();
    const Transform* pt = world.get<Transform>(parent);
    if (!pt) return;
    for (EntityId e : entities) {
        if (e == parent || !world.alive(e)) continue;
        bool loop = false;  // the parent must not hang on e (or further down)
        for (EntityId up = parent; up && !loop;) {
            const Attachment* a = world.get<Attachment>(up);
            up = a && world.alive(a->parent) ? a->parent : kInvalidEntity;
            loop = up == e;
        }
        if (loop) {
            logWarn("{}", tr("Cannot attach an entity to one that hangs on it."));
            continue;
        }
        const Transform* t = world.get<Transform>(e);
        if (!t) continue;
        Attachment* a = world.add<Attachment>(e);
        a->parent = parent;
        attachKeepingPlace(*a, *pt, *t);  // stays where it is
    }
    edit_.markChanged();
}

void EditorApp::drawEntityRow(World& world, EntityId e, const std::vector<EntityId>& order, bool showFolder) {
    const EntityMeta& meta = edit_.meta(e);
    // the cached row (editRows()); worked out here only for an entity it does not know yet
    HierarchyRow computed;
    const HierarchyRow* row = nullptr;
    if (auto it = g_editRows.rows.find(e); g_editRows.world == &world && it != g_editRows.rows.end()) row = &it->second;
    if (!row) {
        computed = {entityDisplayName(world, e), componentList(world, e, edit_.missing(e)), kindOf(world, e, meta.prefab)};
        row = &computed;
    }
    const std::string& label = row->label;
    const KindInfo kind = row->kind;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fs = ImGui::GetFontSize();
    ImGui::PushID(static_cast<int>(e));
    const bool selected = isSelected(e);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float rowH = fs + style.FramePadding.y * 1.2f;
    if (ImGui::Selectable("##row", selected, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_SpanAvailWidth,
                          ImVec2(0, rowH))) {
        const ImGuiIO& io = ImGui::GetIO();
        clickSelect(e, io.KeyCtrl, io.KeyShift, &order);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) focusRequested_ = true;
    }
    ui::logItemText(label.c_str());  // the row's name for an agent's UI recording
    const bool hovered = ImGui::IsItemHovered();
    // drag: onto a folder (move), into the Project window (make a prefab)
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("ME_ENTITY", &e, sizeof(e));
        const size_t n = isSelected(e) ? selectedEntities().size() : 1;
        if (n > 1) ImGui::TextUnformatted(trf("{} entities", n).c_str());
        else ImGui::TextUnformatted(label.c_str());
        ImGui::TextDisabled("%s", tr("Drop on a folder to move, on an entity to attach it there, in the Project window to make a prefab"));
        ImGui::EndDragDropSource();
    }
    if (!session_ && ImGui::BeginDragDropTarget()) {  // an entity dropped on this one hangs on it (Attachment)
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY")) {
            const EntityId dragged = *static_cast<const EntityId*>(p->Data);
            attachEntities(isSelected(dragged) ? selectedEntities() : std::vector<EntityId>{dragged}, e);
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("entity")) {
        drawEntityContextMenu(e);
        ImGui::EndPopup();
    }
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float cy = start.y + rowH * 0.5f;
    const bool dim = meta.hidden;
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text, dim ? 0.45f : 1.0f);
    ui::drawIcon(d, kind.icon, ImVec2(start.x + fs * 0.6f, cy), fs * 0.8f, dim ? (kind.color & 0x00FFFFFF) | 0x70000000 : kind.color);
    // eye / lock at the right: always when set, else while hovered
    const float buttonW = fs * 1.2f;
    const float right = max.x - style.FramePadding.x;
    const float textEnd = right - buttonW * 2 - style.ItemSpacing.x;
    float x = start.x + fs * 1.5f;
    d->PushClipRect(ImVec2(x, start.y), ImVec2(textEnd, max.y), true);
    d->AddText(ImVec2(x, cy - fs * 0.5f), text, label.c_str());
    x += ImGui::CalcTextSize(label.c_str()).x + style.ItemSpacing.x;
    const std::string& extra = showFolder && !meta.folder.empty() ? meta.folder : row->comps;
    if (!extra.empty()) d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled, dim ? 0.6f : 1.0f), extra.c_str());
    d->PopClipRect();
    auto toggle = [&](const char* id, bool on, Icon onIcon, Icon offIcon, float bx, const char* tip) {
        const bool visible = on || hovered || ImGui::IsMouseHoveringRect(ImVec2(bx, start.y), ImVec2(bx + buttonW, max.y));
        if (!visible) return false;
        const ImVec2 back = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos(ImVec2(bx, start.y));
        const bool clicked = ImGui::InvisibleButton(id, ImVec2(buttonW, rowH));
        const bool over = ImGui::IsItemHovered();
        if (over) ImGui::SetTooltip("%s", tip);
        ui::drawIcon(d, on ? onIcon : offIcon, ImVec2(bx + buttonW * 0.5f, cy), fs * 0.75f,
                     ImGui::GetColorU32(over ? ImGuiCol_Text : ImGuiCol_TextDisabled, on || over ? 1.0f : 0.6f));
        ImGui::SetCursorScreenPos(back);
        return clicked;
    };
    if (toggle("lock", meta.locked, Icon::Lock, Icon::Unlock, right - buttonW, tr("Locked: not clickable in the Scene view (editor only)"))) {
        EntityMeta m = meta;
        m.locked = !m.locked;
        for (EntityId x2 : isSelected(e) ? selectedEntities() : std::vector<EntityId>{e}) {
            EntityMeta mx = edit_.meta(x2);
            mx.locked = m.locked;
            edit_.setMeta(x2, mx);
        }
    }
    if (toggle("eye", meta.hidden, Icon::EyeOff, Icon::Eye, right - buttonW * 2, tr("Hidden in the Scene view (editor only; the game still has it)"))) {
        const bool hide = !meta.hidden;
        for (EntityId x2 : isSelected(e) ? selectedEntities() : std::vector<EntityId>{e}) {
            EntityMeta mx = edit_.meta(x2);
            mx.hidden = hide;
            edit_.setMeta(x2, mx);
        }
    }
    ImGui::PopID();
}

void EditorApp::drawEditHierarchy() {
    World& world = edit_.world();
    syncSelection();
    const ImGuiIO& io = ImGui::GetIO();

    // ---- toolbar: create, new folder, search, view
    static const char* groups[] = {TR_NOOP("Folders"), TR_NOOP("By prefab"), TR_NOOP("By kind"), TR_NOOP("Flat list")};
    if (ui::beginToolbar("##hierarchyToolbar")) {
        if (ui::toolbarDropdown("create", Icon::Plus, nullptr, tr("Create an entity (in the selected folder)"))) ImGui::OpenPopup("create");
        if (ImGui::BeginPopup("create")) {
            drawCreateEntityItems();
            ImGui::EndPopup();
        }
        if (ui::toolbarButton("folder", Icon::Folder, nullptr, tr("New folder (Ctrl+G with entities selected: put them in it)"))) {
            const std::string folder = newFolderName(hierarchyFolderSelected_ ? hierarchyFolder_ : std::string());
            edit_.addFolder(folder);
            renamingFolder_ = folder;
            folderRenameFocus_ = true;
            hierarchyGroup_ = 0;
        }
        ui::toolbarNextItem();
        const float rightButtons = ImGui::GetFrameHeight() * 2 + ImGui::GetFontSize() * 0.8f + ImGui::GetStyle().ItemSpacing.x * 2;
        ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - rightButtons));
        {
            UndoService::Ignore notData;  // a search
            ImGui::InputTextWithHint("##filter", tr("Search"), hierarchyFilter_, sizeof(hierarchyFilter_));
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("A name, #12 for an id, c:Health for a component.\nSeveral words: all must match."));
        if (ui::toolbarDropdown("group", Icon::Filter, nullptr, trf("Show: {}", tr(groups[hierarchyGroup_])).c_str())) ImGui::OpenPopup("group");
        if (ImGui::BeginPopup("group")) {
            for (int i = 0; i < 4; ++i)
                if (ImGui::Selectable(tr(groups[i]), i == hierarchyGroup_)) hierarchyGroup_ = i;
            ImGui::Separator();
            if (ImGui::Selectable(tr("Expand all"))) setAllFoldersOpen_ = 1;
            if (ImGui::Selectable(tr("Collapse all"))) setAllFoldersOpen_ = 0;
            ImGui::EndPopup();
        }
        drawManagedToolbarItems("Hierarchy");
        ui::endToolbar();
    }

    // ---- what is shown
    const HierarchyRows& cache = editRows(world, edit_);
    const std::vector<EntityId> ids = cache.sorted;  // a copy: the menus below may create / delete entities
    const std::string filter = toLowerCase(hierarchyFilter_);
    const bool searching = !filter.empty();
    std::vector<EntityId> shown;
    if (!searching) {
        shown = ids;
    } else {
        for (EntityId e : ids) {
            const HierarchyRow& row = cache.rows.at(e);
            if (matchesSearch(filter, row.label, row.comps, e)) shown.push_back(e);
        }
    }

    ImGui::TextDisabled("%s", searching ? trf("{} of {} entities", shown.size(), ids.size()).c_str()
                                        : trf("{}: {} entities", sceneDisplayName(), ids.size()).c_str());

    // the order rows appear in (Shift+click ranges), filled while drawing
    std::vector<EntityId> order;
    const int setOpen = setAllFoldersOpen_;
    setAllFoldersOpen_ = -1;

    if (ImGui::BeginChild("entities", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        const bool focused = ImGui::IsWindowFocused();
        // rows of a group are drawn after the order of all rows is known (last frame's order is fine
        // for Shift+click; this one is rebuilt below)
        static std::vector<EntityId> lastOrder;

        auto drawGroupNode = [&](const char* id, const std::string& title, Icon icon, ImU32 color, size_t count, bool selectedNode) {
            if (setOpen >= 0) ImGui::SetNextItemOpen(setOpen == 1);
            const float fs = ImGui::GetFontSize();
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const bool open = ImGui::TreeNodeEx(id, ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth |
                                                        ImGuiTreeNodeFlags_AllowOverlap | ImGuiTreeNodeFlags_FramePadding | (selectedNode ? ImGuiTreeNodeFlags_Selected : 0),
                                                "%s", "");
            const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
            ImDrawList* d = ImGui::GetWindowDrawList();
            const float cy = (min.y + max.y) * 0.5f;
            float x = start.x + ImGui::GetTreeNodeToLabelSpacing();
            ui::drawIcon(d, icon, ImVec2(x + fs * 0.5f, cy), fs * 0.85f, color);
            x += fs * 1.35f;
            d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), title.c_str());
            x += ImGui::CalcTextSize(title.c_str()).x + ImGui::GetStyle().ItemSpacing.x;
            d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), std::to_string(count).c_str());
            (void)max;
            return open;
        };

        if (searching || hierarchyGroup_ == 3) {
            // flat list (search results show their folder)
            for (EntityId e : shown) {
                order.push_back(e);
                drawEntityRow(world, e, lastOrder, searching);
            }
        } else if (hierarchyGroup_ == 0) {
            // folders: tree of folders, entities of each folder below its subfolders; an attached entity
            // (Attachment) is shown under its parent instead (a view only: it stays in its folder)
            std::map<std::string, std::vector<EntityId>> byFolder;
            std::unordered_map<EntityId, std::vector<EntityId>> attached;
            const ComponentId attachmentId = edit_.registry().idOf(kAttachmentName);
            for (EntityId e : shown) {
                const auto* a = attachmentId != kInvalidComponent ? static_cast<const Attachment*>(world.get(attachmentId, e)) : nullptr;
                if (a && a->parent != e && world.alive(a->parent)) attached[a->parent].push_back(e);
                else byFolder[edit_.meta(e).folder].push_back(e);
            }
            auto drawWithAttached = [&](auto& self, EntityId e, int depth) -> void {
                order.push_back(e);
                drawEntityRow(world, e, lastOrder, false);
                auto it = attached.find(e);
                if (it == attached.end() || depth >= kMaxAttachmentDepth) return;
                ImGui::Indent();
                for (EntityId child : it->second) self(self, child, depth + 1);
                ImGui::Unindent();
            };
            // number of entities in a folder and its subfolders
            auto countIn = [&](const std::string& folder) {
                size_t n = 0;
                for (const auto& [f, list] : byFolder)
                    if (f == folder || (f.size() > folder.size() && f.compare(0, folder.size(), folder) == 0 && f[folder.size()] == '/')) n += list.size();
                return n;
            };
            std::function<void(const std::string&)> drawFolder = [&](const std::string& parent) {
                // subfolders (a copy: the menus below may add, rename or remove folders)
                const std::vector<std::string> folders = edit_.folders();
                for (const std::string& f : folders) {
                    if (parentOf(f) != parent) continue;
                    ImGui::PushID(f.c_str());
                    const bool renaming = renamingFolder_ == f;
                    const bool selectedNode = hierarchyFolderSelected_ && hierarchyFolder_ == f;
                    bool open;
                    if (renaming) {
                        // name field in place of the node
                        if (folderRenameFocus_) {
                            std::strncpy(folderNameBuffer_, leafName(f).c_str(), sizeof(folderNameBuffer_) - 1);
                            folderNameBuffer_[sizeof(folderNameBuffer_) - 1] = 0;
                            ImGui::SetKeyboardFocusHere();
                            folderRenameFocus_ = false;
                        }
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        const bool done = ImGui::InputText("##rename", folderNameBuffer_, sizeof(folderNameBuffer_),
                                                           ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                        if (done || ImGui::IsItemDeactivated()) {
                            std::string name = folderNameBuffer_;
                            std::replace(name.begin(), name.end(), '/', '-');
                            if (!name.empty() && name != leafName(f)) {
                                const std::string to = parent.empty() ? name : parent + "/" + name;
                                edit_.renameFolder(f, to);
                                if (hierarchyFolder_ == f) hierarchyFolder_ = to;
                            }
                            renamingFolder_.clear();
                        }
                        open = false;
                    } else {
                        ImGui::SetNextItemOpen(true, ImGuiCond_Once);
                        const bool wasOpen = ImGui::GetStateStorage()->GetInt(ImGui::GetID("##folder"), 1) != 0;
                        open = drawGroupNode("##folder", leafName(f), wasOpen ? Icon::FolderOpen : Icon::Folder, ui::assetColor(1), countIn(f), selectedNode);
                    }
                    if (!renaming) {
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
                            hierarchyFolder_ = f;
                            hierarchyFolderSelected_ = true;
                        }
                        // drag folders onto folders; entities onto folders
                        if (ImGui::BeginDragDropSource()) {
                            ImGui::SetDragDropPayload("ME_HFOLDER", f.c_str(), f.size() + 1);
                            ImGui::TextUnformatted(f.c_str());
                            ImGui::EndDragDropSource();
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY")) {
                                const EntityId dragged = *static_cast<const EntityId*>(p->Data);
                                moveToFolder(isSelected(dragged) ? selectedEntities() : std::vector<EntityId>{dragged}, f);
                            }
                            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_HFOLDER")) {
                                const std::string from = static_cast<const char*>(p->Data);
                                if (from != f) edit_.renameFolder(from, f + "/" + leafName(from));
                            }
                            ImGui::EndDragDropTarget();
                        }
                        if (ImGui::BeginPopupContextItem("folder")) {
                            hierarchyFolder_ = f;
                            hierarchyFolderSelected_ = true;
                            if (ImGui::BeginMenu(tr("Create"))) {
                                drawCreateEntityItems();
                                ImGui::EndMenu();
                            }
                            if (ImGui::MenuItem(tr("New Subfolder"))) {
                                const std::string sub = newFolderName(f);
                                edit_.addFolder(sub);
                                renamingFolder_ = sub;
                                folderRenameFocus_ = true;
                            }
                            if (ImGui::MenuItem(tr("Rename"), "F2")) {
                                renamingFolder_ = f;
                                folderRenameFocus_ = true;
                            }
                            if (ImGui::MenuItem(tr("Select its entities"))) {
                                selection_.clear();
                                for (EntityId e : ids)
                                    if (edit_.meta(e).folder == f || edit_.meta(e).folder.rfind(f + "/", 0) == 0) selection_.push_back(e);
                                selected_ = selection_.empty() ? kInvalidEntity : selection_.back();
                                inspectAsset_ = false;
                                hierarchyFolderSelected_ = false;
                            }
                            ImGui::Separator();
                            auto setAll = [&](bool hidden, bool value) {
                                for (EntityId e : ids) {
                                    const EntityMeta& m = edit_.meta(e);
                                    if (m.folder != f && m.folder.rfind(f + "/", 0) != 0) continue;
                                    EntityMeta copy = m;
                                    (hidden ? copy.hidden : copy.locked) = value;
                                    edit_.setMeta(e, copy);
                                }
                            };
                            if (ImGui::MenuItem(tr("Hide all"))) setAll(true, true);
                            if (ImGui::MenuItem(tr("Show all"))) setAll(true, false);
                            if (ImGui::MenuItem(tr("Lock all"))) setAll(false, true);
                            if (ImGui::MenuItem(tr("Unlock all"))) setAll(false, false);
                            ImGui::Separator();
                            if (ImGui::MenuItem(tr("Remove folder (keep its entities)"))) {
                                edit_.removeFolder(f);
                                hierarchyFolderSelected_ = false;
                            }
                            if (ImGui::MenuItem(tr("Delete folder and its entities"))) {
                                for (EntityId e : ids)
                                    if (edit_.meta(e).folder == f || edit_.meta(e).folder.rfind(f + "/", 0) == 0) edit_.destroy(e);
                                edit_.removeFolder(f);
                                hierarchyFolderSelected_ = false;
                                syncSelection();
                            }
                            ImGui::EndPopup();
                        }
                    }
                    if (open) {
                        drawFolder(f);
                        ImGui::TreePop();
                    }
                    ImGui::PopID();
                }
                // entities directly in this folder (with what is attached to them)
                if (auto it = byFolder.find(parent); it != byFolder.end())
                    for (EntityId e : it->second) drawWithAttached(drawWithAttached, e, 0);
            };
            drawFolder("");
        } else {
            // automatic groups: by prefab or by kind
            std::map<std::string, std::vector<EntityId>> groupsOf;
            std::map<std::string, std::pair<Icon, ImU32>> looks;
            for (EntityId e : shown) {
                std::string key;
                if (hierarchyGroup_ == 1) {
                    const AssetId prefab = edit_.meta(e).prefab;
                    key = prefab ? assets_.displayName(prefab) : std::string("~") + tr("Not placed from a prefab");
                    looks[key] = {prefab ? Icon::Prefab : Icon::Entity, prefab ? ui::assetColor(5) : ui::hueColor(ui::Hue::Gray)};
                } else {
                    const auto cached = cache.rows.find(e);
                    const KindInfo k = cached != cache.rows.end() ? cached->second.kind : kindOf(world, e, edit_.meta(e).prefab);
                    key = std::to_string(static_cast<int>(k.kind)) + kindTitle(k.kind);
                    looks[key] = {k.icon, k.color};
                }
                groupsOf[key].push_back(e);
            }
            for (const auto& [key, list] : groupsOf) {
                const std::string title = hierarchyGroup_ == 1 ? (key[0] == '~' ? key.substr(1) : key) : key.substr(1);
                ImGui::PushID(key.c_str());
                ImGui::SetNextItemOpen(true, ImGuiCond_Once);
                const bool open = drawGroupNode("##group", title, looks[key].first, looks[key].second, list.size(), false);
                if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen() && ImGui::GetIO().KeyCtrl) {
                    selection_ = list;  // Ctrl+click on a group: select all of it
                    selected_ = list.back();
                    inspectAsset_ = false;
                }
                if (open) {
                    for (EntityId e : list) {
                        order.push_back(e);
                        drawEntityRow(world, e, lastOrder, true);
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }
        lastOrder = order;

        if (ids.empty()) ui::emptyState(tr("The scene is empty"), tr("Create entities with + or drag models and prefabs here from the Project window."), Icon::Entity);

        // keys
        if (focused && !io.WantTextInput) {
            const bool hasSelection = selected_ != kInvalidEntity && !inspectAsset_;
            if (hasSelection && ImGui::IsKeyPressed(ImGuiKey_Delete)) deleteSelection();
            if (hasSelection && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelection();
            if (hasSelection && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_G, false)) {
                const std::string folder = newFolderName(edit_.meta(selected_).folder);
                moveToFolder(selectedEntities(), folder);
                renamingFolder_ = folder;
                folderRenameFocus_ = true;
                hierarchyGroup_ = 0;
            }
            if (hasSelection && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
                const bool hide = !edit_.meta(selected_).hidden;
                for (EntityId e : selectedEntities()) {
                    EntityMeta m = edit_.meta(e);
                    m.hidden = hide;
                    edit_.setMeta(e, m);
                }
            }
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false) && !order.empty()) {
                selection_ = order;
                selected_ = order.back();
                inspectAsset_ = false;
            }
            if (ImGui::IsKeyPressed(ImGuiKey_F2)) {
                if (hierarchyFolderSelected_ && !hierarchyFolder_.empty()) {
                    renamingFolder_ = hierarchyFolder_;
                    folderRenameFocus_ = true;
                } else if (hasSelection) {
                    renameEntityRequested_ = true;
                }
            }
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                clickSelect(kInvalidEntity, false, false);
                hierarchyFolderSelected_ = false;
            }
        }
        // click on empty space: nothing selected; right-click: create
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            clickSelect(kInvalidEntity, false, false);
            hierarchyFolderSelected_ = false;
        }
        if (ImGui::BeginPopupContextWindow("bg", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            drawCreateEntityItems();
            ImGui::Separator();
            if (ImGui::MenuItem(tr("New Folder"))) {
                const std::string folder = newFolderName("");
                edit_.addFolder(folder);
                renamingFolder_ = folder;
                folderRenameFocus_ = true;
                hierarchyGroup_ = 0;
            }
            if (edit_.registry().idOf(kStaticName) != kInvalidComponent &&
                ImGui::MenuItem(tr("Select Static candidates"))) {
                std::vector<EntityId> candidates;
                edit_.world().forEachEntity([&](EntityId x) {
                    if (staticCandidate(edit_.world(), x)) candidates.push_back(x);
                });
                std::sort(candidates.begin(), candidates.end());
                selectEntities(candidates);
                if (candidates.empty()) logInfo("{}", tr("No Static candidates: every entity with a model or collider and no game data is already Static."));
            }
            ImGui::EndPopup();
        }
        // the empty part of the list: drop entities / folders there to take them out of folders
        ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFontSize())));
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY")) {
                const EntityId dragged = *static_cast<const EntityId*>(p->Data);
                moveToFolder(isSelected(dragged) ? selectedEntities() : std::vector<EntityId>{dragged}, "");
            }
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_HFOLDER")) {
                const std::string from = static_cast<const char*>(p->Data);
                edit_.renameFolder(from, leafName(from));
            }
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) placeAsset(*static_cast<const AssetId*>(p->Data), placementPoint());
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();
}

// ============================================================================ play mode

void EditorApp::drawPlayHierarchy() {
    if (viewedPlayWorld_ >= playWorldCount()) viewedPlayWorld_ = 0;
    if (ui::beginToolbar("##playHierarchyToolbar")) {
        if (ui::toolbarDropdown("world", viewedPlayWorld_ == 0 ? Icon::Server : Icon::Client, playWorldName(viewedPlayWorld_).c_str(),
                                tr("Which world the Hierarchy, the Inspector and the Scene view show")))
            ImGui::OpenPopup("world");
        if (ImGui::BeginPopup("world")) {
            drawPlayWorldItems();
            ImGui::EndPopup();
        }
        ui::toolbarNextItem();
        ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x));
        {
            UndoService::Ignore notData;  // a search
            ImGui::InputTextWithHint("##filter", tr("Search"), hierarchyFilter_, sizeof(hierarchyFilter_));
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tr("A name, #12 for an id, c:Health for a component.\nSeveral words: all must match."));
        ui::endToolbar();
    }

    World* world = playWorld(viewedPlayWorld_);
    if (!world) return;
    ClientHost* viewer = playClient(viewedPlayWorld_);

    // the rows are worked out a few times a second, not every frame (a play world can be large)
    const std::string filter = toLowerCase(hierarchyFilter_);
    struct Row {
        EntityId e;
        std::string label, comps;
        KindInfo kind;
    };
    static std::vector<Row> rows;
    static size_t total = 0;
    static const World* builtFor = nullptr;
    static std::string builtFilter;
    static std::chrono::steady_clock::time_point built;
    const auto now = std::chrono::steady_clock::now();
    if (builtFor != world || builtFilter != filter || now - built > std::chrono::milliseconds(250)) {
        builtFor = world;
        builtFilter = filter;
        built = now;
        std::vector<EntityId> ids;
        ids.reserve(world->entityCount());
        world->forEachEntity([&](EntityId e) { ids.push_back(e); });
        std::sort(ids.begin(), ids.end());
        total = ids.size();
        rows.clear();
        rows.reserve(ids.size());
        for (EntityId e : ids) {
            std::string label = entityDisplayName(*world, e);
            std::string comps = componentList(*world, e, nullptr);
            if (!matchesSearch(filter, label, comps, e)) continue;
            rows.push_back({e, std::move(label), std::move(comps), kindOf(*world, e, 0)});
        }
    }
    ImGui::TextDisabled("%s", trf("{} / {} entities", rows.size(), total).c_str());

    if (ImGui::BeginChild("entities", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        const float fs = ImGui::GetFontSize();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const Row& row = rows[i];
                const ClientId owner = world->owner(row.e);
                const ImU32 color = owner == kNoClient ? ImGui::GetColorU32(ImGuiCol_Text)
                                    : (viewer && owner == viewer->id()) ? ui::color(ui::Role::Good)
                                                                        : ui::color(ui::Role::Info);
                ImGui::PushID(static_cast<int>(row.e));
                const ImVec2 start = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##row", row.e == selected_ && !inspectAsset_, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_SpanAvailWidth)) {
                    selected_ = row.e;
                    inspectAsset_ = false;
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) focusRequested_ = true;
                }
                ui::logItemText(row.label.c_str());
                const ImVec2 max = ImGui::GetItemRectMax();
                ImDrawList* d = ImGui::GetWindowDrawList();
                const float cy = (start.y + max.y) * 0.5f;
                ui::drawIcon(d, row.kind.icon, ImVec2(start.x + fs * 0.6f, cy), fs * 0.8f, row.kind.color);
                float x = start.x + fs * 1.5f;
                d->PushClipRect(ImVec2(x, start.y), max, true);
                d->AddText(ImVec2(x, cy - fs * 0.5f), color, row.label.c_str());
                x += ImGui::CalcTextSize(row.label.c_str()).x + ImGui::GetStyle().ItemSpacing.x;
                d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), row.comps.c_str());
                d->PopClipRect();
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
}

}  // namespace me::editor
