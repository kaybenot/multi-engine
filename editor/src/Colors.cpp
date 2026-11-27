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

ImVec4 rgb(int r, int g, int b) { return {static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, 1.0f}; }

// Darker by `value`, with its color pushed away from gray by `saturation`: pale hues stay readable on a light
// background.
ImVec4 deepen(const ImVec4& c, float value, float saturation) {
    const float gray = c.x * 0.30f + c.y * 0.59f + c.z * 0.11f;
    auto channel = [&](float v) { return std::clamp((gray + (v - gray) * saturation) * value, 0.0f, 1.0f); };
    return {channel(c.x), channel(c.y), channel(c.z), c.w};
}

const ImVec4 kBlack(0.0f, 0.0f, 0.0f, 1.0f);
const ImVec4 kWhite(1.0f, 1.0f, 1.0f, 1.0f);

// The hues as they are on a dark background (in the order of Hue).
ImVec4 hueBase(Hue hue) {
    switch (hue) {
        case Hue::Red: return rgb(240, 90, 80);
        case Hue::Coral: return rgb(250, 125, 90);
        case Hue::Orange: return rgb(245, 160, 75);
        case Hue::Amber: return rgb(250, 200, 85);
        case Hue::Yellow: return rgb(245, 225, 100);
        case Hue::Sand: return rgb(212, 184, 128);
        case Hue::Lime: return rgb(150, 215, 105);
        case Hue::Green: return rgb(115, 215, 125);
        case Hue::Teal: return rgb(100, 215, 195);
        case Hue::Cyan: return rgb(100, 215, 245);
        case Hue::Sky: return rgb(140, 200, 255);
        case Hue::Blue: return rgb(100, 165, 250);
        case Hue::Indigo: return rgb(150, 150, 240);
        case Hue::Violet: return rgb(195, 140, 245);
        case Hue::Magenta: return rgb(225, 115, 225);
        case Hue::Pink: return rgb(240, 125, 175);
        case Hue::Steel: return rgb(165, 185, 210);
        case Hue::Gray: return rgb(170, 170, 176);
    }
    return rgb(170, 170, 176);
}

ImVec4 portBase(Port port) {
    switch (port) {
        case Port::Scalar: return rgb(132, 228, 231);
        case Port::Vector2: return rgb(154, 239, 146);
        case Port::Vector3: return rgb(246, 255, 154);
        case Port::Vector4: return rgb(251, 203, 244);
        case Port::Boolean: return rgb(158, 140, 240);
        case Port::Matrix: return rgb(143, 192, 223);
        case Port::Texture: return rgb(255, 139, 139);
        case Port::Flow: return rgb(235, 235, 240);
        case Port::Mask: return rgb(246, 226, 120);
        case Port::Curve: return rgb(251, 160, 220);
        case Port::Other: return rgb(200, 200, 200);
    }
    return rgb(200, 200, 200);
}

ImU32 pack(ImVec4 c, float alpha) {
    c.w *= alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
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
        case Role::Info: c = light ? ImVec4(0.12f, 0.42f, 0.80f, 1.0f) : ImVec4(0.42f, 0.68f, 1.00f, 1.0f); break;
        case Role::Playhead: c = signal(1.00f, 0.35f, 0.31f, light); break;
        case Role::Loop: c = signal(0.94f, 0.63f, 0.24f, light); break;
        case Role::Selection: c = light ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f); break;
        case Role::Highlight: c = light ? ImVec4(0.88f, 0.52f, 0.04f, 1.0f) : ImVec4(1.00f, 0.80f, 0.30f, 1.0f); break;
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
        // A canvas lies a step under the window: darker on dark themes, a little grayer on light ones (nodes
        // and cards on it are the light things there).
        case Role::Canvas: c = light ? mix(background, kBlack, 0.07f) : mix(background, kBlack, 0.22f); break;
        case Role::Paper: c = light ? mix(background, kWhite, 0.85f) : mix(background, kBlack, 0.20f); break;
        case Role::NodeBack: c = light ? mix(background, kWhite, 0.80f) : mix(background, text, 0.03f); break;
        case Role::NodePart: c = light ? mix(background, kBlack, 0.03f) : mix(background, text, 0.07f); break;
        case Role::NodePartHead: c = light ? mix(background, kBlack, 0.10f) : mix(background, text, 0.12f); break;
        case Role::Outline: {
            // (on a background that is nearly black a darker edge would not show: there the edge is lighter)
            const bool nearBlack = background.x + background.y + background.z < 0.24f;
            c = light ? mix(background, text, 0.45f) : nearBlack ? mix(background, text, 0.40f) : mix(background, kBlack, 0.50f);
            break;
        }
        case Role::Shadow: c = ImVec4(0.0f, 0.0f, 0.0f, light ? 0.10f : 0.28f); break;
        case Role::Shade: c = ImVec4(0.0f, 0.0f, 0.0f, light ? 0.10f : 0.25f); break;
        case Role::OnFill: c = ImVec4(0.96f, 0.96f, 0.96f, 1.0f); break;
        case Role::OnSignal: c = ImVec4(0.07f, 0.07f, 0.07f, 1.0f); break;
        case Role::Checker: c = ImVec4(0.35f, 0.35f, 0.35f, 1.0f); break;
        case Role::CheckerAlt: c = ImVec4(0.59f, 0.59f, 0.59f, 1.0f); break;
        // (not from the theme's text and background: the picture under them is the game's, dark by default)
        case Role::PictureBack: c = ImVec4(0.0f, 0.0f, 0.0f, 1.0f); break;
        case Role::PictureText: c = ImVec4(0.86f, 0.86f, 0.86f, 1.0f); break;
        case Role::PictureTextDim: c = ImVec4(0.59f, 0.59f, 0.59f, 1.0f); break;
        case Role::PictureMark: c = ImVec4(1.0f, 1.0f, 1.0f, 1.0f); break;
        case Role::PictureShade: c = ImVec4(0.09f, 0.10f, 0.12f, 1.0f); break;
        case Role::Stage: c = ImVec4(0.20f, 0.24f, 0.28f, 1.0f); break;
        case Role::StageDeep: c = ImVec4(0.12f, 0.13f, 0.15f, 1.0f); break;
    }
    c.w *= alpha;
    return c;
}

