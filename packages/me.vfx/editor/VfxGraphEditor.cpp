// VFX Graph window: lifetime, undo, actions, compilation, the side panel.
// The canvas is in VfxGraphCanvas.cpp, widgets and the preview panel in VfxGraphWidgets.cpp.
#include "VfxGraphEditor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "VfxEditorUi.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"

namespace me::vfxgraph {
namespace fs = std::filesystem;
using json = nlohmann::json;
using editor::tr;
using editor::trf;
using shadergraph::kNoNode;
using shadergraph::Link;
using shadergraph::NodeLibrary;

namespace {
constexpr const char* kClipboardTag = "MultiEngineVfxGraph:";
}

// ==================================================================================== lifetime

VfxGraphEditor::VfxGraphEditor(editor::EditorContext& context, AssetId asset) : context_(context), asset_(asset) {
    document_.bind({.snapshot = [this] { return toJson(doc_); },
                    .restore = [this](const nlohmann::json& j) { restoreSnapshot(j); },
                    .save = [this](std::string* error) { return write(error); }});
    if (const AssetInfo* info = context_.assets().find(asset)) {
        path_ = info->path;
        name_ = editor::pathToUtf8(info->path.stem());
    }
    windowId_ = "###vfx" + AssetDatabase::idToString(asset);
    previewReady_ = preview_.init(context_.renderer().device(), render::defaultAssetLoader(context_.assets()));
}

VfxGraphEditor::~VfxGraphEditor() { preview_.shutdown(); }

bool VfxGraphEditor::load(std::string* error) {
    if (!loadDocument(path_, doc_, error)) return false;
    document_.opened();
    revision_ = 1;
    requestCompile();
    compileAt_ = 0;
    return true;
}

bool VfxGraphEditor::save() { return document_.save(); }

bool VfxGraphEditor::write(std::string* error) {
    std::string why;
    if (!saveDocument(path_, doc_, &why)) {
        if (error) *error = trf("Cannot save {}: {}", name_, why);
        return false;
    }
    if (const AssetInfo* info = context_.assets().find(asset_)) {
        if (importEffect(context_.assets(), *info)) logInfo("{}", trf("Visual effect saved: {}", name_));
        else logWarn("{}", trf("{} is saved but has errors: the scene keeps playing the last working version.", name_));
    }
    context_.renderer().invalidateAsset(asset_);
    return true;
}

void VfxGraphEditor::onAssetsChanged() { requestCompile(); }

// ==================================================================================== undo

void VfxGraphEditor::changed() {
    ++revision_;
    document_.changed();
    requestCompile();
}

vfx::PropertyOverrides VfxGraphEditor::propertyValues() const {
    vfx::PropertyOverrides out;
    for (const Property& p : graph().properties)
        if (p.type != ShaderPropertyType::Texture2D) out.emplace_back(p.reference, p.value);
    return out;
}

void VfxGraphEditor::valuesChanged() {
    ++revision_;
    document_.changed();
    // the compiled effect has a slot for every property: the preview takes the values at once
    preview_.setOverrides(propertyValues());
}

void VfxGraphEditor::commitUndo() { document_.undoStack().commit(); }

void VfxGraphEditor::restoreSnapshot(const json& doc) {
    const float vx = graph().viewX, vy = graph().viewY, zoom = graph().zoom;
    fromJson(doc, doc_);
    graph().viewX = vx, graph().viewY = vy, graph().zoom = zoom;
    selection_.clear();
    ++revision_;
    requestCompile();
}

void VfxGraphEditor::undo() { document_.undo(); }

void VfxGraphEditor::redo() { document_.redo(); }

// ==================================================================================== actions

NodeId VfxGraphEditor::addNode(const std::string& type, ImVec2 graphPos) {
    const NodeId id = doc_.addNode(type, graphPos.x, graphPos.y);
    selection_ = {id};
    inspectorTab_ = InspectorTab::Node;
    changed();
    return id;
}

NodeId VfxGraphEditor::addBlock(NodeId context, const std::string& type, int at) {
    const NodeId id = doc_.addBlock(context, type, at);
    selection_ = {id};
    inspectorTab_ = InspectorTab::Node;
    changed();
    return id;
}

void VfxGraphEditor::deleteSelection() {
    bool any = false;
    for (NodeId id : selection_)
        if (graph().find(id)) {
            doc_.remove(id);
            any = true;
        }
    selection_.clear();
    if (any) changed();
}

bool VfxGraphEditor::connect(const PinRef& a, const PinRef& b, std::string* why) {
    const PinRef& out = a.output ? a : b;
    const PinRef& in = a.output ? b : a;
    return doc_.connect(out.node, out.port, in.node, in.port, why);
}

// Ports may depend on a choice (Set Attribute: the attribute's type): values and links of
// inputs whose type changed are dropped.
void VfxGraphEditor::choicesChanged(Node& node, const std::vector<PortDef>& before) {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(node, ins, outs, &graph());
    for (size_t i = 0; i < std::max(before.size(), ins.size()); ++i) {
        const bool same = i < before.size() && i < ins.size() && before[i].type == ins[i].type && before[i].name == ins[i].name;
        if (same) continue;
        node.values.erase(static_cast<int>(i));
        if (i >= ins.size() || (i < before.size() && before[i].type != ins[i].type)) graph().disconnectInput(node.id, static_cast<int>(i));
    }
    // outputs that vanished or changed type lose their links
    graph().links.erase(std::remove_if(graph().links.begin(), graph().links.end(),
                                       [&](const Link& l) {
                                           if (l.fromNode != node.id) return false;
                                           if (l.fromPort >= static_cast<int>(outs.size())) return true;
                                           const Node* to = graph().find(l.toNode);
                                           if (!to) return true;
                                           std::vector<PortDef> tin, tout;
                                           NodeLibrary::instance().portsOf(*to, tin, tout, &graph());
                                           return l.toPort >= static_cast<int>(tin.size()) ||
                                                  !shadergraph::canConnect(outs[static_cast<size_t>(l.fromPort)].type, tin[static_cast<size_t>(l.toPort)].type);
                                       }),
                        graph().links.end());
}

void VfxGraphEditor::copySelection() {
    VfxDocument temp;
    std::set<NodeId> taken;
    for (NodeId id : selection_) {
        const Node* n = graph().find(id);
        if (!n) continue;
        taken.insert(id);
        if (auto it = doc_.blocks.find(id); it != doc_.blocks.end()) {
            for (NodeId b : it->second) taken.insert(b);
            temp.blocks[id] = it->second;
        }
    }
    for (NodeId id : taken) temp.graph.nodes.push_back(*graph().find(id));
    for (const Link& l : graph().links)
        if (taken.count(l.fromNode) && taken.count(l.toNode)) temp.graph.links.push_back(l);
    if (temp.graph.nodes.empty()) return;
    json j = toJson(temp);
    j["graph"].erase("properties");
    ImGui::SetClipboardText((std::string(kClipboardTag) + j.dump()).c_str());
}

void VfxGraphEditor::paste(ImVec2 graphPos) {
    const char* text = ImGui::GetClipboardText();
    if (!text || std::strncmp(text, kClipboardTag, std::strlen(kClipboardTag)) != 0) return;
    json j = json::parse(text + std::strlen(kClipboardTag), nullptr, false);
    if (j.is_discarded() || !j.contains("graph")) return;
    j["graph"]["properties"] = shadergraph::toJson(graph())["properties"];  // property nodes keep pointing at this effect's properties
    VfxDocument pasted;
    if (!fromJson(j, pasted)) return;
    // blocks copied without their context go into the selected context
    std::set<NodeId> inContext;
    for (const auto& [c, list] : pasted.blocks) inContext.insert(list.begin(), list.end());
    NodeId target = kNoNode;
    for (NodeId id : selection_) {
        if (doc_.blocks.count(id) || isOutput(contextKind(graph().find(id) ? graph().find(id)->type : ""))) target = id;
        else if (const NodeId c = doc_.contextOf(id)) target = c;
    }
    float minX = 1e9f, minY = 1e9f;
    for (const Node& n : pasted.graph.nodes)
        if (!inContext.count(n.id) && !isBlock(n.type)) {
            minX = std::min(minX, n.x);
            minY = std::min(minY, n.y);
        }
    std::map<NodeId, NodeId> remap;
    selection_.clear();
    const Node* targetNode = target ? graph().find(target) : nullptr;
    const ContextKind targetKind = targetNode ? contextKind(targetNode->type) : ContextKind::None;
    for (const Node& n : pasted.graph.nodes) {
        const bool orphanBlock = isBlock(n.type) && !inContext.count(n.id);
        if (orphanBlock && !(targetNode && (blockContexts(n.type) & contextBit(targetKind)))) continue;
        Node copy = n;
        copy.id = graph().nextId++;
        copy.x = graphPos.x + (n.x - minX);
        copy.y = graphPos.y + (n.y - minY);
        remap[n.id] = copy.id;
        graph().nodes.push_back(std::move(copy));
        if (orphanBlock) {
            doc_.blocks[target].push_back(remap[n.id]);
            selection_.insert(remap[n.id]);
        } else if (!isBlock(n.type)) {
            selection_.insert(remap[n.id]);
        }
    }
    for (const auto& [c, list] : pasted.blocks) {
        if (!remap.count(c)) continue;
        auto& dst = doc_.blocks[remap[c]];
        for (NodeId b : list)
            if (remap.count(b)) dst.push_back(remap[b]);
    }
    for (const Link& l : pasted.graph.links)
        if (remap.count(l.fromNode) && remap.count(l.toNode)) graph().links.push_back({remap[l.fromNode], l.fromPort, remap[l.toNode], l.toPort});
    if (!remap.empty()) changed();
}

void VfxGraphEditor::duplicateSelection() {
    copySelection();
    float x = 1e9f, y = 1e9f;
    for (NodeId id : selection_)
        if (const Node* n = graph().find(id); n && !isBlock(n->type)) {
            x = std::min(x, n->x);
            y = std::min(y, n->y);
        }
    if (x < 1e8f) paste(ImVec2(x + 40, y + 40));
    else paste(ImVec2(0, 0));  // blocks: into their context
}

void VfxGraphEditor::frameNodes(bool selectedOnly) {
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const Node& n : graph().nodes) {
        if (isBlock(n.type)) continue;
        if (selectedOnly && !selection_.count(n.id)) continue;
        auto it = layout_.find(n.id);
        const float w = it != layout_.end() ? (it->second.max.x - it->second.min.x) / graph().zoom : 300.0f;
        const float h = it != layout_.end() ? (it->second.max.y - it->second.min.y) / graph().zoom : 200.0f;
        minX = std::min(minX, n.x);
        minY = std::min(minY, n.y);
        maxX = std::max(maxX, n.x + w);
        maxY = std::max(maxY, n.y + h);
    }
    if (!selectedOnly)
        for (const shadergraph::Note& n : graph().notes) {
            minX = std::min(minX, n.x);
            minY = std::min(minY, n.y);
            maxX = std::max(maxX, n.x + n.w);
            maxY = std::max(maxY, n.y + n.h);
        }
    if (minX > maxX) {
        if (selectedOnly) frameNodes(false);
        return;
    }
    // the preview covers the right of the canvas: frame into what is left
    const float covered = showPreview_ ? std::min(previewWidth_ + 24.0f, (canvasMax_.x - canvasMin_.x) * 0.5f) : 0.0f;
    const ImVec2 size(canvasMax_.x - canvasMin_.x - covered, canvasMax_.y - canvasMin_.y);
    const float margin = 60.0f;
    graph().zoom = std::clamp(std::min((size.x - margin) / std::max(maxX - minX, 1.0f), (size.y - margin) / std::max(maxY - minY, 1.0f)), 0.2f, 1.25f);
    graph().viewX = (minX + maxX) * 0.5f - size.x * 0.5f / graph().zoom;
    graph().viewY = (minY + maxY) * 0.5f - size.y * 0.5f / graph().zoom;
}

