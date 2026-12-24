#include "UiBuilder.h"
#include "me/ui/UiMask.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <imgui_internal.h>

#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/netcode/NetComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/ui/UiComponents.h"
#include "me/ui/UiLocalization.h"
#include "me/ui/UiSystem.h"
#include "me/ui/UiRender.h"
#include "me/world/World.h"

namespace me::editor {

namespace fs = std::filesystem;
using namespace me::ui;
using ojson = nlohmann::ordered_json;

namespace {

struct Resolution {
    const char* name;
    float w, h;
};
constexpr Resolution kResolutions[] = {
    {"1920 x 1080 (Full HD)", 1920, 1080}, {"1280 x 720 (HD)", 1280, 720},     {"2560 x 1440 (QHD)", 2560, 1440},
    {"3840 x 2160 (4K)", 3840, 2160},      {"2560 x 1080 (21:9)", 2560, 1080}, {"1440 x 1080 (4:3)", 1440, 1080},
    {"1280 x 800 (16:10)", 1280, 800},     {"2340 x 1080 (phone)", 2340, 1080}, {"1080 x 1920 (portrait)", 1080, 1920},
};

ImVec2 operator+(ImVec2 a, ImVec2 b) { return {a.x + b.x, a.y + b.y}; }
ImVec2 operator-(ImVec2 a, ImVec2 b) { return {a.x - b.x, a.y - b.y}; }

ImU32 typeColor(ElementType t) {
    switch (t) {
        case ElementType::Text: return ui::color(ui::Role::Text);
        case ElementType::Image: return ui::hueColor(ui::Hue::Green);
        case ElementType::Button:
        case ElementType::Toggle:
        case ElementType::Slider:
        case ElementType::Joystick:
        case ElementType::InputField:
        case ElementType::Dropdown: return ui::hueColor(ui::Hue::Sky);
        case ElementType::ProgressBar: return ui::hueColor(ui::Hue::Orange);
        case ElementType::ScrollView:
        case ElementType::ListView: return ui::hueColor(ui::Hue::Violet);
        case ElementType::Template: return ui::hueColor(ui::Hue::Cyan);
        case ElementType::Chart: return ui::hueColor(ui::Hue::Pink);
        default: return ui::hueColor(ui::Hue::Gray);
    }
}

const char* typeLetter(ElementType t) {
    switch (t) {
        case ElementType::Panel: return "P";
        case ElementType::Text: return "T";
        case ElementType::Image: return "I";
        case ElementType::Button: return "B";
        case ElementType::Toggle: return "C";
        case ElementType::Slider: return "S";
        case ElementType::ProgressBar: return "%";
        case ElementType::InputField: return "F";
        case ElementType::ScrollView: return "V";
        case ElementType::Dropdown: return "D";
        case ElementType::Template: return "@";
        case ElementType::Spacer: return "_";
        case ElementType::Chart: return "~";
        case ElementType::ListView: return "L";
        case ElementType::Joystick: return "O";
        default: return "?";
    }
}

bool canHaveChildren(ElementType t) {
    return t == ElementType::Panel || t == ElementType::ScrollView || t == ElementType::Button || t == ElementType::Template || t == ElementType::ListView;
}

void collectNames(const ElementDesc& e, std::vector<std::string>& out) {
    if (!e.name.empty()) out.push_back(e.name);
    for (const ElementDesc& c : e.children) collectNames(c, out);
}

}  // namespace

// The preview of a style sheet uses the sheet being edited, not the saved file.
struct UiBuilder::SheetResources final : UiResources {
    UiResources* base = nullptr;
    AssetId id = 0;
    std::shared_ptr<StyleSheetDesc> sheet;
    Vec2 measureText(AssetId f, float s, std::string_view t, float w) override { return base->measureText(f, s, t, w); }
    void wrapLines(AssetId f, float s, std::string_view t, float w, std::vector<std::string_view>& out) override { base->wrapLines(f, s, t, w, out); }
    float lineHeight(AssetId f, float s) override { return base->lineHeight(f, s); }
    bool imageSize(AssetId i, Vec2& out) override { return base->imageSize(i, out); }
    std::shared_ptr<const DocumentDesc> document(AssetId d) override { return base->document(d); }
    std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId s) override { return s == id ? sheet : base->styleSheet(s); }
};

UiBuilder::UiBuilder(EditorContext& context)
    : context_(context), resources_(std::make_unique<WorldResources>()), sheetResources_(std::make_unique<SheetResources>()) {
    resources_->fonts = &ImGuiResources::instance();
    sheetResources_->base = resources_.get();
    document_.bind({.snapshot = [this] { return nlohmann::json(snapshot()); },
                    .restore =
                        [this](const nlohmann::json& j) {
                            if (j.is_string()) restore(j.get<std::string>());
                        },
                    .save = [this](std::string* error) { return write(error); }});
    document_.recoverable("UiBuilder", [this] { return file_; });
}

UiBuilder::~UiBuilder() = default;

// ============================================================================ files

void UiBuilder::open(const fs::path& file) {
    if (file == file_ && mode_ != Mode::None) return;
    document_.guard([this, file] { load(file); });  // unsaved changes of the file shown: asked about first
}

void UiBuilder::load(const fs::path& file) {
    std::string error;
    loadWarnings_.clear();
    const AssetType type = AssetDatabase::typeFromExtension(file);
    if (type == AssetType::UiStyleSheet) {
        StyleSheetDesc s;
        if (!readStyleSheet(file, s, &error)) {
            logError("{}", error);
            return;
        }
        sheet_ = std::move(s);
        mode_ = Mode::StyleSheet;
        sheetClass_ = sheet_.classes.empty() ? -1 : 0;
    } else {
        DocumentDesc d;
        if (!readDocument(file, d, &error, &loadWarnings_)) {
            logError("{}", error);
            return;
        }
        doc_ = std::move(d);
        mode_ = Mode::Document;
        selection_.clear();
        documentTab_ = false;
    }
    file_ = file;
    asset_ = context_.assets().ensure(file);
    std::error_code ec;
    fileTime_ = fs::last_write_time(file, ec);
    document_.opened();
    markChanged();
}

