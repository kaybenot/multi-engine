#include "me/editor/NodeCanvas.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <utility>

#include <imgui_internal.h>  // ImRect, BeginDragDropTargetCustom

#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"

namespace me::editor {
using json = nlohmann::json;

namespace {

// Canvas metrics in graph units (multiplied by the zoom on screen).
constexpr float kHeader = 24.0f;
constexpr float kRow = 22.0f;
constexpr float kPad = 8.0f;
constexpr float kPin = 5.0f;
constexpr ImVec2 kOffscreen(-1e9f, -1e9f);

float dist2(ImVec2 a, ImVec2 b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y); }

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

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}

}  // namespace

// ==================================================================================== layout

ImVec2 NodeCanvas::toScreen(const CanvasView& view, float x, float y) const {
    return ImVec2(min_.x + (x - view.x) * view.zoom, min_.y + (y - view.y) * view.zoom);
}

ImVec2 NodeCanvas::toGraph(const CanvasView& view, ImVec2 s) const {
    return ImVec2((s.x - min_.x) / view.zoom + view.x, (s.y - min_.y) / view.zoom + view.y);
}

ImVec2 NodeCanvas::center(const CanvasView& view) const { return toGraph(view, ImVec2((min_.x + max_.x) * 0.5f, (min_.y + max_.y) * 0.5f)); }

const CanvasNodeLayout* NodeCanvas::layout(CanvasNodeId node) const {
    auto it = layout_.find(node);
    return it != layout_.end() ? &it->second : nullptr;
}

const CanvasPort* NodeCanvas::port(CanvasPin pin) const {
    auto it = index_.find(pin.node);
    if (it == index_.end() || pin.port < 0) return nullptr;
    const CanvasNode& n = nodes_[it->second];
    const std::vector<CanvasPort>& ports = pin.output ? n.outs : n.ins;
    return static_cast<size_t>(pin.port) < ports.size() ? &ports[static_cast<size_t>(pin.port)] : nullptr;
}

void NodeCanvas::layoutNodes(const CanvasView& view) {
    layout_.clear();
    index_.clear();
    const float z = view.zoom;
    for (size_t k = 0; k < nodes_.size(); ++k) {
        const CanvasNode& node = nodes_[k];
        index_[node.id] = k;
        CanvasNodeLayout& l = layout_[node.id];
        // size (graph units)
        float w = std::max(node.minWidth, ImGui::CalcTextSize(node.title.c_str()).x + 30);
        std::vector<float> labelWidths;
        for (const std::string& o : node.options) {
            labelWidths.push_back(ImGui::CalcTextSize(o.c_str()).x);
            w = std::max(w, labelWidths.back() + node.optionWidth);
        }
        int visibleIns = 0;
        for (const CanvasPort& p : node.ins) visibleIns += p.visible ? 1 : 0;
        const int rows = std::max(visibleIns, static_cast<int>(node.outs.size()));
        int row = 0;
        for (size_t i = 0; i < node.ins.size() || static_cast<int>(i) < rows; ++i) {
            float rw = 2 * kPad + 16;
            if (i < node.ins.size()) {
                rw += ImGui::CalcTextSize(node.ins[i].name.c_str()).x + 6;
                if (!node.ins[i].connected) rw += node.ins[i].inlineWidth;
            }
            if (static_cast<size_t>(row) < node.outs.size()) rw += ImGui::CalcTextSize(node.outs[static_cast<size_t>(row)].name.c_str()).x + 16;
            w = std::max(w, rw);
            if (i < node.ins.size() && !node.ins[i].visible) continue;
            ++row;
        }
        const float optionsH = static_cast<float>(node.options.size()) * kRow;
        const float portsH = static_cast<float>(rows) * kRow;
        const float h = kHeader + optionsH + portsH + 6 + node.bodyHeight;
        l.header = kHeader * z;
        l.min = toScreen(view, node.x, node.y);
        l.max = ImVec2(l.min.x + w * z, l.min.y + h * z);
        // option rows
        for (size_t i = 0; i < node.options.size(); ++i) {
            const float labelW = labelWidths[i] + 12;
            const float cy = node.y + kHeader + (static_cast<float>(i) + 0.5f) * kRow;
            l.optionWidgets.push_back(toScreen(view, node.x + kPad + labelW, cy));
            l.optionWidths.push_back(std::max(40.0f, w - 2 * kPad - labelW) * z);
        }
        // pins
        const float firstRow = node.y + kHeader + optionsH + kRow * 0.5f + 2;
        l.inPins.assign(node.ins.size(), kOffscreen);
        l.inValues.assign(node.ins.size(), kOffscreen);
        int r = 0;
        for (size_t i = 0; i < node.ins.size(); ++i) {
            if (!node.ins[i].visible) continue;
            const float y = firstRow + static_cast<float>(r++) * kRow;
            l.inPins[i] = toScreen(view, node.x, y);
            l.inValues[i] = toScreen(view, node.x + 10 + ImGui::CalcTextSize(node.ins[i].name.c_str()).x + 6, y);
        }
        for (size_t i = 0; i < node.outs.size(); ++i) l.outPins.push_back(toScreen(view, node.x + w, firstRow + static_cast<float>(i) * kRow));
        const float bodyTop = node.y + kHeader + optionsH + portsH + 2;
        l.bodyMin = toScreen(view, node.x + kPad, bodyTop);
        l.bodyMax = toScreen(view, node.x + w - kPad, bodyTop + node.bodyHeight);
    }
}

