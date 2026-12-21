// Modeler in the scene view: drawing shapes, cutting openings, measuring, painting, and in edit
// mode picking points / edges / faces, moving them with the gizmo (Shift: extrude first) and
// the operations whose amount follows the mouse.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include <imgui.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "Modeler.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/world/World.h"

namespace me::editor {

using namespace me::modeler;

namespace {

// The mesh being edited, drawn over the scene's picture.
ImU32 selectedColor() { return ui::overlayColor(ui::Hue::Orange); }
ImU32 selectedFill() { return ui::overlayColor(ui::Hue::Orange, 0.35f); }
ImU32 hoverColor() { return ui::overlayColor(ui::Hue::Yellow); }
ImU32 hoverFill() { return ui::color(ui::Role::PictureMark, 0.13f); }
ImU32 edgeColor() { return ui::color(ui::Role::PictureShade, 0.9f); }
ImU32 edgeHiddenColor() { return ui::color(ui::Role::PictureShade, 0.22f); }
ImU32 pointColor() { return ui::color(ui::Role::PictureText); }
ImU32 previewColor() { return ui::accentColor(); }
ImU32 snapColor() { return ui::overlayColor(ui::Hue::Amber); }

float lenSq2(ImVec2 a) { return a.x * a.x + a.y * a.y; }

// Distance from p to the segment a-b on screen; t: where along it.
float segmentDistance(ImVec2 p, ImVec2 a, ImVec2 b, float& t) {
    const ImVec2 ab(b.x - a.x, b.y - a.y), ap(p.x - a.x, p.y - a.y);
    const float l = lenSq2(ab);
    t = l > 1e-6f ? std::clamp((ap.x * ab.x + ap.y * ab.y) / l, 0.0f, 1.0f) : 0.0f;
    const ImVec2 q(a.x + ab.x * t - p.x, a.y + ab.y * t - p.y);
    return std::sqrt(lenSq2(q));
}

bool rayPlaneY(Vec3 o, Vec3 d, float y, Vec3& hit) {
    if (std::abs(d.y) < 1e-6f) return false;
    const float t = (y - o.y) / d.y;
    if (t <= 0) return false;
    hit = o + d * t;
    return true;
}

bool rayPlane(Vec3 o, Vec3 d, Vec3 p0, Vec3 n, Vec3& hit) {
    const float den = dot(n, d);
    if (std::abs(den) < 1e-6f) return false;
    const float t = dot(p0 - o, n) / den;
    if (t <= 0) return false;
    hit = o + d * t;
    return true;
}

float snapTo(float v, float step) { return step > 0 ? std::round(v / step) * step : v; }

// The point of the vertical line through `base` closest to the view ray.
float heightOnVertical(Vec3 o, Vec3 d, Vec3 base) {
    const Vec3 u{0, 1, 0};
    const Vec3 w0 = o - base;
    const float a = dot(d, d), b = dot(d, u), dd = dot(d, w0), e = dot(u, w0);
    const float den = a - b * b;
    if (std::abs(den) < 1e-6f) return base.y;
    return base.y + (a * e - b * dd) / den;
}

bool isShapeTool(Tool t) { return t >= Tool::Box && t <= Tool::Polygon; }

ShapeKind kindOf(Tool t) {
    switch (t) {
        case Tool::Cylinder: return ShapeKind::Cylinder;
        case Tool::Cone: return ShapeKind::Cone;
        case Tool::Sphere: return ShapeKind::Sphere;
        case Tool::Stairs: return ShapeKind::Stairs;
        case Tool::Ramp: return ShapeKind::Ramp;
        case Tool::Arch: return ShapeKind::Arch;
        case Tool::Plane: return ShapeKind::Plane;
        case Tool::Door: return ShapeKind::Door;
        case Tool::Pipe: return ShapeKind::Pipe;
        case Tool::Torus: return ShapeKind::Torus;
        case Tool::Polygon: return ShapeKind::Prism;
        default: return ShapeKind::Box;
    }
}

bool isRound(ShapeKind k) {
    return k == ShapeKind::Cylinder || k == ShapeKind::Cone || k == ShapeKind::Sphere || k == ShapeKind::Pipe || k == ShapeKind::Torus;
}

void label(ImDrawList* draw, ImVec2 at, const char* text, ImU32 border = ui::accentColor()) {
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 a(at.x - size.x * 0.5f - 6, at.y - size.y * 0.5f - 3), b(at.x + size.x * 0.5f + 6, at.y + size.y * 0.5f + 3);
    draw->AddRectFilled(a, b, ui::color(ui::Role::PictureShade, 0.92f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Popup));
    draw->AddRect(a, b, border, ::me::editor::ui::rounding(::me::editor::ui::Shape::Popup));
    draw->AddText(ImVec2(a.x + 6, a.y + 3), ui::color(ui::Role::PictureText), text);
}

}  // namespace

// ============================================================================ entry

// Every frame for every package (EditorPackage::sceneTool): the keys that pick a tool, the panels over the view. The
// tools themselves run as tools of the Scene view's palette (registerPaletteTools: objectTool, editTool).
void ModelerEditor::sceneTool(SceneToolInput& view) {
    if (view.playing) {
        if (editing()) endEdit();
        return;
    }
    if (!editing()) objectKeys(view);
    drawViewportPanels(view);
}

void ModelerEditor::objectTool(SceneToolInput& view) {
    if (view.playing || editing()) return;
    ImGuiIO& io = ImGui::GetIO();
    if ((view.hovered || view.focused) && !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt) {
        auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
        // Esc while drawing drops the shape (the tool stays); without one the palette goes back to moving entities
        if (pressed(ImGuiKey_Escape) && draw_.stage) {
            draw_ = {};
            view.escapeHandled = true;
        }
        if (draw_.stage == 3 && pressed(ImGuiKey_Backspace) && !draw_.outline.empty()) draw_.outline.pop_back();
        if ((pressed(ImGuiKey_Enter) || pressed(ImGuiKey_KeypadEnter)) && isShapeTool(tool_)) {
            if (draw_.stage == 3 && draw_.outline.size() >= 3) draw_.stage = 2, draw_.height = 0;
            else if (draw_.stage >= 1) finishDraw();
        }
    }
    sceneObject(view);
}

void ModelerEditor::editTool(SceneToolInput& view) {
    if (view.playing || !editing()) return;
    editKeys(view);
    if (editing()) sceneEdit(view);
}

// ============================================================================ keys

// Object mode: keys that pick a tool (the palette follows, syncPalette) and Tab (edit the selected object).
void ModelerEditor::objectKeys(SceneToolInput& view) {
    ImGuiIO& io = ImGui::GetIO();
    if (!(view.hovered || view.focused) || io.WantTextInput || view.captureKeyboard) return;
    if (io.KeyCtrl || io.KeyAlt) return;
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    const Tool before = tool_;
    if (pressed(ImGuiKey_B)) tool_ = Tool::Box;
    if (pressed(ImGuiKey_C)) tool_ = Tool::Cylinder;
    if (pressed(ImGuiKey_T)) tool_ = Tool::Stairs;
    if (pressed(ImGuiKey_N)) tool_ = Tool::Polygon;
    if (pressed(ImGuiKey_U)) tool_ = Tool::Measure;
    if (pressed(ImGuiKey_G)) tool_ = Tool::Paint;
    if (tool_ != before) {
        draw_ = {};
        if (isShapeTool(tool_)) lastShape_ = tool_;
        syncPalette();
    }
    if (pressed(ImGuiKey_Tab)) {
        const EntityId e = context_->selectedEntity();
        if (meshOf(e)) beginEdit(e, ElementMode::Face);
        else if (const AssetId model = modelOf(e); model && context_->assets().find(model)) openConvert(model, e);
        syncPalette();
    }
}

// Edit mode: the scene view's keys are the modeler's.
void ModelerEditor::editKeys(SceneToolInput& view) {
    ImGuiIO& io = ImGui::GetIO();
    view.captureKeyboard = true;
    if (!(view.hovered || view.focused) || io.WantTextInput) return;
    auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, false); };
    if (modal_.op != ModalOp::None) {  // handled by the modal operation (Esc cancels it)
        if (pressed(ImGuiKey_Escape)) view.escapeHandled = true;
        return;
    }
    if (pressed(ImGuiKey_Tab)) {
        endEdit();
        tool_ = Tool::Select;
        syncPalette();
        return;
    }
    // Esc: first the sub-tool, then the selection; with neither the palette ends editing (back to moving entities)
    if (pressed(ImGuiKey_Escape)) {
        if (tool_ != Tool::Select) tool_ = Tool::Select, knife_ = {}, view.escapeHandled = true;
        else if (!sel_.empty()) sel_.clear(), view.escapeHandled = true;
    }
    if (io.KeyCtrl) {
        if (pressed(ImGuiKey_A)) opSelectAll();
        if (pressed(ImGuiKey_E)) startModal(ModalOp::Extrude);
        if (pressed(ImGuiKey_Equal) || pressed(ImGuiKey_KeypadAdd)) opGrow(true);
        if (pressed(ImGuiKey_Minus) || pressed(ImGuiKey_KeypadSubtract)) opGrow(false);
        return;
    }
    if (io.KeyAlt) return;
    if (pressed(ImGuiKey_1)) setMode(ElementMode::Vertex);
    if (pressed(ImGuiKey_2)) setMode(ElementMode::Edge);
    if (pressed(ImGuiKey_3)) setMode(ElementMode::Face);
    if (pressed(ImGuiKey_W)) gizmoOp_ = 0;
    if (pressed(ImGuiKey_E)) gizmoOp_ = 1;
    if (pressed(ImGuiKey_R)) gizmoOp_ = 2;
    if (pressed(ImGuiKey_Delete) || pressed(ImGuiKey_X)) opDelete();
    if (pressed(ImGuiKey_I)) startModal(ModalOp::Inset);
    if (pressed(ImGuiKey_B)) startModal(ModalOp::Bevel);
    if (pressed(ImGuiKey_K)) tool_ = tool_ == Tool::Knife ? Tool::Select : Tool::Knife, knife_ = {};
    if (pressed(ImGuiKey_L) && mode_ != ElementMode::Vertex) tool_ = tool_ == Tool::LoopCut ? Tool::Select : Tool::LoopCut;
    if (pressed(ImGuiKey_J)) opConnect();
    if (pressed(ImGuiKey_G)) tool_ = tool_ == Tool::Paint ? Tool::Select : Tool::Paint;
    if (pressed(ImGuiKey_F) && !sel_.empty()) opFill();
}

