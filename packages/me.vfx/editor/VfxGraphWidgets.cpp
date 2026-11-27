// VFX Graph window: option widgets (numbers, curves, gradients, assets), the preview panel, the
// generated code and the close prompt.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "VfxEditorUi.h"
#include "VfxGraphEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::vfxgraph {
using editor::tr;
using editor::trf;
using namespace ui;

namespace {

std::vector<float> parseNumbers(const std::string& text) {
    std::vector<float> out;
    std::istringstream in(text);
    float v;
    while (in >> v) out.push_back(v);
    return out;
}

std::string formatNumbers(const float* v, int n) {
    std::string out;
    char buf[32];
    for (int i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v[i]));
        if (i) out += ' ';
        out += buf;
    }
    return out;
}

// (data: a color of the effect)
ImU32 toColor(const float c[4], float alpha = 1.0f) {
    auto b = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return IM_COL32(b(c[0]), b(c[1]), b(c[2]), b(c[3] * alpha));
}

// A gradient bar (with a checkerboard under transparent parts).
void drawGradient(ImDrawList* dl, const std::vector<GradientKey>& keys, ImVec2 a, ImVec2 b) {
    const float cell = std::max(4.0f, (b.y - a.y) * 0.5f);
    for (float x = a.x; x < b.x; x += cell)
        for (float y = a.y; y < b.y; y += cell) {
            const bool dark = (static_cast<int>((x - a.x) / cell) + static_cast<int>((y - a.y) / cell)) % 2;
            dl->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, b.x), std::min(y + cell, b.y)), eui::color(dark ? eui::Role::Checker : eui::Role::CheckerAlt));
        }
    const int steps = 48;
    for (int i = 0; i < steps; ++i) {
        float c0[4], c1[4];
        evaluateGradient(keys, static_cast<float>(i) / steps, c0);
        evaluateGradient(keys, static_cast<float>(i + 1) / steps, c1);
        const float x0 = a.x + (b.x - a.x) * static_cast<float>(i) / steps, x1 = a.x + (b.x - a.x) * static_cast<float>(i + 1) / steps;
        dl->AddRectFilledMultiColor(ImVec2(x0, a.y), ImVec2(x1, b.y), toColor(c0), toColor(c1), toColor(c1), toColor(c0));
    }
    dl->AddRect(a, b, eui::color(eui::Role::Outline));
}

}  // namespace

// ==================================================================================== options

bool VfxGraphEditor::assetPicker(const char* id, AssetType type, uint64_t& asset, float width) {
    bool c = false;
    ImGui::PushID(id);
    const std::string label = asset ? context_.assets().displayName(asset) : std::string(tr("(none)"));
    if (me::editor::ui::button((label + "##asset").c_str(), me::editor::ui::Icon::None, nullptr, false, width)) ImGui::OpenPopup("pickAsset");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* info = context_.assets().find(dropped);
            if (info && info->type == type) asset = dropped, c = true;
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SetItemTooltip("%s", tr("Click to pick, or drag an asset here from the Project panel. Right-click: clear."));
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && asset) asset = 0, c = true;
    if (ImGui::BeginPopup("pickAsset")) {
        pushNormalUi();
        if (ImGui::Selectable(tr("(none)"))) asset = 0, c = true;
        for (const AssetInfo* info : context_.assets().all())
            if (info->type == type && ImGui::Selectable(info->relative.c_str(), info->id == asset)) asset = info->id, c = true;
        popNormalUi();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return c;
}

