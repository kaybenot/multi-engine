#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include <imgui_internal.h>
#include <nlohmann/json.hpp>

namespace me::editor::ui {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr float kPi = 3.14159265f;

ImVec2 operator+(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
ImVec2 operator-(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
ImVec2 operator*(ImVec2 a, float s) { return ImVec2(a.x * s, a.y * s); }

ImU32 textColor() { return ImGui::GetColorU32(ImGuiCol_Text); }

// Theme state
Theme g_theme;
bool g_themeSet = false;

// Toolbar state
struct ToolbarState {
    bool first = true;
    float height = 0.0f;
};
ToolbarState g_toolbar;

void spaceBetweenToolbarItems() {
    if (!g_toolbar.first) ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x * 0.5f);
    g_toolbar.first = false;
}

}  // namespace

// ============================================================================ icons

void drawIcon(ImDrawList* d, Icon icon, ImVec2 c, float s, ImU32 col) {
    const float h = s * 0.5f;
    const float t = std::max(1.0f, s / 11.0f);  // line width
    auto P = [&](float x, float y) { return ImVec2(c.x + x * h, c.y + y * h); };  // -1..1 box
    auto line = [&](float x0, float y0, float x1, float y1, float w = 0) { d->AddLine(P(x0, y0), P(x1, y1), col, w > 0 ? w : t); };
    auto arrowHead = [&](ImVec2 tip, ImVec2 dir, float len) {  // filled
        const float l = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        if (l <= 0) return;
        dir = dir * (1.0f / l);
        const ImVec2 n(-dir.y, dir.x);
        d->AddTriangleFilled(tip, tip - dir * len + n * (len * 0.6f), tip - dir * len - n * (len * 0.6f), col);
    };
    auto rect = [&](float x0, float y0, float x1, float y1, bool filled, float rounding = 0) {
        if (filled) d->AddRectFilled(P(x0, y0), P(x1, y1), col, rounding * h);
        else d->AddRect(P(x0, y0), P(x1, y1), col, rounding * h, t);
    };
    auto page = [&]() {  // a sheet with a folded corner
        const ImVec2 pts[] = {P(-0.6f, -0.9f), P(0.25f, -0.9f), P(0.65f, -0.5f), P(0.65f, 0.9f), P(-0.6f, 0.9f)};
        d->AddPolyline(pts, 5, col, t, ImDrawFlags_Closed);
        line(0.25f, -0.9f, 0.25f, -0.5f);
        line(0.25f, -0.5f, 0.65f, -0.5f);
    };
    auto cube = [&](bool filled) {
        const ImVec2 top[] = {P(0, -0.95f), P(0.85f, -0.5f), P(0, -0.05f), P(-0.85f, -0.5f)};
        const ImVec2 left[] = {P(-0.85f, -0.5f), P(0, -0.05f), P(0, 0.95f), P(-0.85f, 0.5f)};
        const ImVec2 right[] = {P(0, -0.05f), P(0.85f, -0.5f), P(0.85f, 0.5f), P(0, 0.95f)};
        if (filled) {
            const ImU32 a = (col & 0x00FFFFFF) | (static_cast<ImU32>(((col >> 24) & 255) * 0.55f) << 24);
            d->AddConvexPolyFilled(top, 4, col);
            d->AddConvexPolyFilled(left, 4, a);
            d->AddConvexPolyFilled(right, 4, (col & 0x00FFFFFF) | (static_cast<ImU32>(((col >> 24) & 255) * 0.8f) << 24));
        } else {
            const ImVec2 outline[] = {P(0, -0.95f), P(0.85f, -0.5f), P(0.85f, 0.5f), P(0, 0.95f), P(-0.85f, 0.5f), P(-0.85f, -0.5f)};
            d->AddPolyline(outline, 6, col, t, ImDrawFlags_Closed);
            line(-0.85f, -0.5f, 0, -0.05f);
            line(0.85f, -0.5f, 0, -0.05f);
            line(0, -0.05f, 0, 0.95f);
        }
    };
    auto folder = [&](bool open) {
        const ImVec2 back[] = {P(-0.9f, -0.7f), P(-0.3f, -0.7f), P(-0.15f, -0.5f), P(0.9f, -0.5f), P(0.9f, 0.75f), P(-0.9f, 0.75f)};
        if (open) {
            d->AddPolyline(back, 6, col, t, ImDrawFlags_Closed);
            const ImVec2 front[] = {P(-0.9f, 0.75f), P(-0.6f, -0.15f), P(1.0f, -0.15f), P(0.7f, 0.75f)};
            d->AddConvexPolyFilled(front, 4, col);
        } else {
            d->AddConvexPolyFilled(back, 6, col);
        }
    };
    switch (icon) {
        case Icon::None:
        case Icon::Count: break;
        case Icon::Move:
            line(-0.85f, 0, 0.85f, 0);
            line(0, -0.85f, 0, 0.85f);
            arrowHead(P(1, 0), ImVec2(1, 0), h * 0.42f);
            arrowHead(P(-1, 0), ImVec2(-1, 0), h * 0.42f);
            arrowHead(P(0, -1), ImVec2(0, -1), h * 0.42f);
            arrowHead(P(0, 1), ImVec2(0, 1), h * 0.42f);
            break;
        case Icon::Rotate:
        case Icon::Refresh: {
            const float r = h * 0.75f;
            d->PathArcTo(c, r, kPi * -0.35f, kPi * 1.25f, 24);
            d->PathStroke(col, t);
            const ImVec2 end(c.x + std::cos(kPi * -0.35f) * r, c.y + std::sin(kPi * -0.35f) * r);
            arrowHead(end + ImVec2(h * 0.15f, h * 0.25f), ImVec2(0.6f, 1.0f), h * 0.45f);
            if (icon == Icon::Rotate) d->AddCircleFilled(c, t * 1.2f, col);
            break;
        }
        case Icon::Scale:
            rect(-0.9f, -0.1f, 0.1f, 0.9f, false);
            line(-0.1f, 0.1f, 0.8f, -0.8f);
            arrowHead(P(0.95f, -0.95f), ImVec2(1, -1), h * 0.5f);
            line(0.35f, -0.9f, 0.9f, -0.9f, t * 0.8f);
            line(0.9f, -0.9f, 0.9f, -0.35f, t * 0.8f);
            break;
        case Icon::World:
            d->AddCircle(c, h * 0.9f, col, 24, t);
            d->AddEllipse(c, ImVec2(h * 0.4f, h * 0.9f), col, 0, 20, t);
            line(-0.9f, 0, 0.9f, 0);
            break;
        case Icon::Local:
            line(-0.7f, 0.7f, 0.85f, 0.7f);
            line(-0.7f, 0.7f, -0.7f, -0.85f);
            line(-0.7f, 0.7f, 0.25f, -0.25f);
            arrowHead(P(1, 0.7f), ImVec2(1, 0), h * 0.4f);
            arrowHead(P(-0.7f, -1), ImVec2(0, -1), h * 0.4f);
            arrowHead(P(0.4f, -0.4f), ImVec2(1, -1), h * 0.4f);
            break;
        case Icon::Snap:  // magnet
            d->PathArcTo(P(0, 0.05f), h * 0.6f, 0, kPi, 16);
            d->PathStroke(col, t * 2.2f);
            rect(-0.82f, -0.85f, -0.38f, 0.05f, false);
            rect(0.38f, -0.85f, 0.82f, 0.05f, false);
            rect(-0.82f, -0.85f, -0.38f, -0.5f, true);
            rect(0.38f, -0.85f, 0.82f, -0.5f, true);
            break;
        case Icon::Eye:
        case Icon::EyeOff:
            d->PathArcTo(P(0, 0.9f), h * 1.3f, kPi * 1.22f, kPi * 1.78f, 16);
            d->PathStroke(col, t);
            d->PathArcTo(P(0, -0.9f), h * 1.3f, kPi * 0.22f, kPi * 0.78f, 16);
            d->PathStroke(col, t);
            d->AddCircleFilled(c, h * 0.3f, col, 12);
            if (icon == Icon::EyeOff) line(-0.85f, 0.85f, 0.85f, -0.85f, t * 1.3f);
            break;
        case Icon::Lock:
        case Icon::Unlock:
            rect(-0.7f, -0.1f, 0.7f, 0.9f, true, 0.15f);
            if (icon == Icon::Lock) d->PathArcTo(P(0, -0.35f), h * 0.45f, kPi, kPi * 2, 12);
            else d->PathArcTo(P(0.55f, -0.45f), h * 0.45f, kPi, kPi * 2, 12);
            d->PathStroke(col, t * 1.3f);
            if (icon == Icon::Lock) {
                line(-0.45f, -0.35f, -0.45f, -0.1f, t * 1.3f);
                line(0.45f, -0.35f, 0.45f, -0.1f, t * 1.3f);
            } else {
                line(0.1f, -0.45f, 0.1f, -0.1f, t * 1.3f);
            }
            break;
        case Icon::Camera:
            rect(-0.9f, -0.5f, 0.35f, 0.55f, true, 0.12f);
            d->AddTriangleFilled(P(0.35f, 0.02f), P(0.95f, -0.45f), P(0.95f, 0.5f), col);
            break;
        case Icon::Light:
            d->AddCircleFilled(c, h * 0.38f, col, 16);
            for (int i = 0; i < 8; ++i) {
                const float a = i * kPi / 4;
                line(std::cos(a) * 0.6f, std::sin(a) * 0.6f, std::cos(a) * 0.92f, std::sin(a) * 0.92f);
            }
            break;
        case Icon::Plus:
            line(-0.75f, 0, 0.75f, 0, t * 1.3f);
            line(0, -0.75f, 0, 0.75f, t * 1.3f);
            break;
        case Icon::Minus: line(-0.75f, 0, 0.75f, 0, t * 1.3f); break;
        case Icon::Search:
            d->AddCircle(P(-0.15f, -0.15f), h * 0.55f, col, 20, t * 1.2f);
            line(0.25f, 0.25f, 0.85f, 0.85f, t * 1.6f);
            break;
        case Icon::Folder: folder(false); break;
        case Icon::FolderOpen: folder(true); break;
        case Icon::File: page(); break;
        case Icon::Script:
            page();
            line(-0.15f, 0.0f, -0.35f, 0.25f);
            line(-0.35f, 0.25f, -0.15f, 0.5f);
            line(0.15f, 0.0f, 0.35f, 0.25f);
            line(0.35f, 0.25f, 0.15f, 0.5f);
            break;
        case Icon::Text:
            page();
            line(-0.35f, -0.15f, 0.35f, -0.15f);
            line(-0.35f, 0.15f, 0.35f, 0.15f);
            line(-0.35f, 0.45f, 0.15f, 0.45f);
            break;
        case Icon::Model:
        case Icon::Entity: cube(false); break;
        case Icon::Prefab: cube(true); break;
        case Icon::Package:
            rect(-0.85f, -0.6f, 0.85f, 0.85f, false, 0.08f);
            line(-0.85f, -0.6f, -0.6f, -0.9f);
            line(0.85f, -0.6f, 0.6f, -0.9f);
            line(-0.6f, -0.9f, 0.6f, -0.9f);
            rect(-0.2f, -0.6f, 0.2f, 0.0f, true);
            break;
        case Icon::Texture:
            rect(-0.9f, -0.75f, 0.9f, 0.75f, false, 0.1f);
            d->AddTriangleFilled(P(-0.7f, 0.6f), P(-0.15f, -0.2f), P(0.35f, 0.6f), col);
            d->AddTriangleFilled(P(0.05f, 0.6f), P(0.4f, 0.1f), P(0.75f, 0.6f), col);
            d->AddCircleFilled(P(0.45f, -0.35f), h * 0.15f, col, 10);
            break;
        case Icon::Scene:
            rect(-0.9f, -0.75f, 0.9f, 0.75f, false, 0.1f);
            line(-0.9f, 0.3f, 0.9f, 0.3f);
            d->AddTriangleFilled(P(-0.55f, 0.3f), P(-0.15f, -0.45f), P(0.25f, 0.3f), col);
            rect(0.35f, -0.15f, 0.65f, 0.3f, true);
            break;
        case Icon::Material:
            d->AddCircleFilled(c, h * 0.85f, col, 24);
            d->AddCircleFilled(P(-0.3f, -0.3f), h * 0.25f, color(Role::OnFill, 0.55f), 12);
            break;
        case Icon::Audio:
            rect(-0.85f, -0.3f, -0.45f, 0.3f, true);
            d->AddTriangleFilled(P(-0.55f, 0), P(0.05f, -0.75f), P(0.05f, 0.75f), col);
            d->PathArcTo(P(0.05f, 0), h * 0.4f, -kPi * 0.3f, kPi * 0.3f, 8);
            d->PathStroke(col, t);
            d->PathArcTo(P(0.05f, 0), h * 0.75f, -kPi * 0.3f, kPi * 0.3f, 10);
            d->PathStroke(col, t);
            break;
        case Icon::Animation: {
            auto diamond = [&](float x, float y, float r, bool filled) {
                const ImVec2 pts[] = {P(x, y - r), P(x + r, y), P(x, y + r), P(x - r, y)};
                if (filled) d->AddConvexPolyFilled(pts, 4, col);
                else d->AddPolyline(pts, 4, col, t, ImDrawFlags_Closed);
            };
            diamond(-0.4f, 0, 0.5f, true);
            diamond(0.45f, 0, 0.4f, false);
            break;
        }
        case Icon::Server:
            rect(-0.8f, -0.85f, 0.8f, -0.1f, false, 0.1f);
            rect(-0.8f, 0.1f, 0.8f, 0.85f, false, 0.1f);
            d->AddCircleFilled(P(0.45f, -0.47f), t * 1.1f, col);
            d->AddCircleFilled(P(0.45f, 0.47f), t * 1.1f, col);
            line(-0.5f, -0.47f, 0.1f, -0.47f);
            line(-0.5f, 0.47f, 0.1f, 0.47f);
            break;
        case Icon::Client:
            rect(-0.9f, -0.75f, 0.9f, 0.4f, false, 0.08f);
            line(0, 0.4f, 0, 0.75f);
            line(-0.45f, 0.8f, 0.45f, 0.8f);
            break;
        case Icon::Window:
            rect(-0.9f, -0.75f, 0.9f, 0.75f, false, 0.1f);
            rect(-0.9f, -0.75f, 0.9f, -0.35f, true, 0.1f);
            break;
        case Icon::Gear: {
            d->AddCircle(c, h * 0.55f, col, 20, t * 1.6f);
            d->AddCircleFilled(c, h * 0.18f, col, 10);
            for (int i = 0; i < 8; ++i) {
                const float a = i * kPi / 4;
                line(std::cos(a) * 0.62f, std::sin(a) * 0.62f, std::cos(a) * 0.95f, std::sin(a) * 0.95f, t * 2.0f);
            }
            break;
        }
        case Icon::Grid:
            rect(-0.85f, -0.85f, -0.1f, -0.1f, true, 0.1f);
            rect(0.1f, -0.85f, 0.85f, -0.1f, true, 0.1f);
            rect(-0.85f, 0.1f, -0.1f, 0.85f, true, 0.1f);
            rect(0.1f, 0.1f, 0.85f, 0.85f, true, 0.1f);
            break;
        case Icon::List:
            for (float y : {-0.6f, 0.0f, 0.6f}) {
                d->AddCircleFilled(P(-0.7f, y), t * 1.1f, col);
                line(-0.35f, y, 0.85f, y);
            }
            break;
        case Icon::Filter: {
            const ImVec2 pts[] = {P(-0.9f, -0.8f), P(0.9f, -0.8f), P(0.15f, 0.05f), P(0.15f, 0.85f), P(-0.15f, 0.65f), P(-0.15f, 0.05f)};
            d->AddPolyline(pts, 6, col, t, ImDrawFlags_Closed);
            break;
        }
        case Icon::ChevronRight:
            line(-0.3f, -0.6f, 0.3f, 0, t * 1.3f);
            line(0.3f, 0, -0.3f, 0.6f, t * 1.3f);
            break;
        case Icon::ChevronDown:
            line(-0.6f, -0.3f, 0, 0.3f, t * 1.3f);
            line(0, 0.3f, 0.6f, -0.3f, t * 1.3f);
            break;
        case Icon::Play: d->AddTriangleFilled(P(-0.55f, -0.8f), P(0.8f, 0), P(-0.55f, 0.8f), col); break;
        case Icon::Pause:
            rect(-0.65f, -0.75f, -0.2f, 0.75f, true);
            rect(0.2f, -0.75f, 0.65f, 0.75f, true);
            break;
        case Icon::Stop: rect(-0.7f, -0.7f, 0.7f, 0.7f, true, 0.1f); break;
        case Icon::Step:
            d->AddTriangleFilled(P(-0.75f, -0.75f), P(0.35f, 0), P(-0.75f, 0.75f), col);
            rect(0.45f, -0.75f, 0.8f, 0.75f, true);
            break;
        case Icon::Warning:
            d->AddTriangleFilled(P(0, -0.95f), P(0.95f, 0.8f), P(-0.95f, 0.8f), col);
            d->AddLine(P(0, -0.35f), P(0, 0.25f), color(Role::OnSignal), t * 1.4f);
            d->AddCircleFilled(P(0, 0.52f), t * 0.9f, color(Role::OnSignal));
            break;
        case Icon::Error:
            d->AddCircleFilled(c, h * 0.92f, col, 20);
            d->AddLine(P(-0.38f, -0.38f), P(0.38f, 0.38f), color(Role::OnFill), t * 1.4f);
            d->AddLine(P(0.38f, -0.38f), P(-0.38f, 0.38f), color(Role::OnFill), t * 1.4f);
            break;
        case Icon::Info:
            d->AddCircle(c, h * 0.88f, col, 20, t);
            line(0, -0.1f, 0, 0.5f, t * 1.4f);
            d->AddCircleFilled(P(0, -0.42f), t * 1.0f, col);
            break;
        case Icon::Close:
            line(-0.65f, -0.65f, 0.65f, 0.65f, t * 1.3f);
            line(0.65f, -0.65f, -0.65f, 0.65f, t * 1.3f);
            break;
        case Icon::Up:
            line(0, 0.85f, 0, -0.6f, t * 1.3f);
            arrowHead(P(0, -0.95f), ImVec2(0, -1), h * 0.6f);
            break;
        case Icon::Dots:
            for (float x : {-0.6f, 0.0f, 0.6f}) d->AddCircleFilled(P(x, 0), std::max(1.2f, h * 0.14f), col);
            break;
        case Icon::Palette:
            d->AddCircle(c, h * 0.88f, col, 24, t);
            for (int i = 0; i < 4; ++i) {
                const float a = kPi * (0.9f + i * 0.4f);
                d->AddCircleFilled(P(std::cos(a) * 0.5f, std::sin(a) * 0.5f), h * 0.15f, col, 8);
            }
            break;
        case Icon::Tool:
            line(-0.75f, 0.75f, 0.25f, -0.25f, t * 2.0f);
            d->PathArcTo(P(0.45f, -0.45f), h * 0.42f, kPi * 0.95f, kPi * 2.55f, 12);
            d->PathStroke(col, t * 1.6f);
            break;
        case Icon::Link:
            d->AddEllipse(P(-0.3f, 0.3f), ImVec2(h * 0.6f, h * 0.3f), col, -kPi / 4, 16, t * 1.2f);
            d->AddEllipse(P(0.3f, -0.3f), ImVec2(h * 0.6f, h * 0.3f), col, -kPi / 4, 16, t * 1.2f);
            break;
        case Icon::Check:
            line(-0.75f, 0.0f, -0.2f, 0.6f, t * 1.5f);
            line(-0.2f, 0.6f, 0.8f, -0.6f, t * 1.5f);
            break;
        case Icon::Home: {
            const ImVec2 roof[] = {P(-0.95f, -0.05f), P(0, -0.9f), P(0.95f, -0.05f)};
            d->AddPolyline(roof, 3, col, t * 1.3f);
            rect(-0.6f, -0.15f, 0.6f, 0.85f, false);
            rect(-0.15f, 0.35f, 0.15f, 0.85f, true);
            break;
        }
        case Icon::Sort:
            line(-0.4f, 0.8f, -0.4f, -0.6f);
            arrowHead(P(-0.4f, -0.9f), ImVec2(0, -1), h * 0.45f);
            line(0.4f, -0.8f, 0.4f, 0.6f);
            arrowHead(P(0.4f, 0.9f), ImVec2(0, 1), h * 0.45f);
            break;
        case Icon::Collapse:
        case Icon::Expand:
            rect(-0.8f, -0.8f, 0.8f, 0.8f, false, 0.15f);
            line(-0.45f, 0, 0.45f, 0);
            if (icon == Icon::Expand) line(0, -0.45f, 0, 0.45f);
            break;
        case Icon::Static:  // an anchor: part of the level, never moves
            d->AddCircle(P(0, -0.7f), h * 0.18f, col, 12, t * 1.2f);
            line(0, -0.5f, 0, 0.85f);
            line(-0.4f, -0.25f, 0.4f, -0.25f);
            d->PathArcTo(P(0, 0.2f), h * 0.65f, kPi * 0.15f, kPi * 0.85f, 12);
            d->PathStroke(col, t * 1.3f);
            break;
    }
}

void icon(Icon which, ImU32 color, float size) {
    const float s = size > 0 ? size : ImGui::GetFontSize();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(s, s));
    drawIcon(ImGui::GetWindowDrawList(), which, ImVec2(pos.x + s * 0.5f, pos.y + s * 0.5f), s * 0.9f, color ? color : textColor());
}

