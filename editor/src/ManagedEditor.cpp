// C# editor extensions (namespace MultiEngine.Editor): windows, menu items, toolbar items,
// component inspectors and field attributes written in the game's Scripts/Editor or a package's
// Scripts/Editor (both compile into Game.Editor.dll, which only the editor loads).
//
//   editor -> C#: package request "me.editor.ui" (JSON: what exists) and ManagedExports::editorCall
//                 every frame (draw the windows, a toolbar, an inspector; run a menu item)
//   C# -> editor: EditorGuiApi below, a table of C functions (NativeApi::editorApi) that draw
//                 with the editor's widgets (EditorUi.h) and reach the editor's state
//
// EditorGuiApi is mirrored field for field in managed/Engine.Managed/Editor/EditorNative.cs.
#include <algorithm>
#include <cstring>
#include <fstream>

#include <imgui_internal.h>

#include "EditorApp.h"
#include "EditorHelpers.h"
#include "ProjectLayout.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Widgets.h"
#include "me/world/Builtins.h"
#ifdef ME_WITH_DOTNET
#include "me/scripting/ManagedModule.h"
#endif

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

struct EditorGuiApi {
    uint32_t structSize;
    uint32_t version;
    // windows
    int32_t (*beginWindow)(const char* id, const char* title, int32_t* open, float width, float height);
    void (*endWindow)(int32_t failed);
    // text and layout
    void (*text)(const char* text, int32_t style);
    void (*helpBox)(const char* text, int32_t kind);
    void (*separator)();
    void (*space)(float pixels);
    void (*sameLine)();
    void (*beginHorizontal)();
    void (*endHorizontal)();
    void (*indent)(float amount);
    void (*beginDisabled)(int32_t disabled);
    void (*endDisabled)();
    int32_t (*beginChild)(const char* id, float height, int32_t border);
    void (*endChild)();
    float (*availableWidth)();
    void (*pushId)(const char* id);
    void (*popId)();
    void (*tooltip)(const char* text);
    // buttons
    int32_t (*button)(const char* label, int32_t icon, float width, int32_t active, const char* tooltip);
    int32_t (*iconButton)(const char* id, int32_t icon, const char* tooltip, int32_t active);
    int32_t (*selectable)(const char* label, int32_t selected);
    int32_t (*foldout)(const char* label, int32_t icon, int32_t defaultOpen);
    // fields
    int32_t (*toggle)(const char* label, int32_t* value);
    int32_t (*floatField)(const char* label, float* value, float min, float max, int32_t slider);
    int32_t (*intField)(const char* label, int32_t* value, int32_t min, int32_t max, int32_t slider);
    int32_t (*vector3Field)(const char* label, float* xyz);
    int32_t (*colorField)(const char* label, float* rgba, int32_t alpha);
    int32_t (*textField)(const char* label, const char* value, int32_t multiline, const char** out);
    int32_t (*dropdown)(const char* label, int32_t* index, const char* items);
    int32_t (*assetField)(const char* label, uint64_t* id, uint32_t kinds);
    int32_t (*entityField)(const char* label, uint32_t* entity);
    void (*assetPreview)(uint64_t id, float size);
    void (*progressBar)(float fraction, const char* text);
    // the editor
    void* (*editWorld)();
    void* (*viewedWorld)();
    int32_t (*isPlaying)();
    uint32_t (*selection)(uint32_t* out, uint32_t capacity);
    void (*select)(const uint32_t* entities, uint32_t count);
    void (*markSceneChanged)();
    uint32_t (*createEntity)(const char* name);
    const char* (*assetPath)(uint64_t id);
    uint64_t (*assetByPath)(const char* path);
    const char* (*selectedAsset)();
    const char* (*projectFolder)();
    void (*focusWindow)(const char* id);
    uint32_t (*listAssets)(uint32_t kinds, uint64_t* out, uint32_t capacity);
    // undo (version 2): how the window being drawn follows undo (0: not said, 1: the scene, 2: nothing, 3: its own
    // state, captured and restored through the requests undoCapture / undoRestore), widgets that change no data
    // (push 1 / pop 0) and a change made by code to the window's own state
    void (*undoWindow)(int32_t mode);
    void (*undoIgnore)(int32_t push);
    void (*undoChanged)(const char* stepName);
    // files of the project's content (version 3): paths relative to the project, under Assets/ or Audio/.
    // 0 / false with *error set when it fails (the text is valid until the next call).
    uint64_t (*writeAsset)(const char* path, const char* content, const char** error);
    int32_t (*deleteAsset)(const char* path, const char** error);
    int32_t (*moveAsset)(const char* path, const char* to, const char** error);
    void (*refreshAssets)();
    int32_t (*openAsset)(const char* path);
    int32_t (*selectAsset)(const char* path);
};

enum EditorOp : int32_t { kDrawWindows = 1, kRunMenu = 2, kDrawToolbar = 3, kDrawInspector = 4, kDrawSettingsPage = 5 };