bool VfxGraphEditor::drawOption(Node& node, const OptionDef& o, float width, bool full) {
    bool c = false;
    if (!o.choices.empty()) {
        auto it = node.choices.find(o.name);
        if (it == node.choices.end()) it = node.choices.emplace(o.name, o.defaultChoice).first;
        int& v = it->second;
        v = std::clamp(v, 0, static_cast<int>(o.choices.size()) - 1);
        ImGui::SetNextItemWidth(width);
        if (ImGui::BeginCombo("##o", o.choices[static_cast<size_t>(v)].c_str())) {
            for (size_t i = 0; i < o.choices.size(); ++i)
                if (ImGui::Selectable(o.choices[i].c_str(), static_cast<int>(i) == v)) v = static_cast<int>(i), c = true;
            ImGui::EndCombo();
        }
        return c;
    }
    auto it = node.texts.find(o.name);
    if (it == node.texts.end()) it = node.texts.emplace(o.name, o.defaultText).first;
    std::string& text = it->second;
    if (o.name == "Curve") return curveWidget("curve", text, ImVec2(width, full ? 60.0f : ImGui::GetFrameHeight()));
    if (o.name == "Gradient") return gradientWidget("gradient", text, ImVec2(width, full ? 24.0f : ImGui::GetFrameHeight()));
    if (o.name == "Mesh") {
        uint64_t asset = AssetDatabase::idFromString(text);
        if (assetPicker("mesh", AssetType::Model, asset, width)) {
            text = asset ? AssetDatabase::idToString(asset) : std::string();
            c = true;
        }
        return c;
    }
    if (isNumericOption(o)) {
        const int n = std::clamp(static_cast<int>(parseNumbers(o.defaultText).size()), 1, 4);
        std::vector<float> v = parseNumbers(text);
        v.resize(4, 0.0f);
        ImGui::SetNextItemWidth(width);
        const bool integer = o.defaultText.find('.') == std::string::npos && n == 1 &&
                             (o.name == "Capacity" || o.name == "Count" || o.name == "Loop Count" || o.name == "Queue" || o.name == "Points");
        if (integer) {
            int i = static_cast<int>(std::lround(v[0]));
            if (ImGui::DragInt("##n", &i, 1.0f, 0, o.name == "Capacity" ? static_cast<int>(vfx::kMaxCapacity) : 1 << 20)) {
                v[0] = static_cast<float>(std::max(i, 0));
                c = true;
            }
        } else {
            c = ImGui::DragScalarN("##n", ImGuiDataType_Float, v.data(), n, 0.01f, nullptr, nullptr, "%.3g");
        }
        if (c) text = formatNumbers(v.data(), n);
        return c;
    }
    if (o.multiline) return inputString("##t", text, true, ImVec2(width, full ? 180.0f : 60.0f));
    ImGui::SetNextItemWidth(width);
    return inputString("##t", text);
}