CanvasPin NodeCanvas::pinAt(ImVec2 s, float zoom) const {
    const float r = std::max(8.0f, kPin * 2.0f * zoom);
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        auto l = layout_.find(it->id);
        if (l == layout_.end()) continue;
        for (size_t i = 0; i < l->second.outPins.size(); ++i)
            if (dist2(l->second.outPins[i], s) < r * r) return {it->id, static_cast<int>(i), true};
        for (size_t i = 0; i < l->second.inPins.size(); ++i)
            if (dist2(l->second.inPins[i], s) < r * r) return {it->id, static_cast<int>(i), false};
    }
    return {};
}

CanvasNodeId NodeCanvas::nodeAt(ImVec2 s) const {
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        auto l = layout_.find(it->id);
        if (l != layout_.end() && s.x >= l->second.min.x && s.x <= l->second.max.x && s.y >= l->second.min.y && s.y <= l->second.max.y) return it->id;
    }
    return 0;
}

int NodeCanvas::linkAt(ImVec2 s, float zoom) const {
    for (size_t i = 0; i < links_.size(); ++i) {
        const CanvasLink& link = links_[i];
        auto a = layout_.find(link.from.node), b = layout_.find(link.to.node);
        if (a == layout_.end() || b == layout_.end() || link.from.port >= static_cast<int>(a->second.outPins.size()) ||
            link.to.port >= static_cast<int>(b->second.inPins.size()))
            continue;
        const ImVec2 p0 = a->second.outPins[static_cast<size_t>(link.from.port)], p3 = b->second.inPins[static_cast<size_t>(link.to.port)];
        ImVec2 p1, p2;
        linkCurve(p0, p3, zoom, p1, p2);
        for (int k = 0; k <= 24; ++k)
            if (dist2(bezier(p0, p1, p2, p3, static_cast<float>(k) / 24.0f), s) < 36.0f) return static_cast<int>(i);
    }
    return -1;
}

void NodeCanvas::frame(CanvasView& view, bool selectedOnly) const {
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const CanvasNode& n : nodes_) {
        if (selectedOnly && !selection_.count(n.id)) continue;
        auto it = layout_.find(n.id);
        const float w = it != layout_.end() ? (it->second.max.x - it->second.min.x) / view.zoom : 200.0f;
        const float h = it != layout_.end() ? (it->second.max.y - it->second.min.y) / view.zoom : 100.0f;
        minX = std::min(minX, n.x);
        minY = std::min(minY, n.y);
        maxX = std::max(maxX, n.x + w);
        maxY = std::max(maxY, n.y + h);
    }
    if (minX > maxX) {
        if (selectedOnly) frame(view, false);
        return;
    }
    const ImVec2 size(max_.x - min_.x, max_.y - min_.y);
    const float margin = 60.0f;
    view.zoom = std::clamp(std::min((size.x - margin) / std::max(maxX - minX, 1.0f), (size.y - margin) / std::max(maxY - minY, 1.0f)), 0.2f, 1.25f);
    view.x = (minX + maxX) * 0.5f - size.x * 0.5f / view.zoom;
    view.y = (minY + maxY) * 0.5f - size.y * 0.5f / view.zoom;
}

// ==================================================================================== state machine edges

namespace {
// Where a ray from `p` (inside the rectangle) in direction `d` leaves it.
ImVec2 rayExit(ImVec2 p, ImVec2 d, ImVec2 mn, ImVec2 mx) {
    float t = 1e9f;
    if (d.x > 1e-4f) t = std::min(t, (mx.x - p.x) / d.x);
    if (d.x < -1e-4f) t = std::min(t, (mn.x - p.x) / d.x);
    if (d.y > 1e-4f) t = std::min(t, (mx.y - p.y) / d.y);
    if (d.y < -1e-4f) t = std::min(t, (mn.y - p.y) / d.y);
    if (t < 0.0f || t > 1e8f) t = 0.0f;
    return ImVec2(p.x + d.x * t, p.y + d.y * t);
}

float distanceToSegment(ImVec2 p, ImVec2 a, ImVec2 b) {
    const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    const float t = len2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::sqrt(dist2(p, ImVec2(a.x + dx * t, a.y + dy * t)));
}

ImVec2 normalized(ImVec2 v) {
    const float len = std::max(std::sqrt(v.x * v.x + v.y * v.y), 1e-4f);
    return ImVec2(v.x / len, v.y / len);
}

// The control points of a loop over a node (from its top border back to it).
void loopCurve(ImVec2 a, ImVec2 b, float zoom, ImVec2& c1, ImVec2& c2) {
    c1 = ImVec2(a.x + 10 * zoom, a.y - 45 * zoom);
    c2 = ImVec2(b.x - 10 * zoom, b.y - 45 * zoom);
}

void arrowHead(ImDrawList* dl, ImVec2 tip, ImVec2 dir, float size, ImU32 color) {
    const ImVec2 base(tip.x - dir.x * size, tip.y - dir.y * size), n(-dir.y * size * 0.55f, dir.x * size * 0.55f);
    dl->AddTriangleFilled(tip, ImVec2(base.x + n.x, base.y + n.y), ImVec2(base.x - n.x, base.y - n.y), color);
}

ImVec2 handlePos(const CanvasNodeLayout& l) { return ImVec2(l.max.x, (l.min.y + l.max.y) * 0.5f); }
}  // namespace