// ==================================================================================== compile

void VfxGraphEditor::requestCompile() {
    compileRequested_ = true;
    compileAt_ = ImGui::GetTime() + 0.3;
}

void VfxGraphEditor::pollCompile() {
    if (compileRequested_ && ImGui::GetTime() >= compileAt_) {
        compileRequested_ = false;
        shadergraph::CodeGenOptions options;
        options.name = name_;
        std::map<uint64_t, fs::path> files;  // custom function files (the compile runs on another thread)
        for (const AssetInfo* info : context_.assets().all())
            if (info->path.extension() == ".slang") files[info->id] = info->path;
        options.assetPath = [files](uint64_t id) {
            auto it = files.find(id);
            return it != files.end() ? it->second : fs::path();
        };
        compiler_.request(doc_, options, context_.assets().libraryDir() / "VfxGraph", "edit_" + AssetDatabase::idToString(asset_), revision_);
    }
    VfxCompileResult r;
    if (!compiler_.poll(r)) return;
    result_ = std::move(r);
    resultValid_ = true;
    nodeErrors_.clear();
    graphErrors_.clear();
    for (const shadergraph::CodeGenError& e : result_.errors) {
        if (e.node != kNoNode && graph().find(e.node)) {
            std::string& m = nodeErrors_[e.node];
            m += (m.empty() ? "" : "\n") + e.message;
        } else {
            graphErrors_.push_back(e.message);
        }
    }
    if (result_.ok && previewReady_) {
        preview_.setOverrides(propertyValues());  // the current values (the graph may have changed while compiling)
        preview_.setEffect(result_.effect);
    }
}

