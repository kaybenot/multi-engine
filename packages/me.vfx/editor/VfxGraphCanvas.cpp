// VFX Graph window: the canvas (contexts with their stacked blocks, operators, links), the node
// search and the block menu.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include <imgui_internal.h>  // ImRect, BeginDragDropTargetCustom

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


ImVec2 add(ImVec2 a, ImVec2 b, float s) { return ImVec2(a.x + b.x * s, a.y + b.y * s); }

ImVec2 bezier(ImVec2 p0, ImVec2 p1, ImVec2 p2, ImVec2 p3, float t) {
    const float u = 1 - t;
    const float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    return ImVec2(a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y);
}

void controls(ImVec2 p0, ImVec2 d0, ImVec2 p3, ImVec2 d3, float zoom, ImVec2& c1, ImVec2& c2) {
    const float dist = std::sqrt((p3.x - p0.x) * (p3.x - p0.x) + (p3.y - p0.y) * (p3.y - p0.y));
    const float d = std::max(40.0f * zoom, dist * 0.4f);
    c1 = add(p0, d0, d);
    c2 = add(p3, d3, d);
}

bool hasCompatiblePort(const Node& sample, PortType type, bool needInput) {
    std::vector<PortDef> ins, outs;
    NodeLibrary::instance().portsOf(sample, ins, outs);
    for (const PortDef& p : needInput ? ins : outs)
        if (needInput ? shadergraph::canConnect(type, p.type) : shadergraph::canConnect(p.type, type)) return true;
    return false;
}

}  // namespace

// ==================================================================================== layout

ImVec2 VfxGraphEditor::toScreen(float x, float y) const {
    return ImVec2(canvasMin_.x + (x - graph().viewX) * graph().zoom, canvasMin_.y + (y - graph().viewY) * graph().zoom);
}

ImVec2 VfxGraphEditor::toGraph(ImVec2 s) const {
    return ImVec2((s.x - canvasMin_.x) / graph().zoom + graph().viewX, (s.y - canvasMin_.y) / graph().zoom + graph().viewY);
}

std::vector<bool> VfxGraphEditor::inputVisibility(const Node& node, const std::vector<PortDef>& ins) const { return visibleInputs(node, ins); }

int VfxGraphEditor::bodyRows(const Node& node, Layout& l) const {
    l.optionRows = 0;
    if (l.def)
        for (const OptionDef& o : l.def->options)
            if (optionRow(o, false)) ++l.optionRows;
    l.inVisible = inputVisibility(node, l.inDefs);
    int rows = l.optionRows;
    for (size_t i = 0; i < l.inDefs.size(); ++i)
        if (l.inVisible[i] && l.inDefs[i].type != PortType::Flow) ++rows;
    return rows;
}

void VfxGraphEditor::placeRows(const Node& node, Layout& l, float x, float y, float width) {
    (void)node;
    l.bodyY = y;
    l.rowX = x;
    l.rowWidth = width;
    l.ins.assign(l.inDefs.size(), Pin{});
    int row = l.optionRows;
    for (size_t i = 0; i < l.inDefs.size(); ++i) {
        if (!l.inVisible[i] || l.inDefs[i].type == PortType::Flow) continue;
        l.ins[i] = {toScreen(x, y + (static_cast<float>(row) + 0.5f) * kRow), ImVec2(-1, 0), true};
        ++row;
    }
}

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