EditorApp* g_app = nullptr;

// Layout state of the C# code drawing now (a window, a toolbar, an inspector).
struct GuiState {
    bool grid = false;      // inside a two-column property grid
    int grids = 0;          // ids of grids
    bool horizontal = false;
    bool firstInRow = true;
    bool toolbar = false;   // drawing into a toolbar strip
    ImGuiErrorRecoveryState recovery{};
    std::vector<ImGuiErrorRecoveryState> windowRecovery;
    std::string window;  // the C# window being drawn (its type's full name)
    std::string package;  // its settings page is being drawn: texts in the package's translation
};
GuiState g;
std::string g_text;  // strings returned to C# (valid until the next call)

void resetState(bool toolbar) {
    g.grid = false;
    g.grids = 0;  // the grids of what is drawn now get the same ids every frame (the ids of the fields in them follow)
    g.horizontal = false;
    g.firstInRow = true;
    g.toolbar = toolbar;
    g.package.clear();
}

// A package's settings page speaks the editor's language; the game's own C# keeps its texts as they are.
const char* shown(const char* text) { return text && *text && !g.package.empty() ? trIn(g.package.c_str(), text) : text; }

void closeGrid() {
    if (!g.grid) return;
    ui::endProperties();
    g.grid = false;
}

// Before an item that is not a field: leaves the grid, keeps rows / toolbars in line.
void beforeItem() {
    closeGrid();
    if (g.toolbar) ui::toolbarNextItem();
    else if (g.horizontal) {
        if (!g.firstInRow) ImGui::SameLine();
        g.firstInRow = false;
    }
}

// A field: a row of the property grid (name left), or name + widget in a row / toolbar.
void fieldRow(const char* label) {
    const bool inline_ = g.toolbar || g.horizontal || !label || !*label;
    if (inline_) {
        beforeItem();
        if (label && *label) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(shown(label));
            ImGui::SameLine();
        }
        ImGui::SetNextItemWidth(g.toolbar || g.horizontal ? ImGui::GetFontSize() * 8 : -FLT_MIN);
        return;
    }
    if (!g.grid) g.grid = ui::beginProperties(("##csgrid" + std::to_string(g.grids++)).c_str());
    if (g.grid) ui::propertyRow(shown(label));
    else ImGui::SetNextItemWidth(-FLT_MIN);
}

struct FieldScope {  // the widget's id comes from the field's name
    explicit FieldScope(const char* label) {
        fieldRow(label);
        ImGui::PushID(label ? label : "");
    }
    ~FieldScope() { ImGui::PopID(); }
};