std::string VfxGraphEditor::errorOf(NodeId node) const {
    auto it = nodeErrors_.find(node);
    return it != nodeErrors_.end() ? it->second : std::string();
}

// ==================================================================================== window

bool VfxGraphEditor::draw() {
    pollCompile();
    ImGui::SetNextWindowSize(ImVec2(1400, 820), ImGuiCond_FirstUseEver);
    if (focusRequested_) {
        ImGui::SetNextWindowFocus();
        focusRequested_ = false;
    }
    const std::string title = document_.title((std::string(tr("VFX Graph")) + ": " + name_).c_str(), windowId_.c_str() + 3);  // (windowId_: "###...")
    bool open = true;
    const bool visible = ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    document_.handleShortcuts();  // the graph's undo stack for this window (Ctrl+Z / Ctrl+Y), Ctrl+S
    focused_ = visible && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!open) document_.guard([this] { open_ = false; });  // unsaved changes: asked about first
    if (visible) {
        drawToolbar();
        ImGui::BeginChild("side", ImVec2(290, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders);
        drawBlackboard();
        drawInspector();
        ImGui::EndChild();
        ImGui::SameLine(0, 2);
        drawCanvas();
    }
    ImGui::End();
    drawSearchPopup();
    drawBlockMenu();
    drawCodeWindow();
    document_.drawGuard();
    if (document_.undoStack().pending() && !ImGui::IsAnyItemActive() && drag_ == Drag::None) commitUndo();
    return open_;
}

