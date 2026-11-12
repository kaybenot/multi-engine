#include "GraphEditor.h"
#include "me/editor/EditorUi.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include <imgui_internal.h>  // ImRect, BeginDragDropTargetCustom

#include "CustomNodes.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"

namespace me::shadergraph {
namespace fs = std::filesystem;
using json = nlohmann::json;
using editor::tr;
using editor::trf;

namespace {

// Canvas metrics in graph units (multiplied by the zoom on screen).
constexpr float kHeader = 24.0f;
constexpr float kRow = 22.0f;
constexpr float kPad = 8.0f;
constexpr float kPin = 5.0f;
constexpr float kField = 46.0f;  // one number field of an inline value

ImU32 typeColor(PortType t, int alpha = 255) {
    const auto c = [&](int r, int g, int b) { return IM_COL32(r, g, b, alpha); };
    switch (t) {
        case PortType::Float: return c(132, 228, 231);
        case PortType::Vec2: return c(154, 239, 146);
        case PortType::Vec3: return c(246, 255, 154);
        case PortType::Vec4: return c(251, 203, 244);
        case PortType::Bool: return c(158, 140, 240);
        case PortType::Mat2:
        case PortType::Mat3:
        case PortType::Mat4:
        case PortType::DynamicMatrix: return c(143, 192, 223);
        case PortType::Texture2D: return c(255, 139, 139);
        default: return c(200, 200, 200);
    }
}

ImU32 headerColor(const NodeDef* def) {
    if (!def) return IM_COL32(120, 40, 40, 255);
    const std::string& c = def->category;
    auto starts = [&](const char* p) { return c.rfind(p, 0) == 0; };
    if (starts("Master")) return IM_COL32(150, 70, 60, 255);
    if (starts("Properties")) return IM_COL32(56, 92, 150, 255);
    if (starts("Input")) return IM_COL32(56, 92, 150, 255);
    if (starts("Math")) return IM_COL32(64, 110, 72, 255);
    if (starts("Artistic")) return IM_COL32(120, 76, 140, 255);
    if (starts("Procedural")) return IM_COL32(150, 104, 48, 255);
    if (starts("UV")) return IM_COL32(48, 118, 120, 255);
    if (starts("Channel")) return IM_COL32(118, 84, 60, 255);
    if (starts("Custom")) return IM_COL32(140, 60, 90, 255);
    return IM_COL32(86, 86, 92, 255);
}

const char* bindingLabel(Binding b) {
    switch (b) {
        case Binding::UV0: return "UV0";
        case Binding::PositionOS: return "Object Pos";
        case Binding::PositionWS: return "World Pos";
        case Binding::NormalOS: return "Object Normal";
        case Binding::NormalWS: return "World Normal";
        case Binding::TangentOS: return "Object Tangent";
        case Binding::TangentWS: return "World Tangent";
        case Binding::ViewDirWS: return "View Dir";
        case Binding::VertexColor: return "Vertex Color";
        case Binding::TintedColor: return "Color x Tint";
        case Binding::TintedAlpha: return "Alpha x Tint";
        case Binding::ScreenPos: return "Screen Pos";
        default: return "";
    }
}

int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}

bool inputString(const char* label, std::string& s, bool multiline = false, ImVec2 size = ImVec2(0, 0)) {
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize;
    if (multiline)
        return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, size, flags | ImGuiInputTextFlags_AllowTabInput, resizeCallback, &s);
    return ImGui::InputText(label, s.data(), s.capacity() + 1, flags, resizeCallback, &s);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

float inlineWidth(const PortDef& p, PortType t) {
    if (p.binding != Binding::None) return ImGui::CalcTextSize(bindingLabel(p.binding)).x + 8;
    if (t == PortType::Texture2D) return 96;
    if (isMatrix(t) || t == PortType::DynamicMatrix) return 0;
    if (p.color || t == PortType::Bool) return 26;
    return kField * static_cast<float>(std::max(1, components(t)));
}

bool hasCompatiblePort(const NodeDef& def, const Node& sample, PortType type, bool needInput) {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(sample, ins, outs);
    for (const PortDef& p : needInput ? ins : outs)
        if (needInput ? canConnect(type, p.type) : canConnect(p.type, type)) return true;
    (void)def;
    return false;
}

constexpr const char* kClipboardTag = "MultiEngineShaderGraph:";

}  // namespace

// ==================================================================================== lifetime

GraphEditor::GraphEditor(editor::EditorContext& context, AssetId asset) : context_(context), asset_(asset) {
    if (const AssetInfo* info = context_.assets().find(asset)) {
        path_ = info->path;
        name_ = editor::pathToUtf8(info->path.stem());
    }
    windowId_ = "###sg" + AssetDatabase::idToString(asset);
    render::AssetLoader loader = render::defaultAssetLoader(context_.assets());
    previewReady_ = preview_.init(context_.renderer().context(), loader);
}

GraphEditor::~GraphEditor() { preview_.shutdown(); }

bool GraphEditor::load(std::string* error) {
    if (!loadGraph(path_, graph_, error)) return false;
    committed_ = toJson(graph_);
    undo_.clear();
    redo_.clear();
    revision_ = savedRevision_ = 1;
    requestCompile();
    compileAt_ = 0;  // right away
    return true;
}

bool GraphEditor::save() {
    std::string error;
    commitUndo();
    if (!saveGraph(path_, graph_, &error)) {
        logError("{}", trf("Cannot save {}: {}", name_, error));
        return false;
    }
    savedRevision_ = revision_;
    // compile into Library/Imported now (materials and the scene pick it up right away)
    if (const AssetInfo* info = context_.assets().find(asset_)) {
        if (importGraph(context_.assets(), *info)) logInfo("{}", trf("Shader graph saved: {}", name_));
        else logWarn("{}", trf("{} is saved but has errors: materials using it keep the last working version.", name_));
    }
    context_.renderer().invalidateAsset(asset_);
    return true;
}

void GraphEditor::onAssetsChanged() {
    preview_.invalidate(0);
    requestCompile();
}

// ==================================================================================== undo

void GraphEditor::changed() {
    ++revision_;
    pendingCommit_ = true;
    requestCompile();
}

void GraphEditor::valueChanged(const std::string& reference) {
    ++revision_;
    pendingCommit_ = true;
    // The preview was compiled with live constants: when the edited value has a slot in its
    // material block, only the values change - the preview follows while dragging.
    bool live = resultValid_ && result_.ok;
    if (live && !reference.empty()) {
        live = false;
        for (const ShaderProperty& p : result_.shader.properties) live |= p.reference == reference;
    }
    if (live) {
        preview_.setValues(livePreviewValues(graph_, result_.shader));
    } else {
        requestCompile();
    }
}

void GraphEditor::commitUndo() {
    if (!pendingCommit_) return;
    pendingCommit_ = false;
    undo_.push_back(committed_);
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
    committed_ = toJson(graph_);
}

void GraphEditor::undo() {
    commitUndo();
    if (undo_.empty()) return;
    const float vx = graph_.viewX, vy = graph_.viewY, zoom = graph_.zoom;  // the view is not part of undo
    redo_.push_back(toJson(graph_));
    fromJson(undo_.back(), graph_);
    undo_.pop_back();
    graph_.viewX = vx, graph_.viewY = vy, graph_.zoom = zoom;
    committed_ = toJson(graph_);
    selection_.clear();
    ++revision_;
    requestCompile();
}

void GraphEditor::redo() {
    commitUndo();
    if (redo_.empty()) return;
    const float vx = graph_.viewX, vy = graph_.viewY, zoom = graph_.zoom;
    undo_.push_back(toJson(graph_));
    fromJson(redo_.back(), graph_);
    redo_.pop_back();
    graph_.viewX = vx, graph_.viewY = vy, graph_.zoom = zoom;
    committed_ = toJson(graph_);
    selection_.clear();
    ++revision_;
    requestCompile();
}

// ==================================================================================== actions

NodeId GraphEditor::addNode(const std::string& type, ImVec2 graphPos) {
    const NodeId id = graph_.add(type, graphPos.x, graphPos.y);
    selection_ = {id};
    changed();
    return id;
}

void GraphEditor::deleteSelection() {
    bool any = false;
    for (NodeId id : selection_) {
        const Node* n = graph_.find(id);
        const NodeDef* def = n ? NodeLibrary::instance().find(n->type) : nullptr;
        if (!n || (def && !def->removable)) continue;
        graph_.remove(id);
        any = true;
    }
    selection_.clear();
    if (any) changed();
}

void GraphEditor::copySelection() {
    json nodes = json::array(), links = json::array();
    Graph temp;
    for (NodeId id : selection_) {
        const Node* n = graph_.find(id);
        const NodeDef* def = n ? NodeLibrary::instance().find(n->type) : nullptr;
        if (n && (!def || def->removable)) temp.nodes.push_back(*n);
    }
    for (const Link& l : graph_.links)
        if (selection_.count(l.fromNode) && selection_.count(l.toNode)) temp.links.push_back(l);
    if (temp.nodes.empty()) return;
    json j = toJson(temp);
    j.erase("properties");
    ImGui::SetClipboardText((std::string(kClipboardTag) + j.dump()).c_str());
}

