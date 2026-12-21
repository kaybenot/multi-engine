// VFX Graph window: the canvas, as a host of the editor's NodeCanvas (contexts are container nodes
// whose rows are their blocks, operators are plain nodes), sticky notes, the node search and the
// block menu.
#include <algorithm>
#include <cmath>
#include <set>

#include "me/editor/EditorUi.h"
#include "VfxEditorUi.h"
#include "VfxGraphEditor.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"

namespace me::vfxgraph {
using editor::tr;
using editor::trf;
using shadergraph::Binding;
using shadergraph::kNoNode;
using shadergraph::Link;
using shadergraph::NodeLibrary;
using namespace ui;

namespace {

const char* bindingLabel(Binding b) {
    switch (b) {
        case Binding::TintedColor: return "particle color";
        case Binding::TintedAlpha: return "particle alpha";
        case Binding::UV0: return "UV0";
        case Binding::PositionWS: return "World Pos";
        default: return "auto";
    }
}

bool hasCompatiblePort(const Node& sample, PortType type, bool needInput) {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(sample, ins, outs);
    for (const PortDef& p : needInput ? ins : outs)
        if (needInput ? shadergraph::canConnect(type, p.type) : shadergraph::canConnect(p.type, type)) return true;
    return false;
}

// Graph units for an operator's inline value after the input's name (unlinked inputs).
float inlineWidth(const PortDef& p, PortType t) {
    if (p.binding != Binding::None) return 70.0f;
    if (t == PortType::Texture2D) return 96.0f;
    if (p.color || t == PortType::Bool) return 26.0f;
    return shadergraph::isVector(t) ? kField * static_cast<float>(shadergraph::components(t)) : 0.0f;
}

}  // namespace

std::vector<bool> VfxGraphEditor::inputVisibility(const Node& node, const std::vector<PortDef>& ins) const { return visibleInputs(node, ins); }

// A context that grew (a block added) pushes the contexts its Flow leads to down, so a column
// never overlaps itself. Only down, never up: what the user placed stays where it is otherwise.
void VfxGraphEditor::pushDownOverlaps() {
    std::set<NodeId> blockIds;
    for (const auto& [c, list] : doc_.blocks) blockIds.insert(list.begin(), list.end());
    for (int pass = 0; pass < 8; ++pass) {
        bool moved = false;
        for (const shadergraph::Link& l : graph().links) {
            if (blockIds.count(l.fromNode)) continue;
            Node* from = graph().find(l.fromNode);
            Node* to = graph().find(l.toNode);
            if (!from || !to || contextKind(from->type) == ContextKind::None || contextKind(to->type) == ContextKind::None) continue;
            if (std::abs(from->x - to->x) > kContextWidth) continue;  // another column
            const float bottom = from->y + contextHeight(doc_, from->id) + 30.0f;
            if (to->y < bottom && to->y > from->y) {
                to->y = bottom;
                moved = true;
            }
        }
        if (!moved) break;
    }
}

// ==================================================================================== describing the graph

void VfxGraphEditor::describeNode(const Node& node, editor::CanvasNode& n) {
    NodeInfo& info = info_[node.id];
    info.def = NodeLibrary::instance().find(node.type);
    NodeLibrary::instance().portsOf(node, info.ins, info.outs, &graph());
    const ContextKind kind = contextKind(node.type);
    const bool block = isBlock(node.type);
    info.form = block || kind != ContextKind::None;
    for (const PortDef& p : info.ins) info.inTypes.push_back(p.type);
    for (const PortDef& p : info.outs) info.outTypes.push_back(p.type);
    if (!info.form) {
        // an operator's dynamic ports take the widest connected type (for colors)
        int width = 0;
        for (size_t i = 0; i < info.ins.size(); ++i)
            if (const Link* link = graph().linkTo(node.id, static_cast<int>(i)); link && info.ins[i].type == PortType::Dynamic)
                if (auto from = info_.find(link->fromNode); from != info_.end() && link->fromPort < static_cast<int>(from->second.outTypes.size()))
                    width = std::max(width, std::max(1, shadergraph::components(from->second.outTypes[static_cast<size_t>(link->fromPort)])));
        auto concrete = [&](PortType t) { return t == PortType::Dynamic ? shadergraph::vectorOf(width ? width : 1) : t; };
        for (PortType& t : info.inTypes) t = concrete(t);
        for (PortType& t : info.outTypes) t = concrete(t);
    }

    n.id = node.id;
    n.x = node.x;
    n.y = node.y;
    n.title = nodeTitle(node);
    n.description = info.def ? info.def->description : std::string();
    n.error = errorOf(node.id);
    bool wideOption = false;
    if (info.def)
        for (const OptionDef& o : info.def->options) {
            if (!optionRow(o, !info.form)) continue;
            info.options.push_back(&o);
            n.options.push_back(tr(o.name.c_str()));
            wideOption |= o.name == "Curve" || o.name == "Gradient";
        }
    const std::vector<bool> visible = info.form ? inputVisibility(node, info.ins) : std::vector<bool>(info.ins.size(), true);
    for (size_t i = 0; i < info.ins.size(); ++i) {
        editor::CanvasPort& p = n.ins.emplace_back();
        const bool flow = info.ins[i].type == PortType::Flow;
        p.name = flow && info.ins[i].name == "Flow" ? std::string() : info.ins[i].name;  // a flow input is named only when there are several
        p.color = typeColor(info.inTypes[i]);
        p.visible = visible[i] && !(flow && block);
        p.flow = flow;
        p.connected = graph().linkTo(node.id, static_cast<int>(i)) != nullptr;
        if (flow)
            for (const Link& link : graph().links) p.connected |= link.toNode == node.id && link.toPort == static_cast<int>(i);
        if (!info.form) p.inlineWidth = inlineWidth(info.ins[i], info.inTypes[i]);
    }
    for (size_t i = 0; i < info.outs.size(); ++i) {
        editor::CanvasPort& p = n.outs.emplace_back();
        p.color = typeColor(info.outTypes[i]);
        p.flow = kind != ContextKind::None;  // a context's Flow leaves at its bottom
        p.arrow = block;                     // a trigger block's Spawn flow leaves on the right of its title
        if (!info.form) p.name = info.outs[i].name;
        for (const Link& link : graph().links) p.connected |= link.fromNode == node.id && link.fromPort == static_cast<int>(i);
    }
    if (block) {
        n.header = info.def ? blockColor(info.def->category) : eui::hueFill(eui::Hue::Gray);
        n.headerHeight = kBlockHeader;
        n.disabled = doc_.disabled(node.id);
    } else if (kind != ContextKind::None) {
        n.header = contextColor(kind);
        n.headerHeight = kContextHeader;
        n.titleScale = 1.15f;
        n.labelColumn = kLabelColumn;
        n.minWidth = kContextWidth;
        if (kind != ContextKind::Event) n.addRowLabel = tr("+ Add block");
    } else {
        n.header = operatorColor(info.def ? info.def->category : std::string());
        n.headerHeight = kHeader;
        n.optionWidth = wideOption ? 150.0f : 120.0f;
    }
}

void VfxGraphEditor::canvasNodes(std::vector<editor::CanvasNode>& nodes) {
    pushDownOverlaps();
    info_.clear();
    for (const Node& node : graph().nodes) {
        if (isBlock(node.type)) continue;
        editor::CanvasNode& n = nodes.emplace_back();
        describeNode(node, n);
        if (auto it = doc_.blocks.find(node.id); it != doc_.blocks.end() && n.labelColumn > 0.0f)
            for (NodeId b : it->second)
                if (const Node* block = graph().find(b)) describeNode(*block, n.rows.emplace_back());
    }
}

void VfxGraphEditor::canvasLinks(std::vector<editor::CanvasLink>& links) {
    for (const Link& l : graph().links) {
        auto from = info_.find(l.fromNode);
        const PortType t = from != info_.end() && l.fromPort < static_cast<int>(from->second.outTypes.size())
                               ? from->second.outTypes[static_cast<size_t>(l.fromPort)]
                               : PortType::Float;
        links.push_back({{l.fromNode, l.fromPort, true}, {l.toNode, l.toPort, false}, typeColor(t)});
    }
}

PortType VfxGraphEditor::pinType(editor::CanvasPin pin) const {
    auto it = info_.find(pin.node);
    if (it == info_.end() || pin.port < 0) return PortType::Float;
    const std::vector<PortType>& types = pin.output ? it->second.outTypes : it->second.inTypes;
    return static_cast<size_t>(pin.port) < types.size() ? types[static_cast<size_t>(pin.port)] : PortType::Float;
}

// ==================================================================================== widgets on the canvas

bool VfxGraphEditor::drawInlineValue(Node& node, int input, const PortDef& port, PortType type, ImVec2 at, float width) {
    bool c = false;
    const float z = graph().zoom;
    ImGui::PushID(input);
    const float h = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - h * 0.5f));
    if (port.binding != Binding::None) {
        // bound to the particle (color, alpha, position): link an operator to replace it
        ImGui::TextDisabled("%s", bindingLabel(port.binding));
        ImGui::SetItemTooltip("%s", tr("Uses the particle's value. Link an operator (Color, a property, ...) to replace it."));
        ImGui::PopID();
        return false;
    }
    if (type == PortType::Texture2D) {
        c = assetPicker("t", AssetType::Texture, node.textures[input], width * z);
    } else if (shadergraph::isVector(type) || type == PortType::Bool) {
        auto it = node.values.find(input);
        if (it == node.values.end()) it = node.values.emplace(input, port.value).first;
        std::array<float, 4>& v = it->second;
        if (port.color) {
            c = ImGui::ColorEdit4("##c", v.data(),
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float |
                                      (type == PortType::Vec3 ? ImGuiColorEditFlags_NoAlpha : 0));
        } else if (type == PortType::Bool) {
            bool b = v[0] != 0;
            if (ImGui::Checkbox("##b", &b)) v[0] = b ? 1.0f : 0.0f, c = true;
        } else {
            const int n = std::max(1, shadergraph::components(type));
            const float field = std::min(width / static_cast<float>(n), 70.0f) - 2;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2 * z, 0));
            for (int k = 0; k < n; ++k) {
                if (k) ImGui::SameLine();
                ImGui::PushID(k);
                ImGui::SetNextItemWidth(field * z);
                c |= ImGui::DragFloat("##v", &v[static_cast<size_t>(k)], 0.01f, 0.0f, 0.0f, "%.3g");
                ImGui::PopID();
            }
            ImGui::PopStyleVar();
        }
    }
    ImGui::PopID();
    return c;
}