// ============================================================================ object mode

void ModelerEditor::sceneObject(SceneToolInput& view) {
    if (tool_ == Tool::Select) return;
    view.captureMouse = true;
    view.hideGizmo = true;
    if (isShapeTool(tool_)) sceneDraw(view);
    else if (tool_ == Tool::Cut) sceneCut(view);
    else if (tool_ == Tool::Measure) sceneMeasure(view);
    else if (tool_ == Tool::Paint) scenePaint(view);
}

namespace {

struct SurfaceHit {
    bool hit = false;
    Vec3 point, normal{0, 1, 0};
    EntityId entity = kInvalidEntity;
    uint32_t face = UINT32_MAX;
    float distance = 1e30f;
};

}  // namespace

// The nearest graybox surface (or the ground) under a ray.
static SurfaceHit surfaceUnder(ModelerEditor& m, Vec3 o, Vec3 d, bool ground) {
    SurfaceHit best;
    for (EntityId e : m.grayboxEntities()) {
        ModelerEditor::Doc* doc = m.doc(m.meshOf(e));
        if (!doc) continue;
        const Mat4 world = m.entityMatrix(e), inv = inverse(world);
        const Vec3 lo = transformPoint(inv, o), ld = transformVector(inv, d);
        const RayHit h = raycast(doc->mesh, lo, ld);
        if (!h.hit()) continue;
        const Vec3 wp = transformPoint(world, h.point);
        const float dist = std::sqrt(distanceSq(wp, o));
        if (dist >= best.distance) continue;
        best.hit = true;
        best.distance = dist;
        best.point = wp;
        Vec3 wn = transformVector(world, h.normal);
        // non-uniform scale: the normal of the transformed face is better taken from the face itself
        const Face& f = doc->mesh.faces[h.face];
        if (f.v.size() >= 3) {
            const Vec3 a = transformPoint(world, doc->mesh.points[f.v[0]]);
            Vec3 n{};
            for (size_t i = 0; i < f.v.size(); ++i) {
                const Vec3 p = transformPoint(world, doc->mesh.points[f.v[i]]), q = transformPoint(world, doc->mesh.points[f.v[(i + 1) % f.v.size()]]);
                n = n + cross(p - a, q - a);
            }
            if (lengthSq(n) > 1e-12f) wn = n;
        }
        best.normal = normalize(wn);
        best.entity = e;
        best.face = h.face;
    }
    Vec3 g;
    if (ground && rayPlaneY(o, d, 0.0f, g)) {
        const float dist = std::sqrt(distanceSq(g, o));
        if (dist < best.distance) best = {true, g, {0, 1, 0}, kInvalidEntity, UINT32_MAX, dist};
    }
    return best;
}

// A point of a graybox mesh near the mouse (screen distance), for snapping.
static bool pointNear(ModelerEditor& m, const SceneToolInput& view, ImVec2 mouse, Vec3& out, float radius = 11.0f) {
    float best = radius * radius;
    bool found = false;
    for (EntityId e : m.grayboxEntities()) {
        ModelerEditor::Doc* doc = m.doc(m.meshOf(e));
        if (!doc || doc->mesh.points.size() > 20000) continue;
        const Mat4 world = m.entityMatrix(e);
        for (const Vec3& p : doc->mesh.points) {
            const Vec3 w = transformPoint(world, p);
            ImVec2 s;
            if (!view.project(w, s)) continue;
            const float d = lenSq2(ImVec2(s.x - mouse.x, s.y - mouse.y));
            if (d < best) best = d, out = w, found = true;
        }
    }
    return found;
}

