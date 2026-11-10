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
#include "me/editor/Widgets.h"
#include "me/core/Profiler.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingSettings.h"
#include "me/world/Builtins.h"

namespace me::editor {

namespace {

using render::rotationMatrix;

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

bool EditorApp::overlayProject(Vec3 p, ImVec2& out) const {
    float sx, sy, depth;
    if (!render::projectToScreen(lastViewProj_, p, sx, sy, depth) || sx < -0.1f || sx > 1.1f || sy < -0.1f || sy > 1.1f) return false;
    out = ImVec2(viewportOrigin_.x + sx * viewportSize_.x, viewportOrigin_.y + sy * viewportSize_.y);
    return true;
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
    const float width = 480.0f;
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
    // `active` is read once: toggling snap_ inside the button must not unbalance Push/Pop
    // (that mismatch used to crash the editor).
    const bool snapActive = snap_;
    if (snapActive) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button(tr("Snap"))) snap_ = !snap_;
    if (snapActive) ImGui::PopStyleColor();
    if (ImGui::BeginPopupContextItem("snap")) {
        ImGui::SetNextItemWidth(120);
        ui::dragFloat(tr("move"), &snapMove_, 0.05f, 0.0001f, 100000.0f, "%.3f");
        ImGui::SetNextItemWidth(120);
        ui::dragFloat(tr("rotate"), &snapAngle_, 0.5f, 0.01f, 360.0f, "%.2f°");
        ImGui::SetNextItemWidth(120);
        ui::dragFloat(tr("scale"), &snapScale_, 0.01f, 0.0001f, 1000.0f, "%.3f");
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Right-click: snap steps"));
    // Gizmos: what is drawn on top of the scene (core + modules)
    ImGui::SameLine(0, 8);
    if (ImGui::Button(tr("Gizmos"))) ImGui::OpenPopup("gizmos");
    if (ImGui::BeginPopup("gizmos")) {
        if (ImGui::MenuItem(tr("Show server-only markers"), nullptr, &settings_.showServerMarkers)) saveSettings();
        forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Gizmos); });
        ImGui::EndPopup();
    }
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
    const bool controlling = controllingPlayer();

    // --- camera first: everything drawn on top of the scene below (gizmo, collider outlines,
    // labels) must use the same camera as the scene image rendered at the end of this frame,
    // otherwise the overlays trail one frame behind while the camera moves.
    // Hold RMB to fly (when not controlling a player: then RMB turns its camera).
    if (!controlling && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) flying_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) flying_ = false;
    if (flying_) {
        ImGui::SetWindowFocus();
        camera_.rotate(io.MouseDelta.x, io.MouseDelta.y);
        float f = (ImGui::IsKeyDown(ImGuiKey_W) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_S) ? 1.0f : 0.0f);
        float r = (ImGui::IsKeyDown(ImGuiKey_D) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_A) ? 1.0f : 0.0f);
        float u = (ImGui::IsKeyDown(ImGuiKey_E) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_Q) ? 1.0f : 0.0f);
        camera_.move(f, r, u, io.DeltaTime, io.KeyShift);
        if (io.MouseWheel != 0) camera_.speed = std::clamp(camera_.speed * (io.MouseWheel > 0 ? 1.2f : 1.0f / 1.2f), 0.01f, 100000.0f);
    } else if (!controlling && hovered && io.MouseWheel != 0) {
        camera_.move(io.MouseWheel * 8.0f, 0, 0, 1.0f / 60.0f, io.KeyShift);
    }
    if (focusRequested_) {  // F / menu: applied before the view is fixed for this frame
        focusRequested_ = false;
        focusOn(selected_);
    }
    frameView_ = currentSceneView();
    frameViewValid_ = true;
    lastViewProj_ = frameView_.viewProj();

    // --- drop models / prefabs from the content browser onto the ground, materials onto models
    if (!session_ && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* droppedInfo = assets_.find(dropped);
            const ImU32 yellow = IM_COL32(255, 210, 60, 255);
            if (droppedInfo && (droppedInfo->type == AssetType::Material || droppedInfo->type == AssetType::ShaderGraph)) {
                // the entity under the cursor gets a ring; dropping assigns the material to its Model
                const EntityId target = pick(ImGui::GetMousePos());
                Model* model = target != kInvalidEntity ? edit_.world().get<Model>(target) : nullptr;
                for (const DrawRef& ref : drawn_) {
                    if (!model || ref.entity != target) continue;
                    ImVec2 c;
                    if (overlayProject(Vec3{ref.instance.position[0], ref.instance.position[1], ref.instance.position[2]}, c))
                        draw->AddCircle(c, 16.0f, yellow, 24, 2.5f);
                }
                if (model && p->IsDelivery()) {
                    model->material = dropped;
                    edit_.markChanged();
                    selected_ = target;
                    inspectAsset_ = false;
                }
            } else {
                Vec3 at = groundPointUnder(ImGui::GetMousePos());
                ImVec2 c;
                if (overlayProject(at, c)) {
                    draw->AddCircle(c, 10.0f, yellow, 24, 2.0f);
                    draw->AddLine(ImVec2(c.x - 14, c.y), ImVec2(c.x + 14, c.y), IM_COL32(255, 210, 60, 200));
                    draw->AddLine(ImVec2(c.x, c.y - 14), ImVec2(c.x, c.y + 14), IM_COL32(255, 210, 60, 200));
                }
                if (p->IsDelivery()) placeAsset(dropped, at);
            }
        }
        ImGui::EndDragDropTarget();
    }

    // --- what modules draw in the scene (collider wireframes, ...)
    {
        SceneOverlay overlay;
        overlay.draw = draw;
        overlay.viewProj = lastViewProj_;
        overlay.origin = viewportOrigin_;
        overlay.size = viewportSize_;
        overlay.world = viewedWorld();
        overlay.selected = inspectAsset_ ? kInvalidEntity : selected_;
        overlay.playing = session_ != nullptr;
        forEachPackage("drawSceneOverlay", [&](EditorPackage& m) { m.drawSceneOverlay(overlay); });
    }

    // --- lights have no mesh: an icon to see and click them; the selected one shows its shape
    // (sun: direction, point: range, spot: cone, area: the emitting surface)
    lightIcons_.clear();
    if (World* world = viewedWorld()) {
        const ComponentRegistry& reg = world->registry();
        const ComponentId transformId = reg.idOf(kTransformName);
        const ComponentId modelId = reg.idOf(kModelName);
        const ComponentId sunId = reg.idOf(kDirectionalLightName);
        const ComponentId pointId = reg.idOf(kPointLightName);
        const ComponentId spotId = reg.idOf(kSpotLightName);
        const ComponentId areaId = reg.idOf(kAreaLightName);
        auto line3 = [&](Vec3 a, Vec3 b, ImU32 color, float thickness) {
            float ax, ay, bx, by;
            if (render::clipSegmentToScreen(lastViewProj_, a, b, ax, ay, bx, by))
                draw->AddLine(ImVec2(viewportOrigin_.x + ax * viewportSize_.x, viewportOrigin_.y + ay * viewportSize_.y),
                              ImVec2(viewportOrigin_.x + bx * viewportSize_.x, viewportOrigin_.y + by * viewportSize_.y), color, thickness);
        };
        // circle in the plane of axes u, v
        auto circle3 = [&](Vec3 center, Vec3 u, Vec3 v, float radius, ImU32 color) {
            constexpr int kSegments = 48;
            for (int i = 0; i < kSegments; ++i) {
                const float a0 = static_cast<float>(i) / kSegments * 6.2831853f, a1 = static_cast<float>(i + 1) / kSegments * 6.2831853f;
                line3(center + u * (std::cos(a0) * radius) + v * (std::sin(a0) * radius),
                      center + u * (std::cos(a1) * radius) + v * (std::sin(a1) * radius), color, 1.5f);
            }
        };
        auto lightColor = [](uint32_t c, int alpha) { return IM_COL32(c & 255, (c >> 8) & 255, (c >> 16) & 255, alpha); };
        if (transformId != kInvalidComponent) {
            for (EntityId e : world->entitiesWith(transformId)) {
                if (!render::isLightOnly(*world, e, modelId)) continue;
                Transform t = *static_cast<const Transform*>(world->get(transformId, e));
                if (ClientHost* viewer = session_ && interpolate_ ? playClient(viewedPlayWorld_) : nullptr) viewer->sampleTransform(e, t);
                ImVec2 c;
                if (!overlayProject(t.position, c)) continue;
                const bool selectedOne = e == selected_ && !inspectAsset_;
                const ImU32 color = selectedOne ? IM_COL32(255, 220, 90, 255) : IM_COL32(255, 220, 90, 170);
                const ImU32 shapeColor = selectedOne ? IM_COL32(255, 220, 90, 200) : IM_COL32(255, 220, 90, 70);
                float r[3][3];
                render::rotationMatrix(t.yaw, t.pitch, t.roll, r);
                const Vec3 right{r[0][0], r[1][0], r[2][0]}, up{r[0][1], r[1][1], r[2][1]}, forward{-r[0][2], -r[1][2], -r[2][2]};
                const auto* point = pointId != kInvalidComponent ? static_cast<const PointLight*>(world->get(pointId, e)) : nullptr;
                const auto* spot = spotId != kInvalidComponent ? static_cast<const SpotLight*>(world->get(spotId, e)) : nullptr;
                const auto* area = areaId != kInvalidComponent ? static_cast<const AreaLight*>(world->get(areaId, e)) : nullptr;
                if (sunId != kInvalidComponent && world->has(sunId, e)) {
                    draw->AddCircle(c, 7.0f, color, 16, 2.0f);
                    for (int i = 0; i < 8; ++i) {
                        float a = static_cast<float>(i) * 0.785398f;
                        ImVec2 d(std::cos(a), std::sin(a));
                        draw->AddLine(ImVec2(c.x + d.x * 10, c.y + d.y * 10), ImVec2(c.x + d.x * 14, c.y + d.y * 14), color, 1.5f);
                    }
                    const float length = 3.0f * std::max({t.scale.x, t.scale.y, t.scale.z, 1.0f});
                    line3(t.position, t.position + forward * length, color, 2.0f);
                } else if (point) {
                    draw->AddCircleFilled(c, 6.0f, lightColor(point->color, 255), 16);
                    draw->AddCircle(c, 8.5f, color, 16, 1.5f);
                    if (selectedOne) {  // range: three great circles
                        circle3(t.position, Vec3{1, 0, 0}, Vec3{0, 1, 0}, point->range, shapeColor);
                        circle3(t.position, Vec3{1, 0, 0}, Vec3{0, 0, 1}, point->range, shapeColor);
                        circle3(t.position, Vec3{0, 1, 0}, Vec3{0, 0, 1}, point->range, shapeColor);
                    }
                } else if (spot) {
                    draw->AddTriangleFilled(ImVec2(c.x, c.y - 8), ImVec2(c.x - 7, c.y + 6), ImVec2(c.x + 7, c.y + 6), lightColor(spot->color, 255));
                    draw->AddTriangle(ImVec2(c.x, c.y - 9), ImVec2(c.x - 8, c.y + 7), ImVec2(c.x + 8, c.y + 7), color, 1.5f);
                    // selected: the cone, the outer angle up to the range (inner angle fainter)
                    const float range = spot->range;
                    for (int pass = 0; pass < (selectedOne ? 2 : 0); ++pass) {
                        const float angle = std::clamp(pass == 0 ? spot->outerAngle : spot->innerAngle, 0.0f, 1.55f);
                        const float radius = std::tan(angle) * range;
                        const Vec3 end = t.position + forward * range;
                        const ImU32 col = pass == 0 ? shapeColor : (selectedOne ? IM_COL32(255, 220, 90, 90) : 0);
                        if (!col) continue;
                        circle3(end, right, up, radius, col);
                        if (pass == 0)
                            for (int i = 0; i < 4; ++i) {
                                const float a = static_cast<float>(i) * 1.5707963f;
                                line3(t.position, end + right * (std::cos(a) * radius) + up * (std::sin(a) * radius), col, 1.5f);
                            }
                    }
                } else if (area) {
                    draw->AddRectFilled(ImVec2(c.x - 6, c.y - 6), ImVec2(c.x + 6, c.y + 6), lightColor(area->color, 255), 2.0f);
                    draw->AddRect(ImVec2(c.x - 8, c.y - 8), ImVec2(c.x + 8, c.y + 8), color, 2.0f, 1.5f);
                    // the emitting surface (always: it is the light's size) + where it shines
                    const ImU32 col = selectedOne ? color : IM_COL32(255, 220, 90, 120);
                    if (area->shape == static_cast<uint32_t>(AreaShape::Disc)) {
                        circle3(t.position, right, up, area->width * 0.5f, col);
                    } else {
                        const Vec3 hw = right * (area->width * 0.5f), hh = up * (area->height * 0.5f);
                        const Vec3 p0 = t.position - hw - hh, p1 = t.position + hw - hh, p2 = t.position + hw + hh, p3 = t.position - hw + hh;
                        line3(p0, p1, col, 1.5f);
                        line3(p1, p2, col, 1.5f);
                        line3(p2, p3, col, 1.5f);
                        line3(p3, p0, col, 1.5f);
                    }
                    line3(t.position, t.position + forward * std::max(1.0f, std::min(area->range * 0.25f, 3.0f)), col, 1.5f);
                    if (area->twoSided) line3(t.position, t.position - forward * 1.0f, col, 1.0f);
                } else {  // ambient
                    draw->AddCircleFilled(c, 8.0f, IM_COL32(120, 150, 190, selectedOne ? 255 : 170), 16);
                    draw->AddCircle(c, 8.0f, color, 16, 1.5f);
                }
                lightIcons_.push_back({e, c});
            }
        }
    }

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
    viewportActive_ = hovered || ImGui::IsWindowFocused();
    if (controlling && hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        ImGui::SetWindowFocus();  // keyboard goes to the player from now on

    // --- picking
    if (!controlling && hovered && !overUi && !overGizmo && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        selected_ = pick(ImGui::GetMousePos());
        const ImVec2 mouse = ImGui::GetMousePos();
        for (const LightIcon& icon : lightIcons_)  // icons are on top of the scene
            if ((icon.screen.x - mouse.x) * (icon.screen.x - mouse.x) + (icon.screen.y - mouse.y) * (icon.screen.y - mouse.y) < 14.0f * 14.0f)
                selected_ = icon.entity;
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

// ============================================================================ rendering

render::SceneView EditorApp::currentSceneView() {
    render::SceneView view;
    const float aspect = viewportSize_.y > 0 ? viewportSize_.x / viewportSize_.y : 1.0f;
    if (controllingPlayer()) {  // looking through a player's eyes: the game's camera settings
        const RenderingSettings& r = project_.settings.get<RenderingSettings>();
        followCamera_.fovY = r.fieldOfView * 3.14159265f / 180.0f;
        view.view = followCamera_.view();
        view.projection = followCamera_.projection(aspect);
        view.cameraPosition = followCamera_.position();
        view.fovY = followCamera_.fovY;
        view.nearPlane = render::FollowCamera::kNear;
        view.farPlane = render::FollowCamera::kFar;
        for (int i = 0; i < 3; ++i) view.clearColor[i] = r.clearColor[i];
    } else {
        view.view = camera_.view();
        view.projection = camera_.projection(aspect);
        view.cameraPosition = camera_.position;
        view.fovY = camera_.fovY;
        view.nearPlane = camera_.zNear;
        view.farPlane = camera_.zFar;
    }
    view.gridExtent = std::max(400.0f, camera_.position.y * 8.0f);
    view.time = static_cast<float>(editorTime_);
    view.deltaTime = ImGui::GetIO().DeltaTime;
    if (const World* world = viewedWorld()) {
        const ClientHost* viewer = session_ && interpolate_ ? playClient(viewedPlayWorld_) : nullptr;
        render::collectLighting(*world, view.lighting, viewer);
    }
    return view;
}

void EditorApp::renderScene(VkCommandBuffer cmd, uint32_t frameIndex) {
    ME_PROFILE_SCOPE("Editor: scene view");
    scene_->setRenderPath(project_.settings.get<RenderingSettings>().renderPath);  // Project Settings > Rendering
    scene_->setMaxLights(project_.settings.get<RenderingSettings>().maxLights);
    scene_->setShadowSettings(project_.settings.get<RenderingSettings>().shadows);
    scene_->setFeatures(project_.settings.get<RenderingSettings>().features);  // Renderer Features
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
            if (!model && !marker && render::isLightOnly(*world, e, modelId)) continue;  // lights: icon overlay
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
                item.material = scene_->materialFor(model->material);
                item.castShadows = (model->flags & kModelNoShadowCasting) == 0;
                item.layers = model->layers;
                unpackColor(model->tint, in.color);
                render::applySkinPose(*world, e, item);  // play mode: the client's pose (package me.animation)
            } else if (marker) {  // spawners, player starts, ...: a small purple block
                item.castShadows = false;  // editor-only markers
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
            render::appendModelItems(*scene_, item, model, drawItems_);  // a part per material of the model
            drawn_.push_back({e, item.mesh, in, marker});
        }
    }

    // The view fixed by drawViewport() this frame (the overlays used the same one).
    render::SceneView view = frameViewValid_ ? frameView_ : currentSceneView();
    frameViewValid_ = false;
    lastViewProj_ = view.viewProj();
    // module previews (shader graph, materials) render into their own targets first
    forEachPackage("renderOffscreen", [&](EditorPackage& m) { m.renderOffscreen(cmd, frameIndex); });
    if (thumbnails_) thumbnails_->render(cmd, frameIndex);  // content browser pictures (a few per frame)
    scene_->render(cmd, frameIndex, view, drawItems_);
    const render::RenderStats& stats = scene_->stats();
    ME_PROFILE_COUNTER("Draw calls", stats.drawCalls);
    ME_PROFILE_COUNTER("Triangles", stats.triangles);
    ME_PROFILE_COUNTER("Instances", stats.instances);
    ME_PROFILE_COUNTER("Shadow draw calls", stats.shadowDrawCalls);
    ME_PROFILE_COUNTER("Shadow tiles rendered", stats.shadowViews);
    if (stats.gpuMs >= 0) ME_PROFILE_COUNTER("GPU ms", stats.gpuMs);
    if (stats.shadowGpuMs >= 0) ME_PROFILE_COUNTER("Shadow GPU ms", stats.shadowGpuMs);
}

}  // namespace me::editor

namespace me::editor {

// ============================================================================ play input

bool EditorApp::controllingPlayer() {
    return session_ && controlPlayer_ && freeCameraShots_ == 0 && viewedPlayWorld_ > 0 && playClient(viewedPlayWorld_) != nullptr;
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
