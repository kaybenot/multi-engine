#include "me/editor/CurveField.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/editor/Colors.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Timeline.h"
#include "me/editor/Undo.h"

namespace me::editor::ui {

namespace {

constexpr float kGap = 1e-4f;  // keys stay this far apart

struct State {
    CurveView view;
    TimelineView axis;
    double from = 0.0, to = 1.0;  // the part of the axis shown
    std::vector<CurveKeyRef> selection;
    float menuX = 0.0f, menuY = 0.0f;  // where the menu was opened
    int lastFrame = -10;
};

// The editors on the screen; those that are gone are forgotten.
State& stateOf(ImGuiID id) {
    static std::unordered_map<ImGuiID, State> states;
    const int frame = ImGui::GetFrameCount();
    if (states.size() > 8) std::erase_if(states, [&](const auto& s) { return s.second.lastFrame < frame - 2; });
    return states[id];
}

bool limitedX(const CurveOptions& o) { return o.xMin < o.xMax; }
bool limitedY(const CurveOptions& o) { return o.yMin < o.yMax; }

void rangeOf(const Curve& c, const CurveOptions& o, double& from, double& to) {
    from = limitedX(o) ? o.xMin : c.empty() ? 0.0 : c.keys.front().time;
    to = limitedX(o) ? o.xMax : c.empty() ? 1.0 : c.keys.back().time;
    if (to - from < 1e-6) from -= 0.5, to += 0.5;
}

void showAll(State& s, const Curve& c, const CurveOptions& o) {
    rangeOf(c, o, s.from, s.to);
    const double pad = (s.to - s.from) * 0.04;
    s.from -= pad, s.to += pad;
    s.view.fit();
}

struct ReadyShape {
    const char* name;
    Curve curve;  // over 0..1, values 0..1
};

Curve hermite(std::initializer_list<CurveKey> keys) {
    Curve c;
    c.keys = keys;
    for (CurveKey& k : c.keys) k.tangent = CurveTangent::Free;
    tidyCurve(c);
    return c;
}

const std::vector<ReadyShape>& shapes() {
    static const std::vector<ReadyShape> all = {
        {TR_NOOP("Constant"), Curve::lines({{0, 1}, {1, 1}})},
        {TR_NOOP("Line up"), Curve::lines({{0, 0}, {1, 1}})},
        {TR_NOOP("Line down"), Curve::lines({{0, 1}, {1, 0}})},
        {TR_NOOP("Ease in and out"), Curve::eased({{0, 0}, {1, 1}})},
        {TR_NOOP("Ease in and out, down"), Curve::eased({{0, 1}, {1, 0}})},
        {TR_NOOP("Ease in"), hermite({{0, 0, 0, 0}, {1, 1, 2, 2}})},
        {TR_NOOP("Ease out"), hermite({{0, 0, 2, 2}, {1, 1, 0, 0}})},
        {TR_NOOP("Overshoot"), hermite({{0, 0, 0, 4}, {0.6f, 1.15f, 0, 0}, {1, 1, 0, 0}})},
        {TR_NOOP("Bell"), Curve::eased({{0, 0}, {0.5f, 1}, {1, 0}})},
        {TR_NOOP("In and out"), Curve::eased({{0, 0}, {0.2f, 1}, {0.8f, 1}, {1, 0}})},
    };
    return all;
}

// A ready-made shape stretched over where the curve is now.
void applyShape(Curve& c, const Curve& shape, const CurveOptions& o) {
    double from, to;
    rangeOf(c, o, from, to);
    float low = limitedY(o) ? o.yMin : 0.0f, high = limitedY(o) ? o.yMax : 1.0f;
    if (!c.empty()) {
        float a = c.keys[0].value, b = a;
        for (const CurveKey& k : c.keys) a = std::min(a, k.value), b = std::max(b, k.value);
        if (b - a > 1e-6f) low = a, high = b;
        else if (a > 0.0f && !limitedY(o)) high = a;
    }
    const float width = static_cast<float>(to - from), height = high - low;
    c.keys = shape.keys;
    for (CurveKey& k : c.keys) {
        k.time = static_cast<float>(from) + k.time * width;
        k.value = low + k.value * height;
        if (limitedY(o)) k.value = std::clamp(k.value, o.yMin, o.yMax);
        k.inTangent *= height / width;
        k.outTangent *= height / width;
    }
    c.updateTangents();
}

void mirror(Curve& c, bool horizontally) {
    if (c.keys.empty()) return;
    if (horizontally) {
        const float sum = c.keys.front().time + c.keys.back().time;
        std::vector<CurveKey> keys(c.keys.rbegin(), c.keys.rend());
        for (size_t i = 0; i < keys.size(); ++i) {
            CurveKey& k = keys[i];
            k.time = sum - k.time;
            std::swap(k.inTangent, k.outTangent);
            std::swap(k.inWeight, k.outWeight);
            k.inTangent = -k.inTangent, k.outTangent = -k.outTangent;
            // the segment after a key is now the one that was before it
            const size_t before = c.keys.size() - 1 - i;
            k.interpolation = c.keys[before > 0 ? before - 1 : 0].interpolation;
        }
        c.keys = std::move(keys);
        std::swap(c.before, c.after);
    } else {
        float low = c.keys[0].value, high = low;
        for (const CurveKey& k : c.keys) low = std::min(low, k.value), high = std::max(high, k.value);
        for (CurveKey& k : c.keys) {
            k.value = low + high - k.value;
            k.inTangent = -k.inTangent, k.outTangent = -k.outTangent;
        }
    }
    c.updateTangents();
}

const char* interpolationLabel(int i) {
    static const char* const labels[] = {TR_NOOP("Hold"), TR_NOOP("Straight line"), TR_NOOP("Smooth")};
    return tr(labels[i]);
}
const char* tangentLabel(int i) {
    static const char* const labels[] = {TR_NOOP("Automatic, no overshoot"), TR_NOOP("Automatic"), TR_NOOP("By hand"), TR_NOOP("By hand, broken")};
    return tr(labels[i]);
}
const char* wrapLabel(int i) {
    static const char* const labels[] = {TR_NOOP("Hold the value"), TR_NOOP("Repeat"), TR_NOOP("Back and forth"), TR_NOOP("Go straight on")};
    return tr(labels[i]);
}

// `shown`: a text around the choice when the combo is closed ("Before: {}").
template <class E>
bool enumCombo(const char* id, E& value, int count, const char* (*label)(int), float width, const char* shown = nullptr) {
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    const std::string text = shown ? trf(shown, label(static_cast<int>(value))) : label(static_cast<int>(value));
    if (ImGui::BeginCombo(id, text.c_str())) {
        for (int i = 0; i < count; ++i)
            if (ImGui::Selectable(label(i), static_cast<int>(value) == i)) {
                value = static_cast<E>(i);
                changed = true;
            }
        ImGui::EndCombo();
    }
    return changed;
}

std::vector<int> selectedKeys(const State& s, const Curve& c) {
    std::vector<int> keys;
    for (const CurveKeyRef& r : s.selection)
        if (r.key >= 0 && r.key < static_cast<int>(c.keys.size())) keys.push_back(r.key);
    std::sort(keys.begin(), keys.end());
    return keys;
}

void deleteKeys(State& s, Curve& c) {
    const std::vector<int> keys = selectedKeys(s, c);
    for (auto it = keys.rbegin(); it != keys.rend(); ++it) c.keys.erase(c.keys.begin() + *it);
    s.selection.clear();
    c.updateTangents();
}

int addKey(State& s, Curve& c, float x, float y, const CurveOptions& o) {
    if (limitedX(o)) x = std::clamp(x, o.xMin, o.xMax);
    if (limitedY(o)) y = std::clamp(y, o.yMin, o.yMax);
    const int at = c.setKey(x, y);
    s.selection = {CurveKeyRef{0, 0, at}};
    return at;
}

// The numbers along the bottom, with a line for each: any unit, below zero too (a timeline's ruler counts seconds).
void drawAxis(ImDrawList* draw, const State& s, ImVec2 origin, ImVec2 size) {
    const double raw = (s.to - s.from) / 6.0, magnitude = std::pow(10.0, std::floor(std::log10(std::max(raw, 1e-9))));
    const double step = raw / magnitude < 2 ? 2 * magnitude : raw / magnitude < 5 ? 5 * magnitude : 10 * magnitude;
    const double first = std::ceil(s.from / step) * step;
    for (int i = 0; i < 16; ++i) {
        const double at = first + i * step;
        if (at > s.to) break;
        const float x = s.axis.x(at);
        draw->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + size.y), color(Role::Grid));
        char label[24];
        std::snprintf(label, sizeof(label), "%g", std::fabs(at) < step * 0.01 ? 0.0 : at);
        draw->AddText(ImVec2(x + 3, origin.y + size.y - ImGui::GetFontSize() * 1.2f), color(Role::TextDim), label);
    }
}