// Options and unlinked input values of a context, a block or an operator (the canvas draws the
// labels and pins), and a block's on / off switch.
void VfxGraphEditor::drawNodeWidgets(const editor::CanvasNode& cn, const editor::CanvasNodeLayout& l, float z) {
    Node* node = graph().find(cn.id);
    auto infoIt = info_.find(cn.id);
    if (!node || infoIt == info_.end() || z < 0.45f) return;
    const NodeInfo& info = infoIt->second;
    bool c = false, choice = false;
    for (size_t i = 0; i < info.options.size() && i < l.optionWidgets.size(); ++i) {
        const OptionDef& o = *info.options[i];
        ImGui::SetCursorScreenPos(ImVec2(l.optionWidgets[i].x, l.optionWidgets[i].y - ImGui::GetFrameHeight() * 0.5f));
        ImGui::PushID(o.name.c_str());
        const int old = node->choices.count(o.name) ? node->choices[o.name] : o.defaultChoice;
        if (drawOption(*node, o, l.optionWidths[i], false)) {
            c = true;
            if (!o.choices.empty() && node->choices[o.name] != old) choice = true;
        }
        ImGui::PopID();
    }
    if (choice) choicesChanged(*node, info.ins);
    for (size_t i = 0; i < info.ins.size() && i < cn.ins.size(); ++i) {
        const editor::CanvasPort& port = cn.ins[i];
        if (!port.visible || port.flow) continue;
        if (port.connected) {
            if (info.form) {
                const float fontSize = ImGui::GetFontSize();
                ImGui::GetWindowDrawList()->AddText(nullptr, fontSize, ImVec2(l.inValues[i].x, l.inValues[i].y - fontSize * 0.5f), eui::color(eui::Role::Info, 0.8f),
                                                    tr("(linked)"));
            }
            continue;
        }
        const float width = info.form ? l.inWidths[i] / z : inlineWidth(info.ins[i], info.inTypes[i]);
        c |= drawInlineValue(*node, static_cast<int>(i), info.ins[i], info.inTypes[i], l.inValues[i], width);
    }
    if (isBlock(node->type)) {
        const float h = ImGui::GetFrameHeight();
        ImGui::SetCursorScreenPos(ImVec2(l.max.x - h - 4 * z, l.min.y + (l.header - h) * 0.5f));
        bool enabled = !doc_.disabled(node->id);
        if (ImGui::Checkbox("##on", &enabled)) {
            node->choices["__disabled"] = enabled ? 0 : 1;
            c = true;
        }
        ImGui::SetItemTooltip("%s", tr("Enabled (a disabled block is not compiled)"));
    }
    if (c) changed();
}