const EditorGuiApi& guiApi() {
    static const EditorGuiApi api = [] {
        EditorGuiApi a{};
        a.structSize = sizeof(EditorGuiApi);
        a.version = 3;
        a.beginWindow = [](const char* id, const char* title, int32_t* open, float width, float height) -> int32_t {
            if (width > 0 && height > 0) ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
            else ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 24, ImGui::GetFontSize() * 20), ImGuiCond_FirstUseEver);
            g.windowRecovery.emplace_back();
            ImGui::ErrorRecoveryStoreState(&g.windowRecovery.back());
            bool o = *open != 0;
            const std::string name = std::string(title) + "###cs:" + id;
            const bool visible = ImGui::Begin(name.c_str(), &o);
            g.window = id;
            *open = o ? 1 : 0;
            resetState(false);
            return visible ? 1 : 0;
        };
        a.endWindow = [](int32_t failed) {
            closeGrid();
            if (failed && !g.windowRecovery.empty()) ImGui::ErrorRecoveryTryToRecoverState(&g.windowRecovery.back());  // closes the window too
            else ImGui::End();
            if (!g.windowRecovery.empty()) g.windowRecovery.pop_back();
        };
        a.text = [](const char* text, int32_t style) {
            text = shown(text);
            if (style == 4) {  // header
                closeGrid();
                ImGui::SeparatorText(text);
                return;
            }
            beforeItem();
            if (g.toolbar || g.horizontal) ImGui::AlignTextToFramePadding();
            switch (style) {
                case 1: ImGui::TextDisabled("%s", text); break;
                case 2: ImGui::TextWrapped("%s", text); break;
                case 3: ui::hint(text); break;
                default: ImGui::TextUnformatted(text); break;
            }
        };
        a.helpBox = [](const char* text, int32_t kind) {
            closeGrid();
            ui::helpBox(shown(text), kind);
        };
        a.separator = [] {
            closeGrid();
            if (g.toolbar) ui::toolbarSeparator();
            else ImGui::Separator();
        };
        a.space = [](float pixels) {
            closeGrid();
            ImGui::Dummy(ImVec2(1, pixels * ImGui::GetStyle().FontScaleDpi));
        };
        a.sameLine = [] { ImGui::SameLine(); };
        a.beginHorizontal = [] {
            closeGrid();
            g.horizontal = true;
            g.firstInRow = true;
        };
        a.endHorizontal = [] {
            g.horizontal = false;
            g.firstInRow = true;
        };
        a.indent = [](float amount) {
            closeGrid();
            if (amount >= 0) ImGui::Indent(amount);
            else ImGui::Unindent(-amount);
        };
        a.beginDisabled = [](int32_t disabled) { ImGui::BeginDisabled(disabled != 0); };
        a.endDisabled = [] { ImGui::EndDisabled(); };
        a.beginChild = [](const char* id, float height, int32_t border) -> int32_t {
            closeGrid();
            return ImGui::BeginChild(id, ImVec2(0, height), border ? ImGuiChildFlags_Borders : ImGuiChildFlags_None) ? 1 : 0;
        };
        a.endChild = [] {
            closeGrid();
            ImGui::EndChild();
        };
        a.availableWidth = [] { return ImGui::GetContentRegionAvail().x; };
        a.pushId = [](const char* id) {
            closeGrid();  // a grid must end at the id depth it began
            ImGui::PushID(id);
        };
        a.popId = [] {
            closeGrid();
            ImGui::PopID();
        };
        a.tooltip = [](const char* text) {
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
        };
        a.button = [](const char* label, int32_t icon, float width, int32_t active, const char* tooltip) -> int32_t {
            const auto i = static_cast<ui::Icon>(std::clamp(icon, 0, static_cast<int32_t>(ui::Icon::Count) - 1));
            if (g.toolbar) {
                ImGui::PushID(label);
                const bool clicked = ui::toolbarToggle("##b", i, label, active != 0, tooltip);
                ImGui::PopID();
                return clicked ? 1 : 0;
            }
            beforeItem();
            return ui::button(label, i, tooltip, active != 0, width) ? 1 : 0;
        };
        a.iconButton = [](const char* id, int32_t icon, const char* tooltip, int32_t active) -> int32_t {
            const auto i = static_cast<ui::Icon>(std::clamp(icon, 0, static_cast<int32_t>(ui::Icon::Count) - 1));
            if (g.toolbar) return ui::toolbarToggle(id, i, nullptr, active != 0, tooltip) ? 1 : 0;
            beforeItem();
            ImGui::PushID(id);
            const bool clicked = ui::iconButton("##i", i, tooltip, active != 0);
            ImGui::PopID();
            return clicked ? 1 : 0;
        };
        a.selectable = [](const char* label, int32_t selected) -> int32_t {
            beforeItem();
            return ImGui::Selectable(label, selected != 0) ? 1 : 0;
        };
        a.foldout = [](const char* label, int32_t icon, int32_t defaultOpen) -> int32_t {
            closeGrid();
            const auto i = static_cast<ui::Icon>(std::clamp(icon, 0, static_cast<int32_t>(ui::Icon::Count) - 1));
            return ui::sectionHeader(label, i, nullptr, defaultOpen != 0, 0, false).open ? 1 : 0;
        };
        a.toggle = [](const char* label, int32_t* value) -> int32_t {
            FieldScope f(label);
            bool b = *value != 0;
            const bool changed = ImGui::Checkbox("##v", &b);
            *value = b ? 1 : 0;
            return changed ? 1 : 0;
        };
        a.floatField = [](const char* label, float* value, float min, float max, int32_t slider) -> int32_t {
            FieldScope f(label);
            if (min < max && slider) return ui::sliderFloat("##v", value, min, max, "%.3f", min, max) ? 1 : 0;
            if (min < max) return ui::dragFloat("##v", value, (max - min) / 300.0f, min, max, "%.3f") ? 1 : 0;
            return ImGui::DragFloat("##v", value, 0.05f) ? 1 : 0;
        };
        a.intField = [](const char* label, int32_t* value, int32_t min, int32_t max, int32_t slider) -> int32_t {
            FieldScope f(label);
            if (min < max && slider) return ui::sliderInt("##v", value, min, max, "%d", min, max) ? 1 : 0;
            if (min < max) return ImGui::DragInt("##v", value, 0.2f, min, max, "%d", ImGuiSliderFlags_AlwaysClamp) ? 1 : 0;
            return ImGui::DragInt("##v", value, 0.2f) ? 1 : 0;
        };
        a.vector3Field = [](const char* label, float* xyz) -> int32_t {
            FieldScope f(label);
            return ImGui::DragFloat3("##v", xyz, 0.05f) ? 1 : 0;
        };
        a.colorField = [](const char* label, float* rgba, int32_t alpha) -> int32_t {
            FieldScope f(label);
            return (alpha ? ImGui::ColorEdit4("##v", rgba, ImGuiColorEditFlags_AlphaBar) : ImGui::ColorEdit3("##v", rgba)) ? 1 : 0;
        };
        a.textField = [](const char* label, const char* value, int32_t multiline, const char** out) -> int32_t {
            FieldScope f(label);
            static char buffer[8192];
            std::strncpy(buffer, value ? value : "", sizeof(buffer) - 1);
            buffer[sizeof(buffer) - 1] = 0;
            const bool changed = multiline ? ImGui::InputTextMultiline("##v", buffer, sizeof(buffer), ImVec2(-FLT_MIN, ImGui::GetFontSize() * 5))
                                           : ImGui::InputText("##v", buffer, sizeof(buffer));
            if (!changed) return 0;
            g_text = buffer;
            *out = g_text.c_str();
            return 1;
        };
        a.dropdown = [](const char* label, int32_t* index, const char* items) -> int32_t {
            FieldScope f(label);
            std::vector<std::string> options;
            for (const char* p = items; p && *p;) {
                const char* end = std::strchr(p, '\n');
                options.emplace_back(p, end ? end : p + std::strlen(p));
                p = end ? end + 1 : p + std::strlen(p);
            }
            if (options.empty()) return 0;
            const int current = std::clamp(*index, 0, static_cast<int>(options.size()) - 1);
            bool changed = false;
            if (ImGui::BeginCombo("##v", options[current].c_str())) {
                for (int i = 0; i < static_cast<int>(options.size()); ++i)
                    if (ImGui::Selectable(options[i].c_str(), i == current)) {
                        *index = i;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            return changed ? 1 : 0;
        };
        a.assetField = [](const char* label, uint64_t* id, uint32_t kinds) -> int32_t {
            FieldScope f(label);
            return g_app->managedAssetField(id, kinds) ? 1 : 0;
        };
        a.entityField = [](const char* label, uint32_t* entity) -> int32_t {
            FieldScope f(label);
            return g_app->managedEntityField(entity) ? 1 : 0;
        };
        a.assetPreview = [](uint64_t id, float size) {
            beforeItem();
            g_app->managedAssetPreview(id, size * ImGui::GetStyle().FontScaleDpi);
        };
        a.progressBar = [](float fraction, const char* text) {
            beforeItem();
            ImGui::ProgressBar(fraction, ImVec2(g.toolbar || g.horizontal ? ImGui::GetFontSize() * 8 : -FLT_MIN, 0), text);
        };
        a.editWorld = []() -> void* { return g_app->managedEditWorld(); };
        a.viewedWorld = []() -> void* { return g_app->managedViewedWorld(); };
        a.isPlaying = []() -> int32_t { return g_app->managedIsPlaying() ? 1 : 0; };
        a.selection = [](uint32_t* out, uint32_t capacity) -> uint32_t {
            const std::vector<EntityId> list = g_app->managedSelection();
            for (uint32_t i = 0; out && i < capacity && i < list.size(); ++i) out[i] = list[i];
            return static_cast<uint32_t>(list.size());
        };
        a.select = [](const uint32_t* entities, uint32_t count) { g_app->managedSelect(std::vector<EntityId>(entities, entities + count)); };
        a.markSceneChanged = [] { g_app->managedMarkChanged(); };
        a.createEntity = [](const char* name) -> uint32_t { return g_app->managedCreateEntity(name); };
        a.assetPath = [](uint64_t id) -> const char* {
            g_text = g_app->managedAssetPath(id);
            return g_text.c_str();
        };
        a.assetByPath = [](const char* path) -> uint64_t { return g_app->managedAssetByPath(path ? path : ""); };
        a.selectedAsset = []() -> const char* {
            g_text = g_app->managedSelectedAsset();
            return g_text.c_str();
        };
        a.projectFolder = []() -> const char* {
            g_text = g_app->managedProjectFolder();
            return g_text.c_str();
        };
        a.focusWindow = [](const char* id) { g_app->focusWindow(id ? id : ""); };
        a.undoWindow = [](int32_t mode) {
            switch (mode) {
                case 1: undoService().bindShared("scene"); break;
                case 2: undoService().bindNone(); break;
                case 3: undoService().bind(g_app->managedUndo(g.window)); break;
                default: break;  // not said: the Debug warning tells the window's author
            }
        };
        a.undoIgnore = [](int32_t push) { push ? undoService().pushIgnore() : undoService().popIgnore(); };
        a.undoChanged = [](const char* stepName) { g_app->managedUndo(g.window).changed(stepName ? stepName : ""); };
        a.listAssets = [](uint32_t kinds, uint64_t* out, uint32_t capacity) -> uint32_t {
            const std::vector<AssetId> ids = g_app->managedListAssets(kinds);
            for (uint32_t i = 0; out && i < capacity && i < ids.size(); ++i) out[i] = ids[i];
            return static_cast<uint32_t>(ids.size());
        };
        a.writeAsset = [](const char* path, const char* content, const char** error) -> uint64_t {
            g_text.clear();
            const uint64_t id = g_app->managedWriteAsset(path ? path : "", content ? content : "", g_text);
            if (error) *error = g_text.c_str();
            return id;
        };
        a.deleteAsset = [](const char* path, const char** error) -> int32_t {
            g_text.clear();
            const bool ok = g_app->managedDeleteAsset(path ? path : "", g_text);
            if (error) *error = g_text.c_str();
            return ok ? 1 : 0;
        };
        a.moveAsset = [](const char* path, const char* to, const char** error) -> int32_t {
            g_text.clear();
            const bool ok = g_app->managedMoveAsset(path ? path : "", to ? to : "", g_text);
            if (error) *error = g_text.c_str();
            return ok ? 1 : 0;
        };
        a.refreshAssets = [] { g_app->refreshAssets(); };
        a.openAsset = [](const char* path) -> int32_t { return g_app->managedOpenAsset(path ? path : "", false) ? 1 : 0; };
        a.selectAsset = [](const char* path) -> int32_t { return g_app->managedOpenAsset(path ? path : "", true) ? 1 : 0; };
        return a;
    }();
    return api;
}

}  // namespace