void VfxGraphEditor::layoutNodes() {
    pushDownOverlaps();
    layout_.clear();
    const float z = graph().zoom;
    for (const Node& node : graph().nodes) {
        if (isBlock(node.type)) continue;
        Layout& l = layout_[node.id];
        l.def = NodeLibrary::instance().find(node.type);
        l.kind = contextKind(node.type);
        NodeLibrary::instance().portsOf(node, l.inDefs, l.outDefs, &graph());
        for (const PortDef& p : l.inDefs) l.inTypes.push_back(p.type);
        for (const PortDef& p : l.outDefs) l.outTypes.push_back(p.type);

        if (l.kind != ContextKind::None) {
            // ---- a context: flow in on top, rows, its blocks, "+", flow out at the bottom
            const float w = kContextWidth;
            float y = node.y + kContextHeader;
            bodyRows(node, l);
            placeRows(node, l, node.x, y, w);
            y += static_cast<float>(bodyRows(node, l)) * kRow;
            std::vector<int> flows;
            for (size_t i = 0; i < l.inDefs.size(); ++i)
                if (l.inDefs[i].type == PortType::Flow) flows.push_back(static_cast<int>(i));
            for (size_t k = 0; k < flows.size(); ++k)
                l.ins[static_cast<size_t>(flows[k])] = {toScreen(node.x + w * static_cast<float>(k + 1) / static_cast<float>(flows.size() + 1), node.y),
                                                         ImVec2(0, -1), true};
            auto it = doc_.blocks.find(node.id);
            if (it != doc_.blocks.end()) {
                y += 4;
                for (NodeId b : it->second) {
                    const Node* block = graph().find(b);
                    if (!block) continue;
                    Layout& bl = layout_[b];
                    bl.def = NodeLibrary::instance().find(block->type);
                    bl.context = node.id;
                    NodeLibrary::instance().portsOf(*block, bl.inDefs, bl.outDefs, &graph());
                    for (const PortDef& p : bl.inDefs) bl.inTypes.push_back(p.type);
                    for (const PortDef& p : bl.outDefs) bl.outTypes.push_back(p.type);
                    bl.min = toScreen(node.x + kBlockInset, y);
                    bl.header = kBlockHeader * z;
                    const int rows = bodyRows(*block, bl);
                    placeRows(*block, bl, node.x, y + kBlockHeader, w);
                    // trigger blocks: their Spawn flow leaves on the right of the title
                    for (size_t i = 0; i < bl.outDefs.size(); ++i)
                        bl.outs.push_back({toScreen(node.x + w, y + kBlockHeader * 0.5f), ImVec2(1, 0), true});
                    y += kBlockHeader + static_cast<float>(rows) * kRow + (rows ? 4.0f : 0.0f);
                    bl.max = toScreen(node.x + w - kBlockInset, y);
                    y += kBlockGap;
                }
            }
            if (l.kind != ContextKind::Event) {
                l.addMin = toScreen(node.x + kBlockInset, y + 3);
                l.addMax = toScreen(node.x + w - kBlockInset, y + kAddRow - 3);
                y += kAddRow;
            }
            y += 6;
            l.header = kContextHeader * z;
            l.min = toScreen(node.x, node.y);
            l.max = toScreen(node.x + w, y);
            for (size_t i = 0; i < l.outDefs.size(); ++i) l.outs.push_back({toScreen(node.x + w * 0.5f, y), ImVec2(0, 1), true});
            continue;
        }

        // ---- an operator: inputs left, outputs right (like the Shader Graph)
        l.operatorNode = true;
        // dynamic ports take the widest connected type (for colors)
        int width = 0;
        for (size_t i = 0; i < l.inDefs.size(); ++i)
            if (const Link* link = graph().linkTo(node.id, static_cast<int>(i)); link && l.inDefs[i].type == PortType::Dynamic)
                if (auto from = layout_.find(link->fromNode); from != layout_.end() && link->fromPort < static_cast<int>(from->second.outTypes.size()))
                    width = std::max(width, std::max(1, shadergraph::components(from->second.outTypes[static_cast<size_t>(link->fromPort)])));
        auto concrete = [&](PortType t) { return t == PortType::Dynamic ? shadergraph::vectorOf(width ? width : 1) : t; };
        for (PortType& t : l.inTypes) t = concrete(t);
        for (PortType& t : l.outTypes) t = concrete(t);
        const std::string title = nodeTitle(node);
        float w = ImGui::CalcTextSize(title.c_str()).x + 30;
        l.optionRows = 0;
        if (l.def)
            for (const OptionDef& o : l.def->options) {
                if (!optionRow(o, true)) continue;
                ++l.optionRows;
                w = std::max(w, ImGui::CalcTextSize(o.name.c_str()).x + (o.name == "Curve" || o.name == "Gradient" ? 150.0f : 120.0f));
            }
        l.inVisible.assign(l.inDefs.size(), true);
        const int rows = std::max(static_cast<int>(l.inDefs.size()), static_cast<int>(l.outDefs.size()));
        for (int i = 0; i < rows; ++i) {
            float rw = 2 * kPad + 16;
            if (i < static_cast<int>(l.inDefs.size())) {
                const PortDef& p = l.inDefs[static_cast<size_t>(i)];
                rw += ImGui::CalcTextSize(p.name.c_str()).x + 6;
                if (!graph().linkTo(node.id, i)) {
                    const PortType t = l.inTypes[static_cast<size_t>(i)];
                    rw += p.binding != Binding::None ? 70.0f
                          : t == PortType::Texture2D ? 96.0f
                          : (p.color || t == PortType::Bool) ? 26.0f
                          : shadergraph::isVector(t) ? kField * static_cast<float>(shadergraph::components(t))
                                                     : 0.0f;
                }
            }
            if (i < static_cast<int>(l.outDefs.size())) rw += ImGui::CalcTextSize(l.outDefs[static_cast<size_t>(i)].name.c_str()).x + 16;
            w = std::max(w, rw);
        }
        w = std::max(w, 130.0f);
        const float h = kHeader + static_cast<float>(l.optionRows + rows) * kRow + 6;
        l.header = kHeader * z;
        l.min = toScreen(node.x, node.y);
        l.max = toScreen(node.x + w, node.y + h);
        l.bodyY = node.y + kHeader;
        l.rowX = node.x;
        l.rowWidth = w;
        const float firstRow = node.y + kHeader + static_cast<float>(l.optionRows) * kRow + kRow * 0.5f + 2;
        for (size_t i = 0; i < l.inDefs.size(); ++i) l.ins.push_back({toScreen(node.x, firstRow + static_cast<float>(i) * kRow), ImVec2(-1, 0), true});
        for (size_t i = 0; i < l.outDefs.size(); ++i) l.outs.push_back({toScreen(node.x + w, firstRow + static_cast<float>(i) * kRow), ImVec2(1, 0), true});
    }
}

// ==================================================================================== hit tests

VfxGraphEditor::PinRef VfxGraphEditor::pinAt(ImVec2 s) const {
    const float r = std::max(8.0f, kPin * 2.0f * graph().zoom);
    auto near = [&](ImVec2 p) { return (p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y) < r * r; };
    for (auto it = layout_.rbegin(); it != layout_.rend(); ++it) {
        const Layout& l = it->second;
        for (size_t i = 0; i < l.outs.size(); ++i)
            if (l.outs[i].visible && near(l.outs[i].pos)) return {it->first, static_cast<int>(i), true};
        for (size_t i = 0; i < l.ins.size(); ++i)
            if (l.ins[i].visible && near(l.ins[i].pos)) return {it->first, static_cast<int>(i), false};
    }
    return {};
}

NodeId VfxGraphEditor::nodeAt(ImVec2 s) const {
    for (auto it = graph().nodes.rbegin(); it != graph().nodes.rend(); ++it) {
        if (isBlock(it->type)) continue;
        auto l = layout_.find(it->id);
        if (l != layout_.end() && s.x >= l->second.min.x && s.x <= l->second.max.x && s.y >= l->second.min.y && s.y <= l->second.max.y) return it->id;
    }
    return kNoNode;
}

NodeId VfxGraphEditor::blockAt(ImVec2 s) const {
    const NodeId context = nodeAt(s);
    auto it = doc_.blocks.find(context);
    if (!context || it == doc_.blocks.end()) return kNoNode;
    for (NodeId b : it->second) {
        auto l = layout_.find(b);
        if (l != layout_.end() && s.x >= l->second.min.x && s.x <= l->second.max.x && s.y >= l->second.min.y && s.y <= l->second.max.y) return b;
    }
    return kNoNode;
}

bool VfxGraphEditor::linkPoints(const Link& link, ImVec2& p0, ImVec2& d0, ImVec2& p3, ImVec2& d3) const {
    auto a = layout_.find(link.fromNode), b = layout_.find(link.toNode);
    if (a == layout_.end() || b == layout_.end() || link.fromPort >= static_cast<int>(a->second.outs.size()) ||
        link.toPort >= static_cast<int>(b->second.ins.size()))
        return false;
    const Pin& from = a->second.outs[static_cast<size_t>(link.fromPort)];
    const Pin& to = b->second.ins[static_cast<size_t>(link.toPort)];
    if (!from.visible || !to.visible) return false;
    p0 = from.pos, d0 = from.dir, p3 = to.pos, d3 = to.dir;
    return true;
}

int VfxGraphEditor::linkAt(ImVec2 s) const {
    for (size_t i = 0; i < graph().links.size(); ++i) {
        ImVec2 p0, d0, p3, d3, c1, c2;
        if (!linkPoints(graph().links[i], p0, d0, p3, d3)) continue;
        controls(p0, d0, p3, d3, graph().zoom, c1, c2);
        for (int k = 0; k <= 24; ++k) {
            const ImVec2 p = bezier(p0, c1, c2, p3, static_cast<float>(k) / 24.0f);
            if ((p.x - s.x) * (p.x - s.x) + (p.y - s.y) * (p.y - s.y) < 36.0f) return static_cast<int>(i);
        }
    }
    return -1;
}