void NodeCanvas::layoutEdges(float z) {
    edgeShapes_.assign(edges_.size(), {});
    // how many edges go each way between two nodes, to put them side by side
    std::map<std::pair<CanvasNodeId, CanvasNodeId>, int> count;
    for (const CanvasEdge& e : edges_) ++count[{e.from, e.to}];
    std::map<std::pair<CanvasNodeId, CanvasNodeId>, int> rank;
    for (size_t i = 0; i < edges_.size(); ++i) {
        const CanvasEdge& e = edges_[i];
        auto la = layout_.find(e.from), lb = layout_.find(e.to);
        if (la == layout_.end() || lb == layout_.end()) continue;
        EdgeShape& shape = edgeShapes_[i];
        shape.visible = true;
        const CanvasNodeLayout &a = la->second, &b = lb->second;
        const int k = rank[{e.from, e.to}]++;
        if (e.from == e.to) {  // a loop over the top border, the next one a little wider
            const float w = a.max.x - a.min.x, spread = std::min(0.15f + 0.08f * static_cast<float>(k), 0.45f);
            shape.loop = true;
            shape.a = ImVec2(a.max.x - w * spread, a.min.y);
            shape.b = ImVec2(a.min.x + w * spread, a.min.y);
            continue;
        }
        // to the left of the direction: edges back (on their own left) do not cover these
        const float offset = ((count.count({e.to, e.from}) ? 7.0f : 0.0f) + 10.0f * static_cast<float>(k)) * z;
        const ImVec2 ca((a.min.x + a.max.x) * 0.5f, (a.min.y + a.max.y) * 0.5f), cb((b.min.x + b.max.x) * 0.5f, (b.min.y + b.max.y) * 0.5f);
        const ImVec2 d = normalized(ImVec2(cb.x - ca.x, cb.y - ca.y)), n(-d.y * offset, d.x * offset);
        shape.a = rayExit(ImVec2(ca.x + n.x, ca.y + n.y), d, a.min, a.max);
        shape.b = rayExit(ImVec2(cb.x + n.x, cb.y + n.y), ImVec2(-d.x, -d.y), b.min, b.max);
    }
}

int NodeCanvas::edgeAt(ImVec2 s) const {
    for (size_t i = 0; i < edgeShapes_.size(); ++i) {
        const EdgeShape& e = edgeShapes_[i];
        if (!e.visible) continue;
        if (!e.loop) {
            if (distanceToSegment(s, e.a, e.b) < 5.0f) return static_cast<int>(i);
            continue;
        }
        ImVec2 c1, c2;
        loopCurve(e.a, e.b, 1.0f, c1, c2);  // (the hit test needs no exact zoom)
        for (int k = 0; k <= 16; ++k)
            if (dist2(bezier(e.a, c1, c2, e.b, static_cast<float>(k) / 16.0f), s) < 36.0f) return static_cast<int>(i);
    }
    return -1;
}

CanvasNodeId NodeCanvas::edgeHandleAt(ImVec2 s, float z) const {
    const float r = std::max(8.0f, kPin * 2.0f * z);
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        if (!it->edgeHandle) continue;
        auto l = layout_.find(it->id);
        if (l != layout_.end() && dist2(handlePos(l->second), s) < r * r) return it->id;
    }
    return 0;
}

void NodeCanvas::drawEdges(float z, ImVec2 mouse) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float arrow = std::max(5.0f, 10.0f * z);
    for (size_t i = 0; i < edges_.size(); ++i) {
        const EdgeShape& e = edgeShapes_[i];
        if (!e.visible) continue;
        const bool selected = edgeSelection_.count(edges_[i].key) > 0, hot = static_cast<int>(i) == hoveredEdge_;
        const ImU32 color = selected ? ui::color(ui::Role::Highlight) : hot ? ui::color(ui::Role::Text) : edges_[i].color ? edges_[i].color : ui::color(ui::Role::TextDim);
        const float width = (selected ? 2.6f : hot ? 2.2f : 1.6f) * std::max(z, 0.6f);
        if (e.loop) {
            ImVec2 c1, c2;
            loopCurve(e.a, e.b, z, c1, c2);
            dl->AddBezierCubic(e.a, c1, c2, e.b, color, width);
            arrowHead(dl, e.b, normalized(ImVec2(e.b.x - c2.x, e.b.y - c2.y)), arrow, color);
            continue;
        }
        const ImVec2 d = normalized(ImVec2(e.b.x - e.a.x, e.b.y - e.a.y));
        dl->AddLine(e.a, ImVec2(e.b.x - d.x * arrow * 0.8f, e.b.y - d.y * arrow * 0.8f), color, width);
        arrowHead(dl, e.b, d, arrow, color);
    }
    // the edge being made: from its node to the mouse
    if (auto l = layout_.find(edgeFrom_); edgeFrom_ && l != layout_.end()) {
        const ImVec2 c((l->second.min.x + l->second.max.x) * 0.5f, (l->second.min.y + l->second.max.y) * 0.5f);
        const ImVec2 d = normalized(ImVec2(mouse.x - c.x, mouse.y - c.y));
        const ImVec2 a = rayExit(c, d, l->second.min, l->second.max);
        const ImU32 color = ui::color(ui::Role::Highlight);
        dl->AddLine(a, mouse, color, 2.0f * std::max(z, 0.6f));
        arrowHead(dl, mouse, d, arrow, color);
    }
}