void VfxGraphEditor::pushNormalUi() {
    ImGui::PushFont(nullptr, uiFontSize_ > 0.0f ? uiFontSize_ : ImGui::GetStyle().FontSizeBase);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, uiFramePadding_);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, uiInnerSpacing_);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiFrameRounding_);
}

void VfxGraphEditor::popNormalUi() {
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
}

// ==================================================================================== edits from the canvas

void VfxGraphEditor::moveNodes(const std::set<editor::CanvasNodeId>& nodes, float dx, float dy) {
    for (NodeId id : nodes)
        if (Node* n = graph().find(id); n && !isBlock(n->type)) {  // blocks move with their context
            n->x += dx;
            n->y += dy;
        }
    document_.changed();
    ++revision_;  // positions are saved too (no recompile needed)
}

void VfxGraphEditor::bringToFront(editor::CanvasNodeId node) {
    auto it = std::find_if(graph().nodes.begin(), graph().nodes.end(), [&](const Node& n) { return n.id == node; });
    if (it != graph().nodes.end()) std::rotate(it, it + 1, graph().nodes.end());
}

bool VfxGraphEditor::connect(editor::CanvasPin output, editor::CanvasPin input) {
    std::string why;
    if (doc_.connect(output.node, output.port, input.node, input.port, &why)) {
        changed();
        return true;
    }
    if (!why.empty()) logWarn("{}", trf("Cannot connect: {}", why));
    return false;
}