Icon assetIcon(int type) {
    switch (type) {
        case 1: return Icon::Folder;        // Folder
        case 2: return Icon::Model;         // Model
        case 3: return Icon::Texture;       // Texture
        case 4: return Icon::Scene;         // Scene
        case 5: return Icon::Prefab;        // Prefab
        case 6: return Icon::Script;        // Script
        case 7: return Icon::Audio;         // Audio
        case 8: return Icon::Text;          // Text
        case 9: return Icon::Material;      // ShaderGraph
        case 10: return Icon::Material;     // Material
        case 11: return Icon::Animation;    // Animation
        case 12: return Icon::Audio;        // AudioEvent
        case 13: return Icon::Window;       // UiDocument
        case 14: return Icon::Palette;      // UiStyleSheet
        case 15: return Icon::Text;         // Font
        case 16: return Icon::Gear;         // VolumeProfile
        case 17: return Icon::Palette;      // VisualEffect
        case 18: return Icon::Grid;         // Terrain
        case 19: return Icon::Palette;      // TerrainMaterial
        case 24: return Icon::Grid;         // Vegetation
        case 25: return Icon::Palette;      // VegetationMap
        case 27: return Icon::Material;     // ReflectionProbe
        case 29: return Icon::Palette;      // LensFlare
        default: return Icon::File;
    }
}