void NodeCanvas::drawNodeMarkers(const CanvasNode& node, const CanvasNodeLayout& l, float z) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (node.ring) {
        const float g = 4.0f * z;
        dl->AddRect(ImVec2(l.min.x - g, l.min.y - g), ImVec2(l.max.x + g, l.max.y + g), node.ring, ui::rounding(ui::Shape::Node) * z + g, 0,
                    2.5f * std::max(z, 0.6f));
    }
    if (node.progress >= 0.0f) {
        const float f = std::min(node.progress, 1.0f);
        dl->AddRectFilled(ImVec2(l.min.x + 4 * z, l.max.y - 5 * z), ImVec2(l.min.x + 4 * z + (l.max.x - l.min.x - 8 * z) * f, l.max.y - 2 * z),
                          node.ring ? node.ring : ui::color(ui::Role::Accent));
    }
    if (node.edgeHandle) {
        const ImVec2 p = handlePos(l);
        const bool hot = drag_ == Drag::None && dist2(ImGui::GetIO().MousePos, p) < std::max(8.0f, kPin * 2.0f * z) * std::max(8.0f, kPin * 2.0f * z);
        dl->AddCircleFilled(p, kPin * z, ui::color(ui::Role::NodeBack));
        dl->AddCircle(p, kPin * z, hot ? ui::color(ui::Role::Highlight) : ui::color(ui::Role::TextDim), 0, 1.5f * std::max(z, 0.6f));
        if (hot) dl->AddCircleFilled(p, kPin * z * 0.5f, ui::color(ui::Role::Highlight));
    }
}

void NodeCanvas::finishEdge(NodeCanvasHost& host, CanvasNodeId target) {
    if (edgeFrom_ && target && target != edgeFrom_) host.connectNodes(edgeFrom_, target);
    cancelEdge();
}

// ==================================================================================== drawing

void NodeCanvas::drawNode(NodeCanvasHost& host, const CanvasNode& node, const CanvasNodeLayout& l, float z) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fontSize = ImGui::GetFontSize();
    const bool selected = selection_.count(node.id) > 0;
    const float rounding = ui::rounding(ui::Shape::Node) * z;
    dl->AddRectFilled(ImVec2(l.min.x + 3 * z, l.min.y + 4 * z), ImVec2(l.max.x + 3 * z, l.max.y + 4 * z), ui::color(ui::Role::Shadow), rounding);  // shadow
    dl->AddRectFilled(l.min, l.max, ui::color(ui::Role::NodeBack, 0.96f), rounding);
    dl->AddRectFilled(l.min, ImVec2(l.max.x, l.min.y + l.header), node.header, rounding, ImDrawFlags_RoundTop);
    dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, l.min.y + (l.header - fontSize) * 0.5f), ui::color(ui::Role::OnFill), node.title.c_str());
    if (node.marked) dl->AddCircleFilled(ImVec2(l.max.x - 10 * z, l.min.y + l.header * 0.5f), 4 * z, ui::color(ui::Role::OnFill));
    const ImU32 border = !node.error.empty() ? ui::color(ui::Role::Bad) : selected ? ui::color(ui::Role::Highlight) : ui::color(ui::Role::Outline);
    dl->AddRect(l.min, l.max, border, rounding, (selected || !node.error.empty() ? 2.0f : 1.0f) * std::max(z, 0.6f));
    drawNodeMarkers(node, l, z);

    for (size_t i = 0; i < node.options.size(); ++i) {
        const ImVec2 at = l.optionWidgets[i];
        dl->AddText(nullptr, fontSize, ImVec2(l.min.x + kPad * z, at.y - fontSize * 0.5f), ui::color(ui::Role::TextDim), node.options[i].c_str());
    }
    for (size_t i = 0; i < node.ins.size(); ++i) {
        const CanvasPort& port = node.ins[i];
        if (!port.visible) continue;
        const ImVec2 p = l.inPins[i];
        if (port.connected) dl->AddCircleFilled(p, kPin * z, port.color);
        else dl->AddCircle(p, kPin * z, port.color, 0, 1.5f * std::max(z, 0.6f));
        dl->AddText(nullptr, fontSize, ImVec2(p.x + 10 * z, p.y - fontSize * 0.5f), ui::color(ui::Role::Text), port.name.c_str());
    }
    for (size_t i = 0; i < node.outs.size(); ++i) {
        const CanvasPort& port = node.outs[i];
        const ImVec2 p = l.outPins[i];
        if (port.connected) dl->AddCircleFilled(p, kPin * z, port.color);
        else dl->AddCircle(p, kPin * z, port.color, 0, 1.5f * std::max(z, 0.6f));
        const float tw = ImGui::CalcTextSize(port.name.c_str()).x;
        dl->AddText(nullptr, fontSize, ImVec2(p.x - 10 * z - tw, p.y - fontSize * 0.5f), ui::color(ui::Role::Text), port.name.c_str());
    }
    ImGui::PushID(static_cast<int>(node.id));
    host.drawNodeWidgets(node, l, z);
    ImGui::PopID();
}