void VfxGraphEditor::drawToolbar() {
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
    if (me::editor::ui::button(tr("Arrange"))) {
        arrange(doc_);
        changed();
        frameAfterLayout_ = true;
    }
    ImGui::SetItemTooltip("%s", tr("Lays the graph out: a column per particle system, operators on the left of what they feed."));
    ImGui::SameLine();
    if (me::editor::ui::button(tr("Note"))) {
        shadergraph::Note n;
        uint32_t id = 1;
        for (const shadergraph::Note& o : graph().notes) id = std::max(id, o.id + 1);
        n.id = id;
        const ImVec2 at = toGraph(ImVec2(canvasMin_.x + 60, canvasMin_.y + 60));
        n.x = at.x;
        n.y = at.y;
        n.text = tr("Double-click to edit.");
        graph().notes.push_back(n);
        changed();
    }
    ImGui::SetItemTooltip("%s", tr("A sticky note on the canvas (double-click edits it, right-click deletes it)."));
    ImGui::SameLine();
    if (me::editor::ui::button(tr("Show generated code"))) showCode_ = true;
    ImGui::SameLine();
    {
        editor::UndoService::Ignore viewOption;
        ImGui::Checkbox(tr("Preview"), &showPreview_);
    }
    ImGui::SameLine(0, 20);
    if (compiler_.busy() || compileRequested_) {
        ImGui::TextDisabled("%s", tr("compiling..."));
    } else if (resultValid_ && result_.ok) {
        size_t outputs = 0;
        for (const vfx::EffectSystem& s : result_.effect.systems) outputs += s.outputs.size();
        ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Good), "%s",
                           trf("OK: {} systems, {} outputs, {} properties", result_.effect.systems.size(), outputs, result_.effect.properties.size()).c_str());
    } else if (resultValid_) {
        const size_t count = nodeErrors_.size() + graphErrors_.size();
        ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", trf("{} errors", count).c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            for (const std::string& e : graphErrors_) ImGui::TextUnformatted(e.c_str());
            for (const auto& [node, e] : nodeErrors_)
                if (const Node* n = graph().find(node)) ImGui::Text("%s: %s", nodeTitle(*n).c_str(), e.c_str());
            ImGui::EndTooltip();
        }
        if (ImGui::IsItemClicked() && !nodeErrors_.empty()) {
            const NodeId id = nodeErrors_.begin()->first;
            const NodeId context = doc_.contextOf(id);
            selection_ = {id};
            inspectorTab_ = InspectorTab::Node;
            if (context) {
                selection_.insert(context);
                frameNodes(true);
                selection_ = {id};
            } else {
                frameNodes(true);
            }
        }
    }
    ImGui::Separator();
}