editor::CanvasPin VfxGraphEditor::detachInput(editor::CanvasPin input) {
    const Link* link = graph().linkTo(input.node, input.port);
    if (!link) return {};
    const editor::CanvasPin from{link->fromNode, link->fromPort, true};
    graph().disconnectInput(input.node, input.port);
    changed();
    return from;
}

void VfxGraphEditor::deleteLink(const editor::CanvasLink& link) {
    const auto it = std::find_if(graph().links.begin(), graph().links.end(), [&](const Link& l) {
        return l.fromNode == link.from.node && l.fromPort == link.from.port && l.toNode == link.to.node && l.toPort == link.to.port;
    });
    if (it == graph().links.end()) return;
    graph().links.erase(it);
    changed();
}

void VfxGraphEditor::disconnectNodes(const std::set<editor::CanvasNodeId>& nodes) {
    graph().links.erase(
        std::remove_if(graph().links.begin(), graph().links.end(), [&](const Link& l) { return nodes.count(l.fromNode) || nodes.count(l.toNode); }),
        graph().links.end());
    changed();
}

void VfxGraphEditor::deleteNodes(const std::set<editor::CanvasNodeId>& nodes) {
    bool any = false;
    for (NodeId id : nodes)
        if (graph().find(id)) {  // (a block of a context deleted before it is gone already)
            doc_.remove(id);
            any = true;
        }
    selection().clear();
    if (any) changed();
}