// ============================================================================ setup

void EditorApp::initManagedEditor() {
    g_app = this;
#ifdef ME_WITH_DOTNET
    ManagedModule::setEditorApi(&guiApi());
#endif
}

void EditorApp::refreshManagedEditor() {
    managedMenus_.clear();
    managedToolbars_.clear();
    managedInspectors_.clear();
    managedSettingsPages_.clear();
    managedFieldHints_ = json::object();
#ifdef ME_WITH_DOTNET
    if (!managedModule_ || !managedModule_->exports().editorCall) return;
    const json answer = json::parse(managedModule_->packageRequest("me.editor.ui", R"({"op":"list"})"), nullptr, false);
    if (answer.is_discarded() || !answer.value("ok", false)) return;
    for (const json& m : answer.value("menus", json::array()))
        managedMenus_.push_back({m.value("path", ""), m.value("window", false), m.value("editModeOnly", false)});
    for (const json& t : answer.value("toolbars", json::array()))
        if (t.is_string()) managedToolbars_.insert(t.get<std::string>());
    for (const json& i : answer.value("inspectors", json::array()))
        if (i.is_string()) managedInspectors_.insert(i.get<std::string>());
    if (answer.contains("fields") && answer["fields"].is_object()) managedFieldHints_ = answer["fields"];
    // pages of Project Settings: never one of the engine's sections (they have their own pages)
    const json known = ProjectSettings().toJson();
    for (const json& p : answer.value("pages", json::array())) {
        ProjectSettingsPanel::ManagedPage page{p.value("name", ""), p.value("section", ""), p.value("package", "")};
        if (page.name.empty() || page.section.empty()) continue;
        if (known.contains(page.section) || page.section == "Packages") {
            logError("{}: the section {} belongs to the engine: give the page a section of its own ([ProjectSettingsPage(..., Section = \"...\")])",
                     p.value("type", page.name), page.section);
            continue;
        }
        managedSettingsPages_.push_back(std::move(page));
    }
    // windows open when the editor was last closed (per project)
    if (!managedWindowsRestored_) {
        managedWindowsRestored_ = true;
        const json saved = settings_.modules.value("csharpWindows", json::object()).value(pathToUtf8(project_.root), json::array());
        if (!saved.empty()) managedModule_->packageRequest("me.editor.ui", json{{"op", "restore"}, {"windows", saved}}.dump());
    }
#endif
}