std::string VfxGraphEditor::nodeTitle(const Node& node) const {
    if (node.type == "property") {
        auto it = node.texts.find("Property");
        const Property* p = it != node.texts.end() ? graph().findProperty(it->second) : nullptr;
        return p ? p->name : std::string(tr("(missing property)"));
    }
    if (node.type == "engine") {
        auto it = node.texts.find("Input");
        const shadergraph::EngineInput* e = it != node.texts.end() ? shadergraph::findEngineInput(it->second) : nullptr;
        return e ? e->group + " " + e->name : std::string(tr("(unknown engine input)"));
    }
    const NodeDef* def = NodeLibrary::instance().find(node.type);
    std::string title = def ? def->name : node.type;
    // the name says more than the type
    const ContextKind k = contextKind(node.type);
    if (k == ContextKind::Event || k == ContextKind::Initialize) {
        auto it = node.texts.find("Name");
        if (it != node.texts.end() && !it->second.empty()) title += ": " + it->second;
    }
    if (node.type == "vfx.set" || node.type == "vfx.op.attribute") {
        std::vector<PortDef> ins, outs;
        NodeLibrary::instance().portsOf(node, ins, outs, &graph());
        if (def)
            for (const OptionDef& o : def->options)
                if (o.name == "Attribute" && !o.choices.empty()) {
                    auto it = node.choices.find("Attribute");
                    const int i = std::clamp(it != node.choices.end() ? it->second : o.defaultChoice, 0, static_cast<int>(o.choices.size()) - 1);
                    title = (node.type == "vfx.set" ? std::string(tr("Set")) : std::string(tr("Get"))) + " " + o.choices[static_cast<size_t>(i)];
                }
    }
    if (node.type == "vfx.custom.set" || node.type == "vfx.op.custom") {
        auto it = node.texts.find("Name");
        title += ": " + (it != node.texts.end() ? it->second : std::string("custom"));
    }
    return title;
}

// ==================================================================================== blackboard