ImU32 assetColor(int type) {
    // (the numbers are AssetType)
    switch (type) {
        case 1: return hueColor(Hue::Amber);    // Folder
        case 2: return hueColor(Hue::Sky);      // Model
        case 3: return hueColor(Hue::Green);    // Texture
        case 4: return hueColor(Hue::Steel);    // Scene
        case 5: return hueColor(Hue::Blue);     // Prefab
        case 6: return hueColor(Hue::Lime);     // Script
        case 7: return hueColor(Hue::Orange);   // Audio
        case 8: return hueColor(Hue::Gray);     // Text
        case 9: return hueColor(Hue::Violet);   // ShaderGraph
        case 10: return hueColor(Hue::Pink);    // Material
        case 11: return hueColor(Hue::Teal);    // Animation
        case 12: return hueColor(Hue::Coral);   // AudioEvent
        case 13: return hueColor(Hue::Cyan);    // UiDocument
        case 14: return hueColor(Hue::Yellow);  // UiStyleSheet
        case 15: return hueColor(Hue::Sand);    // Font
        case 18: return hueColor(Hue::Lime);    // Terrain
        case 19: return hueColor(Hue::Sand);    // TerrainMaterial
        case 24: return hueColor(Hue::Green);   // Vegetation
        case 25: return hueColor(Hue::Green);   // VegetationMap
        case 27: return hueColor(Hue::Yellow);  // ReflectionProbe
        case 29: return hueColor(Hue::Yellow);  // LensFlare
        default: return hueColor(Hue::Gray);
    }
}