void EditorApp::saveManagedWindows() {
#ifdef ME_WITH_DOTNET
    if (!managedModule_ || !projectOpen_) return;
    const json answer = json::parse(managedModule_->packageRequest("me.editor.ui", R"({"op":"list"})"), nullptr, false);
    if (answer.is_discarded() || !answer.value("ok", false)) return;
    json& all = settings_.modules["csharpWindows"];
    if (!all.is_object()) all = json::object();
    all[pathToUtf8(project_.root)] = answer.value("windows", json::array());
    saveSettings();
#endif
}

int32_t EditorApp::editorCall(int32_t op, int64_t a, int64_t b, const char* text) {
#ifdef ME_WITH_DOTNET
    if (!managedModule_ || !managedModule_->exports().editorCall) return 0;
    return managedModule_->exports().editorCall(op, a, b, text);
#else
    return 0;
#endif
}

// ============================================================================ menus, windows, toolbars

void EditorApp::drawManagedMenuItems(const char* menu) {
    const std::string prefix = std::string(menu) + "/";
    bool any = false;
    for (const ManagedMenuItem& item : managedMenus_) {
        if (item.path.rfind(prefix, 0) != 0) continue;
        if (!any && std::strcmp(menu, "Entity") != 0) ImGui::Separator();
        any = true;
        // "Tools/Level/Waves" -> submenu Level, item Waves
        std::vector<std::string> parts;
        for (size_t start = prefix.size(), end; start <= item.path.size(); start = end + 1) {
            end = item.path.find('/', start);
            if (end == std::string::npos) end = item.path.size();
            parts.push_back(item.path.substr(start, end - start));
        }
        int opened = 0;
        bool visible = true;
        for (size_t i = 0; i + 1 < parts.size(); ++i) {
            if (!ImGui::BeginMenu(parts[i].c_str())) {
                visible = false;
                break;
            }
            ++opened;
        }
        if (visible && ImGui::MenuItem(parts.back().c_str(), nullptr, false, !(item.editModeOnly && play_.running()))) {
            const std::string path = item.path;
            editorCall(kRunMenu, 0, 0, path.c_str());
            if (!item.window) commitToolChange();  // what the item did to the scene: one undo step
        }
        for (int i = 0; i < opened; ++i) ImGui::EndMenu();
    }
}