// ---- under the canvas, or in the menu of a compact editor: the ends and ready-made shapes, the clipboard, the selected key

bool drawTools(State& s, Curve& curve, const CurveOptions& options, float width) {
    bool changed = false;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    ImGui::BeginDisabled(options.readOnly);
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const bool narrow = width < ImGui::GetFontSize() * 24;  // a side panel: two rows instead of one
    if (options.wrap) {
        const float field = narrow ? width : (width - spacing) / 2;
        undoRowLabel(tr("Before the first key"));
        changed |= enumCombo("##before", curve.before, 4, wrapLabel, field, TR_NOOP("Before: {}"));
        ImGui::SetItemTooltip("%s", tr("Before the first key"));
        if (!narrow) ImGui::SameLine(0, spacing);
        undoRowLabel(tr("After the last key"));
        changed |= enumCombo("##after", curve.after, 4, wrapLabel, field, TR_NOOP("After: {}"));
        ImGui::SetItemTooltip("%s", tr("After the last key"));
    }
    const size_t perRow = narrow ? (shapes().size() + 1) / 2 : shapes().size();
    const float tile = std::floor((width - spacing * static_cast<float>(perRow - 1)) / static_cast<float>(perRow));
    for (size_t i = 0; i < shapes().size(); ++i) {
        const ReadyShape& shape = shapes()[i];
        if (i % perRow != 0) ImGui::SameLine(0, spacing);
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 at = ImGui::GetCursorScreenPos(), end(at.x + tile, at.y + ImGui::GetFrameHeight() * 1.2f);
        if (ImGui::InvisibleButton("##shape", ImVec2(tile, end.y - at.y))) {
            applyShape(curve, shape.curve, options);
            s.selection.clear();
            changed = true;
        }
        draw->AddRectFilled(at, end, ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), rounding(Shape::Frame));
        CurveOptions plain;
        plain.xMax = 1.0f;
        curvePlot(draw, ImVec2(at.x + 3, at.y), ImVec2(end.x - 3, end.y), shape.curve, plain);
        logItemText(tr(shape.name));
        ImGui::SetItemTooltip("%s", tr(shape.name));
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    return changed;
}