void NodeCanvas::draw(NodeCanvasHost& host, CanvasView& view, bool focused) {
    nodes_.clear();
    links_.clear();
    host.canvasNodes(nodes_);
    host.canvasLinks(links_);
    // nodes that are gone leave the selection
    for (auto it = selection_.begin(); it != selection_.end();) {
        const bool exists = std::any_of(nodes_.begin(), nodes_.end(), [&](const CanvasNode& n) { return n.id == *it; });
        it = exists ? std::next(it) : selection_.erase(it);
    }
    edges_.clear();
    host.canvasEdges(edges_);
    for (auto it = edgeSelection_.begin(); it != edgeSelection_.end();) {
        const bool exists = std::any_of(edges_.begin(), edges_.end(), [&](const CanvasEdge& e) { return e.key == *it; });
        it = exists ? std::next(it) : edgeSelection_.erase(it);
    }
    if (edgeFrom_ && std::none_of(nodes_.begin(), nodes_.end(), [&](const CanvasNode& n) { return n.id == edgeFrom_; })) cancelEdge();

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ui::color(ui::Role::Canvas));
    ImGui::BeginChild("canvas", ImVec2(0, 0), ImGuiChildFlags_None, flags);
    ImGui::PopStyleColor();
    min_ = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    max_ = ImVec2(min_.x + avail.x, min_.y + avail.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const float z = view.zoom;

    // grid
    const float step = 20.0f * z;
    if (step > 4.0f) {
        const float ox = std::fmod(-view.x * z, step), oy = std::fmod(-view.y * z, step);
        int k = static_cast<int>(std::floor(view.x / 20.0f));
        for (float x = min_.x + ox; x < max_.x; x += step, ++k)
            dl->AddLine(ImVec2(x, min_.y), ImVec2(x, max_.y), ui::color(ui::Role::Grid, k % 5 == 0 ? 0.75f : 0.3f));
        k = static_cast<int>(std::floor(view.y / 20.0f));
        for (float y = min_.y + oy; y < max_.y; y += step, ++k)
            dl->AddLine(ImVec2(min_.x, y), ImVec2(max_.x, y), ui::color(ui::Role::Grid, k % 5 == 0 ? 0.75f : 0.3f));
    }

    // text and widgets at the zoomed size
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * z);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3 * z, 1 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(3 * z, 2 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::rounding(ui::Shape::Frame) * z);
    // sizes are measured at zoom 1 (graph units)
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase);
    layoutNodes(view);
    ImGui::PopFont();
    layoutEdges(z);

    // links (behind the nodes)
    const ImVec2 mouse = io.MousePos;
    const bool canvasHovered = ImGui::IsWindowHovered() && mouse.x >= min_.x && mouse.y >= min_.y && mouse.x < max_.x && mouse.y < max_.y;
    hoveredLink_ = canvasHovered && drag_ == Drag::None ? linkAt(mouse, z) : -1;
    hoveredEdge_ = canvasHovered && drag_ == Drag::None && !edges_.empty() && !nodeAt(mouse) ? edgeAt(mouse) : -1;
    drawEdges(z, mouse);
    for (size_t i = 0; i < links_.size(); ++i) {
        const CanvasLink& link = links_[i];
        auto a = layout_.find(link.from.node), b = layout_.find(link.to.node);
        if (a == layout_.end() || b == layout_.end() || link.from.port >= static_cast<int>(a->second.outPins.size()) ||
            link.to.port >= static_cast<int>(b->second.inPins.size()) || b->second.inPins[static_cast<size_t>(link.to.port)].x == kOffscreen.x)
            continue;
        const ImVec2 p0 = a->second.outPins[static_cast<size_t>(link.from.port)], p3 = b->second.inPins[static_cast<size_t>(link.to.port)];
        ImVec2 p1, p2;
        linkCurve(p0, p3, z, p1, p2);
        const bool hot = static_cast<int>(i) == hoveredLink_;
        const ImU32 color = (link.color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(hot ? 255 : 200) << IM_COL32_A_SHIFT);
        dl->AddBezierCubic(p0, p1, p2, p3, color, (hot ? 3.5f : 2.2f) * std::max(z, 0.5f));
    }
    if (drag_ == Drag::Link && dragPin_.valid()) {
        auto l = layout_.find(dragPin_.node);
        const CanvasPort* p = port(dragPin_);
        if (l != layout_.end() && p) {
            const ImVec2 pin = dragPin_.output ? l->second.outPins[static_cast<size_t>(dragPin_.port)] : l->second.inPins[static_cast<size_t>(dragPin_.port)];
            const ImVec2 a = dragPin_.output ? pin : mouse, b = dragPin_.output ? mouse : pin;
            ImVec2 p1, p2;
            linkCurve(a, b, z, p1, p2);
            dl->AddBezierCubic(a, p1, p2, b, p->color, 2.5f * std::max(z, 0.5f));
        }
    }

    // nodes, in order (the last is on top)
    for (const CanvasNode& node : nodes_) {
        const CanvasNodeLayout& l = layout_[node.id];
        if (l.max.x < min_.x || l.min.x > max_.x || l.max.y < min_.y || l.min.y > max_.y) continue;  // off screen
        drawNode(host, node, l, z);
    }
    ImGui::PopStyleVar(3);
    ImGui::PopFont();

    // node tooltips (descriptions / errors)
    const bool overWidget = ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
    const CanvasNodeId hoveredNode = canvasHovered ? nodeAt(mouse) : 0;
    if (hoveredNode && !overWidget && drag_ == Drag::None) {
        const CanvasNodeLayout& l = layout_[hoveredNode];
        const CanvasNode& n = nodes_[index_[hoveredNode]];
        if ((mouse.y < l.min.y + l.header && !n.description.empty()) || !n.error.empty()) {
            if (ImGui::BeginTooltip()) {
                if (!n.description.empty()) ImGui::TextUnformatted(n.description.c_str());
                if (!n.error.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", n.error.c_str());
                ImGui::EndTooltip();
            }
        }
    }
    if (hoveredEdge_ >= 0 && !overWidget && !edges_[static_cast<size_t>(hoveredEdge_)].description.empty())
        ImGui::SetTooltip("%s", edges_[static_cast<size_t>(hoveredEdge_)].description.c_str());

    // ---- mouse
    if (canvasHovered && !overWidget) {
        if (io.MouseWheel != 0) {  // zoom around the cursor
            const ImVec2 before = toGraph(view, mouse);
            view.zoom = std::clamp(view.zoom * (io.MouseWheel > 0 ? 1.12f : 1.0f / 1.12f), 0.2f, 2.5f);
            view.x = before.x - (mouse.x - min_.x) / view.zoom;
            view.y = before.y - (mouse.y - min_.y) / view.zoom;
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImGui::SetWindowFocus();
            dragStart_ = mouse;
            const CanvasPin pin = pinAt(mouse, z);
            const CanvasNodeId edgeHandle = edgeHandleAt(mouse, z);
            if (edgeClick_) {  // beginEdge: this click ends it
                finishEdge(host, hoveredNode);
            } else if (pin.valid()) {
                drag_ = Drag::Link;
                dragPin_ = pin;
                if (!pin.output) {  // dragging a connected input picks its link up
                    const CanvasPin from = host.detachInput(pin);
                    if (from.valid()) dragPin_ = from;
                }
            } else if (edgeHandle) {
                drag_ = Drag::Edge;
                edgeFrom_ = edgeHandle;
            } else if (hoveredLink_ >= 0 && io.KeyAlt) {
                host.deleteLink(links_[static_cast<size_t>(hoveredLink_)]);
            } else if (hoveredEdge_ >= 0) {
                const uint32_t key = edges_[static_cast<size_t>(hoveredEdge_)].key;
                if (io.KeyAlt) {
                    host.deleteEdges({key});
                } else if (io.KeyCtrl || io.KeyShift) {
                    if (!edgeSelection_.erase(key)) edgeSelection_.insert(key);
                } else {
                    selection_.clear();
                    edgeSelection_ = {key};
                }
            } else if (hoveredNode) {
                if (io.KeyCtrl || io.KeyShift) {
                    if (!selection_.erase(hoveredNode)) selection_.insert(hoveredNode);
                } else if (!selection_.count(hoveredNode)) {
                    selection_ = {hoveredNode};
                }
                if (!io.KeyCtrl && !io.KeyShift) edgeSelection_.clear();
                host.bringToFront(hoveredNode);
                drag_ = Drag::Nodes;
                host.nodeClicked(hoveredNode, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
            } else {
                if (!io.KeyCtrl && !io.KeyShift) selection_.clear(), edgeSelection_.clear();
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
    if (drag_ == Drag::Nodes && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f) && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0))
        host.moveNodes(selection_, io.MouseDelta.x / view.zoom, io.MouseDelta.y / view.zoom);
    if (drag_ == Drag::Pan || (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f) && canvasHovered) || (rightDragged_ && ImGui::IsMouseDown(ImGuiMouseButton_Right))) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) rightDragged_ = true;
        view.x -= io.MouseDelta.x / view.zoom;
        view.y -= io.MouseDelta.y / view.zoom;
    }
    if (drag_ == Drag::Box) {
        const ImVec2 a(std::min(dragStart_.x, mouse.x), std::min(dragStart_.y, mouse.y)), b(std::max(dragStart_.x, mouse.x), std::max(dragStart_.y, mouse.y));
        dl->AddRectFilled(a, b, ui::color(ui::Role::Accent, 0.16f));
        dl->AddRect(a, b, ui::color(ui::Role::Accent, 0.8f));
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            for (const auto& [id, l] : layout_)
                if (l.max.x >= a.x && l.min.x <= b.x && l.max.y >= a.y && l.min.y <= b.y) selection_.insert(id);
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (drag_ == Drag::Edge) finishEdge(host, hoveredNode);
        if (drag_ == Drag::Link && dragPin_.valid()) {
            const CanvasPin target = pinAt(mouse, z);
            if (target.valid() && target.output != dragPin_.output) {
                if (dragPin_.output) host.connect(dragPin_, target);
                else host.connect(target, dragPin_);
            } else if (!target.valid() && canvasHovered) {
                // dropped on empty space: pick a node to connect
                const ImVec2 at = toGraph(view, mouse);
                host.openSearch(at.x, at.y, dragPin_);
            }
        }
        drag_ = Drag::None;
        dragPin_ = {};
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle) && drag_ == Drag::Pan) drag_ = Drag::None;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!rightDragged_ && edgeFrom_) {  // right-click: no edge after all
            cancelEdge();
        } else if (!rightDragged_ && canvasHovered && !overWidget) {
            if (hoveredNode) {
                if (!selection_.count(hoveredNode)) selection_ = {hoveredNode};
                ImGui::OpenPopup("nodeMenu");
            } else if (hoveredEdge_ >= 0) {
                const uint32_t key = edges_[static_cast<size_t>(hoveredEdge_)].key;
                if (!edgeSelection_.count(key)) selection_.clear(), edgeSelection_ = {key};
                menuEdge_ = key;
                ImGui::OpenPopup("edgeMenu");
            } else if (hoveredLink_ >= 0) {
                menuLink_ = hoveredLink_;
                ImGui::OpenPopup("linkMenu");
            } else {
                const ImVec2 at = toGraph(view, mouse);
                host.openSearch(at.x, at.y, {});
            }
        }
        rightDragged_ = false;
    }
    if (ImGui::BeginPopup("linkMenu")) {
        if (ImGui::MenuItem(tr("Delete link")) && menuLink_ >= 0 && menuLink_ < static_cast<int>(links_.size()))
            host.deleteLink(links_[static_cast<size_t>(menuLink_)]);
        ImGui::EndPopup();
    } else {
        menuLink_ = -1;
    }
    if (ImGui::BeginPopup("edgeMenu")) {
        const bool exists = std::any_of(edges_.begin(), edges_.end(), [&](const CanvasEdge& e) { return e.key == menuEdge_; });
        if (exists) host.edgeMenu(static_cast<uint32_t>(menuEdge_));
        if (ImGui::MenuItem(tr("Delete"), "Del") && exists) host.deleteEdges({static_cast<uint32_t>(menuEdge_)});
        ImGui::EndPopup();
    } else {
        menuEdge_ = -1;
    }
    const ImVec2 at = canvasHovered ? toGraph(view, mouse) : center(view);
    auto duplicate = [&] {
        float x = 1e9f, y = 1e9f;
        for (const CanvasNode& n : nodes_)
            if (selection_.count(n.id)) x = std::min(x, n.x), y = std::min(y, n.y);
        if (x > 1e8f) return;
        host.copyNodes(selection_);
        selection_ = host.paste(x + 30, y + 30);
    };
    if (ImGui::BeginPopup("nodeMenu")) {
        if (ImGui::MenuItem(tr("Copy"), "Ctrl+C")) host.copyNodes(selection_);
        if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicate();
        host.nodeMenu(selection_);
        if (ImGui::MenuItem(tr("Disconnect all"))) host.disconnectNodes(selection_);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Delete"), "Del")) host.deleteNodes(selection_);
        ImGui::EndPopup();
    }

    // things dropped on the canvas (blackboard entries, assets, ...)
    if (ImGui::BeginDragDropTargetCustom(ImRect(min_, max_), ImGui::GetID("canvasDrop"))) {
        const ImVec2 drop = toGraph(view, mouse);
        host.canvasDrop(drop.x, drop.y);
        ImGui::EndDragDropTarget();
    }

    // ---- keys
    if (focused && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)) {
            if (!edgeSelection_.empty()) host.deleteEdges(std::exchange(edgeSelection_, {}));  // before the nodes: their removal renumbers edges
            host.deleteNodes(selection_);
        }
        if (edgeFrom_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            cancelEdge();
            if (drag_ == Drag::Edge) drag_ = Drag::None;
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) host.copyNodes(selection_);
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_X, false)) {
            host.copyNodes(selection_);
            host.deleteNodes(selection_);
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
            std::set<CanvasNodeId> pasted = host.paste(at.x, at.y);
            if (!pasted.empty()) selection_ = std::move(pasted);
        }
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicate();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
            for (const CanvasNode& n : nodes_) selection_.insert(n.id);
        // (Ctrl+Z / Ctrl+Y: the editor's undo service, to the stack the window binds)
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) host.requestSave();
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) frame(view, !selection_.empty());
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Space, false)) host.openSearch(at.x, at.y, {});
    }

    host.drawOverlay(min_, max_);
    ImGui::EndChild();
}