void EditorApp::runManagedMenuItem(const std::string& path) {
    auto it = std::find_if(managedMenus_.begin(), managedMenus_.end(), [&](const ManagedMenuItem& m) { return m.path == path; });
    editorCall(kRunMenu, 0, 0, path.c_str());
    if (it != managedMenus_.end() && !it->window) commitToolChange();  // what the item did to the scene: one undo step
}

std::vector<std::string> EditorApp::managedTopMenus() const {
    static const char* kBuiltin[] = {"File", "Edit", "Assets", "Entity", "Component", "Window", "Tools", "Help"};
    std::vector<std::string> out;
    for (const ManagedMenuItem& item : managedMenus_) {
        const std::string top = item.path.substr(0, item.path.find('/'));
        if (top.empty() || std::find(std::begin(kBuiltin), std::end(kBuiltin), top) != std::end(kBuiltin)) continue;
        if (std::find(out.begin(), out.end(), top) == out.end()) out.push_back(top);
    }
    return out;
}

void EditorApp::drawManagedWindows() {
    if (!editorCallReady()) return;
    resetState(false);
    editorCall(kDrawWindows, 0, 0, "");
    g.windowRecovery.clear();
}

bool EditorApp::editorCallReady() const {
#ifdef ME_WITH_DOTNET
    return managedModule_ && managedModule_->exports().editorCall;
#else
    return false;
#endif
}

void EditorApp::drawManagedToolbarItems(const char* toolbar) {
    if (!managedToolbars_.count(toolbar)) return;
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    resetState(true);
    const int32_t ok = editorCall(kDrawToolbar, 0, 0, toolbar);
    closeGrid();
    if (!ok) ImGui::ErrorRecoveryTryToRecoverState(&state);
    resetState(false);
}

bool EditorApp::drawManagedInspector(World& world, EntityId e, const ComponentDesc& desc, bool& replaced) {
    replaced = false;
    if (!managedInspectors_.count(desc.name)) return false;
    auto* data = static_cast<uint8_t*>(world.get(desc.id, e));
    if (!data) return false;
    const std::vector<uint8_t> before(data, data + desc.size);
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    resetState(false);
    ImGui::PushID("cs");
    const int32_t result = editorCall(kDrawInspector, reinterpret_cast<int64_t>(&world), static_cast<int64_t>(e), desc.name.c_str());
    closeGrid();
    ImGui::PopID();
    if (result & 4) ImGui::ErrorRecoveryTryToRecoverState(&state);
    replaced = (result & 2) != 0;
    data = static_cast<uint8_t*>(world.get(desc.id, e));
    return data && std::memcmp(before.data(), data, desc.size) != 0;  // the C# code changed the component
}

bool EditorApp::drawManagedSettingsPage(const std::string& page, ProjectSettings& settings) {
#ifdef ME_WITH_DOTNET
    auto it = std::find_if(managedSettingsPages_.begin(), managedSettingsPages_.end(), [&](const ProjectSettingsPanel::ManagedPage& p) { return p.name == page; });
    if (it == managedSettingsPages_.end() || !editorCallReady()) return false;
    const std::string section = it->section;
    const json* current = settings.findSection(section);
    const std::string request = json{{"page", page}, {"settings", current && current->is_object() ? *current : json::object()}}.dump();
    ImGuiErrorRecoveryState state;
    ImGui::ErrorRecoveryStoreState(&state);
    resetState(false);
    g.package = it->package;
    ImGui::PushID("cs-settings");
    const int32_t result = editorCall(kDrawSettingsPage, 0, 0, request.c_str());
    closeGrid();
    g.package.clear();
    ImGui::PopID();
    if (result & 4) ImGui::ErrorRecoveryTryToRecoverState(&state);
    if (!(result & 2)) return false;
    const json answer = json::parse(managedModule_->packageRequest("me.editor.ui", json{{"op", "page.settings"}, {"page", page}}.dump()), nullptr, false);
    if (answer.is_discarded() || !answer.value("ok", false) || !answer.contains("settings") || !answer["settings"].is_object()) return false;
    settings.section(section) = answer["settings"];  // as a whole: keys the page removed go too
    return true;
#else
    (void)page;
    (void)settings;
    return false;
#endif
}