void GraphEditor::paste(ImVec2 graphPos) {
    const char* text = ImGui::GetClipboardText();
    if (!text || std::strncmp(text, kClipboardTag, std::strlen(kClipboardTag)) != 0) return;
    json j = json::parse(text + std::strlen(kClipboardTag), nullptr, false);
    if (j.is_discarded()) return;
    Graph pasted;
    j["properties"] = toJson(graph_)["properties"];  // property nodes keep pointing at this graph's properties
    if (!fromJson(j, pasted)) return;
    // fromJson adds master nodes when missing: skip them
    float minX = 1e9f, minY = 1e9f;
    for (const Node& n : pasted.nodes)
        if (n.type != "master.vertex" && n.type != "master.fragment") {
            minX = std::min(minX, n.x);
            minY = std::min(minY, n.y);
        }
    std::map<NodeId, NodeId> remap;
    selection_.clear();
    for (const Node& n : pasted.nodes) {
        if (n.type == "master.vertex" || n.type == "master.fragment") continue;
        Node copy = n;
        copy.id = graph_.nextId++;
        copy.x = graphPos.x + (n.x - minX);
        copy.y = graphPos.y + (n.y - minY);
        remap[n.id] = copy.id;
        selection_.insert(copy.id);
        graph_.nodes.push_back(std::move(copy));
    }
    for (const Link& l : pasted.links)
        if (remap.count(l.fromNode) && remap.count(l.toNode)) graph_.links.push_back({remap[l.fromNode], l.fromPort, remap[l.toNode], l.toPort});
    if (!remap.empty()) changed();
}

void GraphEditor::duplicateSelection() {
    copySelection();
    float x = 1e9f, y = 1e9f;
    for (NodeId id : selection_)
        if (const Node* n = graph_.find(id)) {
            x = std::min(x, n->x);
            y = std::min(y, n->y);
        }
    if (x < 1e8f) paste(ImVec2(x + 30, y + 30));
}

void GraphEditor::frameNodes(bool selectedOnly) {
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const Node& n : graph_.nodes) {
        if (selectedOnly && !selection_.count(n.id)) continue;
        auto it = layout_.find(n.id);
        const float w = it != layout_.end() ? (it->second.max.x - it->second.min.x) / graph_.zoom : 200.0f;
        const float h = it != layout_.end() ? (it->second.max.y - it->second.min.y) / graph_.zoom : 100.0f;
        minX = std::min(minX, n.x);
        minY = std::min(minY, n.y);
        maxX = std::max(maxX, n.x + w);
        maxY = std::max(maxY, n.y + h);
    }
    if (minX > maxX) {
        if (selectedOnly) frameNodes(false);
        return;
    }
    const ImVec2 size(canvasMax_.x - canvasMin_.x, canvasMax_.y - canvasMin_.y);
    const float margin = 60.0f;
    graph_.zoom = std::clamp(std::min((size.x - margin) / std::max(maxX - minX, 1.0f), (size.y - margin) / std::max(maxY - minY, 1.0f)), 0.2f, 1.25f);
    graph_.viewX = (minX + maxX) * 0.5f - size.x * 0.5f / graph_.zoom;
    graph_.viewY = (minY + maxY) * 0.5f - size.y * 0.5f / graph_.zoom;
}

// ==================================================================================== compile

void GraphEditor::requestCompile() {
    compileRequested_ = true;
    compileAt_ = ImGui::GetTime() + 0.25;
}

void GraphEditor::pollCompile() {
    if (compileRequested_ && ImGui::GetTime() >= compileAt_) {
        compileRequested_ = false;
        CodeGenOptions options;
        options.name = name_;
        previewedNode_ = previewSelected_ && selection_.size() == 1 ? *selection_.begin() : kNoNode;
        // Full-screen graphs draw no mesh: the preview shows what feeds Base Color instead (with a
        // placeholder for the image, which only exists inside a Full Screen Pass).
        if (previewedNode_ == kNoNode && graph_.settings.model == MaterialModel::FullScreen)
            if (const Link* l = graph_.linkTo(graph_.master(false), 0)) previewedNode_ = l->fromNode;
        options.previewNode = previewedNode_;
        options.liveConstants = true;  // value edits then only update the preview's material
        // a snapshot of the custom function files (the compile runs on another thread)
        std::map<uint64_t, fs::path> files;
        for (const AssetInfo* info : context_.assets().all())
            if (info->path.extension() == ".slang") files[info->id] = info->path;
        options.assetPath = [files](uint64_t id) {
            auto it = files.find(id);
            return it != files.end() ? it->second : fs::path();
        };
        requestedRevision_ = revision_;
        compiler_.request(graph_, options, context_.assets().libraryDir() / "ShaderGraph", "edit_" + AssetDatabase::idToString(asset_),
                          revision_);
    }
    CompileResult r;
    if (!compiler_.poll(r)) return;
    result_ = std::move(r);
    resultValid_ = true;
    compiledRevision_ = result_.tag;
    nodeErrors_.clear();
    graphErrors_.clear();
    for (const CodeGenError& e : result_.errors) {
        if (e.node != kNoNode && graph_.find(e.node)) {
            std::string& m = nodeErrors_[e.node];
            m += (m.empty() ? "" : "\n") + e.message;
        } else {
            graphErrors_.push_back(e.message);
        }
    }
    if (result_.ok && previewReady_) {
        // the current values (the graph may have changed while compiling)
        std::string error;
        if (!preview_.setShader(result_.shader, livePreviewValues(graph_, result_.shader), &error)) graphErrors_.push_back(error);
    }
}

std::string GraphEditor::errorOf(NodeId node) const {
    auto it = nodeErrors_.find(node);
    return it != nodeErrors_.end() ? it->second : std::string();
}

// ==================================================================================== window

bool GraphEditor::draw() {
    pollCompile();
    ImGui::SetNextWindowSize(ImVec2(1280, 760), ImGuiCond_FirstUseEver);
    if (focusRequested_) {
        ImGui::SetNextWindowFocus();
        focusRequested_ = false;
    }
    const std::string title = std::string(tr("Shader Graph")) + ": " + name_ + (dirty() ? " *" : "") + windowId_;
    bool open = true;
    const bool visible = ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    focused_ = visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!open) {
        if (dirty()) closePrompt_ = true;
        else open_ = false;
    }
    if (visible) {
        drawToolbar();
        const float left = 270.0f;
        ImGui::BeginChild("side", ImVec2(left, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
        drawBlackboard();
        drawEngineInputs();
        drawInspector();
        ImGui::EndChild();
        ImGui::SameLine(0, 2);
        drawCanvas();
    }
    ImGui::End();
    drawSearchPopup();
    drawCodeWindow();
    drawClosePrompt();
    // one undo step per finished interaction
    if (pendingCommit_ && !ImGui::IsAnyItemActive() && drag_ == Drag::None) commitUndo();
    return open_;
}

void GraphEditor::drawToolbar() {
    if (ImGui::Button(tr("Save"))) save();
    ImGui::SameLine();
    ImGui::BeginDisabled(undo_.empty() && !pendingCommit_);
    if (ImGui::Button(tr("Undo"))) undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(redo_.empty());
    if (ImGui::Button(tr("Redo"))) redo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(tr("Show generated code"))) showCode_ = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Preview selected node"), &previewSelected_)) requestCompile();
    ImGui::SetItemTooltip("%s", tr("The preview shows the first output of the selected node instead of the whole material."));
    ImGui::SameLine(0, 20);
    // status
    if (compiler_.busy() || compileRequested_) {
        ImGui::TextDisabled("%s", tr("compiling..."));
    } else if (resultValid_ && result_.ok) {
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1),
                           "%s", trf("OK: {} properties, {} textures", graph_.properties.size(), result_.shader.textureCount).c_str());
    } else if (resultValid_) {
        const size_t count = nodeErrors_.size() + graphErrors_.size();
        ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", trf("{} errors", count).c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            for (const std::string& e : graphErrors_) ImGui::TextUnformatted(e.c_str());
            for (const auto& [node, e] : nodeErrors_) {
                const Node* n = graph_.find(node);
                const NodeDef* def = n ? NodeLibrary::instance().find(n->type) : nullptr;
                ImGui::Text("%s: %s", def ? def->name.c_str() : "?", e.c_str());
            }
            ImGui::EndTooltip();
        }
        if (ImGui::IsItemClicked() && !nodeErrors_.empty()) {
            selection_ = {nodeErrors_.begin()->first};
            frameNodes(true);
        }
    }
    ImGui::Separator();
}

// ==================================================================================== blackboard

std::string GraphEditor::nodeTitle(const Node& node) const {
    if (node.type == "property") {
        auto it = node.texts.find("Property");
        const Property* p = it != node.texts.end() ? graph_.findProperty(it->second) : nullptr;
        return p ? p->name : std::string(tr("(missing property)"));
    }
    if (node.type == "engine") {
        auto it = node.texts.find("Input");
        const EngineInput* e = it != node.texts.end() ? findEngineInput(it->second) : nullptr;
        return e ? (e->group == e->name ? e->name : e->group + " " + e->name) : std::string(tr("(unknown engine input)"));
    }
    const NodeDef* def = NodeLibrary::instance().find(node.type);
    std::string title = def ? def->name : node.type;
    if (node.type == "util.custom") {
        auto it = node.texts.find("Name");
        if (it != node.texts.end()) title += ": " + it->second;
    }
    return title;
}

