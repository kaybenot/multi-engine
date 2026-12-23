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
// containers (the same numbers as the VFX Graph's layout::, which arranges contexts by them)
constexpr float kInset = 6.0f;    // rows are this much narrower on each side
constexpr float kRowGap = 4.0f;   // between rows
constexpr float kRowsTop = 4.0f;  // above the first row
constexpr float kAddRow = 26.0f;  // the add-row button's line
constexpr float kFormBottom = 6.0f;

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

// A link that leaves `a` towards `da` and arrives at `b` from `db` (both pointing away from their
// pins): flow ports leave downwards and arrive from above. Left-to-right links keep linkCurve.
void linkCurve(ImVec2 a, ImVec2 da, ImVec2 b, ImVec2 db, float zoom, ImVec2& c1, ImVec2& c2) {
    if (da.x == 1.0f && da.y == 0.0f && db.x == -1.0f && db.y == 0.0f) return linkCurve(a, b, zoom, c1, c2);
    if (da.x == 1.0f && db.y == -1.0f && b.x > a.x && b.y < a.y) {
        // from the side up to the top of a node on the right: climbs beside that node, not behind it
        c1 = ImVec2(a.x + std::min(40.0f * zoom, (b.x - a.x) * 0.5f), b.y - 60.0f * zoom);
        c2 = ImVec2(b.x, b.y - 60.0f * zoom);
        return;
    }
    const float d = std::max(40.0f * zoom, std::sqrt(dist2(a, b)) * 0.4f);
    c1 = ImVec2(a.x + da.x * d, a.y + da.y * d);
    c2 = ImVec2(b.x + db.x * d, b.y + db.y * d);
}

ImVec2 pinDirection(const CanvasPort* port, bool output) {
    if (port && port->flow) return output ? ImVec2(0, 1) : ImVec2(0, -1);
    return output ? ImVec2(1, 0) : ImVec2(-1, 0);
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
    const CanvasNode* node = find(pin.node);
    if (!node || pin.port < 0) return nullptr;
    const CanvasNode& n = *node;
    const std::vector<CanvasPort>& ports = pin.output ? n.outs : n.ins;
    return static_cast<size_t>(pin.port) < ports.size() ? &ports[static_cast<size_t>(pin.port)] : nullptr;
}

