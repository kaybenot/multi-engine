#include "me/editor/Controls.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"

namespace me::editor::ui {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kArcFrom = kPi * 0.75f;  // the knob's arc: from bottom left, clockwise, to bottom right
constexpr float kArcSpan = kPi * 1.5f;

int autoDecimals(float magnitude) {
    magnitude = std::fabs(magnitude);
    if (magnitude >= 100.0f) return 0;
    if (magnitude >= 10.0f) return 1;
    if (magnitude >= 1.0f) return 2;
    return 3;
}

float clampToSpec(float v, const ValueSpec& spec) {
    v = std::clamp(v, std::min(spec.min, spec.max), std::max(spec.min, spec.max));
    return spec.integer ? std::round(v) : v;
}

// Typing a value over a control: which one, and its text.
ImGuiID g_typing = 0;
char g_text[64] = {};
bool g_focusText = false;

// The common input of both controls on the item just added: drag along `axis` (0 = x, 1 = y up), the wheel, a
// double-click, Ctrl + click to type. Returns true when *value changed.
bool handleInput(ImGuiID id, float* value, const ValueSpec& spec, int axis, float pixelsForRange) {
    ImGuiIO& io = ImGui::GetIO();
    bool changed = false;
    float normal = valueToNormal(*value, spec);
    if (ImGui::IsItemActivated() && io.KeyCtrl) {
        g_typing = id;
        g_focusText = true;
        std::snprintf(g_text, sizeof(g_text), "%s", formatValue(*value, spec).c_str());
        return false;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const float v = clampToSpec(spec.defaultValue, spec);
        if (v != *value) {
            *value = v;
            changed = true;
        }
        return changed;
    }
    if (ImGui::IsItemActive() && !io.KeyCtrl) {
        const float delta = axis == 0 ? io.MouseDelta.x : -io.MouseDelta.y;
        if (delta != 0.0f) {
            const float fine = io.KeyShift ? 0.1f : 1.0f;
            normal = std::clamp(normal + delta / std::max(20.0f, pixelsForRange) * fine, 0.0f, 1.0f);
            const float v = clampToSpec(normalToValue(normal, spec), spec);
            if (v != *value) {
                *value = v;
                changed = true;
            }
        }
    }
    if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f && !io.KeyCtrl) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);  // the window under it does not scroll
        const float step = spec.integer ? 1.0f / std::max(1.0f, std::fabs(spec.max - spec.min)) : (io.KeyShift ? 0.001f : 0.01f);
        normal = std::clamp(normal + (io.MouseWheel > 0.0f ? step : -step), 0.0f, 1.0f);
        const float v = clampToSpec(normalToValue(normal, spec), spec);
        if (v != *value) {
            *value = v;
            changed = true;
        }
    }
    return changed;
}

// The text field that replaces a control while a value is typed. True when a value was taken.
bool typingField(ImGuiID id, float* value, const ValueSpec& spec, ImVec2 at, float width) {
    if (g_typing != id) return false;
    ImGui::SetCursorScreenPos(at);
    ImGui::SetNextItemWidth(width);
    if (g_focusText) {
        ImGui::SetKeyboardFocusHere();
        g_focusText = false;
    }
    ImGui::PushID(static_cast<int>(id));
    const bool enter = ImGui::InputText("##type", g_text, sizeof(g_text), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    const bool done = enter || (ImGui::IsItemDeactivated() && !ImGui::IsItemActive());
    ImGui::PopID();
    bool changed = false;
    if (done) {
        float v = *value;
        if (enter && parseValue(g_text, spec, v)) {
            v = clampToSpec(v, spec);
            changed = v != *value;
            *value = v;
        }
        g_typing = 0;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) g_typing = 0;
    return changed;
}

}  // namespace

float valueToNormal(float value, const ValueSpec& spec) {
    const float lo = spec.min, hi = spec.max;
    if (hi == lo) return 0.0f;
    if (spec.scale == ValueScale::Log && lo > 0.0f && hi > 0.0f)
        return std::clamp(std::log(std::max(value, lo) / lo) / std::log(hi / lo), 0.0f, 1.0f);
    return std::clamp((value - lo) / (hi - lo), 0.0f, 1.0f);
}