// Values the engine gives every shader, grouped; drag one onto the canvas (or double-click).
void GraphEditor::drawEngineInputs() {
    ImGui::SeparatorText(tr("Engine Inputs"));
    ImGui::SetItemTooltip("%s", tr("Values the engine provides to every shader: camera, lights, time, ... Drag one onto the canvas."));
    ImGui::BeginChild("engineInputs", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.42f), ImGuiChildFlags_None);
    std::string group;
    bool open = false;
    for (const EngineInput& e : engineInputs()) {
        if (e.group != group) {
            if (open) ImGui::TreePop();
            group = e.group;
            open = ImGui::TreeNodeEx(tr(group.c_str()), group == "Camera" || group == "Main Light" || group == "Lights" ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        }
        if (!open) continue;
        ImGui::PushID(e.id.c_str());
        if (ImGui::Selectable(e.name.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const NodeId id = addNode("engine", toGraph(ImVec2((canvasMin_.x + canvasMax_.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f)));
            graph_.find(id)->texts["Input"] = e.id;
            selection_ = {id};
            changed();
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("SG_ENGINE", e.id.c_str(), e.id.size() + 1);
            ImGui::Text("%s %s", e.group.c_str(), e.name.c_str());
            ImGui::EndDragDropSource();
        }
        if (!e.description.empty()) ImGui::SetItemTooltip("%s", e.description.c_str());
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 40);
        ImGui::TextDisabled("%s", typeName(e.type));
        ImGui::PopID();
    }
    if (open) ImGui::TreePop();
    ImGui::EndChild();
}

void GraphEditor::drawBlackboard() {
    ImGui::SeparatorText(tr("Blackboard"));
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10);
    if (ImGui::SmallButton("+")) ImGui::OpenPopup("addProperty");
    ImGui::SetItemTooltip("%s", tr("Add a property: a value set per material (color, texture, number, ...)."));
    if (ImGui::BeginPopup("addProperty")) {
        static const std::pair<ShaderPropertyType, const char*> types[] = {
            {ShaderPropertyType::Color, "Color"},     {ShaderPropertyType::Texture2D, "Texture 2D"}, {ShaderPropertyType::Float, "Float"},
            {ShaderPropertyType::Vector2, "Vector 2"}, {ShaderPropertyType::Vector3, "Vector 3"},     {ShaderPropertyType::Vector4, "Vector 4"},
            {ShaderPropertyType::Int, "Integer"},     {ShaderPropertyType::Bool, "Boolean"}};
        for (const auto& [type, label] : types)
            if (ImGui::MenuItem(tr(label))) {
                Property p;
                p.id = graph_.newPropertyId();
                p.type = type;
                p.name = label;
                p.reference = graph_.uniqueReference(referenceFromName(p.name));
                if (type == ShaderPropertyType::Color) p.value = {1, 1, 1, 1};
                if (type == ShaderPropertyType::Float) p.value = {0.5f, 0, 0, 0};
                graph_.properties.push_back(p);
                selectedProperty_ = p.id;
                inspectorTab_ = InspectorTab::Property;
                changed();
            }
        ImGui::EndPopup();
    }
    ImGui::BeginChild("properties", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.38f), ImGuiChildFlags_None);
    std::string toDelete, toDuplicate;
    int moveFrom = -1, moveBy = 0;
    for (size_t i = 0; i < graph_.properties.size(); ++i) {
        Property& p = graph_.properties[i];
        ImGui::PushID(p.id.c_str());
        if (renameProperty_ == p.id) {
            ImGui::SetNextItemWidth(-1);
            if (renameFocus_) {
                ImGui::SetKeyboardFocusHere();
                renameFocus_ = false;
            }
            if (ImGui::InputText("##rename", renameBuffer_, sizeof(renameBuffer_), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
                if (renameBuffer_[0]) {
                    const bool autoRef = p.reference == referenceFromName(p.name) || p.reference.rfind(referenceFromName(p.name), 0) == 0;
                    p.name = renameBuffer_;
                    if (autoRef) {
                        p.reference.clear();
                        p.reference = graph_.uniqueReference(referenceFromName(p.name));
                    }
                    changed();
                }
                renameProperty_.clear();
            }
            if (ImGui::IsItemDeactivated()) renameProperty_.clear();
        } else {
            const std::string label = p.name + "##p";
            if (ImGui::Selectable(label.c_str(), selectedProperty_ == p.id, ImGuiSelectableFlags_AllowDoubleClick)) {
                selectedProperty_ = p.id;
                inspectorTab_ = InspectorTab::Property;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    renameProperty_ = p.id;
                    renameFocus_ = true;
                    std::strncpy(renameBuffer_, p.name.c_str(), sizeof(renameBuffer_) - 1);
                }
            }
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload("SG_PROPERTY", p.id.c_str(), p.id.size() + 1);
                ImGui::Text("%s", p.name.c_str());
                ImGui::EndDragDropSource();
            }
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - 70);
            ImGui::TextDisabled("%s", propertyTypeName(p.type));
            if (ImGui::BeginPopupContextItem("propertyMenu")) {
                if (ImGui::MenuItem(tr("Rename"))) {
                    renameProperty_ = p.id;
                    renameFocus_ = true;
                    std::strncpy(renameBuffer_, p.name.c_str(), sizeof(renameBuffer_) - 1);
                }
                if (ImGui::MenuItem(tr("Duplicate"))) toDuplicate = p.id;
                if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) moveFrom = static_cast<int>(i), moveBy = -1;
                if (ImGui::MenuItem(tr("Move down"), nullptr, false, i + 1 < graph_.properties.size())) moveFrom = static_cast<int>(i), moveBy = 1;
                if (ImGui::MenuItem(tr("Delete"))) toDelete = p.id;
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    if (graph_.properties.empty()) ::me::editor::ui::hint(tr("No properties. + adds one; drag it onto the canvas."));
    ImGui::EndChild();
    if (!toDelete.empty()) {
        graph_.properties.erase(std::remove_if(graph_.properties.begin(), graph_.properties.end(), [&](const Property& p) { return p.id == toDelete; }),
                                graph_.properties.end());
        if (selectedProperty_ == toDelete) selectedProperty_.clear();
        changed();
    }
    if (!toDuplicate.empty())
        if (const Property* src = graph_.findProperty(toDuplicate)) {
            Property copy = *src;
            copy.id = graph_.newPropertyId();
            copy.name += " (copy)";
            copy.reference = graph_.uniqueReference(src->reference);
            graph_.properties.push_back(copy);
            changed();
        }
    if (moveFrom >= 0) {
        std::swap(graph_.properties[static_cast<size_t>(moveFrom)], graph_.properties[static_cast<size_t>(moveFrom + moveBy)]);
        changed();
    }
}

// ==================================================================================== inspector

void GraphEditor::drawInspector() {
    // tabs that the code can switch too (selecting a node shows its settings)
    const std::pair<InspectorTab, const char*> tabs[] = {
        {InspectorTab::Graph, "Graph"}, {InspectorTab::Node, "Node"}, {InspectorTab::Property, "Property"}};
    for (const auto& [which, label] : tabs) {
        if (which != InspectorTab::Graph) ImGui::SameLine(0, 2);
        const bool active = inspectorTab_ == which;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(tr(label))) inspectorTab_ = which;
        if (active) ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::BeginChild("inspectorBody");
    switch (inspectorTab_) {
        case InspectorTab::Graph: drawGraphSettings(); break;
        case InspectorTab::Node: {
            Node* node = selection_.size() == 1 ? graph_.find(*selection_.begin()) : nullptr;
            if (node) drawNodeSettings(*node);
            else ImGui::TextDisabled("%s", tr("Select one node."));
            break;
        }
        case InspectorTab::Property:
            if (Property* p = graph_.findProperty(selectedProperty_)) drawPropertySettings(*p);
            else ImGui::TextDisabled("%s", tr("Select a property in the blackboard."));
            break;
    }
    ImGui::EndChild();
}

void GraphEditor::drawGraphSettings() {
    GraphSettings& s = graph_.settings;
    bool c = false;
    ImGui::PushItemWidth(-110);
    int model = static_cast<int>(s.model);
    const char* models[] = {tr("Lit"), tr("Unlit"), tr("Full Screen")};
    if (ImGui::Combo(tr("Material"), &model, models, 3)) s.model = static_cast<MaterialModel>(model), c = true;
    ImGui::SetItemTooltip("%s", tr("Lit: the engine lights the surface (sun + ambient). Unlit: Base Color is the final color. Full Screen: an "
                                   "effect over the whole image for renderer features (Project Settings > Rendering > Renderer Features > Full "
                                   "Screen Pass); read the image with Blit Source and the depth with Scene Depth."));
    if (s.model == MaterialModel::FullScreen) {
        int surfaceFs = s.transparent ? 1 : 0;
        const char* modes[] = {tr("Replace"), tr("Blend")};
        if (ImGui::Combo(tr("Output"), &surfaceFs, modes, 2)) s.transparent = surfaceFs == 1, c = true;
        ImGui::SetItemTooltip("%s", tr("Replace: Base Color becomes the image. Blend: mixed over it by Alpha."));
        ImGui::PopItemWidth();
        if (c) changed();
        ImGui::Spacing();
        ::me::editor::ui::hint(tr("UV is the position on screen (0..1 from the top left). Blit Source and Scene Depth are in Input > Full Screen."));
        return;
    }
    int surface = s.transparent ? 1 : 0;
    const char* surfaces[] = {tr("Opaque"), tr("Transparent")};
    if (ImGui::Combo(tr("Surface"), &surface, surfaces, 2)) s.transparent = surface == 1, c = true;
    if (s.transparent) {
        int blend = static_cast<int>(s.blend);
        const char* blends[] = {tr("Alpha"), tr("Premultiply"), tr("Additive"), tr("Multiply")};
        if (ImGui::Combo(tr("Blend"), &blend, blends, 4)) s.blend = static_cast<BlendMode>(blend), c = true;
    }
    int face = s.cull == CullMode::Back ? 0 : s.cull == CullMode::Front ? 1 : 2;
    const char* faces[] = {tr("Front"), tr("Back"), tr("Both")};
    if (ImGui::Combo(tr("Render face"), &face, faces, 3)) s.cull = face == 0 ? CullMode::Back : face == 1 ? CullMode::Front : CullMode::Off, c = true;
    ImGui::SetItemTooltip("%s", tr("Both: two-sided (leaves, cloth); the normals of back faces are flipped."));
    const char* depthWrites[] = {tr("Auto"), tr("On"), tr("Off")};
    c |= ImGui::Combo(tr("Depth write"), &s.depthWrite, depthWrites, 3);
    int test = static_cast<int>(s.depthTest);
    const char* tests[] = {"LessEqual", "Less", "Equal", "GreaterEqual", "Greater", "NotEqual", "Always", "Never"};
    if (ImGui::Combo(tr("Depth test"), &test, tests, 8)) s.depthTest = static_cast<DepthTest>(test), c = true;
    c |= ImGui::Checkbox(tr("Alpha clipping"), &s.alphaClip);
    ImGui::SetItemTooltip("%s", tr("Pixels with Alpha below the Alpha Clip Threshold are not drawn (cutout: grass, fences)."));
    if (s.model == MaterialModel::Lit) {
        int space = static_cast<int>(s.normalSpace);
        const char* spaces[] = {tr("Tangent"), tr("Object"), tr("World")};
        if (ImGui::Combo(tr("Normal space"), &space, spaces, 3)) s.normalSpace = static_cast<NormalSpace>(space), c = true;
    }
    c |= ImGui::DragInt(tr("Queue offset"), &s.queue, 0.2f, -1000, 1000);
    ImGui::SetItemTooltip("%s", tr("Draw order among materials of the same kind (lower first)."));
    ImGui::PopItemWidth();
    if (c) changed();
    ImGui::Spacing();
    ::me::editor::ui::hint(tr("Engine values (camera, sun, ambient, time, matrices) are in Input > Scene. The vertex position is turned into screen space automatically."));
}