NodeId VfxGraphEditor::dropContext(ImVec2 s, NodeId block) const {
    const Node* b = graph().find(block);
    const NodeId context = nodeAt(s);
    const Node* c = graph().find(context);
    if (!b || !c) return kNoNode;
    return (blockContexts(b->type) & contextBit(contextKind(c->type))) ? context : kNoNode;
}

int VfxGraphEditor::dropIndex(NodeId context, float y) const {
    auto it = doc_.blocks.find(context);
    if (it == doc_.blocks.end()) return 0;
    int index = 0;
    for (NodeId b : it->second) {
        auto l = layout_.find(b);
        if (l != layout_.end() && y > (l->second.min.y + l->second.max.y) * 0.5f) index++;
    }
    return index;
}

// ==================================================================================== drawing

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

// Options and value inputs of a context / block, one row each.
bool VfxGraphEditor::drawBody(Node& node, Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float z = graph().zoom;
    const float fontSize = ImGui::GetFontSize();
    const bool widgets = z >= 0.45f;
    bool c = false;
    const float labelX = l.rowX + kBlockInset + kPad;
    const float fieldX = l.rowX + kLabelColumn;
    const float fieldW = l.rowWidth - kLabelColumn - kBlockInset - kPad;
    float y = l.bodyY;
    std::vector<PortDef> before = l.inDefs;
    bool choice = false;
    if (l.def)
        for (const OptionDef& o : l.def->options) {
            if (!optionRow(o, false)) continue;
            const ImVec2 at = toScreen(labelX, y + kRow * 0.5f);
            dl->AddText(nullptr, fontSize, ImVec2(at.x, at.y - fontSize * 0.5f), IM_COL32(170, 170, 180, 255), tr(o.name.c_str()));
            if (widgets) {
                const ImVec2 f = toScreen(fieldX, y + kRow * 0.5f);
                ImGui::SetCursorScreenPos(ImVec2(f.x, f.y - ImGui::GetFrameHeight() * 0.5f));
                ImGui::PushID(o.name.c_str());
                const int old = node.choices.count(o.name) ? node.choices[o.name] : o.defaultChoice;
                if (drawOption(node, o, fieldW * z, false)) {
                    c = true;
                    if (!o.choices.empty() && node.choices[o.name] != old) choice = true;
                }
                ImGui::PopID();
            }
            y += kRow;
        }
    if (choice) choicesChanged(node, before);
    for (size_t i = 0; i < l.inDefs.size(); ++i) {
        if (i >= l.ins.size() || !l.ins[i].visible || l.inDefs[i].type == PortType::Flow) continue;
        const ImVec2 p = l.ins[i].pos;
        const bool linked = graph().linkTo(node.id, static_cast<int>(i)) != nullptr;
        const ImU32 col = typeColor(l.inTypes[i]);
        if (linked) dl->AddCircleFilled(p, kPin * z, col);
        else dl->AddCircle(p, kPin * z, col, 0, 1.5f * std::max(z, 0.6f));
        const float rowY = p.y;
        const ImVec2 label = ImVec2(toScreen(labelX, 0).x, rowY - fontSize * 0.5f);
        dl->AddText(nullptr, fontSize, label, IM_COL32(215, 215, 220, 255), l.inDefs[i].name.c_str());
        if (!linked && widgets)
            c |= drawInlineValue(node, static_cast<int>(i), l.inDefs[i], l.inTypes[i], ImVec2(toScreen(fieldX, 0).x, rowY), fieldW);
        else if (linked) {
            const ImVec2 f = ImVec2(toScreen(fieldX, 0).x, rowY - fontSize * 0.5f);
            dl->AddText(nullptr, fontSize, f, IM_COL32(120, 160, 200, 255), tr("(linked)"));
        }
    }
    return c;
}