void NodeCanvas::layoutNodes(const CanvasView& view) {
    layout_.clear();
    index_.clear();
    all_.clear();
    rowParent_.clear();
    const float z = view.zoom;
    for (size_t k = 0; k < nodes_.size(); ++k) {
        const CanvasNode& node = nodes_[k];
        index_[node.id] = k;
        all_[node.id] = &node;
        CanvasNodeLayout& l = layout_[node.id];
        if (node.labelColumn > 0.0f) {
            layoutContainer(node, l, view);
            continue;
        }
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
    auto test = [&](CanvasNodeId id, CanvasPin& out) {
        auto l = layout_.find(id);
        if (l == layout_.end()) return false;
        for (size_t i = 0; i < l->second.outPins.size(); ++i)
            if (dist2(l->second.outPins[i], s) < r * r) return out = {id, static_cast<int>(i), true}, true;
        for (size_t i = 0; i < l->second.inPins.size(); ++i)
            if (dist2(l->second.inPins[i], s) < r * r) return out = {id, static_cast<int>(i), false}, true;
        return false;
    };
    CanvasPin pin;
    for (auto it = nodes_.rbegin(); it != nodes_.rend(); ++it) {
        if (test(it->id, pin)) return pin;
        for (const CanvasNode& row : it->rows)
            if (test(row.id, pin)) return pin;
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
        ImVec2 p0, d0, p3, d3, p1, p2;
        if (!linkEnds(links_[i], p0, d0, p3, d3)) continue;
        linkCurve(p0, d0, p3, d3, zoom, p1, p2);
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
    if (!selectedOnly && host_) host_->extendBounds(minX, minY, maxX, maxY);
    if (minX > maxX) {
        if (selectedOnly) frame(view, false);
        return;
    }
    const float covered = host_ ? std::clamp(host_->coveredRight(), 0.0f, (max_.x - min_.x) * 0.5f) : 0.0f;
    const ImVec2 size(max_.x - min_.x - covered, max_.y - min_.y);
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
        dl->AddRect(ImVec2(l.min.x - g, l.min.y - g), ImVec2(l.max.x + g, l.max.y + g), node.ring, ui::rounding(ui::Shape::Node) * z + g,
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
    const float titleSize = fontSize * node.titleScale;
    const float titleX = (node.labelColumn > 0.0f ? 12.0f : kPad) * z;
    dl->AddText(nullptr, titleSize, ImVec2(l.min.x + titleX, l.min.y + (l.header - titleSize) * 0.5f), ui::color(ui::Role::OnFill), node.title.c_str());
    if (node.marked) dl->AddCircleFilled(ImVec2(l.max.x - 10 * z, l.min.y + l.header * 0.5f), 4 * z, ui::color(ui::Role::OnFill));
    const ImU32 border = !node.error.empty() ? ui::color(ui::Role::Bad) : selected ? ui::color(ui::Role::Highlight) : ui::color(ui::Role::Outline);
    dl->AddRect(l.min, l.max, border, rounding, (selected || !node.error.empty() ? 2.0f : 1.0f) * std::max(z, 0.6f));
    drawNodeMarkers(node, l, z);
    if (node.labelColumn > 0.0f) return drawContainer(host, node, l, z);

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
    all_.clear();  // (points into nodes_)
    host_ = &host;
    host.canvasNodes(nodes_);
    host.canvasLinks(links_);
    // nodes (and rows) that are gone leave the selection
    for (auto it = selection_.begin(); it != selection_.end();) {
        const bool exists = std::any_of(nodes_.begin(), nodes_.end(), [&](const CanvasNode& n) {
            return n.id == *it || std::any_of(n.rows.begin(), n.rows.end(), [&](const CanvasNode& r) { return r.id == *it; });
        });
        it = exists ? std::next(it) : selection_.erase(it);
    }
    edges_.clear();
    host.canvasEdges(edges_);
    for (auto it = edgeSelection_.begin(); it != edgeSelection_.end();) {
        const bool exists = std::any_of(edges_.begin(), edges_.end(), [&](const CanvasEdge& e) { return e.key == *it; });
        it = exists ? std::next(it) : edgeSelection_.erase(it);
    }
    if (edgeFrom_ && std::none_of(nodes_.begin(), nodes_.end(), [&](const CanvasNode& n) { return n.id == edgeFrom_; })) cancelEdge();

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
    if (!keyboardNav_) flags |= ImGuiWindowFlags_NoNav;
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
    const float baseFont = ImGui::GetStyle().FontSizeBase;  // (PushFont changes it)
    ImGui::PushFont(nullptr, baseFont * z);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3 * z, 1 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(3 * z, 2 * z));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ui::rounding(ui::Shape::Frame) * z);
    // sizes are measured at zoom 1 (graph units)
    ImGui::PushFont(nullptr, baseFont);
    layoutNodes(view);
    ImGui::PopFont();
    host.drawBackground(min_, max_, z);
    layoutEdges(z);

    // links (behind the nodes)
    const ImVec2 mouse = io.MousePos;
    const bool canvasHovered = ImGui::IsWindowHovered() && mouse.x >= min_.x && mouse.y >= min_.y && mouse.x < max_.x && mouse.y < max_.y;
    hoveredLink_ = canvasHovered && drag_ == Drag::None ? linkAt(mouse, z) : -1;
    hoveredEdge_ = canvasHovered && drag_ == Drag::None && !edges_.empty() && !nodeAt(mouse) ? edgeAt(mouse) : -1;
    drawEdges(z, mouse);
    for (size_t i = 0; i < links_.size(); ++i) {
        const CanvasLink& link = links_[i];
        ImVec2 p0, d0, p3, d3, p1, p2;
        if (!linkEnds(link, p0, d0, p3, d3)) continue;
        linkCurve(p0, d0, p3, d3, z, p1, p2);
        const bool hot = static_cast<int>(i) == hoveredLink_;
        const ImU32 color = (link.color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(hot ? 255 : 200) << IM_COL32_A_SHIFT);
        const bool flow = d3.y != 0.0f || d0.y != 0.0f;  // flow links are thicker
        dl->AddBezierCubic(p0, p1, p2, p3, color, (flow ? (hot ? 4.8f : 3.2f) : (hot ? 3.5f : 2.2f)) * std::max(z, 0.5f));
    }
    if (drag_ == Drag::Link && dragPin_.valid()) {
        auto l = layout_.find(dragPin_.node);
        const CanvasPort* p = port(dragPin_);
        if (l != layout_.end() && p) {
            const ImVec2 pin = dragPin_.output ? l->second.outPins[static_cast<size_t>(dragPin_.port)] : l->second.inPins[static_cast<size_t>(dragPin_.port)];
            const ImVec2 dir = pinDirection(p, dragPin_.output), back(-dir.x, -dir.y);
            const ImVec2 a = dragPin_.output ? pin : mouse, b = dragPin_.output ? mouse : pin;
            ImVec2 p1, p2;
            if (dragPin_.output) linkCurve(a, dir, b, back, z, p1, p2);
            else linkCurve(a, back, b, dir, z, p1, p2);
            dl->AddBezierCubic(a, p1, p2, b, p->color, 2.5f * std::max(z, 0.5f));
        }
    }

    // nodes, in order (the last is on top)
    if (!keyboardNav_) ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    for (const CanvasNode& node : nodes_) {
        const CanvasNodeLayout& l = layout_[node.id];
        if (l.max.x < min_.x || l.min.x > max_.x || l.max.y < min_.y || l.min.y > max_.y) continue;  // off screen
        drawNode(host, node, l, z);
    }
    if (!keyboardNav_) ImGui::PopItemFlag();
    ImGui::PopStyleVar(3);
    ImGui::PopFont();

    // a row being dragged: where it lands
    if (drag_ == Drag::Row && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 4.0f)) {
        if (const CanvasNode* row = find(dragRow_)) dl->AddText(ImVec2(mouse.x + 14, mouse.y + 6), ui::color(ui::Role::Highlight), row->title.c_str());
        CanvasNodeId target = 0;
        int index = 0, before = 0;
        if (rowDrop(mouse, target, index, before)) {
            const CanvasNode& c = nodes_[index_[target]];
            const CanvasNodeLayout& tl = layout_[target];
            float y = tl.addMin.y - kRowGap * z * 0.5f;
            if (before < static_cast<int>(c.rows.size())) y = layout_[c.rows[static_cast<size_t>(before)].id].min.y - kRowGap * z * 0.5f;
            dl->AddLine(ImVec2(tl.min.x + 6 * z, y), ImVec2(tl.max.x - 6 * z, y), ui::color(ui::Role::Highlight), 3.0f);
        }
    }

    // node tooltips (descriptions / errors)
    const bool overWidget = ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive();
    const CanvasNodeId hoveredNode = canvasHovered ? nodeAt(mouse) : 0;
    const CanvasNodeId hoveredRow = hoveredNode ? rowAt(mouse) : 0;
    if (hoveredNode && !overWidget && drag_ == Drag::None) {
        const CanvasNodeId which = hoveredRow ? hoveredRow : hoveredNode;
        const CanvasNodeLayout& l = layout_[which];
        const CanvasNode& n = *find(which);
        if ((mouse.y < l.min.y + l.header && !n.description.empty()) || !n.error.empty()) {
            if (ImGui::BeginTooltip()) {
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
                if (!n.description.empty()) ImGui::TextUnformatted(n.description.c_str());
                if (!n.error.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", n.error.c_str());
                ImGui::PopTextWrapPos();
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
            const CanvasPort* pinPort = pin.valid() ? port(pin) : nullptr;
            const CanvasNodeId edgeHandle = edgeHandleAt(mouse, z);
            if (edgeClick_) {  // beginEdge: this click ends it
                finishEdge(host, hoveredNode);
            } else if (pin.valid()) {
                drag_ = Drag::Link;
                dragPin_ = pin;
                if (!pin.output && !(pinPort && pinPort->flow)) {  // dragging a connected input picks its link up (a flow input keeps them)
                    const CanvasPin from = host.detachInput(pin);
                    if (from.valid()) dragPin_ = from;
                }
            } else if (edgeHandle) {
                drag_ = Drag::Edge;
                edgeFrom_ = edgeHandle;
            } else if (hoveredLink_ >= 0 && io.KeyAlt) {
                host.deleteLink(links_[static_cast<size_t>(hoveredLink_)]);
            } else if (hoveredRow) {  // a row is selected on its own; its title drags it
                if (io.KeyCtrl || io.KeyShift) {
                    if (!selection_.erase(hoveredRow)) selection_.insert(hoveredRow);
                } else {
                    selection_ = {hoveredRow};
                    edgeSelection_.clear();
                }
                const CanvasNodeLayout& rl = layout_[hoveredRow];
                if (mouse.y < rl.min.y + rl.header) {
                    drag_ = Drag::Row;
                    dragRow_ = hoveredRow;
                }
                host.nodeClicked(hoveredRow, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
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
            } else if (const ImVec2 g = toGraph(view, mouse); !host.backgroundClicked(g.x, g.y, ImGuiMouseButton_Left, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))) {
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
            for (const CanvasNode& n : nodes_)  // nodes, not rows
                if (const CanvasNodeLayout& l = layout_[n.id]; l.max.x >= a.x && l.min.x <= b.x && l.max.y >= a.y && l.min.y <= b.y) selection_.insert(n.id);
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
        if (drag_ == Drag::Row) {
            const ImVec2 moved = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            CanvasNodeId target = 0;
            int index = 0, before = 0;
            if (moved.x * moved.x + moved.y * moved.y > 16.0f && rowDrop(mouse, target, index, before)) host.dropRow(dragRow_, target, index);
        }
        drag_ = Drag::None;
        dragPin_ = {};
        dragRow_ = 0;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle) && drag_ == Drag::Pan) drag_ = Drag::None;
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        if (!rightDragged_ && edgeFrom_) {  // right-click: no edge after all
            cancelEdge();
        } else if (!rightDragged_ && canvasHovered && !overWidget) {
            if (hoveredNode) {
                const CanvasNodeId which = hoveredRow ? hoveredRow : hoveredNode;
                if (!selection_.count(which)) selection_ = {which};
                ImGui::OpenPopup("nodeMenu");
            } else if (hoveredEdge_ >= 0) {
                const uint32_t key = edges_[static_cast<size_t>(hoveredEdge_)].key;
                if (!edgeSelection_.count(key)) selection_.clear(), edgeSelection_ = {key};
                menuEdge_ = key;
                ImGui::OpenPopup("edgeMenu");
            } else if (hoveredLink_ >= 0) {
                menuLink_ = hoveredLink_;
                ImGui::OpenPopup("linkMenu");
            } else if (const ImVec2 at = toGraph(view, mouse); !host.backgroundClicked(at.x, at.y, ImGuiMouseButton_Right, false)) {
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
        if (x > 1e8f) {  // only rows: the host pastes them next to the originals
            if (selection_.empty()) return;
            host.copyNodes(selection_);
            std::set<CanvasNodeId> pasted = host.paste(center(view).x, center(view).y);
            if (!pasted.empty()) selection_ = std::move(pasted);
            return;
        }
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

// ==================================================================================== containers

int canvasRowDropIndex(const std::vector<float>& rowMiddles, float y, int movingFrom) {
    int index = 0;
    for (float middle : rowMiddles)
        if (y > middle) ++index;
    if (movingFrom >= 0 && movingFrom < index) --index;  // the row leaves its place above the target first
    return index;
}

const CanvasNode* NodeCanvas::find(CanvasNodeId id) const {
    auto it = all_.find(id);
    return it != all_.end() ? it->second : nullptr;
}

// Options, then the visible inputs, one row each: the label at the left, the widget from the label
// column; input pins on the left edge `x` (a row's pins are on its container's edge). Flow inputs take no row.
int NodeCanvas::layoutForm(const CanvasNode& node, CanvasNodeLayout& l, float x, float y, float width, float labelColumn, const CanvasView& view) {
    const float fieldW = std::max(40.0f, width - labelColumn - kInset - kPad) * view.zoom;
    int row = 0;
    for (size_t i = 0; i < node.options.size(); ++i, ++row) {
        l.optionWidgets.push_back(toScreen(view, x + labelColumn, y + (static_cast<float>(row) + 0.5f) * kRow));
        l.optionWidths.push_back(fieldW);
    }
    l.inPins.assign(node.ins.size(), kOffscreen);
    l.inValues.assign(node.ins.size(), kOffscreen);
    l.inWidths.assign(node.ins.size(), 0.0f);
    for (size_t i = 0; i < node.ins.size(); ++i) {
        if (!node.ins[i].visible || node.ins[i].flow) continue;
        const float cy = y + (static_cast<float>(row++) + 0.5f) * kRow;
        l.inPins[i] = toScreen(view, x, cy);
        l.inValues[i] = toScreen(view, x + labelColumn, cy);
        l.inWidths[i] = fieldW;
    }
    return row;
}

void NodeCanvas::layoutContainer(const CanvasNode& node, CanvasNodeLayout& l, const CanvasView& view) {
    const float z = view.zoom;
    const float w = node.minWidth;  // a form has a fixed width
    const float header = node.headerHeight > 0.0f ? node.headerHeight : kHeader;
    l.header = header * z;
    l.min = toScreen(view, node.x, node.y);
    float y = node.y + header;
    y += static_cast<float>(layoutForm(node, l, node.x, y, w, node.labelColumn, view)) * kRow;
    // flow inputs spread over the top edge, flow outputs over the bottom one (placed below)
    int flowIns = 0, flowOuts = 0;
    for (const CanvasPort& p : node.ins) flowIns += p.flow && p.visible ? 1 : 0;
    for (const CanvasPort& p : node.outs) flowOuts += p.flow ? 1 : 0;
    for (size_t i = 0, k = 0; i < node.ins.size(); ++i)
        if (node.ins[i].flow && node.ins[i].visible) l.inPins[i] = toScreen(view, node.x + w * static_cast<float>(++k) / static_cast<float>(flowIns + 1), node.y);
    // rows
    if (!node.rows.empty()) y += kRowsTop;
    for (const CanvasNode& row : node.rows) {
        all_[row.id] = &row;
        rowParent_[row.id] = node.id;
        CanvasNodeLayout& rl = layout_[row.id];
        const float rowHeader = row.headerHeight > 0.0f ? row.headerHeight : kHeader;
        rl.header = rowHeader * z;
        rl.min = toScreen(view, node.x + kInset, y);
        const int rows = layoutForm(row, rl, node.x, y + rowHeader, w, node.labelColumn, view);
        for (size_t i = 0; i < row.outs.size(); ++i) rl.outPins.push_back(toScreen(view, node.x + w, y + rowHeader * 0.5f));  // on the right of its title
        y += rowHeader + static_cast<float>(rows) * kRow + (rows ? 4.0f : 0.0f);
        rl.max = toScreen(view, node.x + w - kInset, y);
        rl.bodyMin = rl.bodyMax = rl.max;
        y += kRowGap;
    }
    l.addMin = toScreen(view, node.x + kInset, y + 3);
    l.addMax = toScreen(view, node.x + w - kInset, y + kAddRow - 3);
    if (!node.addRowLabel.empty()) y += kAddRow;
    y += kFormBottom;
    l.max = toScreen(view, node.x + w, y);
    l.bodyMin = l.bodyMax = l.max;
    for (size_t i = 0, k = 0; i < node.outs.size(); ++i)
        l.outPins.push_back(node.outs[i].flow ? toScreen(view, node.x + w * static_cast<float>(++k) / static_cast<float>(flowOuts + 1), y)
                                              : toScreen(view, node.x + w, node.y + header * 0.5f));
}

// Pins and labels of a form's rows (widgets are the host's).
void NodeCanvas::drawFormPins(const CanvasNode& node, const CanvasNodeLayout& l, float labelX, float z) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fontSize = ImGui::GetFontSize();
    for (size_t i = 0; i < node.options.size(); ++i)
        dl->AddText(nullptr, fontSize, ImVec2(labelX, l.optionWidgets[i].y - fontSize * 0.5f), ui::color(ui::Role::TextDim), node.options[i].c_str());
    for (size_t i = 0; i < node.ins.size(); ++i) {
        const CanvasPort& port = node.ins[i];
        if (!port.visible) continue;
        const ImVec2 p = l.inPins[i];
        if (port.flow) {  // an arrow into the top edge
            const float r = kPin * 1.4f * z;
            dl->AddTriangleFilled(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y - r), ImVec2(p.x, p.y + r * 0.6f),
                                  (port.color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(port.connected ? 255 : 128) << IM_COL32_A_SHIFT));
            if (!port.name.empty()) {
                const float tw = ImGui::CalcTextSize(port.name.c_str()).x;
                dl->AddText(nullptr, fontSize, ImVec2(p.x - tw * 0.5f, p.y - r - fontSize - 2 * z), ui::color(ui::Role::Text), port.name.c_str());
            }
            continue;
        }
        if (port.connected) dl->AddCircleFilled(p, kPin * z, port.color);
        else dl->AddCircle(p, kPin * z, port.color, 0, 1.5f * std::max(z, 0.6f));
        dl->AddText(nullptr, fontSize, ImVec2(labelX, p.y - fontSize * 0.5f), ui::color(ui::Role::Text), port.name.c_str());
    }
    for (size_t i = 0; i < node.outs.size() && i < l.outPins.size(); ++i) {
        const CanvasPort& port = node.outs[i];
        const ImVec2 p = l.outPins[i];
        if (port.flow) {  // an arrow out of the bottom edge
            const float r = kPin * 1.4f * z;
            dl->AddTriangleFilled(ImVec2(p.x - r, p.y), ImVec2(p.x + r, p.y), ImVec2(p.x, p.y + r * 1.4f), port.color);
        } else if (port.arrow) {
            const float r = kPin * 1.3f * z;
            dl->AddTriangleFilled(ImVec2(p.x - r * 0.4f, p.y - r), ImVec2(p.x - r * 0.4f, p.y + r), ImVec2(p.x + r, p.y), port.color);
        } else if (port.connected) {
            dl->AddCircleFilled(p, kPin * z, port.color);
        } else {
            dl->AddCircle(p, kPin * z, port.color, 0, 1.5f * std::max(z, 0.6f));
        }
    }
}

void NodeCanvas::drawContainer(NodeCanvasHost& host, const CanvasNode& node, const CanvasNodeLayout& l, float z) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fontSize = ImGui::GetFontSize();
    const float labelX = l.min.x + (kInset + kPad) * z;
    drawFormPins(node, l, labelX, z);
    ImGui::PushID(static_cast<int>(node.id));
    host.drawNodeWidgets(node, l, z);
    for (const CanvasNode& row : node.rows) {
        const CanvasNodeLayout& rl = layout_[row.id];
        const float br = ui::rounding(ui::Shape::Frame) * z;
        dl->AddRectFilled(rl.min, rl.max, ui::color(ui::Role::NodePart), br);
        dl->AddRectFilled(rl.min, ImVec2(rl.min.x + 4 * z, rl.max.y), row.header, br, ImDrawFlags_RoundLeft);
        dl->AddRectFilled(ImVec2(rl.min.x + 4 * z, rl.min.y), ImVec2(rl.max.x, rl.min.y + rl.header), ui::color(ui::Role::NodePartHead), br,
                          ImDrawFlags_RoundTopRight);
        const float titleSize = fontSize * row.titleScale;
        dl->AddText(nullptr, titleSize, ImVec2(rl.min.x + 12 * z, rl.min.y + (rl.header - titleSize) * 0.5f), ui::color(ui::Role::Text), row.title.c_str());
        if (row.marked) dl->AddCircleFilled(ImVec2(rl.max.x - 10 * z, rl.min.y + rl.header * 0.5f), 4 * z, ui::color(ui::Role::Highlight));
        drawFormPins(row, rl, labelX, z);
        ImGui::PushID(static_cast<int>(row.id));
        host.drawNodeWidgets(row, rl, z);
        ImGui::PopID();
        if (row.disabled) dl->AddRectFilled(rl.min, rl.max, ui::color(ui::Role::Canvas, 0.6f), br);
        const bool selected = selection_.count(row.id) > 0;
        if (selected || !row.error.empty())
            dl->AddRect(rl.min, rl.max, !row.error.empty() ? ui::color(ui::Role::Bad) : ui::color(ui::Role::Highlight), br, 2.0f * std::max(z, 0.6f));
    }
    if (!node.addRowLabel.empty() && z >= 0.35f) {
        const float h = ImGui::GetFrameHeight();
        ImGui::SetCursorScreenPos(ImVec2(l.addMin.x, (l.addMin.y + l.addMax.y - h) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ui::color(ui::Role::NodePart));
        if (ui::button(node.addRowLabel.c_str(), ui::Icon::None, nullptr, false, l.addMax.x - l.addMin.x)) host.addRowClicked(node.id);
        ImGui::PopStyleColor();
    }
    ImGui::PopID();
}

bool NodeCanvas::linkEnds(const CanvasLink& link, ImVec2& p0, ImVec2& d0, ImVec2& p3, ImVec2& d3) const {
    auto a = layout_.find(link.from.node), b = layout_.find(link.to.node);
    if (a == layout_.end() || b == layout_.end() || link.from.port < 0 || link.to.port < 0 ||
        link.from.port >= static_cast<int>(a->second.outPins.size()) || link.to.port >= static_cast<int>(b->second.inPins.size()))
        return false;
    p0 = a->second.outPins[static_cast<size_t>(link.from.port)];
    p3 = b->second.inPins[static_cast<size_t>(link.to.port)];
    if (p3.x == kOffscreen.x) return false;  // a hidden input
    d0 = pinDirection(port(link.from), true);
    d3 = pinDirection(port(link.to), false);
    return true;
}

CanvasNodeId NodeCanvas::rowAt(ImVec2 s) const {
    const CanvasNodeId node = nodeAt(s);
    auto it = index_.find(node);
    if (!node || it == index_.end()) return 0;
    for (const CanvasNode& row : nodes_[it->second].rows) {
        auto l = layout_.find(row.id);
        if (l != layout_.end() && s.x >= l->second.min.x && s.x <= l->second.max.x && s.y >= l->second.min.y && s.y <= l->second.max.y) return row.id;
    }
    return 0;
}

bool NodeCanvas::rowDrop(ImVec2 s, CanvasNodeId& container, int& index, int& before) const {
    container = nodeAt(s);
    auto it = index_.find(container);
    if (!container || it == index_.end() || !host_ || !host_->canDropRow(dragRow_, container)) return false;
    const CanvasNode& c = nodes_[it->second];
    std::vector<float> middles;
    int from = -1;
    for (size_t i = 0; i < c.rows.size(); ++i) {
        auto l = layout_.find(c.rows[i].id);
        middles.push_back(l != layout_.end() ? (l->second.min.y + l->second.max.y) * 0.5f : 0.0f);
        if (c.rows[i].id == dragRow_) from = static_cast<int>(i);
    }
    before = canvasRowDropIndex(middles, s.y, -1);
    index = canvasRowDropIndex(middles, s.y, from);
    return true;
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