bool GraphEditor::texturePicker(const char* id, uint64_t& texture) {
    bool c = false;
    ImGui::PushID(id);
    const std::string label = texture ? context_.assets().displayName(texture) : std::string(tr("(none)"));
    if (ImGui::Button((label + "##tex").c_str(), ImVec2(ImGui::CalcItemWidth(), 0))) ImGui::OpenPopup("pickTexture");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* info = context_.assets().find(dropped);
            if (info && info->type == AssetType::Texture) texture = dropped, c = true;
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SetItemTooltip("%s", tr("Click to pick, or drag a texture here from the Project panel. Right-click: clear."));
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && texture) texture = 0, c = true;
    if (ImGui::BeginPopup("pickTexture")) {
        if (ImGui::Selectable(tr("(none)"))) texture = 0, c = true;
        for (const AssetInfo* info : context_.assets().all()) {
            if (info->type != AssetType::Texture) continue;
            if (ImGui::Selectable(info->relative.c_str(), info->id == texture)) texture = info->id, c = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return c;
}

bool GraphEditor::slangFilePicker(const char* id, std::string& hexId) {
    bool c = false;
    const AssetId current = AssetDatabase::idFromString(hexId);
    const std::string label = current ? context_.assets().displayName(current) : std::string(tr("(pick a .slang file)"));
    if (ImGui::BeginCombo(id, label.c_str())) {
        for (const AssetInfo* info : context_.assets().all()) {
            if (info->path.extension() != ".slang") continue;
            if (ImGui::Selectable(info->relative.c_str(), info->id == current)) hexId = AssetDatabase::idToString(info->id), c = true;
        }
        ImGui::EndCombo();
    }
    return c;
}

void GraphEditor::drawNodeSettings(Node& node) {
    const NodeDef* def = NodeLibrary::instance().find(node.type);
    if (!def) {
        ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", trf("Unknown node type: {}", node.type).c_str());
        return;
    }
    ImGui::TextUnformatted(def->name.c_str());
    ImGui::TextDisabled("%s", def->category.c_str());
    ImGui::PushTextWrapPos(0);
    if (!def->description.empty()) ImGui::TextUnformatted(def->description.c_str());
    ImGui::PopTextWrapPos();
    if (const std::string e = errorOf(node.id); !e.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", e.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Separator();
    bool c = false;
    ImGui::PushItemWidth(-90);
    const bool custom = node.type == "util.custom";
    if (node.type == "engine") {  // which engine value: a combo instead of the raw id
        std::string& current = node.texts["Input"];
        const EngineInput* e = findEngineInput(current);
        if (ImGui::BeginCombo(tr("Input"), e ? (e->group + " " + e->name).c_str() : current.c_str())) {
            for (const EngineInput& option : engineInputs())
                if (ImGui::Selectable((option.group + " " + option.name).c_str(), option.id == current)) {
                    current = option.id;
                    c = true;
                }
            ImGui::EndCombo();
        }
        if (e && !e->description.empty()) ImGui::TextDisabled("%s", e->description.c_str());
    }
    for (const OptionDef& o : def->options) {
        if (node.type == "property" || node.type == "engine") continue;
        if (custom && o.name == "Body" && node.choices["Mode"] == 1) continue;
        if (custom && o.name == "File" && node.choices["Mode"] != 1) continue;
        ImGui::PushID(o.name.c_str());
        if (!o.choices.empty()) {
            int& v = node.choices[o.name];
            if (ImGui::BeginCombo(tr(o.name.c_str()), o.choices[static_cast<size_t>(std::clamp(v, 0, static_cast<int>(o.choices.size()) - 1))].c_str())) {
                for (size_t i = 0; i < o.choices.size(); ++i)
                    if (ImGui::Selectable(o.choices[i].c_str(), static_cast<int>(i) == v)) v = static_cast<int>(i), c = true;
                ImGui::EndCombo();
            }
        } else {
            auto it = node.texts.find(o.name);
            if (it == node.texts.end()) it = node.texts.emplace(o.name, o.defaultText).first;
            if (custom && o.name == "File") {
                c |= slangFilePicker(tr("File"), it->second);
            } else if (o.multiline) {
                ImGui::TextUnformatted(tr(o.name.c_str()));
                ImGui::PushFont(ImGui::GetIO().Fonts->Fonts.Size > 1 ? ImGui::GetIO().Fonts->Fonts[1] : nullptr, 0.0f);
                c |= inputString("##code", it->second, true, ImVec2(-1, 220));
                ImGui::PopFont();
            } else {
                c |= inputString(tr(o.name.c_str()), it->second);
            }
        }
        ImGui::PopID();
    }
    if (custom) {
        ImGui::PushTextWrapPos(0);
        ::me::editor::ui::hint(tr("Inputs / Outputs: comma separated, e.g. \"float3 Color, float Amount\". The body assigns every output. Engine helpers from me_core.slang / me_nodes.slang are available."));
        ImGui::PopTextWrapPos();
    }
    // textures picked directly on the node
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(node, ins, outs, &graph_);
    for (size_t i = 0; i < ins.size(); ++i) {
        if (ins[i].type != PortType::Texture2D || graph_.linkTo(node.id, static_cast<int>(i))) continue;
        ImGui::PushID(static_cast<int>(i));
        uint64_t& t = node.textures[static_cast<int>(i)];
        c |= texturePicker(ins[i].name.c_str(), t);
        ImGui::SameLine();
        ImGui::TextUnformatted(ins[i].name.c_str());
        ImGui::PopID();
    }
    ImGui::PopItemWidth();
    if (c) changed();
}

void GraphEditor::drawPropertySettings(Property& p) {
    bool c = false;
    bool v = false;  // the default value: live in the preview (no recompile)
    ImGui::PushItemWidth(-90);
    if (inputString(tr("Name"), p.name)) c = true;
    std::string ref = p.reference;
    if (inputString(tr("Reference"), ref)) {
        std::string clean;
        for (char ch : ref)
            if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') clean += ch;
        if (!clean.empty() && clean != p.reference) {
            p.reference.clear();
            p.reference = graph_.uniqueReference(clean);
            c = true;
        }
    }
    ImGui::SetItemTooltip("%s", tr("The key of this value in .mat files and the name in generated code."));
    static const char* typeNames[] = {"Float", "Vector 2", "Vector 3", "Vector 4", "Color", "Integer", "Boolean", "Texture 2D"};
    int type = static_cast<int>(p.type);
    if (ImGui::Combo(tr("Type"), &type, typeNames, 8)) {
        p.type = static_cast<ShaderPropertyType>(type);
        p.value = p.type == ShaderPropertyType::Color ? std::array<float, 4>{1, 1, 1, 1} : std::array<float, 4>{0, 0, 0, 0};
        c = true;
    }
    switch (p.type) {
        case ShaderPropertyType::Float:
            c |= ImGui::Checkbox(tr("Slider"), &p.slider);
            if (p.slider) {
                c |= ImGui::DragFloat2(tr("Range"), &p.rangeMin, 0.01f);
                v |= ImGui::SliderFloat(tr("Default"), &p.value[0], p.rangeMin, p.rangeMax);
            } else {
                v |= ImGui::DragFloat(tr("Default"), &p.value[0], 0.01f);
            }
            break;
        case ShaderPropertyType::Vector2: v |= ImGui::DragFloat2(tr("Default"), p.value.data(), 0.01f); break;
        case ShaderPropertyType::Vector3: v |= ImGui::DragFloat3(tr("Default"), p.value.data(), 0.01f); break;
        case ShaderPropertyType::Vector4: v |= ImGui::DragFloat4(tr("Default"), p.value.data(), 0.01f); break;
        case ShaderPropertyType::Color:
            c |= ImGui::Checkbox(tr("HDR"), &p.hdr);
            ImGui::SetItemTooltip("%s", tr("HDR colors are linear and may be brighter than 1 (emission)."));
            v |= ImGui::ColorEdit4(tr("Default"), p.value.data(), p.hdr ? (ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float) : 0);
            break;
        case ShaderPropertyType::Int: {
            int i = static_cast<int>(std::lround(p.value[0]));
            if (ImGui::DragInt(tr("Default"), &i)) p.value[0] = static_cast<float>(i), v = true;
            break;
        }
        case ShaderPropertyType::Bool: {
            bool b = p.value[0] != 0;
            if (ImGui::Checkbox(tr("Default"), &b)) p.value[0] = b ? 1.0f : 0.0f, v = true;
            break;
        }
        case ShaderPropertyType::Texture2D: {
            v |= texturePicker("default", p.texture);
            ImGui::SameLine();
            ImGui::TextUnformatted(tr("Default"));
            int d = static_cast<int>(p.textureDefault);
            const char* defaults[] = {tr("White"), tr("Black"), tr("Gray"), tr("Normal map (flat)")};
            if (ImGui::Combo(tr("When empty"), &d, defaults, 4)) p.textureDefault = static_cast<TextureDefault>(d), c = true;
            int f = static_cast<int>(p.filter);
            const char* filters[] = {tr("Point"), tr("Linear"), tr("Trilinear")};
            if (ImGui::Combo(tr("Filter"), &f, filters, 3)) p.filter = static_cast<SamplerFilter>(f), c = true;
            int w = static_cast<int>(p.wrap);
            const char* wraps[] = {tr("Repeat"), tr("Clamp"), tr("Mirror")};
            if (ImGui::Combo(tr("Wrap"), &w, wraps, 3)) p.wrap = static_cast<SamplerWrap>(w), c = true;
            break;
        }
    }
    c |= ImGui::Checkbox(tr("Exposed"), &p.exposed);
    ImGui::SetItemTooltip("%s", tr("Shown in the material inspector. Hidden properties keep their default."));
    ImGui::PopItemWidth();
    if (c) changed();
    else if (v) valueChanged(p.reference);
}

// ==================================================================================== canvas

ImVec2 GraphEditor::toScreen(float x, float y) const {
    return ImVec2(canvasMin_.x + (x - graph_.viewX) * graph_.zoom, canvasMin_.y + (y - graph_.viewY) * graph_.zoom);
}

ImVec2 GraphEditor::toGraph(ImVec2 s) const {
    return ImVec2((s.x - canvasMin_.x) / graph_.zoom + graph_.viewX, (s.y - canvasMin_.y) / graph_.zoom + graph_.viewY);
}

std::vector<PortDef> GraphEditor::visibleInputs(const Node& node, std::vector<bool>& visible) const {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(node, ins, outs, &graph_);
    visible.assign(ins.size(), true);
    if (node.type == "master.fragment" && ins.size() == 8) {
        const bool lit = graph_.settings.model == MaterialModel::Lit;
        const bool fullScreen = graph_.settings.model == MaterialModel::FullScreen;
        for (int i = 1; i <= 5; ++i) visible[static_cast<size_t>(i)] = lit;
        visible[6] = graph_.settings.transparent || (graph_.settings.alphaClip && !fullScreen);
        visible[7] = graph_.settings.alphaClip && !fullScreen;
        if (lit) ins[1].name = graph_.settings.normalSpace == NormalSpace::Tangent  ? "Normal (Tangent Space)"
                               : graph_.settings.normalSpace == NormalSpace::Object ? "Normal (Object Space)"
                                                                                     : "Normal (World Space)";
    }
    return ins;
}

void GraphEditor::layoutNodes() {
    layout_.clear();
    const float z = graph_.zoom;
    for (const Node& node : graph_.nodes) {
        NodeLayout& l = layout_[node.id];
        l.def = NodeLibrary::instance().find(node.type);
        std::vector<PortDef> outs;
        {
            std::vector<PortDef> ins;
            NodeLibrary::instance().portsOf(node, ins, outs, &graph_);
        }
        l.ins = visibleInputs(node, l.inVisible);
        l.outs = outs;
        // resolved types for colors: dynamic ports take the widest connected type
        int width = 0;
        for (size_t i = 0; i < l.ins.size(); ++i)
            if (const Link* link = graph_.linkTo(node.id, static_cast<int>(i)); link && l.ins[i].type == PortType::Dynamic)
                if (auto it = layout_.find(link->fromNode); it != layout_.end() && link->fromPort < static_cast<int>(it->second.outTypes.size()))
                    width = std::max(width, std::max(1, components(it->second.outTypes[static_cast<size_t>(link->fromPort)])));
        auto concrete = [&](PortType t) { return t == PortType::Dynamic ? vectorOf(width ? width : 1) : t; };
        for (const PortDef& p : l.ins) l.inTypes.push_back(concrete(p.type));
        for (const PortDef& p : l.outs) l.outTypes.push_back(concrete(p.type));

        // size (graph units)
        const std::string title = nodeTitle(node);
        float w = ImGui::CalcTextSize(title.c_str()).x + 30;
        int optionRows = 0;
        if (l.def && node.type != "property" && node.type != "util.custom")
            for (const OptionDef& o : l.def->options)
                if (!o.choices.empty() || !o.multiline) {
                    if (o.choices.empty() && (o.name == "Property" || o.name == "File" || o.name == "Input")) continue;
                    ++optionRows;
                    w = std::max(w, ImGui::CalcTextSize(o.name.c_str()).x + 130);
                }
        int visibleIns = 0;
        for (bool v : l.inVisible) visibleIns += v ? 1 : 0;
        const int rows = std::max(visibleIns, static_cast<int>(l.outs.size()));
        int row = 0;
        for (size_t i = 0; i < l.ins.size() || static_cast<int>(i) < rows; ++i) {
            float rw = 2 * kPad + 16;
            if (i < l.ins.size()) {
                rw += ImGui::CalcTextSize(l.ins[i].name.c_str()).x + 6;
                if (!graph_.linkTo(node.id, static_cast<int>(i))) rw += inlineWidth(l.ins[i], l.inTypes[i]);
            }
            if (static_cast<size_t>(row) < l.outs.size()) rw += ImGui::CalcTextSize(l.outs[static_cast<size_t>(row)].name.c_str()).x + 16;
            w = std::max(w, rw);
            if (i < l.ins.size() && !l.inVisible[i]) continue;
            ++row;
        }
        w = std::max(w, 130.0f);
        const float h = kHeader + static_cast<float>(optionRows) * kRow + static_cast<float>(rows) * kRow + 6;
        l.header = kHeader * z;
        l.min = toScreen(node.x, node.y);
        l.max = ImVec2(l.min.x + w * z, l.min.y + h * z);
        // pins
        const float firstRow = node.y + kHeader + static_cast<float>(optionRows) * kRow + kRow * 0.5f + 2;
        l.inPins.assign(l.ins.size(), ImVec2(-1e9f, -1e9f));
        int r = 0;
        for (size_t i = 0; i < l.ins.size(); ++i) {
            if (!l.inVisible[i]) continue;
            l.inPins[i] = toScreen(node.x, firstRow + static_cast<float>(r++) * kRow);
        }
        for (size_t i = 0; i < l.outs.size(); ++i) l.outPins.push_back(toScreen(node.x + w, firstRow + static_cast<float>(i) * kRow));
    }
}

GraphEditor::PinRef GraphEditor::pinAt(ImVec2 s) const {
    const float r = std::max(8.0f, kPin * 2.0f * graph_.zoom);
    for (auto it = graph_.nodes.rbegin(); it != graph_.nodes.rend(); ++it) {
        auto l = layout_.find(it->id);
        if (l == layout_.end()) continue;
        for (size_t i = 0; i < l->second.outPins.size(); ++i) {
            const ImVec2 p = l->second.outPins[i];
            if ((p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y) < r * r) return {it->id, static_cast<int>(i), true};
        }
        for (size_t i = 0; i < l->second.inPins.size(); ++i) {
            const ImVec2 p = l->second.inPins[i];
            if ((p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y) < r * r) return {it->id, static_cast<int>(i), false};
        }
    }
    return {};
}

NodeId GraphEditor::nodeAt(ImVec2 s) const {
    for (auto it = graph_.nodes.rbegin(); it != graph_.nodes.rend(); ++it) {
        auto l = layout_.find(it->id);
        if (l != layout_.end() && s.x >= l->second.min.x && s.x <= l->second.max.x && s.y >= l->second.min.y && s.y <= l->second.max.y) return it->id;
    }
    return kNoNode;
}

namespace {
ImVec2 bezier(ImVec2 p0, ImVec2 p1, ImVec2 p2, ImVec2 p3, float t) {
    const float u = 1 - t;
    const float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    return ImVec2(a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y);
}
void linkCurve(ImVec2 a, ImVec2 b, float zoom, ImVec2& c1, ImVec2& c2) {
    const float d = std::max(40.0f * zoom, std::abs(b.x - a.x) * 0.5f);
    c1 = ImVec2(a.x + d, a.y);
    c2 = ImVec2(b.x - d, b.y);
}
}  // namespace

int GraphEditor::linkAt(ImVec2 s) const {
    for (size_t i = 0; i < graph_.links.size(); ++i) {
        const Link& link = graph_.links[i];
        auto a = layout_.find(link.fromNode), b = layout_.find(link.toNode);
        if (a == layout_.end() || b == layout_.end() || link.fromPort >= static_cast<int>(a->second.outPins.size()) ||
            link.toPort >= static_cast<int>(b->second.inPins.size()))
            continue;
        const ImVec2 p0 = a->second.outPins[static_cast<size_t>(link.fromPort)], p3 = b->second.inPins[static_cast<size_t>(link.toPort)];
        ImVec2 p1, p2;
        linkCurve(p0, p3, graph_.zoom, p1, p2);
        for (int k = 0; k <= 24; ++k) {
            const ImVec2 p = bezier(p0, p1, p2, p3, static_cast<float>(k) / 24.0f);
            if ((p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y) < 36.0f) return static_cast<int>(i);
        }
    }
    return -1;
}

bool GraphEditor::drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width) {
    const float z = graph_.zoom;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fontSize = ImGui::GetFontSize();
    if (port.binding != Binding::None) {
        dl->AddText(nullptr, fontSize, ImVec2(at.x, at.y - fontSize * 0.5f), IM_COL32(150, 150, 160, 255), bindingLabel(port.binding));
        return false;
    }
    if (isMatrix(type) || type == PortType::DynamicMatrix) return false;
    bool c = false;
    ImGui::PushID(input);
    const float h = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - h * 0.5f));
    if (type == PortType::Texture2D) {
        ImGui::PushItemWidth(width * z);
        c = texturePicker("t", node.textures[input]);
        ImGui::PopItemWidth();
    } else {
        auto it = node.values.find(input);
        if (it == node.values.end()) it = node.values.emplace(input, port.value).first;
        std::array<float, 4>& v = it->second;
        if (port.color) {
            c = ImGui::ColorEdit4("##c", v.data(), ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel);
        } else if (type == PortType::Bool) {
            bool b = v[0] != 0;
            if (ImGui::Checkbox("##b", &b)) v[0] = b ? 1.0f : 0.0f, c = true;
        } else {
            const int n = std::max(1, components(type));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2 * z, 0));
            for (int k = 0; k < n; ++k) {
                if (k) ImGui::SameLine();
                ImGui::PushID(k);
                ImGui::SetNextItemWidth((kField - 2) * z);
                c |= ImGui::DragFloat("##v", &v[static_cast<size_t>(k)], 0.01f, 0.0f, 0.0f, "%.3g");
                ImGui::PopID();
            }
            ImGui::PopStyleVar();
        }
    }
    ImGui::PopID();
    return c;
}