void EditorApp::applyManagedFieldHints(const ComponentDesc& desc, const FieldDesc& field, FieldWidget& widget) const {
    auto c = managedFieldHints_.find(desc.name);
    if (c == managedFieldHints_.end() || !c->is_object()) return;
    auto it = c->find(field.name);
    if (it == c->end() || !it->is_object()) return;
    const json& h = *it;
    if (h.value("hidden", false)) {
        widget.kind = FieldWidget::Kind::Hidden;
        return;
    }
    if (h.contains("min") && h.contains("max")) {
        widget.min = h.value("min", 0.0f);
        widget.max = h.value("max", 0.0f);
        if (h.value("slider", true)) widget.kind = FieldWidget::Kind::Slider;
    }
    if (h.value("color", false)) widget.kind = FieldWidget::Kind::Color;
    if (h.value("degrees", false)) widget.kind = FieldWidget::Kind::Degrees;
    widget.tooltipText = h.value("tooltip", std::string());
    widget.header = h.value("header", std::string());
    widget.label = h.value("label", std::string());
    widget.readOnly = h.value("readOnly", false);
    widget.assetTypes = h.value("assetTypes", 0u);
}

// ============================================================================ what C# reaches

bool EditorApp::managedAssetField(uint64_t* id, uint32_t kinds) { return assetPicker_.field("##asset", *id, kinds); }

bool EditorApp::managedEntityField(uint32_t* entity) {
    World* world = play_.running() ? viewedWorld() : &edit_.world();
    if (!world) return false;
    bool changed = false;
    const std::string shown = *entity == kInvalidEntity ? std::string(tr("None")) : world->alive(*entity) ? entityDisplayName(*world, *entity)
                                                                                                          : trf("Missing (#{})", *entity);
    if (ui::button((shown + "##entity").c_str(), ui::Icon::None, nullptr, false, ImGui::CalcItemWidth())) {
        assetFilter_.clear();
        ImGui::OpenPopup("entities");
    }
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ENTITY")) {
            std::memcpy(entity, p->Data, sizeof(uint32_t));
            changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("entities")) {
        char buf[64];
        std::strncpy(buf, assetFilter_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::InputTextWithHint("##search", tr("search"), buf, sizeof(buf))) assetFilter_ = buf;
        const std::string filter = toLowerCase(assetFilter_);
        if (ImGui::Selectable(tr("None"), *entity == kInvalidEntity)) {
            *entity = kInvalidEntity;
            changed = true;
        }
        ImGui::BeginChild("list", ImVec2(ImGui::GetFontSize() * 18, ImGui::GetFontSize() * 14));
        world->forEachEntity([&](EntityId e) {
            const std::string name = entityDisplayName(*world, e);
            if (!filter.empty() && toLowerCase(name).find(filter) == std::string::npos) return;
            if (ImGui::Selectable((name + "##" + std::to_string(e)).c_str(), e == *entity)) {
                *entity = e;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
        });
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    return changed;
}

void EditorApp::managedAssetPreview(uint64_t id, float size) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(size, size));
    assetPicker_.drawPicture(assets_.find(id), at, ImVec2(at.x + size, at.y + size), ui::rounding(ui::Shape::Card));
    if (const AssetInfo* info = assets_.find(id); info && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", info->relative.c_str());
}

void* EditorApp::managedEditWorld() { return play_.running() ? nullptr : &edit_.world(); }
void* EditorApp::managedViewedWorld() { return viewedWorld(); }
bool EditorApp::managedIsPlaying() const { return play_.running(); }

std::vector<EntityId> EditorApp::managedSelection() {
    std::vector<EntityId> list = play_.running() ? (selection_.primary() != kInvalidEntity ? std::vector<EntityId>{selection_.primary()} : std::vector<EntityId>{}) : selectedEntities();
    // the inspector's one last
    auto it = std::find(list.begin(), list.end(), selection_.primary());
    if (it != list.end()) std::rotate(it, it + 1, list.end());
    return list;
}

void EditorApp::managedSelect(const std::vector<EntityId>& entities) {
    selection_.selectAll(entities);
}

void EditorApp::managedMarkChanged() {
    if (!play_.running()) edit_.markChanged();
}

uint32_t EditorApp::managedCreateEntity(const char* name) { return createEntity(name && *name ? name : "Entity"); }

std::string EditorApp::managedAssetPath(uint64_t id) const {
    const AssetInfo* info = assets_.find(id);
    return info ? info->relative : std::string();
}

uint64_t EditorApp::managedAssetByPath(const std::string& relative) const {
    const AssetInfo* info = assets_.findByPath((project_.root / pathFromUtf8(relative)).lexically_normal());
    return info ? info->id : 0;
}