bool UiBuilder::save() { return mode_ != Mode::None && !file_.empty() && document_.save(); }

bool UiBuilder::write(std::string* error) {
    if (mode_ == Mode::None || file_.empty()) return false;
    const bool ok = mode_ == Mode::Document ? writeDocument(file_, doc_, error) : writeStyleSheet(file_, sheet_, error);
    if (!ok) return false;
    std::error_code ec;
    fileTime_ = fs::last_write_time(file_, ec);
    UiAssets::instance().invalidate(asset_);  // everything showing it (also play mode) reloads
    return true;
}

void UiBuilder::onFilesChanged() {
    if (mode_ == Mode::None || file_.empty()) return;
    std::error_code ec;
    if (!fs::exists(file_, ec)) {
        mode_ = Mode::None;  // deleted or moved
        file_.clear();
        return;
    }
    const auto t = fs::last_write_time(file_, ec);
    if (!ec && t != fileTime_ && !document_.dirty()) load(file_);  // changed outside (git, a text editor, an AI tool)
}

std::string UiBuilder::snapshot() const { return mode_ == Mode::StyleSheet ? toJson(sheet_).dump() : toJson(doc_).dump(); }

void UiBuilder::restore(const std::string& text) {
    const ojson j = ojson::parse(text, nullptr, false);
    if (j.is_discarded()) return;
    if (mode_ == Mode::StyleSheet) fromJson(j, sheet_);
    else fromJson(j, doc_);
    if (!element(selection_)) selection_.clear();
    markChanged();
}

void UiBuilder::commitIfChanged() {
    // one undo step per finished edit (a drag, a field), not per frame of it
    if (ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left) || dragging_) return;
    // (the builder's edits are found by comparing the file's text, not reported one by one)
    document_.changed();
    document_.undoStack().commit();
}

void UiBuilder::undo() { document_.undo(); }

void UiBuilder::redo() { document_.redo(); }

// ============================================================================ elements

ElementDesc* UiBuilder::element(const std::vector<int>& path) {
    ElementDesc* e = &doc_.root;
    for (int i : path) {
        if (i < 0 || i >= static_cast<int>(e->children.size())) return nullptr;
        e = &e->children[static_cast<size_t>(i)];
    }
    return e;
}

std::string UiBuilder::uniqueName(const std::string& base) const {
    std::vector<std::string> names;
    collectNames(doc_.root, names);
    if (std::find(names.begin(), names.end(), base) == names.end()) return base;
    for (int i = 2;; ++i) {
        std::string n = base + std::to_string(i);
        if (std::find(names.begin(), names.end(), n) == names.end()) return n;
    }
}

std::vector<int> UiBuilder::addElement(const std::vector<int>& parentPath, ElementType type) {
    ElementDesc* parent = element(parentPath);
    if (!parent) return selection_;
    ElementDesc e = ElementDesc::make(type, uniqueName(elementTypeName(type)));
    if (parent->layout.container != Container::None) {
        // inside a row / column the flow places it: no anchors needed
        e.layout.anchorMin = e.layout.anchorMax = {0.5f, 0.5f};
    }
    parent->children.push_back(std::move(e));
    std::vector<int> path = parentPath;
    path.push_back(static_cast<int>(parent->children.size()) - 1);
    markChanged();
    return path;
}

void UiBuilder::deleteSelected() {
    if (selection_.empty()) return;  // the root stays
    std::vector<int> parentPath(selection_.begin(), selection_.end() - 1);
    ElementDesc* parent = element(parentPath);
    if (!parent) return;
    const int i = selection_.back();
    if (i < 0 || i >= static_cast<int>(parent->children.size())) return;
    parent->children.erase(parent->children.begin() + i);
    selection_ = parentPath;
    markChanged();
}

void UiBuilder::duplicateSelected() {
    if (selection_.empty()) return;
    std::vector<int> parentPath(selection_.begin(), selection_.end() - 1);
    ElementDesc* parent = element(parentPath);
    ElementDesc* e = element(selection_);
    if (!parent || !e) return;
    ElementDesc copy = *e;
    // the copy and everything in it get new names (names are how code finds elements)
    std::vector<ElementDesc*> stack{&copy};
    std::vector<std::string> taken;
    collectNames(doc_.root, taken);
    while (!stack.empty()) {
        ElementDesc* x = stack.back();
        stack.pop_back();
        if (!x->name.empty()) {
            std::string base = x->name;
            while (!base.empty() && std::isdigit(static_cast<unsigned char>(base.back()))) base.pop_back();
            if (base.empty()) base = elementTypeName(x->type);
            std::string n = base;
            for (int k = 2; std::find(taken.begin(), taken.end(), n) != taken.end(); ++k) n = base + std::to_string(k);
            x->name = n;
            taken.push_back(n);
        }
        for (ElementDesc& c : x->children) stack.push_back(&c);
    }
    if (parent->layout.container == Container::None) {
        copy.layout.position.x += 20.0f;
        copy.layout.position.y += 20.0f;
    }
    const int at = selection_.back() + 1;
    parent->children.insert(parent->children.begin() + at, std::move(copy));
    selection_.back() = at;
    markChanged();
}