void GraphEditor::drawNode(Node& node, NodeLayout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float z = graph_.zoom;
    const float fontSize = ImGui::GetFontSize();
    const bool selected = selection_.count(node.id) > 0;
    const std::string error = errorOf(node.id);
    const float rounding = 6.0f * z;
    dl->AddRectFilled(ImVec2(l.min.x + 3 * z, l.min.y + 4 * z), ImVec2(l.max.x + 3 * z, l.max.y + 4 * z), IM_COL32(0, 0, 0, 70), rounding);  // shadow
    dl->AddRectFilled(l.min, l.max, IM_COL32(38, 39, 44, 245), rounding);
    dl->AddRectFilled(l.min, ImVec2(l.max.x, l.min.y + l.header), headerColor(l.def), rounding, ImDrawFlags_RoundTop);
    const std::string title = nodeTitle(node);
    dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, l.min.y + (l.header - fontSize) * 0.5f), IM_COL32(240, 240, 240, 255), title.c_str());
    if (previewedNode_ == node.id) dl->AddCircleFilled(ImVec2(l.max.x - 10 * z, l.min.y + l.header * 0.5f), 4 * z, IM_COL32(120, 220, 255, 255));
    const ImU32 border = !error.empty() ? IM_COL32(235, 70, 70, 255) : selected ? IM_COL32(255, 200, 70, 255) : IM_COL32(20, 20, 24, 255);
    dl->AddRect(l.min, l.max, border, rounding, (selected || !error.empty() ? 2.0f : 1.0f) * std::max(z, 0.6f));

    ImGui::PushID(static_cast<int>(node.id));
    bool c = false;
    std::string valueEdit;  // an inline value was edited: the reference of its live slot
    const bool widgets = z >= 0.45f;
    // options on the node (choices, short texts)
    float y = l.min.y + l.header;
    if (l.def && node.type != "property" && node.type != "util.custom") {
        for (const OptionDef& o : l.def->options) {
            if (o.multiline || (o.choices.empty() && (o.name == "Property" || o.name == "File" || o.name == "Input"))) continue;
            const float cy = y + kRow * z * 0.5f;
            dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, cy - fontSize * 0.5f), IM_COL32(170, 170, 180, 255), o.name.c_str());
            if (widgets) {
                const float labelW = ImGui::CalcTextSize(o.name.c_str()).x + 12 * z;
                ImGui::SetCursorScreenPos(ImVec2(l.min.x + kPad * z + labelW, cy - ImGui::GetFrameHeight() * 0.5f));
                ImGui::SetNextItemWidth(std::max(40.0f * z, l.max.x - l.min.x - 2 * kPad * z - labelW));
                ImGui::PushID(o.name.c_str());
                if (!o.choices.empty()) {
                    int& v = node.choices[o.name];
                    v = std::clamp(v, 0, static_cast<int>(o.choices.size()) - 1);
                    if (ImGui::BeginCombo("##o", o.choices[static_cast<size_t>(v)].c_str())) {
                        for (size_t i = 0; i < o.choices.size(); ++i)
                            if (ImGui::Selectable(o.choices[i].c_str(), static_cast<int>(i) == v)) v = static_cast<int>(i), c = true;
                        ImGui::EndCombo();
                    }
                } else {
                    auto it = node.texts.find(o.name);
                    if (it == node.texts.end()) it = node.texts.emplace(o.name, o.defaultText).first;
                    c |= inputString("##t", it->second);
                }
                ImGui::PopID();
            }
            y += kRow * z;
        }
    }
    // ports
    for (size_t i = 0; i < l.ins.size(); ++i) {
        if (!l.inVisible[i]) continue;
        const ImVec2 p = l.inPins[i];
        const bool linked = graph_.linkTo(node.id, static_cast<int>(i)) != nullptr;
        const ImU32 col = typeColor(l.inTypes[i]);
        if (linked) dl->AddCircleFilled(p, kPin * z, col);
        else dl->AddCircle(p, kPin * z, col, 0, 1.5f * std::max(z, 0.6f));
        dl->AddText(nullptr, fontSize, ImVec2(p.x + 10 * z, p.y - fontSize * 0.5f), IM_COL32(215, 215, 220, 255), l.ins[i].name.c_str());
        if (!linked && widgets) {
            const float x = p.x + 10 * z + ImGui::CalcTextSize(l.ins[i].name.c_str()).x + 6 * z;
            if (drawInlineValue(node, static_cast<int>(i), l.ins[i], l.inTypes[i], ImVec2(x, p.y), inlineWidth(l.ins[i], l.inTypes[i])))
                valueEdit = l.inTypes[i] == PortType::Texture2D ? "_Tex" + std::to_string(node.id) + "_" + std::to_string(i)
                                                                 : liveReference(node.id, static_cast<int>(i));
        }
    }
    for (size_t i = 0; i < l.outs.size(); ++i) {
        const ImVec2 p = l.outPins[i];
        const ImU32 col = typeColor(l.outTypes[i]);
        bool linked = false;
        for (const Link& link : graph_.links)
            if (link.fromNode == node.id && link.fromPort == static_cast<int>(i)) linked = true;
        if (linked) dl->AddCircleFilled(p, kPin * z, col);
        else dl->AddCircle(p, kPin * z, col, 0, 1.5f * std::max(z, 0.6f));
        const float tw = ImGui::CalcTextSize(l.outs[i].name.c_str()).x;
        dl->AddText(nullptr, fontSize, ImVec2(p.x - 10 * z - tw, p.y - fontSize * 0.5f), IM_COL32(215, 215, 220, 255), l.outs[i].name.c_str());
    }
    ImGui::PopID();
    if (c) changed();
    else if (!valueEdit.empty()) valueChanged(valueEdit);
}

