// The UI Builder's inspector: an element's content, layout (with the anchor presets), style per
// state, bindings, events, reactions and navigation; the document's settings; style sheets.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

#include <imgui_internal.h>

#include "UiBuilder.h"
#include "me/core/Performance.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/PlaySession.h"
#include "me/ui/UiExpression.h"
#include "me/world/World.h"

namespace me::editor {

using namespace me::ui;

// ============================================================================ widgets

namespace uib {

namespace {
int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}
}  // namespace

bool inputText(const char* label, std::string& value, const char* hint) {
    return ImGui::InputTextWithHint(label, hint ? hint : "", value.data(), value.capacity() + 1, ImGuiInputTextFlags_CallbackResize, resizeCallback,
                                    &value);
}

bool inputMultiline(const char* label, std::string& value, float height) {
    return ImGui::InputTextMultiline(label, value.data(), value.capacity() + 1, ImVec2(-FLT_MIN, height), ImGuiInputTextFlags_CallbackResize,
                                     resizeCallback, &value);
}

bool assetField(EditorContext& context, const char* label, AssetId& id, AssetType type) {
    // an image may also be a render texture: what a camera draws (a minimap, a monitor)
    auto takes = [type](AssetType t) { return t == type || (type == AssetType::Texture && t == AssetType::RenderTexture); };
    ImGui::PushID(label);
    bool changed = false;
    const AssetInfo* info = id ? context.assets().find(id) : nullptr;
    const std::string shown = id == 0 ? std::string(tr("None")) : info ? pathToUtf8(info->path.filename()) : std::string(tr("(file missing)"));
    const float clear = id ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x : 0.0f;
    if (ui::button(shown.c_str(), ui::Icon::None, nullptr, false, std::max(40.0f, ImGui::GetContentRegionAvail().x - clear))) ImGui::OpenPopup("pick");
    if (ImGui::IsItemHovered() && info) ImGui::SetTooltip("%s", info->relative.c_str());
    if (ImGui::BeginDragDropTarget()) {  // a file dragged from the Project window
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId dropped;
            std::memcpy(&dropped, p->Data, sizeof(dropped));
            const AssetInfo* di = context.assets().find(dropped);
            if (di && takes(di->type)) {
                id = dropped;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (id) {
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) {
            id = 0;
            changed = true;
        }
    }
    if (ImGui::BeginPopup("pick")) {
        static char filter[64] = "";
        ImGui::SetNextItemWidth(260);
        ImGui::InputTextWithHint("##filter", tr("Search"), filter, sizeof(filter));
        if (ImGui::BeginChild("##list", ImVec2(320, 260))) {
            std::vector<const AssetInfo*> list;
            for (const AssetInfo* a : context.assets().all())
                if (takes(a->type) && (filter[0] == 0 || a->relative.find(filter) != std::string::npos)) list.push_back(a);
            std::sort(list.begin(), list.end(), [](const AssetInfo* a, const AssetInfo* b) { return a->relative < b->relative; });
            if (ImGui::Selectable(tr("None"), id == 0)) {
                id = 0;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            for (const AssetInfo* a : list)
                if (ImGui::Selectable(a->relative.c_str(), a->id == id)) {
                    id = a->id;
                    changed = true;
                    ImGui::CloseCurrentPopup();
                }
            if (list.empty()) ImGui::TextDisabled("%s", tr("No such files in the project"));
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool colorEdit(const char* label, Color& c) {
    float v[4] = {c.r, c.g, c.b, c.a};
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (!ImGui::ColorEdit4(label, v, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_Uint8)) return false;
    c = {v[0], v[1], v[2], v[3]};
    return true;
}

}  // namespace uib

// ============================================================================ panels

namespace {

// A titled group of properties.
bool section(const char* title, ui::Icon icon, bool defaultOpen = true) {
    ImGui::Spacing();
    return editor::ui::sectionHeader(title, icon, nullptr, defaultOpen, 0, false).open;
}

bool checkbox(const char* label, bool& v, const char* tooltip = nullptr) {
    editor::ui::propertyRow(label, tooltip);
    return ImGui::Checkbox((std::string("##") + label).c_str(), &v);
}

bool dragFloat(const char* label, float& v, float speed = 1.0f, float lo = -1e6f, float hi = 1e6f, const char* fmt = "%.1f", const char* tooltip = nullptr) {
    editor::ui::propertyRow(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    return ImGui::DragFloat((std::string("##") + label).c_str(), &v, speed, lo, hi, fmt);
}

bool dragVec2(const char* label, Vec2& v, float speed = 1.0f, const char* fmt = "%.1f", const char* tooltip = nullptr, float lo = -1e6f, float hi = 1e6f) {
    editor::ui::propertyRow(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    float f[2] = {v.x, v.y};
    if (!ImGui::DragFloat2((std::string("##") + label).c_str(), f, speed, lo, hi, fmt)) return false;
    v = {f[0], f[1]};
    return true;
}

bool dragEdges(const char* label, Edges& e, const char* tooltip = nullptr) {
    editor::ui::propertyRow(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    float f[4] = {e.left, e.top, e.right, e.bottom};
    if (!ImGui::DragFloat4((std::string("##") + label).c_str(), f, 0.5f, 0.0f, 10000.0f, "%.0f")) return false;
    e = {f[0], f[1], f[2], f[3]};
    return true;
}

template <class E>
bool enumCombo(const char* label, E& value, const char* const* names, int count, const char* tooltip = nullptr) {
    editor::ui::propertyRow(label, tooltip);
    ImGui::SetNextItemWidth(-FLT_MIN);
    int v = static_cast<int>(value);
    bool changed = false;
    if (ImGui::BeginCombo((std::string("##") + label).c_str(), v >= 0 && v < count ? tr(names[v]) : "?")) {
        for (int i = 0; i < count; ++i)
            if (ImGui::Selectable(tr(names[i]), i == v)) {
                value = static_cast<E>(i);
                changed = true;
            }
        ImGui::EndCombo();
    }
    return changed;
}

// A name from a list, or typed.
bool nameCombo(const char* label, std::string& value, const std::vector<std::string>& names, const char* none = nullptr) {
    ImGui::PushID(label);
    bool changed = false;
    const float button = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemInnerSpacing.x));
    std::string v = value;
    if (uib::inputText("##text", v, none)) {
        value = v;
        changed = true;
    }
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ImGui::ArrowButton("##pick", ImGuiDir_Down)) ImGui::OpenPopup("names");
    if (ImGui::BeginPopup("names")) {
        if (none && ImGui::Selectable(none, value.empty())) {
            value.clear();
            changed = true;
        }
        for (const std::string& n : names)
            if (ImGui::Selectable(n.c_str(), n == value)) {
                value = n;
                changed = true;
            }
        if (names.empty()) ImGui::TextDisabled("%s", tr("Nothing to choose from yet"));
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

void allNames(const ElementDesc& e, std::vector<std::string>& out) {
    if (!e.name.empty()) out.push_back(e.name);
    for (const ElementDesc& c : e.children) allNames(c, out);
}

// Validation shown under a binding field.
void expressionStatus(const std::string& text, bool isTemplate) {
    if (text.empty()) return;
    std::string err;
    bool ok;
    if (isTemplate) {
        TextTemplate t;
        ok = t.parse(text, &err);
    } else {
        Expression e;
        ok = e.parse(text, &err);
    }
    if (!ok) ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Bad), "%s", err.c_str());
}

const char* const kContainerNames[] = {TR_NOOP("Free (anchors)"), TR_NOOP("Row"), TR_NOOP("Column"), TR_NOOP("Grid"), TR_NOOP("Wrap")};
const char* const kAlignNames[] = {TR_NOOP("Start"), TR_NOOP("Center"), TR_NOOP("End"), TR_NOOP("Stretch"), TR_NOOP("Container's")};
const char* const kJustifyNames[] = {TR_NOOP("Start"), TR_NOOP("Center"), TR_NOOP("End"), TR_NOOP("Space between"), TR_NOOP("Space around")};
const char* const kImageModeNames[] = {TR_NOOP("Stretch"), TR_NOOP("9-slice"), TR_NOOP("Fit"), TR_NOOP("Fill")};
const char* const kTextAlignNames[] = {TR_NOOP("Left"), TR_NOOP("Center"), TR_NOOP("Right")};
const char* const kVerticalNames[] = {TR_NOOP("Top"), TR_NOOP("Middle"), TR_NOOP("Bottom")};
const char* const kActionNames[] = {TR_NOOP("Send event"),   TR_NOOP("Show"),         TR_NOOP("Hide"),     TR_NOOP("Show / hide"),
                                    TR_NOOP("Add class"),    TR_NOOP("Remove class"), TR_NOOP("Toggle class"), TR_NOOP("Flash class"),
                                    TR_NOOP("Set text"),     TR_NOOP("Set variable"), TR_NOOP("Focus"),    TR_NOOP("Close document"),
                                    TR_NOOP("Play animation"), TR_NOOP("Stop animation")};
static_assert(std::size(kActionNames) == static_cast<size_t>(ActionKind::Count));
const char* const kEasingNames[] = {TR_NOOP("Linear"),   TR_NOOP("Slow start"), TR_NOOP("Slow end"),    TR_NOOP("Slow start and end"),
                                    TR_NOOP("Pull back"), TR_NOOP("Overshoot"),  TR_NOOP("Bounce"),      TR_NOOP("Spring")};
static_assert(std::size(kEasingNames) == static_cast<size_t>(Easing::Count));
const char* const kMaskNames[] = {TR_NOOP("None"), TR_NOOP("Rounded corners"), TR_NOOP("Ellipse"), TR_NOOP("Polygon"), TR_NOOP("Image")};
static_assert(std::size(kMaskNames) == static_cast<size_t>(MaskShape::Count));

const char* const kJoystickNames[] = {TR_NOOP("Fixed"), TR_NOOP("Where the finger lands"), TR_NOOP("Follows the finger")};
static_assert(std::size(kJoystickNames) == static_cast<size_t>(JoystickMode::Count));

// The project's input actions ("Player/Jump"), with their types ("button", "axis", "vector2").
std::vector<std::pair<std::string, std::string>> inputActions(EditorContext& context) {
    std::vector<std::pair<std::string, std::string>> out;
    const nlohmann::json* input = context.projectSettings().findSection("Input");
    if (!input || !input->is_object()) return out;
    const auto maps = input->find("maps");
    if (maps == input->end() || !maps->is_array()) return out;
    for (const auto& map : *maps) {
        if (!map.is_object() || !map.contains("actions") || !map["actions"].is_array()) continue;
        for (const auto& action : map["actions"])
            if (action.is_object()) out.emplace_back(map.value("name", "") + "/" + action.value("name", ""), action.value("type", "button"));
    }
    return out;
}

// Outlines to start a polygon mask from (0..1 of the element, from its top-left corner).
std::vector<Vec2> regularPolygon(int corners, float innerRadius = 0.0f) {
    std::vector<Vec2> out;
    const int n = innerRadius > 0.0f ? corners * 2 : corners;
    for (int i = 0; i < n; ++i) {
        const float a = -1.5707963f + 6.2831853f * static_cast<float>(i) / static_cast<float>(n);  // the first corner at the top
        const float r = innerRadius > 0.0f && (i % 2) ? innerRadius : 0.5f;
        out.push_back({0.5f + std::cos(a) * r, 0.5f + std::sin(a) * r});
    }
    return out;
}
const char* const kStateLabels[] = {TR_NOOP("Normal"), TR_NOOP("Hover"), TR_NOOP("Pressed"), TR_NOOP("Focused"), TR_NOOP("Disabled"), TR_NOOP("Selected")};

}  // namespace

struct BuilderPanels {
    UiBuilder& b;
    std::vector<std::string> names;   // element names (targets)
    std::vector<std::string> tokens;  // color tokens
    std::vector<std::string> classes; // known classes
    std::vector<std::string> events;  // event types of the viewed play world
    std::vector<std::string> animations;  // the document's, its style sheets' and the built-in ones

    explicit BuilderPanels(UiBuilder& builder) : b(builder) {
        if (b.mode_ == UiBuilder::Mode::Document) {
            allNames(b.doc_.root, names);
            for (const auto& [k, c] : b.doc_.tokens) tokens.push_back(k);
            for (const StyleClass& c : b.doc_.classes) classes.push_back(c.name);
            for (AssetId id : b.doc_.styleSheets)
                if (auto sheet = UiAssets::instance().styleSheet(id)) {
                    for (const auto& [k, c] : sheet->tokens) tokens.push_back(k);
                    for (const StyleClass& c : sheet->classes) classes.push_back(c.name);
                }
        } else {
            for (const auto& [k, c] : b.sheet_.tokens) tokens.push_back(k);
            for (const StyleClass& c : b.sheet_.classes) classes.push_back(c.name);
        }
        if (b.mode_ == UiBuilder::Mode::Document) {
            for (const AnimationDesc& a : b.doc_.animations) animations.push_back(a.name);
            for (AssetId id : b.doc_.styleSheets)
                if (auto sheet = UiAssets::instance().styleSheet(id))
                    for (const AnimationDesc& a : sheet->animations) animations.push_back(a.name);
        } else {
            for (const AnimationDesc& a : b.sheet_.animations) animations.push_back(a.name);
        }
        for (const std::string& n : builtinAnimationNames()) animations.push_back(n);
        std::sort(animations.begin(), animations.end());
        animations.erase(std::unique(animations.begin(), animations.end()), animations.end());
        std::sort(tokens.begin(), tokens.end());
        tokens.erase(std::unique(tokens.begin(), tokens.end()), tokens.end());
        std::sort(classes.begin(), classes.end());
        classes.erase(std::unique(classes.begin(), classes.end()), classes.end());
        if (World* w = b.context_.playSession() ? b.context_.viewedWorld() : nullptr)
            for (size_t i = 0; i < w->events().typeCount(); ++i) events.push_back(w->events().type(static_cast<uint32_t>(i)).layout.name);
        auto collect = [&](const std::vector<ActionDesc>& list) {
            for (const ActionDesc& a : list)
                if (a.kind == ActionKind::Emit && !a.value.empty()) events.push_back(a.value);
        };
        std::vector<const ElementDesc*> stack{&b.doc_.root};
        while (!stack.empty()) {
            const ElementDesc* e = stack.back();
            stack.pop_back();
            collect(e->onClick);
            collect(e->onChange);
            collect(e->onSubmit);
            for (const ReactionDesc& r : e->reactions) events.push_back(r.event);
            for (const ElementDesc& c : e->children) stack.push_back(&c);
        }
        std::sort(events.begin(), events.end());
        events.erase(std::unique(events.begin(), events.end()), events.end());
    }

    void changed() { b.markChanged(); }

    // ---------------------------------------------------------------- charts
    bool chartColor(const char* label, ColorValue& value) {
        std::optional<ColorValue> v;
        if (!value.token.empty() || value.color.a > 0.0f) v = value;
        if (!colorProp(label, v, nullptr)) return false;
        value = v ? *v : ColorValue{};
        return true;
    }

    // A Chart: its kind, series (bound to a statistic / metric by name, or filled by code), range,
    // thresholds and what it shows.
    bool chartProps(ChartDesc& ch) {
        static const char* const kKinds[] = {"Line", "Area", "Bars", "Stacked bars", "Histogram", "Sparkline"};
        static const char* const kRanges[] = {"Automatic", "Fixed", "Automatic, at least"};
        bool c = enumCombo(tr("Chart"), ch.kind, kKinds, 6, tr("Line, area, a bar per value, stacked bars (parts of a whole), a histogram, a small sparkline"));
        std::vector<std::string> metrics;
        for (uint32_t i = 0; i < perf::count(); ++i) metrics.emplace_back(perf::info(static_cast<perf::MetricId>(i)).name);
        editor::ui::propertyRow(tr("Series"), tr("Each one a line, bars or a part of stacked bars. Source: a performance statistic or a metric "
                                                 "of the game by name (filled every frame); empty: game code fills it (chart.Series(\"Name\").Push)"));
        if (ui::button(tr("Add series"), ui::Icon::Plus)) {
            ch.series.push_back({trf("Series {}", ch.series.size() + 1), "", {}});
            c = true;
        }
        int remove = -1;
        for (size_t k = 0; k < ch.series.size(); ++k) {
            ChartSeriesDesc& s = ch.series[k];
            ImGui::PushID(static_cast<int>(k));
            editor::ui::propertyRow(trf("Series {}", k + 1).c_str());
            ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4));
            c |= uib::inputText("##name", s.name, tr("Name (legend, code)"));
            ImGui::SameLine(0, 4);
            if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) remove = static_cast<int>(k);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Remove the series"));
            editor::ui::propertyRow(tr("Source"), tr("A statistic (Frame time, FPS, Ping, ...) or a metric registered by a package or the game"));
            c |= nameCombo("##source", s.source, metrics, tr("(from code)"));
            c |= chartColor(tr("Color"), s.color);
            ImGui::PopID();
        }
        if (remove >= 0) {
            ch.series.erase(ch.series.begin() + remove);
            c = true;
        }
        c |= enumCombo(tr("Range"), ch.range, kRanges, 3, tr("Automatic: the visible values; Fixed: Min .. Max; at least: automatic but up to Max at least"));
        if (ch.range != ChartRange::Auto) {
            c |= dragFloat(tr("Min"), ch.min, 0.1f, -1e9f, 1e9f, "%.2f");
            c |= dragFloat(tr("Max"), ch.max, 0.1f, -1e9f, 1e9f, "%.2f");
        }
        editor::ui::propertyRow(tr("Thresholds"), tr("Lines at values (16.7 ms = 60 FPS); with Color by threshold bars over a line take its color"));
        if (ui::button(tr("Add threshold"), ui::Icon::Plus)) {
            ch.thresholds.push_back({ch.thresholds.empty() ? 16.7f : ch.thresholds.back().value * 2.0f, {}, ""});
            c = true;
        }
        remove = -1;
        for (size_t k = 0; k < ch.thresholds.size(); ++k) {
            ChartThresholdDesc& t = ch.thresholds[k];
            ImGui::PushID(1000 + static_cast<int>(k));
            editor::ui::propertyRow(trf("Threshold {}", k + 1).c_str());
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.4f);
            c |= ImGui::DragFloat("##v", &t.value, 0.1f, -1e9f, 1e9f, "%.2f");
            ImGui::SameLine(0, 4);
            ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4));
            c |= uib::inputText("##label", t.label, tr("Label"));
            ImGui::SameLine(0, 4);
            if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) remove = static_cast<int>(k);
            c |= chartColor(tr("Color"), t.color);
            ImGui::PopID();
        }
        if (remove >= 0) {
            ch.thresholds.erase(ch.thresholds.begin() + remove);
            c = true;
        }
        c |= checkbox(tr("Color by threshold"), ch.colorByThreshold, tr("Bars and lines in the color of the highest threshold they pass ($chartGood / $chartWarn / $chartBad)"));
        editor::ui::propertyRow(tr("Window"), tr("How many values are shown: the newest on the right, older ones slide left"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        c |= ImGui::DragInt("##window", &ch.window, 1.0f, 2, 1024);
        if (ch.kind == ChartKind::Histogram) {
            editor::ui::propertyRow(tr("Bins"));
            ImGui::SetNextItemWidth(-FLT_MIN);
            c |= ImGui::DragInt("##bins", &ch.bins, 0.2f, 1, 256);
        }
        c |= checkbox(tr("Grid"), ch.grid);
        c |= checkbox(tr("Axis labels"), ch.axisLabels);
        c |= checkbox(tr("Legend"), ch.legend, tr("Series names and their newest values"));
        c |= checkbox(tr("Value under the pointer"), ch.hoverValue);
        editor::ui::propertyRow(tr("Unit"), tr("After the values (ms, B, %); empty: the bound metric's"));
        c |= uib::inputText("##unit", ch.unit);
        c |= dragFloat(tr("Line width"), ch.lineWidth, 0.05f, 0.5f, 8.0f, "%.1f");
        return c;
    }

    // ---------------------------------------------------------------- style
    bool colorProp(const char* label, std::optional<ColorValue>& v, const Color* inherited) {
        bool on = v.has_value();
        ImGui::PushID(label);
        editor::ui::propertyRow(label);
        bool c = false;
        if (ImGui::Checkbox("##on", &on)) {
            if (on) v = ColorValue{inherited ? *inherited : Color{1, 1, 1, 1}, ""};
            else v.reset();
            c = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Set here (otherwise it comes from the classes and the type)"));
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        const float tokenW = ImGui::GetFrameHeight();
        ImGui::BeginDisabled(!on);
        if (v && !v->token.empty()) {
            ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - tokenW - 4));
            ImGui::LabelText("##token", "$%s", v->token.c_str());
        } else {
            Color shown = v ? v->color : inherited ? *inherited : Color{};
            ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - tokenW - 4));
            float f[4] = {shown.r, shown.g, shown.b, shown.a};
            if (ImGui::ColorEdit4("##c", f, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_Uint8) && v) {
                v->color = {f[0], f[1], f[2], f[3]};
                c = true;
            }
        }
        ImGui::SameLine(0, 4);
        if (ui::button("$", ui::Icon::None, nullptr, false, tokenW)) ImGui::OpenPopup("tokens");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Use a color token of the document or its style sheets (one place to change a theme)"));
        if (ImGui::BeginPopup("tokens")) {
            if (ImGui::Selectable(tr("A color of its own"), v && v->token.empty())) {
                v = ColorValue{v ? v->color : Color{1, 1, 1, 1}, ""};
                c = true;
            }
            for (const std::string& t : tokens)
                if (ImGui::Selectable(("$" + t).c_str(), v && v->token == t)) {
                    v = ColorValue{{}, t};
                    c = true;
                }
            if (tokens.empty()) ImGui::TextDisabled("%s", tr("No tokens: add them in the document settings or a style sheet"));
            ImGui::EndPopup();
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        return c;
    }

    template <class T, class Edit>
    bool optionalProp(const char* label, std::optional<T>& v, T fallback, Edit edit) {
        ImGui::PushID(label);
        editor::ui::propertyRow(label);
        bool on = v.has_value();
        bool c = false;
        if (ImGui::Checkbox("##on", &on)) {
            if (on) v = fallback;
            else v.reset();
            c = true;
        }
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::BeginDisabled(!on);
        T value = v ? *v : fallback;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (edit(value) && v) {
            v = value;
            c = true;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
        return c;
    }

    bool floatProp(const char* label, std::optional<float>& v, float fallback, float speed, float lo, float hi, const char* fmt = "%.1f") {
        return optionalProp<float>(label, v, fallback, [&](float& x) { return ImGui::DragFloat("##v", &x, speed, lo, hi, fmt); });
    }

    template <class E>
    bool enumProp(const char* label, std::optional<E>& v, E fallback, const char* const* names, int count) {
        return optionalProp<E>(label, v, fallback, [&](E& x) {
            int i = static_cast<int>(x);
            bool c = false;
            if (ImGui::BeginCombo("##v", tr(names[i]))) {
                for (int k = 0; k < count; ++k)
                    if (ImGui::Selectable(tr(names[k]), k == i)) {
                        x = static_cast<E>(k);
                        c = true;
                    }
                ImGui::EndCombo();
            }
            return c;
        });
    }

    // Every property of a style (one state). `r`: what the element resolves to now (shown for unset ones).
    bool styleEditor(StyleProps& s, const ResolvedStyle* r) {
        const ResolvedStyle def;
        const ResolvedStyle& in = r ? *r : def;
        bool c = false;
        if (!editor::ui::beginProperties("##style")) return false;
        c |= colorProp(tr("Background"), s.background, &in.background);
        c |= colorProp(tr("Border color"), s.borderColor, &in.borderColor);
        c |= floatProp(tr("Border width"), s.borderWidth, in.borderWidth, 0.1f, 0, 100);
        c |= floatProp(tr("Corner radius"), s.radius, in.radius, 0.2f, 0, 1000);
        c |= floatProp(tr("Opacity"), s.opacity, in.opacity, 0.01f, 0, 1, "%.2f");
        c |= colorProp(tr("Text color"), s.color, &in.color);
        c |= optionalProp<AssetId>(tr("Font"), s.font, in.font, [&](AssetId& id) { return uib::assetField(b.context_, "##font", id, AssetType::Font); });
        c |= optionalProp<AssetId>(tr("Bold font"), s.boldFont, in.boldFont,
                                   [&](AssetId& id) { return uib::assetField(b.context_, "##bold", id, AssetType::Font); });
        c |= optionalProp<AssetId>(tr("Italic font"), s.italicFont, in.italicFont,
                                   [&](AssetId& id) { return uib::assetField(b.context_, "##italic", id, AssetType::Font); });
        c |= floatProp(tr("Font size"), s.fontSize, in.fontSize, 0.2f, 1, 1000);
        c |= floatProp(tr("Line spacing"), s.lineSpacing, in.lineSpacing, 0.01f, 0.1f, 10, "%.2f");
        c |= enumProp(tr("Text align"), s.textAlign, in.textAlign, kTextAlignNames, 3);
        c |= enumProp(tr("Vertical align"), s.verticalAlign, in.verticalAlign, kVerticalNames, 3);
        c |= optionalProp<bool>(tr("Wrap text"), s.wrap, in.wrap, [](bool& x) { return ImGui::Checkbox("##v", &x); });
        c |= optionalProp<AssetId>(tr("Image"), s.image, in.image, [&](AssetId& id) { return uib::assetField(b.context_, "##image", id, AssetType::Texture); });
        c |= enumProp(tr("Image mode"), s.imageMode, in.imageMode, kImageModeNames, 4);
        c |= optionalProp<Edges>(tr("9-slice borders"), s.slice, in.slice, [](Edges& e) {
            float f[4] = {e.left, e.top, e.right, e.bottom};
            if (!ImGui::DragFloat4("##v", f, 0.5f, 0, 4096, "%.0f")) return false;
            e = {f[0], f[1], f[2], f[3]};
            return true;
        });
        c |= colorProp(tr("Image tint"), s.tint, &in.tint);
        c |= colorProp(tr("Fill color"), s.fillColor, &in.fillColor);
        c |= colorProp(tr("Handle color"), s.handleColor, &in.handleColor);
        c |= colorProp(tr("Shadow color"), s.shadowColor, &in.shadowColor);
        c |= floatProp(tr("Shadow size"), s.shadowSize, in.shadowSize, 0.2f, 0, 200);
        c |= optionalProp<Vec2>(tr("Shadow offset"), s.shadowOffset, in.shadowOffset, [](Vec2& v) {
            float f[2] = {v.x, v.y};
            if (!ImGui::DragFloat2("##v", f, 0.2f, -200, 200, "%.1f")) return false;
            v = {f[0], f[1]};
            return true;
        });
        c |= optionalProp<Vec2>(tr("Translate"), s.translate, in.translate, [](Vec2& v) {
            float f[2] = {v.x, v.y};
            if (!ImGui::DragFloat2("##v", f, 0.5f, -10000, 10000, "%.1f")) return false;
            v = {f[0], f[1]};
            return true;
        });
        c |= optionalProp<Vec2>(tr("Scale"), s.scale, in.scale, [](Vec2& v) {
            float f[2] = {v.x, v.y};
            if (!ImGui::DragFloat2("##v", f, 0.01f, 0, 100, "%.2f")) return false;
            v = {f[0], f[1]};
            return true;
        });
        c |= floatProp(tr("Transition (s)"), s.transition, in.transition, 0.005f, 0, 5, "%.2f");
        editor::ui::endProperties();
        return c;
    }

    bool stateTabs(StyleRule& rule, const ResolvedStyle* resolved) {
        bool c = false;
        if (ImGui::BeginTabBar("##states", ImGuiTabBarFlags_FittingPolicyScroll)) {
            for (int i = 0; i < 6; ++i) {
                StyleProps* p = rule.forState(kStateNames[i]);
                std::string label = tr(kStateLabels[i]);
                if (p && !p->empty()) label += " *";
                label += std::string("###") + kStateNames[i];
                if (ImGui::BeginTabItem(label.c_str())) {
                    b.styleState_ = i;
                    if (p) c |= styleEditor(*p, i == 0 ? resolved : nullptr);
                    ImGui::EndTabItem();
                }
            }
            ImGui::EndTabBar();
        }
        return c;
    }

    // ---------------------------------------------------------------- actions
    bool argsEditor(std::vector<std::pair<std::string, std::string>>& args, const char* keyHint, const char* valueHint) {
        bool c = false;
        for (size_t i = 0; i < args.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 8) * 0.5f;
            ImGui::SetNextItemWidth(w);
            ImGui::PushItemWidth(w);
            std::string k = args[i].first, v = args[i].second;
            if (ImGui::InputTextWithHint("##k", keyHint, k.data(), k.capacity() + 1, ImGuiInputTextFlags_CallbackResize,
                                         [](ImGuiInputTextCallbackData* d) {
                                             if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                                                 auto* s = static_cast<std::string*>(d->UserData);
                                                 s->resize(static_cast<size_t>(d->BufTextLen));
                                                 d->Buf = s->data();
                                             }
                                             return 0;
                                         },
                                         &k)) {
                args[i].first = k;
                c = true;
            }
            ImGui::PopItemWidth();
            ImGui::SameLine(0, 4);
            ImGui::SetNextItemWidth(w);
            ImGui::PushItemWidth(w);
            if (ImGui::InputTextWithHint("##v", valueHint, v.data(), v.capacity() + 1, ImGuiInputTextFlags_CallbackResize,
                                         [](ImGuiInputTextCallbackData* d) {
                                             if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
                                                 auto* s = static_cast<std::string*>(d->UserData);
                                                 s->resize(static_cast<size_t>(d->BufTextLen));
                                                 d->Buf = s->data();
                                             }
                                             return 0;
                                         },
                                         &v)) {
                args[i].second = v;
                c = true;
            }
            ImGui::PopItemWidth();
            ImGui::SameLine(0, 4);
            if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) {
                args.erase(args.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ui::smallButton(tr("+ field"))) {
            args.emplace_back("", "");
            c = true;
        }
        return c;
    }

    bool actionsEditor(const char* id, std::vector<ActionDesc>& list) {
        bool c = false;
        ImGui::PushID(id);
        for (size_t i = 0; i < list.size(); ++i) {
            ActionDesc& a = list[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginGroup();
            const float x = ImGui::GetFrameHeight();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - x - 4);
            int k = static_cast<int>(a.kind);
            if (ImGui::BeginCombo("##kind", tr(kActionNames[k]))) {
                for (int n = 0; n < static_cast<int>(ActionKind::Count); ++n)
                    if (ImGui::Selectable(tr(kActionNames[n]), n == k)) {
                        a.kind = static_cast<ActionKind>(n);
                        c = true;
                    }
                ImGui::EndCombo();
            }
            ImGui::SameLine(0, 4);
            bool remove = ui::button("x", ui::Icon::None, nullptr, false, x);
            ImGui::Indent(ImGui::GetFontSize());
            switch (a.kind) {
                case ActionKind::Emit:
                    c |= nameCombo("event", a.value, events);
                    if (a.value.empty()) ImGui::TextDisabled("%s", tr("An event type of the game, e.g. Game.StartMatch ([Event] in C#)"));
                    c |= argsEditor(a.args, tr("Field"), tr("value, $value, $tag, =expression"));
                    break;
                case ActionKind::Show:
                case ActionKind::Hide:
                case ActionKind::Toggle:
                case ActionKind::Focus: c |= nameCombo("target", a.target, names, tr("(this element)")); break;
                case ActionKind::AddClass:
                case ActionKind::RemoveClass:
                case ActionKind::ToggleClass:
                case ActionKind::Flash:
                    c |= nameCombo("target", a.target, names, tr("(this element)"));
                    c |= nameCombo("class", a.value, classes);
                    if (a.kind == ActionKind::Flash) {
                        ImGui::SetNextItemWidth(-FLT_MIN);
                        c |= ImGui::DragFloat("##seconds", &a.seconds, 0.01f, 0.01f, 30.0f, tr("%.2f s"));
                    }
                    break;
                case ActionKind::SetText:
                    c |= nameCombo("target", a.target, names, tr("(this element)"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= uib::inputText("##text", a.value, tr("Text with {bindings}"));
                    expressionStatus(a.value, true);
                    break;
                case ActionKind::Play:
                case ActionKind::Stop:
                    c |= nameCombo("target", a.target, names, tr("(this element)"));
                    c |= nameCombo("animation", a.value, animations, a.kind == ActionKind::Stop ? tr("(every one)") : nullptr);
                    break;
                case ActionKind::SetVar:
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= uib::inputText("##var", a.target, tr("Variable name"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= uib::inputText("##value", a.value, tr("Expression, e.g. $tab + 1"));
                    expressionStatus(a.value, false);
                    break;
                default: break;
            }
            ImGui::Unindent(ImGui::GetFontSize());
            ImGui::EndGroup();
            ImGui::PopID();
            if (remove) {
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                break;
            }
            ImGui::Separator();
        }
        if (ui::smallButton(tr("+ action"))) {
            list.push_back({});
            c = true;
        }
        ImGui::PopID();
        return c;
    }

    // ---------------------------------------------------------------- layout
    bool anchorPresets(LayoutDesc& l) {
        // rows: top, middle, bottom, stretch; columns: left, center, right, stretch
        static const float kMin[4] = {0.0f, 0.5f, 1.0f, 0.0f};
        static const float kMax[4] = {0.0f, 0.5f, 1.0f, 1.0f};
        bool c = false;
        const float s = ImGui::GetFrameHeight() * 1.25f;
        ImDrawList* d = ImGui::GetWindowDrawList();
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                if (col) ImGui::SameLine(0, 3);
                ImGui::PushID(row * 4 + col);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const bool clicked = ImGui::InvisibleButton("##a", ImVec2(s, s));
                const bool active = l.anchorMin.x == kMin[col] && l.anchorMax.x == kMax[col] && l.anchorMin.y == kMin[row] && l.anchorMax.y == kMax[row];
                const ImU32 frame = ImGui::IsItemHovered() || active ? editor::ui::accentColor() : editor::ui::color(editor::ui::Role::TextDim);
                d->AddRect(ImVec2(p.x + 3, p.y + 3), ImVec2(p.x + s - 3, p.y + s - 3), frame, ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
                const float x0 = p.x + 3 + (s - 6) * kMin[col], x1 = p.x + 3 + (s - 6) * kMax[col];
                const float y0 = p.y + 3 + (s - 6) * kMin[row], y1 = p.y + 3 + (s - 6) * kMax[row];
                const ImU32 mark = editor::ui::color(editor::ui::Role::Highlight);
                if (x0 == x1 && y0 == y1) d->AddCircleFilled(ImVec2(x0, y0), 2.5f, mark);
                else d->AddRectFilled(ImVec2(x0 - 1.5f, y0 - 1.5f), ImVec2(x1 + 1.5f, y1 + 1.5f), (mark & 0x00FFFFFF) | 0xA0000000);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Anchor here (Shift: also put the element there)"));
                if (clicked) {
                    l.anchorMin = {kMin[col], kMin[row]};
                    l.anchorMax = {kMax[col], kMax[row]};
                    l.pivot = {col == 3 ? 0.5f : kMin[col], row == 3 ? 0.5f : kMin[row]};
                    if (ImGui::GetIO().KeyShift) {
                        l.position = {};
                        l.margin = {};
                    }
                    c = true;
                }
                ImGui::PopID();
            }
        }
        return c;
    }

    // A Joystick's or a Button's input action, and how the stick behaves.
    bool actionEditor(ElementDesc& e) {
        const bool stick = e.type == ElementType::Joystick;
        std::vector<std::string> choices;
        std::string type;
        for (const auto& [name, kind] : inputActions(b.context_)) {
            if (!stick || kind == "vector2") choices.push_back(name);
            if (name == e.action || name.ends_with("/" + e.action)) type = type.empty() ? kind : type;
        }
        editor::ui::propertyRow(tr("Input action"), stick ? tr("The Vector2 action it plays (Project Settings > Input): Player/Move")
                                                          : tr("The action it holds while pressed (Project Settings > Input), by any finger: Player/Jump"));
        bool c = nameCombo("action", e.action, choices, tr("(none)"));
        if (!e.action.empty() && type.empty()) {
            editor::ui::propertyRow("");
            ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Warn), "%s", tr("The project has no such action"));
        }
        if (!stick) {
            if (type == "axis") c |= dragFloat(tr("Action value"), e.actionValue.x, 0.01f, -1.0f, 1.0f, "%.2f", tr("What the action gets while the button is held"));
            if (type == "vector2")
                c |= dragVec2(tr("Action value"), e.actionValue, 0.01f, "%.2f", tr("What the action gets while the button is held: right and up are +"), -1.0f, 1.0f);
            return c;
        }
        c |= enumCombo(tr("Base"), e.joystick.mode, kJoystickNames, static_cast<int>(JoystickMode::Count),
                       tr("Where the stick's base is while it is held. For the last two make the element large (the left half of the screen) and set a base size"));
        c |= dragFloat(tr("Base size"), e.joystick.size, 1.0f, 0.0f, 1e6f, "%.0f", tr("Its diameter; 0 = the element's shorter side"));
        c |= dragFloat(tr("Handle size"), e.joystick.handleSize, 0.005f, 0.0f, 10.0f, "%.2f", tr("Its diameter as a part of the base's"));
        c |= dragFloat(tr("Dead zone"), e.joystick.deadZone, 0.005f, 0.0f, 0.99f, "%.2f", tr("The part of the way to the edge that does nothing"));
        return c;
    }

    // The mask (UiMask.h): a shape or a picture that cuts the element and its children; polygons as a list of points with
    // presets.
    bool maskEditor(MaskDesc& m) {
        bool c = enumCombo(tr("Mask"), m.shape, kMaskNames, static_cast<int>(MaskShape::Count),
                           tr("Shows the element and its children only inside a shape; clicks outside it go through"));
        if (m.shape == MaskShape::Rounded) {
            editor::ui::propertyRow("");
            ImGui::TextDisabled("%s", tr("the radius of its style"));
        }
        if (m.shape == MaskShape::Image) {
            editor::ui::propertyRow(tr("Mask image"), tr("A texture: the element shows as much as the picture is opaque there"));
            c |= uib::assetField(b.context_, "##maskImage", m.image, AssetType::Texture);
            static const char* const names[] = {TR_NOOP("Stretch"), TR_NOOP("Fit"), TR_NOOP("Fill")};
            constexpr ImageMode modes[] = {ImageMode::Stretch, ImageMode::Fit, ImageMode::Fill};
            int mode = 0;
            for (int i = 0; i < 3; ++i)
                if (modes[i] == m.imageMode) mode = i;
            if (enumCombo(tr("Image mode"), mode, names, 3)) {
                m.imageMode = modes[mode];
                c = true;
            }
            c |= checkbox(tr("Use brightness"), m.luminance, tr("Black hides and white shows, for pictures without transparency"));
            c |= checkbox(tr("Invert"), m.invert, tr("Shows the element where the picture is not"));
            return c;
        }
        if (m.shape != MaskShape::None)
            c |= dragFloat(tr("Soft edge"), m.feather, 0.5f, 0.0f, 1e6f, "%.1f", tr("How far the edge fades out, inwards from the shape, in document units (0: a sharp edge)"));
        if (m.shape != MaskShape::Polygon) return c;
        if (m.points.size() < 3 && c) {
            m.points = regularPolygon(6);
        }
        editor::ui::propertyRow(tr("Shape"), tr("Start from a shape, then move the points"));
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##maskPreset", tr("Preset..."))) {
            const std::pair<const char*, std::vector<Vec2>> presets[] = {
                {TR_NOOP("Triangle"), regularPolygon(3)},         {TR_NOOP("Diamond"), regularPolygon(4)},
                {TR_NOOP("Pentagon"), regularPolygon(5)},         {TR_NOOP("Hexagon"), regularPolygon(6)},
                {TR_NOOP("Octagon"), regularPolygon(8)},          {TR_NOOP("Star"), regularPolygon(5, 0.2f)},
                {TR_NOOP("Arrow"), {{0, 0.3f}, {0.6f, 0.3f}, {0.6f, 0}, {1, 0.5f}, {0.6f, 1}, {0.6f, 0.7f}, {0, 0.7f}}},
            };
            for (const auto& [name, points] : presets)
                if (ImGui::Selectable(tr(name))) {
                    m.points = points;
                    c = true;
                }
            ImGui::EndCombo();
        }
        for (size_t k = 0; k < m.points.size(); ++k) {
            ImGui::PushID(static_cast<int>(k));
            editor::ui::propertyRow(k == 0 ? tr("Points") : "", k == 0 ? tr("0..1 of the element from its top-left corner; edges must not cross") : nullptr);
            ImGui::SetNextItemWidth(std::max(30.0f, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4));
            float f[2] = {m.points[k].x, m.points[k].y};
            if (ImGui::DragFloat2("##p", f, 0.005f, -1.0f, 2.0f, "%.3f")) {
                m.points[k] = {f[0], f[1]};
                c = true;
            }
            ImGui::SameLine(0, 4);
            const bool remove = editor::ui::iconButton("##remove", editor::ui::Icon::Close, tr("Remove point"));
            ImGui::PopID();
            if (remove) {
                m.points.erase(m.points.begin() + static_cast<ptrdiff_t>(k));
                c = true;
                break;
            }
        }
        editor::ui::propertyRow("");
        if (ui::smallButton(tr("+ point"))) {
            // halfway along the last edge
            const Vec2 a = m.points.empty() ? Vec2{0.5f, 0.5f} : m.points.back(), b = m.points.empty() ? Vec2{0.5f, 0.5f} : m.points.front();
            m.points.push_back({(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f});
            c = true;
        }
        if (m.points.size() < 3) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "%s", tr("needs 3 points"));
        }
        return c;
    }

    bool layoutEditor(ElementDesc& e, bool inContainer) {
        LayoutDesc& l = e.layout;
        bool c = false;
        const bool anchored = !inContainer || l.ignoreLayout;
        if (anchored) {
            ImGui::BeginGroup();
            c |= anchorPresets(l);
            ImGui::EndGroup();
            ImGui::SameLine();
            ImGui::BeginGroup();
            editor::ui::hint(tr("Where it hangs on its parent. A point keeps the size; stretched sides follow the parent (resizing the screen)."));
            ImGui::EndGroup();
        } else {
            editor::ui::hint(tr("Placed by its parent's container (row, column, grid, wrap). Ignore layout puts it back on anchors."));
        }
        if (!editor::ui::beginProperties("##layout")) return c;
        const bool stretchX = std::fabs(l.anchorMax.x - l.anchorMin.x) > 1e-6f;
        const bool stretchY = std::fabs(l.anchorMax.y - l.anchorMin.y) > 1e-6f;
        if (anchored) {
            c |= dragVec2(tr("Anchor min"), l.anchorMin, 0.01f, "%.2f", nullptr, 0, 1);
            c |= dragVec2(tr("Anchor max"), l.anchorMax, 0.01f, "%.2f", nullptr, 0, 1);
            c |= dragVec2(tr("Pivot"), l.pivot, 0.01f, "%.2f", tr("The element's own point that sits on the anchor (0, 0 = its top left)"), 0, 1);
        }
        c |= dragVec2(tr("Position"), l.position, 1.0f, "%.0f", tr("Offset from the anchor (inside containers: a nudge)"));
        // size per axis: a number or Auto (fits the content)
        for (int axis = 0; axis < 2; ++axis) {
            const bool stretched = anchored && (axis == 0 ? stretchX : stretchY);
            SizeMode& mode = axis == 0 ? l.widthMode : l.heightMode;
            float& value = axis == 0 ? l.size.x : l.size.y;
            ImGui::PushID(axis);
            editor::ui::propertyRow(axis == 0 ? tr("Width") : tr("Height"));
            if (stretched) {
                ImGui::TextDisabled("%s", tr("stretched (margins)"));
            } else {
                bool autoSize = mode == SizeMode::Auto;
                if (ImGui::Checkbox(tr("Auto"), &autoSize)) {
                    mode = autoSize ? SizeMode::Auto : SizeMode::Fixed;
                    c = true;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Fits the content: text, image, children"));
                ImGui::SameLine();
                ImGui::BeginDisabled(autoSize);
                ImGui::SetNextItemWidth(-FLT_MIN);
                c |= ImGui::DragFloat("##size", &value, 1.0f, 0.0f, 100000.0f, "%.0f");
                ImGui::EndDisabled();
            }
            ImGui::PopID();
        }
        c |= dragVec2(tr("Min size"), l.minSize, 1.0f, "%.0f", tr("0 = no limit"), 0, 100000);
        c |= dragVec2(tr("Max size"), l.maxSize, 1.0f, "%.0f", tr("0 = no limit"), 0, 100000);
        c |= dragFloat(tr("Aspect ratio"), l.aspect, 0.01f, 0, 100, "%.2f", tr("Width / height; 0 = free (1 = square, 1.78 = 16:9)"));
        c |= dragEdges(tr("Margin"), l.margin, tr("Left, top, right, bottom: space around it (insets when stretched)"));
        c |= dragEdges(tr("Padding"), l.padding, tr("Left, top, right, bottom: space inside, around the content and children"));
        c |= checkbox(tr("Clip children"), l.clip, tr("Children are cut at its edges"));
        c |= maskEditor(e.mask);
        if (inContainer) {
            c |= dragFloat(tr("Grow"), l.grow, 0.05f, 0, 100, "%.2f", tr("Share of the free room in its row / column"));
            c |= enumCombo(tr("Align self"), l.alignSelf, kAlignNames, 5);
            c |= checkbox(tr("Ignore layout"), l.ignoreLayout, tr("Placed by its anchors, not by the container"));
        }
        editor::ui::endProperties();
        if (e.type == ElementType::Text || e.type == ElementType::Image || e.type == ElementType::Spacer) return c;
        ImGui::Spacing();
        ImGui::TextDisabled("%s", tr("Children"));
        if (!editor::ui::beginProperties("##container")) return c;
        c |= enumCombo(tr("Container"), l.container, kContainerNames, 5, tr("How its children are placed"));
        if (l.container != Container::None) {
            c |= dragFloat(tr("Gap"), l.gap, 0.5f, 0, 10000, "%.0f");
            c |= enumCombo(tr("Align"), l.align, kAlignNames, 4, tr("Children across the main axis"));
            if (l.container == Container::Row || l.container == Container::Column) c |= enumCombo(tr("Justify"), l.justify, kJustifyNames, 5);
            if (l.container == Container::Grid) {
                editor::ui::propertyRow(tr("Columns"));
                ImGui::SetNextItemWidth(-FLT_MIN);
                c |= ImGui::DragInt("##cols", &l.columns, 0.1f, 1, 64);
                c |= dragVec2(tr("Cell size"), l.cellSize, 1.0f, "%.0f", tr("0 = from the width / the content"), 0, 10000);
            }
        }
        editor::ui::endProperties();
        return c;
    }

    // ---------------------------------------------------------------- the element
    void element() {
        ElementDesc* e = b.selected();
        if (!e) {
            editor::ui::emptyState(tr("Nothing selected"), tr("Click an element on the canvas or in the hierarchy."));
            return;
        }
        const int node = b.nodeFor(b.selection_);
        const ResolvedStyle* resolved = node >= 0 ? &b.preview_.node(node).target : nullptr;
        bool c = false;
        bool inContainer = false;
        if (!b.selection_.empty()) {
            const ElementDesc* parent = b.element(std::vector<int>(b.selection_.begin(), b.selection_.end() - 1));
            inContainer = parent && parent->layout.container != Container::None;
        }
        // --- identity
        if (editor::ui::beginProperties("##id")) {
            editor::ui::propertyRow(tr("Name"), tr("How code (UiDocuments.<Document>.<Name>), actions and bindings find it. Unique in the document."));
            c |= uib::inputText("##name", e->name);
            const auto same = std::count(names.begin(), names.end(), e->name);
            editor::ui::propertyRow(tr("Type"));
            ImGui::TextUnformatted(tr(elementTypeName(e->type)));
            editor::ui::endProperties();
            if (!e->name.empty() && same > 1) editor::ui::helpBox(tr("Another element has this name: code and actions find the first one."), 1);
        }
        // classes as chips
        ImGui::TextDisabled("%s", tr("Classes"));
        for (size_t i = 0; i < e->classes.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (i) ImGui::SameLine();
            if (ui::smallButton((e->classes[i] + "  x").c_str())) {
                e->classes.erase(e->classes.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (!e->classes.empty()) ImGui::SameLine();
        if (ui::smallButton(tr("+ class"))) ImGui::OpenPopup("addClass");
        if (ImGui::BeginPopup("addClass")) {
            static char fresh[64] = "";
            ImGui::SetNextItemWidth(200);
            if (ImGui::InputTextWithHint("##new", tr("new class name"), fresh, sizeof(fresh), ImGuiInputTextFlags_EnterReturnsTrue) && fresh[0]) {
                e->classes.push_back(fresh);
                // a new class gets an empty rule in the document, ready to style
                if (std::none_of(b.doc_.classes.begin(), b.doc_.classes.end(), [&](const StyleClass& s) { return s.name == fresh; }))
                    b.doc_.classes.push_back({fresh, {}});
                fresh[0] = 0;
                c = true;
                ImGui::CloseCurrentPopup();
            }
            for (const std::string& cls : classes)
                if (std::find(e->classes.begin(), e->classes.end(), cls) == e->classes.end() && ImGui::Selectable(cls.c_str())) {
                    e->classes.push_back(cls);
                    c = true;
                }
            ImGui::EndPopup();
        }

        // --- content
        if (section(tr("Content"), ui::Icon::Text)) {
            if (editor::ui::beginProperties("##content")) {
                const ElementType t = e->type;
                if (t == ElementType::Text || t == ElementType::Button || t == ElementType::Toggle || t == ElementType::InputField ||
                    t == ElementType::ProgressBar || t == ElementType::Dropdown) {
                    editor::ui::propertyRow(t == ElementType::InputField ? tr("Text") : tr("Label"),
                                            tr("Shown as written; for values from the game use Bindings > Text"));
                    c |= uib::inputMultiline("##text", e->text, ImGui::GetTextLineHeight() * 2.6f);
                }
                if (t == ElementType::InputField) {
                    editor::ui::propertyRow(tr("Placeholder"));
                    c |= uib::inputText("##ph", e->placeholder);
                    c |= checkbox(tr("Password"), e->password);
                    c |= checkbox(tr("Multi-line"), e->multiline, tr("Enter starts a new line (Ctrl+Enter submits); the text wraps and scrolls"));
                    editor::ui::propertyRow(tr("Max length"), tr("Characters; 0 = no limit"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= ImGui::DragInt("##max", &e->maxLength, 0.2f, 0, 10000);
                }
                if (t == ElementType::Text || t == ElementType::Button || t == ElementType::Toggle)
                    c |= checkbox(tr("Rich text"), e->richText, tr("Tags: <b>, <i>, <u>, <s>, <color=#f00>, <size=120%>, <icon=name>, <link=id>"));
                if (t == ElementType::Slider || t == ElementType::ProgressBar) {
                    c |= dragFloat(tr("Value"), e->value, 0.01f, -1e6f, 1e6f, "%.2f");
                    c |= dragFloat(tr("Min"), e->min, 0.01f, -1e6f, 1e6f, "%.2f");
                    c |= dragFloat(tr("Max"), e->max, 0.01f, -1e6f, 1e6f, "%.2f");
                    if (t == ElementType::Slider) c |= dragFloat(tr("Step"), e->step, 0.01f, 0, 1e6f, "%.2f", tr("0 = any value"));
                }
                if (t == ElementType::Toggle) c |= checkbox(tr("Checked"), e->checked);
                if (t == ElementType::Dropdown) {
                    editor::ui::propertyRow(tr("Options"), tr("One per line"));
                    std::string joined;
                    for (size_t i = 0; i < e->options.size(); ++i) joined += (i ? "\n" : "") + e->options[i];
                    if (uib::inputMultiline("##options", joined, ImGui::GetTextLineHeight() * 4.5f)) {
                        e->options.clear();
                        size_t start = 0;
                        for (size_t i = 0; i <= joined.size(); ++i)
                            if (i == joined.size() || joined[i] == '\n') {
                                e->options.push_back(joined.substr(start, i - start));
                                start = i + 1;
                            }
                        c = true;
                    }
                    int index = static_cast<int>(e->value);
                    editor::ui::propertyRow(tr("Selected"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    if (ImGui::SliderInt("##sel", &index, 0, std::max(0, static_cast<int>(e->options.size()) - 1))) {
                        e->value = static_cast<float>(index);
                        c = true;
                    }
                }
                if (t == ElementType::Joystick || t == ElementType::Button) c |= actionEditor(*e);
                if (t == ElementType::Chart) c |= chartProps(e->chart);
                if (t == ElementType::ScrollView) {
                    c |= checkbox(tr("Scroll vertically"), e->scrollVertical);
                    c |= checkbox(tr("Scroll horizontally"), e->scrollHorizontal);
                }
                if (t == ElementType::ListView) {
                    c |= dragFloat(tr("Row height"), e->itemSize, 0.5f, 1.0f, 4096.0f, "%.0f", tr("Every row is this high; Layout > Gap is the space between rows"));
                    editor::ui::propertyRow(tr("Columns"), tr("Items side by side in a row (an inventory grid)"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= ImGui::DragInt("##columns", &e->columns, 0.05f, 1, 64);
                    editor::ui::propertyRow(tr("Row document"), tr("Rows made from another .meui; empty: from this list's first child. Bindings in a row read item.X"));
                    c |= uib::assetField(b.context_, "##rowdoc", e->templateDocument, AssetType::UiDocument);
                }
                if (t == ElementType::Template) {
                    editor::ui::propertyRow(tr("Document"), tr("Another .meui whose root is shown here (a reusable widget)"));
                    c |= uib::assetField(b.context_, "##tpl", e->templateDocument, AssetType::UiDocument);
                }
                c |= checkbox(tr("Visible"), e->visible);
                editor::ui::propertyRow(tr("Show animation"), tr("Plays when it appears (also when the document opens)"));
                c |= nameCombo("show", e->showAnimation, animations, tr("(none)"));
                editor::ui::propertyRow(tr("Hide animation"), tr("Plays before it hides; it stays until the animation ends"));
                c |= nameCombo("hide", e->hideAnimation, animations, tr("(none)"));
                c |= checkbox(tr("Interactable"), e->interactable, tr("Off: shown disabled, takes no clicks"));
                c |= checkbox(tr("Ignore pointer"), e->ignorePointer, tr("Clicks go through to what is below it (and to the game)"));
                editor::ui::endProperties();
            }
        }
        // --- layout
        if (section(tr("Layout"), ui::Icon::Move)) c |= layoutEditor(*e, inContainer);
        // --- style
        if (section(tr("Style"), ui::Icon::Palette)) {
            editor::ui::hint(tr("Checked values are this element's own; the others come from its classes, style sheets and type."));
            c |= stateTabs(e->style, resolved);
        }
        // --- bindings
        if (section(tr("Bindings"), ui::Icon::Link, !e->bind.empty())) {
            editor::ui::hint(tr("Values from the game every frame: Health.current (a component of the source entity), $gold (a variable), #Volume.value (another element)."));
            BindingDesc& bd = e->bind;
            if (editor::ui::beginProperties("##bind")) {
                editor::ui::propertyRow(tr("Text"), tr("A template: HP {Health.current} / {Health.max}"));
                c |= uib::inputText("##btext", bd.text, "HP {Health.current}");
                editor::ui::endProperties();
                expressionStatus(bd.text, true);
                if (editor::ui::beginProperties("##bind2")) {
                    editor::ui::propertyRow(tr("Value"), tr("Sliders, progress bars, dropdowns: Health.current / Health.max"));
                    c |= uib::inputText("##bvalue", bd.value);
                    editor::ui::endProperties();
                }
                expressionStatus(bd.value, false);
                if (editor::ui::beginProperties("##bind3")) {
                    editor::ui::propertyRow(tr("Visible"), tr("Shown while not 0: $inventoryOpen"));
                    c |= uib::inputText("##bvis", bd.visible);
                    editor::ui::propertyRow(tr("Enabled"), tr("Interactable while not 0: $gold >= 100"));
                    c |= uib::inputText("##ben", bd.enabled);
                    editor::ui::propertyRow(tr("Checked"));
                    c |= uib::inputText("##bchk", bd.checked);
                    editor::ui::endProperties();
                }
                expressionStatus(bd.visible, false);
                expressionStatus(bd.enabled, false);
                ImGui::TextDisabled("%s", tr("Class while true (class, expression)"));
                c |= argsEditor(bd.classIf, tr("class"), tr("Health.current < 20"));
            }
        }
        // --- events
        const ElementType t = e->type;
        if (t == ElementType::Button || t == ElementType::Toggle || t == ElementType::Slider || t == ElementType::InputField || t == ElementType::Dropdown) {
            if (section(tr("Events"), ui::Icon::Play, !e->onClick.empty() || !e->onChange.empty() || !e->onSubmit.empty())) {
                editor::ui::hint(tr("Every click / change also sends UiClicked / UiValueChanged / UiSubmitted with this element's name: [Handler] in C#."));
                if (t == ElementType::Button) {
                    ImGui::TextDisabled("%s", tr("On click"));
                    c |= actionsEditor("click", e->onClick);
                } else {
                    ImGui::TextDisabled("%s", tr("On change"));
                    c |= actionsEditor("change", e->onChange);
                }
                if (t == ElementType::InputField) {
                    ImGui::TextDisabled("%s", tr("On submit (Enter)"));
                    c |= actionsEditor("submit", e->onSubmit);
                }
            }
        }
        // --- reactions
        if (section(tr("Reactions"), ui::Icon::Refresh, !e->reactions.empty())) {
            editor::ui::hint(tr("When an event of the game happens (and its fields match), run actions: flash the health bar on DamageTaken."));
            for (size_t i = 0; i < e->reactions.size(); ++i) {
                ReactionDesc& r = e->reactions[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TextDisabled("%s", tr("When"));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4);
                c |= nameCombo("event", r.event, events);
                ImGui::SameLine(0, 4);
                if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) {
                    e->reactions.erase(e->reactions.begin() + static_cast<ptrdiff_t>(i));
                    c = true;
                    ImGui::PopID();
                    break;
                }
                ImGui::TextDisabled("%s", tr("and its fields are"));
                c |= argsEditor(r.where, tr("Field"), tr("value, $source, $document, $tag"));
                ImGui::TextDisabled("%s", tr("do"));
                c |= actionsEditor("do", r.actions);
                ImGui::Separator();
                ImGui::PopID();
            }
            if (ui::smallButton(tr("+ reaction"))) {
                e->reactions.push_back({});
                c = true;
            }
        }
        // --- navigation
        if (t == ElementType::Button || t == ElementType::Toggle || t == ElementType::Slider || t == ElementType::InputField || t == ElementType::Dropdown) {
            if (section(tr("Navigation"), ui::Icon::Move, false)) {
                editor::ui::hint(tr("Gamepad / arrow keys (Document > Navigation on): where the focus goes. Empty: the nearest control that way."));
                if (editor::ui::beginProperties("##nav")) {
                    const std::pair<const char*, std::string*> dirs[] = {{TR_NOOP("Up"), &e->navUp}, {TR_NOOP("Down"), &e->navDown},
                                                                         {TR_NOOP("Left"), &e->navLeft}, {TR_NOOP("Right"), &e->navRight}};
                    for (const auto& [label, value] : dirs) {
                        editor::ui::propertyRow(tr(label));
                        c |= nameCombo(label, *value, names, tr("(nearest)"));
                    }
                    editor::ui::endProperties();
                }
            }
        }
        if (c) changed();
    }

    // ---------------------------------------------------------------- animations and icons
    bool iconsEditor(std::vector<std::pair<std::string, AssetId>>& list) {
        bool c = false;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.35f);
            c |= uib::inputText("##n", list[i].first, tr("name"));
            ImGui::SameLine();
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4);
            c |= uib::assetField(b.context_, "##tex", list[i].second, AssetType::Texture);
            ImGui::PopItemWidth();
            ImGui::SameLine(0, 4);
            if (ui::button("x", ui::Icon::None, nullptr, false, ImGui::GetFrameHeight())) {
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ui::smallButton(tr("+ icon"))) {
            list.emplace_back("icon" + std::to_string(list.size() + 1), AssetId{0});
            c = true;
        }
        return c;
    }

    // One key of an animation: its time and the values it sets (unset ones come from the keys around it).
    bool keyEditor(AnimationKey& k) {
        bool c = false;
        c |= dragFloat(tr("Time"), k.time, 0.01f, 0.0f, 1.0f, "%.2f", tr("0 = the start, 1 = the end"));
        c |= optionalProp<float>(tr("Opacity"), k.opacity, 1.0f, [](float& v) { return ImGui::DragFloat("##v", &v, 0.01f, 0.0f, 1.0f, "%.2f"); });
        c |= optionalProp<Vec2>(tr("Translate"), k.translate, Vec2{}, [](Vec2& v) {
            float f[2] = {v.x, v.y};
            if (!ImGui::DragFloat2("##v", f, 0.5f, -10000, 10000, "%.1f")) return false;
            v = {f[0], f[1]};
            return true;
        });
        c |= optionalProp<Vec2>(tr("Scale"), k.scale, Vec2{1.0f, 1.0f}, [](Vec2& v) {
            float f[2] = {v.x, v.y};
            if (!ImGui::DragFloat2("##v", f, 0.01f, 0, 100, "%.2f")) return false;
            v = {f[0], f[1]};
            return true;
        });
        const Color white{1, 1, 1, 1};
        c |= colorProp(tr("Background"), k.background, &white);
        c |= colorProp(tr("Text color"), k.color, &white);
        c |= colorProp(tr("Image tint"), k.tint, &white);
        c |= colorProp(tr("Border color"), k.borderColor, &white);
        c |= colorProp(tr("Fill color"), k.fillColor, &white);
        return c;
    }

    // Plays an animation on the selected element of the preview (the document root when nothing is selected).
    void previewAnimation(const AnimationDesc& a) {
        if (b.mode_ != UiBuilder::Mode::Document) return;
        b.timeline_.showing = b.timeline_.playing = false;
        const int node = previewNode();
        if (node >= 0) b.preview_.play(node, std::make_shared<AnimationDesc>(a));
    }
    int previewNode() const {
        int node = b.nodeFor(b.selection_);
        if (node < 0) node = b.preview_.root();
        return node;
    }

    // ---- the timeline: the animation's keys over time, one lane per property they set
    enum Track { kOpacity, kTranslate, kScale, kBackground, kTextColor, kTint, kBorderColor, kFillColor, kTrackCount };
    static constexpr const char* kTrackNames[kTrackCount] = {TR_NOOP("Opacity"),    TR_NOOP("Translate"),  TR_NOOP("Scale"),
                                                             TR_NOOP("Background"), TR_NOOP("Text color"), TR_NOOP("Image tint"),
                                                             TR_NOOP("Border color"), TR_NOOP("Fill color")};
    static std::optional<ColorValue>* colorOf(AnimationKey& k, int t) {
        switch (t) {
            case kBackground: return &k.background;
            case kTextColor: return &k.color;
            case kTint: return &k.tint;
            case kBorderColor: return &k.borderColor;
            case kFillColor: return &k.fillColor;
            default: return nullptr;
        }
    }
    static bool hasTrack(const AnimationKey& k, int t) {
        if (t == kOpacity) return k.opacity.has_value();
        if (t == kTranslate) return k.translate.has_value();
        if (t == kScale) return k.scale.has_value();
        return colorOf(const_cast<AnimationKey&>(k), t)->has_value();
    }
    static void clearTrack(AnimationKey& k, int t) {
        if (t == kOpacity) k.opacity.reset();
        else if (t == kTranslate) k.translate.reset();
        else if (t == kScale) k.scale.reset();
        else colorOf(k, t)->reset();
    }
    // Sets a property on key `k` of `a` to what the animation shows there: between the keys around it (by key time), or
    // the nearest one, or the property's neutral value.
    static void setTrack(AnimationDesc& a, size_t k, int t) {
        const float at = a.keys[k].time;
        const AnimationKey* before = nullptr;
        const AnimationKey* after = nullptr;
        for (size_t i = 0; i < a.keys.size(); ++i) {
            if (i == k || !hasTrack(a.keys[i], t)) continue;
            if (a.keys[i].time <= at && (!before || a.keys[i].time >= before->time)) before = &a.keys[i];
            if (a.keys[i].time > at && (!after || a.keys[i].time < after->time)) after = &a.keys[i];
        }
        const float u = before && after && after->time > before->time ? (at - before->time) / (after->time - before->time) : 0.0f;
        auto mix = [&](float x, float y) { return x + (y - x) * u; };
        AnimationKey& key = a.keys[k];
        if (t == kOpacity) {
            const float x = before ? *before->opacity : after ? *after->opacity : 1.0f;
            key.opacity = before && after ? mix(*before->opacity, *after->opacity) : x;
        } else if (t == kTranslate || t == kScale) {
            std::optional<Vec2> AnimationKey::* m = t == kTranslate ? &AnimationKey::translate : &AnimationKey::scale;
            const Vec2 neutral = t == kTranslate ? Vec2{} : Vec2{1.0f, 1.0f};
            Vec2 v = before ? *(before->*m) : after ? *(after->*m) : neutral;
            if (before && after) v = {mix((before->*m)->x, (after->*m)->x), mix((before->*m)->y, (after->*m)->y)};
            key.*m = v;
        } else {
            const AnimationKey* from = before ? before : after;
            *colorOf(key, t) = from ? *colorOf(const_cast<AnimationKey&>(*from), t) : std::optional<ColorValue>(ColorValue{{1, 1, 1, 1}, {}});
        }
    }
    // Keys by time; the timeline's selected and dragged keys follow theirs.
    void sortKeys(AnimationDesc& a) {
        std::vector<size_t> order(a.keys.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return a.keys[x].time < a.keys[y].time; });
        std::vector<AnimationKey> sorted;
        sorted.reserve(order.size());
        int key = -1, drag = -1;
        for (size_t i = 0; i < order.size(); ++i) {
            sorted.push_back(a.keys[order[i]]);
            if (static_cast<int>(order[i]) == b.timeline_.key) key = static_cast<int>(i);
            if (static_cast<int>(order[i]) == b.timeline_.drag) drag = static_cast<int>(i);
        }
        a.keys = std::move(sorted);
        b.timeline_.key = key;
        b.timeline_.drag = drag;
    }

    bool timelineEditor(AnimationDesc& a) {
        UiBuilder::Timeline& tl = b.timeline_;
        const bool active = tl.animation == a.name;
        bool c = false;
        const float delay = std::max(0.0f, a.delay), duration = std::max(0.01f, a.duration), total = delay + duration;
        if (active) {
            if (tl.key >= static_cast<int>(a.keys.size())) tl.key = -1;
            if (tl.playing) {
                tl.time += ImGui::GetIO().DeltaTime;
                if (tl.time > total) tl.time = std::fmod(tl.time, total);
            }
            tl.time = std::clamp(tl.time, 0.0f, total);
            tl.drawnFrame = ImGui::GetFrameCount();
            if (tl.key >= 0 && b.focused_ && !b.interactive_ && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
                a.keys.erase(a.keys.begin() + tl.key);
                tl.key = -1;
                c = true;
            }
        }
        auto activate = [&] {
            if (active) return;
            tl = {};
            tl.animation = a.name;
        };
        // ---- the toolbar
        ImGui::PushID("timeline");
        if (ui::iconButton("##play", active && tl.playing ? ui::Icon::Pause : ui::Icon::Play, tr("Play the timeline on the selected element (loops)"))) {
            activate();
            tl.playing = !tl.playing;
            tl.showing = true;
        }
        ImGui::SameLine();
        if (ui::iconButton("##stop", ui::Icon::Stop, tr("Stop: the preview looks as without the animation"))) {
            if (active) {
                tl.playing = tl.showing = false;
                tl.time = 0.0f;
                if (b.mode_ == UiBuilder::Mode::Document && previewNode() >= 0) b.preview_.stop(previewNode(), a.name);
            }
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%.2f / %.2f s", active ? tl.time : 0.0f, total);
        ImGui::SameLine();
        if (ui::smallButton(tr("+ key"), tr("A key at the playhead with what the animation shows there"))) {
            activate();
            AnimationKey k;
            k.time = std::clamp((tl.time - delay) / duration, 0.0f, 1.0f);
            a.keys.push_back(k);
            tl.key = static_cast<int>(a.keys.size()) - 1;
            for (int t = 0; t < kTrackCount; ++t) {
                bool used = false;
                for (const AnimationKey& other : a.keys) used |= hasTrack(other, t);
                if (used) setTrack(a, static_cast<size_t>(tl.key), t);
            }
            if (a.keys.size() == 1) a.keys[0].opacity = 1.0f;  // the first key of an empty animation animates something
            c = true;
        }
        ImGui::SameLine();
        // a lane for a property no key sets yet: the selected key (or a new one at the playhead) gets it
        bool used[kTrackCount] = {};
        for (const AnimationKey& k : a.keys)
            for (int t = 0; t < kTrackCount; ++t) used[t] |= hasTrack(k, t);
        ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x));
        if (ImGui::BeginCombo("##track", tr("+ property"))) {
            for (int t = 0; t < kTrackCount; ++t) {
                if (used[t]) continue;
                if (!ImGui::Selectable(tr(kTrackNames[t]))) continue;
                activate();
                if (tl.key < 0 || tl.key >= static_cast<int>(a.keys.size())) {
                    AnimationKey k;
                    k.time = std::clamp((tl.time - delay) / duration, 0.0f, 1.0f);
                    a.keys.push_back(k);
                    tl.key = static_cast<int>(a.keys.size()) - 1;
                }
                setTrack(a, static_cast<size_t>(tl.key), t);
                c = true;
            }
            ImGui::EndCombo();
        }

        // ---- the lanes: a ruler, every key, then one lane per property in use
        std::vector<int> lanes;
        for (int t = 0; t < kTrackCount; ++t)
            if (used[t]) lanes.push_back(t);
        const float rowH = ImGui::GetFrameHeight();
        const float labelW = std::min(110.0f, ImGui::GetContentRegionAvail().x * 0.3f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float width = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const float rulerH = rowH * 0.8f;
        const float height = rulerH + rowH * static_cast<float>(1 + lanes.size());
        ImGui::InvisibleButton("##lanes", ImVec2(width, height), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* d = ImGui::GetWindowDrawList();
        const float x0 = origin.x + labelW + 6.0f, x1 = origin.x + width - 6.0f;
        auto xOf = [&](float seconds) { return x0 + (x1 - x0) * seconds / total; };
        auto timeAt = [&](float x) { return std::clamp((x - x0) / std::max(1.0f, x1 - x0) * total, 0.0f, total); };
        auto keyX = [&](const AnimationKey& k) { return xOf(delay + std::clamp(k.time, 0.0f, 1.0f) * duration); };
        d->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ui::color(ui::Role::Canvas));
        // the ruler: ticks every 0.1 s (labels every 0.5 s, or every second for long ones)
        const float step = total > 4.0f ? 0.5f : 0.1f, labelEvery = total > 4.0f ? 1.0f : 0.5f;
        for (int i = 0; static_cast<float>(i) * step <= total + 1e-4f; ++i) {
            const float t = static_cast<float>(i) * step, x = xOf(t);
            const bool major = std::fabs(std::fmod(t + 1e-4f, labelEvery)) < 2e-4f;
            d->AddLine(ImVec2(x, origin.y + rulerH * (major ? 0.35f : 0.65f)), ImVec2(x, origin.y + height), ui::color(major ? ui::Role::GridMajor : ui::Role::Grid));
            if (major) {
                char label[16];
                std::snprintf(label, sizeof label, "%.1f", t);
                // right of its tick; left of it at the end of the ruler
                const float textW = ImGui::CalcTextSize(label).x;
                d->AddText(ImVec2(x + 2 + textW > origin.x + width ? x - 2 - textW : x + 2, origin.y), ui::color(ui::Role::TextDim), label);
            }
        }
        if (delay > 0.0f)  // the delay: the first key shows meanwhile
            d->AddRectFilled(ImVec2(x0, origin.y + rulerH), ImVec2(xOf(delay), origin.y + height), ui::color(ui::Role::Loop, 0.15f));
        // lanes and their keys
        const float diamond = rowH * 0.28f;
        int overKey = -1, overLane = -2;  // lane -1: every key
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        for (int row = -1; row < static_cast<int>(lanes.size()); ++row) {
            const float y = origin.y + rulerH + rowH * static_cast<float>(row + 1);
            d->AddRectFilled(ImVec2(origin.x, y), ImVec2(origin.x + width, y + rowH), ui::color((row & 1) ? ui::Role::LaneAlt : ui::Role::Lane, 0.6f));
            const char* label = row < 0 ? tr("Keys") : tr(kTrackNames[lanes[static_cast<size_t>(row)]]);
            d->PushClipRect(ImVec2(origin.x, y), ImVec2(origin.x + labelW, y + rowH), true);
            d->AddText(ImVec2(origin.x + 4, y + (rowH - ImGui::GetFontSize()) * 0.5f), ui::color(row < 0 ? ui::Role::Text : ui::Role::TextDim), label);
            d->PopClipRect();
            if (mouse.y >= y && mouse.y < y + rowH && hovered) overLane = row;
            for (size_t k = 0; k < a.keys.size(); ++k) {
                if (row >= 0 && !hasTrack(a.keys[k], lanes[static_cast<size_t>(row)])) continue;
                const ImVec2 p(keyX(a.keys[k]), y + rowH * 0.5f);
                const bool selected = active && tl.key == static_cast<int>(k);
                const ImVec2 pts[4] = {ImVec2(p.x, p.y - diamond), ImVec2(p.x + diamond, p.y), ImVec2(p.x, p.y + diamond), ImVec2(p.x - diamond, p.y)};
                d->AddConvexPolyFilled(pts, 4, ui::color(selected ? ui::Role::Highlight : row < 0 ? ui::Role::Text : ui::Role::Handle));
                d->AddPolyline(pts, 4, ui::color(ui::Role::Outline), 1.0f, ImDrawFlags_Closed);
                if (hovered && std::fabs(mouse.x - p.x) <= diamond + 2 && std::fabs(mouse.y - p.y) <= rowH * 0.5f) overKey = static_cast<int>(k);
            }
        }
        // the playhead
        if (active) {
            const float x = xOf(tl.time);
            d->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + height), ui::color(ui::Role::Playhead), 2.0f);
            d->AddTriangleFilled(ImVec2(x - 5, origin.y), ImVec2(x + 5, origin.y), ImVec2(x, origin.y + 6), ui::color(ui::Role::Playhead));
        }
        // ---- the mouse: a key selects and drags, the ruler or empty room moves the playhead, a double click on a lane
        // adds a key there (or puts the lane's property on the key under it), a right click on a key opens its menu
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            activate();
            if (overKey >= 0) {
                tl.key = tl.drag = overKey;
            } else {
                tl.scrubbing = true;
                tl.playing = false;
            }
            tl.showing = true;
        }
        if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (tl.drag >= 0 && tl.drag < static_cast<int>(a.keys.size()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
                const float t = std::clamp((timeAt(mouse.x) - delay) / duration, 0.0f, 1.0f);
                if (t != a.keys[static_cast<size_t>(tl.drag)].time) {
                    a.keys[static_cast<size_t>(tl.drag)].time = std::round(t * 1000.0f) / 1000.0f;
                    c = true;
                }
                tl.time = timeAt(mouse.x);
            } else if (tl.scrubbing) {
                tl.time = timeAt(mouse.x);
            }
        } else {
            tl.drag = -1;
            tl.scrubbing = false;
        }
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && overLane >= 0 && overKey < 0) {
            const int t = lanes[static_cast<size_t>(overLane)];
            const float at = std::clamp((timeAt(mouse.x) - delay) / duration, 0.0f, 1.0f);
            int near = -1;  // a key a few pixels away gets the property instead of a new key next to it
            for (size_t k = 0; k < a.keys.size(); ++k)
                if (std::fabs(keyX(a.keys[k]) - mouse.x) < 5.0f) near = static_cast<int>(k);
            if (near < 0) {
                AnimationKey k;
                k.time = std::round(at * 1000.0f) / 1000.0f;
                a.keys.push_back(k);
                near = static_cast<int>(a.keys.size()) - 1;
            }
            tl.key = near;
            setTrack(a, static_cast<size_t>(near), t);
            c = true;
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && overKey >= 0) {
            activate();
            tl.key = overKey;
            ImGui::OpenPopup("##keyMenu");
            tl.menuLane = overLane >= 0 ? lanes[static_cast<size_t>(overLane)] : -1;
        }
        if (ImGui::BeginPopup("##keyMenu")) {
            if (tl.key >= 0 && tl.key < static_cast<int>(a.keys.size())) {
                if (tl.menuLane >= 0 && tl.menuLane < kTrackCount &&
                    ImGui::MenuItem(trf("Remove {} from this key", tr(kTrackNames[tl.menuLane])).c_str())) {
                    clearTrack(a.keys[static_cast<size_t>(tl.key)], tl.menuLane);
                    c = true;
                }
                if (ImGui::MenuItem(tr("Duplicate key"))) {
                    AnimationKey copy = a.keys[static_cast<size_t>(tl.key)];
                    copy.time = std::min(1.0f, copy.time + 0.1f);
                    a.keys.push_back(copy);
                    tl.key = static_cast<int>(a.keys.size()) - 1;
                    c = true;
                }
                if (ImGui::MenuItem(tr("Delete key"))) {
                    a.keys.erase(a.keys.begin() + tl.key);
                    tl.key = -1;
                    c = true;
                }
            }
            ImGui::EndPopup();
        }
        if (hovered && overKey >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            char at[16];
            std::snprintf(at, sizeof at, "%.2f", delay + a.keys[static_cast<size_t>(overKey)].time * duration);
            ImGui::SetTooltip("%s", trf("Key at {} s (drag to move it, right click for more)", at).c_str());
        }
        sortKeys(a);

        // ---- the selected key's values
        if (tl.animation == a.name && tl.key >= 0 && tl.key < static_cast<int>(a.keys.size())) {
            if (editor::ui::beginProperties("##key")) {
                c |= keyEditor(a.keys[static_cast<size_t>(tl.key)]);
                editor::ui::propertyRow("");
                if (ui::smallButton(tr("Remove key"))) {
                    a.keys.erase(a.keys.begin() + tl.key);
                    tl.key = -1;
                    c = true;
                }
                editor::ui::endProperties();
            }
            sortKeys(a);
        } else if (a.keys.empty()) {
            ImGui::TextDisabled("%s", tr("No keys: add one with + key, or double-click a lane"));
        } else {
            ImGui::TextDisabled("%s", tr("Click a key to edit its values"));
        }
        ImGui::PopID();
        // the preview shows the animation at the playhead (seeking every frame: edits show at once)
        if (tl.animation == a.name && tl.showing && b.mode_ == UiBuilder::Mode::Document) {
            const int node = previewNode();
            if (node >= 0) b.preview_.seek(node, std::make_shared<AnimationDesc>(a), tl.time);
        }
        return c;
    }

    bool animationsEditor(std::vector<AnimationDesc>& list) {
        bool c = false;
        for (size_t i = 0; i < list.size(); ++i) {
            AnimationDesc& a = list[i];
            ImGui::PushID(static_cast<int>(i));
            const bool open = ImGui::TreeNodeEx("##anim", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", a.name.empty() ? tr("(unnamed)") : a.name.c_str());
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() + ImGui::GetCursorPosX() - 4);
            const bool remove = ui::smallButton("x");
            if (open) {
                if (editor::ui::beginProperties("##anim")) {
                    editor::ui::propertyRow(tr("Name"));
                    c |= uib::inputText("##name", a.name);
                    c |= dragFloat(tr("Duration (s)"), a.duration, 0.01f, 0.01f, 60.0f, "%.2f");
                    c |= dragFloat(tr("Delay (s)"), a.delay, 0.01f, 0.0f, 60.0f, "%.2f");
                    c |= enumCombo(tr("Easing"), a.easing, kEasingNames, static_cast<int>(Easing::Count));
                    editor::ui::propertyRow(tr("Repeat"), tr("Times it plays; 0 = forever"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= ImGui::DragInt("##repeat", &a.repeat, 0.1f, 0, 1000);
                    c |= checkbox(tr("Alternate"), a.alternate, tr("Every other time backwards (a pulse)"));
                    c |= checkbox(tr("Hold the end"), a.hold, tr("Keeps the last key when it ends (otherwise the element looks as before)"));
                    editor::ui::endProperties();
                }
                c |= timelineEditor(a);
                if (ui::smallButton(tr("Preview"))) previewAnimation(a);
                ImGui::SameLine();
                ImGui::TextDisabled("%s", tr("on the selected element"));
                ImGui::TreePop();
            }
            ImGui::PopID();
            if (remove) {
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                break;
            }
        }
        if (ui::smallButton(tr("+ animation"))) {
            AnimationDesc a = *builtinAnimation("fadeIn");
            a.name = "animation" + std::to_string(list.size() + 1);
            list.push_back(std::move(a));
            c = true;
        }
        return c;
    }

    // ---------------------------------------------------------------- the document
    bool tokensEditor(std::vector<std::pair<std::string, Color>>& list) {
        bool c = false;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
            std::string name = list[i].first;
            if (uib::inputText("##n", name)) {
                list[i].first = name;
                c = true;
            }
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - 4);
            float f[4] = {list[i].second.r, list[i].second.g, list[i].second.b, list[i].second.a};
            if (ImGui::ColorEdit4("##c", f, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_Uint8)) {
                list[i].second = {f[0], f[1], f[2], f[3]};
                c = true;
            }
            ImGui::SameLine(0, 4);
            if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) {
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                c = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ui::smallButton(tr("+ token"))) {
            list.emplace_back("color" + std::to_string(list.size() + 1), Color{1, 1, 1, 1});
            c = true;
        }
        return c;
    }

    bool classList(std::vector<StyleClass>& list, int& selected) {
        bool c = false;
        for (size_t i = 0; i < list.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(list[i].name.c_str(), selected == static_cast<int>(i))) selected = static_cast<int>(i);
            if (ImGui::BeginPopupContextItem("##ctx")) {
                if (ImGui::MenuItem(tr("Duplicate"))) {
                    StyleClass copy = list[i];
                    copy.name += "-copy";
                    list.insert(list.begin() + static_cast<ptrdiff_t>(i) + 1, copy);
                    c = true;
                }
                if (ImGui::MenuItem(tr("Delete"))) {
                    list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                    selected = -1;
                    c = true;
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
            if (c) break;
        }
        if (ui::smallButton(tr("+ class"))) {
            list.push_back({"class" + std::to_string(list.size() + 1), {}});
            selected = static_cast<int>(list.size()) - 1;
            c = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(?)");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A class named like a type (Button, Text, Slider...) styles every element of that type."));
        return c;
    }

    bool classEditor(StyleClass& cls) {
        bool c = false;
        if (editor::ui::beginProperties("##cls")) {
            editor::ui::propertyRow(tr("Class name"));
            c |= uib::inputText("##cname", cls.name);
            editor::ui::endProperties();
        }
        c |= stateTabs(cls.rule, nullptr);
        return c;
    }

    void document() {
        DocumentDesc& d = b.doc_;
        bool c = false;
        if (section(tr("Scaling"), ui::Icon::Window)) {
            editor::ui::hint(tr("Designed at the reference resolution; on other screens everything scales (match: 0 follows the width, 1 the height)."));
            if (editor::ui::beginProperties("##scaler")) {
                static const char* const modes[] = {TR_NOOP("Scale with screen"), TR_NOOP("Constant size")};
                c |= enumCombo(tr("Mode"), d.scaler.mode, modes, 2);
                if (d.scaler.mode == ScalerDesc::Mode::ScaleWithScreen) {
                    c |= dragVec2(tr("Reference"), d.scaler.reference, 1.0f, "%.0f", nullptr, 1, 16384);
                    editor::ui::propertyRow(tr("Match"), tr("0: width, 1: height, 0.5: both"));
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    c |= ImGui::SliderFloat("##match", &d.scaler.match, 0.0f, 1.0f, "%.2f");
                } else {
                    c |= dragFloat(tr("Scale"), d.scaler.scale, 0.01f, 0.1f, 10.0f, "%.2f");
                }
                editor::ui::endProperties();
            }
        }
        if (section(tr("Style sheets"), ui::Icon::Palette)) {
            for (size_t i = 0; i < d.styleSheets.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                AssetId id = d.styleSheets[i];
                if (uib::assetField(b.context_, "##sheet", id, AssetType::UiStyleSheet)) {
                    if (id) d.styleSheets[i] = id;
                    else d.styleSheets.erase(d.styleSheets.begin() + static_cast<ptrdiff_t>(i));
                    c = true;
                    ImGui::PopID();
                    break;
                }
                ImGui::PopID();
            }
            AssetId add = 0;
            ImGui::TextDisabled("%s", tr("Add:"));
            ImGui::SameLine();
            if (uib::assetField(b.context_, "##addsheet", add, AssetType::UiStyleSheet) && add) {
                d.styleSheets.push_back(add);
                c = true;
            }
        }
        if (section(tr("Color tokens"), ui::Icon::Palette)) {
            editor::ui::hint(tr("Named colors ($accent) used by styles: change a theme in one place. They override the style sheets' tokens."));
            c |= tokensEditor(d.tokens);
        }
        if (section(tr("Animations"), ui::Icon::Animation, !d.animations.empty())) {
            editor::ui::hint(tr("Keyframe animations by name: played by actions, as show / hide animations, and by Ui.Play in C#. They override the style sheets' and the built-in ones."));
            c |= animationsEditor(d.animations);
        }
        if (section(tr("Icons"), ui::Icon::Texture, !d.icons.empty())) {
            editor::ui::hint(tr("Images rich text shows with <icon=name>: gamepad buttons, currencies."));
            c |= iconsEditor(d.icons);
        }
        if (section(tr("Classes"), ui::Icon::List)) {
            c |= classList(d.classes, b.docClass_);
            if (b.docClass_ >= 0 && b.docClass_ < static_cast<int>(d.classes.size())) c |= classEditor(d.classes[static_cast<size_t>(b.docClass_)]);
        }
        if (section(tr("Variables"), ui::Icon::Text, !d.variables.empty())) {
            editor::ui::hint(tr("Start values of $variables (bindings read them; Ui.SetVar in C# and setVar actions change them)."));
            c |= argsEditor(d.variables, tr("name"), tr("value"));
        }
        if (section(tr("Navigation"), ui::Icon::Move)) {
            if (editor::ui::beginProperties("##docnav")) {
                c |= checkbox(tr("Gamepad / keyboard"), d.navigation, tr("Arrows / d-pad move the focus between controls, Enter / South presses, Escape / East cancels"));
                editor::ui::propertyRow(tr("First focus"));
                c |= nameCombo("first", d.firstFocus, names, tr("(the first control)"));
                editor::ui::endProperties();
            }
            ImGui::TextDisabled("%s", tr("On cancel (Escape / East): also sends UiCanceled"));
            c |= actionsEditor("cancel", d.onCancel);
        }
        if (c) changed();
    }

    // ---------------------------------------------------------------- style sheets
    void sheetLeft() {
        bool c = false;
        ImGui::SetCursorPos(ImVec2(6, 4));
        if (ImGui::Selectable(tr("Color tokens"), b.sheetClass_ < 0)) b.sheetClass_ = -1;
        ImGui::Separator();
        ImGui::TextDisabled("%s", tr("Classes"));
        const int before = b.sheetClass_;
        c |= classList(b.sheet_.classes, b.sheetClass_);
        if (before != b.sheetClass_) b.markChanged();  // the sample controls show the selected class
        if (c) changed();
    }

    void sheetRight() {
        bool c = false;
        if (b.sheetClass_ < 0 || b.sheetClass_ >= static_cast<int>(b.sheet_.classes.size())) {
            editor::ui::hint(tr("Tokens are named colors ($accent) the classes and documents use. A document's own tokens override them."));
            c |= tokensEditor(b.sheet_.tokens);
            if (section(tr("Animations"), ui::Icon::Animation, !b.sheet_.animations.empty())) c |= animationsEditor(b.sheet_.animations);
            if (section(tr("Icons"), ui::Icon::Texture, !b.sheet_.icons.empty())) c |= iconsEditor(b.sheet_.icons);
        } else {
            c |= classEditor(b.sheet_.classes[static_cast<size_t>(b.sheetClass_)]);
        }
        if (c) changed();
    }
};

void UiBuilder::drawInspector() {
    BuilderPanels panels(*this);
    if (mode_ == Mode::StyleSheet) {
        panels.sheetRight();
        return;
    }
    if (documentTab_) panels.document();
    else panels.element();
}

void UiBuilder::drawStyleSheet() {
    BuilderPanels panels(*this);
    panels.sheetLeft();
}

}  // namespace me::editor