ImU32 color(Role role, float alpha) { return ImGui::ColorConvertFloat4ToU32(colorVec(role, alpha)); }

namespace {

ImVec4 seriesBase(int index) {
    static const float kSeries[][3] = {{0.35f, 0.59f, 0.90f}, {0.43f, 0.78f, 0.47f}, {0.90f, 0.59f, 0.27f}, {0.78f, 0.43f, 0.78f},
                                       {0.35f, 0.78f, 0.78f}, {0.86f, 0.78f, 0.35f}, {0.90f, 0.45f, 0.50f}, {0.60f, 0.55f, 0.90f}};
    const int count = static_cast<int>(sizeof(kSeries) / sizeof(kSeries[0]));
    const float* s = kSeries[((index % count) + count) % count];
    return {s[0], s[1], s[2], 1.0f};
}

}  // namespace

ImU32 seriesColor(int index, float alpha) {
    const ImVec4 s = seriesBase(index);
    ImVec4 c = signal(s.x, s.y, s.z, currentTheme().light);
    c.w = alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

ImU32 overlaySeriesColor(int index, float alpha) { return pack(seriesBase(index), alpha); }

ImVec4 hueColorVec(Hue hue, float alpha) {
    ImVec4 c = hueBase(hue);
    if (currentTheme().light) c = deepen(c, 0.66f, 1.25f);
    c.w *= alpha;
    return c;
}

ImU32 hueColor(Hue hue, float alpha) { return ImGui::ColorConvertFloat4ToU32(hueColorVec(hue, alpha)); }

// Muted enough for Role::OnFill text in both kinds of theme; a little lighter where everything around is light.
ImU32 hueFill(Hue hue, float alpha) { return pack(deepen(hueBase(hue), currentTheme().light ? 0.68f : 0.58f, 1.05f), alpha); }

ImU32 overlayColor(Hue hue, float alpha) { return pack(hueBase(hue), alpha); }

ImU32 portColor(Port port, float alpha) {
    ImVec4 c = portBase(port);
    if (currentTheme().light) c = deepen(c, 0.60f, 1.5f);  // pastels: lost on a light canvas as they are
    return pack(c, alpha);
}

ImU32 syntaxColor(Syntax syntax, float alpha) {
    const bool light = currentTheme().light;
    ImVec4 c;
    switch (syntax) {
        case Syntax::Plain: c = ImGui::GetStyle().Colors[ImGuiCol_Text]; break;
        case Syntax::Keyword: c = light ? rgb(0, 0, 220) : rgb(86, 156, 214); break;
        case Syntax::ControlKeyword: c = light ? rgb(160, 0, 200) : rgb(197, 134, 192); break;
        case Syntax::Comment: c = light ? rgb(0, 128, 0) : rgb(106, 153, 85); break;
        case Syntax::DocComment: c = light ? rgb(60, 130, 80) : rgb(96, 139, 78); break;
        case Syntax::String: c = light ? rgb(163, 21, 21) : rgb(206, 145, 120); break;
        case Syntax::StringEscape: c = light ? rgb(190, 90, 0) : rgb(215, 186, 125); break;
        case Syntax::Number: c = light ? rgb(9, 134, 88) : rgb(181, 206, 168); break;
        case Syntax::Preprocessor: c = light ? rgb(110, 110, 110) : rgb(155, 155, 155); break;
        case Syntax::Excluded: c = light ? rgb(160, 160, 160) : rgb(110, 110, 110); break;
        case Syntax::Type: c = light ? rgb(38, 127, 153) : rgb(78, 201, 176); break;
        case Syntax::Interface: c = light ? rgb(70, 125, 60) : rgb(184, 215, 163); break;
        case Syntax::Method: c = light ? rgb(121, 94, 38) : rgb(220, 220, 170); break;
        case Syntax::Variable: c = light ? rgb(0, 40, 130) : rgb(156, 220, 254); break;
        case Syntax::Constant: c = light ? rgb(0, 112, 193) : rgb(79, 193, 255); break;
        case Syntax::Label: c = light ? rgb(70, 70, 70) : rgb(200, 200, 200); break;
    }
    return pack(c, alpha);
}

}  // namespace me::editor::ui