void ModelerEditor::sceneDraw(SceneToolInput& view) {
    const ShapeKind kind = kindOf(tool_);
    const ImGuiIO& io = ImGui::GetIO();
    const bool snapGrid = settings_.snap != io.KeyCtrl;  // Ctrl inverts snapping
    auto snapXZ = [&](Vec3 p, bool& snapped) {
        snapped = false;
        if (settings_.snapToPoints && !io.KeyCtrl) {
            Vec3 v;
            if (pointNear(*this, view, view.mouse, v)) {
                snapped = true;
                return Vec3{v.x, p.y, v.z};
            }
        }
        if (snapGrid) p = {snapTo(p.x, settings_.grid), p.y, snapTo(p.z, settings_.grid)};
        return p;
    };

    // ---- where the mouse is
    if (draw_.stage == 0) {
        draw_.hoverValid = false;
        if (view.hovered) {
            const SurfaceHit hit = surfaceUnder(*this, view.rayOrigin, view.rayDirection, true);
            if (hit.hit) {
                Vec3 p = hit.point;
                Vec3 v;
                draw_.hoverSnapped = settings_.snapToPoints && !io.KeyCtrl && pointNear(*this, view, view.mouse, v);
                if (draw_.hoverSnapped) p = v;
                else if (snapGrid) p = {snapTo(p.x, settings_.grid), hit.normal.y > 0.7f ? p.y : snapTo(p.y, settings_.height), snapTo(p.z, settings_.grid)};
                draw_.hover = p;
                draw_.hoverValid = true;
            }
        }
        if (draw_.hoverValid && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            draw_.a = draw_.b = draw_.hover;
            draw_.baseY = draw_.hover.y;
            draw_.pressed = true;
            draw_.pressMouse = view.mouse;
            draw_.height = 0;
            draw_.outline.clear();
            if (kind == ShapeKind::Prism) {
                draw_.outline.push_back(draw_.hover);
                draw_.stage = 3;
            } else {
                draw_.stage = 1;
            }
        }
    } else if (draw_.stage == 1 || draw_.stage == 3) {
        Vec3 p;
        if (rayPlaneY(view.rayOrigin, view.rayDirection, draw_.baseY, p)) {
            bool snapped;
            p = snapXZ(p, snapped);
            draw_.hoverSnapped = snapped;
            draw_.b = p;
            draw_.hover = p;
            draw_.hoverValid = true;
        }
        if (draw_.stage == 1) {
            const bool dragged = std::sqrt(lenSq2(ImVec2(view.mouse.x - draw_.pressMouse.x, view.mouse.y - draw_.pressMouse.y))) > 6.0f;
            auto baseDone = [&] {
                if (kind == ShapeKind::Plane || kind == ShapeKind::Sphere) {
                    finishDraw();
                } else {
                    draw_.stage = 2;
                    draw_.pressMouse = view.mouse;
                }
            };
            if (draw_.pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                draw_.pressed = false;
                if (dragged) baseDone();  // drag: the base is done; a click: the second click ends it
            } else if (!draw_.pressed && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                baseDone();
            }
        } else if (view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            // polygon: points; on the first one (or Enter) the outline is closed
            ImVec2 first;
            const bool closing = draw_.outline.size() >= 3 && view.project(draw_.outline[0], first) &&
                                 lenSq2(ImVec2(first.x - view.mouse.x, first.y - view.mouse.y)) < 12.0f * 12.0f;
            if (closing) {
                draw_.stage = 2;
                draw_.height = 0;
            } else {
                draw_.outline.push_back(draw_.b);
            }
        }
    } else if (draw_.stage == 2) {
        // the height follows the mouse along a vertical line through the base
        Vec3 base = draw_.b;
        if (kind == ShapeKind::Prism && !draw_.outline.empty()) base = draw_.outline.back();
        float h = heightOnVertical(view.rayOrigin, view.rayDirection, base) - draw_.baseY;
        if (snapGrid) h = snapTo(h, settings_.height);
        draw_.height = h;
        if (view.hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseReleased(ImGuiMouseButton_Left))) {
            // a press-drag-release draws base and height in one go; a click ends it too
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || std::abs(view.mouse.y - draw_.pressMouse.y) > 6.0f) finishDraw();
        }
    }

    // ---- what it will be
    ImDrawList* d = view.draw;
    if (draw_.stage == 0 && draw_.hoverValid) {
        ImVec2 c;
        if (view.project(draw_.hover, c)) {
            const ImU32 col = draw_.hoverSnapped ? snapColor() : previewColor();
            d->AddCircle(c, 7.0f, col, 20, 2.0f);
            d->AddLine(ImVec2(c.x - 12, c.y), ImVec2(c.x - 4, c.y), col, 1.5f);
            d->AddLine(ImVec2(c.x + 4, c.y), ImVec2(c.x + 12, c.y), col, 1.5f);
            d->AddLine(ImVec2(c.x, c.y - 12), ImVec2(c.x, c.y - 4), col, 1.5f);
            d->AddLine(ImVec2(c.x, c.y + 4), ImVec2(c.x, c.y + 12), col, 1.5f);
        }
        return;
    }
    if (draw_.stage == 3) {
        for (size_t i = 0; i + 1 < draw_.outline.size(); ++i) view.line(draw_.outline[i], draw_.outline[i + 1], previewColor(), 2.0f);
        if (!draw_.outline.empty()) view.line(draw_.outline.back(), draw_.b, ui::accentColor(0.63f), 1.5f);
        for (const Vec3& p : draw_.outline) {
            ImVec2 s;
            if (view.project(p, s)) d->AddRectFilled(ImVec2(s.x - 3, s.y - 3), ImVec2(s.x + 3, s.y + 3), previewColor());
        }
        return;
    }
    PolyMesh mesh;
    Vec3 position;
    float yaw = 0;
    if (!shapeFromDraw(mesh, position, yaw)) return;
    Transform t;
    t.position = position;
    t.rotation = quatFromYawPitchRoll(yaw);
    drawPreview(view, mesh, transformMatrix(t), previewColor());
    // sizes
    Vec3 mn, mx;
    bounds(mesh, mn, mx);
    char text[96];
    if (isRound(kind)) std::snprintf(text, sizeof(text), "\xc3\x98 %.2f m  \xc2\xb7  %.2f m", mx.x - mn.x, mx.y - mn.y);
    else std::snprintf(text, sizeof(text), "%.2f \xc3\x97 %.2f \xc3\x97 %.2f m", mx.x - mn.x, mx.y - mn.y, mx.z - mn.z);
    ImVec2 at;
    if (view.project(transformPoint(transformMatrix(t), {mx.x, mx.y, mx.z}), at)) label(d, ImVec2(at.x + 50, at.y - 14), text);
    if (draw_.hoverSnapped) {
        ImVec2 s;
        if (view.project(draw_.b, s)) d->AddCircle(s, 7.0f, snapColor(), 20, 2.0f);
    }
}