std::string EditorApp::managedSelectedAsset() const {
    if (!selection_.hasFile()) return {};
    return pathToUtf8(selection_.file().lexically_relative(project_.root).generic_u8string());
}

std::string EditorApp::managedProjectFolder() const { return pathToUtf8(project_.root); }

std::vector<AssetId> EditorApp::managedListAssets(uint32_t kinds) const {
    std::vector<AssetId> ids;
    for (const AssetInfo* info : assets_.all())
        if (assetTypeAllowed(kinds, info->type)) ids.push_back(info->id);
    return ids;
}

// A file or folder of the project's content from a path relative to the project: inside Assets/ or Audio/, never a
// .meta file. Empty with `error` set otherwise.
fs::path EditorApp::managedContentPath(const std::string& relative, std::string& error) const {
    if (!projectOpen_) {
        error = "no project is open";
        return {};
    }
    fs::path p = (project_.root / pathFromUtf8(relative)).lexically_normal();
    if (!p.empty() && !p.has_filename()) p = p.parent_path();  // "Assets/Data/" -> "Assets/Data"
    if (relative.empty() || !inContent(p)) {
        error = "'" + relative + "' is not inside Assets/ or Audio/";
        return {};
    }
    if (p.extension() == ".meta") {
        error = ".meta files belong to the editor (they hold asset ids)";
        return {};
    }
    return p;
}

uint64_t EditorApp::managedWriteAsset(const std::string& relative, const std::string& content, std::string& error) {
    const fs::path p = managedContentPath(relative, error);
    if (p.empty()) return 0;
    std::error_code ec;
    if (fs::is_directory(p, ec)) {
        error = "'" + relative + "' is a folder";
        return 0;
    }
    fs::path suggested;
    const std::string problem = layoutProblem(project_, p, p.extension() == ".cs" ? &content : nullptr, &suggested);
    if (!problem.empty()) {
        error = problem;
        return 0;
    }
    const bool existed = fs::exists(p, ec);
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (out) out.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!out) {
            error = "cannot write '" + relative + "'";
            return 0;
        }
    }
    // a new file is an undo step of the Project window; later writes belong to the window that edits the file
    if (!existed) recordFileCreated(p);
    AssetId id = 0;
    if (const AssetInfo* info = existed ? assets_.findByPath(p) : nullptr) id = info->id;
    if (!id) {
        id = assets_.ensure(p);
        invalidateFolderListings();  // the Project window shows the new file
    }
    if (id) assetChanged(id);
    return id;
}

bool EditorApp::managedDeleteAsset(const std::string& relative, std::string& error) {
    const fs::path p = managedContentPath(relative, error);
    if (p.empty()) return false;
    std::error_code ec;
    if (!fs::exists(p, ec)) {
        error = "'" + relative + "' does not exist";
        return false;
    }
    if (play_.running() && p == edit_.file()) {
        error = "the open scene cannot be deleted while play mode runs";
        return false;
    }
    deletePath(p);
    if (fs::exists(p, ec)) {
        error = "'" + relative + "' could not be deleted (see the Console)";
        return false;
    }
    return true;
}

bool EditorApp::managedMoveAsset(const std::string& relative, const std::string& to, std::string& error) {
    const fs::path from = managedContentPath(relative, error);
    if (from.empty()) return false;
    fs::path target = managedContentPath(to, error);
    if (target.empty()) return false;
    std::error_code ec;
    if (!fs::exists(from, ec)) {
        error = "'" + relative + "' does not exist";
        return false;
    }
    if (fs::is_directory(target, ec)) target /= from.filename();
    if (target == from) return true;
    if (fs::exists(target, ec)) {
        error = "'" + to + "' already exists";
        return false;
    }
    const bool dir = fs::is_directory(from, ec);
    if (!dir && target.extension() != from.extension()) {
        error = "a move keeps the extension (" + pathToUtf8(from.extension()) + ")";
        return false;
    }
    fs::create_directories(target.parent_path(), ec);
    fs::path at = from;
    if (target.parent_path() != from.parent_path()) {
        if (!movePath(from, target.parent_path())) {
            error = "the move failed (see the Console)";
            return false;
        }
        at = target.parent_path() / from.filename();
    }
    if (at.filename() != target.filename() && !renamePath(at, pathToUtf8(dir ? target.filename() : target.stem()))) {
        error = "the rename failed (see the Console)";
        return false;
    }
    return true;
}

bool EditorApp::managedOpenAsset(const std::string& relative, bool selectOnly) {
    std::string error;
    const fs::path p = managedContentPath(relative, error);
    std::error_code ec;
    if (p.empty() || !fs::exists(p, ec)) return false;
    if (selectOnly) {
        const bool dir = fs::is_directory(p, ec);
        content_.showFolder(dir ? p : p.parent_path());
        if (!dir) selectAsset(p);
        focusWindow("Content");
    } else {
        openPath(p);
    }
    return true;
}

}  // namespace me::editor
