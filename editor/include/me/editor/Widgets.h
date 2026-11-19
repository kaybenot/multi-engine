#pragma once
// Small ImGui widgets shared by the editor and the editor parts of modules.
//
// sliderFloat / sliderInt: a slider for the usual range of a setting plus a number field next to
// it. The slider is only a convenience: the field takes any value within the hard limits (drag
// it, or double-click / Ctrl+click and type), so a setting is never stuck inside the slider's
// range. A value outside the slider range is kept and the slider shows it at its end.
#include <algorithm>
#include <cfloat>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <imgui.h>

namespace me::editor::ui {

namespace detail {
// The visible part of an ImGui label ("Name##id" -> "Name").
inline const char* labelEnd(const char* label) {
    const char* hash = std::strstr(label, "##");
    return hash ? hash : label + std::strlen(label);
}
inline void labelAfter(const char* label) {
    const char* end = labelEnd(label);
    if (end == label) return;
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label, end);
}
inline float fieldWidth(float full) { return std::clamp(full * 0.3f, 56.0f, 110.0f); }
}  // namespace detail

// me/editor/Undo.h: names the undo step of an edit of the next widgets
void undoRowLabel(const char* label);

inline bool sliderFloat(const char* label, float* v, float softMin, float softMax, const char* format = "%.3f", float hardMin = -FLT_MAX,
                        float hardMax = FLT_MAX, float dragSpeed = 0.0f) {
    if (detail::labelEnd(label) != label) undoRowLabel(label);
    ImGui::PushID(label);
    ImGui::BeginGroup();
    const float full = ImGui::CalcItemWidth();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float field = detail::fieldWidth(full);
    bool changed = false;
    // The slider works on a copy: dragging it can only produce values in its own range, while
    // a value typed into the field may lie outside (the slider then sits at its end).
    float s = std::clamp(*v, softMin, softMax);
    ImGui::SetNextItemWidth(std::max(1.0f, full - field - spacing));
    if (ImGui::SliderFloat("##slider", &s, softMin, softMax, "", ImGuiSliderFlags_NoRoundToFormat)) {
        *v = std::clamp(s, hardMin, hardMax);
        changed = true;
    }
    ImGui::SameLine(0, spacing);
    ImGui::SetNextItemWidth(field);
    const float speed = dragSpeed > 0.0f ? dragSpeed : std::max((softMax - softMin) / 300.0f, 1e-5f);
    changed |= ImGui::DragFloat("##value", v, speed, hardMin, hardMax, format, ImGuiSliderFlags_AlwaysClamp);
    detail::labelAfter(label);
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

inline bool sliderInt(const char* label, int* v, int softMin, int softMax, const char* format = "%d", int hardMin = INT_MIN,
                      int hardMax = INT_MAX) {
    if (detail::labelEnd(label) != label) undoRowLabel(label);
    ImGui::PushID(label);
    ImGui::BeginGroup();
    const float full = ImGui::CalcItemWidth();
    const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
    const float field = detail::fieldWidth(full);
    bool changed = false;
    int s = std::clamp(*v, softMin, softMax);
    ImGui::SetNextItemWidth(std::max(1.0f, full - field - spacing));
    if (ImGui::SliderInt("##slider", &s, softMin, softMax, "")) {
        *v = std::clamp(s, hardMin, hardMax);
        changed = true;
    }
    ImGui::SameLine(0, spacing);
    ImGui::SetNextItemWidth(field);
    const float speed = std::max(static_cast<float>(softMax - softMin) / 300.0f, 0.05f);
    changed |= ImGui::DragInt("##value", v, speed, hardMin, hardMax, format, ImGuiSliderFlags_AlwaysClamp);
    detail::labelAfter(label);
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

// A plain number field without an upper/lower bound other than the hard limits.
inline bool dragFloat(const char* label, float* v, float speed, float hardMin = -FLT_MAX, float hardMax = FLT_MAX, const char* format = "%.3f") {
    return ImGui::DragFloat(label, v, speed, hardMin, hardMax, format, ImGuiSliderFlags_AlwaysClamp);
}

// A bit mask of rendering layers (Model::layers, renderer feature filters): a button that lists
// the layers that are on and opens checkboxes for the first 16.
inline bool layerMask(const char* label, uint32_t& mask) {
    char text[64];
    if (mask == 0) std::snprintf(text, sizeof(text), "Nothing");
    else if (mask == 0xFFFFFFFFu) std::snprintf(text, sizeof(text), "Everything");
    else {
        int n = 0, first = -1;
        for (int i = 0; i < 32; ++i)
            if (mask & (1u << i)) {
                if (first < 0) first = i;
                ++n;
            }
        if (n == 1) std::snprintf(text, sizeof(text), "Layer %d", first);
        else std::snprintf(text, sizeof(text), "%d layers", n);
    }
    bool changed = false;
    ImGui::PushID(label);
    if (ImGui::Button(text, ImVec2(ImGui::CalcItemWidth(), 0))) ImGui::OpenPopup("mask");
    detail::labelAfter(label);
    if (ImGui::BeginPopup("mask")) {
        if (ImGui::Selectable("Everything")) mask = 0xFFFFFFFFu, changed = true;
        if (ImGui::Selectable("Nothing")) mask = 0, changed = true;
        ImGui::Separator();
        for (int i = 0; i < 16; ++i) {
            char name[16];
            std::snprintf(name, sizeof(name), "Layer %d", i);
            bool on = (mask & (1u << i)) != 0;
            if (ImGui::Checkbox(name, &on)) {
                mask = on ? mask | (1u << i) : mask & ~(1u << i);
                changed = true;
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

}  // namespace me::editor::ui