// ==================================================================================== node search

void NodeSearch::open(float x, float y, CanvasPin pin) {
    openRequested_ = true;
    x_ = x;
    y_ = y;
    pin_ = pin;
}

bool NodeSearch::isOpen() const { return openRequested_ || open_; }

int NodeSearch::draw(const char* id, const std::vector<NodeSearchEntry>& entries, bool expandAll) {
    if (openRequested_) {
        ImGui::OpenPopup(id);
        openRequested_ = false;
        text_.clear();
        index_ = 0;
        ImGui::SetNextWindowPos(ImGui::GetIO().MousePos);
    }
    ImGui::SetNextWindowSize(ImVec2(340, 420));
    open_ = ImGui::BeginPopup(id);
    if (!open_) return -1;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##q", text_.data(), text_.capacity() + 1, ImGuiInputTextFlags_CallbackResize, resizeCallback, &text_)) index_ = 0;
    if (ImGui::IsItemHovered() || ImGui::IsWindowAppearing()) ImGui::SetItemDefaultFocus();

    struct Match {
        size_t entry;
        int score;
    };
    std::vector<Match> matches;
    const std::string q = lower(text_);
    for (size_t i = 0; i < entries.size(); ++i) {
        const NodeSearchEntry& e = entries[i];
        int score = 0;
        if (!q.empty()) {
            const std::string name = lower(e.label);
            if (name.rfind(q, 0) == 0) score = 100;
            else if (name.find(q) != std::string::npos) score = 60;
            else if (lower(e.category).find(q) != std::string::npos) score = 20;
            else
                for (const std::string& k : e.keywords)
                    if (lower(k).find(q) != std::string::npos) score = std::max(score, 40);
            if (!score) continue;
        }
        matches.push_back({i, score});
    }
    if (!q.empty()) std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) { return a.score > b.score; });

    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) index_ = std::min(index_ + 1, static_cast<int>(matches.size()) - 1);
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) index_ = std::max(index_ - 1, 0);
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter);

    int picked = -1;
    ImGui::BeginChild("results");
    if (q.empty()) {
        // browse by category
        std::map<std::string, std::vector<size_t>> byCategory;
        for (const Match& m : matches) byCategory[entries[m.entry].category].push_back(m.entry);
        for (const auto& [category, list] : byCategory) {
            if (!ImGui::TreeNodeEx(category.c_str(), expandAll ? ImGuiTreeNodeFlags_DefaultOpen : 0)) continue;
            for (size_t i : list) {
                const NodeSearchEntry& e = entries[i];
                const std::string label = e.label + "##" + e.key;
                if (ImGui::Selectable(label.c_str())) picked = static_cast<int>(i);
                if (ImGui::IsItemHovered() && !e.description.empty()) ImGui::SetTooltip("%s", e.description.c_str());
            }
            ImGui::TreePop();
        }
    } else {
        for (size_t k = 0; k < matches.size(); ++k) {
            const NodeSearchEntry& e = entries[matches[k].entry];
            const std::string label = e.label + "##" + e.key;
            const bool current = static_cast<int>(k) == index_;
            if (ImGui::Selectable(label.c_str(), current) || (current && enter)) {
                picked = static_cast<int>(matches[k].entry);
                break;
            }
            if (current) ImGui::SetScrollHereY();
            ImGui::SameLine(220);
            ImGui::TextDisabled("%s", e.category.c_str());
            if (ImGui::IsItemHovered() && !e.description.empty()) ImGui::SetTooltip("%s", e.description.c_str());
        }
        if (matches.empty()) ImGui::TextDisabled("%s", tr("Nothing found."));
    }
    ImGui::EndChild();
    if (picked >= 0) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return picked;
}