float normalToValue(float normal, const ValueSpec& spec) {
    normal = std::clamp(normal, 0.0f, 1.0f);
    const float lo = spec.min, hi = spec.max;
    if (spec.scale == ValueScale::Log && lo > 0.0f && hi > 0.0f) return lo * std::pow(hi / lo, normal);
    return lo + (hi - lo) * normal;
}

std::string formatValue(float value, const ValueSpec& spec) {
    char buf[64];
    const std::string unit = spec.unit ? spec.unit : "";
    if (spec.integer) {
        std::snprintf(buf, sizeof(buf), "%d%s%s", static_cast<int>(std::lround(value)), unit.empty() ? "" : " ", unit.c_str());
        return buf;
    }
    float v = value;
    std::string u = unit;
    if (unit == "Hz" && std::fabs(v) >= 1000.0f) {
        v /= 1000.0f;
        u = "kHz";
    } else if (unit == "s" && std::fabs(v) < 1.0f) {
        v *= 1000.0f;
        u = "ms";
    } else if (unit == "%") {
        v *= 100.0f;
    } else if (unit == "dB" && spec.scale == ValueScale::Decibel && value <= std::min(spec.min, spec.max) + 1e-4f && spec.min <= -60.0f) {
        return "-inf dB";
    }
    int decimals = spec.decimals >= 0 && u == unit ? spec.decimals : autoDecimals(v);
    if (spec.decimals < 0 && (u == "dB" || u == "st" || u == "ct")) decimals = std::min(decimals, 1);  // a tenth is fine enough
    if (u == "dB" || u == "st" || u == "ct") std::snprintf(buf, sizeof(buf), "%+.*f %s", decimals, v, u.c_str());
    else if (u == "%") std::snprintf(buf, sizeof(buf), "%.*f%%", std::min(decimals, 1), v);
    else std::snprintf(buf, sizeof(buf), "%.*f%s%s", decimals, v, u.empty() ? "" : " ", u.c_str());
    return buf;
}

