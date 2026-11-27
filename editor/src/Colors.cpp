#include "me/editor/Colors.h"

#include <algorithm>

#include "me/editor/EditorUi.h"

namespace me::editor::ui {

namespace {

ImVec4 mix(const ImVec4& a, const ImVec4& b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t}; }

// A hue that reads on the theme: darker and more saturated on light themes.
ImVec4 signal(float r, float g, float b, bool light) {
    return light ? ImVec4(r * 0.72f, g * 0.72f, b * 0.72f, 1.0f) : ImVec4(r, g, b, 1.0f);
}

}  // namespace

ImVec4 colorVec(Role role, float alpha) {
    const Theme& theme = currentTheme();
    const ImGuiStyle& style = ImGui::GetStyle();
    const bool light = theme.light;
    const ImVec4 text = style.Colors[ImGuiCol_Text];
    const ImVec4 background = style.Colors[ImGuiCol_WindowBg];
    ImVec4 c;
    switch (role) {
        case Role::Accent: c = theme.accent; break;
        case Role::Text: c = text; break;
        case Role::TextDim: c = style.Colors[ImGuiCol_TextDisabled]; break;
        case Role::Good: c = signal(0.36f, 0.80f, 0.44f, light); break;
        case Role::Warn: c = signal(1.00f, 0.78f, 0.31f, light); break;
        case Role::Bad: c = signal(1.00f, 0.35f, 0.31f, light); break;
        case Role::Playhead: c = signal(1.00f, 0.35f, 0.31f, light); break;
        case Role::Loop: c = signal(0.94f, 0.63f, 0.24f, light); break;
        case Role::Selection: c = light ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f); break;
        case Role::Grid: c = mix(background, text, 0.10f); break;
        case Role::GridMajor: c = mix(background, text, 0.22f); break;
        case Role::Lane: c = mix(background, text, 0.035f); break;
        case Role::LaneAlt: c = mix(background, text, 0.07f); break;
        case Role::Waveform: c = mix(background, text, light ? 0.75f : 0.85f); break;
        case Role::MeterBack: c = style.Colors[ImGuiCol_FrameBg]; break;
        case Role::MeterLow: c = signal(0.36f, 0.80f, 0.44f, light); break;
        case Role::MeterMid: c = signal(0.95f, 0.80f, 0.25f, light); break;
        case Role::MeterHigh: c = signal(1.00f, 0.30f, 0.26f, light); break;
        case Role::Handle: c = light ? ImVec4(0.12f, 0.12f, 0.12f, 1.0f) : ImVec4(0.96f, 0.96f, 0.96f, 1.0f); break;
        // (not from the theme's text and background: the picture under them is the game's, dark by default)
        case Role::PictureBack: c = ImVec4(0.0f, 0.0f, 0.0f, 1.0f); break;
        case Role::PictureText: c = ImVec4(0.86f, 0.86f, 0.86f, 1.0f); break;
        case Role::PictureTextDim: c = ImVec4(0.59f, 0.59f, 0.59f, 1.0f); break;
    }
    c.w *= alpha;
    return c;
}

ImU32 color(Role role, float alpha) { return ImGui::ColorConvertFloat4ToU32(colorVec(role, alpha)); }

ImU32 seriesColor(int index, float alpha) {
    static const float kSeries[][3] = {{0.35f, 0.59f, 0.90f}, {0.43f, 0.78f, 0.47f}, {0.90f, 0.59f, 0.27f}, {0.78f, 0.43f, 0.78f},
                                       {0.35f, 0.78f, 0.78f}, {0.86f, 0.78f, 0.35f}, {0.90f, 0.45f, 0.50f}, {0.60f, 0.55f, 0.90f}};
    const int count = static_cast<int>(sizeof(kSeries) / sizeof(kSeries[0]));
    const float* s = kSeries[((index % count) + count) % count];
    ImVec4 c = signal(s[0], s[1], s[2], currentTheme().light);
    c.w = alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

}  // namespace me::editor::ui