void VfxGraphEditor::drawContext(Node& node, Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float z = graph().zoom;
    const float fontSize = ImGui::GetFontSize();
    const float rounding = ::me::editor::ui::rounding(::me::editor::ui::Shape::Node) * z;
    const bool selected = selection_.count(node.id) > 0;
    const std::string error = errorOf(node.id);
    dl->AddRectFilled(ImVec2(l.min.x + 4 * z, l.min.y + 5 * z), ImVec2(l.max.x + 4 * z, l.max.y + 5 * z), IM_COL32(0, 0, 0, 80), rounding);
    dl->AddRectFilled(l.min, l.max, IM_COL32(34, 35, 40, 248), rounding);
    dl->AddRectFilled(l.min, ImVec2(l.max.x, l.min.y + l.header), contextColor(l.kind), rounding, ImDrawFlags_RoundTop);
    const std::string title = nodeTitle(node);
    dl->AddText(nullptr, fontSize * 1.15f, ImVec2(l.min.x + 12 * z, l.min.y + (l.header - fontSize * 1.15f) * 0.5f), IM_COL32(245, 245, 245, 255), title.c_str());
    const ImU32 border = !error.empty() ? IM_COL32(235, 70, 70, 255) : selected ? IM_COL32(255, 200, 70, 255) : IM_COL32(18, 18, 22, 255);
    dl->AddRect(l.min, l.max, border, rounding, (selected || !error.empty() ? 2.5f : 1.0f) * std::max(z, 0.6f));

    ImGui::PushID(static_cast<int>(node.id));
    bool c = drawBody(node, l);
    // flow pins
    for (size_t i = 0; i < l.inDefs.size(); ++i) {
        if (l.inDefs[i].type != PortType::Flow || i >= l.ins.size()) continue;
        const ImVec2 p = l.ins[i].pos;
        bool linked = false;
        for (const Link& link : graph().links) linked |= link.toNode == node.id && link.toPort == static_cast<int>(i);
        const float r = kPin * 1.4f * z;
        dl->AddTriangleFilled(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y - r), ImVec2(p.x, p.y + r * 0.6f),
                              linked ? IM_COL32(235, 235, 240, 255) : IM_COL32(120, 120, 130, 255));
        if (l.inDefs[i].name != "Flow") {
            const float tw = ImGui::CalcTextSize(l.inDefs[i].name.c_str()).x;
            dl->AddText(nullptr, fontSize, ImVec2(p.x - tw * 0.5f, p.y - r - fontSize - 2 * z), IM_COL32(200, 200, 210, 255), l.inDefs[i].name.c_str());
        }
    }
    for (size_t i = 0; i < l.outs.size(); ++i) {
        const ImVec2 p = l.outs[i].pos;
        const float r = kPin * 1.4f * z;
        dl->AddTriangleFilled(ImVec2(p.x - r, p.y), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r * 1.4f), IM_COL32(235, 235, 240, 255));
    }

    // blocks
    auto it = doc_.blocks.find(node.id);
    if (it != doc_.blocks.end()) {
        for (NodeId b : it->second) {
            Node* block = graph().find(b);
            auto bl = layout_.find(b);
            if (!block || bl == layout_.end()) continue;
            Layout& L = bl->second;
            const bool off = doc_.disabled(b);
            const bool sel = selection_.count(b) > 0;
            const std::string berr = errorOf(b);
            const float br = ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame) * z;
            dl->AddRectFilled(L.min, L.max, IM_COL32(46, 47, 54, 255), br);
            dl->AddRectFilled(L.min, ImVec2(L.min.x + 4 * z, L.max.y), L.def ? blockColor(L.def->category) : IM_COL32(90, 90, 90, 255), br,
                              ImDrawFlags_RoundLeft);
            dl->AddRectFilled(ImVec2(L.min.x + 4 * z, L.min.y), ImVec2(L.max.x, L.min.y + L.header), IM_COL32(56, 57, 66, 255), br, ImDrawFlags_RoundTopRight);
            dl->AddText(nullptr, fontSize, ImVec2(L.min.x + 12 * z, L.min.y + (L.header - fontSize) * 0.5f), IM_COL32(235, 235, 240, 255),
                        nodeTitle(*block).c_str());
            ImGui::PushID(static_cast<int>(b));
            if (z >= 0.45f) {
                // enable / disable
                ImGui::SetCursorScreenPos(ImVec2(L.max.x - ImGui::GetFrameHeight() - 4 * z, L.min.y + (L.header - ImGui::GetFrameHeight()) * 0.5f));
                bool enabled = !off;
                if (ImGui::Checkbox("##on", &enabled)) {
                    block->choices["__disabled"] = enabled ? 0 : 1;
                    c = true;
                }
                ImGui::SetItemTooltip("%s", tr("Enabled (a disabled block is not compiled)"));
            }
            c |= drawBody(*block, L);
            for (size_t i = 0; i < L.outs.size(); ++i) {
                const ImVec2 p = L.outs[i].pos;
                const float r = kPin * 1.3f * z;
                dl->AddTriangleFilled(ImVec2(p.x - r * 0.4f, p.y - r), ImVec2(p.x - r * 0.4f, p.y + r), ImVec2(p.x + r, p.y), IM_COL32(235, 235, 240, 255));
            }
            ImGui::PopID();
            if (off) dl->AddRectFilled(L.min, L.max, IM_COL32(20, 20, 24, 150), br);
            if (sel || !berr.empty())
                dl->AddRect(L.min, L.max, !berr.empty() ? IM_COL32(235, 70, 70, 255) : IM_COL32(255, 200, 70, 255), br, 2.0f * std::max(z, 0.6f));
        }
    }
    // "+": add a block
    if (l.kind != ContextKind::Event && z >= 0.35f) {
        ImGui::SetCursorScreenPos(l.addMin);
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(44, 45, 52, 255));
        if (ImGui::Button(tr("+ Add block"), ImVec2(l.addMax.x - l.addMin.x, l.addMax.y - l.addMin.y))) {
            openBlockMenu_ = true;
            blockMenuContext_ = node.id;
            blockMenuAt_ = -1;
        }
        ImGui::PopStyleColor();
    }
    ImGui::PopID();
    if (c) changed();
}

void VfxGraphEditor::drawOperator(Node& node, Layout& l) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float z = graph().zoom;
    const float fontSize = ImGui::GetFontSize();
    const bool selected = selection_.count(node.id) > 0;
    const std::string error = errorOf(node.id);
    const float rounding = ::me::editor::ui::rounding(::me::editor::ui::Shape::Node) * z;
    dl->AddRectFilled(ImVec2(l.min.x + 3 * z, l.min.y + 4 * z), ImVec2(l.max.x + 3 * z, l.max.y + 4 * z), IM_COL32(0, 0, 0, 70), rounding);
    dl->AddRectFilled(l.min, l.max, IM_COL32(38, 39, 44, 245), rounding);
    dl->AddRectFilled(l.min, ImVec2(l.max.x, l.min.y + l.header), operatorColor(l.def ? l.def->category : std::string()), rounding, ImDrawFlags_RoundTop);
    dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, l.min.y + (l.header - fontSize) * 0.5f), IM_COL32(240, 240, 240, 255), nodeTitle(node).c_str());
    const ImU32 border = !error.empty() ? IM_COL32(235, 70, 70, 255) : selected ? IM_COL32(255, 200, 70, 255) : IM_COL32(20, 20, 24, 255);
    dl->AddRect(l.min, l.max, border, rounding, (selected || !error.empty() ? 2.0f : 1.0f) * std::max(z, 0.6f));

    ImGui::PushID(static_cast<int>(node.id));
    bool c = false;
    const bool widgets = z >= 0.45f;
    float y = l.min.y + l.header;
    std::vector<PortDef> before = l.inDefs;
    bool choice = false;
    if (l.def)
        for (const OptionDef& o : l.def->options) {
            if (!optionRow(o, true)) continue;
            const float cy = y + kRow * z * 0.5f;
            dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, cy - fontSize * 0.5f), IM_COL32(170, 170, 180, 255), tr(o.name.c_str()));
            if (widgets) {
                const float labelW = ImGui::CalcTextSize(tr(o.name.c_str())).x + 12 * z;
                ImGui::SetCursorScreenPos(ImVec2(l.min.x + kPad * z + labelW, cy - ImGui::GetFrameHeight() * 0.5f));
                ImGui::PushID(o.name.c_str());
                const int old = node.choices.count(o.name) ? node.choices[o.name] : o.defaultChoice;
                if (drawOption(node, o, std::max(40.0f * z, l.max.x - l.min.x - 2 * kPad * z - labelW), false)) {
                    c = true;
                    if (!o.choices.empty() && node.choices[o.name] != old) choice = true;
                }
                ImGui::PopID();
            }
            y += kRow * z;
        }
    if (choice) choicesChanged(node, before);
    for (size_t i = 0; i < l.inDefs.size() && i < l.ins.size(); ++i) {
        const ImVec2 p = l.ins[i].pos;
        const bool linked = graph().linkTo(node.id, static_cast<int>(i)) != nullptr;
        const ImU32 col = typeColor(l.inTypes[i]);
        if (linked) dl->AddCircleFilled(p, kPin * z, col);
        else dl->AddCircle(p, kPin * z, col, 0, 1.5f * std::max(z, 0.6f));
        dl->AddText(nullptr, fontSize, ImVec2(p.x + 10 * z, p.y - fontSize * 0.5f), IM_COL32(215, 215, 220, 255), l.inDefs[i].name.c_str());
        if (!linked && widgets) {
            const PortDef& port = l.inDefs[i];
            const PortType t = l.inTypes[i];
            const float x = p.x + 10 * z + ImGui::CalcTextSize(port.name.c_str()).x + 6 * z;
            const float w = t == PortType::Texture2D ? 96.0f : shadergraph::isVector(t) ? kField * static_cast<float>(shadergraph::components(t)) : 26.0f;
            c |= drawInlineValue(node, static_cast<int>(i), port, t, ImVec2(x, p.y), w);
        }
    }
    for (size_t i = 0; i < l.outDefs.size() && i < l.outs.size(); ++i) {
        const ImVec2 p = l.outs[i].pos;
        bool linked = false;
        for (const Link& link : graph().links) linked |= link.fromNode == node.id && link.fromPort == static_cast<int>(i);
        const ImU32 col = typeColor(l.outTypes[i]);
        if (linked) dl->AddCircleFilled(p, kPin * z, col);
        else dl->AddCircle(p, kPin * z, col, 0, 1.5f * std::max(z, 0.6f));
        const float tw = ImGui::CalcTextSize(l.outDefs[i].name.c_str()).x;
        dl->AddText(nullptr, fontSize, ImVec2(p.x - 10 * z - tw, p.y - fontSize * 0.5f), IM_COL32(215, 215, 220, 255), l.outDefs[i].name.c_str());
    }
    ImGui::PopID();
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