void UiBuilder::moveElement(const std::vector<int>& from, const std::vector<int>& toParent, int index) {
    if (from.empty()) return;
    // not into itself
    if (toParent.size() >= from.size() && std::equal(from.begin(), from.end(), toParent.begin())) return;
    std::vector<int> fromParent(from.begin(), from.end() - 1);
    ElementDesc* src = element(fromParent);
    if (!src || from.back() >= static_cast<int>(src->children.size())) return;
    ElementDesc moved = std::move(src->children[static_cast<size_t>(from.back())]);
    src->children.erase(src->children.begin() + from.back());
    // the target's path may have shifted when the source was before it in the same parent
    std::vector<int> target = toParent;
    if (target.size() >= fromParent.size() + 1 && std::equal(fromParent.begin(), fromParent.end(), target.begin()) &&
        target[fromParent.size()] > from.back())
        --target[fromParent.size()];
    if (toParent == fromParent && index > from.back()) --index;
    ElementDesc* dst = element(target);
    if (!dst) {
        src->children.insert(src->children.begin() + from.back(), std::move(moved));  // put it back
        return;
    }
    index = std::clamp(index, 0, static_cast<int>(dst->children.size()));
    dst->children.insert(dst->children.begin() + index, std::move(moved));
    selection_ = target;
    selection_.push_back(index);
    markChanged();
}

void UiBuilder::wrapSelected() {
    ElementDesc* e = element(selection_);
    if (!e || selection_.empty()) return;
    ElementDesc wrapper = ElementDesc::make(ElementType::Panel, uniqueName("Group"));
    wrapper.style = {};
    wrapper.layout = e->layout;
    wrapper.layout.container = Container::Column;
    wrapper.layout.padding = {};
    ElementDesc inner = std::move(*e);
    inner.layout.anchorMin = inner.layout.anchorMax = inner.layout.pivot = {0.5f, 0.5f};
    inner.layout.position = {};
    wrapper.children.push_back(std::move(inner));
    *e = std::move(wrapper);
    markChanged();
}

void UiBuilder::createSceneEntity() {
    if (mode_ != Mode::Document || !asset_) return;
    World& world = context_.editWorld();
    const ComponentId docId = world.registry().idOf(kUiDocumentName);
    const ComponentId clientOnly = world.registry().idOf(kClientOnlyName);
    if (docId == kInvalidComponent) return;
    const EntityId e = context_.createEntity(pathToUtf8(file_.stem()).c_str());
    if (e == kInvalidEntity) return;
    if (clientOnly != kInvalidComponent) world.add(clientOnly, e);
    auto* c = static_cast<UiDocument*>(world.add(docId, e));
    *c = UiDocument{};
    c->document = asset_;
    context_.markSceneChanged();
    context_.selectEntity(e);
}

// ============================================================================ preview

void UiBuilder::rebuildPreview() {
    if (previewVersion_ == editVersion_) return;
    previewVersion_ = editVersion_;
    if (mode_ == Mode::StyleSheet) {
        // sample controls styled by the selected class
        auto sample = std::make_shared<DocumentDesc>(DocumentDesc::make());
        sample->styleSheets = {asset_};
        sample->scaler.mode = ScalerDesc::Mode::ConstantSize;
        ElementDesc& root = sample->root;
        root.layout.container = Container::Column;
        root.layout.padding = {32, 32, 32, 32};
        root.layout.gap = 16;
        root.layout.align = Align::Start;
        const std::string cls = sheetClass_ >= 0 && sheetClass_ < static_cast<int>(sheet_.classes.size())
                                    ? sheet_.classes[static_cast<size_t>(sheetClass_)].name
                                    : std::string();
        for (ElementType t : {ElementType::Text, ElementType::Button, ElementType::Toggle, ElementType::Slider, ElementType::ProgressBar,
                              ElementType::InputField, ElementType::Dropdown, ElementType::Panel}) {
            ElementDesc e = ElementDesc::make(t, elementTypeName(t));
            if (!cls.empty()) e.classes = {cls};
            if (t == ElementType::Text) e.text = "The quick brown fox / Zażółć gęślą jaźń";
            if (t == ElementType::Panel) e.layout.size = {320, 120};
            sample->root.children.push_back(std::move(e));
        }
        sheetResources_->id = asset_;
        sheetResources_->sheet = std::make_shared<StyleSheetDesc>(sheet_);
        preview_.load(sample, *sheetResources_);
    } else {
        preview_.load(std::make_shared<DocumentDesc>(doc_), *resources_);
    }
    preview_.setPreview(true);  // charts: sample values where game code would push them
    // which element each preview node shows (the insides of templates select the Template)
    nodePaths_.assign(preview_.nodeCount(), {});
    if (mode_ != Mode::Document || preview_.root() < 0) return;
    struct Item {
        int node;
        const ElementDesc* e;
        std::vector<int> path;
    };
    std::vector<Item> stack{{0, &doc_.root, {}}};
    while (!stack.empty()) {
        Item it = std::move(stack.back());
        stack.pop_back();
        nodePaths_[static_cast<size_t>(it.node)] = it.path;
        const auto& kids = preview_.node(it.node).children;
        const size_t offset = kids.size() > it.e->children.size() ? 1 : 0;  // a template's instance comes first
        if (offset) {
            std::vector<int> inside{kids[0]};
            while (!inside.empty()) {
                const int n = inside.back();
                inside.pop_back();
                nodePaths_[static_cast<size_t>(n)] = it.path;
                const auto& k = preview_.node(n).children;
                inside.insert(inside.end(), k.begin(), k.end());
            }
        }
        for (size_t c = 0; c < it.e->children.size() && c + offset < kids.size(); ++c) {
            std::vector<int> p = it.path;
            p.push_back(static_cast<int>(c));
            stack.push_back({kids[c + offset], &it.e->children[c], std::move(p)});
        }
    }
}

int UiBuilder::nodeFor(const std::vector<int>& path) const {
    for (size_t i = 0; i < nodePaths_.size(); ++i)
        if (nodePaths_[i] == path && preview_.isAlive(static_cast<int>(i))) return static_cast<int>(i);
    return -1;
}