bool ModelerEditor::shapeFromDraw(PolyMesh& mesh, Vec3& position, float& yaw) const {
    const ShapeKind kind = kindOf(tool_);
    ShapeParams s = defaults_[static_cast<size_t>(kind)];
    s.kind = kind;
    s.color = grayboxPalette()[static_cast<size_t>(std::clamp(settings_.palette, 0, static_cast<int>(grayboxPalette().size()) - 1))].color;
    s.pivot = modeler::Pivot::Bottom;
    const float dx = draw_.b.x - draw_.a.x, dz = draw_.b.z - draw_.a.z;
    const bool tiny = std::abs(dx) < 0.01f && std::abs(dz) < 0.01f;
    float h = draw_.height;
    const bool heightSet = draw_.stage >= 2 && std::abs(h) >= 0.01f;
    if (!heightSet) h = s.size.y;
    yaw = 0;
    Vec3 center = (draw_.a + draw_.b) * 0.5f;
    if (kind == ShapeKind::Prism) {
        if (draw_.outline.size() < 3) return false;
        Vec3 mn{1e30f, 0, 1e30f}, mx{-1e30f, 0, -1e30f};
        for (const Vec3& p : draw_.outline) mn = {std::min(mn.x, p.x), 0, std::min(mn.z, p.z)}, mx = {std::max(mx.x, p.x), 0, std::max(mx.z, p.z)};
        center = (mn + mx) * 0.5f;
        s.outline.clear();
        for (const Vec3& p : draw_.outline) s.outline.push_back({p.x - center.x, p.z - center.z});
        s.size = {mx.x - mn.x, std::abs(h), mx.z - mn.z};
    } else if (isRound(kind)) {
        center = draw_.a;
        const float r = std::sqrt(dx * dx + dz * dz);
        if (r >= 0.01f) {
            s.size.x = s.size.z = 2.0f * r;
            if (kind == ShapeKind::Sphere) s.size.y = 2.0f * r;
            if (kind == ShapeKind::Torus) s.size.y = s.thickness * 2.0f;
        }
        if (kind != ShapeKind::Sphere && kind != ShapeKind::Torus) s.size.y = std::abs(h);
    } else if (tiny) {
        center = draw_.a;
        if (kind != ShapeKind::Plane) s.size.y = std::abs(h);
    } else {
        const float ax = std::abs(dx), az = std::abs(dz);
        switch (kind) {
            case ShapeKind::Stairs:
            case ShapeKind::Ramp:
                // up from where the drag started to where it ended
                if (az >= ax) {
                    s.size = {std::max(ax, 0.1f), std::abs(h), az};
                    yaw = dz > 0 ? 3.14159265f : 0.0f;
                } else {
                    s.size = {std::max(az, 0.1f), std::abs(h), ax};
                    yaw = dx > 0 ? -1.5707963f : 1.5707963f;
                }
                if (ax < 0.01f || az < 0.01f) s.size.x = defaults_[static_cast<size_t>(kind)].size.x;
                break;
            case ShapeKind::Arch:
            case ShapeKind::Door: {
                // a wall along the longer side of the drag
                const float along = std::max(ax, az), across = std::min(ax, az);
                s.size = {along, std::abs(h), across >= 0.05f ? across : defaults_[static_cast<size_t>(kind)].size.z};
                if (az > ax) yaw = 1.5707963f;
                if (kind == ShapeKind::Door) s.opening.x = std::min(s.opening.x, along * 0.8f);
                break;
            }
            default: s.size = {std::max(ax, 0.01f), kind == ShapeKind::Plane ? 0.0f : std::abs(h), std::max(az, 0.01f)}; break;
        }
    }
    if (kind == ShapeKind::Door) s.opening.y = std::min(s.opening.y, s.size.y * 0.9f);
    position = {center.x, draw_.baseY + (h < 0 && heightSet ? h : 0.0f), center.z};
    mesh = makeShape(s);
    return !mesh.faces.empty();
}

void ModelerEditor::finishDraw() {
    PolyMesh mesh;
    Vec3 position;
    float yaw = 0;
    const bool ok = shapeFromDraw(mesh, position, yaw);
    const ShapeKind kind = kindOf(tool_);
    draw_ = {};
    if (!ok) return;
    if (createGraybox(mesh, shapeName(kind), position, yaw) != kInvalidEntity) history_.push_back(std::string("Draw ") + shapeName(kind));
}

void ModelerEditor::drawPreview(const SceneToolInput& view, const PolyMesh& mesh, const Mat4& matrix, ImU32 color) {
    std::vector<Vec3> world(mesh.points.size());
    for (size_t i = 0; i < world.size(); ++i) world[i] = transformPoint(matrix, mesh.points[i]);
    const ImU32 fill = (color & 0x00FFFFFFu) | (60u << 24);
    for (const Face& f : mesh.faces) {
        // front faces only, as triangles (concave faces too)
        Vec3 n{};
        for (size_t i = 0; i < f.v.size(); ++i) n = n + cross(world[f.v[i]], world[f.v[(i + 1) % f.v.size()]]);
        if (dot(n, view.cameraPosition - world[f.v[0]]) <= 0) continue;
        const std::vector<uint32_t> tris = triangulateFace(mesh, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) {
            ImVec2 a, b, c;
            if (view.project(world[f.v[tris[t]]], a) && view.project(world[f.v[tris[t + 1]]], b) && view.project(world[f.v[tris[t + 2]]], c))
                view.draw->AddTriangleFilled(a, b, c, fill);
        }
    }
    for (EdgeKey e : allEdges(mesh)) view.line(world[edgeA(e)], world[edgeB(e)], color, 1.6f);
}

// ---- cut an opening through a graybox object

void ModelerEditor::sceneCut(SceneToolInput& view) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool snapGrid = settings_.snap != io.KeyCtrl;
    // a point on the face's plane, on the world grid where that keeps it on the plane
    auto onPlane = [&](Vec3 p) {
        if (snapGrid) {
            Vec3 q{snapTo(p.x, settings_.grid), snapTo(p.y, settings_.height), snapTo(p.z, settings_.grid)};
            p = q - draw_.normal * dot(q - draw_.origin, draw_.normal);
        }
        return p;
    };
    if (draw_.stage == 0) {
        draw_.hoverValid = false;
        draw_.target = kInvalidEntity;
        if (!view.hovered) return;
        const SurfaceHit hit = surfaceUnder(*this, view.rayOrigin, view.rayDirection, false);
        if (!hit.hit) return;
        draw_.target = hit.entity;
        draw_.origin = hit.point;
        draw_.normal = hit.normal;
        if (std::abs(hit.normal.y) < 0.7f) {
            draw_.v = normalize(Vec3{0, 1, 0} - hit.normal * hit.normal.y);
            draw_.u = cross(draw_.v, hit.normal);
        } else {
            draw_.u = normalize(Vec3{1, 0, 0} - hit.normal * hit.normal.x);
            draw_.v = cross(hit.normal, draw_.u);
        }
        draw_.hover = onPlane(hit.point);
        draw_.hoverValid = true;
        // the face under the mouse
        if (Doc* d = doc(meshOf(hit.entity))) {
            const Face& f = d->mesh.faces[hit.face];
            const Mat4 w = entityMatrix(hit.entity);
            for (size_t i = 0; i < f.v.size(); ++i)
                view.line(transformPoint(w, d->mesh.points[f.v[i]]), transformPoint(w, d->mesh.points[f.v[(i + 1) % f.v.size()]]), hoverColor(), 2.0f);
        }
        ImVec2 c;
        if (view.project(draw_.hover, c)) view.draw->AddCircle(c, 6.0f, previewColor(), 16, 2.0f);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            draw_.a = draw_.b = draw_.hover;
            draw_.stage = 1;
            draw_.pressed = true;
            draw_.pressMouse = view.mouse;
        }
        return;
    }
    Vec3 p;
    if (rayPlane(view.rayOrigin, view.rayDirection, draw_.a, draw_.normal, p)) draw_.b = onPlane(p);
    const float u0 = 0, v0 = 0, u1 = dot(draw_.b - draw_.a, draw_.u), v1 = dot(draw_.b - draw_.a, draw_.v);
    auto at = [&](float u, float v) { return draw_.a + draw_.u * u + draw_.v * v; };
    const ImU32 col = ui::overlayColor(ui::Hue::Red);
    view.line(at(u0, v0), at(u1, v0), col, 2.0f);
    view.line(at(u1, v0), at(u1, v1), col, 2.0f);
    view.line(at(u1, v1), at(u0, v1), col, 2.0f);
    view.line(at(u0, v1), at(u0, v0), col, 2.0f);
    char text[64];
    std::snprintf(text, sizeof(text), "%.2f \xc3\x97 %.2f m", std::abs(u1), std::abs(v1));
    ImVec2 s;
    if (view.project(at(u1, v1), s)) label(view.draw, ImVec2(s.x + 46, s.y - 12), text, col);
    const bool dragged = std::sqrt(lenSq2(ImVec2(view.mouse.x - draw_.pressMouse.x, view.mouse.y - draw_.pressMouse.y))) > 6.0f;
    bool done = false;
    if (draw_.pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        draw_.pressed = false;
        done = dragged;
    } else if (!draw_.pressed && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        done = true;
    }
    if (!done) return;
    const EntityId target = draw_.target;
    const float w = std::abs(u1), h = std::abs(v1);
    const Vec3 corner = at(std::min(u0, u1), std::min(v0, v1));
    const Vec3 n = draw_.normal, u = draw_.u, v = draw_.v;
    draw_ = {};
    Doc* d = doc(meshOf(target));
    if (!d || w < 0.01f || h < 0.01f) return;
    // a box from the face into the object, deeper than the object is big
    Vec3 mn, mx;
    bounds(d->mesh, mn, mx);
    const Mat4 world = entityMatrix(target);
    const float depth = std::sqrt(distanceSq(transformPoint(world, mn), transformPoint(world, mx))) * 2.0f + 0.1f;
    ShapeParams box;
    box.kind = ShapeKind::Box;
    box.pivot = modeler::Pivot::Corner;
    box.size = {w, depth, h};
    PolyMesh cutter = makeShape(box);
    Mat4 frame = Mat4::identity();
    const Vec3 cols[3] = {u, n * -1.0f, v};
    for (int c = 0; c < 3; ++c) {
        frame.m[c][0] = cols[c].x;
        frame.m[c][1] = cols[c].y;
        frame.m[c][2] = cols[c].z;
    }
    const Vec3 start = corner + n * 0.05f;
    frame.m[3][0] = start.x;
    frame.m[3][1] = start.y;
    frame.m[3][2] = start.z;
    const Mat4 toLocal = inverse(world) * frame;
    for (Vec3& p2 : cutter.points) p2 = transformPoint(toLocal, p2);
    touch(d->id);
    PolyMesh result = booleanOp(d->mesh, cutter, BooleanOp::Subtract);
    if (result.faces.empty()) {
        logWarn("{}", tr("Nothing was left after the cut: is the object a closed mesh?"));
        return;
    }
    d->mesh = std::move(result);
    store(d->id, true);
    history_.push_back("Cut opening");
}