void GraphEditor::drawCanvas() {
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(28, 29, 33, 255));
    ImGui::BeginChild("canvas", ImVec2(0, 0), ImGuiChildFlags_None, flags);
    ImGui::PopStyleColor();
    canvasMin_ = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    canvasMax_ = ImVec2(canvasMin_.x + avail.x, canvasMin_.y + avail.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float z = graph_.zoom;

    // grid
    const float step = 20.0f * z;
    if (step > 4.0f) {
        const float ox = std::fmod(-graph_.viewX * z, step), oy = std::fmod(-graph_.viewY * z, step);
        int k = static_cast<int>(std::floor(graph_.viewX / 20.0f));
        for (float x = canvasMin_.x + ox; x < canvasMax_.x; x += step, ++k)
            dl->AddLine(ImVec2(x, canvasMin_.y), ImVec2(x, canvasMax_.y), k % 5 == 0 ? IM_COL32(48, 49, 55, 255) : IM_COL32(36, 37, 42, 255));
        k = static_cast<int>(std::floor(graph_.viewY / 20.0f));
        for (float y = canvasMin_.y + oy; y < canvasMax_.y; y += step, ++k)
            dl->AddLine(ImVec2(canvasMin_.x, y), ImVec2(canvasMax_.x, y), k % 5 == 0 ? IM_COL32(48, 49, 55, 255) : IM_COL32(36, 37, 42, 255));
    }

    // text and widgets at the zoomed size
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * z);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3 * z, 1 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(3 * z, 2 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3 * z);
    // sizes are measured at zoom 1 (graph units)
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase);
    layoutNodes();
    ImGui::PopFont();

    // links (behind the nodes)
    const ImVec2 mouse = io.MousePos;
    const bool canvasHovered = ImGui::IsWindowHovered() && mouse.x >= canvasMin_.x && mouse.y >= canvasMin_.y && mouse.x < canvasMax_.x &&
                               mouse.y < canvasMax_.y;
    hoveredLink_ = canvasHovered && drag_ == Drag::None ? linkAt(mouse) : -1;
    for (size_t i = 0; i < graph_.links.size(); ++i) {
        const Link& link = graph_.links[i];
        auto a = layout_.find(link.fromNode), b = layout_.find(link.toNode);
        if (a == layout_.end() || b == layout_.end() || link.fromPort >= static_cast<int>(a->second.outPins.size()) ||
            link.toPort >= static_cast<int>(b->second.inPins.size()) || !b->second.inVisible[static_cast<size_t>(link.toPort)])
            continue;
        const ImVec2 p0 = a->second.outPins[static_cast<size_t>(link.fromPort)], p3 = b->second.inPins[static_cast<size_t>(link.toPort)];
        ImVec2 p1, p2;
        linkCurve(p0, p3, z, p1, p2);
        const bool hot = static_cast<int>(i) == hoveredLink_;
        dl->AddBezierCubic(p0, p1, p2, p3, typeColor(a->second.outTypes[static_cast<size_t>(link.fromPort)], hot ? 255 : 200),
                           (hot ? 3.5f : 2.2f) * std::max(z, 0.5f));
    }
    if (drag_ == Drag::Link && dragPin_.valid()) {
        auto l = layout_.find(dragPin_.node);
        if (l != layout_.end()) {
            const ImVec2 pin = dragPin_.output ? l->second.outPins[static_cast<size_t>(dragPin_.port)] : l->second.inPins[static_cast<size_t>(dragPin_.port)];
            const PortType t = dragPin_.output ? l->second.outTypes[static_cast<size_t>(dragPin_.port)] : l->second.inTypes[static_cast<size_t>(dragPin_.port)];
            const ImVec2 a = dragPin_.output ? pin : mouse, b = dragPin_.output ? mouse : pin;
            ImVec2 p1, p2;
            linkCurve(a, b, z, p1, p2);
            dl->AddBezierCubic(a, p1, p2, b, typeColor(t), 2.5f * std::max(z, 0.5f));
        }
    }

    // nodes, in order (the last is on top)
    for (Node& node : graph_.nodes) {
        auto it = layout_.find(node.id);
        if (it == layout_.end()) continue;
        const NodeLayout& l = it->second;
        if (l.max.x < canvasMin_.x || l.min.x > canvasMax_.x || l.max.y < canvasMin_.y || l.min.y > canvasMax_.y) continue;  // off screen
        drawNode(node, it->second);
    }
    ImGui::PopStyleVar(3);
    ImGui::PopFont();

    // node tooltips (descriptions / errors)
    const bool overWidget = ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
    const NodeId hoveredNode = canvasHovered ? nodeAt(mouse) : kNoNode;
    if (hoveredNode && !overWidget && drag_ == Drag::None) {
        const NodeLayout& l = layout_[hoveredNode];
        const std::string error = errorOf(hoveredNode);
        if (mouse.y < l.min.y + l.header || !error.empty()) {
            if (ImGui::BeginTooltip()) {
                if (l.def) ImGui::TextUnformatted(l.def->description.c_str());
                if (!error.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", error.c_str());
                ImGui::EndTooltip();
            }
        }
    }

    // ---- mouse
    if (canvasHovered && !overWidget) {
        if (io.MouseWheel != 0) {  // zoom around the cursor
            const ImVec2 before = toGraph(mouse);
            graph_.zoom = std::clamp(graph_.zoom * (io.MouseWheel > 0 ? 1.12f : 1.0f / 1.12f), 0.2f, 2.5f);
            graph_.viewX = before.x - (mouse.x - canvasMin_.x) / graph_.zoom;
            graph_.viewY = before.y - (mouse.y - canvasMin_.y) / graph_.zoom;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImGui::SetWindowFocus();
            dragStart_ = mouse;
            const PinRef pin = pinAt(mouse);
            if (pin.valid()) {
                drag_ = Drag::Link;
                dragPin_ = pin;
                if (!pin.output) {  // dragging a connected input picks its link up
                    if (const Link* link = graph_.linkTo(pin.node, pin.port)) {
                        dragPin_ = {link->fromNode, link->fromPort, true};
                        graph_.disconnectInput(pin.node, pin.port);
                        changed();
                    }
                }
            } else if (hoveredLink_ >= 0 && io.KeyAlt) {
                graph_.links.erase(graph_.links.begin() + hoveredLink_);
                changed();
            } else if (hoveredNode) {
                if (io.KeyCtrl || io.KeyShift) {
                    if (!selection_.erase(hoveredNode)) selection_.insert(hoveredNode);
                } else if (!selection_.count(hoveredNode)) {
                    selection_ = {hoveredNode};
                }
                inspectorTab_ = InspectorTab::Node;
                // bring to front
                auto it = std::find_if(graph_.nodes.begin(), graph_.nodes.end(), [&](const Node& n) { return n.id == hoveredNode; });
                if (it != graph_.nodes.end()) std::rotate(it, it + 1, graph_.nodes.end());
                drag_ = Drag::Nodes;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    if (const Node* n = graph_.find(hoveredNode); n && n->type == "property") {
                        selectedProperty_ = n->texts.count("Property") ? n->texts.at("Property") : std::string();
                        inspectorTab_ = InspectorTab::Property;
                    }
            } else {
                if (!io.KeyCtrl && !io.KeyShift) selection_.clear();
                drag_ = io.KeyAlt ? Drag::Pan : Drag::Box;
            }
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) drag_ = Drag::Pan;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            dragStart_ = mouse;
            rightDragged_ = false;
        }
    }
    // dragging
    if (drag_ == Drag::Nodes && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        for (NodeId id : selection_)
            if (Node* n = graph_.find(id)) {
                n->x += io.MouseDelta.x / graph_.zoom;
                n->y += io.MouseDelta.y / graph_.zoom;
            }
        if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) {
            pendingCommit_ = true;
            ++revision_;  // positions are saved too (no recompile needed)
        }
    }
    if (drag_ == Drag::Pan || (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f) && canvasHovered) || (rightDragged_ && ImGui::IsMouseDown(ImGuiMouseButton_Right))) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) rightDragged_ = true;
        graph_.viewX -= io.MouseDelta.x / graph_.zoom;
        graph_.viewY -= io.MouseDelta.y / graph_.zoom;
    }
    if (drag_ == Drag::Box) {
        const ImVec2 a(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y)), b(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y));
        dl->AddRectFilled(a, b, IM_COL32(90, 150, 255, 40));
        dl->AddRect(a, b, IM_COL32(90, 150, 255, 200));
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            for (const auto& [id, l] : layout_)
                if (l.max.x >= a.x && l.min.x <= b.x && l.max.y >= a.y && l.min.y <= b.y) selection_.insert(id);
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (drag_ == Drag::Link && dragPin_.valid()) {
            const PinRef target = pinAt(mouse);
            if (target.valid() && target.output != dragPin_.output) {
                std::string why;
                const bool ok = dragPin_.output ? graph_.connect(dragPin_.node, dragPin_.port, target.node, target.port, &why)
                                                : graph_.connect(target.node, target.port, dragPin_.node, dragPin_.port, &why);
                if (ok) changed();
                else if (!why.empty()) logWarn("{}", trf("Cannot connect: {}", why));
            } else if (!target.valid() && canvasHovered) {
                // dropped on empty space: pick a node to connect
                openSearch_ = true;
                searchGraphPos_ = toGraph(mouse);
                searchPin_ = dragPin_;
            }
        }
        drag_ = Drag::None;
        dragPin_ = {};
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle) && drag_ == Drag::Pan) drag_ = Drag::None;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!rightDragged_ && canvasHovered && !overWidget) {
            if (hoveredNode) {
                if (!selection_.count(hoveredNode)) selection_ = {hoveredNode};
                ImGui::OpenPopup("nodeMenu");
            } else if (hoveredLink_ >= 0) {
                ImGui::OpenPopup("linkMenu");
            } else {
                openSearch_ = true;
                searchGraphPos_ = toGraph(mouse);
                searchPin_ = {};
            }
        }
        rightDragged_ = false;
    }
    static int menuLink = -1;
    if (ImGui::IsPopupOpen("linkMenu") && menuLink < 0) menuLink = hoveredLink_;
    if (ImGui::BeginPopup("linkMenu")) {
        if (ImGui::MenuItem(tr("Delete link")) && menuLink >= 0 && menuLink < static_cast<int>(graph_.links.size())) {
            graph_.links.erase(graph_.links.begin() + menuLink);
            changed();
        }
        ImGui::EndPopup();
    } else {
        menuLink = -1;
    }
    if (ImGui::BeginPopup("nodeMenu")) {
        if (ImGui::MenuItem(tr("Copy"), "Ctrl+C")) copySelection();
        if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicateSelection();
        if (ImGui::MenuItem(tr("Preview this node"), nullptr, previewSelected_ && selection_.size() == 1)) {
            previewSelected_ = !previewSelected_ || selection_.size() != 1;
            requestCompile();
        }
        if (ImGui::MenuItem(tr("Disconnect all"))) {
            for (NodeId id : selection_)
                graph_.links.erase(std::remove_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.fromNode == id || l.toNode == id; }),
                                   graph_.links.end());
            changed();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelection();
        ImGui::EndPopup();
    }

    // properties dropped from the blackboard
    if (ImGui::BeginDragDropTargetCustom(ImRect(canvasMin_, canvasMax_), ImGui::GetID("canvasDrop"))) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("SG_PROPERTY")) {
            const NodeId id = addNode("property", toGraph(mouse));
            graph_.find(id)->texts["Property"] = static_cast<const char*>(p->Data);
            changed();
        }
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("SG_ENGINE")) {
            const NodeId id = addNode("engine", toGraph(mouse));
            graph_.find(id)->texts["Input"] = static_cast<const char*>(p->Data);
            changed();
        }
        ImGui::EndDragDropTarget();
    }

    // ---- keys
    if (focused_ && !io.WantTextInput) {
        const ImVec2 at = canvasHovered ? toGraph(mouse) : toGraph(ImVec2((canvasMin_.x + canvasMax_.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f));
        if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) deleteSelection();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelection();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false)) {
            copySelection();
            deleteSelection();
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) paste(at);
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelection();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
            for (const Node& n : graph_.nodes) selection_.insert(n.id);
        if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)) undo();
        if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y, false) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)))) redo();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) save();
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) frameNodes(!selection_.empty());
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            openSearch_ = true;
            searchGraphPos_ = at;
            searchPin_ = {};
        }
    }

    drawPreviewOverlay(canvasMin_, canvasMax_);
    ImGui::EndChild();
}

