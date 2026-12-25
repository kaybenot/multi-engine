#include "GraphEditor.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "CustomNodes.h"
#include "Subgraph.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/StandardLit.h"
#include "me/render/SceneRenderer.h"

namespace me::shadergraph {
namespace fs = std::filesystem;
using json = nlohmann::json;
using editor::tr;
using editor::trf;

namespace {

constexpr float kField = 46.0f;  // one number field of an inline value

ImU32 typeColor(PortType t, int alpha = 255) {
    using editor::ui::Port;
    Port port = Port::Other;
    switch (t) {
        case PortType::Float: port = Port::Scalar; break;
        case PortType::Vec2: port = Port::Vector2; break;
        case PortType::Vec3: port = Port::Vector3; break;
        case PortType::Vec4: port = Port::Vector4; break;
        case PortType::Bool: port = Port::Boolean; break;
        case PortType::Mat2:
        case PortType::Mat3:
        case PortType::Mat4:
        case PortType::DynamicMatrix: port = Port::Matrix; break;
        case PortType::Texture2D: port = Port::Texture; break;
        default: break;
    }
    return editor::ui::portColor(port, static_cast<float>(alpha) / 255.0f);
}

// The header of a node, by its category (the title on it is drawn in Role::OnFill).
ImU32 headerColor(const NodeDef* def) {
    using editor::ui::Hue;
    using editor::ui::hueFill;
    if (!def) return hueFill(Hue::Red);
    const std::string& c = def->category;
    auto starts = [&](const char* p) { return c.rfind(p, 0) == 0; };
    if (starts("Master")) return hueFill(Hue::Coral);
    if (starts("Properties")) return hueFill(Hue::Blue);
    if (starts("Input")) return hueFill(Hue::Blue);
    if (starts("Math")) return hueFill(Hue::Green);
    if (starts("Artistic")) return hueFill(Hue::Violet);
    if (starts("Procedural")) return hueFill(Hue::Amber);
    if (starts("UV")) return hueFill(Hue::Teal);
    if (starts("Channel")) return hueFill(Hue::Sand);
    if (starts("Custom")) return hueFill(Hue::Pink);
    return hueFill(Hue::Gray);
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

float inlineWidth(const PortDef& p, PortType t) {
    if (p.binding != Binding::None) return ImGui::CalcTextSize(bindingLabel(p.binding)).x + 8;
    if (t == PortType::Texture2D) return 96;
    if (isMatrix(t) || t == PortType::DynamicMatrix) return 0;
    if (p.color || t == PortType::Bool) return 26;
    return kField * static_cast<float>(std::max(1, components(t)));
}

bool hasCompatiblePort(const Node& sample, PortType type, bool needInput) {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(sample, ins, outs);
    for (const PortDef& p : needInput ? ins : outs)
        if (needInput ? canConnect(type, p.type) : canConnect(p.type, type)) return true;
    return false;
}

constexpr const char* kClipboardTag = "MultiEngineShaderGraph:";

}  // namespace

// ==================================================================================== lifetime

GraphEditor::GraphEditor(editor::EditorContext& context, AssetId asset) : context_(context), asset_(asset) {
    document_.bind({.snapshot = [this] { return toJson(graph_); },
                    .restore = [this](const nlohmann::json& j) { restore(j); },
                    .save = [this](std::string* error) { return write(error); }});
    document_.recoverable("ShaderGraph", [this] { return path_; });
    if (const AssetInfo* info = context_.assets().find(asset)) {
        path_ = info->path;
        name_ = editor::pathToUtf8(info->path.stem());
    }
    windowId_ = "###sg" + AssetDatabase::idToString(asset);
    render::AssetLoader loader = render::defaultAssetLoader(context_.assets());
    previewReady_ = preview_.init(context_.renderer().device(), loader);
}

GraphEditor::~GraphEditor() { preview_.shutdown(); }

bool GraphEditor::load(std::string* error) {
    if (!loadGraph(path_, graph_, error)) return false;
    document_.opened();
    revision_ = 1;
    requestCompile();
    compileAt_ = 0;  // right away
    return true;
}

bool GraphEditor::save() { return document_.save(); }

bool GraphEditor::write(std::string* error) {
    std::string why;
    if (!saveGraph(path_, graph_, &why)) {
        if (error) *error = trf("Cannot save {}: {}", name_, why);
        return false;
    }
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
    document_.changed();
    requestCompile();
}

void GraphEditor::valueChanged(const std::string& reference) {
    ++revision_;
    document_.changed();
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

void GraphEditor::commitUndo() { document_.undoStack().commit(); }

void GraphEditor::restore(json doc) {
    const editor::CanvasView v = view();  // the view is not part of undo
    fromJson(doc, graph_);
    setView(v);
    canvas_.selection().clear();
    ++revision_;
    requestCompile();
}

void GraphEditor::undo() { document_.undo(); }

void GraphEditor::redo() { document_.redo(); }

// ==================================================================================== actions

NodeId GraphEditor::addNode(const std::string& type, ImVec2 graphPos) {
    const NodeId id = graph_.add(type, graphPos.x, graphPos.y);
    canvas_.selection() = {id};
    changed();
    return id;
}

void GraphEditor::deleteNodes(const std::set<editor::CanvasNodeId>& nodes) {
    bool any = false;
    for (NodeId id : std::set<NodeId>(nodes)) {  // a copy: `nodes` may be the selection
        const Node* n = graph_.find(id);
        const NodeDef* def = n ? NodeLibrary::instance().find(n->type) : nullptr;
        if (!n || (def && !def->removable)) continue;
        graph_.remove(id);
        any = true;
    }
    canvas_.selection().clear();
    if (any) changed();
}

void GraphEditor::copyNodes(const std::set<editor::CanvasNodeId>& nodes) {
    Graph temp;
    for (NodeId id : nodes) {
        const Node* n = graph_.find(id);
        const NodeDef* def = n ? NodeLibrary::instance().find(n->type) : nullptr;
        if (n && (!def || def->removable)) temp.nodes.push_back(*n);
    }
    for (const Link& l : graph_.links)
        if (nodes.count(l.fromNode) && nodes.count(l.toNode)) temp.links.push_back(l);
    if (temp.nodes.empty()) return;
    json j = toJson(temp);
    j.erase("properties");
    editor::copyGraphClipboard(kClipboardTag, j);
}

std::set<editor::CanvasNodeId> GraphEditor::paste(float x, float y) {
    json j;
    if (!editor::readGraphClipboard(kClipboardTag, j)) return {};
    Graph pasted;
    j["properties"] = toJson(graph_)["properties"];  // property nodes keep pointing at this graph's properties
    if (!fromJson(j, pasted)) return {};
    // fromJson adds master nodes when missing: skip them
    float minX = 1e9f, minY = 1e9f;
    for (const Node& n : pasted.nodes)
        if (n.type != "master.vertex" && n.type != "master.fragment") {
            minX = std::min(minX, n.x);
            minY = std::min(minY, n.y);
        }
    std::map<NodeId, NodeId> remap;
    std::set<editor::CanvasNodeId> added;
    for (const Node& n : pasted.nodes) {
        if (n.type == "master.vertex" || n.type == "master.fragment") continue;
        Node copy = n;
        copy.id = graph_.nextId++;
        copy.x = x + (n.x - minX);
        copy.y = y + (n.y - minY);
        remap[n.id] = copy.id;
        added.insert(copy.id);
        graph_.nodes.push_back(std::move(copy));
    }
    for (const Link& l : pasted.links)
        if (remap.count(l.fromNode) && remap.count(l.toNode)) graph_.links.push_back({remap[l.fromNode], l.fromPort, remap[l.toNode], l.toPort});
    if (!remap.empty()) changed();
    return added;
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
        previewedNode_ = previewSelected_ && canvas_.selection().size() == 1 ? *canvas_.selection().begin() : kNoNode;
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
    const std::string title = document_.title((std::string(tr("Shader Graph")) + ": " + name_).c_str(), windowId_.c_str() + 3);  // (windowId_: "###...")
    bool open = true;
    const bool visible = ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    document_.handleShortcuts();  // the graph's undo stack for this window (Ctrl+Z / Ctrl+Y), Ctrl+S
    focused_ = visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!open) document_.guard([this] { open_ = false; });  // unsaved changes: asked about first
    if (visible) {
        drawToolbar();
        const float left = 270.0f;
        ImGui::BeginChild("side", ImVec2(left, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
        drawBlackboard();
        drawEngineInputs();
        drawInspector();
        ImGui::EndChild();
        ImGui::SameLine(0, 2);
        editor::CanvasView v = view();
        canvas_.draw(*this, v, focused_);
        setView(v);
    }
    ImGui::End();
    drawSearchPopup();
    drawCodeWindow();
    document_.drawGuard();
    // one undo step per finished interaction
    if (document_.undoStack().pending() && !ImGui::IsAnyItemActive() && !canvas_.interacting()) commitUndo();
    return open_;
}

void GraphEditor::drawToolbar() {
    if (me::editor::ui::button(tr("Save"))) save();
    ImGui::SameLine();
    ImGui::BeginDisabled(!document_.canUndo());
    if (me::editor::ui::button(tr("Undo"))) undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!document_.canRedo());
    if (me::editor::ui::button(tr("Redo"))) redo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (me::editor::ui::button(tr("Show generated code"))) showCode_ = true;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Preview selected node"), &previewSelected_)) requestCompile();
    ImGui::SetItemTooltip("%s", tr("The preview shows the first output of the selected node instead of the whole material."));
    ImGui::SameLine(0, 20);
    // status
    if (compiler_.busy() || compileRequested_) {
        ImGui::TextDisabled("%s", tr("compiling..."));
    } else if (resultValid_ && result_.ok) {
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Good),
                           "%s", trf("OK: {} properties, {} textures", graph_.properties.size(), result_.shader.textureCount).c_str());
    } else if (resultValid_) {
        const size_t count = nodeErrors_.size() + graphErrors_.size();
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", trf("{} errors", count).c_str());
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
            canvas_.selection() = {nodeErrors_.begin()->first};
            editor::CanvasView v = view();
            canvas_.frame(v, true);
            setView(v);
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
            const NodeId id = addNode("engine", canvas_.center(view()));
            graph_.find(id)->texts["Input"] = e.id;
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
    if (me::editor::ui::smallButton("+")) ImGui::OpenPopup("addProperty");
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
        if (me::editor::ui::button(tr(label))) inspectorTab_ = which;
        if (active) ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::BeginChild("inspectorBody");
    switch (inspectorTab_) {
        case InspectorTab::Graph: drawGraphSettings(); break;
        case InspectorTab::Node: {
            Node* node = canvas_.selection().size() == 1 ? graph_.find(*canvas_.selection().begin()) : nullptr;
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

void GraphEditor::drawSubgraphSettings() {
    ImGui::SeparatorText(tr("Outputs"));
    bool c = false;
    int remove = -1, moveFrom = -1, moveBy = 0;
    static const PortType types[] = {PortType::Float, PortType::Vec2, PortType::Vec3, PortType::Vec4, PortType::Bool, PortType::Texture2D};
    for (size_t i = 0; i < graph_.outputs.size(); ++i) {
        SubgraphOutput& o = graph_.outputs[i];
        ImGui::PushID(static_cast<int>(i));
        char name[64] = {};
        std::strncpy(name, o.name.c_str(), sizeof(name) - 1);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
        if (ImGui::InputText("##name", name, sizeof(name)) && name[0]) o.name = name, c = true;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 30);
        if (ImGui::BeginCombo("##type", tr(typeLabel(o.type)))) {
            for (PortType t : types)
                if (ImGui::Selectable(tr(typeLabel(t)), t == o.type)) o.type = t, c = true;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (me::editor::ui::smallButton("...")) ImGui::OpenPopup("outputMenu");
        if (ImGui::BeginPopup("outputMenu")) {
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, i > 0)) moveFrom = static_cast<int>(i), moveBy = -1;
            if (ImGui::MenuItem(tr("Move down"), nullptr, false, i + 1 < graph_.outputs.size())) moveFrom = static_cast<int>(i), moveBy = 1;
            if (ImGui::MenuItem(tr("Delete"))) remove = static_cast<int>(i);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    const NodeId output = graph_.subgraphOutput();
    if (remove >= 0) {
        // links into the Output node keep pointing at the same outputs
        graph_.links.erase(std::remove_if(graph_.links.begin(), graph_.links.end(),
                                          [&](const Link& l) { return l.toNode == output && l.toPort == remove; }),
                           graph_.links.end());
        for (Link& l : graph_.links)
            if (l.toNode == output && l.toPort > remove) --l.toPort;
        graph_.outputs.erase(graph_.outputs.begin() + remove);
        c = true;
    }
    if (moveFrom >= 0) {
        const int a = moveFrom, b = moveFrom + moveBy;
        std::swap(graph_.outputs[static_cast<size_t>(a)], graph_.outputs[static_cast<size_t>(b)]);
        for (Link& l : graph_.links)
            if (l.toNode == output) l.toPort = l.toPort == a ? b : l.toPort == b ? a : l.toPort;
        c = true;
    }
    if (me::editor::ui::button(tr("Add output"))) {
        graph_.outputs.push_back({"Out " + std::to_string(graph_.outputs.size() + 1), PortType::Vec3});
        c = true;
    }
    if (c) changed();
    ImGui::Spacing();
    ::me::editor::ui::hint(tr("A subgraph is used in other graphs as one node (Subgraphs in the node menu). The blackboard properties are its "
                              "inputs, the Output node collects its outputs. The preview shows the first output."));
}

void GraphEditor::drawGraphSettings() {
    if (graph_.subgraph) {
        drawSubgraphSettings();
        return;
    }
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
    if (s.model == MaterialModel::Lit) {
        int type = static_cast<int>(s.surface);
        const char* types[kSurfaceTypeCount];
        for (int i = 0; i < kSurfaceTypeCount; ++i) types[i] = editor::surfaceTypeName(static_cast<SurfaceType>(i));
        if (ImGui::Combo(tr("Type"), &type, types, kSurfaceTypeCount)) s.surface = static_cast<SurfaceType>(type), c = true;
        ImGui::SetItemTooltip("%s", editor::surfaceTypeHint(s.surface));
    }
    int surface = s.isTransparent() ? 1 : 0;
    const char* surfaces[] = {tr("Opaque"), tr("Transparent")};
    ImGui::BeginDisabled(s.glass());  // (always drawn over what shows through it)
    if (ImGui::Combo(tr("Surface"), &surface, surfaces, 2)) s.transparent = surface == 1, c = true;
    ImGui::EndDisabled();
    if (s.transparent && !s.glass()) {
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
    if (me::editor::ui::button((label + "##tex").c_str(), me::editor::ui::Icon::None, nullptr, false, ImGui::CalcItemWidth())) ImGui::OpenPopup("pickTexture");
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
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", trf("Unknown node type: {}", node.type).c_str());
        return;
    }
    ImGui::TextUnformatted(def->name.c_str());
    ImGui::TextDisabled("%s", def->category.c_str());
    ImGui::PushTextWrapPos(0);
    if (!def->description.empty()) ImGui::TextUnformatted(def->description.c_str());
    ImGui::PopTextWrapPos();
    if (const std::string e = errorOf(node.id); !e.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", e.c_str());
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

std::vector<PortDef> GraphEditor::visibleInputs(const Node& node, std::vector<bool>& visible) const {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(node, ins, outs, &graph_);
    visible.assign(ins.size(), true);
    if (node.type == "master.fragment" && ins.size() == kFirstSurfaceInput + std::size(kSurfaceInputs)) {
        const bool lit = graph_.settings.model == MaterialModel::Lit;
        const bool fullScreen = graph_.settings.model == MaterialModel::FullScreen;
        for (int i = 1; i <= 5; ++i) visible[static_cast<size_t>(i)] = lit;
        visible[6] = graph_.settings.isTransparent() || (graph_.settings.alphaClip && !fullScreen);
        visible[7] = graph_.settings.alphaClip && !fullScreen;
        for (size_t i = 0; i < std::size(kSurfaceInputs); ++i) visible[kFirstSurfaceInput + i] = kSurfaceInputs[i].type == graph_.settings.surfaceType();
        if (lit) ins[1].name = graph_.settings.normalSpace == NormalSpace::Tangent  ? "Normal (Tangent Space)"
                               : graph_.settings.normalSpace == NormalSpace::Object ? "Normal (Object Space)"
                                                                                     : "Normal (World Space)";
    }
    return ins;
}

void GraphEditor::canvasNodes(std::vector<editor::CanvasNode>& nodes) {
    info_.clear();
    for (const Node& node : graph_.nodes) {
        NodeInfo& info = info_[node.id];
        info.def = NodeLibrary::instance().find(node.type);
        {
            std::vector<PortDef> ins;
            NodeLibrary::instance().portsOf(node, ins, info.outs, &graph_);
        }
        info.ins = visibleInputs(node, info.inVisible);
        // resolved types for colors: dynamic ports take the widest connected type
        int width = 0;
        for (size_t i = 0; i < info.ins.size(); ++i)
            if (const Link* link = graph_.linkTo(node.id, static_cast<int>(i)); link && info.ins[i].type == PortType::Dynamic)
                if (auto it = info_.find(link->fromNode); it != info_.end() && link->fromPort < static_cast<int>(it->second.outTypes.size()))
                    width = std::max(width, std::max(1, components(it->second.outTypes[static_cast<size_t>(link->fromPort)])));
        auto concrete = [&](PortType t) { return t == PortType::Dynamic ? vectorOf(width ? width : 1) : t; };
        for (const PortDef& p : info.ins) info.inTypes.push_back(concrete(p.type));
        for (const PortDef& p : info.outs) info.outTypes.push_back(concrete(p.type));

        editor::CanvasNode& n = nodes.emplace_back();
        n.id = node.id;
        n.x = node.x;
        n.y = node.y;
        n.title = nodeTitle(node);
        n.header = headerColor(info.def);
        n.marked = previewedNode_ == node.id;
        n.description = info.def ? info.def->description : std::string();
        n.error = errorOf(node.id);
        // options on the node (choices, short texts)
        if (info.def && node.type != "property" && node.type != "util.custom")
            for (const OptionDef& o : info.def->options) {
                if (o.multiline || (o.choices.empty() && (o.name == "Property" || o.name == "File" || o.name == "Input"))) continue;
                info.options.push_back(&o);
                n.options.push_back(o.name);
            }
        for (size_t i = 0; i < info.ins.size(); ++i) {
            editor::CanvasPort& p = n.ins.emplace_back();
            p.name = info.ins[i].name;
            p.color = typeColor(info.inTypes[i]);
            p.visible = info.inVisible[i];
            p.connected = graph_.linkTo(node.id, static_cast<int>(i)) != nullptr;
            p.inlineWidth = inlineWidth(info.ins[i], info.inTypes[i]);
        }
        for (size_t i = 0; i < info.outs.size(); ++i) {
            editor::CanvasPort& p = n.outs.emplace_back();
            p.name = info.outs[i].name;
            p.color = typeColor(info.outTypes[i]);
            for (const Link& link : graph_.links)
                if (link.fromNode == node.id && link.fromPort == static_cast<int>(i)) p.connected = true;
        }
    }
}

void GraphEditor::canvasLinks(std::vector<editor::CanvasLink>& links) {
    for (const Link& l : graph_.links) {
        auto from = info_.find(l.fromNode);
        const PortType t = from != info_.end() && l.fromPort < static_cast<int>(from->second.outTypes.size())
                               ? from->second.outTypes[static_cast<size_t>(l.fromPort)]
                               : PortType::Float;
        links.push_back({{l.fromNode, l.fromPort, true}, {l.toNode, l.toPort, false}, typeColor(t)});
    }
}

bool GraphEditor::drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width, float z) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fontSize = ImGui::GetFontSize();
    if (port.binding != Binding::None) {
        dl->AddText(nullptr, fontSize, ImVec2(at.x, at.y - fontSize * 0.5f), editor::ui::color(editor::ui::Role::TextDim), bindingLabel(port.binding));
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

void GraphEditor::drawNodeWidgets(const editor::CanvasNode& cn, const editor::CanvasNodeLayout& l, float z) {
    Node* node = graph_.find(cn.id);
    auto infoIt = info_.find(cn.id);
    if (!node || infoIt == info_.end() || z < 0.45f) return;
    const NodeInfo& info = infoIt->second;
    bool c = false;
    std::string valueEdit;  // an inline value was edited: the reference of its live slot
    for (size_t i = 0; i < info.options.size(); ++i) {
        const OptionDef& o = *info.options[i];
        ImGui::SetCursorScreenPos(ImVec2(l.optionWidgets[i].x, l.optionWidgets[i].y - ImGui::GetFrameHeight() * 0.5f));
        ImGui::SetNextItemWidth(l.optionWidths[i]);
        ImGui::PushID(o.name.c_str());
        if (!o.choices.empty()) {
            int& v = node->choices[o.name];
            v = std::clamp(v, 0, static_cast<int>(o.choices.size()) - 1);
            if (ImGui::BeginCombo("##o", o.choices[static_cast<size_t>(v)].c_str())) {
                for (size_t k = 0; k < o.choices.size(); ++k)
                    if (ImGui::Selectable(o.choices[k].c_str(), static_cast<int>(k) == v)) v = static_cast<int>(k), c = true;
                ImGui::EndCombo();
            }
        } else {
            auto it = node->texts.find(o.name);
            if (it == node->texts.end()) it = node->texts.emplace(o.name, o.defaultText).first;
            c |= inputString("##t", it->second);
        }
        ImGui::PopID();
    }
    for (size_t i = 0; i < info.ins.size(); ++i) {
        if (!info.inVisible[i] || cn.ins[i].connected) continue;
        if (drawInlineValue(*node, static_cast<int>(i), info.ins[i], info.inTypes[i], l.inValues[i], inlineWidth(info.ins[i], info.inTypes[i]), z))
            valueEdit = info.inTypes[i] == PortType::Texture2D ? "_Tex" + std::to_string(node->id) + "_" + std::to_string(i)
                                                                : liveReference(node->id, static_cast<int>(i));
    }
    if (c) changed();
    else if (!valueEdit.empty()) valueChanged(valueEdit);
}

void GraphEditor::moveNodes(const std::set<editor::CanvasNodeId>& nodes, float dx, float dy) {
    for (NodeId id : nodes)
        if (Node* n = graph_.find(id)) {
            n->x += dx;
            n->y += dy;
        }
    document_.changed();
    ++revision_;  // positions are saved too (no recompile needed)
}

void GraphEditor::bringToFront(editor::CanvasNodeId node) {
    auto it = std::find_if(graph_.nodes.begin(), graph_.nodes.end(), [&](const Node& n) { return n.id == node; });
    if (it != graph_.nodes.end()) std::rotate(it, it + 1, graph_.nodes.end());
}

bool GraphEditor::connect(editor::CanvasPin output, editor::CanvasPin input) {
    std::string why;
    if (graph_.connect(output.node, output.port, input.node, input.port, &why)) {
        changed();
        return true;
    }
    if (!why.empty()) logWarn("{}", trf("Cannot connect: {}", why));
    return false;
}

editor::CanvasPin GraphEditor::detachInput(editor::CanvasPin input) {
    const Link* link = graph_.linkTo(input.node, input.port);
    if (!link) return {};
    const editor::CanvasPin from{link->fromNode, link->fromPort, true};
    graph_.disconnectInput(input.node, input.port);
    changed();
    return from;
}

void GraphEditor::deleteLink(const editor::CanvasLink& link) {
    const auto it = std::find_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) {
        return l.fromNode == link.from.node && l.fromPort == link.from.port && l.toNode == link.to.node && l.toPort == link.to.port;
    });
    if (it == graph_.links.end()) return;
    graph_.links.erase(it);
    changed();
}

void GraphEditor::disconnectNodes(const std::set<editor::CanvasNodeId>& nodes) {
    graph_.links.erase(std::remove_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return nodes.count(l.fromNode) || nodes.count(l.toNode); }),
                       graph_.links.end());
    changed();
}

bool GraphEditor::usesSubgraph(uint64_t subgraph) const {
    // would adding `subgraph` here put this subgraph inside itself?
    if (!graph_.subgraph) return false;
    const auto info = SubgraphLibrary::instance().find(subgraph);
    if (!info) return false;
    const std::vector<uint64_t> used = subgraphsUsed(info->graph);
    return std::find(used.begin(), used.end(), static_cast<uint64_t>(asset_)) != used.end();
}

void GraphEditor::nodeClicked(editor::CanvasNodeId node, bool doubleClick) {
    inspectorTab_ = InspectorTab::Node;
    if (doubleClick)
        if (const Node* n = graph_.find(node))
            if (const AssetInfo* sub = context_.assets().find(subgraphAsset(n->type))) context_.openFile(sub->path);
    if (doubleClick)
        if (const Node* n = graph_.find(node); n && n->type == "property") {
            selectedProperty_ = n->texts.count("Property") ? n->texts.at("Property") : std::string();
            inspectorTab_ = InspectorTab::Property;
        }
}

void GraphEditor::nodeMenu(const std::set<editor::CanvasNodeId>& selection) {
    if (ImGui::MenuItem(tr("Preview this node"), nullptr, previewSelected_ && selection.size() == 1)) {
        previewSelected_ = !previewSelected_ || selection.size() != 1;
        requestCompile();
    }
}

void GraphEditor::canvasDrop(float x, float y) {
    // properties and engine inputs dropped from the side panel
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("SG_PROPERTY")) {
        const NodeId id = addNode("property", ImVec2(x, y));
        graph_.find(id)->texts["Property"] = static_cast<const char*>(p->Data);
        changed();
    }
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("SG_ENGINE")) {
        const NodeId id = addNode("engine", ImVec2(x, y));
        graph_.find(id)->texts["Input"] = static_cast<const char*>(p->Data);
        changed();
    }
}

// ==================================================================================== node search

void GraphEditor::drawSearchPopup() {
    if (!search_.isOpen()) return;
    const editor::CanvasPin pin = search_.pin();
    // what the pending link needs
    PortType pinType = PortType::Float;
    bool filterByPin = false;
    if (pin.valid()) {
        auto it = info_.find(pin.node);
        if (it != info_.end()) {
            const std::vector<PortType>& types = pin.output ? it->second.outTypes : it->second.inTypes;
            if (pin.port < static_cast<int>(types.size())) {
                pinType = types[static_cast<size_t>(pin.port)];
                filterByPin = true;
            }
        }
    }
    struct Choice {
        const NodeDef* def = nullptr;
        const Property* property = nullptr;
        const EngineInput* engine = nullptr;
    };
    std::vector<Choice> choices;
    std::vector<editor::NodeSearchEntry> entries;
    for (const NodeDef& def : NodeLibrary::instance().all()) {
        if (def.hidden || def.id.rfind("vfx.", 0) == 0) continue;  // VFX Graph nodes (package me.vfx) are not shader nodes
        if (const uint64_t sub = subgraphAsset(def.id); sub && (sub == asset_ || usesSubgraph(sub))) continue;  // no subgraph inside itself
        if (filterByPin) {
            Node sample;
            sample.type = def.id;
            for (const OptionDef& o : def.options)
                if (o.choices.empty()) sample.texts[o.name] = o.defaultText;
            if (!hasCompatiblePort(sample, pinType, pin.output)) continue;
        }
        choices.push_back({&def, nullptr, nullptr});
        entries.push_back({def.name, def.category, def.description, def.keywords, def.id});
    }
    for (const Property& p : graph_.properties) {
        choices.push_back({nullptr, &p, nullptr});
        entries.push_back({p.name, tr("Properties"), {}, {}, "property:" + p.id});
    }
    for (const EngineInput& e : engineInputs()) {
        if (filterByPin && !(pin.output ? false : canConnect(e.type, pinType))) continue;
        choices.push_back({nullptr, nullptr, &e});
        entries.push_back({e.group + " " + e.name, tr("Engine Inputs"), e.description, {}, "engine:" + e.id});
    }
    const int picked = search_.draw("##sgsearch", entries, filterByPin);
    if (picked < 0) return;
    const Choice& e = choices[static_cast<size_t>(picked)];
    const ImVec2 at(search_.x(), search_.y());
    NodeId id = kNoNode;
    if (e.property) {
        id = addNode("property", at);
        graph_.find(id)->texts["Property"] = e.property->id;
    } else if (e.engine) {
        id = addNode("engine", at);
        graph_.find(id)->texts["Input"] = e.engine->id;
    } else {
        id = addNode(e.def->id, at);
    }
    if (pin.valid()) {
        std::vector<PortDef> ins, outs;
        NodeLibrary::instance().portsOf(*graph_.find(id), ins, outs, &graph_);
        if (pin.output) {
            for (size_t i = 0; i < ins.size(); ++i)
                if (canConnect(pinType, ins[i].type) && graph_.connect(pin.node, pin.port, id, static_cast<int>(i))) break;
        } else {
            for (size_t i = 0; i < outs.size(); ++i)
                if (canConnect(outs[i].type, pinType) && graph_.connect(id, static_cast<int>(i), pin.node, pin.port)) break;
            // the new node goes to the left of the input it feeds
            graph_.find(id)->x -= 220;
        }
    }
    changed();
}


// ==================================================================================== preview, code, close

void GraphEditor::drawPreviewOverlay(ImVec2 canvasMin, ImVec2 canvasMax) {
    const float size = previewSize_;
    const ImVec2 at(canvasMax.x - size - 12, canvasMax.y - size - 40);
    if (at.x < canvasMin.x + 40 || at.y < canvasMin.y + 40) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(at.x - 6, at.y - 28), ImVec2(at.x + size + 6, at.y + size + 30), editor::ui::color(editor::ui::Role::NodeBack, 0.94f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Popup));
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
    if (me::editor::ui::smallButton("-")) previewSize_ = std::max(120.0f, previewSize_ - 40);
    ImGui::SameLine();
    if (me::editor::ui::smallButton("+")) previewSize_ = std::min(520.0f, previewSize_ + 40);
    if (resultValid_ && !result_.ok) {
        dl->AddRectFilled(at, ImVec2(at.x + size, at.y + 22), editor::ui::hueFill(editor::ui::Hue::Red, 0.86f));
        dl->AddText(ImVec2(at.x + 6, at.y + 3), editor::ui::color(editor::ui::Role::OnFill), tr("errors: showing the last working version"));
    }
}

void GraphEditor::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex, float time) {
    if (previewReady_) preview_.renderOffscreen(cmd, frameIndex, time);
}

void GraphEditor::drawCodeWindow() {
    if (!showCode_) return;
    ImGui::SetNextWindowSize(ImVec2(760, 640), ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Generated code")) + ": " + name_ + windowId_ + "code";
    if (ImGui::Begin(title.c_str(), &showCode_)) {
        if (me::editor::ui::button(tr("Copy"))) ImGui::SetClipboardText(result_.source.c_str());
        ImGui::SameLine();
        ::me::editor::ui::hint(tr("Slang, compiled with the engine's shader library (packages/me.render.universal/shaders/lib)."));
        ImGui::PushFont(ImGui::GetIO().Fonts->Fonts.Size > 1 ? ImGui::GetIO().Fonts->Fonts[1] : nullptr, 0.0f);
        std::string text = result_.source;
        ImGui::InputTextMultiline("##code", text.data(), text.size() + 1, ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
        ImGui::PopFont();
    }
    ImGui::End();
}

}  // namespace me::shadergraph
