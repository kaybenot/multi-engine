// Scene view: rendering the edited/played world, camera, picking, gizmos, drag & drop placing.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include <imgui.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "EditorApp.h"
#include "me/world/Builtins.h"

namespace me::editor {

namespace {

// R = Ry(yaw) * Rx(pitch) * Rz(roll) — the same order as the shaders.
void rotationMatrix(float yaw, float pitch, float roll, float r[3][3]) {
    float ca = std::cos(yaw), sa = std::sin(yaw);
    float cb = std::cos(pitch), sb = std::sin(pitch);
    float cc = std::cos(roll), sc = std::sin(roll);
    const float yx[3][3] = {{ca, sa * sb, sa * cb}, {0, cb, -sb}, {-sa, ca * sb, ca * cb}};
    for (int i = 0; i < 3; ++i) {
        r[i][0] = yx[i][0] * cc + yx[i][1] * sc;
        r[i][1] = -yx[i][0] * sc + yx[i][1] * cc;
        r[i][2] = yx[i][2];
    }
}

render::Mat4 compose(const Transform& t) {
    float r[3][3];
    rotationMatrix(t.yaw, t.pitch, t.roll, r);
    const float s[3] = {t.scale.x, t.scale.y, t.scale.z};
    render::Mat4 m = render::Mat4::identity();
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) m.m[col][row] = r[row][col] * s[col];
    m.m[3][0] = t.position.x;
    m.m[3][1] = t.position.y;
    m.m[3][2] = t.position.z;
    return m;
}

void decompose(const render::Mat4& m, Vec3& position, float& yaw, float& pitch, float& roll, Vec3& scale) {
    position = {m.m[3][0], m.m[3][1], m.m[3][2]};
    float s[3], r[3][3];
    for (int col = 0; col < 3; ++col) {
        s[col] = std::sqrt(m.m[col][0] * m.m[col][0] + m.m[col][1] * m.m[col][1] + m.m[col][2] * m.m[col][2]);
        for (int row = 0; row < 3; ++row) r[row][col] = s[col] > 1e-8f ? m.m[col][row] / s[col] : 0.0f;
    }
    scale = {s[0], s[1], s[2]};
    pitch = std::asin(std::clamp(-r[1][2], -1.0f, 1.0f));
    yaw = std::atan2(r[0][2], r[2][2]);
    roll = std::atan2(r[1][0], r[1][1]);
}

// Inverse rotation (world -> local) of a vector.
Vec3 unrotate(Vec3 v, float yaw, float pitch, float roll) {
    float c = std::cos(yaw), s = std::sin(yaw);
    v = {v.x * c - v.z * s, v.y, v.x * s + v.z * c};
    c = std::cos(pitch);
    s = std::sin(pitch);
    v = {v.x, v.y * c + v.z * s, -v.y * s + v.z * c};
    c = std::cos(roll);
    s = std::sin(roll);
    return {v.x * c + v.y * s, -v.x * s + v.y * c, v.z};
}

// Ray vs axis-aligned box (slab test). Returns the entry distance or -1.
float rayBox(Vec3 o, Vec3 d, Vec3 mn, Vec3 mx) {
    float tmin = 0.0f, tmax = std::numeric_limits<float>::max();
    const float oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z}, lo[3] = {mn.x, mn.y, mn.z}, hi[3] = {mx.x, mx.y, mx.z};
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dd[a]) < 1e-9f) {
            if (oo[a] < lo[a] || oo[a] > hi[a]) return -1.0f;
            continue;
        }
        float t1 = (lo[a] - oo[a]) / dd[a], t2 = (hi[a] - oo[a]) / dd[a];
        if (t1 > t2) std::swap(t1, t2);
        tmin = std::max(tmin, t1);
        tmax = std::min(tmax, t2);
        if (tmin > tmax) return -1.0f;
    }
    return tmin;
}

void unpackColor(uint32_t c, float out[4]) {
    for (int i = 0; i < 4; ++i) out[i] = static_cast<float>((c >> (i * 8)) & 255) / 255.0f;
}

}  // namespace

// ============================================================================ rays + picking