// ==================================================================================== node search

void GraphEditor::drawSearchPopup() {
    if (openSearch_) {
        ImGui::OpenPopup("##sgsearch");
        openSearch_ = false;
        searchText_.clear();
        searchIndex_ = 0;
        ImGui::SetNextWindowPos(ImGui::GetIO().MousePos);
    }
    ImGui::SetNextWindowSize(ImVec2(340, 420));
    if (!ImGui::BeginPopup("##sgsearch")) return;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    if (inputString("##q", searchText_)) searchIndex_ = 0;
    if (ImGui::IsItemHovered() || ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();

    // what the pending link needs
    PortType pinType = PortType::Float;
    bool filterByPin = false;
    if (searchPin_.valid()) {
        auto l = layout_.find(searchPin_.node);
        if (l != layout_.end()) {
            pinType = searchPin_.output ? l->second.outTypes[static_cast<size_t>(searchPin_.port)] : l->second.inTypes[static_cast<size_t>(searchPin_.port)];
            filterByPin = true;
        }
    }
    struct Entry {
        const NodeDef* def = nullptr;
        const Property* property = nullptr;
        const EngineInput* engine = nullptr;
        int score = 0;
        std::string label() const { return property ? property->name : engine ? engine->group + " " + engine->name : def->name; }
        std::string key() const { return property ? property->id : engine ? engine->id : def->id; }
        std::string category() const { return property ? tr("Properties") : engine ? std::string(tr("Engine Inputs")) : def->category; }
    };
    std::vector<Entry> entries;
    const std::string q = lower(searchText_);
    for (const NodeDef& def : NodeLibrary::instance().all()) {
        if (def.hidden || def.id.rfind("vfx.", 0) == 0) continue;  // VFX Graph nodes (package me.vfx) are not shader nodes
        if (filterByPin) {
            Node sample;
            sample.type = def.id;
            for (const OptionDef& o : def.options)
                if (o.choices.empty()) sample.texts[o.name] = o.defaultText;
            if (!hasCompatiblePort(def, sample, pinType, searchPin_.output)) continue;
        }
        int score = 0;
        if (!q.empty()) {
            const std::string name = lower(def.name);
            if (name.rfind(q, 0) == 0) score = 100;
            else if (name.find(q) != std::string::npos) score = 60;
            else if (lower(def.category).find(q) != std::string::npos) score = 20;
            else
                for (const std::string& k : def.keywords)
                    if (lower(k).find(q) != std::string::npos) score = std::max(score, 40);
            if (!score) continue;
        }
        entries.push_back({&def, nullptr, nullptr, score});
    }
    for (const Property& p : graph_.properties) {
        if (!q.empty() && lower(p.name).find(q) == std::string::npos) continue;
        entries.push_back({nullptr, &p, nullptr, q.empty() ? 0 : 80});
    }
    for (const EngineInput& e : engineInputs()) {
        if (filterByPin && !(searchPin_.output ? false : canConnect(e.type, pinType))) continue;
        int score = 0;
        if (!q.empty()) {
            const std::string name = lower(e.group + " " + e.name);
            if (name.rfind(q, 0) == 0) score = 90;
            else if (name.find(q) != std::string::npos) score = 50;
            else continue;
        }
        entries.push_back({nullptr, nullptr, &e, score});
    }
    if (!q.empty())
        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.score > b.score; });

    auto create = [&](const Entry& e) {
        NodeId id = kNoNode;
        if (e.property) {
            id = addNode("property", searchGraphPos_);
            graph_.find(id)->texts["Property"] = e.property->id;
        } else if (e.engine) {
            id = addNode("engine", searchGraphPos_);
            graph_.find(id)->texts["Input"] = e.engine->id;
        } else {
            id = addNode(e.def->id, searchGraphPos_);
        }
        if (searchPin_.valid()) {
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*graph_.find(id), ins, outs, &graph_);
            if (searchPin_.output) {
                for (size_t i = 0; i < ins.size(); ++i)
                    if (canConnect(pinType, ins[i].type) && graph_.connect(searchPin_.node, searchPin_.port, id, static_cast<int>(i))) break;
            } else {
                for (size_t i = 0; i < outs.size(); ++i)
                    if (canConnect(outs[i].type, pinType) && graph_.connect(id, static_cast<int>(i), searchPin_.node, searchPin_.port)) break;
                // the new node goes to the left of the input it feeds
                graph_.find(id)->x -= 220;
            }
        }
        changed();
        ImGui::CloseCurrentPopup();
    };

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) searchIndex_ = std::min(searchIndex_ + 1, static_cast<int>(entries.size()) - 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) searchIndex_ = std::max(searchIndex_ - 1, 0);
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);

    ImGui::BeginChild("results");
    if (q.empty()) {
        // browse by category
        std::map<std::string, std::vector<const Entry*>> byCategory;
        for (const Entry& e : entries) byCategory[e.category()].push_back(&e);
        for (const auto& [category, list] : byCategory) {
            if (!ImGui::TreeNodeEx(category.c_str(), filterByPin ? ImGuiTreeNodeFlags_DefaultOpen : 0)) continue;
            for (const Entry* e : list) {
                const std::string label = e->label() + "##" + e->key();
                if (ImGui::Selectable(label.c_str())) create(*e);
                if (e->def && ImGui::IsItemHovered() && !e->def->description.empty()) ImGui::SetTooltip("%s", e->def->description.c_str());
            }
            ImGui::TreePop();
        }
    } else {
        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            const std::string label = e.label() + "##" + e.key();
            const bool current = static_cast<int>(i) == searchIndex_;
            if (ImGui::Selectable(label.c_str(), current) || (current && enter)) {
                create(e);
                break;
            }
            if (current) ImGui::SetScrollHereY();
            ImGui::SameLine(220);
            ImGui::TextDisabled("%s", e.property ? tr("Property") : e.engine ? tr("Engine Inputs") : e.def->category.c_str());
            if (e.def && ImGui::IsItemHovered() && !e.def->description.empty()) ImGui::SetTooltip("%s", e.def->description.c_str());
        }
        if (entries.empty()) ImGui::TextDisabled("%s", tr("Nothing found."));
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