void VfxGraphEditor::nodeClicked(editor::CanvasNodeId node, bool doubleClick) {
    inspectorTab_ = InspectorTab::Node;
    if (doubleClick)
        if (const Node* n = graph().find(node); n && n->type == "property") {
            selectedProperty_ = n->texts.count("Property") ? n->texts.at("Property") : std::string();
            inspectorTab_ = InspectorTab::Property;
        }
}

// Items of the node menu before the canvas's Disconnect all / Delete: a block's place and switch.
void VfxGraphEditor::nodeMenu(const std::set<editor::CanvasNodeId>& selected) {
    const NodeId one = selected.size() == 1 ? *selected.begin() : kNoNode;
    Node* n = graph().find(one);
    const NodeId context = one ? doc_.contextOf(one) : kNoNode;
    if (n && context) {
        ImGui::Separator();
        const bool off = doc_.disabled(one);
        if (ImGui::MenuItem(off ? tr("Enable") : tr("Disable"))) {
            n->choices["__disabled"] = off ? 0 : 1;
            changed();
        }
        const auto& list = doc_.blocks[context];
        const int index = static_cast<int>(std::find(list.begin(), list.end(), one) - list.begin());
        const int count = static_cast<int>(list.size());
        if (ImGui::MenuItem(tr("Move up"), nullptr, false, index > 0)) {
            doc_.moveBlock(one, context, index - 1);
            changed();
        }
        if (ImGui::MenuItem(tr("Move down"), nullptr, false, index + 1 < count)) {
            doc_.moveBlock(one, context, index + 1);
            changed();
        }
        if (ImGui::MenuItem(tr("Insert block above..."))) {
            openBlockMenu_ = true;
            blockMenuContext_ = context;
            blockMenuAt_ = index;
        }
    }
    if (n && contextKind(n->type) != ContextKind::None && contextKind(n->type) != ContextKind::Event && ImGui::MenuItem(tr("Add block..."))) addRowClicked(one);
}

void VfxGraphEditor::canvasDrop(float x, float y) {
    // properties dropped from the blackboard
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("VFX_PROPERTY")) {
        const NodeId id = addNode("property", ImVec2(x, y));
        graph().find(id)->texts["Property"] = static_cast<const char*>(p->Data);
        changed();
    }
}

void VfxGraphEditor::addRowClicked(editor::CanvasNodeId node) {
    openBlockMenu_ = true;
    blockMenuContext_ = node;
    blockMenuAt_ = -1;
}

bool VfxGraphEditor::canDropRow(editor::CanvasNodeId row, editor::CanvasNodeId container) {
    const Node* b = graph().find(row);
    const Node* c = graph().find(container);
    return b && c && (blockContexts(b->type) & contextBit(contextKind(c->type)));
}

void VfxGraphEditor::dropRow(editor::CanvasNodeId row, editor::CanvasNodeId container, int index) {
    doc_.moveBlock(row, container, index);
    changed();
}

void VfxGraphEditor::drawOverlay(ImVec2 min, ImVec2 max) {
    drawNotePopups();
    if (showPreview_) drawPreviewPanel(min, max);
}

void VfxGraphEditor::drawCanvas() {
    // what popups opened from the canvas's widgets go back to (the canvas draws at its zoom)
    const ImGuiStyle& style = ImGui::GetStyle();
    uiFontSize_ = style.FontSizeBase;
    uiFramePadding_ = style.FramePadding;
    uiInnerSpacing_ = style.ItemInnerSpacing;
    uiFrameRounding_ = style.FrameRounding;
    canvas_.setKeyboardNav(false);  // Space would press the last clicked button ("+ Add block") instead of opening the search
    editor::CanvasView v = view();
    canvas_.draw(*this, v, focused_);
    setView(v);
    const ImVec2 size(canvas_.canvasMax().x - canvas_.canvasMin().x, canvas_.canvasMax().y - canvas_.canvasMin().y);
    if (frameAfterLayout_ && size.x > 100 && size.y > 100) {
        frameAfterLayout_ = false;
        frameNodes(false);
    }
}

