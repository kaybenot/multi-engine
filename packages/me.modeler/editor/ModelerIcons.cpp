// Modeler icons: a tiny SVG path reader (M L H V C S Q A Z, absolute and relative) turns each
// icon into polylines once; drawing scales them to the wanted size.
#include "ModelerIcons.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "me/editor/EditorUi.h"

namespace me::modeler {

namespace {

const char* pathOf(ModelerIcon icon) {
    switch (icon) {
        case ModelerIcon::Select: return "M5 3l14 8-6 2-3 6z";
        case ModelerIcon::Marquee: return "M4 4h3M10 4h4M17 4h3v3M20 10v4M20 17v3h-3M14 20h-4M7 20H4v-3M4 14v-4M4 7V4";
        case ModelerIcon::Box: return "M12 3l8 4.5v9L12 21l-8-4.5v-9zM12 12l8-4.5M12 12v9M12 12L4 7.5";
        case ModelerIcon::Cylinder: return "M5 6c0-1.7 3.1-3 7-3s7 1.3 7 3-3.1 3-7 3-7-1.3-7-3zM5 6v12c0 1.7 3.1 3 7 3s7-1.3 7-3V6";
        case ModelerIcon::Cone: return "M12 3L5 18c0 1.7 3.1 3 7 3s7-1.3 7-3zM5 18c0-1.7 3.1-3 7-3s7 1.3 7 3";
        case ModelerIcon::Sphere: return "M12 3a9 9 0 110 18 9 9 0 010-18zM3 12c0 2.2 4 4 9 4s9-1.8 9-4M12 3c-2.5 2.4-3.5 5.5-3.5 9s1 6.6 3.5 9";
        case ModelerIcon::Stairs: return "M3 20h5v-5h5v-5h5V5h3M3 20h18V5";
        case ModelerIcon::Ramp: return "M3 19h18V7zM21 19L3 19";
        case ModelerIcon::Arch: return "M4 20V6h16v14h-4v-6a4 4 0 00-8 0v6z";
        case ModelerIcon::Plane: return "M2 15l10-5 10 5-10 5z";
        case ModelerIcon::Door: return "M4 21V4h16v17M2 21h20M9 21v-9h6v9";
        case ModelerIcon::Pipe: return "M6 6c0-1.7 2.7-3 6-3s6 1.3 6 3-2.7 3-6 3-6-1.3-6-3zM9 6c0-.6 1.3-1 3-1s3 .4 3 1-1.3 1-3 1-3-.4-3-1zM6 6v12c0 1.7 2.7 3 6 3s6-1.3 6-3V6";
        case ModelerIcon::Torus: return "M3 12c0-3 4-5.5 9-5.5s9 2.5 9 5.5-4 5.5-9 5.5-9-2.5-9-5.5zM8.5 12c0-1 1.6-1.8 3.5-1.8s3.5.8 3.5 1.8-1.6 1.8-3.5 1.8-3.5-.8-3.5-1.8z";
        case ModelerIcon::Polygon: return "M4 20l3-1 11-11-2-2L5 17zM14 6l2 2M3 21h4";
        case ModelerIcon::Cut: return "M3 5h18v14H3zM9 19v-7h6v7";
        case ModelerIcon::Measure: return "M3 17L17 3l4 4L7 21zM7 13l2 2M10 10l2 2M13 7l2 2";
        case ModelerIcon::Paint: return "M5 11l7-7 7 7-7 7zM19 15c0 1.5 1 2.5 1 3.5a1 1 0 01-2 0c0-1 1-2 1-3.5zM8 14h8";
        case ModelerIcon::Boolean: return "M4 4h10v10H4zM10 10h10v10H10z";
        case ModelerIcon::Mirror: return "M12 3v18M9 6L4 18h5zM15 6l5 12h-5z";
        case ModelerIcon::Merge: return "M4 6h6v6H4zM14 12h6v6h-6zM10 9h4v3";
        case ModelerIcon::Object: return "M12 3l8 4.5v9L12 21l-8-4.5v-9z";
        case ModelerIcon::Vertex: return "M4 4h4v4H4zM16 16h4v4h-4zM8 8l8 8";
        case ModelerIcon::Edge: return "M5 19L19 5M3 17l4 4M17 3l4 4";
        case ModelerIcon::Face: return "M4 7l8-4 8 4-8 4zM4 7v10l8 4V11";
        case ModelerIcon::Extrude: return "M4 15l8-4 8 4-8 4zM12 3v8M9 6l3-3 3 3";
        case ModelerIcon::Inset: return "M3 12l9-5 9 5-9 5zM8 12l4-2 4 2-4 2z";
        case ModelerIcon::Bevel: return "M4 20V9l5-5h11v16zM9 4v5H4";
        case ModelerIcon::Subdivide: return "M4 4h16v16H4zM12 4v16M4 12h16";
        case ModelerIcon::LoopCut: return "M3 6h18v12H3zM12 3v18";
        case ModelerIcon::Knife: return "M3 21L15 9l3 3L6 21zM15 9l5-5";
        case ModelerIcon::Bridge: return "M3 8h6v8H3zM15 8h6v8h-6zM9 10h6M9 14h6";
        case ModelerIcon::Weld: return "M6 6l6 6M18 6l-6 6M12 12v8M9 20h6";
        case ModelerIcon::Flip: return "M12 3v18M5 8l-3 4 3 4M19 8l3 4-3 4M2 12h7M15 12h7";
        case ModelerIcon::Detach: return "M3 3h8v8H3zM13 13h8v8h-8zM11 11l2 2";
        case ModelerIcon::Fill: return "M4 4h16v16H4zM8 8h8v8H8z";
        case ModelerIcon::Delete: return "M4 7h16M9 7V4h6v3M6 7l1 14h10l1-14";
        case ModelerIcon::Triangulate: return "M4 20L12 4l8 16zM12 4v16M8 12h8";
        case ModelerIcon::Connect: return "M4 4h16v16H4zM4 12h16M8 10v4M16 10v4";
        case ModelerIcon::Collapse: return "M4 4l6 6M20 4l-6 6M4 20l6-6M20 20l-6-6M10 12h4";
        case ModelerIcon::Uv: return "M4 4h16v16H4zM4 4l16 16M9 4v5H4";
        case ModelerIcon::Pivot: return "M12 3v6M12 15v6M3 12h6M15 12h6M12 14a2 2 0 100-4 2 2 0 000 4z";
        case ModelerIcon::Grid: return "M3 3h18v18H3zM9 3v18M15 3v18M3 9h18M3 15h18";
        case ModelerIcon::Magnet: return "M6 3v8a6 6 0 0012 0V3h-4v8a2 2 0 01-4 0V3zM6 7h4M14 7h4";
        case ModelerIcon::Export: return "M12 3v12M8 7l4-4 4 4M4 15v6h16v-6";
        case ModelerIcon::Dots: return "M5 12h1M12 12h1M19 12h1";
        case ModelerIcon::Grow: return "M12 4v16M4 12h16M7 7l10 10M17 7L7 17";
        case ModelerIcon::Shrink: return "M8 12h8M5 5l4 4M19 5l-4 4M5 19l4-4M19 19l-4-4";
        case ModelerIcon::Loop: return "M4 12c0-4 3.6-7 8-7s8 3 8 7-3.6 7-8 7-8-3-8-7zM8 12h8";
        case ModelerIcon::Ring: return "M4 12c0-4 3.6-7 8-7s8 3 8 7-3.6 7-8 7-8-3-8-7zM12 5v14";
        case ModelerIcon::Similar: return "M3 3h7v7H3zM14 3h7v7h-7zM3 14h7v7H3zM14 14h7v7h-7z";
        default: return "";
    }
}

using Polyline = std::vector<ImVec2>;

struct Reader {
    const char* s;
    void skip() {
        while (*s && (std::isspace(static_cast<unsigned char>(*s)) || *s == ',')) ++s;
    }
    bool number(float& out) {
        skip();
        if (!*s || std::isalpha(static_cast<unsigned char>(*s))) return false;
        char* end = nullptr;
        out = std::strtof(s, &end);
        if (end == s) return false;
        s = end;
        return true;
    }
    bool flag(float& out) {  // arc flags may be written without separators ("a3 3 0 100-6")
        skip();
        if (*s != '0' && *s != '1') return false;
        out = static_cast<float>(*s - '0');
        ++s;
        return true;
    }
};

void cubic(Polyline& line, ImVec2 p0, ImVec2 c1, ImVec2 c2, ImVec2 p1) {
    for (int i = 1; i <= 10; ++i) {
        const float t = i / 10.0f, u = 1 - t;
        line.push_back(ImVec2(u * u * u * p0.x + 3 * u * u * t * c1.x + 3 * u * t * t * c2.x + t * t * t * p1.x,
                              u * u * u * p0.y + 3 * u * u * t * c1.y + 3 * u * t * t * c2.y + t * t * t * p1.y));
    }
}

// SVG elliptical arc (endpoint form) as line segments.
void arc(Polyline& line, ImVec2 p0, float rx, float ry, float rotDeg, bool large, bool sweep, ImVec2 p1) {
    if (rx < 1e-4f || ry < 1e-4f) {
        line.push_back(p1);
        return;
    }
    const float phi = rotDeg * 3.14159265f / 180.0f, c = std::cos(phi), sn = std::sin(phi);
    const float dx = (p0.x - p1.x) * 0.5f, dy = (p0.y - p1.y) * 0.5f;
    const float x1 = c * dx + sn * dy, y1 = -sn * dx + c * dy;
    float lambda = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
    if (lambda > 1) {
        const float r = std::sqrt(lambda);
        rx *= r;
        ry *= r;
    }
    float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
    const float den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    float k = den > 0 ? std::sqrt(std::max(0.0f, num / den)) : 0.0f;
    if (large == sweep) k = -k;
    const float cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
    const float cx = c * cx1 - sn * cy1 + (p0.x + p1.x) * 0.5f, cy = sn * cx1 + c * cy1 + (p0.y + p1.y) * 0.5f;
    auto angle = [](float ux, float uy, float vx, float vy) {
        const float a = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
        return a;
    };
    const float t1 = angle(1, 0, (x1 - cx1) / rx, (y1 - cy1) / ry);
    float dt = angle((x1 - cx1) / rx, (y1 - cy1) / ry, (-x1 - cx1) / rx, (-y1 - cy1) / ry);
    if (!sweep && dt > 0) dt -= 6.2831853f;
    if (sweep && dt < 0) dt += 6.2831853f;
    const int n = std::max(4, static_cast<int>(std::abs(dt) / 0.3f));
    for (int i = 1; i <= n; ++i) {
        const float t = t1 + dt * i / n;
        const float ex = rx * std::cos(t), ey = ry * std::sin(t);
        line.push_back(ImVec2(c * ex - sn * ey + cx, sn * ex + c * ey + cy));
    }
}

std::vector<Polyline> parse(const char* path) {
    std::vector<Polyline> out;
    Reader r{path};
    ImVec2 cur(0, 0), start(0, 0), lastCtrl(0, 0);
    char cmd = 0, prev = 0;
    Polyline line;
    auto flush = [&] {
        if (line.size() >= 2) out.push_back(line);
        line.clear();
    };
    while (true) {
        r.skip();
        if (!*r.s) break;
        if (std::isalpha(static_cast<unsigned char>(*r.s))) cmd = *r.s++;
        const bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
        const ImVec2 base = rel ? cur : ImVec2(0, 0);
        float a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
        switch (std::toupper(static_cast<unsigned char>(cmd))) {
            case 'M':
                if (!r.number(a) || !r.number(b)) return out;
                flush();
                cur = start = ImVec2(base.x + a, base.y + b);
                line.push_back(cur);
                cmd = rel ? 'l' : 'L';  // further pairs are lines
                break;
            case 'L':
                if (!r.number(a) || !r.number(b)) return out;
                cur = ImVec2(base.x + a, base.y + b);
                line.push_back(cur);
                break;
            case 'H':
                if (!r.number(a)) return out;
                cur.x = rel ? cur.x + a : a;
                line.push_back(cur);
                break;
            case 'V':
                if (!r.number(a)) return out;
                cur.y = rel ? cur.y + a : a;
                line.push_back(cur);
                break;
            case 'C': {
                if (!r.number(a) || !r.number(b) || !r.number(c) || !r.number(d) || !r.number(e) || !r.number(f)) return out;
                const ImVec2 c1(base.x + a, base.y + b), c2(base.x + c, base.y + d), p(base.x + e, base.y + f);
                cubic(line, cur, c1, c2, p);
                lastCtrl = c2;
                cur = p;
                break;
            }
            case 'S': {
                if (!r.number(c) || !r.number(d) || !r.number(e) || !r.number(f)) return out;
                const char pu = static_cast<char>(std::toupper(static_cast<unsigned char>(prev)));
                const ImVec2 c1 = (pu == 'C' || pu == 'S') ? ImVec2(2 * cur.x - lastCtrl.x, 2 * cur.y - lastCtrl.y) : cur;
                const ImVec2 c2(base.x + c, base.y + d), p(base.x + e, base.y + f);
                cubic(line, cur, c1, c2, p);
                lastCtrl = c2;
                cur = p;
                break;
            }
            case 'A': {
                float large = 0, sweep = 0;
                if (!r.number(a) || !r.number(b) || !r.number(c) || !r.flag(large) || !r.flag(sweep) || !r.number(e) || !r.number(f)) return out;
                const ImVec2 p(base.x + e, base.y + f);
                arc(line, cur, a, b, c, large > 0.5f, sweep > 0.5f, p);
                cur = p;
                break;
            }
            case 'Z':
                line.push_back(start);
                cur = start;
                flush();
                line.push_back(cur);
                break;
            default: return out;
        }
        prev = cmd;
    }
    flush();
    return out;
}

const std::vector<Polyline>& linesOf(ModelerIcon icon) {
    static std::array<std::vector<Polyline>, static_cast<size_t>(ModelerIcon::Count)> cache;
    static std::array<bool, static_cast<size_t>(ModelerIcon::Count)> done{};
    const auto i = static_cast<size_t>(icon);
    if (i >= cache.size()) return cache[0];
    if (!done[i]) {
        cache[i] = parse(pathOf(icon));
        done[i] = true;
    }
    return cache[i];
}

}  // namespace

void drawModelerIcon(ImDrawList* draw, ModelerIcon icon, ImVec2 center, float size, ImU32 color, float thickness) {
    const float s = size / 24.0f;
    if (thickness <= 0) thickness = std::max(1.0f, size * 0.075f);
    std::vector<ImVec2> pts;
    for (const Polyline& line : linesOf(icon)) {
        pts.clear();
        for (const ImVec2& p : line) pts.push_back(ImVec2(center.x + (p.x - 12.0f) * s, center.y + (p.y - 12.0f) * s));
        if (pts.size() == 2 && std::abs(pts[0].x - pts[1].x) + std::abs(pts[0].y - pts[1].y) < s * 1.5f) {
            draw->AddCircleFilled(pts[0], thickness * 0.9f, color);  // a dot
            continue;
        }
        draw->AddPolyline(pts.data(), static_cast<int>(pts.size()), color, thickness);
    }
}

bool iconButton(const char* id, ModelerIcon icon, const char* tooltip, bool active, float size) {
    const float fs = ImGui::GetFontSize();
    if (size <= 0) size = ImGui::GetFrameHeight() + 4.0f;
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, editor::ui::accentColor(0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, editor::ui::accentColor(1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Button(id, ImVec2(size, size));
    ImGui::PopStyleColor(2);
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, ImGui::GetItemFlags() & ImGuiItemFlags_Disabled ? 0.45f : 1.0f);
    drawModelerIcon(ImGui::GetWindowDrawList(), icon, ImVec2(pos.x + size * 0.5f, pos.y + size * 0.5f), std::min(size * 0.62f, fs * 1.25f), color);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

bool iconTextButton(const char* label, ModelerIcon icon, const char* tooltip, bool active, float width) {
    const float fs = ImGui::GetFontSize();
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* end = label;
    while (*end && !(end[0] == '#' && end[1] == '#')) ++end;
    const ImVec2 text = ImGui::CalcTextSize(label, end);
    const float iconSize = fs * 1.05f;
    float w = text.x + iconSize + style.FramePadding.x * 2 + style.ItemInnerSpacing.x;
    if (width < 0) w = ImGui::GetContentRegionAvail().x;
    else if (width > w) w = width;
    const float h = ImGui::GetFrameHeight();
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, editor::ui::accentColor(0.6f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, editor::ui::accentColor(0.8f));
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    const bool clicked = ImGui::Button("##b", ImVec2(w, h));
    ImGui::PopID();
    if (active) ImGui::PopStyleColor(2);
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, disabled ? 0.45f : 1.0f);
    ImDrawList* d = ImGui::GetWindowDrawList();
    const float contentW = iconSize + style.ItemInnerSpacing.x + text.x;
    const float x = pos.x + std::max(style.FramePadding.x, (w - contentW) * 0.5f);
    drawModelerIcon(d, icon, ImVec2(x + iconSize * 0.5f, pos.y + h * 0.5f), iconSize, color);
    d->AddText(ImVec2(x + iconSize + style.ItemInnerSpacing.x, pos.y + (h - text.y) * 0.5f), color, label, end);
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

}  // namespace me::modeler