bool EditorApp::viewportRay(ImVec2 mouse, Vec3& origin, Vec3& direction) const {
    if (viewportSize_.x <= 0 || viewportSize_.y <= 0) return false;
    float u = (mouse.x - viewportOrigin_.x) / viewportSize_.x;
    float v = (mouse.y - viewportOrigin_.y) / viewportSize_.y;
    origin = camera_.position;
    direction = camera_.rayDirection(u, v, viewportSize_.x / viewportSize_.y);
    return true;
}

Vec3 EditorApp::groundPointUnder(ImVec2 mouse) const {
    Vec3 o, d;
    if (!viewportRay(mouse, o, d)) return {};
    Vec3 p = o + d * 20.0f;
    if (d.y < -1e-3f) {
        float t = std::min(-o.y / d.y, 1000.0f);
        if (t > 0) p = o + d * t;
    }
    if (snap_ && snapMove_ > 0) {
        p.x = std::round(p.x / snapMove_) * snapMove_;
        p.z = std::round(p.z / snapMove_) * snapMove_;
    }
    if (std::abs(p.y) < 1e-3f) p.y = 0;
    return p;
}

Vec3 EditorApp::placementPoint() const {
    return groundPointUnder(ImVec2(viewportOrigin_.x + viewportSize_.x * 0.5f, viewportOrigin_.y + viewportSize_.y * 0.5f));
}

EntityId EditorApp::pick(ImVec2 mouse) const {
    Vec3 o, d;
    if (!viewportRay(mouse, o, d)) return kInvalidEntity;
    float best = std::numeric_limits<float>::max();
    EntityId hit = kInvalidEntity;
    for (const DrawRef& ref : drawn_) {
        const auto& in = ref.instance;
        Vec3 mn, mx;
        scene_->meshBounds(ref.mesh, mn, mx);
        Vec3 lo = unrotate(o - Vec3{in.position[0], in.position[1], in.position[2]}, in.yaw, in.pitch, in.roll);
        Vec3 ld = unrotate(d, in.yaw, in.pitch, in.roll);
        const float s[3] = {in.scale[0], in.scale[1], in.scale[2]};
        if (std::abs(s[0]) < 1e-6f || std::abs(s[1]) < 1e-6f || std::abs(s[2]) < 1e-6f) continue;
        lo = {lo.x / s[0], lo.y / s[1], lo.z / s[2]};
        ld = {ld.x / s[0], ld.y / s[1], ld.z / s[2]};  // t stays in world units
        float t = rayBox(lo, ld, mn, mx);
        if (t >= 0 && t < best) {
            best = t;
            hit = ref.entity;
        }
    }
    return hit;
}

void EditorApp::focusOn(EntityId e) {
    for (const DrawRef& ref : drawn_) {
        if (ref.entity != e) continue;
        Vec3 mn, mx;
        scene_->meshBounds(ref.mesh, mn, mx);
        const auto& in = ref.instance;
        float size = std::max({(mx.x - mn.x) * in.scale[0], (mx.y - mn.y) * in.scale[1], (mx.z - mn.z) * in.scale[2], 1.0f});
        Vec3 center{in.position[0], in.position[1] + (mn.y + mx.y) * 0.5f * in.scale[1], in.position[2]};
        camera_.focus(center, std::clamp(size * 2.5f, 4.0f, 400.0f));
        return;
    }
}

// ============================================================================ gizmo + toolbar