// ==================================================================================== undo

void JsonUndo::reset(json current) {
    undo_.clear();
    redo_.clear();
    committed_ = std::move(current);
    pending_ = false;
}

void JsonUndo::commit(const json& current) {
    if (!pending_) return;
    pending_ = false;
    undo_.push_back(std::move(committed_));
    if (undo_.size() > limit_) undo_.erase(undo_.begin());
    redo_.clear();
    committed_ = current;
}

bool JsonUndo::undo(json& doc) {
    commit(doc);
    if (undo_.empty()) return false;
    redo_.push_back(std::move(doc));
    doc = std::move(undo_.back());
    undo_.pop_back();
    committed_ = doc;
    return true;
}

bool JsonUndo::redo(json& doc) {
    commit(doc);
    if (redo_.empty()) return false;
    undo_.push_back(std::move(doc));
    doc = std::move(redo_.back());
    redo_.pop_back();
    committed_ = doc;
    return true;
}

// ==================================================================================== clipboard

void copyGraphClipboard(const char* tag, const json& data) { ImGui::SetClipboardText((std::string(tag) + data.dump()).c_str()); }

bool readGraphClipboard(const char* tag, json& out) {
    const char* text = ImGui::GetClipboardText();
    const size_t n = std::strlen(tag);
    if (!text || std::strncmp(text, tag, n) != 0) return false;
    out = json::parse(text + n, nullptr, false);
    return !out.is_discarded();
}

}  // namespace me::editor