// A curve (time 0..1 -> value): a small plot; click to edit the keys.
bool VfxGraphEditor::curveWidget(const char* id, std::string& text, ImVec2 size) {
    bool c = false;
    ImGui::PushID(id);
    std::vector<CurveKey> keys = parseCurve(text);
    float lo = 0.0f, hi = 1.0f;
    for (const CurveKey& k : keys) lo = std::min(lo, k.v), hi = std::max(hi, k.v);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const ImVec2 b(a.x + size.x, a.y + size.y);
    ImGui::InvisibleButton("##plot", size);
    const bool open = ImGui::IsItemClicked();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, eui::color(eui::Role::Canvas), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
    auto plot = [&](ImVec2 min, ImVec2 max, float t, float v) {
        return ImVec2(min.x + t * (max.x - min.x), max.y - (v - lo) / std::max(hi - lo, 1e-4f) * (max.y - min.y));
    };
    const ImVec2 pa(a.x + 2, a.y + 2), pb(b.x - 2, b.y - 2);
    ImVec2 prev = plot(pa, pb, 0, evaluateCurve(keys, 0, true));
    for (int i = 1; i <= 32; ++i) {
        const float t = static_cast<float>(i) / 32.0f;
        const ImVec2 p = plot(pa, pb, t, evaluateCurve(keys, t, true));
        dl->AddLine(prev, p, eui::color(eui::Role::Accent), 1.5f);
        prev = p;
    }
    dl->AddRect(a, b, eui::color(eui::Role::GridMajor), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
    ImGui::SetItemTooltip("%s", tr("Click to edit the curve."));
    if (open) {
        ImGui::OpenPopup("curveEditor");
        curveKey_ = -1;
    }
    if (ImGui::BeginPopup("curveEditor")) {
        pushNormalUi();
        ImGui::TextDisabled("%s", tr("Drag keys; double-click adds one, right-click removes it. X: life (0..1)."));
        const ImVec2 size2(380, 200);
        const ImVec2 ea = ImGui::GetCursorScreenPos(), eb(ea.x + size2.x, ea.y + size2.y);
        ImGui::InvisibleButton("##editor", size2);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* pl = ImGui::GetWindowDrawList();
        pl->AddRectFilled(ea, eb, eui::color(eui::Role::Canvas));
        for (int i = 1; i < 4; ++i) {
            const float x = ea.x + size2.x * static_cast<float>(i) / 4.0f, y = ea.y + size2.y * static_cast<float>(i) / 4.0f;
            pl->AddLine(ImVec2(x, ea.y), ImVec2(x, eb.y), eui::color(eui::Role::Grid));
            pl->AddLine(ImVec2(ea.x, y), ImVec2(eb.x, y), eui::color(eui::Role::Grid));
        }
        // a stable range while dragging
        const float rlo = std::min(0.0f, lo), rhi = std::max(1.0f, hi) + (hi > 1.0f ? (hi - rlo) * 0.15f : 0.0f);
        auto toScreenK = [&](float t, float v) { return ImVec2(ea.x + t * size2.x, eb.y - (v - rlo) / std::max(rhi - rlo, 1e-4f) * size2.y); };
        auto fromScreen = [&](ImVec2 p, float& t, float& v) {
            t = std::clamp((p.x - ea.x) / size2.x, 0.0f, 1.0f);
            v = rlo + (eb.y - p.y) / size2.y * (rhi - rlo);
        };
        ImVec2 last = toScreenK(0, evaluateCurve(keys, 0, true));
        for (int i = 1; i <= 96; ++i) {
            const float t = static_cast<float>(i) / 96.0f;
            const ImVec2 p = toScreenK(t, evaluateCurve(keys, t, true));
            pl->AddLine(last, p, eui::color(eui::Role::Accent), 2.0f);
            last = p;
        }
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        int hot = -1;
        for (size_t i = 0; i < keys.size(); ++i) {
            const ImVec2 p = toScreenK(keys[i].t, keys[i].v);
            const bool near = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y) < 64.0f;
            if (near) hot = static_cast<int>(i);
            pl->AddCircleFilled(p, near || curveKey_ == static_cast<int>(i) ? 6.0f : 4.5f, eui::color(eui::Role::Highlight));
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) curveKey_ = hot;
        if (curveKey_ >= 0 && curveKey_ < static_cast<int>(keys.size()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0) && ImGui::IsItemActive()) {
            fromScreen(mouse, keys[static_cast<size_t>(curveKey_)].t, keys[static_cast<size_t>(curveKey_)].v);
            c = true;
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hot < 0) {
            CurveKey k;
            fromScreen(mouse, k.t, k.v);
            keys.push_back(k);
            c = true;
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hot >= 0 && keys.size() > 1) {
            keys.erase(keys.begin() + hot);
            curveKey_ = -1;
            c = true;
        }
        char range[64];
        std::snprintf(range, sizeof range, "%.2g .. %.2g", static_cast<double>(rlo), static_cast<double>(rhi));
        pl->AddText(ImVec2(ea.x + 4, ea.y + 2), eui::color(eui::Role::TextDim), range);
        if (curveKey_ >= 0 && curveKey_ < static_cast<int>(keys.size())) {
            ImGui::SetNextItemWidth(size2.x);
            c |= ImGui::DragFloat2("##key", &keys[static_cast<size_t>(curveKey_)].t, 0.005f, 0.0f, 0.0f, "%.3f");
        }
        // presets
        struct Preset {
            const char* name;
            const char* text;
        };
        static const Preset presets[] = {{"Fade out", "0:1, 1:0"},     {"Fade in", "0:0, 1:1"},          {"In and out", "0:0, 0.2:1, 0.8:1, 1:0"},
                                         {"Pop", "0:0, 0.1:1.2, 0.25:1, 1:0.6"}, {"Bell", "0:0, 0.5:1, 1:0"}, {"Constant", "0:1, 1:1"}};
        for (const Preset& p : presets) {
            if (&p != presets) ImGui::SameLine();
            if (me::editor::ui::smallButton(tr(p.name))) {
                keys = parseCurve(p.text);
                c = true;
            }
        }
        std::string raw = c ? formatCurve(keys) : text;
        ImGui::SetNextItemWidth(size2.x);
        if (inputString("##raw", raw, false, ImVec2(0, 0), ImGuiInputTextFlags_EnterReturnsTrue)) {
            text = formatCurve(parseCurve(raw));
            popNormalUi();
            ImGui::EndPopup();
            ImGui::PopID();
            return true;
        }
        popNormalUi();
        ImGui::EndPopup();
    }
    if (c) text = formatCurve(keys);
    ImGui::PopID();
    return c;
}