bool EditorApp::drawGizmo() {
    if (session_ || selected_ == kInvalidEntity || inspectAsset_) return false;
    Transform* t = edit_.world().get<Transform>(selected_);
    if (!t) return false;

    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(viewportOrigin_.x, viewportOrigin_.y, viewportSize_.x, viewportSize_.y);
    const float aspect = viewportSize_.y > 0 ? viewportSize_.x / viewportSize_.y : 1.0f;
    render::Mat4 view = camera_.view();
    render::Mat4 proj = camera_.projectionGL(aspect);
    render::Mat4 model = compose(*t);

    const ImGuizmo::OPERATION ops[] = {ImGuizmo::TRANSLATE, ImGuizmo::ROTATE, ImGuizmo::SCALE};
    const ImGuizmo::OPERATION op = ops[gizmoOperation_];
    const ImGuizmo::MODE mode = (gizmoLocal_ || op == ImGuizmo::SCALE) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
    float snapValues[3] = {snapMove_, snapMove_, snapMove_};
    if (op == ImGuizmo::ROTATE) snapValues[0] = snapAngle_;
    if (op == ImGuizmo::SCALE) snapValues[0] = snapValues[1] = snapValues[2] = snapScale_;

    if (ImGuizmo::Manipulate(&view.m[0][0], &proj.m[0][0], op, mode, &model.m[0][0], nullptr, snap_ ? snapValues : nullptr)) {
        Vec3 position, scale;
        float yaw, pitch, roll;
        decompose(model, position, yaw, pitch, roll, scale);
        // Only take what this operation changes (avoids float noise in the other values).
        if (op == ImGuizmo::TRANSLATE) t->position = position;
        if (op == ImGuizmo::ROTATE) {
            t->yaw = yaw;
            t->pitch = pitch;
            t->roll = roll;
        }
        if (op == ImGuizmo::SCALE) t->scale = scale;
        edit_.markChanged();
    }
    return ImGuizmo::IsOver() || ImGuizmo::IsUsing();
}

void EditorApp::drawViewportToolbar() {
    if (session_) return;
    const float pad = 8.0f;
    const float width = 410.0f;
    ImGui::SetCursorScreenPos(ImVec2(viewportOrigin_.x + viewportSize_.x - width - pad, viewportOrigin_.y + pad));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 4));
    const char* names[] = {tr("Move (W)"), tr("Rotate (E)"), tr("Scale (R)")};
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine(0, 2);
        bool active = gizmoOperation_ == i;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(names[i])) gizmoOperation_ = i;
        if (active) ImGui::PopStyleColor();
    }
    ImGui::SameLine(0, 8);
    if (ImGui::Button(gizmoLocal_ ? tr("Local") : tr("World"))) gizmoLocal_ = !gizmoLocal_;
    ImGui::SameLine(0, 8);
    if (snap_) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button(tr("Snap"))) snap_ = !snap_;
    if (snap_) ImGui::PopStyleColor();
    if (ImGui::BeginPopupContextItem("snap")) {
        ImGui::SetNextItemWidth(120);
        ImGui::DragFloat(tr("move"), &snapMove_, 0.05f, 0.01f, 100.0f, "%.2f");
        ImGui::SetNextItemWidth(120);
        ImGui::DragFloat(tr("rotate"), &snapAngle_, 0.5f, 1.0f, 90.0f, "%.0f°");
        ImGui::SetNextItemWidth(120);
        ImGui::DragFloat(tr("scale"), &snapScale_, 0.01f, 0.01f, 10.0f, "%.2f");
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Right-click: snap steps"));
    ImGui::PopStyleVar();
}

// ============================================================================ viewport panel