bool UiBuilder::pathOfNode(int node, std::vector<int>& out) const {
    // a list's rows are made after loading: they stand for their list
    while (node >= 0 && static_cast<size_t>(node) >= nodePaths_.size() && preview_.isAlive(node)) node = preview_.node(node).parent;
    if (node < 0 || static_cast<size_t>(node) >= nodePaths_.size()) return false;
    out = nodePaths_[static_cast<size_t>(node)];
    return true;
}

int UiBuilder::pickNode(Vec2 p) const {
    // the deepest visible element under the point (whatever takes the pointer in the game)
    int best = -1;
    std::vector<int> stack;
    if (preview_.root() >= 0) stack.push_back(preview_.root());
    while (!stack.empty()) {
        const int i = stack.back();
        stack.pop_back();
        const auto& n = preview_.node(i);
        if (!n.alive || !n.visible) continue;
        const bool inside = n.rect.contains(p);
        if ((n.desc.layout.clip || n.desc.type == ElementType::ScrollView || n.desc.type == ElementType::ListView) && !inside) continue;
        if (inside) best = i;
        stack.insert(stack.end(), n.children.begin(), n.children.end());
    }
    return best;
}

// ============================================================================ window

void UiBuilder::draw(bool& visible) {
    ImGui::SetNextWindowSize(ImVec2(1300, 800), ImGuiCond_FirstUseEver);
    std::string title = windowTitle("UI Builder", "UiBuilder");
    if (mode_ != Mode::None) title = document_.title((std::string(tr("UI Builder")) + " - " + pathToUtf8(file_.filename())).c_str(), "UiBuilder");
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::Begin(title.c_str(), &visible, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (mode_ != Mode::None) document_.handleShortcuts();  // the file's undo stack for this window, Ctrl+S
    else editor::undoService().bindNone();  // no file open: picking one
    focused_ = open && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!open) {
        ImGui::End();
        document_.drawGuard();
        return;
    }
    render::SceneRenderer& renderer = context_.renderer();
    ImGuiResources::instance().setRenderer(&renderer);
    if (mode_ == Mode::None) {
        ui::emptyState(tr("No UI document open"),
                       tr("Double-click a .meui (UI document) or .meuss (style sheet) in the Project window, or create one: Assets > Create > UI Document."),
                       ui::Icon::Window);
        ImGui::End();
        return;
    }
    handleShortcuts();
    drawToolbar();
    rebuildPreview();
    const ImGuiTableFlags flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings;
    const float problemsH = (!preview_.problems().empty() || !loadWarnings_.empty()) ? ImGui::GetFrameHeightWithSpacing() * 2.5f : 0.0f;
    if (ImGui::BeginTable("##builder", 3, flags, ImVec2(0, ImGui::GetContentRegionAvail().y - problemsH))) {
        ImGui::TableSetupColumn("left", ImGuiTableColumnFlags_WidthFixed, 250.0f);
        ImGui::TableSetupColumn("canvas", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("right", ImGuiTableColumnFlags_WidthFixed, 380.0f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##left", ImVec2(0, 0), ImGuiChildFlags_None)) {
            if (mode_ == Mode::StyleSheet) drawStyleSheet();
            else drawHierarchy();
        }
        ImGui::EndChild();
        ImGui::TableNextColumn();
        if (ImGui::BeginChild("##canvas", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
            drawCanvas();
        ImGui::EndChild();
        ImGui::TableNextColumn();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 6));
        if (ImGui::BeginChild("##inspector", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding)) drawInspector();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::EndTable();
    }
    drawProblems();
    commitIfChanged();
    ImGui::End();
    document_.drawGuard();  // the question before unsaved changes are lost (another file is opened)
}

void UiBuilder::handleShortcuts() {
    if (!focused_ || ImGui::GetIO().WantTextInput) return;
    const bool ctrl = ImGui::GetIO().KeyCtrl, shift = ImGui::GetIO().KeyShift;
    // (Ctrl+S, Ctrl+Z / Ctrl+Y: the document's, AssetDocument::handleShortcuts)
    if (mode_ != Mode::Document || interactive_) return;
    // a key picked on the timeline has Delete to itself (timelineEditor), and the arrows do not move the element behind it
    if (documentTab_ && timeline_.key >= 0 && timeline_.drawnFrame >= ImGui::GetFrameCount() - 1) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) deleteSelected();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelected();
    // arrows nudge the selection (Shift: 10 units)
    ElementDesc* e = element(selection_);
    if (e && !selection_.empty()) {
        const float step = shift ? 10.0f : 1.0f;
        Vec2 d;
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) d.x -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) d.x += step;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) d.y -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) d.y += step;
        if (d.x != 0 || d.y != 0) {
            e->layout.position.x += d.x;
            e->layout.position.y += d.y;
            markChanged();
        }
    }
}