bool parseValue(const char* text, const ValueSpec& spec, float& value) {
    if (!text) return false;
    char* end = nullptr;
    const double number = std::strtod(text, &end);
    if (end == text) return false;
    double v = number;
    std::string rest(end);
    rest.erase(std::remove_if(rest.begin(), rest.end(), [](unsigned char c) { return std::isspace(c) != 0; }), rest.end());
    std::transform(rest.begin(), rest.end(), rest.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string unit = spec.unit ? spec.unit : "";
    if (!rest.empty() && rest[0] == 'k') v *= 1000.0;
    if (rest == "ms" && unit == "s") v /= 1000.0;
    if (unit == "%") v /= 100.0;
    value = static_cast<float>(v);
    return std::isfinite(value);
}

bool knob(const char* label, float* value, const ValueSpec& spec, float size, float modulated) {
    const float fs = ImGui::GetFontSize();
    if (size <= 0.0f) size = fs * 2.6f;
    ImGui::PushID(label);
    const ImGuiID id = ImGui::GetID("##knob");
    const char* labelEnd = std::strstr(label, "##");
    const std::string shown(label, labelEnd ? labelEnd : label + std::strlen(label));
    const float width = std::max({size, fs * 4.2f, ImGui::CalcTextSize(shown.c_str()).x});
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::BeginGroup();
    ImGui::InvisibleButton("##knob", ImVec2(width, size), ImGuiButtonFlags_MouseButtonLeft);
    logItemText(shown.c_str());
    bool changed = handleInput(id, value, spec, 1, 180.0f);
    // the dial
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 c(at.x + width * 0.5f, at.y + size * 0.5f);
    const float r = size * 0.5f - 2.0f;
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    dl->AddCircleFilled(c, r, ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), 32);
    auto arc = [&](float from, float to, ImU32 col, float thickness) {
        if (to <= from) return;
        dl->PathArcTo(c, r - thickness * 0.5f - 1.0f, kArcFrom + kArcSpan * from, kArcFrom + kArcSpan * to, 24);
        dl->PathStroke(col, thickness);
    };
    arc(0.0f, 1.0f, color(Role::MeterBack), 3.0f);
    const float n = valueToNormal(*value, spec);
    // a range around zero (gain, pan) fills from zero; any other from its start
    const float base = spec.min < 0.0f && spec.max > 0.0f ? valueToNormal(0.0f, spec) : 0.0f;
    const float from = std::min(base, n);
    const float to = std::max(base, n);
    arc(from, to, color(Role::Accent), 3.0f);
    const float angle = kArcFrom + kArcSpan * n;
    dl->AddLine(c, ImVec2(c.x + std::cos(angle) * (r - 3.0f), c.y + std::sin(angle) * (r - 3.0f)), color(Role::Text), 2.0f);
    if (!std::isnan(modulated)) {  // where it is now
        const float m = valueToNormal(modulated, spec);
        const float a = kArcFrom + kArcSpan * m;
        dl->AddCircleFilled(ImVec2(c.x + std::cos(a) * (r - 1.0f), c.y + std::sin(a) * (r - 1.0f)), 3.0f, color(Role::Warn));
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetTooltip("%s: %s", shown.c_str(), formatValue(*value, spec).c_str());
    // the label and the value under it
    const ImVec2 textSize = ImGui::CalcTextSize(shown.c_str());
    ImGui::SetCursorScreenPos(ImVec2(at.x + (width - textSize.x) * 0.5f, at.y + size + 1.0f));
    ImGui::TextUnformatted(shown.c_str());
    const std::string valueText = formatValue(*value, spec);
    const ImVec2 valueSize = ImGui::CalcTextSize(valueText.c_str());
    ImGui::SetCursorScreenPos(ImVec2(at.x + (width - valueSize.x) * 0.5f, at.y + size + 1.0f + ImGui::GetTextLineHeight()));
    ImGui::TextDisabled("%s", valueText.c_str());
    changed |= typingField(id, value, spec, ImVec2(at.x, at.y + size * 0.5f - ImGui::GetFrameHeight() * 0.5f), std::max(width, fs * 5.0f));
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

bool valueSlider(const char* label, float* value, const ValueSpec& spec, float width, float modulated) {
    ImGui::PushID(label);
    const ImGuiID id = ImGui::GetID("##slider");
    const char* labelEnd = std::strstr(label, "##");
    const std::string shown(label, labelEnd ? labelEnd : label + std::strlen(label));
    if (width <= 0.0f) width = ImGui::CalcItemWidth();
    const float h = ImGui::GetFrameHeight();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::BeginGroup();
    ImGui::InvisibleButton("##slider", ImVec2(width, h), ImGuiButtonFlags_MouseButtonLeft);
    logItemText(shown.c_str());
    // a click (not a drag) jumps to where it was clicked, like a slider; then dragging moves it
    ImGuiIO& io = ImGui::GetIO();
    bool changed = false;
    if (ImGui::IsItemActivated() && !io.KeyCtrl && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const float v = clampToSpec(normalToValue((io.MousePos.x - at.x) / std::max(1.0f, width), spec), spec);
        if (v != *value) {
            *value = v;
            changed = true;
        }
    }
    changed |= handleInput(id, value, spec, 0, width);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    const ImVec2 b(at.x + width, at.y + h);
    const float round = rounding(Shape::Frame);
    dl->AddRectFilled(at, b, ImGui::GetColorU32(hot ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg), round);
    const float n = valueToNormal(*value, spec);
    const float base = spec.min < 0.0f && spec.max > 0.0f ? valueToNormal(0.0f, spec) : 0.0f;  // around zero: from zero
    const float x0 = at.x + width * std::min(base, n);
    const float x1 = at.x + width * std::max(base, n);
    if (x1 > x0) dl->AddRectFilled(ImVec2(x0, at.y + 1.0f), ImVec2(x1, b.y - 1.0f), color(Role::Accent, hot ? 0.55f : 0.4f), round);
    if (!std::isnan(modulated)) {
        const float mx = at.x + width * valueToNormal(modulated, spec);
        dl->AddLine(ImVec2(mx, at.y + 1.0f), ImVec2(mx, b.y - 1.0f), color(Role::Warn), 2.0f);
    }
    const std::string text = formatValue(*value, spec);
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    dl->AddText(ImVec2(at.x + (width - ts.x) * 0.5f, at.y + (h - ts.y) * 0.5f), color(Role::Text), text.c_str());
    changed |= typingField(id, value, spec, at, width);
    ImGui::EndGroup();
    if (!shown.empty()) {
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(shown.c_str());
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::ui