// ============================================================================ buttons

// Widgets that draw their text with the draw list (icons, custom headers) put it into ImGui's log, which is on only while
// the editor records its UI for an AI assistant (editor_ui_tree, UiRecorder.h): the text is the widget's label there.
void logItemText(const char* text) {
    if (!GImGui->LogEnabled || !text || !*text) return;
    const ImVec2 at = ImGui::GetItemRectMin();
    ImGui::LogRenderedText(&at, text);
}

namespace {
void logLabel(const char* text) { logItemText(text); }
}  // namespace

bool iconButton(const char* id, Icon which, const char* tooltip, bool active, float size) {
    const float fs = ImGui::GetFontSize();
    const float s = size > 0 ? size : ImGui::GetFrameHeight();
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, accentColor(0.55f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accentColor(0.7f));
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Button(id[0] == '#' ? id : (std::string("##") + id).c_str(), ImVec2(s, s));
    if (active) ImGui::PopStyleColor(2);
    const ImU32 color = ImGui::GetColorU32(ImGui::IsItemHovered() || active ? ImGuiCol_Text : ImGuiCol_Text, ImGui::GetItemFlags() & ImGuiItemFlags_Disabled ? 0.5f : 1.0f);
    drawIcon(ImGui::GetWindowDrawList(), which, ImVec2(pos.x + s * 0.5f, pos.y + s * 0.5f), std::min(fs, s) * 0.85f, color);
    logLabel(tooltip);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

bool button(const char* label, Icon which, const char* tooltip, bool active, float width) {
    const float fs = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    const std::string text = visibleLabel(label);
    const float iconW = which == Icon::None ? 0.0f : fs + (text.empty() ? 0.0f : style.ItemInnerSpacing.x);
    const ImVec2 textSize = ImGui::CalcTextSize(text.c_str());
    const float content = iconW + textSize.x;
    ImVec2 size(content + style.FramePadding.x * 2, ImGui::GetFrameHeight());
    if (width < 0) width = ImGui::GetContentRegionAvail().x;
    size.x = std::max(size.x, width);
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, accentColor(0.55f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accentColor(0.7f));
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool clicked = ImGui::Button("##button", size);
    ImGui::PopID();
    logLabel(text.empty() ? tooltip : text.c_str());
    if (active) ImGui::PopStyleColor(2);
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, disabled ? 0.5f : 1.0f);
    ImDrawList* d = ImGui::GetWindowDrawList();
    float x = pos.x + std::max(style.FramePadding.x, (size.x - content) * 0.5f);
    if (which != Icon::None) {
        drawIcon(d, which, ImVec2(x + fs * 0.5f, pos.y + size.y * 0.5f), fs * 0.85f, color);
        x += iconW;
    }
    if (!text.empty()) d->AddText(ImVec2(x, pos.y + style.FramePadding.y), color, text.c_str());
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

bool smallButton(const char* label, const char* tooltip) {
    // a frame without vertical padding, aligned with the text of its line
    ImGuiStyle& style = ImGui::GetStyle();
    const float padding = style.FramePadding.y;
    style.FramePadding.y = 0.0f;
    const bool clicked = ImGui::ButtonEx(label, ImVec2(0, 0), ImGuiButtonFlags_AlignTextBaseLine);
    style.FramePadding.y = padding;
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

// ============================================================================ toolbars

float toolbarHeight() { return ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.y * 2.0f + 2.0f; }

bool beginToolbar(const char* id) {
    g_toolbar.first = true;
    g_toolbar.height = toolbarHeight();
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(style.FramePadding.x, style.FramePadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    const bool open = ImGui::BeginChild(id, ImVec2(0, g_toolbar.height), ImGuiChildFlags_AlwaysUseWindowPadding,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (!open) {
        ImGui::EndChild();
        return false;
    }
    // vertical mouse wheel scrolls the strip sideways when it is wider than the window
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::GetScrollMaxX() > 0) {
        const ImGuiIO& io = ImGui::GetIO();
        const float wheel = io.MouseWheelH != 0 ? -io.MouseWheelH : io.MouseWheel;
        if (wheel != 0) ImGui::SetScrollX(ImGui::GetScrollX() - wheel * ImGui::GetFontSize() * 3.0f);
    }
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    return true;
}

void endToolbar() {
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImDrawList* d = ImGui::GetWindowDrawList();
    // a thin bar showing the scroll position when not everything fits
    const float maxX = ImGui::GetScrollMaxX();
    if (maxX > 0) {
        const float w = window->Size.x;
        const float content = w + maxX;
        const float barW = std::max(20.0f, w * w / content);
        const float x = window->Pos.x + (w - barW) * (ImGui::GetScrollX() / maxX);
        const float y = window->Pos.y + window->Size.y - 3.0f;
        d->AddRectFilled(ImVec2(x, y), ImVec2(x + barW, y + 2.0f), ImGui::GetColorU32(ImGuiCol_ScrollbarGrab), rounding(Shape::Grab));
    }
    d->AddLine(ImVec2(window->Pos.x + ImGui::GetScrollX() * 0, window->Pos.y + window->Size.y - 1),
               ImVec2(window->Pos.x + window->Size.x, window->Pos.y + window->Size.y - 1), ImGui::GetColorU32(ImGuiCol_Border));
    ImGui::EndChild();
}

void toolbarSeparator() {
    spaceBetweenToolbarItems();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::Dummy(ImVec2(1.0f, h));
    ImGui::GetWindowDrawList()->AddLine(ImVec2(pos.x, pos.y + h * 0.15f), ImVec2(pos.x, pos.y + h * 0.85f), ImGui::GetColorU32(ImGuiCol_Separator));
}

bool toolbarToggle(const char* id, Icon which, const char* label, bool active, const char* tooltip) {
    spaceBetweenToolbarItems();
    ImGui::PushID(id);
    const bool clicked = label && *label ? button(label, which, tooltip, active) : iconButton("##t", which, tooltip, active);
    ImGui::PopID();
    return clicked;
}

bool toolbarButton(const char* id, Icon which, const char* label, const char* tooltip) { return toolbarToggle(id, which, label, false, tooltip); }

bool toolbarDropdown(const char* id, Icon which, const char* label, const char* tooltip) {
    spaceBetweenToolbarItems();
    ImGui::PushID(id);
    const float fs = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    const std::string text = label ? visibleLabel(label) : std::string();
    const float iconW = which == Icon::None ? 0.0f : fs + style.ItemInnerSpacing.x;
    const float textW = text.empty() ? 0.0f : ImGui::CalcTextSize(text.c_str()).x + style.ItemInnerSpacing.x;
    const ImVec2 size(iconW + textW + fs * 0.7f + style.FramePadding.x * 2, ImGui::GetFrameHeight());
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Button("##dropdown", size);
    logLabel(text.empty() ? tooltip : text.c_str());
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList* d = ImGui::GetWindowDrawList();
    float x = pos.x + style.FramePadding.x;
    if (which != Icon::None) {
        drawIcon(d, which, ImVec2(x + fs * 0.5f, pos.y + size.y * 0.5f), fs * 0.85f, color);
        x += iconW;
    }
    if (!text.empty()) {
        d->AddText(ImVec2(x, pos.y + style.FramePadding.y), color, text.c_str());
        x += textW;
    }
    drawIcon(d, Icon::ChevronDown, ImVec2(x + fs * 0.3f, pos.y + size.y * 0.5f), fs * 0.55f, ImGui::GetColorU32(ImGuiCol_TextDisabled));
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

void toolbarNextItem() { spaceBetweenToolbarItems(); }

void toolbarText(const char* text, bool disabled) {
    spaceBetweenToolbarItems();
    ImGui::AlignTextToFramePadding();
    if (disabled) ImGui::TextDisabled("%s", text);
    else ImGui::TextUnformatted(text);
}

void toolbarAlignRight(float width) {
    if (!g_toolbar.first) ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x * 0.5f);
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - width);
    g_toolbar.first = true;  // the next item continues on this line without extra spacing
}

// ============================================================================ texts

std::string visibleLabel(const char* label) {
    if (!label) return {};
    const char* hash = std::strstr(label, "##");
    return hash ? std::string(label, hash) : std::string(label);
}

void emptyState(const char* title, const char* hintText, Icon which) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float avail = std::max(ImGui::GetContentRegionAvail().x, 1.0f);
    const float wrap = std::max(avail - style.WindowPadding.x * 2, 40.0f);
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.75f));
    if (which != Icon::None) {
        const float s = ImGui::GetFontSize() * 2.2f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail - s) * 0.5f));
        icon(which, ImGui::GetColorU32(ImGuiCol_TextDisabled), s);
    }
    auto centered = [&](const char* text, bool disabled) {
        if (!text || !*text) return;
        const float w = ImGui::CalcTextSize(text).x;
        if (w <= wrap) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) * 0.5f);
            if (disabled) ImGui::TextDisabled("%s", text);
            else ImGui::TextUnformatted(text);
            return;
        }
        // several lines: each centered
        ImFont* font = ImGui::GetFont();
        const float size = ImGui::GetFontSize();
        const char* p = text;
        const char* end = text + std::strlen(text);
        if (disabled) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        while (p < end) {
            const char* next = font->CalcWordWrapPosition(size, p, end, wrap);
            if (next == p) next = p + 1;
            const char* lineEnd = next;
            while (lineEnd > p && (lineEnd[-1] == ' ' || lineEnd[-1] == '\n')) --lineEnd;
            const float lw = ImGui::CalcTextSize(p, lineEnd).x;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail - lw) * 0.5f));
            ImGui::TextUnformatted(p, lineEnd);
            p = next;
            while (p < end && (*p == ' ' || *p == '\n')) ++p;
        }
        if (disabled) ImGui::PopStyleColor();
    };
    centered(title, false);
    if (hintText) {
        ImGui::Dummy(ImVec2(0, 2));
        centered(hintText, true);
    }
}