// A gradient (time 0..1 -> color + alpha): a bar; click to edit the keys.
bool VfxGraphEditor::gradientWidget(const char* id, std::string& text, ImVec2 size) {
    bool c = false;
    ImGui::PushID(id);
    std::vector<GradientKey> keys = parseGradient(text);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##bar", size);
    const bool open = ImGui::IsItemClicked();
    drawGradient(ImGui::GetWindowDrawList(), keys, a, ImVec2(a.x + size.x, a.y + size.y));
    ImGui::SetItemTooltip("%s", tr("Click to edit the gradient."));
    if (open) {
        ImGui::OpenPopup("gradientEditor");
        gradientKey_ = 0;
    }
    if (ImGui::BeginPopup("gradientEditor")) {
        pushNormalUi();
        ImGui::TextDisabled("%s", tr("Click a marker to edit it, drag to move; double-click the bar adds a key."));
        const ImVec2 size2(380, 34);
        const ImVec2 ea = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##editbar", ImVec2(size2.x, size2.y + 14));
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* pl = ImGui::GetWindowDrawList();
        drawGradient(pl, keys, ea, ImVec2(ea.x + size2.x, ea.y + size2.y));
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        int hot = -1;
        for (size_t i = 0; i < keys.size(); ++i) {
            const float x = ea.x + keys[i].t * size2.x;
            const ImVec2 tip(x, ea.y + size2.y);
            const bool sel = gradientKey_ == static_cast<int>(i);
            if (std::abs(mouse.x - x) < 6 && mouse.y > ea.y + size2.y - 4 && mouse.y < ea.y + size2.y + 16) hot = static_cast<int>(i);
            pl->AddTriangleFilled(tip, ImVec2(x - 6, tip.y + 12), ImVec2(x + 6, tip.y + 12), toColor(keys[i].c));
            pl->AddTriangle(tip, ImVec2(x - 6, tip.y + 12), ImVec2(x + 6, tip.y + 12), sel ? eui::color(eui::Role::Highlight) : eui::color(eui::Role::Handle), sel ? 2.0f : 1.0f);
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hot >= 0) gradientKey_ = hot;
        if (gradientKey_ >= 0 && gradientKey_ < static_cast<int>(keys.size()) && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1)) {
            keys[static_cast<size_t>(gradientKey_)].t = std::clamp((mouse.x - ea.x) / size2.x, 0.0f, 1.0f);
            c = true;
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hot < 0) {
            GradientKey k;
            k.t = std::clamp((mouse.x - ea.x) / size2.x, 0.0f, 1.0f);
            evaluateGradient(keys, k.t, k.c);
            keys.push_back(k);
            gradientKey_ = static_cast<int>(keys.size()) - 1;
            c = true;
        }
        if (gradientKey_ >= 0 && gradientKey_ < static_cast<int>(keys.size())) {
            GradientKey& k = keys[static_cast<size_t>(gradientKey_)];
            ImGui::SetNextItemWidth(size2.x - 80);
            c |= ImGui::ColorEdit4(tr("Color"), k.c, ImGuiColorEditFlags_AlphaBar);
            ImGui::SetNextItemWidth(size2.x - 80);
            c |= ImGui::SliderFloat(tr("Time"), &k.t, 0.0f, 1.0f);
            if (keys.size() > 1 && me::editor::ui::button(tr("Remove key"))) {
                keys.erase(keys.begin() + gradientKey_);
                gradientKey_ = 0;
                c = true;
            }
        }
        std::string raw = c ? formatGradient(keys) : text;
        ImGui::SetNextItemWidth(size2.x);
        if (inputString("##raw", raw, false, ImVec2(0, 0), ImGuiInputTextFlags_EnterReturnsTrue)) {
            text = formatGradient(parseGradient(raw));
            popNormalUi();
            ImGui::EndPopup();
            ImGui::PopID();
            return true;
        }
        popNormalUi();
        ImGui::EndPopup();
    }
    if (c) {
        // keys stay sorted by time; the edited one keeps the selection
        const float t = gradientKey_ >= 0 && gradientKey_ < static_cast<int>(keys.size()) ? keys[static_cast<size_t>(gradientKey_)].t : -1.0f;
        std::stable_sort(keys.begin(), keys.end(), [](const GradientKey& x, const GradientKey& y) { return x.t < y.t; });
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i].t == t) gradientKey_ = static_cast<int>(i);
        text = formatGradient(keys);
    }
    ImGui::PopID();
    return c;
}