void VfxGraphEditor::drawBlackboard() {
    ImGui::SeparatorText(tr("Blackboard"));
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 10);
    if (me::editor::ui::smallButton("+")) ImGui::OpenPopup("addProperty");
    ImGui::SetItemTooltip("%s", tr("Add a property: a value of the effect you can change per VisualEffect component and from C# without recompiling."));
    if (ImGui::BeginPopup("addProperty")) {
        static const std::pair<ShaderPropertyType, const char*> types[] = {
            {ShaderPropertyType::Float, "Float"},     {ShaderPropertyType::Color, "Color"},       {ShaderPropertyType::Vector3, "Vector 3"},
            {ShaderPropertyType::Vector2, "Vector 2"}, {ShaderPropertyType::Vector4, "Vector 4"}, {ShaderPropertyType::Int, "Integer"},
            {ShaderPropertyType::Bool, "Boolean"},    {ShaderPropertyType::Texture2D, "Texture 2D"}};
        for (const auto& [type, label] : types)
            if (ImGui::MenuItem(tr(label))) {
                Property p;
                p.id = graph().newPropertyId();
                p.type = type;
                p.name = label;
                p.reference = graph().uniqueReference(shadergraph::referenceFromName(p.name));
                if (type == ShaderPropertyType::Color) p.value = {1, 1, 1, 1}, p.hdr = true;
                if (type == ShaderPropertyType::Float) p.value = {1, 0, 0, 0};
                graph().properties.push_back(p);
                selectedProperty_ = p.id;
                inspectorTab_ = InspectorTab::Property;
                changed();
            }
        ImGui::EndPopup();
    }
    ImGui::BeginChild("properties", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.3f), ImGuiChildFlags_None);
    std::string toDelete;
    for (Property& p : graph().properties) {
        ImGui::PushID(p.id.c_str());
        if (ImGui::Selectable((p.name + "##p").c_str(), selectedProperty_ == p.id && inspectorTab_ == InspectorTab::Property)) {
            selectedProperty_ = p.id;
            inspectorTab_ = InspectorTab::Property;
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("VFX_PROPERTY", p.id.c_str(), p.id.size() + 1);
            ImGui::Text("%s", p.name.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::SetItemTooltip("%s", tr("Drag onto the canvas to use it."));
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 70);
        ImGui::TextDisabled("%s%s", me::propertyTypeName(p.type), p.exposed ? "" : " *");
        if (ImGui::BeginPopupContextItem("propertyMenu")) {
            if (ImGui::MenuItem(tr("Delete"))) toDelete = p.id;
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (graph().properties.empty()) editor::ui::hint(tr("No properties. + adds one (e.g. Rate, Color): set it per VisualEffect and from C#."));
    ImGui::EndChild();
    if (!toDelete.empty()) {
        auto& props = graph().properties;
        props.erase(std::remove_if(props.begin(), props.end(), [&](const Property& p) { return p.id == toDelete; }), props.end());
        if (selectedProperty_ == toDelete) selectedProperty_.clear();
        changed();
    }
}

// ==================================================================================== inspector

void VfxGraphEditor::drawInspector() {
    const std::pair<InspectorTab, const char*> tabs[] = {{InspectorTab::Effect, "Effect"}, {InspectorTab::Node, "Node"}, {InspectorTab::Property, "Property"}};
    for (const auto& [which, label] : tabs) {
        if (which != InspectorTab::Effect) ImGui::SameLine(0, 2);
        const bool active = inspectorTab_ == which;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (me::editor::ui::button(tr(label))) inspectorTab_ = which;
        if (active) ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::BeginChild("inspectorBody");
    switch (inspectorTab_) {
        case InspectorTab::Effect: drawEffectSettings(); break;
        case InspectorTab::Node: {
            Node* node = selection_.size() == 1 ? graph().find(*selection_.begin()) : nullptr;
            if (node) drawNodeSettings(*node);
            else ImGui::TextDisabled("%s", tr("Select one context, block or operator."));
            break;
        }
        case InspectorTab::Property:
            if (Property* p = graph().findProperty(selectedProperty_)) drawPropertySettings(*p);
            else ImGui::TextDisabled("%s", tr("Select a property in the blackboard."));
            break;
    }
    ImGui::EndChild();
}

void VfxGraphEditor::drawEffectSettings() {
    if (resultValid_ && result_.ok) {
        ImGui::SeparatorText(tr("Systems"));
        for (const vfx::EffectSystem& s : result_.effect.systems) {
            ImGui::BulletText("%s", s.name.c_str());
            ImGui::Indent();
            ImGui::TextDisabled("%s", trf("capacity {}, {} B per particle, {}", s.capacity, s.stride * 16, s.worldSpace ? tr("world space") : tr("local space")).c_str());
            for (const vfx::EffectOutput& o : s.outputs) {
                const char* kind = o.kind == vfx::OutputKind::Quad ? "Quad" : o.kind == vfx::OutputKind::Mesh ? "Mesh" : "Light";
                ImGui::TextDisabled("%s", trf("{} output{}{}", kind, o.sort ? tr(", sorted") : "", o.sceneDepth ? tr(", soft") : "").c_str());
            }
            if (s.eventParent >= 0) ImGui::TextDisabled("%s", trf("spawned by GPU events of {}", result_.effect.systems[static_cast<size_t>(s.eventParent)].name).c_str());
            ImGui::Unindent();
        }
    }
    if (previewReady_) {
        const render::SceneRenderer::EffectStats st = preview_.stats();
        ImGui::SeparatorText(tr("Preview"));
        ImGui::Text("%s", trf("{} particles alive, {} particle lights", st.particles, st.lights).c_str());
        const std::string error = preview_.error();
        if (!error.empty()) ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", error.c_str());
    }
    ImGui::SeparatorText(tr("How it works"));
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(tr("Spawn decides how many particles appear (on the CPU). Initialize gives every new particle its attributes, Update "
                              "changes them every frame, the outputs draw them (quads, meshes) or turn them into lights. Blocks run top to "
                              "bottom; operators on the side compute their values (noise, curves, random, properties)."));
    ImGui::Spacing();
    ImGui::TextUnformatted(tr("Use: add a Visual Effect component to an entity. From C#: "
                              "VisualEffects.Play / Stop / SendEvent / SetProperty / PlayOneShot."));
    ImGui::PopTextWrapPos();
}

void VfxGraphEditor::drawNodeSettings(Node& node) {
    const NodeDef* def = NodeLibrary::instance().find(node.type);
    if (!def) {
        ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", trf("Unknown node type: {}", node.type).c_str());
        return;
    }
    ImGui::TextUnformatted(nodeTitle(node).c_str());
    const NodeId context = doc_.contextOf(node.id);
    if (context) {
        const Node* c = graph().find(context);
        ImGui::TextDisabled("%s", trf("Block in {}", c ? nodeTitle(*c) : std::string("?")).c_str());
    } else {
        ImGui::TextDisabled("%s", def->category.c_str());
    }
    ImGui::PushTextWrapPos(0);
    if (!def->description.empty()) ImGui::TextUnformatted(def->description.c_str());
    if (const std::string e = errorOf(node.id); !e.empty()) ImGui::TextColored(::me::editor::ui::colorVec(::me::editor::ui::Role::Bad), "%s", e.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    bool c = false;
    if (context) {
        bool enabled = !doc_.disabled(node.id);
        if (ImGui::Checkbox(tr("Enabled"), &enabled)) {
            node.choices["__disabled"] = enabled ? 0 : 1;
            c = true;
        }
        ImGui::SetItemTooltip("%s", tr("A disabled block is kept but not compiled (try an effect with and without it)."));
    }
    ImGui::PushItemWidth(-110);
    std::vector<PortDef> before, outs;
    NodeLibrary::instance().portsOf(node, before, outs, &graph());
    bool choice = false;
    if (node.type == "property") {
        // which blackboard property: by name
        std::string& id = node.texts["Property"];
        const Property* current = graph().findProperty(id);
        if (ImGui::BeginCombo(tr("Property"), current ? current->name.c_str() : tr("(missing property)"))) {
            for (const Property& p : graph().properties)
                if (ImGui::Selectable(p.name.c_str(), p.id == id)) {
                    id = p.id;
                    c = true;
                }
            ImGui::EndCombo();
        }
    }
    for (const OptionDef& o : def->options) {
        if (!optionRow(o, !context && contextKind(node.type) == ContextKind::None) && !o.multiline) continue;
        ImGui::PushID(o.name.c_str());
        const int old = node.choices.count(o.name) ? node.choices[o.name] : o.defaultChoice;
        if (drawOption(node, o, ImGui::CalcItemWidth(), true)) {
            c = true;
            if (!o.choices.empty() && node.choices[o.name] != old) choice = true;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(tr(o.name.c_str()));
        ImGui::PopID();
    }
    if (choice) choicesChanged(node, before);
    // inputs: the values typed on the node, editable here too (with bigger fields)
    std::vector<PortDef> ins;
    NodeLibrary::instance().portsOf(node, ins, outs, &graph());
    const std::vector<bool> visible = inputVisibility(node, ins);
    bool header = false;
    for (size_t i = 0; i < ins.size(); ++i) {
        const PortDef& p = ins[i];
        if (!visible[i] || p.type == PortType::Flow || graph().linkTo(node.id, static_cast<int>(i))) continue;
        if (p.binding != shadergraph::Binding::None) continue;  // the particle's value unless linked
        if (!header) {
            ImGui::SeparatorText(tr("Values"));
            header = true;
        }
        ImGui::PushID(static_cast<int>(i));
        if (p.type == PortType::Texture2D) {
            uint64_t& t = node.textures[static_cast<int>(i)];
            c |= assetPicker("##tex", AssetType::Texture, t, ImGui::CalcItemWidth());
        } else if (shadergraph::isVector(p.type) || p.type == PortType::Bool) {
            auto it = node.values.find(static_cast<int>(i));
            if (it == node.values.end()) it = node.values.emplace(static_cast<int>(i), p.value).first;
            float* v = it->second.data();
            const int n = shadergraph::components(p.type);
            if (p.color) c |= ImGui::ColorEdit4("##c", v, (n == 3 ? ImGuiColorEditFlags_NoAlpha : 0) | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
            else if (p.type == PortType::Bool) {
                bool b = v[0] != 0;
                if (ImGui::Checkbox("##b", &b)) v[0] = b ? 1.0f : 0.0f, c = true;
            } else c |= ImGui::DragScalarN("##v", ImGuiDataType_Float, v, n, 0.01f, nullptr, nullptr, "%.3g");
        } else {
            ImGui::TextDisabled("%s", tr("(link a value)"));
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(p.name.c_str());
        ImGui::PopID();
    }
    ImGui::PopItemWidth();
    if (contextKind(node.type) != ContextKind::None && contextKind(node.type) != ContextKind::Event) {
        ImGui::Spacing();
        if (me::editor::ui::button(tr("Add block..."))) {
            openBlockMenu_ = true;
            blockMenuContext_ = node.id;
            blockMenuAt_ = -1;
        }
    }
    if (c) changed();
}

void VfxGraphEditor::drawPropertySettings(Property& p) {
    bool c = false, v = false;
    ImGui::PushItemWidth(-90);
    if (ui::inputString(tr("Name"), p.name)) c = true;
    std::string ref = p.reference;
    if (ui::inputString(tr("Reference"), ref)) {
        std::string clean;
        for (char ch : ref)
            if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') clean += ch;
        if (!clean.empty() && clean != p.reference) {
            p.reference.clear();
            p.reference = graph().uniqueReference(clean);
            c = true;
        }
    }
    ImGui::SetItemTooltip("%s", tr("The name in generated code; C# and the VisualEffect component may use it or the display name."));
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
            ImGui::SetItemTooltip("%s", tr("HDR colors are linear and may be brighter than 1 (glowing particles)."));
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
        case ShaderPropertyType::Texture2D:
            c |= assetPicker("##default", AssetType::Texture, p.texture, ImGui::CalcItemWidth());
            ImGui::SameLine();
            ImGui::TextUnformatted(tr("Default"));
            break;
    }
    c |= ImGui::Checkbox(tr("Exposed"), &p.exposed);
    ImGui::SetItemTooltip("%s", tr("Shown on VisualEffect components and settable from C#. Hidden properties keep their default."));
    ImGui::PopItemWidth();
    if (c) changed();
    else if (v) valuesChanged();
}

}  // namespace me::vfxgraph