void hint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

void helpBox(const char* text, int kind) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fs = ImGui::GetFontSize();
    const float width = std::max(ImGui::GetContentRegionAvail().x, 40.0f);
    const float pad = style.FramePadding.x;
    const float wrap = std::max(width - fs - pad * 3, 20.0f);
    const ImVec2 textSize = ImGui::CalcTextSize(text, nullptr, false, wrap);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(width, std::max(textSize.y, fs) + style.FramePadding.y * 2);
    const ImU32 colors[] = {accentColor(0.18f), color(Role::Warn, 0.18f), color(Role::Bad, 0.2f)};
    const ImU32 iconColors[] = {accentColor(), color(Role::Warn), color(Role::Bad)};
    kind = std::clamp(kind, 0, 2);
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), colors[kind], style.FrameRounding);
    const Icon icons[] = {Icon::Info, Icon::Warning, Icon::Error};
    drawIcon(d, icons[kind], ImVec2(pos.x + pad + fs * 0.5f, pos.y + style.FramePadding.y + fs * 0.5f), fs * 0.85f, iconColors[kind]);
    ImGui::SetCursorScreenPos(ImVec2(pos.x + pad * 2 + fs, pos.y + style.FramePadding.y));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(size);
}

void badge(const char* text, ImU32 color) {
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float padX = style.FramePadding.x * 0.7f;
    const float h = ImGui::GetFrameHeight();
    const ImVec2 box(size.x + padX * 2, h - style.FramePadding.y);
    const float y = pos.y + (h - box.y) * 0.5f;
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(ImVec2(pos.x, y), ImVec2(pos.x + box.x, y + box.y), (color & 0x00FFFFFF) | 0x40000000, rounding(Shape::Pill, box.y));
    d->AddRect(ImVec2(pos.x, y), ImVec2(pos.x + box.x, y + box.y), (color & 0x00FFFFFF) | 0xA0000000, rounding(Shape::Pill, box.y));
    d->AddText(ImVec2(pos.x + padX, y + (box.y - size.y) * 0.5f), color, text);
    ImGui::Dummy(ImVec2(box.x, h));
}

// ============================================================================ property grid

bool beginProperties(const char* id) {
    const float share = std::clamp(currentTheme().labelColumn, 0.15f, 0.7f);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4.0f, 2.0f));
    const bool open = ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_PadOuterX);
    ImGui::PopStyleVar();
    if (!open) return false;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, share);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 1.0f - share);
    return true;
}

void endProperties() { ImGui::EndTable(); }

void undoRowLabel(const char* label);  // Undo.cpp