// ==================================================================================== preview, code, close

void GraphEditor::drawPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax) {
    const float size = previewSize_;
    const ImVec2 at(canvasMax.x - size - 12, canvasMax.y - size - 40);
    if (at.x < canvasMin.x + 40 || at.y < canvasMin.y + 40) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(at.x - 6, at.y - 28), ImVec2(at.x + size + 6, at.y + size + 30), IM_COL32(22, 22, 26, 235), 6.0f);
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - 24));
    ImGui::TextUnformatted(previewedNode_ ? tr("Preview (node)") : tr("Main Preview"));
    ImGui::SetCursorScreenPos(at);
    if (previewReady_) preview_.draw(ImVec2(size, size));
    else ImGui::Dummy(ImVec2(size, size));
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + size + 4));
    int shape = static_cast<int>(preview_.shape);
    const char* shapes[] = {tr("Sphere"), tr("Cube"), tr("Plane")};
    ImGui::SetNextItemWidth(size * 0.5f);
    if (ImGui::Combo("##shape", &shape, shapes, 3)) preview_.shape = static_cast<Preview::Shape>(shape);
    ImGui::SameLine();
    if (ImGui::SmallButton("-")) previewSize_ = std::max(120.0f, previewSize_ - 40);
    ImGui::SameLine();
    if (ImGui::SmallButton("+")) previewSize_ = std::min(520.0f, previewSize_ + 40);
    if (resultValid_ && !result_.ok) {
        dl->AddRectFilled(at, ImVec2(at.x + size, at.y + 22), IM_COL32(150, 40, 40, 220));
        dl->AddText(ImVec2(at.x + 6, at.y + 3), IM_COL32(255, 255, 255, 255), tr("errors: showing the last working version"));
    }
}

void GraphEditor::renderOffscreen(VkCommandBuffer cmd, uint32_t frameIndex, float time) {
    if (previewReady_) preview_.renderOffscreen(cmd, frameIndex, time);
}

void GraphEditor::drawCodeWindow() {
    if (!showCode_) return;
    ImGui::SetNextWindowSize(ImVec2(760, 640), ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Generated code")) + ": " + name_ + windowId_ + "code";
    if (ImGui::Begin(title.c_str(), &showCode_)) {
        if (ImGui::Button(tr("Copy"))) ImGui::SetClipboardText(result_.source.c_str());
        ImGui::SameLine();
        ::me::editor::ui::hint(tr("Slang, compiled with the engine's shader library (packages/me.render.universal/shaders/lib)."));
        ImGui::PushFont(ImGui::GetIO().Fonts->Fonts.Size > 1 ? ImGui::GetIO().Fonts->Fonts[1] : nullptr, 0.0f);
        std::string text = result_.source;
        ImGui::InputTextMultiline("##code", text.data(), text.size() + 1, ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
        ImGui::PopFont();
    }
    ImGui::End();
}

void GraphEditor::drawClosePrompt() {
    const std::string id = std::string(tr("Unsaved shader graph")) + windowId_ + "close";
    if (closePrompt_) {
        ImGui::OpenPopup(id.c_str());
        closePrompt_ = false;
    }
    if (ImGui::BeginPopupModal(id.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(trf("Save the changes to {}?", name_).c_str());
        if (ImGui::Button(tr("Save"), ImVec2(110, 0))) {
            if (save()) open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Don't save"), ImVec2(110, 0))) {
            open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Cancel"), ImVec2(110, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace me::shadergraph