void UiBuilder::drawToolbar() {
    using ui::Icon;
    if (!ui::beginToolbar("##uiBuilderToolbar")) return;
    if (ui::toolbarButton("save", Icon::Check, tr("Save"), tr("Save the file (Ctrl+S): every view showing it reloads, also in play mode"))) save();
    ImGui::BeginDisabled(!document_.canUndo());
    if (ui::toolbarButton("undo", Icon::Up, nullptr, tr("Undo (Ctrl+Z)"))) undo();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!document_.canRedo());
    if (ui::toolbarButton("redo", Icon::Refresh, nullptr, tr("Redo (Ctrl+Y)"))) redo();
    ImGui::EndDisabled();
    ui::toolbarSeparator();
    const Vec2 res = resolution_ >= 0 ? Vec2{kResolutions[resolution_].w, kResolutions[resolution_].h} : customSize_;
    const std::string label = resolution_ >= 0 ? kResolutions[resolution_].name : std::to_string(static_cast<int>(res.x)) + " x " + std::to_string(static_cast<int>(res.y));
    if (ui::toolbarDropdown("resolution", Icon::Window, label.c_str(),
                            tr("The screen size of the preview. Drag the frame's bottom-right corner to try any size.")))
        ImGui::OpenPopup("resolutions");
    if (ImGui::BeginPopup("resolutions")) {
        for (int i = 0; i < static_cast<int>(std::size(kResolutions)); ++i)
            if (ImGui::Selectable(kResolutions[i].name, resolution_ == i)) resolution_ = i;
        ImGui::Separator();
        ImGui::TextUnformatted(tr("Custom"));
        int wh[2] = {static_cast<int>(customSize_.x), static_cast<int>(customSize_.y)};
        ImGui::SetNextItemWidth(160);
        if (ImGui::DragInt2("##custom", wh, 1.0f, 100, 8192)) {
            customSize_ = {static_cast<float>(wh[0]), static_cast<float>(wh[1])};
            resolution_ = -1;
        }
        ImGui::EndPopup();
    }
    if (ui::toolbarButton("fit", Icon::Expand, tr("Fit"), tr("Zoom to fit the view"))) {
        zoom_ = 0.0f;
        pan_ = {0, 0};
    }
    if (ui::toolbarButton("100", Icon::Search, "100%", tr("One screen pixel per pixel of the chosen resolution"))) zoom_ = 1.0f;
    ui::toolbarSeparator();
    if (mode_ == Mode::Document) {
        if (ui::toolbarToggle("preview", Icon::Play, tr("Try it"), interactive_,
                              tr("The preview takes clicks, typing and the mouse wheel like the game does (no events reach the game)")))
            interactive_ = !interactive_;
        if (ui::toolbarToggle("bounds", Icon::Grid, nullptr, showBounds_, tr("Show the outlines of every element"))) showBounds_ = !showBounds_;
        // the language "@key" texts show in (string tables in Assets/Localization)
        refreshLocalization();
        Localization& loc = Localization::instance();
        if (!loc.tables().empty()) {
            ImGui::SetNextItemWidth(120);
            const std::string current = loc.language();
            if (ImGui::BeginCombo("##language", current.c_str())) {
                for (const StringTable& t : loc.tables())
                    if (ImGui::Selectable((t.name.empty() ? t.code : t.name + " (" + t.code + ")").c_str(), t.code == current)) loc.setLanguage(t.code);
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The language of texts written as @key (the game picks the player's system language)"));
        }
        if (ui::toolbarButton("entity", Icon::Entity, tr("Add to scene"),
                              tr("Creates an entity with a UiDocument showing this document in the open scene (ClientOnly: every client shows it)")))
            createSceneEntity();
        if (ui::toolbarToggle("doc", Icon::Gear, tr("Document"), documentTab_, tr("Settings of the whole document: scaling, style sheets, tokens, classes")))
            documentTab_ = !documentTab_;
    }
    ui::endToolbar();
}

void UiBuilder::drawProblems() {
    if (preview_.problems().empty() && loadWarnings_.empty()) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 4));
    if (ImGui::BeginChild("##problems", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding)) {
        for (const std::string& w : loadWarnings_) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", w.c_str());
        for (const std::string& p : preview_.problems()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", p.c_str());
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// ============================================================================ hierarchy

void UiBuilder::drawAddMenu(const std::vector<int>& parentPath) {
    static const ElementType kTypes[] = {ElementType::Panel,      ElementType::Text,       ElementType::Image,    ElementType::Button,
                                         ElementType::Toggle,     ElementType::Slider,     ElementType::ProgressBar, ElementType::InputField,
                                         ElementType::ScrollView, ElementType::Dropdown,   ElementType::Template, ElementType::Spacer,
                                         ElementType::Chart,      ElementType::ListView,   ElementType::Joystick};
    for (ElementType t : kTypes) {
        ImGui::PushStyleColor(ImGuiCol_Text, typeColor(t));
        ImGui::TextUnformatted(typeLetter(t));
        ImGui::PopStyleColor();
        ImGui::SameLine(ImGui::GetFontSize() * 1.4f);
        if (ImGui::MenuItem(tr(elementTypeName(t)))) selection_ = addElement(parentPath, t);
    }
}

void UiBuilder::drawHierarchy() {
    ImGui::SetCursorPos(ImVec2(6, 4));
    std::vector<int> parent = selection_;
    if (ElementDesc* sel = element(selection_); sel && !canHaveChildren(sel->type) && !parent.empty()) parent.pop_back();
    if (ui::button(tr("Add"), ui::Icon::Plus, tr("A new element in the selected one (or next to it)"))) ImGui::OpenPopup("addElement");
    if (ImGui::BeginPopup("addElement")) {
        drawAddMenu(parent);
        ImGui::EndPopup();
    }
    ImGui::Separator();
    std::vector<int> path;
    ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, ImGui::GetFontSize() * 0.9f);
    drawHierarchyNode(doc_.root, path);
    ImGui::PopStyleVar();
    // drop on empty space: to the end of the root
    ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, std::max(40.0f, ImGui::GetContentRegionAvail().y)));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_UI_ELEMENT")) {
            std::vector<int> from(static_cast<size_t>(p->DataSize) / sizeof(int));
            std::memcpy(from.data(), p->Data, static_cast<size_t>(p->DataSize));
            moveElement(from, {}, static_cast<int>(doc_.root.children.size()));
        }
        ImGui::EndDragDropTarget();
    }
}