// ==================================================================================== notes

int VfxGraphEditor::noteAt(ImVec2 s) const {
    for (int i = static_cast<int>(graph().notes.size()) - 1; i >= 0; --i) {
        const shadergraph::Note& n = graph().notes[static_cast<size_t>(i)];
        const ImVec2 a = toScreen(n.x, n.y), b = toScreen(n.x + n.w, n.y + n.h);
        if (s.x >= a.x && s.x <= b.x && s.y >= a.y && s.y <= b.y) return i;
    }
    return -1;
}

void VfxGraphEditor::drawNotes() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float z = graph().zoom;
    for (const shadergraph::Note& n : graph().notes) {
        const ImVec2 a = toScreen(n.x, n.y), b = toScreen(n.x + n.w, n.y + n.h);
        dl->AddRectFilled(a, b, IM_COL32(74, 68, 40, 235), ::me::editor::ui::rounding(::me::editor::ui::Shape::Node) * z);
        dl->AddRect(a, b, IM_COL32(150, 136, 70, 255), ::me::editor::ui::rounding(::me::editor::ui::Shape::Node) * z);
        const float pad = 8.0f * z;
        dl->PushClipRect(a, b, true);
        dl->AddText(nullptr, ImGui::GetFontSize(), ImVec2(a.x + pad, a.y + pad), IM_COL32(240, 232, 200, 255), n.text.c_str(), nullptr,
                    b.x - a.x - 2 * pad);
        dl->PopClipRect();
    }
}

// ==================================================================================== canvas