// ---- measure

void ModelerEditor::sceneMeasure(SceneToolInput& view) {
    Vec3 p;
    bool valid = false, snapped = false;
    if (view.hovered) {
        if (pointNear(*this, view, view.mouse, p)) valid = snapped = true;
        else {
            const SurfaceHit hit = surfaceUnder(*this, view.rayOrigin, view.rayDirection, true);
            if (hit.hit) p = hit.point, valid = true;
        }
    }
    if (valid && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (draw_.measure.size() >= 2) draw_.measure.clear();
        draw_.measure.push_back(p);
    }
    std::vector<Vec3> pts = draw_.measure;
    if (pts.size() == 1 && valid) pts.push_back(p);
    for (const Vec3& q : pts) {
        ImVec2 s;
        if (view.project(q, s)) view.draw->AddCircleFilled(s, 4.0f, snapColor());
    }
    if (valid) {
        ImVec2 s;
        if (view.project(p, s)) view.draw->AddCircle(s, 7.0f, snapped ? snapColor() : previewColor(), 16, 2.0f);
    }
    if (pts.size() == 2) {
        view.line(pts[0], pts[1], snapColor(), 2.0f);
        const Vec3 d = pts[1] - pts[0];
        char text[128];
        std::snprintf(text, sizeof(text), "%.3f m   (x %.2f  y %.2f  z %.2f)", std::sqrt(lengthSq(d)), d.x, d.y, d.z);
        ImVec2 s;
        if (view.project((pts[0] + pts[1]) * 0.5f, s)) label(view.draw, ImVec2(s.x, s.y - 16), text, snapColor());
    }
}

// ---- paint faces with the palette color

void ModelerEditor::scenePaint(SceneToolInput& view) {
    if (!view.hovered) return;
    const uint32_t color = grayboxPalette()[static_cast<size_t>(std::clamp(settings_.palette, 0, static_cast<int>(grayboxPalette().size()) - 1))].color;
    const SurfaceHit hit = surfaceUnder(*this, view.rayOrigin, view.rayDirection, false);
    if (!hit.hit || (editing() && hit.entity != editEntity_)) return;
    Doc* d = doc(meshOf(hit.entity));
    if (!d) return;
    const Face& f = d->mesh.faces[hit.face];
    const Mat4 w = entityMatrix(hit.entity);
    std::vector<ImVec2> pts;
    for (uint32_t i : f.v) {
        ImVec2 s;
        if (view.project(transformPoint(w, d->mesh.points[i]), s)) pts.push_back(s);
    }
    const uint32_t c = color;
    const ImU32 fill = IM_COL32(c & 255, (c >> 8) & 255, (c >> 16) & 255, 150);  // (data: the material's color)
    for (size_t i = 0; i + 1 < pts.size(); ++i) view.line(transformPoint(w, d->mesh.points[f.v[i]]), transformPoint(w, d->mesh.points[f.v[i + 1]]), hoverColor(), 2.0f);
    if (pts.size() == f.v.size()) {
        const auto tris = triangulateFace(d->mesh, f);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) view.draw->AddTriangleFilled(pts[tris[t]], pts[tris[t + 1]], pts[tris[t + 2]], fill);
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return;
    touch(d->id);
    const bool whole = ImGui::GetIO().KeyShift;
    for (uint32_t i = 0; i < d->mesh.faces.size(); ++i)
        if (whole || i == hit.face) {
            d->mesh.faces[i].color = color;
            d->mesh.faces[i].material = settings_.material;
        }
    store(d->id, true);
    history_.push_back("Paint");
}

// ============================================================================ edit mode