void EditorApp::drawViewport() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool open = ImGui::Begin(windowTitle("Scene", "Viewport").c_str());
    ImGui::PopStyleVar();
    if (!open) {
        ImGui::End();
        return;
    }
    ImVec2 avail = ImGui::GetContentRegionAvail();
    requestedViewportSize_ = ImVec2(std::max(avail.x, 16.0f), std::max(avail.y, 16.0f));
    viewportOrigin_ = ImGui::GetCursorScreenPos();
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<uint64_t>(viewportTexture_))), viewportSize_);
    const bool hovered = ImGui::IsItemHovered();
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* draw = ImGui::GetWindowDrawList();

    // --- drop models / prefabs from the content browser onto the ground
    if (!session_ && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
            Vec3 at = groundPointUnder(ImGui::GetMousePos());
            float sx, sy, depth;
            if (render::projectToScreen(lastViewProj_, at, sx, sy, depth)) {
                ImVec2 c(viewportOrigin_.x + sx * viewportSize_.x, viewportOrigin_.y + sy * viewportSize_.y);
                draw->AddCircle(c, 10.0f, IM_COL32(255, 210, 60, 255), 24, 2.0f);
                draw->AddLine(ImVec2(c.x - 14, c.y), ImVec2(c.x + 14, c.y), IM_COL32(255, 210, 60, 200));
                draw->AddLine(ImVec2(c.x, c.y - 14), ImVec2(c.x, c.y + 14), IM_COL32(255, 210, 60, 200));
            }
            if (p->IsDelivery()) placeAsset(*static_cast<const AssetId*>(p->Data), at);
        }
        ImGui::EndDragDropTarget();
    }

    drawColliderShapes(draw);

    // --- labels of server-only markers (spawners, start points, ...)
    if (!session_ && settings_.showServerMarkers) {
        const ComponentId nameId = edit_.registry().idOf(kNameName);
        for (const DrawRef& ref : drawn_) {
            if (!ref.marker) continue;
            Vec3 top{ref.instance.position[0], ref.instance.position[1] + ref.instance.scale[1] * 1.2f, ref.instance.position[2]};
            float sx, sy, depth;
            if (!render::projectToScreen(lastViewProj_, top, sx, sy, depth) || sx < 0 || sx > 1 || sy < 0 || sy > 1) continue;
            const auto* n = nameId != kInvalidComponent ? static_cast<const Name*>(edit_.world().get(nameId, ref.entity)) : nullptr;
            const char* text = n && n->text[0] ? n->text : "ServerOnly";
            ImVec2 size = ImGui::CalcTextSize(text);
            ImVec2 pos(viewportOrigin_.x + sx * viewportSize_.x - size.x * 0.5f, viewportOrigin_.y + sy * viewportSize_.y - size.y);
            draw->AddRectFilled(ImVec2(pos.x - 4, pos.y - 1), ImVec2(pos.x + size.x + 4, pos.y + size.y + 1), IM_COL32(40, 20, 60, 170), 3.0f);
            draw->AddText(pos, IM_COL32(215, 180, 255, 255), text);
        }
    }

    // --- gizmo, then the toolbar on top of it
    const bool overGizmo = drawGizmo();
    if (ImGuizmo::IsUsing() && !gizmoWasUsing_) inspectAsset_ = false;
    gizmoWasUsing_ = ImGuizmo::IsUsing();
    drawViewportToolbar();
    const bool overUi = ImGui::IsAnyItemHovered();
    const bool controlling = controllingPlayer();
    viewportActive_ = hovered || ImGui::IsWindowFocused();
    if (controlling && hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        ImGui::SetWindowFocus();  // keyboard goes to the player from now on

    // --- camera: hold RMB to fly (when not controlling a player: then RMB turns its camera)
    if (!controlling && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) flying_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) flying_ = false;
    if (flying_) {
        ImGui::SetWindowFocus();
        camera_.rotate(io.MouseDelta.x, io.MouseDelta.y);
        float f = (ImGui::IsKeyDown(ImGuiKey_W) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_S) ? 1.0f : 0.0f);
        float r = (ImGui::IsKeyDown(ImGuiKey_D) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_A) ? 1.0f : 0.0f);
        float u = (ImGui::IsKeyDown(ImGuiKey_E) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_Q) ? 1.0f : 0.0f);
        camera_.move(f, r, u, io.DeltaTime, io.KeyShift);
        if (io.MouseWheel != 0) camera_.speed = std::clamp(camera_.speed * (io.MouseWheel > 0 ? 1.2f : 1.0f / 1.2f), 2.0f, 2000.0f);
    } else if (!controlling && hovered && io.MouseWheel != 0) {
        camera_.move(io.MouseWheel * 8.0f, 0, 0, 1.0f / 60.0f, io.KeyShift);
    }

    // --- picking
    if (!controlling && hovered && !overUi && !overGizmo && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        selected_ = pick(ImGui::GetMousePos());
        inspectAsset_ = false;
        ImGui::SetWindowFocus();
    }

    // --- keys (view hovered or focused)
    if (viewportActive_ && !controlling && !flying_ && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_F)) focusRequested_ = true;
        if (!session_ && !io.KeyCtrl) {
            if (ImGui::IsKeyPressed(ImGuiKey_W, false)) gizmoOperation_ = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_E, false)) gizmoOperation_ = 1;
            if (ImGui::IsKeyPressed(ImGuiKey_R, false)) gizmoOperation_ = 2;
        }
        if (!session_ && selected_ != kInvalidEntity && !inspectAsset_) {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
                edit_.destroy(selected_);
                selected_ = kInvalidEntity;
            } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
                selected_ = edit_.duplicate(selected_);
            }
        }
    }
    if (focusRequested_) {
        focusRequested_ = false;
        focusOn(selected_);
    }

    // --- overlay
    std::string info = session_ ? trf("{}  |  {} objects", playWorldName(viewedPlayWorld_), drawn_.size())
                                : trf("{}  |  {} objects", sceneDisplayName(), drawn_.size());
    draw->AddText(ImVec2(viewportOrigin_.x + 10, viewportOrigin_.y + 8), IM_COL32(230, 230, 230, 220), info.c_str());
    draw->AddText(ImVec2(viewportOrigin_.x + 10, viewportOrigin_.y + 26), IM_COL32(170, 170, 170, 180),
                  controlling ? tr("You control this player: WASD walk, Space/LMB attack, RMB turn camera, wheel zoom")
                  : session_  ? tr("RMB + WASD/QE: fly   wheel: speed   LMB: select   F: focus")
                              : tr("RMB + WASD/QE: fly   LMB: select   W/E/R: move/rotate/scale   F: focus   drop models here"));
    if (session_ && viewedPlayWorld_ > 0) {
        ImGui::SetCursorScreenPos(ImVec2(viewportOrigin_.x + 10, viewportOrigin_.y + 46));
        ImGui::Checkbox(tr("control player"), &controlPlayer_);
        ImGui::SameLine();
        ImGui::Checkbox(tr("interpolation"), &interpolate_);
    } else if (session_) {
        ImGui::SetCursorScreenPos(ImVec2(viewportOrigin_.x + 10, viewportOrigin_.y + 46));
        if (ImGui::SmallButton(tr("Play as client 0"))) viewedPlayWorld_ = 1;
    }
    ImGui::End();
}