void propertyRow(const char* label, const char* tooltip) {
    undoRowLabel(label);
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ImGui::AlignTextToFramePadding();
    const std::string text = visibleLabel(label);
    const float avail = ImGui::GetContentRegionAvail().x + 4.0f;  // (the cell's padding may be used before a name is cut)
    const ImVec2 size = ImGui::CalcTextSize(text.c_str());
    const bool cut = size.x > avail;
    if (cut) {  // shortened with "...": the tooltip has the whole name
        const ImVec2 at(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset);
        ImGui::Dummy(ImVec2(std::max(avail, 1.0f), size.y));
        logItemText(text.c_str());
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), at, ImVec2(at.x + avail, at.y + size.y), at.x + avail, text.c_str(), nullptr, &size);
    } else {
        ImGui::TextUnformatted(text.c_str());
    }
    if ((tooltip || cut) && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        if (tooltip && cut) ImGui::SetTooltip("%s\n\n%s", text.c_str(), tooltip);
        else ImGui::SetTooltip("%s", tooltip ? tooltip : text.c_str());
    }
    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemWidth(-FLT_MIN);
}

// ============================================================================ section headers

HeaderResult sectionHeader(const char* label, Icon which, const char* subtitle, bool defaultOpen, ImU32 color, bool withMenu) {
    HeaderResult result;
    ImGui::PushID(label);
    const ImGuiStyle& style = ImGui::GetStyle();
    const float fs = ImGui::GetFontSize();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_Framed | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap |
                               ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (defaultOpen) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, style.FramePadding.y + 1.0f));
    result.open = ImGui::TreeNodeEx("##header", flags);
    ImGui::PopStyleVar();
    logLabel(visibleLabel(label).c_str());
    const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    ImDrawList* d = ImGui::GetWindowDrawList();
    float x = min.x + style.FramePadding.x + fs + style.ItemInnerSpacing.x;
    const float cy = (min.y + max.y) * 0.5f;
    if (which != Icon::None) {
        drawIcon(d, which, ImVec2(x + fs * 0.5f, cy), fs * 0.85f, color ? color : accentColor());
        x += fs + style.ItemInnerSpacing.x;
    }
    const float right = max.x - (withMenu ? fs + style.FramePadding.x * 2 : style.FramePadding.x);
    d->PushClipRect(ImVec2(x, min.y), ImVec2(right, max.y), true);
    const std::string text = visibleLabel(label);
    d->AddText(ImVec2(x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), text.c_str());
    if (subtitle && *subtitle) {
        const float w = ImGui::CalcTextSize(text.c_str()).x;
        d->AddText(ImVec2(x + w + style.ItemSpacing.x, cy - fs * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), subtitle);
    }
    d->PopClipRect();
    if (withMenu) {
        const ImVec2 back = ImGui::GetCursorScreenPos();
        const float s = max.y - min.y - 4.0f;
        ImGui::SetCursorScreenPos(ImVec2(max.x - s - 2.0f, min.y + 2.0f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        result.menu = iconButton("##menu", Icon::Dots, nullptr, false, s);
        ImGui::PopStyleColor();
        ImGui::SetCursorScreenPos(back);
    }
    ImGui::PopID();
    return result;
}

// ============================================================================ themes

namespace {

void fromStyle(Theme& t, bool light) {
    ImGuiStyle s;
    if (light) ImGui::StyleColorsLight(&s);
    else ImGui::StyleColorsDark(&s);
    t.light = light;
    for (int i = 0; i < ImGuiCol_COUNT; ++i) t.colors[i] = s.Colors[i];
}

ImVec4 rgb(int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); }

// A dark theme from a few base colors (the rest follows from them).
Theme darkTheme(const char* name, ImVec4 bg, ImVec4 panel, ImVec4 frame, ImVec4 accent, ImVec4 text) {
    Theme t;
    t.name = name;
    t.builtin = true;
    fromStyle(t, false);
    auto shade = [](ImVec4 c, float f, float a = 1.0f) { return ImVec4(std::min(c.x * f, 1.0f), std::min(c.y * f, 1.0f), std::min(c.z * f, 1.0f), a); };
    auto withAlpha = [](ImVec4 c, float a) { return ImVec4(c.x, c.y, c.z, a); };
    ImVec4* c = t.colors;
    t.accent = accent;
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = shade(text, 0.55f);
    c[ImGuiCol_WindowBg] = bg;
    c[ImGuiCol_ChildBg] = withAlpha(panel, 0.0f);
    c[ImGuiCol_PopupBg] = shade(bg, 1.15f, 0.98f);
    c[ImGuiCol_Border] = shade(bg, 0.6f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = shade(frame, 1.25f);
    c[ImGuiCol_FrameBgActive] = shade(frame, 1.45f);
    c[ImGuiCol_TitleBg] = shade(bg, 0.8f);
    c[ImGuiCol_TitleBgActive] = shade(bg, 0.9f);
    c[ImGuiCol_TitleBgCollapsed] = shade(bg, 0.8f);
    c[ImGuiCol_MenuBarBg] = shade(bg, 0.82f);
    c[ImGuiCol_ScrollbarBg] = withAlpha(bg, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = shade(frame, 1.5f);
    c[ImGuiCol_ScrollbarGrabHovered] = shade(frame, 1.9f);
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = shade(accent, 0.9f);
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_Button] = shade(frame, 1.15f);
    c[ImGuiCol_ButtonHovered] = shade(frame, 1.55f);
    c[ImGuiCol_ButtonActive] = withAlpha(accent, 0.8f);
    c[ImGuiCol_Header] = withAlpha(accent, 0.35f);
    c[ImGuiCol_HeaderHovered] = withAlpha(accent, 0.5f);
    c[ImGuiCol_HeaderActive] = withAlpha(accent, 0.65f);
    c[ImGuiCol_Separator] = shade(bg, 0.55f);
    c[ImGuiCol_SeparatorHovered] = withAlpha(accent, 0.7f);
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = withAlpha(accent, 0.2f);
    c[ImGuiCol_ResizeGripHovered] = withAlpha(accent, 0.6f);
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = shade(bg, 0.8f);
    c[ImGuiCol_TabHovered] = shade(bg, 1.4f);
    c[ImGuiCol_TabSelected] = bg;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = shade(bg, 0.8f);
    c[ImGuiCol_TabDimmedSelected] = shade(bg, 0.95f);
    c[ImGuiCol_TabDimmedSelectedOverline] = withAlpha(accent, 0.0f);
    c[ImGuiCol_DockingPreview] = withAlpha(accent, 0.6f);
    c[ImGuiCol_DockingEmptyBg] = shade(bg, 0.7f);
    c[ImGuiCol_TableHeaderBg] = shade(bg, 1.2f);
    c[ImGuiCol_TableBorderStrong] = shade(bg, 0.6f);
    c[ImGuiCol_TableBorderLight] = shade(bg, 0.8f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_TextSelectedBg] = withAlpha(accent, 0.35f);
    c[ImGuiCol_DragDropTarget] = accent;
    c[ImGuiCol_NavCursor] = accent;
    return t;
}

// The default theme: the look the editor was tuned to (dark greys, a blue accent, compact spacing) and square
// everywhere: no rounding on any window, field, tab, popup, scrollbar, chip, graph node or card.
Theme multiTheme() {
    static const char* kJson = R"json({"accent":"#4a90f0ff","borders":{"frame":0,"window":1},"colors":{"Border":"#161618ff","BorderShadow":"#00000000","Button":"#3a3c42ff","ButtonActive":"#4a90f0cc","ButtonHovered":"#4d5158ff","CheckMark":"#4a90f0ff","CheckboxSelectedBg":"#28323cff","ChildBg":"#1e1f2200","DockingEmptyBg":"#191a1cff","DockingPreview":"#4a90f099","DragDropTarget":"#4a90f0ff","DragDropTargetBg":"#00000000","FrameBg":"#323439ff","FrameBgActive":"#494b53ff","FrameBgHovered":"#3f4147ff","Header":"#4a90f059","HeaderActive":"#4a90f0a6","HeaderHovered":"#4a90f080","InputTextCursor":"#ffffffff","MenuBarBg":"#1e1e21ff","ModalWindowDimBg":"#cccccc59","NavCursor":"#4a90f0ff","NavWindowingDimBg":"#cccccc33","NavWindowingHighlight":"#ffffffb3","PlotHistogram":"#e6b300ff","PlotHistogramHovered":"#ff9900ff","PlotLines":"#9c9c9cff","PlotLinesHovered":"#ff6e59ff","PopupBg":"#292b2efa","ResizeGrip":"#4a90f033","ResizeGripActive":"#4a90f0ff","ResizeGripHovered":"#4a90f099","ScrollbarBg":"#24252800","ScrollbarGrab":"#4b4e56ff","ScrollbarGrabActive":"#4a90f0ff","ScrollbarGrabHovered":"#5f636cff","Separator":"#141416ff","SeparatorActive":"#4a90f0ff","SeparatorHovered":"#4a90f0b3","SliderGrab":"#4382d8ff","SliderGrabActive":"#4a90f0ff","Tab":"#1d1e20ff","TabDimmed":"#1d1e20ff","TabDimmedSelected":"#222326ff","TabDimmedSelectedOverline":"#4a90f000","TabHovered":"#323438ff","TabSelected":"#242528ff","TabSelectedOverline":"#4a90f0ff","TableBorderLight":"#1d1e20ff","TableBorderStrong":"#161618ff","TableHeaderBg":"#2b2c30ff","TableRowBg":"#00000000","TableRowBgAlt":"#ffffff06","Text":"#dee0e4ff","TextDisabled":"#7a7b7dff","TextLink":"#4296faff","TextSelectedBg":"#4a90f059","TitleBg":"#1d1e20ff","TitleBgActive":"#202124ff","TitleBgCollapsed":"#1d1e20ff","TreeLines":"#6e6e8080","UnsavedMarker":"#ffffffff","WindowBg":"#242528ff"},"fontSize":16,"labelColumn":0.4,"light":false,"name":"Multi","rounding":{"window":0,"frame":0,"tab":0,"grab":0,"popup":0,"scrollbar":0,"pill":0,"node":0,"card":0},"spacing":{"framePadding":[5.09,3.09],"itemSpacing":[6.86,3.86]},"uiScale":1})json";
    Theme t;
    themeFromJson(json::parse(kJson), t);
    t.builtin = true;
    return t;
}

}  // namespace

const std::vector<Theme>& builtinThemes() {
    static const std::vector<Theme> themes = [] {
        std::vector<Theme> list;
        // the default: dark greys with a blue accent, square everywhere (no rounding at all)
        list.push_back(multiTheme());
        // neutral greys with a blue accent, softly rounded
        list.push_back(darkTheme("Multi Dark", rgb(36, 37, 40), rgb(30, 31, 34), rgb(50, 52, 57), rgb(74, 144, 240), rgb(222, 224, 228)));
        // softer, warmer grey with an orange accent
        Theme graphite = darkTheme("Graphite", rgb(48, 48, 48), rgb(42, 42, 42), rgb(62, 62, 62), rgb(240, 150, 60), rgb(218, 218, 218));
        graphite.frameRounding = 2.0f;
        graphite.windowRounding = 2.0f;
        list.push_back(graphite);
        // deep blue with a teal accent
        list.push_back(darkTheme("Midnight", rgb(22, 26, 36), rgb(18, 21, 30), rgb(36, 42, 58), rgb(56, 196, 180), rgb(214, 222, 236)));
        // high contrast
        Theme contrast = darkTheme("High Contrast", rgb(10, 10, 10), rgb(0, 0, 0), rgb(40, 40, 40), rgb(255, 210, 0), rgb(255, 255, 255));
        contrast.frameBorder = 1.0f;
        contrast.colors[ImGuiCol_Border] = rgb(120, 120, 120);
        list.push_back(contrast);
        // light
        Theme light;
        light.name = "Light";
        light.builtin = true;
        fromStyle(light, true);
        light.accent = rgb(40, 110, 220);
        light.colors[ImGuiCol_WindowBg] = rgb(240, 241, 244);
        light.colors[ImGuiCol_MenuBarBg] = rgb(226, 228, 232);
        light.colors[ImGuiCol_FrameBg] = rgb(255, 255, 255);
        light.colors[ImGuiCol_Header] = ImVec4(light.accent.x, light.accent.y, light.accent.z, 0.25f);
        light.colors[ImGuiCol_HeaderHovered] = ImVec4(light.accent.x, light.accent.y, light.accent.z, 0.35f);
        light.colors[ImGuiCol_TabSelectedOverline] = light.accent;
        light.frameBorder = 1.0f;
        list.push_back(light);
        // the editor's look before themes
        Theme classic = darkTheme("Classic", rgb(31, 32, 34), rgb(26, 27, 29), rgb(46, 48, 54), rgb(66, 150, 250), rgb(255, 255, 255));
        classic.colors[ImGuiCol_Header] = ImVec4(0.22f, 0.32f, 0.45f, 0.75f);
        classic.colors[ImGuiCol_TabSelected] = ImVec4(0.20f, 0.30f, 0.42f, 1.0f);
        classic.fontSize = 17.0f;
        list.push_back(classic);
        return list;
    }();
    return themes;
}

const Theme& currentTheme() {
    if (!g_themeSet) {
        g_theme = builtinThemes().front();
        g_themeSet = true;
    }
    return g_theme;
}

float rounding(Shape shape, float height) {
    const Theme& t = currentTheme();
    const ImGuiStyle& style = ImGui::GetStyle();
    const float scale = style.FontScaleDpi * std::clamp(t.uiScale, 0.5f, 3.0f);
    switch (shape) {
        case Shape::Frame: return style.FrameRounding;
        case Shape::Window: return style.WindowRounding;
        case Shape::Popup: return style.PopupRounding;
        case Shape::Tab: return style.TabRounding;
        case Shape::Grab: return style.GrabRounding;
        case Shape::Scrollbar: return style.ScrollbarRounding;
        case Shape::Pill: {
            const float r = std::max(t.pillRounding, 0.0f) * scale;
            return height > 0.0f ? std::min(r, height * 0.5f) : r;
        }
        case Shape::Node: return std::max(t.nodeRounding, 0.0f) * scale;
        case Shape::Card: return std::max(t.cardRounding, 0.0f) * scale;
    }
    return 0.0f;
}

ImU32 accentColor(float alpha) {
    ImVec4 c = currentTheme().accent;
    c.w *= alpha;
    return ImGui::ColorConvertFloat4ToU32(c);
}

void applyTheme(const Theme& theme, float dpiScale) {
    g_theme = theme;
    g_themeSet = true;
    ImGuiStyle& style = ImGui::GetStyle();
    ImGuiStyle fresh;
    if (theme.light) ImGui::StyleColorsLight(&fresh);
    else ImGui::StyleColorsDark(&fresh);
    for (int i = 0; i < ImGuiCol_COUNT; ++i) fresh.Colors[i] = theme.colors[i];
    fresh.WindowRounding = theme.windowRounding;
    fresh.ChildRounding = theme.windowRounding;
    fresh.FrameRounding = theme.frameRounding;
    fresh.TabRounding = theme.tabRounding;
    fresh.GrabRounding = theme.grabRounding;
    fresh.PopupRounding = theme.popupRounding;
    fresh.ScrollbarRounding = theme.scrollbarRounding >= 0.0f ? theme.scrollbarRounding : std::max(theme.frameRounding, 2.0f) * 2.0f;
    fresh.FramePadding = ImVec2(theme.framePaddingX, theme.framePaddingY);
    fresh.ItemSpacing = ImVec2(theme.itemSpacingX, theme.itemSpacingY);
    fresh.WindowBorderSize = theme.windowBorder;
    fresh.FrameBorderSize = theme.frameBorder;
    fresh.PopupBorderSize = 1.0f;
    fresh.TabBorderSize = 0.0f;
    fresh.WindowPadding = ImVec2(8, 8);
    fresh.ScrollbarSize = 12.0f;
    fresh.GrabMinSize = 10.0f;
    fresh.IndentSpacing = 16.0f;
    fresh.SeparatorTextBorderSize = 1.0f;
    fresh.SeparatorTextPadding = ImVec2(8, 4);
    fresh.WindowMenuButtonPosition = ImGuiDir_None;
    fresh.DockingSeparatorSize = 2.0f;
    const float ui = std::clamp(theme.uiScale, 0.5f, 3.0f);
    fresh.ScaleAllSizes(dpiScale * ui);
    fresh.FontScaleDpi = dpiScale;
    fresh.FontScaleMain = ui;
    fresh.FontSizeBase = style.FontSizeBase;  // changes at the start of the next frame (below)
    style = fresh;
    style._NextFrameFontSizeBase = std::clamp(theme.fontSize, 8.0f, 40.0f);
}

json themeToJson(const Theme& t) {
    json colors = json::object();
    char hex[16];
    for (int i = 0; i < ImGuiCol_COUNT; ++i) {
        const ImU32 c = ImGui::ColorConvertFloat4ToU32(t.colors[i]);
        std::snprintf(hex, sizeof(hex), "#%02x%02x%02x%02x", c & 255, (c >> 8) & 255, (c >> 16) & 255, (c >> 24) & 255);
        colors[ImGui::GetStyleColorName(i)] = hex;
    }
    const ImU32 a = ImGui::ColorConvertFloat4ToU32(t.accent);
    std::snprintf(hex, sizeof(hex), "#%02x%02x%02x%02x", a & 255, (a >> 8) & 255, (a >> 16) & 255, (a >> 24) & 255);
    return json{{"name", t.name},
                {"light", t.light},
                {"accent", hex},
                {"fontSize", t.fontSize},
                {"uiScale", t.uiScale},
                {"rounding", {{"window", t.windowRounding}, {"frame", t.frameRounding}, {"tab", t.tabRounding}, {"grab", t.grabRounding}, {"popup", t.popupRounding},
                              {"scrollbar", t.scrollbarRounding}, {"pill", t.pillRounding}, {"node", t.nodeRounding}, {"card", t.cardRounding}}},
                {"spacing", {{"framePadding", {t.framePaddingX, t.framePaddingY}}, {"itemSpacing", {t.itemSpacingX, t.itemSpacingY}}}},
                {"borders", {{"window", t.windowBorder}, {"frame", t.frameBorder}}},
                {"labelColumn", t.labelColumn},
                {"colors", colors}};
}

namespace {
bool parseColor(const json& v, ImVec4& out) {
    if (!v.is_string()) return false;
    std::string s = v.get<std::string>();
    if (s.empty() || s[0] != '#' || (s.size() != 7 && s.size() != 9)) return false;
    unsigned r = 0, g = 0, b = 0, a = 255;
    if (std::sscanf(s.c_str() + 1, "%2x%2x%2x", &r, &g, &b) != 3) return false;
    if (s.size() == 9) std::sscanf(s.c_str() + 7, "%2x", &a);
    out = ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
    return true;
}
float num(const json& j, const char* key, float fallback) {
    auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<float>() : fallback;
}
}  // namespace

bool themeFromJson(const json& j, Theme& t) {
    if (!j.is_object() || !j.contains("name") || !j["name"].is_string()) return false;
    t = Theme{};
    t.name = j["name"].get<std::string>();
    t.light = j.value("light", false);
    fromStyle(t, t.light);
    if (j.contains("accent")) parseColor(j["accent"], t.accent);
    t.fontSize = num(j, "fontSize", t.fontSize);
    t.uiScale = num(j, "uiScale", t.uiScale);
    t.labelColumn = num(j, "labelColumn", t.labelColumn);
    if (auto it = j.find("rounding"); it != j.end() && it->is_object()) {
        t.windowRounding = num(*it, "window", t.windowRounding);
        t.frameRounding = num(*it, "frame", t.frameRounding);
        t.tabRounding = num(*it, "tab", t.tabRounding);
        t.grabRounding = num(*it, "grab", t.grabRounding);
        t.popupRounding = num(*it, "popup", t.popupRounding);
        // newer settings (files from before keep the look they had: the defaults below)
        t.scrollbarRounding = num(*it, "scrollbar", t.scrollbarRounding);
        t.pillRounding = num(*it, "pill", t.pillRounding);
        t.nodeRounding = num(*it, "node", t.nodeRounding);
        t.cardRounding = num(*it, "card", t.cardRounding);
    }
    if (auto it = j.find("spacing"); it != j.end() && it->is_object()) {
        if (auto p = it->find("framePadding"); p != it->end() && p->is_array() && p->size() == 2)
            t.framePaddingX = (*p)[0].get<float>(), t.framePaddingY = (*p)[1].get<float>();
        if (auto p = it->find("itemSpacing"); p != it->end() && p->is_array() && p->size() == 2)
            t.itemSpacingX = (*p)[0].get<float>(), t.itemSpacingY = (*p)[1].get<float>();
    }
    if (auto it = j.find("borders"); it != j.end() && it->is_object()) {
        t.windowBorder = num(*it, "window", t.windowBorder);
        t.frameBorder = num(*it, "frame", t.frameBorder);
    }
    if (auto it = j.find("colors"); it != j.end() && it->is_object())
        for (int i = 0; i < ImGuiCol_COUNT; ++i)
            if (auto c = it->find(ImGui::GetStyleColorName(i)); c != it->end()) parseColor(*c, t.colors[i]);
    return true;
}

namespace {
std::string fileNameFor(const std::string& name) {
    std::string out;
    for (char ch : name) out += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_' || ch == ' ' || (ch & 0x80)) ? ch : '_';
    return out.empty() ? "Theme" : out;
}
}  // namespace

std::vector<Theme> loadThemes(const fs::path& folder) {
    std::vector<Theme> themes = builtinThemes();
    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(folder, ec))
        if (entry.path().extension() == ".json") files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    for (const fs::path& file : files) {
        std::ifstream in(file, std::ios::binary);
        json j = json::parse(in, nullptr, false);
        Theme t;
        if (j.is_discarded() || !themeFromJson(j, t)) continue;
        bool clash = false;
        for (const Theme& b : builtinThemes()) clash |= b.name == t.name;
        if (clash) t.name += " (custom)";
        themes.push_back(std::move(t));
    }
    return themes;
}

bool saveTheme(const fs::path& folder, const Theme& theme, std::string* error) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::ofstream out(folder / (fileNameFor(theme.name) + ".json"), std::ios::binary | std::ios::trunc);
    out << themeToJson(theme).dump(2) << "\n";
    if (!out) {
        if (error) *error = "cannot write the theme file";
        return false;
    }
    return true;
}

bool deleteTheme(const fs::path& folder, const std::string& name) {
    std::error_code ec;
    return fs::remove(folder / (fileNameFor(name) + ".json"), ec);
}

}  // namespace me::editor::ui