void ModelerEditor::sceneEdit(SceneToolInput& view) {
    view.captureMouse = true;
    view.captureKeyboard = true;
    view.hideGizmo = true;
    PolyMesh* mesh = editMesh();
    if (!mesh) {
        endEdit();
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const Mat4 world = entityMatrix(editEntity_), inv = inverse(world);

    // ---- an operation following the mouse
    if (modal_.op != ModalOp::None) {
        ImVec2 a, b;
        float value = 0;
        if (modal_.op == ModalOp::Extrude) {
            if (view.project(modal_.pivot, a) && view.project(modal_.pivot + modal_.axis, b)) {
                const ImVec2 s(b.x - a.x, b.y - a.y);
                const float l2 = std::max(lenSq2(s), 1.0f);
                value = ((view.mouse.x - modal_.start.x) * s.x + (view.mouse.y - modal_.start.y) * s.y) / l2;
            }
            if (settings_.snap != io.KeyCtrl) value = snapTo(value, settings_.height);
        } else {
            const Vec3 right = normalize(cross(view.cameraForward, Vec3{0, 1, 0}));
            float l = 100.0f;
            if (view.project(modal_.pivot, a) && view.project(modal_.pivot + right, b)) l = std::max(std::sqrt(lenSq2(ImVec2(b.x - a.x, b.y - a.y))), 1.0f);
            value = std::max(0.0f, (view.mouse.x - modal_.start.x) / l);
            if (settings_.snap != io.KeyCtrl) value = snapTo(value, 0.05f);
        }
        modal_.value = value;
        *mesh = modal_.before;
        Selection s;
        switch (modal_.op) {
            case ModalOp::Extrude:
                s = mode_ == ElementMode::Edge ? extrudeEdges(*mesh, modal_.selBefore.edges, value) : extrudeFaces(*mesh, modal_.selBefore.faces, value, false);
                break;
            case ModalOp::Inset: s = insetFaces(*mesh, modal_.selBefore.faces, value, false); break;
            case ModalOp::Bevel: {
                std::set<EdgeKey> edges = modal_.selBefore.edges;
                if (edges.empty())
                    for (uint32_t f : modal_.selBefore.faces) {
                        const Face& face = modal_.before.faces[f];
                        for (size_t c = 0; c < face.v.size(); ++c) edges.insert(edgeKey(face.v[c], face.v[(c + 1) % face.v.size()]));
                    }
                s = value > 0.001f ? bevelEdges(*mesh, edges, value) : modal_.selBefore;
                break;
            }
            default: break;
        }
        sel_ = s;
        mesh->shape.reset();
        store(editAsset_, false);
        const char* names[] = {"", TR_NOOP("Extrude"), TR_NOOP("Inset"), TR_NOOP("Bevel")};
        char text[160];
        std::snprintf(text, sizeof(text), "%s %.2f m  \xc2\xb7  %s", tr(names[static_cast<int>(modal_.op)]), value, tr("click: done, Esc: cancel, Ctrl: no snapping"));
        label(view.draw, ImVec2(view.mouse.x, view.mouse.y - 28), text);
        const bool confirm = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                             ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
        const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if (confirm || cancel) {
            const ModalOp op = modal_.op;
            if (cancel) {
                *mesh = modal_.before;
                sel_ = modal_.selBefore;
                compile(editAsset_, *mesh, true);
            } else {
                LastOp l;
                l.kind = op == ModalOp::Extrude ? (mode_ == ElementMode::Edge ? LastOp::ExtrudeEdges : LastOp::Extrude)
                         : op == ModalOp::Inset ? LastOp::Inset
                                                : LastOp::Bevel;
                l.mesh = editAsset_;
                l.before = modal_.before;
                l.selectionBefore = modal_.selBefore;
                if (op == ModalOp::Bevel && l.selectionBefore.edges.empty())
                    for (uint32_t f : modal_.selBefore.faces) {
                        const Face& face = modal_.before.faces[f];
                        for (size_t c = 0; c < face.v.size(); ++c) l.selectionBefore.edges.insert(edgeKey(face.v[c], face.v[(c + 1) % face.v.size()]));
                    }
                l.amount = value;
                last_ = std::move(l);
                store(editAsset_, true);
                history_.push_back(names[static_cast<int>(op)]);
            }
            modal_ = {};
            context_->holdUndoStep(false);
        }
        drawEditOverlay(view);
        return;
    }

    if (tool_ == Tool::Knife) {
        sceneKnife(view);
        drawEditOverlay(view);
        return;
    }
    if (tool_ == Tool::LoopCut) {
        sceneLoopCut(view);
        drawEditOverlay(view);
        return;
    }
    if (tool_ == Tool::Paint) {
        scenePaint(view);
        drawEditOverlay(view);
        return;
    }

    // ---- what is under the mouse
    hover_ = {};
    std::vector<Vec3> wp(mesh->points.size());
    for (size_t i = 0; i < wp.size(); ++i) wp[i] = transformPoint(world, mesh->points[i]);
    std::vector<bool> front(mesh->faces.size(), true);
    if (!settings_.xray)
        for (size_t f = 0; f < mesh->faces.size(); ++f) {
            const Face& face = mesh->faces[f];
            Vec3 n{};
            for (size_t i = 0; i < face.v.size(); ++i) n = n + cross(wp[face.v[i]], wp[face.v[(i + 1) % face.v.size()]]);
            front[f] = dot(n, view.cameraPosition - wp[face.v[0]]) > 0;
        }
    const Topology topo = buildTopology(*mesh);
    auto pointVisible = [&](uint32_t p) {
        if (settings_.xray) return true;
        for (uint32_t f : topo.facesOfPoint[p])
            if (front[f]) return true;
        return false;
    };
    const bool overGizmo = ImGuizmo::IsOver() || ImGuizmo::IsUsing();
    if (view.hovered && !overGizmo) {
        const Vec3 lo = transformPoint(inv, view.rayOrigin), ld = transformVector(inv, view.rayDirection);
        const RayHit hit = raycast(*mesh, lo, ld, settings_.xray);
        if (hit.hit()) hover_.face = hit.face, hover_.hitLocal = hit.point;
        if (mode_ == ElementMode::Vertex) {
            float best = 12.0f * 12.0f;
            for (uint32_t p = 0; p < wp.size(); ++p) {
                if (topo.facesOfPoint[p].empty() || !pointVisible(p)) continue;
                ImVec2 s;
                if (!view.project(wp[p], s)) continue;
                const float d = lenSq2(ImVec2(s.x - view.mouse.x, s.y - view.mouse.y));
                if (d < best) best = d, hover_.point = p;
            }
        }
        if (mode_ != ElementMode::Vertex) {
            float best = mode_ == ElementMode::Edge ? 10.0f : 1e9f;
            for (const auto& [e, uses] : topo.edges) {
                bool visible = settings_.xray;
                for (const EdgeUse& u : uses) visible |= front[u.face];
                if (!visible) continue;
                if (mode_ == ElementMode::Face) {  // the face's own edge nearest to the mouse (face loops)
                    bool own = false;
                    for (const EdgeUse& u : uses) own |= u.face == hover_.face;
                    if (!own) continue;
                }
                ImVec2 a, b;
                if (!view.project(wp[edgeA(e)], a) || !view.project(wp[edgeB(e)], b)) continue;
                float t;
                const float d = segmentDistance(view.mouse, a, b, t);
                if (d < best) best = d, hover_.edge = e, hover_.edgeT = t;
            }
        }
    }

    // ---- gizmo on the selection
    bool gizmoUsing = false;
    if (!sel_.empty()) {
        const std::set<uint32_t> pts = sel_.touchedPoints(*mesh);
        if (!pts.empty()) {
            Vec3 c{};
            for (uint32_t p : pts) c = c + mesh->points[p];
            c = c * (1.0f / static_cast<float>(pts.size()));
            if (!gizmoActive_) {
                gizmoMatrix_ = Mat4::identity();
                if (view.gizmoLocal) {
                    Transform t = *context_->editWorld().get<Transform>(editEntity_);
                    t.scale = {1, 1, 1};
                    gizmoMatrix_ = transformMatrix(t);
                }
                const Vec3 pivot = transformPoint(world, c);
                gizmoMatrix_.m[3][0] = pivot.x;
                gizmoMatrix_.m[3][1] = pivot.y;
                gizmoMatrix_.m[3][2] = pivot.z;
            }
            ImGuizmo::SetOrthographic(false);
            ImGuizmo::SetDrawlist(view.draw);
            ImGuizmo::SetRect(view.origin.x, view.origin.y, view.size.x, view.size.y);
            const ImGuizmo::OPERATION ops[] = {ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE};
            const ImGuizmo::OPERATION op = ops[std::clamp(gizmoOp_, 0, 2)];
            float snap[3] = {settings_.grid, settings_.grid, settings_.grid};
            if (op == ImGuizmo::ROTATE) snap[0] = settings_.angle;
            if (op == ImGuizmo::SCALE) snap[0] = snap[1] = snap[2] = 0.1f;
            const bool snapping = settings_.snap != io.KeyCtrl;
            const Mat4 before = gizmoMatrix_;
            const bool changed = ImGuizmo::Manipulate(&view.view.m[0][0], &view.projectionGL.m[0][0], op,
                                                      view.gizmoLocal || op == ImGuizmo::SCALE ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &gizmoMatrix_.m[0][0], nullptr,
                                                      snapping ? snap : nullptr);
            gizmoUsing = ImGuizmo::IsUsing();
            if (gizmoUsing && !gizmoActive_) {
                gizmoActive_ = true;
                touch(editAsset_);
                // Shift + move: extrude, then move what was extruded
                if (io.KeyShift && op == ImGuizmo::TRANSLATE) {
                    LastOp l;
                    l.mesh = editAsset_;
                    l.before = *mesh;
                    l.selectionBefore = sel_;
                    if (mode_ == ElementMode::Face && !sel_.faces.empty()) {
                        sel_ = extrudeFaces(*mesh, sel_.faces, 0.0f, false);
                        gizmoExtruded_ = true;
                    } else if (mode_ == ElementMode::Edge && !sel_.edges.empty()) {
                        sel_ = extrudeEdges(*mesh, sel_.edges, 0.0f);
                        gizmoExtruded_ = !sel_.empty();
                    }
                }
            }
            if (changed && gizmoUsing) {
                const Mat4 delta = gizmoMatrix_ * inverse(before);
                const Mat4 local = inv * delta * world;
                transformPoints(*mesh, sel_.touchedPoints(*mesh), local);
                mesh->shape.reset();
                store(editAsset_, false);
            }
        }
    }
    if (!gizmoUsing && gizmoActive_) {
        gizmoActive_ = false;
        store(editAsset_, true);
        const char* names[] = {"Move", "Rotate", "Scale"};
        history_.push_back(gizmoExtruded_ ? "Extrude and move" : names[std::clamp(gizmoOp_, 0, 2)]);
        gizmoExtruded_ = false;
    }

    // ---- clicks: select; drag on empty space: rectangle
    const bool canClick = view.hovered && !overGizmo && !gizmoUsing;
    if (canClick && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        marqueeStart_ = view.mouse;
        marquee_ = true;
    }
    if (marquee_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const ImVec2 a(std::min(marqueeStart_.x, view.mouse.x), std::min(marqueeStart_.y, view.mouse.y));
        const ImVec2 b(std::max(marqueeStart_.x, view.mouse.x), std::max(marqueeStart_.y, view.mouse.y));
        if (b.x - a.x > 4 || b.y - a.y > 4) {
            view.draw->AddRectFilled(a, b, ui::accentColor(0.16f));
            view.draw->AddRect(a, b, ui::accentColor(0.8f));
        }
    }
    if (marquee_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        marquee_ = false;
        const ImVec2 a(std::min(marqueeStart_.x, view.mouse.x), std::min(marqueeStart_.y, view.mouse.y));
        const ImVec2 b(std::max(marqueeStart_.x, view.mouse.x), std::max(marqueeStart_.y, view.mouse.y));
        const bool add = io.KeyShift, remove = io.KeyCtrl;
        auto inside = [&](Vec3 p) {
            ImVec2 s;
            return view.project(p, s) && s.x >= a.x && s.x <= b.x && s.y >= a.y && s.y <= b.y;
        };
        if (b.x - a.x > 4 || b.y - a.y > 4) {
            Selection found;
            if (mode_ == ElementMode::Vertex) {
                for (uint32_t p = 0; p < wp.size(); ++p)
                    if (!topo.facesOfPoint[p].empty() && pointVisible(p) && inside(wp[p])) found.points.insert(p);
            } else if (mode_ == ElementMode::Edge) {
                for (const auto& [e, uses] : topo.edges) {
                    bool visible = settings_.xray;
                    for (const EdgeUse& u : uses) visible |= front[u.face];
                    if (visible && inside(wp[edgeA(e)]) && inside(wp[edgeB(e)])) found.edges.insert(e);
                }
            } else {
                for (uint32_t f = 0; f < mesh->faces.size(); ++f) {
                    if (!front[f]) continue;
                    Vec3 c{};
                    for (uint32_t p : mesh->faces[f].v) c = c + wp[p];
                    if (inside(c * (1.0f / static_cast<float>(mesh->faces[f].v.size())))) found.faces.insert(f);
                }
            }
            if (!add && !remove) sel_.clear();
            for (uint32_t p : found.points) remove ? (void)sel_.points.erase(p) : (void)sel_.points.insert(p);
            for (EdgeKey e : found.edges) remove ? (void)sel_.edges.erase(e) : (void)sel_.edges.insert(e);
            for (uint32_t f : found.faces) remove ? (void)sel_.faces.erase(f) : (void)sel_.faces.insert(f);
        } else {
            // a click
            auto pick = [&](auto& set, auto key) {
                if (io.KeyShift) {
                    if (!set.erase(key)) set.insert(key);
                } else if (io.KeyCtrl) {
                    set.erase(key);
                } else {
                    sel_.clear();
                    set.insert(key);
                }
            };
            const bool doubleClick = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (mode_ == ElementMode::Vertex && hover_.point != UINT32_MAX) {
                pick(sel_.points, hover_.point);
            } else if (mode_ == ElementMode::Edge && hover_.edge) {
                if (io.KeyAlt || doubleClick) {
                    const auto loop = io.KeyCtrl ? edgeRing(*mesh, hover_.edge) : edgeLoop(*mesh, hover_.edge);
                    if (!io.KeyShift) sel_.clear();
                    sel_.edges.insert(loop.begin(), loop.end());
                } else {
                    pick(sel_.edges, hover_.edge);
                }
            } else if (mode_ == ElementMode::Face && hover_.face != UINT32_MAX) {
                if (io.KeyAlt && hover_.edge) {
                    const auto loop = faceLoop(*mesh, hover_.face, hover_.edge);
                    if (!io.KeyShift) sel_.clear();
                    sel_.faces.insert(loop.begin(), loop.end());
                } else if (doubleClick) {
                    const auto piece = connectedFaces(*mesh, {hover_.face});
                    if (!io.KeyShift) sel_.clear();
                    sel_.faces.insert(piece.begin(), piece.end());
                } else {
                    pick(sel_.faces, hover_.face);
                }
            } else if (!io.KeyShift && !io.KeyCtrl) {
                // nothing of this mesh: another graybox object switches the edit, empty space clears
                const SurfaceHit hit = surfaceUnder(*this, view.rayOrigin, view.rayDirection, false);
                if (hit.hit && hit.entity != editEntity_) beginEdit(hit.entity, mode_);
                else sel_.clear();
            }
        }
    }
    drawEditOverlay(view);
}

void ModelerEditor::drawEditOverlay(const SceneToolInput& view) {
    PolyMesh* mesh = editMesh();
    if (!mesh) return;
    const Mat4 world = entityMatrix(editEntity_);
    std::vector<Vec3> wp(mesh->points.size());
    for (size_t i = 0; i < wp.size(); ++i) wp[i] = transformPoint(world, mesh->points[i]);
    std::vector<bool> front(mesh->faces.size(), true);
    for (size_t f = 0; f < mesh->faces.size(); ++f) {
        const Face& face = mesh->faces[f];
        Vec3 n{};
        for (size_t i = 0; i < face.v.size(); ++i) n = n + cross(wp[face.v[i]], wp[face.v[(i + 1) % face.v.size()]]);
        front[f] = dot(n, view.cameraPosition - wp[face.v[0]]) > 0;
    }
    ImDrawList* d = view.draw;
    auto fillFace = [&](uint32_t f, ImU32 color) {
        const Face& face = mesh->faces[f];
        std::vector<ImVec2> s(face.v.size());
        for (size_t i = 0; i < face.v.size(); ++i)
            if (!view.project(wp[face.v[i]], s[i])) return;
        const auto tris = triangulateFace(*mesh, face);
        for (size_t t = 0; t + 2 < tris.size(); t += 3) d->AddTriangleFilled(s[tris[t]], s[tris[t + 1]], s[tris[t + 2]], color);
    };
    for (uint32_t f : sel_.faces)
        if (f < mesh->faces.size() && (front[f] || settings_.xray)) fillFace(f, selectedFill());
    if (mode_ == ElementMode::Face && hover_.face != UINT32_MAX && hover_.face < mesh->faces.size() && !sel_.faces.count(hover_.face) && tool_ == Tool::Select &&
        modal_.op == ModalOp::None)
        fillFace(hover_.face, hoverFill());
    const Topology topo = buildTopology(*mesh);
    for (const auto& [e, uses] : topo.edges) {
        bool visible = false;
        for (const EdgeUse& u : uses) visible |= front[u.face];
        if (!visible && !settings_.xray) continue;
        const bool selected = sel_.edges.count(e) != 0;
        const bool hovered = mode_ == ElementMode::Edge && hover_.edge == e && modal_.op == ModalOp::None;
        ImU32 color = visible ? edgeColor() : edgeHiddenColor();
        float th = 1.3f;
        if (uses.size() == 1) color = visible ? ui::overlayColor(ui::Hue::Red, 0.86f) : ui::overlayColor(ui::Hue::Red, 0.27f);  // open edge
        if (hovered) color = hoverColor(), th = 2.5f;
        if (selected) color = selectedColor(), th = 2.8f;
        view.line(wp[edgeA(e)], wp[edgeB(e)], color, th);
    }
    for (uint32_t f : sel_.faces)
        if (f < mesh->faces.size()) {
            const Face& face = mesh->faces[f];
            for (size_t i = 0; i < face.v.size(); ++i) view.line(wp[face.v[i]], wp[face.v[(i + 1) % face.v.size()]], selectedColor(), 2.2f);
        }
    if (mode_ == ElementMode::Vertex || !sel_.points.empty()) {
        for (uint32_t p = 0; p < wp.size(); ++p) {
            if (topo.facesOfPoint[p].empty()) continue;
            bool visible = settings_.xray;
            for (uint32_t f : topo.facesOfPoint[p]) visible |= front[f];
            const bool selected = sel_.points.count(p) != 0;
            if (!visible && !selected) continue;
            ImVec2 s;
            if (!view.project(wp[p], s)) continue;
            const float r = selected ? 4.0f : 3.0f;
            const ImU32 col = selected ? selectedColor() : hover_.point == p ? hoverColor() : pointColor();
            d->AddRectFilled(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), col);
            d->AddRect(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), ui::color(ui::Role::PictureShade));
        }
    }
}