void VfxGraphEditor::drawCanvas() {
    // no keyboard navigation on the canvas: Space would press the last clicked button ("+ Add block")
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(26, 27, 31, 255));
    ImGui::BeginChild("canvas", ImVec2(0, 0), ImGuiChildFlags_None, flags);
    ImGui::PopStyleColor();
    canvasMin_ = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    canvasMax_ = ImVec2(canvasMin_.x + avail.x, canvasMin_.y + avail.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float z = graph().zoom;

    // grid
    const float step = 20.0f * z;
    if (step > 4.0f) {
        const float ox = std::fmod(-graph().viewX * z, step), oy = std::fmod(-graph().viewY * z, step);
        int k = static_cast<int>(std::floor(graph().viewX / 20.0f));
        for (float x = canvasMin_.x + ox; x < canvasMax_.x; x += step, ++k)
            dl->AddLine(ImVec2(x, canvasMin_.y), ImVec2(x, canvasMax_.y), k % 5 == 0 ? IM_COL32(46, 47, 53, 255) : IM_COL32(34, 35, 40, 255));
        k = static_cast<int>(std::floor(graph().viewY / 20.0f));
        for (float y = canvasMin_.y + oy; y < canvasMax_.y; y += step, ++k)
            dl->AddLine(ImVec2(canvasMin_.x, y), ImVec2(canvasMax_.x, y), k % 5 == 0 ? IM_COL32(46, 47, 53, 255) : IM_COL32(34, 35, 40, 255));
    }
    if (graph().nodes.empty()) {
        const char* text = tr("Empty effect: right-click or Space adds contexts (Spawn, Initialize, Update, Output).");
        const ImVec2 ts = ImGui::CalcTextSize(text);
        dl->AddText(ImVec2((canvasMin_.x + canvasMax_.x - ts.x) * 0.5f, (canvasMin_.y + canvasMax_.y) * 0.5f), IM_COL32(140, 140, 150, 255), text);
    }

    uiFontSize_ = ImGui::GetStyle().FontSizeBase;
    uiFramePadding_ = ImGui::GetStyle().FramePadding;
    uiInnerSpacing_ = ImGui::GetStyle().ItemInnerSpacing;
    uiFrameRounding_ = ImGui::GetStyle().FrameRounding;
    // canvas widgets never take keyboard navigation (Space would press the last clicked button)
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * z);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3 * z, 1 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(3 * z, 2 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, uiFrameRounding_ * z);
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase);  // sizes in graph units
    layoutNodes();
    ImGui::PopFont();
    if (frameAfterLayout_ && avail.x > 100 && avail.y > 100) {
        frameAfterLayout_ = false;
        frameNodes(false);
    }

    const ImVec2 mouse = io.MousePos;
    const bool canvasHovered = ImGui::IsWindowHovered() && mouse.x >= canvasMin_.x && mouse.y >= canvasMin_.y && mouse.x < canvasMax_.x && mouse.y < canvasMax_.y;
    hoveredLink_ = canvasHovered && drag_ == Drag::None ? linkAt(mouse) : -1;

    drawNotes();
    // links behind the nodes
    for (size_t i = 0; i < graph().links.size(); ++i) {
        const Link& link = graph().links[i];
        ImVec2 p0, d0, p3, d3, c1, c2;
        if (!linkPoints(link, p0, d0, p3, d3)) continue;
        controls(p0, d0, p3, d3, z, c1, c2);
        const Layout& from = layout_[link.fromNode];
        const PortType t = from.outTypes[static_cast<size_t>(link.fromPort)];
        const bool hot = static_cast<int>(i) == hoveredLink_;
        const float width = (t == PortType::Flow ? 3.2f : 2.2f) * (hot ? 1.5f : 1.0f) * std::max(z, 0.5f);
        dl->AddBezierCubic(p0, c1, c2, p3, typeColor(t, hot ? 255 : 200), width);
    }
    if (drag_ == Drag::Link && dragPin_.valid()) {
        auto l = layout_.find(dragPin_.node);
        if (l != layout_.end()) {
            const Pin& pin = dragPin_.output ? l->second.outs[static_cast<size_t>(dragPin_.port)] : l->second.ins[static_cast<size_t>(dragPin_.port)];
            const PortType t = dragPin_.output ? l->second.outTypes[static_cast<size_t>(dragPin_.port)] : l->second.inTypes[static_cast<size_t>(dragPin_.port)];
            const ImVec2 back(-pin.dir.x, -pin.dir.y);
            ImVec2 c1, c2;
            if (dragPin_.output) {
                controls(pin.pos, pin.dir, mouse, back, z, c1, c2);
                dl->AddBezierCubic(pin.pos, c1, c2, mouse, typeColor(t), 2.5f * std::max(z, 0.5f));
            } else {
                controls(mouse, back, pin.pos, pin.dir, z, c1, c2);
                dl->AddBezierCubic(mouse, c1, c2, pin.pos, typeColor(t), 2.5f * std::max(z, 0.5f));
            }
        }
    }

    // contexts and operators (the last is on top)
    for (Node& node : graph().nodes) {
        if (isBlock(node.type)) continue;
        auto it = layout_.find(node.id);
        if (it == layout_.end()) continue;
        Layout& l = it->second;
        if (l.max.x < canvasMin_.x || l.min.x > canvasMax_.x || l.max.y < canvasMin_.y || l.min.y > canvasMax_.y) continue;
        if (l.operatorNode) drawOperator(node, l);
        else drawContext(node, l);
        // drawing may have changed the graph (a block's option): the layout is redone next frame
    }
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
    ImGui::PopItemFlag();

    // block being moved: where it lands
    if (drag_ == Drag::Block && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f)) {
        const Node* block = graph().find(dragBlock_);
        const NodeId target = dropContext(mouse, dragBlock_);
        if (block) dl->AddText(ImVec2(mouse.x + 14, mouse.y + 6), IM_COL32(255, 220, 120, 255), nodeTitle(*block).c_str());
        if (target) {
            const Layout& tl = layout_[target];
            const int at = dropIndex(target, mouse.y);
            float y = tl.addMin.y - kBlockGap * z * 0.5f;
            auto list = doc_.blocks.find(target);
            if (list != doc_.blocks.end() && at < static_cast<int>(list->second.size()))
                if (auto bl = layout_.find(list->second[static_cast<size_t>(at)]); bl != layout_.end()) y = bl->second.min.y - kBlockGap * z * 0.5f;
            dl->AddLine(ImVec2(tl.min.x + 6 * z, y), ImVec2(tl.max.x - 6 * z, y), IM_COL32(255, 200, 70, 255), 3.0f);
        }
    }

    // tooltips
    const bool overWidget = ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
    const NodeId hoveredNode = canvasHovered ? nodeAt(mouse) : kNoNode;
    const NodeId hoveredBlock = canvasHovered ? blockAt(mouse) : kNoNode;
    if (hoveredNode && !overWidget && drag_ == Drag::None) {
        const NodeId which = hoveredBlock ? hoveredBlock : hoveredNode;
        const Layout& l = layout_[which];
        const std::string error = errorOf(which);
        if (mouse.y < l.min.y + l.header || !error.empty())
            if (ImGui::BeginTooltip()) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
                if (l.def) ImGui::TextUnformatted(l.def->description.c_str());
                if (!error.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", error.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
    }

    // ---- mouse
    if (canvasHovered && !overWidget) {
        if (io.MouseWheel != 0) {
            const ImVec2 before = toGraph(mouse);
            graph().zoom = std::clamp(graph().zoom * std::pow(1.12f, std::clamp(io.MouseWheel, -6.0f, 6.0f)), 0.15f, 2.0f);
            graph().viewX = before.x - (mouse.x - canvasMin_.x) / graph().zoom;
            graph().viewY = before.y - (mouse.y - canvasMin_.y) / graph().zoom;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImGui::SetWindowFocus();
            dragStart_ = mouse;
            const PinRef pin = pinAt(mouse);
            if (pin.valid()) {
                drag_ = Drag::Link;
                dragPin_ = pin;
                const Layout& pl = layout_[pin.node];
                const bool flow = !pin.output && pin.port < static_cast<int>(pl.inTypes.size()) && pl.inTypes[static_cast<size_t>(pin.port)] == PortType::Flow;
                if (!pin.output && !flow)
                    if (const Link* link = graph().linkTo(pin.node, pin.port)) {  // picks the link up
                        dragPin_ = {link->fromNode, link->fromPort, true};
                        graph().disconnectInput(pin.node, pin.port);
                        changed();
                    }
            } else if (hoveredLink_ >= 0 && io.KeyAlt) {
                graph().links.erase(graph().links.begin() + hoveredLink_);
                changed();
            } else if (hoveredBlock) {
                if (io.KeyCtrl || io.KeyShift) {
                    if (!selection_.erase(hoveredBlock)) selection_.insert(hoveredBlock);
                } else {
                    selection_ = {hoveredBlock};
                }
                inspectorTab_ = InspectorTab::Node;
                const Layout& bl = layout_[hoveredBlock];
                if (mouse.y < bl.min.y + bl.header) {
                    drag_ = Drag::Block;
                    dragBlock_ = hoveredBlock;
                }
            } else if (hoveredNode) {
                if (io.KeyCtrl || io.KeyShift) {
                    if (!selection_.erase(hoveredNode)) selection_.insert(hoveredNode);
                } else if (!selection_.count(hoveredNode)) {
                    selection_ = {hoveredNode};
                }
                inspectorTab_ = InspectorTab::Node;
                auto it = std::find_if(graph().nodes.begin(), graph().nodes.end(), [&](const Node& n) { return n.id == hoveredNode; });
                if (it != graph().nodes.end()) std::rotate(it, it + 1, graph().nodes.end());
                drag_ = Drag::Nodes;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    if (const Node* n = graph().find(hoveredNode); n && n->type == "property") {
                        selectedProperty_ = n->texts.count("Property") ? n->texts.at("Property") : std::string();
                        inspectorTab_ = InspectorTab::Property;
                    }
            } else if (const int note = noteAt(mouse); note >= 0) {
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                    editNote_ = note;
                    noteText_ = graph().notes[static_cast<size_t>(note)].text;
                    ImGui::OpenPopup("editNote");
                } else {
                    drag_ = Drag::Note;
                    dragNote_ = note;
                }
            } else {
                if (!io.KeyCtrl && !io.KeyShift) selection_.clear();
                inspectorTab_ = selection_.empty() ? InspectorTab::Effect : inspectorTab_;
                drag_ = io.KeyAlt ? Drag::Pan : Drag::Box;
            }
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) drag_ = Drag::Pan;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            dragStart_ = mouse;
            rightDragged_ = false;
        }
    }
    if (drag_ == Drag::Nodes && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        for (NodeId id : selection_)
            if (Node* n = graph().find(id); n && !isBlock(n->type)) {
                n->x += io.MouseDelta.x / graph().zoom;
                n->y += io.MouseDelta.y / graph().zoom;
            }
        if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) {
            pendingCommit_ = true;
            ++revision_;
        }
    }
    if (drag_ == Drag::Note && dragNote_ >= 0 && dragNote_ < static_cast<int>(graph().notes.size()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        shadergraph::Note& n = graph().notes[static_cast<size_t>(dragNote_)];
        n.x += io.MouseDelta.x / graph().zoom;
        n.y += io.MouseDelta.y / graph().zoom;
        if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0) {
            pendingCommit_ = true;
            ++revision_;
        }
    }
    if (drag_ == Drag::Pan || (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f) && canvasHovered) || (rightDragged_ && ImGui::IsMouseDown(ImGuiMouseButton_Right))) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) rightDragged_ = true;
        graph().viewX -= io.MouseDelta.x / graph().zoom;
        graph().viewY -= io.MouseDelta.y / graph().zoom;
    }
    if (drag_ == Drag::Box) {
        const ImVec2 a(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y)), b(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y));
        dl->AddRectFilled(a, b, IM_COL32(90, 150, 255, 40));
        dl->AddRect(a, b, IM_COL32(90, 150, 255, 200));
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            for (const auto& [id, l] : layout_)
                if (!l.context && l.max.x >= a.x && l.min.x <= b.x && l.max.y >= a.y && l.min.y <= b.y) selection_.insert(id);
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (drag_ == Drag::Link && dragPin_.valid()) {
            const PinRef target = pinAt(mouse);
            if (target.valid() && target.output != dragPin_.output) {
                std::string why;
                if (connect(dragPin_, target, &why)) changed();
                else if (!why.empty()) logWarn("{}", trf("Cannot connect: {}", why));
            } else if (!target.valid() && canvasHovered) {
                openSearch_ = true;
                searchGraphPos_ = toGraph(mouse);
                searchPin_ = dragPin_;
            }
        }
        if (drag_ == Drag::Block && ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x * ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).x +
                                                ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).y * ImGui::GetMouseDragDelta(ImGuiMouseButton_Left).y >
                                            16.0f) {
            if (const NodeId target = dropContext(mouse, dragBlock_)) {
                int at = dropIndex(target, mouse.y);
                const NodeId from = doc_.contextOf(dragBlock_);
                if (from == target) {
                    const auto& list = doc_.blocks[from];
                    const int old = static_cast<int>(std::find(list.begin(), list.end(), dragBlock_) - list.begin());
                    if (old < at) --at;
                }
                doc_.moveBlock(dragBlock_, target, at);
                changed();
            }
        }
        drag_ = Drag::None;
        dragPin_ = {};
        dragBlock_ = kNoNode;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle) && drag_ == Drag::Pan) drag_ = Drag::None;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!rightDragged_ && canvasHovered && !overWidget) {
            const NodeId which = hoveredBlock ? hoveredBlock : hoveredNode;
            if (which) {
                if (!selection_.count(which)) selection_ = {which};
                ImGui::OpenPopup("nodeMenu");
            } else if (hoveredLink_ >= 0) {
                menuLink_ = hoveredLink_;
                ImGui::OpenPopup("linkMenu");
            } else if (const int note = noteAt(mouse); note >= 0) {
                editNote_ = note;
                ImGui::OpenPopup("noteMenu");
            } else {
                openSearch_ = true;
                searchGraphPos_ = toGraph(mouse);
                searchPin_ = {};
            }
        }
        rightDragged_ = false;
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
    if (ImGui::BeginPopup("linkMenu")) {
        if (ImGui::MenuItem(tr("Delete link")) && menuLink_ >= 0 && menuLink_ < static_cast<int>(graph().links.size())) {
            graph().links.erase(graph().links.begin() + menuLink_);
            changed();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("nodeMenu")) {
        const NodeId one = selection_.size() == 1 ? *selection_.begin() : kNoNode;
        Node* n = graph().find(one);
        const NodeId context = one ? doc_.contextOf(one) : kNoNode;
        if (n && context) {
            const bool off = doc_.disabled(one);
            if (ImGui::MenuItem(off ? tr("Enable") : tr("Disable"))) {
                n->choices["__disabled"] = off ? 0 : 1;
                changed();
            }
            const auto& list = doc_.blocks[context];
            const int index = static_cast<int>(std::find(list.begin(), list.end(), one) - list.begin());
            if (ImGui::MenuItem(tr("Move up"), nullptr, false, index > 0)) {
                doc_.moveBlock(one, context, index - 1);
                changed();
            }
            if (ImGui::MenuItem(tr("Move down"), nullptr, false, index + 1 < static_cast<int>(list.size()))) {
                doc_.moveBlock(one, context, index + 1);
                changed();
            }
            if (ImGui::MenuItem(tr("Insert block above..."))) {
                openBlockMenu_ = true;
                blockMenuContext_ = context;
                blockMenuAt_ = index;
            }
            ImGui::Separator();
        }
        if (n && contextKind(n->type) != ContextKind::None && contextKind(n->type) != ContextKind::Event && ImGui::MenuItem(tr("Add block..."))) {
            openBlockMenu_ = true;
            blockMenuContext_ = one;
            blockMenuAt_ = -1;
        }
        if (ImGui::MenuItem(tr("Copy"), "Ctrl+C")) copySelection();
        if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicateSelection();
        if (ImGui::MenuItem(tr("Disconnect all"))) {
            for (NodeId id : selection_)
                graph().links.erase(std::remove_if(graph().links.begin(), graph().links.end(), [&](const Link& l) { return l.fromNode == id || l.toNode == id; }),
                                    graph().links.end());
            changed();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelection();
        ImGui::EndPopup();
    }

    // properties dropped from the blackboard
    if (ImGui::BeginDragDropTargetCustom(ImRect(canvasMin_, canvasMax_), ImGui::GetID("canvasDrop"))) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("VFX_PROPERTY")) {
            const NodeId id = addNode("property", toGraph(mouse));
            graph().find(id)->texts["Property"] = static_cast<const char*>(p->Data);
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
            for (const Node& n : graph().nodes)
                if (!isBlock(n.type)) selection_.insert(n.id);
        if (io.KeyCtrl && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)) undo();
        if (io.KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_Y, false) || (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Z, false)))) redo();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) save();
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) frameNodes(!selection_.empty());
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Space, false) && !openBlockMenu_) {
            openSearch_ = true;
            searchGraphPos_ = at;
            searchPin_ = {};
        }
    }

    if (showPreview_) drawPreviewPanel(canvasMin_, canvasMax_);
    ImGui::EndChild();
}