// ============================================================================ collider wireframes

void EditorApp::drawColliderShapes(ImDrawList* draw) {
    World* world = viewedWorld();
    if (!world) return;
    const ComponentRegistry& reg = world->registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId colliderId = reg.idOf(kColliderName);
    const ComponentId bodyId = reg.idOf(kRigidBodyName);
    const ComponentId characterId = reg.idOf(kCharacterControllerName);
    if (transformId == kInvalidComponent || colliderId == kInvalidComponent) return;
    ClientHost* viewer = session_ ? playClient(viewedPlayWorld_) : nullptr;

    auto drawEntity = [&](EntityId e) {
        Transform t = *static_cast<const Transform*>(world->get(transformId, e));
        if (viewer) viewer->sampleTransform(e, t);
        float r[3][3];
        rotationMatrix(t.yaw, t.pitch, t.roll, r);
        auto toWorld = [&](Vec3 v) {  // v: local, already scaled
            return Vec3{t.position.x + r[0][0] * v.x + r[0][1] * v.y + r[0][2] * v.z, t.position.y + r[1][0] * v.x + r[1][1] * v.y + r[1][2] * v.z,
                        t.position.z + r[2][0] * v.x + r[2][1] * v.y + r[2][2] * v.z};
        };
        auto line = [&](Vec3 a, Vec3 b, ImU32 color) {
            float ax, ay, ad, bx, by, bd;
            Vec3 wa = toWorld(a), wb = toWorld(b);
            if (!render::projectToScreen(lastViewProj_, wa, ax, ay, ad) || !render::projectToScreen(lastViewProj_, wb, bx, by, bd)) return;
            draw->AddLine(ImVec2(viewportOrigin_.x + ax * viewportSize_.x, viewportOrigin_.y + ay * viewportSize_.y),
                          ImVec2(viewportOrigin_.x + bx * viewportSize_.x, viewportOrigin_.y + by * viewportSize_.y), color, 1.5f);
        };
        // circle around `c` in the plane spanned by u and v
        auto circle = [&](Vec3 c, Vec3 u, Vec3 v, float radius, ImU32 color, float from = 0.0f, float to = 6.2831853f) {
            const int n = 24;
            Vec3 prev{};
            for (int i = 0; i <= n; ++i) {
                float a = from + (to - from) * static_cast<float>(i) / n;
                Vec3 p = c + u * (std::cos(a) * radius) + v * (std::sin(a) * radius);
                if (i) line(prev, p, color);
                prev = p;
            }
        };
        auto capsule = [&](Vec3 center, float radius, float height, ImU32 color) {
            float half = std::max(0.0f, 0.5f * height - radius);
            Vec3 top = center + Vec3{0, half, 0}, bottom = center - Vec3{0, half, 0};
            const Vec3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
            circle(top, X, Z, radius, color);
            circle(bottom, X, Z, radius, color);
            for (Vec3 d : {X, Z, X * -1.0f, Z * -1.0f}) line(top + d * radius, bottom + d * radius, color);
            circle(top, X, Y, radius, color, 0.0f, 3.1415927f);
            circle(top, Z, Y, radius, color, 0.0f, 3.1415927f);
            circle(bottom, X, Y, radius, color, 3.1415927f, 6.2831853f);
            circle(bottom, Z, Y, radius, color, 3.1415927f, 6.2831853f);
        };

        const bool selectedOne = e == selected_ && !inspectAsset_;
        if (const auto* cc = characterId != kInvalidComponent ? static_cast<const CharacterController*>(world->get(characterId, e)) : nullptr) {
            capsule({0, 0.5f * std::max(cc->height, 2.0f * cc->radius), 0}, cc->radius, std::max(cc->height, 2.0f * cc->radius),
                    selectedOne ? IM_COL32(120, 230, 255, 255) : IM_COL32(120, 230, 255, 150));
            return;
        }
        const auto* c = static_cast<const Collider*>(world->get(colliderId, e));
        if (!c) return;
        const auto* rb = bodyId != kInvalidComponent ? static_cast<const RigidBody*>(world->get(bodyId, e)) : nullptr;
        ImU32 color = IM_COL32(110, 230, 110, 255);                                                      // static
        if (rb && rb->motion == static_cast<uint32_t>(BodyMotion::Dynamic)) color = IM_COL32(110, 160, 255, 255);    // dynamic
        if (rb && rb->motion == static_cast<uint32_t>(BodyMotion::Kinematic)) color = IM_COL32(255, 180, 80, 255);   // kinematic
        if (!selectedOne) color = (color & 0x00FFFFFFu) | (150u << 24);
        const Vec3 s = t.scale;
        const Vec3 center{c->center.x * s.x, c->center.y * s.y, c->center.z * s.z};
        switch (static_cast<ColliderShape>(c->shape)) {
            case ColliderShape::Sphere: {
                float radius = c->radius * std::max({std::abs(s.x), std::abs(s.y), std::abs(s.z)});
                circle(center, {1, 0, 0}, {0, 0, 1}, radius, color);
                circle(center, {1, 0, 0}, {0, 1, 0}, radius, color);
                circle(center, {0, 0, 1}, {0, 1, 0}, radius, color);
                break;
            }
            case ColliderShape::Capsule: {
                float radius = c->radius * std::max(std::abs(s.x), std::abs(s.z));
                capsule(center, radius, std::max(c->height * std::abs(s.y), 2.0f * radius), color);
                break;
            }
            default: {
                Vec3 h{0.5f * c->size.x * s.x, 0.5f * c->size.y * s.y, 0.5f * c->size.z * s.z};
                Vec3 p[8];
                for (int i = 0; i < 8; ++i) p[i] = center + Vec3{(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z};
                const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
                for (const auto& edge : edges) line(p[edge[0]], p[edge[1]], color);
                break;
            }
        }
    };

    const ComponentId modelId = reg.idOf(kModelName);
    if (settings_.showColliders) {
        for (EntityId e : world->entitiesWith(colliderId)) drawEntity(e);
        if (characterId != kInvalidComponent)
            for (EntityId e : world->entitiesWith(characterId))
                if (!world->has(colliderId, e)) drawEntity(e);
        return;
    }
    // Collision-only entities (no model) are invisible otherwise: always show their outline.
    for (EntityId e : world->entitiesWith(colliderId))
        if (e != selected_ && (modelId == kInvalidComponent || !world->has(modelId, e))) drawEntity(e);
    if (selected_ != kInvalidEntity && !inspectAsset_ && world->alive(selected_) && world->has(transformId, selected_)) drawEntity(selected_);
}

// ============================================================================ rendering

void EditorApp::renderScene(VkCommandBuffer cmd, uint32_t frameIndex) {
    drawItems_.clear();
    drawn_.clear();

    if (World* world = viewedWorld()) {
        const ComponentRegistry& reg = world->registry();
        const ComponentId transformId = reg.idOf(kTransformName);
        const ComponentId modelId = reg.idOf(kModelName);
        const ComponentId serverOnlyId = reg.idOf(kServerOnlyName);
        const ComponentId colliderId = reg.idOf(kColliderName);
        ClientHost* viewer = session_ ? playClient(viewedPlayWorld_) : nullptr;
        const bool selectionVisible = !inspectAsset_;

        for (EntityId e : world->entitiesWith(transformId)) {
            Transform t = *static_cast<const Transform*>(world->get(transformId, e));
            if (viewer && interpolate_) viewer->sampleTransform(e, t);
            const Model* model = modelId != kInvalidComponent ? static_cast<const Model*>(world->get(modelId, e)) : nullptr;
            const bool marker = serverOnlyId != kInvalidComponent && world->has(serverOnlyId, e);
            if (!model && !marker && colliderId != kInvalidComponent && world->has(colliderId, e)) continue;  // collision only: wireframe
            if (marker && !session_ && !settings_.showServerMarkers) continue;

            render::DrawItem item;
            render::SceneInstance& in = item.instance;
            in.position[0] = t.position.x;
            in.position[1] = t.position.y;
            in.position[2] = t.position.z;
            in.yaw = t.yaw;
            in.pitch = t.pitch;
            in.roll = t.roll;
            in.scale[0] = t.scale.x;
            in.scale[1] = t.scale.y;
            in.scale[2] = t.scale.z;
            in.color[0] = in.color[1] = in.color[2] = in.color[3] = 1.0f;
            if (model) {
                item.mesh = scene_->meshFor(model->mesh);
                unpackColor(model->tint, in.color);
            } else if (marker) {  // spawners, player starts, ...: a small purple block
                in.scale[0] *= 0.8f;
                in.scale[1] *= 0.4f;
                in.scale[2] *= 0.8f;
                in.color[0] = 0.62f;
                in.color[1] = 0.38f;
                in.color[2] = 1.0f;
            } else {  // no model: grey placeholder
                in.color[0] = in.color[1] = 0.62f;
                in.color[2] = 0.68f;
            }
            if (viewer && world->owner(e) == viewer->id()) {  // this client's own character
                in.color[0] *= 0.7f;
                in.color[2] *= 0.7f;
            }
            in.highlight = (selectionVisible && e == selected_) ? 1.0f : 0.0f;
            drawItems_.push_back(item);
            drawn_.push_back({e, item.mesh, in, marker});
        }
    }

    render::SceneView view;
    float aspect = viewportSize_.y > 0 ? viewportSize_.x / viewportSize_.y : 1.0f;
    if (controllingPlayer()) {
        view.viewProj = followCamera_.viewProj(aspect);
        view.cameraPosition = followCamera_.position();
    } else {
        view.viewProj = camera_.viewProj(aspect);
        view.cameraPosition = camera_.position;
    }
    view.gridExtent = std::max(400.0f, camera_.position.y * 8.0f);
    lastViewProj_ = view.viewProj;
    scene_->render(cmd, frameIndex, view, drawItems_);
}

}  // namespace me::editor