// ==================================================================================== notes

int VfxGraphEditor::noteAt(float x, float y) const {
    for (int i = static_cast<int>(graph().notes.size()) - 1; i >= 0; --i) {
        const shadergraph::Note& n = graph().notes[static_cast<size_t>(i)];
        if (x >= n.x && x <= n.x + n.w && y >= n.y && y <= n.y + n.h) return i;
    }
    return -1;
}

void VfxGraphEditor::drawNotes() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const editor::CanvasView v = view();
    const float z = v.zoom;
    for (const shadergraph::Note& n : graph().notes) {
        const ImVec2 a = canvas_.toScreen(v, n.x, n.y), b = canvas_.toScreen(v, n.x + n.w, n.y + n.h);
        dl->AddRectFilled(a, b, eui::hueFill(eui::Hue::Yellow, 0.5f), eui::rounding(eui::Shape::Node) * z);
        dl->AddRect(a, b, eui::hueFill(eui::Hue::Yellow), eui::rounding(eui::Shape::Node) * z);
        const float pad = 8.0f * z;
        dl->PushClipRect(a, b, true);
        dl->AddText(nullptr, ImGui::GetFontSize(), ImVec2(a.x + pad, a.y + pad), eui::color(eui::Role::Text), n.text.c_str(), nullptr, b.x - a.x - 2 * pad);
        dl->PopClipRect();
    }
}

void VfxGraphEditor::drawBackground(ImVec2 min, ImVec2 max, float zoom) {
    ImGuiIO& io = ImGui::GetIO();
    // a note being dragged (started in backgroundClicked)
    if (dragNote_ >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || dragNote_ >= static_cast<int>(graph().notes.size())) {
            dragNote_ = -1;
        } else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f) && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)) {
            shadergraph::Note& n = graph().notes[static_cast<size_t>(dragNote_)];
            n.x += io.MouseDelta.x / zoom;
            n.y += io.MouseDelta.y / zoom;
            document_.changed();
            ++revision_;
        }
    }
    drawNotes();
    if (graph().nodes.empty()) {
        const char* text = tr("Empty effect: right-click or Space adds contexts (Spawn, Initialize, Update, Output).");
        const ImVec2 ts = ImGui::CalcTextSize(text, nullptr);
        const float scale = uiFontSize_ / ImGui::GetFontSize();  // the canvas's font follows the zoom: the hint does not
        ImGui::GetWindowDrawList()->AddText(nullptr, uiFontSize_, ImVec2((min.x + max.x - ts.x * scale) * 0.5f, (min.y + max.y) * 0.5f),
                                            eui::color(eui::Role::TextDim), text);
    }
}

bool VfxGraphEditor::backgroundClicked(float x, float y, ImGuiMouseButton button, bool doubleClick) {
    const int note = noteAt(x, y);
    if (button == ImGuiMouseButton_Right) {
        if (note < 0) return false;
        editNote_ = note;
        openNoteMenu_ = true;
        return true;
    }
    if (button != ImGuiMouseButton_Left) return false;
    if (note >= 0) {
        if (doubleClick) {
            editNote_ = note;
            noteText_ = graph().notes[static_cast<size_t>(note)].text;
            openNoteEditor_ = true;
        } else {
            dragNote_ = note;
        }
        return true;
    }
    // a click on empty space shows the effect's settings (unless it adds to the selection)
    const ImGuiIO& io = ImGui::GetIO();
    if ((!io.KeyCtrl && !io.KeyShift) || selection().empty()) inspectorTab_ = InspectorTab::Effect;
    return false;
}

void VfxGraphEditor::extendBounds(float& minX, float& minY, float& maxX, float& maxY) {
    for (const shadergraph::Note& n : graph().notes) {
        minX = std::min(minX, n.x);
        minY = std::min(minY, n.y);
        maxX = std::max(maxX, n.x + n.w);
        maxY = std::max(maxY, n.y + n.h);
    }
}

