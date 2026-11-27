#pragma once
// Shared by the VFX Graph window's source files: canvas metrics, colors, small widgets.
#include <algorithm>
#include <cctype>
#include <string>

#include <imgui.h>

#include "VfxGraph.h"
#include "me/editor/Colors.h"

namespace me::vfxgraph::ui {

namespace eui = ::me::editor::ui;  // the editor's colors and widgets (ui here is this file's namespace)

// Canvas metrics in graph units (multiplied by the zoom on screen): shared with arrange().
using layout::kAddRow;
using layout::kBlockGap;
using layout::kBlockHeader;
using layout::kBlockInset;
using layout::kContextHeader;
using layout::kContextWidth;
using layout::kHeader;
using layout::kRow;
constexpr float kPad = 8.0f;
constexpr float kPin = 5.0f;
constexpr float kField = 46.0f;        // one number field of an operator's inline value
constexpr float kLabelColumn = 140.0f; // labels of context / block rows

inline ImU32 typeColor(PortType t, int alpha = 255) {
    eui::Port port = eui::Port::Other;
    switch (t) {
        case PortType::Float: port = eui::Port::Scalar; break;
        case PortType::Vec2: port = eui::Port::Vector2; break;
        case PortType::Vec3: port = eui::Port::Vector3; break;
        case PortType::Vec4: port = eui::Port::Vector4; break;
        case PortType::Bool: port = eui::Port::Boolean; break;
        case PortType::Mat2:
        case PortType::Mat3:
        case PortType::Mat4:
        case PortType::DynamicMatrix: port = eui::Port::Matrix; break;
        case PortType::Texture2D: port = eui::Port::Texture; break;
        case PortType::Flow: port = eui::Port::Flow; break;
        default: break;
    }
    return eui::portColor(port, static_cast<float>(alpha) / 255.0f);
}

// Headers by what a context, an operator or a block is for (titles on them: Role::OnFill).
inline ImU32 contextColor(ContextKind k) {
    using eui::Hue;
    switch (k) {
        case ContextKind::Event: return eui::hueFill(Hue::Orange);
        case ContextKind::Spawn: return eui::hueFill(Hue::Yellow);
        case ContextKind::Initialize: return eui::hueFill(Hue::Sky);
        case ContextKind::Update: return eui::hueFill(Hue::Green);
        case ContextKind::OutputQuad:
        case ContextKind::OutputMesh:
        case ContextKind::OutputStrip: return eui::hueFill(Hue::Magenta);
        case ContextKind::OutputLight: return eui::hueFill(Hue::Amber);
        default: return eui::hueFill(Hue::Gray);
    }
}

inline ImU32 operatorColor(const std::string& category) {
    using eui::Hue;
    auto starts = [&](const char* p) { return category.rfind(p, 0) == 0; };
    if (starts("VFX/Attributes") || starts("VFX/Attribute")) return eui::hueFill(Hue::Sky);
    if (starts("VFX")) return eui::hueFill(Hue::Indigo);
    if (starts("Properties") || starts("Input")) return eui::hueFill(Hue::Blue);
    if (starts("Math")) return eui::hueFill(Hue::Green);
    if (starts("Artistic")) return eui::hueFill(Hue::Violet);
    if (starts("Procedural")) return eui::hueFill(Hue::Amber);
    if (starts("UV")) return eui::hueFill(Hue::Teal);
    if (starts("Channel")) return eui::hueFill(Hue::Sand);
    if (starts("Custom")) return eui::hueFill(Hue::Pink);
    return eui::hueFill(Hue::Gray);
}

// (the stripe on a block's left edge)
inline ImU32 blockColor(const std::string& category) {
    using eui::Hue;
    auto has = [&](const char* p) { return category.find(p) != std::string::npos; };
    if (has("Spawn")) return eui::hueFill(Hue::Yellow);
    if (has("Position") || has("Shape")) return eui::hueFill(Hue::Sky);
    if (has("Force") || has("Velocity")) return eui::hueFill(Hue::Green);
    if (has("Collision")) return eui::hueFill(Hue::Coral);
    if (has("Life") || has("Color")) return eui::hueFill(Hue::Magenta);
    if (has("Event")) return eui::hueFill(Hue::Amber);
    if (has("Output")) return eui::hueFill(Hue::Violet);
    return eui::hueFill(Hue::Gray);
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