void UiBuilder::drawHierarchyNode(ElementDesc& e, std::vector<int>& path) {
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
    if (e.children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    if (path == selection_) flags |= ImGuiTreeNodeFlags_Selected;
    ImGui::PushID(static_cast<int>(path.size() * 1000 + (path.empty() ? 0 : path.back())));
    const std::string label = std::string(typeLetter(e.type)) + "  " + (e.name.empty() ? std::string(elementTypeName(e.type)) : e.name);
    ImGui::PushStyleColor(ImGuiCol_Text, e.visible ? typeColor(e.type) : ui::color(ui::Role::TextDim));
    const bool open = ImGui::TreeNodeEx("##node", flags, "%s", label.c_str());
    ImGui::PopStyleColor();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) || ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        selection_ = path;
        documentTab_ = false;
    }
    if (!path.empty() && ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("ME_UI_ELEMENT", path.data(), path.size() * sizeof(int));
        ImGui::TextUnformatted(label.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        // on the upper / lower quarter: before / after it; in the middle: into it
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_UI_ELEMENT")) {
            std::vector<int> from(static_cast<size_t>(p->DataSize) / sizeof(int));
            std::memcpy(from.data(), p->Data, static_cast<size_t>(p->DataSize));
            const float y = ImGui::GetMousePos().y, top = ImGui::GetItemRectMin().y, h = ImGui::GetItemRectSize().y;
            if (!path.empty() && y < top + h * 0.25f) moveElement(from, std::vector<int>(path.begin(), path.end() - 1), path.back());
            else if (!path.empty() && y > top + h * 0.75f && !canHaveChildren(e.type))
                moveElement(from, std::vector<int>(path.begin(), path.end() - 1), path.back() + 1);
            else moveElement(from, path, static_cast<int>(e.children.size()));
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("##ctx")) {
        if (ImGui::BeginMenu(tr("Add"))) {
            drawAddMenu(canHaveChildren(e.type) || path.empty() ? path : std::vector<int>(path.begin(), path.end() - 1));
            ImGui::EndMenu();
        }
        if (!path.empty()) {
            if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicateSelected();
            if (ImGui::MenuItem(tr("Wrap in a group"))) wrapSelected();
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, path.back() > 0))
                moveElement(path, std::vector<int>(path.begin(), path.end() - 1), path.back() - 1);
            if (ImGui::MenuItem(tr("Move down")))
                moveElement(path, std::vector<int>(path.begin(), path.end() - 1), path.back() + 2);
            if (ImGui::MenuItem(tr("Copy as JSON"))) ImGui::SetClipboardText(toJson(e).dump(2).c_str());
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelected();
        }
        if (ImGui::MenuItem(tr("Paste JSON as child"))) {
            const char* clip = ImGui::GetClipboardText();
            const ojson j = ojson::parse(clip ? clip : "", nullptr, false);
            ElementDesc pasted;
            if (!j.is_discarded() && fromJson(j, pasted)) {
                pasted.name = uniqueName(pasted.name.empty() ? elementTypeName(pasted.type) : pasted.name);
                e.children.push_back(std::move(pasted));
                markChanged();
            }
        }
        ImGui::EndPopup();
    }
    if (open) {
        for (size_t i = 0; i < e.children.size(); ++i) {
            path.push_back(static_cast<int>(i));
            drawHierarchyNode(e.children[i], path);
            path.pop_back();
            if (i >= e.children.size()) break;  // changed while drawing
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

// ============================================================================ canvas

void UiBuilder::drawCanvas() {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const ImVec2 avail(std::max(ImGui::GetContentRegionAvail().x, 50.0f), std::max(ImGui::GetContentRegionAvail().y, 50.0f));
    ImGui::InvisibleButton("##canvasArea", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(start, start + avail, ui::color(ui::Role::Canvas));

    const Vec2 res = resolution_ >= 0 ? Vec2{kResolutions[resolution_].w, kResolutions[resolution_].h} : customSize_;
    const float fit = std::max(0.02f, std::min((avail.x - 48.0f) / res.x, (avail.y - 48.0f) / res.y));
    // the mouse wheel zooms at the cursor, the middle button pans
    if (hovered && io.MouseWheel != 0.0f && !interactive_) {
        const float old = zoom_ > 0 ? zoom_ : fit;
        zoom_ = std::clamp(old * std::pow(1.15f, io.MouseWheel), 0.05f, 8.0f);
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
        pan_.x += io.MouseDelta.x;
        pan_.y += io.MouseDelta.y;
    }
    const float view = zoom_ > 0 ? zoom_ : fit;  // ImGui units per screen pixel of the resolution
    const ImVec2 frame(res.x * view, res.y * view);
    const ImVec2 origin = start + ImVec2(std::floor((avail.x - frame.x) * 0.5f + pan_.x), std::floor((avail.y - frame.y) * 0.5f + pan_.y));
    // a dark "game" behind the UI
    d->AddRectFilledMultiColor(origin, origin + frame, ui::color(ui::Role::Stage), ui::color(ui::Role::Stage), ui::color(ui::Role::StageDeep),
                               ui::color(ui::Role::StageDeep));

    preview_.setView(res.x, res.y);
    if (mode_ == Mode::StyleSheet) preview_.setFixedSize({res.x, res.y}, 1.0f);
    const float unit = view * preview_.scale();  // ImGui units per document unit
    preview_.update(io.DeltaTime, nullptr);
    preview_.layout();

    // --- try it: the preview takes the input like the game would
    if (interactive_ && mode_ == Mode::Document) {
        UiInputFrame f;
        const ImVec2 m = io.MousePos;
        f.hasPointer = hovered || ImGui::IsItemActive();
        f.pointer = {(m.x - origin.x) / unit, (m.y - origin.y) / unit};
        f.down = ImGui::IsMouseDown(ImGuiMouseButton_Left) && ImGui::IsItemActive();
        f.pressed = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        f.released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        if (hovered) f.wheel = {io.MouseWheelH, io.MouseWheel};
        std::string typed;
        if (focused_) {
            for (ImWchar c : io.InputQueueCharacters) {
                char buf[5] = {};
                ImTextCharToUtf8(buf, c);
                typed += buf;
            }
            f.typed = typed;
            f.backspace = ImGui::IsKeyPressed(ImGuiKey_Backspace);
            f.del = ImGui::IsKeyPressed(ImGuiKey_Delete);
            f.left = ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
            f.right = ImGui::IsKeyPressed(ImGuiKey_RightArrow);
            f.home = ImGui::IsKeyPressed(ImGuiKey_Home);
            f.end = ImGui::IsKeyPressed(ImGuiKey_End);
            f.enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false);
            f.escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            f.tab = ImGui::IsKeyPressed(ImGuiKey_Tab, false);
            f.shift = io.KeyShift;
            f.navUp = ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp);
            f.navDown = ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown);
            f.navLeft = f.left || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft);
            f.navRight = f.right || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight);
            f.submit = f.enter || ImGui::IsKeyPressed(ImGuiKey_Space, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
            f.cancel = f.escape || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
        }
        f.dt = io.DeltaTime;
        if (preview_.processInput(f).wantsText) ImGui::SetItemKeyOwner(ImGuiKey_Tab);
        preview_.layout();
    }

    DrawParams p;
    p.draw = d;
    p.origin = origin;
    p.scale = unit;
    p.hoverCharts = ImGui::IsWindowHovered();
    p.clip = ImVec4(std::max(origin.x, start.x), std::max(origin.y, start.y), std::min(origin.x + frame.x, start.x + avail.x),
                    std::min(origin.y + frame.y, start.y + avail.y));
    d->PushClipRect(start, start + avail, true);
    drawInstance(preview_, p);
    if (mode_ == Mode::Document) {
        if (showBounds_)
            for (size_t i = 0; i < preview_.nodeCount(); ++i) {
                const auto& n = preview_.node(static_cast<int>(i));
                if (!n.alive || !preview_.isShown(static_cast<int>(i))) continue;
                d->AddRect(origin + ImVec2(n.rect.x * unit, n.rect.y * unit), origin + ImVec2(n.rect.right() * unit, n.rect.bottom() * unit),
                           ui::color(ui::Role::PictureMark, 0.11f));
            }
        if (!interactive_) drawSelectionOverlay(d, origin, unit);
    }
    // the frame, its size, and the corner to resize it
    d->AddRect(origin - ImVec2(1, 1), origin + frame + ImVec2(1, 1), ui::color(ui::Role::TextDim));
    const std::string size = std::to_string(static_cast<int>(res.x)) + " x " + std::to_string(static_cast<int>(res.y)) + "   " +
                             std::to_string(static_cast<int>(std::lround(view * 100))) + "%   " + tr("scale") + " " + formatNumber(preview_.scale(), 2);
    d->AddText(origin + ImVec2(0, -ImGui::GetFontSize() - 4), ui::color(ui::Role::TextDim), size.c_str());
    const ImVec2 corner = origin + frame;
    const float g = 14.0f;
    const bool overCorner = std::fabs(io.MousePos.x - corner.x) < g && std::fabs(io.MousePos.y - corner.y) < g && hovered;
    d->AddTriangleFilled(corner, corner - ImVec2(g, 0), corner - ImVec2(0, g), overCorner || dragHandle_ == 9 ? ui::accentColor() : ui::color(ui::Role::TextDim));
    if (overCorner) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
    if (overCorner && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        dragHandle_ = 9;
        dragging_ = true;
        dragStart_ = io.MousePos;
        dragFrame_ = res;
    }
    if (dragHandle_ == 9) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            customSize_ = {std::max(120.0f, std::round(dragFrame_.x + (io.MousePos.x - dragStart_.x) / view)),
                           std::max(120.0f, std::round(dragFrame_.y + (io.MousePos.y - dragStart_.y) / view))};
            resolution_ = -1;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        } else {
            dragHandle_ = -1;
            dragging_ = false;
        }
    }
    d->PopClipRect();
    if (preview_.root() >= 0 && preview_.node(0).children.empty() && mode_ == Mode::Document) {
        const char* hint = tr("Empty document: add elements with Add (left) or right-click in the hierarchy.");
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        d->AddText(start + ImVec2((avail.x - ts.x) * 0.5f, avail.y - ts.y - 10), ui::color(ui::Role::TextDim), hint);
    }
}