void VfxGraphEditor::drawNotePopups() {
    if (openNoteMenu_) {
        ImGui::OpenPopup("noteMenu");
        openNoteMenu_ = false;
    }
    if (ImGui::BeginPopup("noteMenu")) {
        if (ImGui::MenuItem(tr("Edit note")) && editNote_ >= 0 && editNote_ < static_cast<int>(graph().notes.size())) {
            noteText_ = graph().notes[static_cast<size_t>(editNote_)].text;
            openNoteEditor_ = true;
        }
        if (ImGui::MenuItem(tr("Delete note")) && editNote_ >= 0 && editNote_ < static_cast<int>(graph().notes.size())) {
            graph().notes.erase(graph().notes.begin() + editNote_);
            editNote_ = -1;
            changed();
        }
        ImGui::EndPopup();
    }
    if (openNoteEditor_) {
        ImGui::OpenPopup("editNote");
        openNoteEditor_ = false;
    }
    if (ImGui::BeginPopup("editNote")) {
        if (editNote_ >= 0 && editNote_ < static_cast<int>(graph().notes.size())) {
            shadergraph::Note& n = graph().notes[static_cast<size_t>(editNote_)];
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            if (inputString("##note", noteText_, true, ImVec2(360, 140))) {
                n.text = noteText_;
                changed();
            }
            float wh[2] = {n.w, n.h};
            ImGui::SetNextItemWidth(200);
            if (ImGui::DragFloat2(tr("Size"), wh, 1.0f, 80.0f, 1200.0f, "%.0f")) {
                n.w = wh[0];
                n.h = wh[1];
                changed();
            }
        } else {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// ==================================================================================== node search

void VfxGraphEditor::drawSearchPopup() {
    if (!search_.isOpen()) return;
    const editor::CanvasPin pin = search_.pin();
    const bool filterByPin = pin.valid() && info_.count(pin.node);
    const PortType type = filterByPin ? pinType(pin) : PortType::Float;
    const bool flowPin = filterByPin && type == PortType::Flow;  // only contexts continue a flow

    struct Choice {
        const NodeDef* def = nullptr;
        const Property* property = nullptr;
        const shadergraph::EngineInput* engine = nullptr;
    };
    std::vector<editor::NodeSearchEntry> entries;
    std::vector<Choice> choices;
    for (const NodeDef& def : NodeLibrary::instance().all()) {
        const bool isContext = contextKind(def.id) != ContextKind::None;
        if (isBlock(def.id) || (def.hidden && !isContext)) continue;
        if (filterByPin && flowPin != isContext) continue;
        if (filterByPin) {
            Node sample;
            sample.type = def.id;
            for (const OptionDef& o : def.options)
                if (o.choices.empty()) sample.texts[o.name] = o.defaultText;
            if (!hasCompatiblePort(sample, type, pin.output)) continue;
        }
        // contexts first ("  " sorts before the categories' letters)
        entries.push_back({def.name, isContext ? std::string("  ") + tr("Contexts") : def.category, def.description, def.keywords, def.id});
        choices.push_back({&def, nullptr, nullptr});
    }
    if (!flowPin) {
        for (const Property& p : graph().properties) {
            entries.push_back({p.name, tr("Properties"), std::string(), {}, "property:" + p.id});
            choices.push_back({nullptr, &p, nullptr});
        }
        for (const shadergraph::EngineInput& e : shadergraph::engineInputs()) {
            if (filterByPin && (pin.output || !shadergraph::canConnect(e.type, type))) continue;
            entries.push_back({e.group + " " + e.name, tr("Engine Inputs"), std::string(), {}, "engine:" + e.id});
            choices.push_back({nullptr, nullptr, &e});
        }
    }
    const int picked = search_.draw("##vfxsearch", entries, filterByPin);
    if (picked < 0) return;

    const Choice& choice = choices[static_cast<size_t>(picked)];
    const bool context = choice.def && contextKind(choice.def->id) != ContextKind::None;
    ImVec2 pos(search_.x(), search_.y());
    if (context) {
        pos.x -= kContextWidth * 0.5f;
        if (pin.valid() && !pin.output) pos.y -= 320.0f;  // feeds the pin from above
    }
    NodeId id = kNoNode;
    if (choice.property) {
        id = addNode("property", pos);
        graph().find(id)->texts["Property"] = choice.property->id;
    } else if (choice.engine) {
        id = addNode("engine", pos);
        graph().find(id)->texts["Input"] = choice.engine->id;
    } else {
        id = addNode(choice.def->id, pos);
    }
    if (filterByPin) {
        std::vector<PortDef> ins, outs;
        NodeLibrary::instance().portsOf(*graph().find(id), ins, outs, &graph());
        if (pin.output) {
            for (size_t i = 0; i < ins.size(); ++i)
                if (shadergraph::canConnect(type, ins[i].type) && doc_.connect(pin.node, pin.port, id, static_cast<int>(i))) break;
        } else {
            for (size_t i = 0; i < outs.size(); ++i)
                if (shadergraph::canConnect(outs[i].type, type) && doc_.connect(id, static_cast<int>(i), pin.node, pin.port)) break;
            if (!context) graph().find(id)->x -= 240;
        }
    }
    changed();
}

// ==================================================================================== block menu

void VfxGraphEditor::drawBlockMenu() {
    if (openBlockMenu_) {
        ImGui::OpenPopup("##vfxblocks");
        openBlockMenu_ = false;
        blockSearch_.clear();
        ImGui::SetNextWindowPos(ImGui::GetIO().MousePos);
    }
    ImGui::SetNextWindowSize(ImVec2(360, 460));
    if (!ImGui::BeginPopup("##vfxblocks")) return;
    const Node* context = graph().find(blockMenuContext_);
    if (!context) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const uint8_t bit = contextBit(contextKind(context->type));
    ImGui::TextDisabled("%s", trf("Add a block to {}", nodeTitle(*context)).c_str());
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    inputString("##bq", blockSearch_);
    const std::string q = lower(blockSearch_);
    std::map<std::string, std::vector<const NodeDef*>> byCategory;
    std::vector<const NodeDef*> flat;
    std::vector<std::pair<int, const NodeDef*>> ranked;
    for (const NodeDef& def : NodeLibrary::instance().all()) {
        if (!(blockContexts(def.id) & bit)) continue;
        if (!q.empty()) {
            // names first ("angle" -> Set Angle Random, not Set Attribute whose options mention angles)
            const std::string name = lower(def.name);
            int score = name.rfind(q, 0) == 0 ? 100 : name.find(q) != std::string::npos ? 80 : lower(def.category).find(q) != std::string::npos ? 30 : 0;
            for (const std::string& k : def.keywords)
                if (lower(k).find(q) != std::string::npos) score = std::max(score, 20);
            if (!score) continue;
            ranked.push_back({score, &def});
        }
        std::string category = def.category;
        if (category.rfind("Block/", 0) == 0) category = category.substr(6);
        byCategory[category].push_back(&def);
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [score, def] : ranked) flat.push_back(def);
    auto item = [&](const NodeDef& def) {
        if (ImGui::Selectable((def.name + "##" + def.id).c_str())) {
            addBlock(blockMenuContext_, def.id, blockMenuAt_);
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::IsItemHovered() && !def.description.empty()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
            ImGui::TextUnformatted(def.description.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    };
    ImGui::BeginChild("blocks");
    if (!q.empty()) {
        for (const NodeDef* def : flat) item(*def);
        if (flat.empty()) ImGui::TextDisabled("%s", tr("Nothing found."));
        if (!flat.empty() && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))) {
            addBlock(blockMenuContext_, flat.front()->id, blockMenuAt_);
            ImGui::CloseCurrentPopup();
        }
    } else {
        for (const auto& [category, list] : byCategory) {
            if (!ImGui::TreeNodeEx(category.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
            for (const NodeDef* def : list) item(*def);
            ImGui::TreePop();
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}

}  // namespace me::vfxgraph