void ModelerEditor::sceneKnife(SceneToolInput& view) {
    PolyMesh* mesh = editMesh();
    if (!mesh) return;
    const Mat4 world = entityMatrix(editEntity_);
    // the edge under the mouse
    EdgeKey best = 0;
    float bestD = 12.0f, bestT = 0;
    for (EdgeKey e : allEdges(*mesh)) {
        ImVec2 a, b;
        if (!view.project(transformPoint(world, mesh->points[edgeA(e)]), a) || !view.project(transformPoint(world, mesh->points[edgeB(e)]), b)) continue;
        float t;
        const float d = segmentDistance(view.mouse, a, b, t);
        if (d < bestD) bestD = d, best = e, bestT = t;
    }
    // stay on the grid along the edge
    auto pointOn = [&](EdgeKey e, float t) { return transformPoint(world, lerp(mesh->points[edgeA(e)], mesh->points[edgeB(e)], t)); };
    if (best && settings_.snap != ImGui::GetIO().KeyCtrl) {
        const float l = std::sqrt(distanceSq(mesh->points[edgeA(best)], mesh->points[edgeB(best)]));
        if (l > 1e-4f) bestT = std::clamp(snapTo(bestT * l, settings_.grid * 0.5f) / l, 0.0f, 1.0f);
    }
    if (bestT < 0.001f || bestT > 0.999f) best = 0;  // ends: points already there
    if (best) {
        ImVec2 s;
        if (view.project(pointOn(best, bestT), s)) view.draw->AddCircleFilled(s, 5.0f, snapColor());
    }
    if (knife_.started) {
        ImVec2 a;
        if (view.project(pointOn(knife_.edge, knife_.t), a)) {
            ImVec2 b = view.mouse;
            if (best) view.project(pointOn(best, bestT), b);
            view.draw->AddLine(a, b, snapColor(), 2.0f);
        }
    }
    if (!view.hovered || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || !best) return;
    if (!knife_.started) {
        knife_ = {true, UINT32_MAX, best, bestT};
        return;
    }
    // a face having both edges
    uint32_t face = UINT32_MAX;
    const Topology topo = buildTopology(*mesh);
    const auto* ua = topo.find(knife_.edge);
    const auto* ub = topo.find(best);
    if (ua && ub)
        for (const EdgeUse& x : *ua)
            for (const EdgeUse& y : *ub)
                if (x.face == y.face) face = x.face;
    if (face == UINT32_MAX || best == knife_.edge) {
        knife_ = {true, UINT32_MAX, best, bestT};  // start again here
        return;
    }
    const EdgeKey from = knife_.edge;
    const float tFrom = knife_.t;
    knife_ = {};
    // t is measured from the edge's first (lower index) point, like splitEdge
    apply("Knife", [&](PolyMesh& m) {
        Selection s = knife(m, face, from, tFrom, best, bestT);
        if (mode_ == ElementMode::Vertex) {
            Selection p;
            for (EdgeKey e : s.edges) p.points.insert(edgeA(e)), p.points.insert(edgeB(e));
            return p;
        }
        if (mode_ == ElementMode::Face) s.edges.clear();
        return s;
    });
}