bool drawClipboard(State& s, Curve& curve, const CurveOptions& options) {
    bool changed = false;
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    if (smallButton(tr("Copy"), tr("Copies the curve as text: paste it into any other curve"))) ImGui::SetClipboardText(curveToJson(curve).dump().c_str());
    ImGui::SameLine(0, spacing);
    ImGui::BeginDisabled(options.readOnly);
    if (smallButton(tr("Paste"))) {
        const char* text = ImGui::GetClipboardText();
        Curve pasted;
        if (curveFromJson(nlohmann::json::parse(text ? text : "", nullptr, false), pasted)) {
            for (CurveKey& k : pasted.keys) {
                if (limitedX(options)) k.time = std::clamp(k.time, options.xMin, options.xMax);
                if (limitedY(options)) k.value = std::clamp(k.value, options.yMin, options.yMax);
            }
            if (!options.wrap) pasted.before = pasted.after = CurveWrap::Hold;
            tidyCurve(pasted);
            curve = std::move(pasted);
            showAll(s, curve, options);
            s.selection.clear();
            changed = true;
        }
    }
    ImGui::EndDisabled();
    return changed;
}

bool drawKey(State& s, Curve& curve, const CurveOptions& options, float width) {
    bool changed = false;
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const bool narrow = width < ImGui::GetFontSize() * 24;
    ImGui::BeginDisabled(options.readOnly);
    const std::vector<int> keys = selectedKeys(s, curve);
    if (keys.size() == 1) {
        const size_t i = static_cast<size_t>(keys[0]);
        CurveKey& k = curve.keys[i];
        const float field = narrow ? (width - spacing) / 2 : (width - 3 * spacing) / 4;
        float xy[2] = {k.time, k.value};
        ImGui::SetNextItemWidth(field * 2 + (narrow ? spacing : 0.0f));
        undoRowLabel(tr("Key"));
        const float speed = static_cast<float>(std::max((s.to - s.from) / 400.0, 1e-5));
        if (ImGui::DragFloat2("##key", xy, speed, 0.0f, 0.0f, "%.4g")) {
            const float low = i > 0 ? curve.keys[i - 1].time + kGap : s.view.low, high = i + 1 < curve.keys.size() ? curve.keys[i + 1].time - kGap : s.view.high;
            k.time = std::clamp(xy[0], low, std::max(low, high));
            k.value = limitedY(options) ? std::clamp(xy[1], options.yMin, options.yMax) : xy[1];
            curve.updateTangents();
            changed = true;
        }
        ImGui::SetItemTooltip("%s", tr("Where the key is and its value"));
        if (!narrow) ImGui::SameLine(0, spacing);
        undoRowLabel(tr("To the next key"));
        changed |= enumCombo("##interpolation", k.interpolation, 3, interpolationLabel, field);
        ImGui::SetItemTooltip("%s", tr("How the curve goes to the next key"));
        ImGui::SameLine(0, spacing);
        undoRowLabel(tr("Tangents"));
        if (enumCombo("##tangent", k.tangent, 4, tangentLabel, field)) {
            curve.updateTangents();
            changed = true;
        }
        ImGui::SetItemTooltip("%s", tr("How the slope at the key is set"));
        if (k.tangent == CurveTangent::Free || k.tangent == CurveTangent::Broken) {
            undoRowLabel(tr("Slope"));
            ImGui::SetNextItemWidth(field * 2 + (narrow ? spacing : 0.0f));
            const bool broken = k.tangent == CurveTangent::Broken;
            if (broken ? ImGui::DragFloat2("##slope", &k.inTangent, 0.01f, 0.0f, 0.0f, "%.4g") : ImGui::DragFloat("##slope", &k.inTangent, 0.01f, 0.0f, 0.0f, "%.4g")) {
                if (!broken) k.outTangent = k.inTangent;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", broken ? tr("Slope before and after the key") : tr("Slope at the key"));
            if (!narrow) ImGui::SameLine(0, spacing);
            undoRowLabel(tr("Reach of the handles"));
            ImGui::SetNextItemWidth(field * 2 + spacing);
            changed |= ImGui::SliderFloat2("##weight", &k.inWeight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("%s", tr("How far the handles before and after the key reach (share of the way to the next key)"));
        }
    } else {
        hint(keys.empty() ? tr("Double-click: a new key. Right-click: more.") : trf("{} keys selected", keys.size()).c_str());
    }
    ImGui::EndDisabled();
    return changed;
}

}  // namespace

void curvePlot(ImDrawList* draw, ImVec2 min, ImVec2 max, const Curve& curve, const CurveOptions& options) {
    double from, to;
    rangeOf(curve, options, from, to);
    const int steps = std::clamp(static_cast<int>((max.x - min.x) / 2.0f), 8, 256);
    std::vector<float> values(static_cast<size_t>(steps) + 1);
    float low = 1e30f, high = -1e30f;
    for (int i = 0; i <= steps; ++i) {
        const float v = curve.evaluate(static_cast<float>(from + (to - from) * i / steps));
        values[static_cast<size_t>(i)] = v;
        low = std::min(low, v), high = std::max(high, v);
    }
    for (const CurveKey& k : curve.keys) low = std::min(low, k.value), high = std::max(high, k.value);
    if (high - low < 1e-6f) low -= 0.5f, high += 0.5f;
    const float pad = 3.0f;
    const auto y = [&](float v) { return max.y - pad - (v - low) / (high - low) * (max.y - min.y - 2 * pad); };
    draw->PushClipRect(min, max, true);
    if (low < 0.0f && high > 0.0f) draw->AddLine(ImVec2(min.x, y(0)), ImVec2(max.x, y(0)), color(Role::Grid));
    std::vector<ImVec2> line;
    for (int i = 0; i <= steps; ++i) line.emplace_back(min.x + (max.x - min.x) * static_cast<float>(i) / static_cast<float>(steps), y(values[static_cast<size_t>(i)]));
    draw->AddPolyline(line.data(), static_cast<int>(line.size()), color(Role::Accent), 1.5f);
    if (!std::isnan(options.marker) && options.marker >= from && options.marker <= to) {
        const float x = min.x + static_cast<float>((options.marker - from) / (to - from)) * (max.x - min.x);
        draw->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), color(Role::Warn, 0.8f));
    }
    draw->PopClipRect();
}