namespace me::editor {

// ============================================================================ play input

bool EditorApp::controllingPlayer() {
    return session_ && controlPlayer_ && viewedPlayWorld_ > 0 && playClient(viewedPlayWorld_) != nullptr;
}

void EditorApp::updatePlayInput(bool viewportActive) {
    // The viewed client gets the keyboard/mouse; every other client none.
    ClientHost* target = controllingPlayer() ? playClient(viewedPlayWorld_) : nullptr;
    if (target != inputClient_) {
        for (int i = 0; i < session_->clientCount(); ++i) session_->client(i).setInput(nullptr);
        if (target) target->setInput(&playInput_);
        if (target && !inputClient_) followCamera_.yaw = camera_.yaw;  // start looking the same way
        inputClient_ = target;
        playInput_.clear();
    }
    if (!target) return;

    static const std::pair<ImGuiKey, int> keys[] = {
        {ImGuiKey_A, 4}, {ImGuiKey_B, 5}, {ImGuiKey_C, 6}, {ImGuiKey_D, 7}, {ImGuiKey_E, 8}, {ImGuiKey_F, 9}, {ImGuiKey_G, 10},
        {ImGuiKey_H, 11}, {ImGuiKey_I, 12}, {ImGuiKey_J, 13}, {ImGuiKey_K, 14}, {ImGuiKey_L, 15}, {ImGuiKey_M, 16}, {ImGuiKey_N, 17},
        {ImGuiKey_O, 18}, {ImGuiKey_P, 19}, {ImGuiKey_Q, 20}, {ImGuiKey_R, 21}, {ImGuiKey_S, 22}, {ImGuiKey_T, 23}, {ImGuiKey_U, 24},
        {ImGuiKey_V, 25}, {ImGuiKey_W, 26}, {ImGuiKey_X, 27}, {ImGuiKey_Y, 28}, {ImGuiKey_Z, 29}, {ImGuiKey_1, 30}, {ImGuiKey_2, 31},
        {ImGuiKey_3, 32}, {ImGuiKey_4, 33}, {ImGuiKey_5, 34}, {ImGuiKey_6, 35}, {ImGuiKey_7, 36}, {ImGuiKey_8, 37}, {ImGuiKey_9, 38},
        {ImGuiKey_0, 39}, {ImGuiKey_Enter, 40}, {ImGuiKey_Escape, 41}, {ImGuiKey_Backspace, 42}, {ImGuiKey_Tab, 43},
        {ImGuiKey_Space, 44}, {ImGuiKey_F1, 58}, {ImGuiKey_F2, 59}, {ImGuiKey_F3, 60}, {ImGuiKey_F4, 61}, {ImGuiKey_F8, 65},
        {ImGuiKey_F9, 66}, {ImGuiKey_F10, 67}, {ImGuiKey_F11, 68}, {ImGuiKey_F12, 69}, {ImGuiKey_RightArrow, 79},
        {ImGuiKey_LeftArrow, 80}, {ImGuiKey_DownArrow, 81}, {ImGuiKey_UpArrow, 82}, {ImGuiKey_LeftCtrl, 224},
        {ImGuiKey_LeftShift, 225}, {ImGuiKey_LeftAlt, 226}, {ImGuiKey_RightCtrl, 228}, {ImGuiKey_RightShift, 229},
        {ImGuiKey_RightAlt, 230}};
    ImGuiIO& io = ImGui::GetIO();
    const bool focused = viewportActive && !io.WantTextInput;
    for (auto [key, code] : keys) {
        const bool down = focused && ImGui::IsKeyDown(key);
        if (down && !playInput_.keys[code]) playInput_.pressed[code] = 1;
        playInput_.keys[code] = down ? 1 : 0;
    }
    playInput_.mouseButtons = 0;
    for (int b = 0; b < 3; ++b) {
        if (!focused) break;
        if (ImGui::IsMouseDown(b)) playInput_.mouseButtons |= 1u << b;
        if (ImGui::IsMouseClicked(b)) playInput_.mousePressed |= 1u << b;
    }
    if (focused) {
        playInput_.mouseDeltaX += io.MouseDelta.x;
        playInput_.mouseDeltaY += io.MouseDelta.y;
        playInput_.wheel += io.MouseWheel;
        followCamera_.handleInput(playInput_);
    }
    playInput_.focused = focused ? 1 : 0;
    playInput_.cameraYaw = followCamera_.yaw;
}

}  // namespace me::editor