void ModelerEditor::sceneLoopCut(SceneToolInput& view) {
    PolyMesh* mesh = editMesh();
    if (!mesh) return;
    const Mat4 world = entityMatrix(editEntity_);
    EdgeKey best = 0;
    float bestD = 14.0f, bestT = 0.5f;
    for (EdgeKey e : allEdges(*mesh)) {
        ImVec2 a, b;
        if (!view.project(transformPoint(world, mesh->points[edgeA(e)]), a) || !view.project(transformPoint(world, mesh->points[edgeB(e)]), b)) continue;
        float t;
        const float d = segmentDistance(view.mouse, a, b, t);
        if (d < bestD) bestD = d, best = e, bestT = t;
    }
    if (!best) return;
    // the ring it would cut, with the cut's points
    const auto ring = edgeRing(*mesh, best);
    for (EdgeKey e : ring) {
        ImVec2 s;
        if (view.project(transformPoint(world, lerp(mesh->points[edgeA(e)], mesh->points[edgeB(e)], 0.5f)), s)) view.draw->AddCircleFilled(s, 3.5f, snapColor());
        view.line(transformPoint(world, mesh->points[edgeA(e)]), transformPoint(world, mesh->points[edgeB(e)]), ui::overlayColor(ui::Hue::Amber, 0.55f), 2.0f);
    }
    if (!view.hovered || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return;
    LastOp l;
    l.kind = LastOp::LoopCut;
    l.mesh = editAsset_;
    l.before = *mesh;
    l.selectionBefore = sel_;
    l.edge = best;
    l.amount = 0.5f;
    l.count = 1;
    apply("Loop cut", [&](PolyMesh& m) {
        Selection s = loopCut(m, best, 0.5f, 1);
        if (mode_ != ElementMode::Edge) s.clear();
        return s;
    });
    last_ = std::move(l);
    (void)bestT;
}

// ============================================================================ object mode overlay

void ModelerEditor::drawSceneOverlay(const SceneOverlay& view) {
    if (view.playing || editing() || !settings_.wireframe) return;
    // edges of the selected graybox objects
    for (EntityId e : context_->selectedEntities()) {
        Doc* d = doc(meshOf(e));
        if (!d || d->mesh.points.size() > 50000) continue;
        const Mat4 world = entityMatrix(e);
        std::vector<Vec3> wp(d->mesh.points.size());
        for (size_t i = 0; i < wp.size(); ++i) wp[i] = transformPoint(world, d->mesh.points[i]);
        for (EdgeKey k : allEdges(d->mesh)) view.line(wp[edgeA(k)], wp[edgeB(k)], ui::overlayColor(ui::Hue::Orange, 0.59f), 1.2f);
    }
}

}  // namespace me::editor