// ==================================================================================== preview

void VfxGraphEditor::drawPreviewPanel(ImVec2 canvasMin, ImVec2 canvasMax) {
    const float w = previewWidth_, h = previewWidth_ * 0.75f;
    const ImVec2 at(canvasMax.x - w - 12, canvasMin.y + 34);
    if (at.x < canvasMin.x + 40 || at.y + h + 90 > canvasMax.y) return;
    ::me::editor::UndoService::Ignore previewOptions;  // how the preview plays and looks: not the effect
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(at.x - 6, at.y - 28), ImVec2(at.x + w + 6, at.y + h + 88), eui::color(eui::Role::NodeBack, 0.94f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Popup));
    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y - 24));
    ImGui::TextUnformatted(tr("Preview"));
    ImGui::SetCursorScreenPos(ImVec2(at.x + w - 46, at.y - 25));  // SameLine(x) counts from the canvas, not from here
    if (me::editor::ui::smallButton("-")) previewWidth_ = std::max(220.0f, previewWidth_ - 60);
    ImGui::SetItemTooltip("%s", tr("Smaller preview"));
    ImGui::SameLine();
    if (me::editor::ui::smallButton("+")) previewWidth_ = std::min(900.0f, previewWidth_ + 60);
    ImGui::SetItemTooltip("%s", tr("Bigger preview"));
    ImGui::SetCursorScreenPos(at);
    if (previewReady_) preview_.draw(ImVec2(w, h));
    else ImGui::Dummy(ImVec2(w, h));
    if (resultValid_ && !result_.ok) {
        dl->AddRectFilled(at, ImVec2(at.x + w, at.y + 22), eui::hueFill(eui::Hue::Red, 0.86f));
        dl->AddText(ImVec2(at.x + 6, at.y + 3), eui::color(eui::Role::OnFill), tr("errors: showing the last working version"));
    }
    const render::SceneRenderer::EffectStats st = preview_.stats();
    char stats[96];
    std::snprintf(stats, sizeof stats, "%u particles  %u lights", st.particles, st.lights);
    dl->AddText(ImVec2(at.x + 6, at.y + h - 20), eui::color(eui::Role::PictureText, 0.86f), stats);

    ImGui::SetCursorScreenPos(ImVec2(at.x, at.y + h + 4));
    if (me::editor::ui::smallButton(preview_.playing ? tr("Pause") : tr("Play"))) preview_.playing = !preview_.playing;
    ImGui::SameLine();
    if (me::editor::ui::smallButton(tr("Restart"))) {
        preview_.stopped = false;
        preview_.restart();
    }
    ImGui::SameLine();
    if (me::editor::ui::smallButton(preview_.stopped ? tr("Start spawning") : tr("Stop spawning"))) preview_.stopped = !preview_.stopped;
    ImGui::SetItemTooltip("%s", tr("Sends OnStop / OnPlay: spawning stops, living particles finish their life."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(60.0f, w - ImGui::GetCursorScreenPos().x + at.x));
    ImGui::SliderFloat("##rate", &preview_.playRate, 0.0f, 3.0f, tr("speed %.2f"));
    ImGui::SetCursorScreenPos(ImVec2(at.x, ImGui::GetCursorScreenPos().y));
    bool night = !preview_.lightsOn;
    if (ImGui::Checkbox(tr("Night"), &night)) preview_.lightsOn = !night;
    ImGui::SetItemTooltip("%s", tr("No sun, dark exposure: emission and particle lights stand out."));
    ImGui::SameLine();
    ImGui::Checkbox(tr("Ground"), &preview_.ground);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Move"), &preview_.moving);
    ImGui::SetItemTooltip("%s", tr("The effect circles around: see world-space trails and spawning per distance."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::SliderFloat("##bloom", &preview_.bloom, 0.0f, 1.0f, tr("bloom %.2f"));
    // events: the names of the graph's Event contexts
    ImGui::SetCursorScreenPos(ImVec2(at.x, ImGui::GetCursorScreenPos().y));
    std::vector<std::string> events;
    for (const Node& n : graph().nodes)
        if (contextKind(n.type) == ContextKind::Event) {
            auto it = n.texts.find("Name");
            const std::string name = it != n.texts.end() ? it->second : std::string("OnPlay");
            if (std::find(events.begin(), events.end(), name) == events.end()) events.push_back(name);
        }
    if (std::find(events.begin(), events.end(), "OnPlay") == events.end()) events.insert(events.begin(), "OnPlay");
    ImGui::SetNextItemWidth(w - 110);
    if (ImGui::BeginCombo("##event", eventName_.c_str())) {
        for (const std::string& e : events)
            if (ImGui::Selectable(e.c_str(), e == eventName_)) eventName_ = e;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (me::editor::ui::smallButton(tr("Send event"))) preview_.sendEvent(eventName_);
    ImGui::SetItemTooltip("%s", tr("Like VisualEffects.SendEvent in C#: starts Spawn contexts listening to it or spawns into Initialize."));
}

void VfxGraphEditor::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex, float time) {
    if (previewReady_) preview_.renderOffscreen(cmd, frameIndex, time);
}

void VfxGraphEditor::drawCodeWindow() {
    if (!showCode_) return;
    ImGui::SetNextWindowSize(ImVec2(820, 680), ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Generated code")) + ": " + name_ + windowId_ + "code";
    if (ImGui::Begin(title.c_str(), &showCode_)) {
        if (result_.files.empty()) {
            ImGui::TextDisabled("%s", tr("Nothing generated yet (see the errors)."));
        } else {
            codeFile_ = std::clamp(codeFile_, 0, static_cast<int>(result_.files.size()) - 1);
            ImGui::SetNextItemWidth(260);
            if (ImGui::BeginCombo(tr("File"), result_.files[static_cast<size_t>(codeFile_)].name.c_str())) {
                for (size_t i = 0; i < result_.files.size(); ++i)
                    if (ImGui::Selectable(result_.files[i].name.c_str(), static_cast<int>(i) == codeFile_)) codeFile_ = static_cast<int>(i);
                ImGui::EndCombo();
            }
            const std::string& source = result_.files[static_cast<size_t>(codeFile_)].source;
            ImGui::SameLine();
            if (me::editor::ui::button(tr("Copy"))) ImGui::SetClipboardText(source.c_str());
            ImGui::SameLine();
            editor::ui::hint(tr("Slang; the engine's VFX library is packages/me.render.universal/shaders/lib/me_vfx*.slang."));
            ImGui::PushFont(ImGui::GetIO().Fonts->Fonts.Size > 1 ? ImGui::GetIO().Fonts->Fonts[1] : nullptr, 0.0f);
            std::string text = source;
            ImGui::InputTextMultiline("##code", text.data(), text.size() + 1, ImVec2(-1, -1), ImGuiInputTextFlags_ReadOnly);
            ImGui::PopFont();
        }
    }
    ImGui::End();
}

void VfxGraphEditor::drawClosePrompt() {
    const std::string id = std::string(tr("Unsaved visual effect")) + windowId_ + "close";
    if (closePrompt_) {
        ImGui::OpenPopup(id.c_str());
        closePrompt_ = false;
    }
    if (ImGui::BeginPopupModal(id.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(trf("Save the changes to {}?", name_).c_str());
        if (me::editor::ui::button(tr("Save"), me::editor::ui::Icon::None, nullptr, false, 110)) {
            if (save()) open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (me::editor::ui::button(tr("Don't save"), me::editor::ui::Icon::None, nullptr, false, 110)) {
            open_ = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (me::editor::ui::button(tr("Cancel"), me::editor::ui::Icon::None, nullptr, false, 110)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

}  // namespace me::vfxgraph
