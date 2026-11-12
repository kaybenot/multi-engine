#pragma once
// Shared by the VFX Graph window's source files: canvas metrics, colors, small widgets.
#include <algorithm>
#include <cctype>
#include <string>

#include <imgui.h>

#include "VfxNodes.h"

namespace me::vfxgraph::ui {

// Canvas metrics in graph units (multiplied by the zoom on screen).
constexpr float kHeader = 24.0f;       // operator title
constexpr float kContextHeader = 36.0f;
constexpr float kBlockHeader = 24.0f;
constexpr float kRow = 22.0f;
constexpr float kPad = 8.0f;
constexpr float kPin = 5.0f;
constexpr float kField = 46.0f;        // one number field of an operator's inline value
constexpr float kContextWidth = 350.0f;
constexpr float kLabelColumn = 140.0f; // labels of context / block rows
constexpr float kBlockInset = 6.0f;
constexpr float kBlockGap = 4.0f;
constexpr float kAddRow = 26.0f;

inline ImU32 typeColor(PortType t, int alpha = 255) {
    const auto c = [&](int r, int g, int b) { return IM_COL32(r, g, b, alpha); };
    switch (t) {
        case PortType::Float: return c(132, 228, 231);
        case PortType::Vec2: return c(154, 239, 146);
        case PortType::Vec3: return c(246, 255, 154);
        case PortType::Vec4: return c(251, 203, 244);
        case PortType::Bool: return c(158, 140, 240);
        case PortType::Mat2:
        case PortType::Mat3:
        case PortType::Mat4:
        case PortType::DynamicMatrix: return c(143, 192, 223);
        case PortType::Texture2D: return c(255, 139, 139);
        case PortType::Flow: return c(235, 235, 240);
        default: return c(200, 200, 200);
    }
}

inline ImU32 contextColor(ContextKind k) {
    switch (k) {
        case ContextKind::Event: return IM_COL32(150, 92, 40, 255);
        case ContextKind::Spawn: return IM_COL32(150, 120, 40, 255);
        case ContextKind::Initialize: return IM_COL32(52, 112, 160, 255);
        case ContextKind::Update: return IM_COL32(56, 132, 92, 255);
        case ContextKind::OutputQuad:
        case ContextKind::OutputMesh: return IM_COL32(140, 64, 120, 255);
        case ContextKind::OutputLight: return IM_COL32(170, 140, 50, 255);
        default: return IM_COL32(86, 86, 92, 255);
    }
}

inline ImU32 operatorColor(const std::string& category) {
    auto starts = [&](const char* p) { return category.rfind(p, 0) == 0; };
    if (starts("VFX/Attributes") || starts("VFX/Attribute")) return IM_COL32(52, 112, 160, 255);
    if (starts("VFX")) return IM_COL32(110, 70, 150, 255);
    if (starts("Properties") || starts("Input")) return IM_COL32(56, 92, 150, 255);
    if (starts("Math")) return IM_COL32(64, 110, 72, 255);
    if (starts("Artistic")) return IM_COL32(120, 76, 140, 255);
    if (starts("Procedural")) return IM_COL32(150, 104, 48, 255);
    if (starts("UV")) return IM_COL32(48, 118, 120, 255);
    if (starts("Channel")) return IM_COL32(118, 84, 60, 255);
    if (starts("Custom")) return IM_COL32(140, 60, 90, 255);
    return IM_COL32(86, 86, 92, 255);
}

inline ImU32 blockColor(const std::string& category) {
    auto has = [&](const char* p) { return category.find(p) != std::string::npos; };
    if (has("Spawn")) return IM_COL32(112, 92, 40, 255);
    if (has("Position") || has("Shape")) return IM_COL32(44, 92, 128, 255);
    if (has("Force") || has("Velocity")) return IM_COL32(48, 108, 80, 255);
    if (has("Collision")) return IM_COL32(128, 72, 48, 255);
    if (has("Life") || has("Color")) return IM_COL32(118, 64, 110, 255);
    if (has("Event")) return IM_COL32(140, 100, 36, 255);
    if (has("Output")) return IM_COL32(100, 56, 120, 255);
    return IM_COL32(70, 72, 82, 255);
}

inline int resizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = s->data();
    }
    return 0;
}

inline bool inputString(const char* label, std::string& s, bool multiline = false, ImVec2 size = ImVec2(0, 0), ImGuiInputTextFlags extra = 0) {
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize | extra;
    if (multiline)
        return ImGui::InputTextMultiline(label, s.data(), s.capacity() + 1, size, flags | ImGuiInputTextFlags_AllowTabInput, resizeCallback, &s);
    return ImGui::InputText(label, s.data(), s.capacity() + 1, flags, resizeCallback, &s);
}

inline std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace me::vfxgraph::ui