// ==================================================================================== node search

void VfxGraphEditor::drawSearchPopup() {
    if (openSearch_) {
        ImGui::OpenPopup("##vfxsearch");
        openSearch_ = false;
        searchText_.clear();
        searchIndex_ = 0;
        ImGui::SetNextWindowPos(ImGui::GetIO().MousePos);
    }
    ImGui::SetNextWindowSize(ImVec2(360, 440));
    if (!ImGui::BeginPopup("##vfxsearch")) return;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    if (inputString("##q", searchText_)) searchIndex_ = 0;

    PortType pinType = PortType::Float;
    bool filterByPin = false;
    if (searchPin_.valid())
        if (auto l = layout_.find(searchPin_.node); l != layout_.end()) {
            pinType = searchPin_.output ? l->second.outTypes[static_cast<size_t>(searchPin_.port)] : l->second.inTypes[static_cast<size_t>(searchPin_.port)];
            filterByPin = true;
        }
    const bool flowPin = filterByPin && pinType == PortType::Flow;

    struct Entry {
        const NodeDef* def = nullptr;
        const Property* property = nullptr;
        const shadergraph::EngineInput* engine = nullptr;
        int score = 0;
        std::string label() const { return property ? property->name : engine ? engine->group + " " + engine->name : def->name; }
        std::string key() const { return property ? property->id : engine ? engine->id : def->id; }
        std::string category() const {
            if (property) return tr("Properties");
            if (engine) return tr("Engine Inputs");
            return def->category == "Context" ? std::string("  ") + tr("Contexts") : def->category;
        }
    };
    std::vector<Entry> entries;
    const std::string q = lower(searchText_);
    auto score = [&](const NodeDef& def) {
        if (q.empty()) return 1;
        const std::string name = lower(def.name);
        if (name.rfind(q, 0) == 0) return 100;
        if (name.find(q) != std::string::npos) return 60;
        if (lower(def.category).find(q) != std::string::npos) return 20;
        int s = 0;
        for (const std::string& k : def.keywords)
            if (lower(k).find(q) != std::string::npos) s = std::max(s, 40);
        return s;
    };
    for (const NodeDef& def : NodeLibrary::instance().all()) {
        const bool isContext = contextKind(def.id) != ContextKind::None;
        if (isBlock(def.id) || (def.hidden && !isContext)) continue;
        Node sample;
        sample.type = def.id;
        for (const OptionDef& o : def.options)
            if (o.choices.empty()) sample.texts[o.name] = o.defaultText;
        if (flowPin != isContext && filterByPin) continue;
        if (filterByPin && !hasCompatiblePort(sample, pinType, searchPin_.output)) continue;
        const int s = score(def);
        if (!s) continue;
        entries.push_back({&def, nullptr, nullptr, s});
    }
    if (!flowPin) {
        for (const Property& p : graph().properties) {
            if (!q.empty() && lower(p.name).find(q) == std::string::npos) continue;
            entries.push_back({nullptr, &p, nullptr, q.empty() ? 1 : 80});
        }
        for (const shadergraph::EngineInput& e : shadergraph::engineInputs()) {
            if (filterByPin && (searchPin_.output || !shadergraph::canConnect(e.type, pinType))) continue;
            const std::string name = lower(e.group + " " + e.name);
            int s = q.empty() ? 1 : name.rfind(q, 0) == 0 ? 90 : name.find(q) != std::string::npos ? 50 : 0;
            if (!s) continue;
            entries.push_back({nullptr, nullptr, &e, s});
        }
    }
    if (!q.empty()) std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.score > b.score; });

    auto create = [&](const Entry& e) {
        ImVec2 pos = searchGraphPos_;
        if (e.def && contextKind(e.def->id) != ContextKind::None) {
            pos.x -= kContextWidth * 0.5f;
            if (searchPin_.valid() && !searchPin_.output) pos.y -= 320.0f;  // feeds the pin from above
        }
        NodeId id = kNoNode;
        if (e.property) {
            id = addNode("property", pos);
            graph().find(id)->texts["Property"] = e.property->id;
        } else if (e.engine) {
            id = addNode("engine", pos);
            graph().find(id)->texts["Input"] = e.engine->id;
        } else {
            id = addNode(e.def->id, pos);
        }
        if (searchPin_.valid()) {
            std::vector<PortDef> ins, outs;
            NodeLibrary::instance().portsOf(*graph().find(id), ins, outs, &graph());
            if (searchPin_.output) {
                for (size_t i = 0; i < ins.size(); ++i)
                    if (shadergraph::canConnect(pinType, ins[i].type) && doc_.connect(searchPin_.node, searchPin_.port, id, static_cast<int>(i))) break;
            } else {
                for (size_t i = 0; i < outs.size(); ++i)
                    if (shadergraph::canConnect(outs[i].type, pinType) && doc_.connect(id, static_cast<int>(i), searchPin_.node, searchPin_.port)) break;
                if (!(e.def && contextKind(e.def->id) != ContextKind::None)) graph().find(id)->x -= 240;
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
        std::map<std::string, std::vector<const Entry*>> byCategory;
        for (const Entry& e : entries) byCategory[e.category()].push_back(&e);
        for (const auto& [category, list] : byCategory) {
            const bool contexts = category.rfind("  ", 0) == 0;
            if (!ImGui::TreeNodeEx(category.c_str(), (filterByPin || contexts) ? ImGuiTreeNodeFlags_DefaultOpen : 0)) continue;
            for (const Entry* e : list) {
                if (ImGui::Selectable((e->label() + "##" + e->key()).c_str())) create(*e);
                if (e->def && ImGui::IsItemHovered() && !e->def->description.empty()) {
                    ImGui::BeginTooltip();
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
                    ImGui::TextUnformatted(e->def->description.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
            }
            ImGui::TreePop();
        }
    } else {
        for (size_t i = 0; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            const bool current = static_cast<int>(i) == searchIndex_;
            if (ImGui::Selectable((e.label() + "##" + e.key()).c_str(), current) || (current && enter)) {
                create(e);
                break;
            }
            if (current) ImGui::SetScrollHereY();
            ImGui::SameLine(220);
            ImGui::TextDisabled("%s", e.category().c_str());
        }
        if (entries.empty()) ImGui::TextDisabled("%s", tr("Nothing found."));
    }
    ImGui::EndChild();
    ImGui::EndPopup();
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