void UiBuilder::drawSelectionOverlay(ImDrawList* d, ImVec2 origin, float unit) {
    ImGuiIO& io = ImGui::GetIO();
    const bool canvasHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) || ImGui::IsWindowHovered();
    const Vec2 mouse{(io.MousePos.x - origin.x) / unit, (io.MousePos.y - origin.y) / unit};
    const int node = nodeFor(selection_);
    ElementDesc* e = element(selection_);
    auto scr = [&](float x, float y) { return origin + ImVec2(x * unit, y * unit); };
    // handles of the selection: 4 corners, 4 edges
    Rect r;
    ImVec2 handles[8];
    if (node >= 0 && e) {
        r = preview_.node(node).rect;
        const float xs[3] = {r.x, r.x + r.w * 0.5f, r.right()};
        const float ys[3] = {r.y, r.y + r.h * 0.5f, r.bottom()};
        const int order[8][2] = {{0, 0}, {1, 0}, {2, 0}, {2, 1}, {2, 2}, {1, 2}, {0, 2}, {0, 1}};
        for (int k = 0; k < 8; ++k) handles[k] = scr(xs[order[k][0]], ys[order[k][1]]);
        const ImU32 accent = ui::accentColor();
        d->AddRect(scr(r.x, r.y), scr(r.right(), r.bottom()), accent, 0, 2.0f);
        // its mask (UiMask.h): the outline the drawing cuts at
        if (e->mask.shape != MaskShape::None) {
            std::vector<Vec2> outline;
            maskOutline(e->mask, r, preview_.node(node).look.radius, unit, outline);
            std::vector<ImVec2> pts;
            for (const Vec2& p : outline) pts.push_back(scr(p.x, p.y));
            if (pts.size() >= 3) d->AddPolyline(pts.data(), static_cast<int>(pts.size()), ui::overlayColor(ui::Hue::Amber, 0.9f), 1.5f, ImDrawFlags_Closed);
        }
        // the anchors on the parent: small triangles
        const int parent = preview_.node(node).parent;
        if (parent >= 0 && !selection_.empty()) {
            const Rect& pr = preview_.node(parent).rect;
            const Edges& pad = preview_.node(parent).desc.layout.padding;
            const Rect in{pr.x + pad.left, pr.y + pad.top, pr.w - pad.horizontal(), pr.h - pad.vertical()};
            const LayoutDesc& l = e->layout;
            const float ax[2] = {in.x + l.anchorMin.x * in.w, in.x + l.anchorMax.x * in.w};
            const float ay[2] = {in.y + l.anchorMin.y * in.h, in.y + l.anchorMax.y * in.h};
            const ImU32 col = ui::overlayColor(ui::Hue::Amber, 0.9f);
            for (int ix = 0; ix < 2; ++ix)
                for (int iy = 0; iy < 2; ++iy) {
                    const ImVec2 a = scr(ax[ix], ay[iy]);
                    const float s = 7.0f, dx = ix == 0 ? -s : s, dy = iy == 0 ? -s : s;
                    d->AddTriangleFilled(a, a + ImVec2(dx, dy * 0.4f), a + ImVec2(dx * 0.4f, dy), col);
                }
            d->AddRect(scr(in.x, in.y), scr(in.right(), in.bottom()), ui::overlayColor(ui::Hue::Amber, 0.24f));
        }
        if (!selection_.empty())
            for (const ImVec2& h : handles) {
                d->AddRectFilled(h - ImVec2(4, 4), h + ImVec2(4, 4), ui::color(ui::Role::PictureMark));
                d->AddRect(h - ImVec2(4, 4), h + ImVec2(4, 4), accent);
            }
        const std::string tag = e->name.empty() ? std::string(elementTypeName(e->type)) : e->name;
        // (the root's name goes inside: the frame's size is written above it)
        d->AddText(scr(r.x, r.y) + (selection_.empty() ? ImVec2(5, 3) : ImVec2(0, -ImGui::GetFontSize() - 2)), accent, tag.c_str());
    }
    if (dragHandle_ == 9) return;
    // --- start a drag: a handle, the selection (move), or select something else
    if (canvasHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !dragging_) {
        timeline_.key = -1;  // Delete and the arrows are the element's again
        int handle = -1;
        if (node >= 0 && !selection_.empty())
            for (int k = 0; k < 8; ++k)
                if (std::fabs(io.MousePos.x - handles[k].x) <= 6 && std::fabs(io.MousePos.y - handles[k].y) <= 6) handle = k;
        if (handle < 0) {
            const int picked = pickNode(mouse);
            std::vector<int> path;
            if (picked >= 0 && pathOfNode(picked, path)) {
                if (path != selection_) documentTab_ = false;
                selection_ = path;
                e = element(selection_);
                if (!selection_.empty()) handle = 8;
            }
        }
        if (handle >= 0 && e) {
            dragHandle_ = handle;
            dragging_ = true;
            dragStart_ = io.MousePos;
            dragLayout_ = e->layout;
        }
    }
    if (dragging_ && dragHandle_ >= 0 && dragHandle_ <= 8) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || !e) {
            dragging_ = false;
            dragHandle_ = -1;
            return;
        }
        float dx = (io.MousePos.x - dragStart_.x) / unit, dy = (io.MousePos.y - dragStart_.y) / unit;
        if (std::fabs(dx) < 0.5f && std::fabs(dy) < 0.5f) return;
        if (io.KeyCtrl) {  // Ctrl: steps of 8 units
            dx = std::round(dx / 8.0f) * 8.0f;
            dy = std::round(dy / 8.0f) * 8.0f;
        } else {
            dx = std::round(dx);
            dy = std::round(dy);
        }
        LayoutDesc l = dragLayout_;
        const bool stretchX = std::fabs(l.anchorMax.x - l.anchorMin.x) > 1e-6f;
        const bool stretchY = std::fabs(l.anchorMax.y - l.anchorMin.y) > 1e-6f;
        if (dragHandle_ == 8) {
            l.position.x += dx;
            l.position.y += dy;
        } else {
            // which edges the handle moves: corners two, edge handles one
            static const int edgesOf[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}};
            const int ex = edgesOf[dragHandle_][0], ey = edgesOf[dragHandle_][1];
            auto axis = [&](int edge, float delta, bool stretch, float& pos, float& size, float pivot, float& marginLo, float& marginHi, SizeMode& mode) {
                if (edge == 0) return;
                if (stretch) {
                    if (edge < 0) marginLo += delta;
                    else marginHi -= delta;
                    return;
                }
                mode = SizeMode::Fixed;
                if (edge > 0) {
                    size = std::max(1.0f, size + delta);
                    pos += delta * pivot;
                } else {
                    size = std::max(1.0f, size - delta);
                    pos += delta * (1.0f - pivot);
                }
            };
            if (l.widthMode == SizeMode::Auto && ex != 0 && !stretchX) l.size.x = preview_.node(node).rect.w;
            if (l.heightMode == SizeMode::Auto && ey != 0 && !stretchY) l.size.y = preview_.node(node).rect.h;
            axis(ex, dx, stretchX, l.position.x, l.size.x, l.pivot.x, l.margin.left, l.margin.right, l.widthMode);
            axis(ey, dy, stretchY, l.position.y, l.size.y, l.pivot.y, l.margin.top, l.margin.bottom, l.heightMode);
        }
        if (!(l == e->layout)) {
            e->layout = l;
            markChanged();
        }
        ImGui::SetMouseCursor(dragHandle_ == 8 ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_ResizeNWSE);
    }
}

}  // namespace me::editor