bool curveEdit(const char* id, Curve& curve, const CurveOptions& options) {
    ImGui::PushID(id);
    State& s = stateOf(ImGui::GetID("##state"));
    const float fs = ImGui::GetFontSize();
    if (s.lastFrame < ImGui::GetFrameCount() - 2) {  // just opened
        s.selection.clear();
        showAll(s, curve, options);
    }
    s.lastFrame = ImGui::GetFrameCount();
    std::erase_if(s.selection, [&](const CurveKeyRef& r) { return r.key >= static_cast<int>(curve.keys.size()); });

    const float width = options.size.x > 0 ? options.size.x : std::max(ImGui::GetContentRegionAvail().x, fs * 10);
    const ImVec2 size(width, options.size.y > 0 ? options.size.y : fs * 12);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImGuiIO& io = ImGui::GetIO();
    bool changed = false;

    // ---- the horizontal axis (CurveView does the vertical one)
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(origin, ImVec2(origin.x + size.x, origin.y + size.y))) {
        const double at = s.from + (s.to - s.from) * static_cast<double>((io.MousePos.x - origin.x) / size.x);
        if (io.MouseWheel != 0.0f) {
            const double k = io.MouseWheel > 0 ? 1.0 / 1.15 : 1.15;
            if ((s.to - s.from) * k > 1e-5 && (s.to - s.from) * k < 1e9) s.from = at - (at - s.from) * k, s.to = at + (s.to - at) * k;
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) {
            const double dx = static_cast<double>(io.MouseDelta.x / size.x) * (s.to - s.from);
            s.from -= dx, s.to -= dx;
        }
    }
    s.axis.place(origin, ImVec2(origin.x + size.x, origin.y + size.y), s.from, s.to);

    // ---- the canvas
    undoRowLabel(tr("Curve"));
    CurveView::Curve shown;
    shown.color = color(Role::Accent);
    shown.locked = options.readOnly;
    shown.keyCount = static_cast<int>(curve.keys.size());
    shown.key = [&curve](int i) {
        const CurveKey& k = curve.keys[static_cast<size_t>(i)];
        const bool in = i > 0 && curve.keys[static_cast<size_t>(i) - 1].interpolation == CurveInterpolation::Cubic;
        const bool out = static_cast<size_t>(i) + 1 < curve.keys.size() && k.interpolation == CurveInterpolation::Cubic;
        CurveView::Key key{k.time, k.value, k.inTangent, k.outTangent, in || out};
        key.inReach = in ? k.inWeight * (k.time - curve.keys[static_cast<size_t>(i) - 1].time) : 0.0f;
        key.outReach = out ? k.outWeight * (curve.keys[static_cast<size_t>(i) + 1].time - k.time) : 0.0f;
        return key;
    };
    shown.evaluate = [&curve](float x) { return curve.evaluate(x); };
    CurveView::Edit edit;
    edit.move = [&](const CurveKeyRef& r, float x, float y) {
        CurveKey& k = curve.keys[static_cast<size_t>(r.key)];
        k.time = x;
        k.value = limitedY(options) ? std::clamp(y, options.yMin, options.yMax) : y;
        curve.updateTangents();
    };
    edit.turn = [&](const CurveKeyRef& r, bool in, float slope) {
        CurveKey& k = curve.keys[static_cast<size_t>(r.key)];
        if (k.tangent != CurveTangent::Broken) {
            k.tangent = CurveTangent::Free;
            k.inTangent = k.outTangent = slope;
        } else {
            (in ? k.inTangent : k.outTangent) = slope;
        }
        if (!io.KeyShift) return;
        const size_t i = static_cast<size_t>(r.key);
        const float mouse = static_cast<float>(s.axis.time(io.MousePos.x));
        const float span = in ? k.time - curve.keys[i - 1].time : curve.keys[i + 1].time - k.time;
        (in ? k.inWeight : k.outWeight) = std::clamp((in ? k.time - mouse : mouse - k.time) / std::max(span, 1e-6f), 0.02f, 1.0f);
    };
    s.view.endless = true;
    s.view.showLow = options.yShownMin, s.view.showHigh = options.yShownMax;
    s.view.start = limitedX(options) ? options.xMin : curve.empty() ? 0.0f : curve.keys.front().time;
    s.view.low = limitedX(options) ? options.xMin : -1e9f;
    s.view.high = limitedX(options) ? options.xMax : 1e9f;
    double from, to;
    rangeOf(curve, options, from, to);
    const CurveView::Result r = s.view.draw("##canvas", s.axis, static_cast<float>(to), {shown}, s.selection, edit, origin, size);
    changed |= r.moved || r.turned;
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);  // the window under it does not scroll
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    drawAxis(draw, s, origin, size);
    if (options.xLabel) {
        const float w = ImGui::CalcTextSize(options.xLabel).x;
        draw->AddText(ImVec2(origin.x + size.x - w - fs * 0.4f, origin.y + size.y - fs * 2.6f), color(Role::TextDim), options.xLabel);
    }
    if (!std::isnan(options.marker)) {
        const float x = s.axis.x(static_cast<double>(options.marker));
        draw->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + size.y), color(Role::Warn, 0.8f), 1.5f);
    }
    if (curve.empty()) draw->AddText(ImVec2(origin.x + fs * 3, origin.y + fs), color(Role::TextDim), options.emptyText ? options.emptyText : tr("No keys: 0 everywhere. Double-click adds one."));
    draw->PopClipRect();

    if (!options.readOnly) {
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            addKey(s, curve, static_cast<float>(s.axis.time(io.MousePos.x)), s.view.valueAt(io.MousePos.y), options);
            changed = true;
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            s.menuX = static_cast<float>(s.axis.time(io.MousePos.x));
            s.menuY = s.view.valueAt(io.MousePos.y);
            if (const CurveKeyRef under = s.view.hovered(); under.key >= 0 && std::find(s.selection.begin(), s.selection.end(), under) == s.selection.end())
                s.selection = {under};
        }
        if (ImGui::IsWindowFocused() && !io.WantTextInput && !s.selection.empty() && (hovered || ImGui::IsItemFocused()) &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false))) {
            deleteKeys(s, curve);
            changed = true;
        }
        if (hovered && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F, false)) showAll(s, curve, options);
        if (ImGui::BeginPopupContextItem("##menu")) {
            const std::vector<int> keys = selectedKeys(s, curve);
            if (ImGui::MenuItem(tr("Add a key here"))) addKey(s, curve, s.menuX, s.menuY, options), changed = true;
            const bool inside = curve.keys.size() > 1 && s.menuX > curve.keys.front().time && s.menuX < curve.keys.back().time;
            if (ImGui::MenuItem(tr("Add a key on the curve"), nullptr, false, inside)) s.selection = {CurveKeyRef{0, 0, curve.insertKey(s.menuX)}}, changed = true;
            if (ImGui::MenuItem(tr("Delete keys"), "Del", false, !keys.empty())) deleteKeys(s, curve), changed = true;
            ImGui::Separator();
            if (ImGui::BeginMenu(tr("To the next key"), !keys.empty())) {
                for (int i = 0; i < 3; ++i)
                    if (ImGui::MenuItem(interpolationLabel(i))) {
                        for (int k : keys) curve.keys[static_cast<size_t>(k)].interpolation = static_cast<CurveInterpolation>(i);
                        changed = true;
                    }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu(tr("Tangents"), !keys.empty())) {
                for (int i = 0; i < 4; ++i)
                    if (ImGui::MenuItem(tangentLabel(i))) {
                        for (int k : keys) curve.keys[static_cast<size_t>(k)].tangent = static_cast<CurveTangent>(i);
                        curve.updateTangents();
                        changed = true;
                    }
                if (ImGui::MenuItem(tr("Flat"))) {
                    for (int k : keys) {
                        CurveKey& key = curve.keys[static_cast<size_t>(k)];
                        key.tangent = CurveTangent::Free;
                        key.inTangent = key.outTangent = 0.0f;
                    }
                    changed = true;
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Mirror horizontally"), nullptr, false, curve.keys.size() > 1)) mirror(curve, true), s.selection.clear(), changed = true;
            if (ImGui::MenuItem(tr("Mirror vertically"), nullptr, false, curve.keys.size() > 1)) mirror(curve, false), changed = true;
            if (ImGui::MenuItem(tr("Fit the view"), "F")) showAll(s, curve, options);
            if (options.compact) {
                ImGui::Separator();
                const float wide = fs * 22;
                changed |= drawTools(s, curve, options, wide);
                changed |= drawClipboard(s, curve, options);
                changed |= drawKey(s, curve, options, wide);
            }
            ImGui::EndPopup();
        }
    }

    if (!options.compact) {
        changed |= drawTools(s, curve, options, width);
        changed |= drawClipboard(s, curve, options);
        changed |= drawKey(s, curve, options, width);
    }
    ImGui::PopID();
    return changed;
}

bool curveField(const char* id, Curve& curve, const CurveOptions& options) {
    ImGui::PushID(id);
    const ImVec2 size(options.size.x > 0 ? options.size.x : ImGui::CalcItemWidth(), options.size.y > 0 ? options.size.y : ImGui::GetFrameHeight());
    const ImVec2 at = ImGui::GetCursorScreenPos(), end(at.x + size.x, at.y + size.y);
    const bool open = ImGui::InvisibleButton("##field", size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(at, end, ImGui::GetColorU32(ImGui::IsItemHovered() ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), rounding(Shape::Frame));
    curvePlot(draw, ImVec2(at.x + 3, at.y), ImVec2(end.x - 3, end.y), curve, options);
    logItemText(trf("Curve, {} keys", curve.keys.size()).c_str());
    ImGui::SetItemTooltip("%s", trf("Curve, {} keys. Click to edit.", curve.keys.size()).c_str());
    if (open) ImGui::OpenPopup("##curve");
    bool changed = false;
    if (ImGui::BeginPopup("##curve")) {
        CurveOptions full = options;
        full.size = ImVec2(ImGui::GetFontSize() * 30, 0);
        changed = curveEdit("edit", curve, full);
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::ui
