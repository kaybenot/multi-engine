// Scene view: rendering the edited/played world, camera, picking, gizmos, drag & drop placing.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include <imgui.h>
// clang-format off
#include <ImGuizmo.h>
// clang-format on

#include "EditScene.h"
#include "EditorHelpers.h"
#include "EditorSettings.h"
#include "PlayService.h"
#include "SceneEditing.h"
#include "ScenePalette.h"
#include "SceneService.h"
#include "SceneViewPanel.h"
#include "SelectionService.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/netcode/NetComponents.h"
#include "me/physics/PhysicsComponents.h"
#include "me/render/AppWindow.h"
#include "me/render/GameFrame.h"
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
    rotationMatrix(t.rotation, r);
    const float s[3] = {t.scale.x, t.scale.y, t.scale.z};
    render::Mat4 m = render::Mat4::identity();
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) m.m[col][row] = r[row][col] * s[col];
    m.m[3][0] = t.position.x;
    m.m[3][1] = t.position.y;
    m.m[3][2] = t.position.z;
    return m;
}

void decompose(const render::Mat4& m, Vec3& position, Quat& rotation, Vec3& scale) {
    position = {m.m[3][0], m.m[3][1], m.m[3][2]};
    float s[3], r[3][3];
    for (int col = 0; col < 3; ++col) {
        s[col] = std::sqrt(m.m[col][0] * m.m[col][0] + m.m[col][1] * m.m[col][1] + m.m[col][2] * m.m[col][2]);
        for (int row = 0; row < 3; ++row) r[row][col] = s[col] > 1e-8f ? m.m[col][row] / s[col] : 0.0f;
    }
    scale = {s[0], s[1], s[2]};
    rotation = quatFromMatrix(r);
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

}  // namespace

// ============================================================================ rays + picking

bool SceneViewPanel::viewportRay(ImVec2 mouse, Vec3& origin, Vec3& direction) const {
    if (size_.x <= 0 || size_.y <= 0) return false;
    float u = (mouse.x - origin_.x) / size_.x;
    float v = (mouse.y - origin_.y) / size_.y;
    origin = camera_.position;
    direction = camera_.rayDirection(u, v, size_.x / size_.y);
    return true;
}

Vec3 SceneViewPanel::groundPointUnder(ImVec2 mouse) const {
    Vec3 o, d;
    if (!viewportRay(mouse, o, d)) return {};
    Vec3 p = o + d * 20.0f;
    float hit = 0.0f;
    EntityId hitEntity = kInvalidEntity;
    if (packageRaycast(o, d, hit, hitEntity)) {
        p = o + d * hit;  // on what a package draws (a terrain)
    } else if (d.y < -1e-3f) {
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

Vec3 SceneViewPanel::placementPoint() const {
    return groundPointUnder(ImVec2(origin_.x + size_.x * 0.5f, origin_.y + size_.y * 0.5f));
}

void SceneViewPanel::drawnBounds(const DrawRef& ref, Vec3& min, Vec3& max) const {
    if (!ref.deformed) {
        context_.editor.renderer().meshBounds(ref.mesh, min, max);
        return;
    }
    // (cloth at rest is flat: thick enough to hit)
    const Vec3 thin{1e-3f, 1e-3f, 1e-3f};
    min = ref.boundsMin - thin;
    max = ref.boundsMax + thin;
}

EntityId SceneViewPanel::pick(ImVec2 mouse) const {
    PlayService& play = context_.play;
    EditScene& edit = context_.scenes.scene();
    Vec3 o, d;
    if (!viewportRay(mouse, o, d)) return kInvalidEntity;
    float best = std::numeric_limits<float>::max();
    EntityId hit = kInvalidEntity;
    for (const DrawRef& ref : drawn_) {
        if (!play.running() && edit.meta(ref.entity).locked) continue;  // locked in the Hierarchy
        const auto& in = ref.instance;
        Vec3 mn, mx;
        drawnBounds(ref, mn, mx);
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
    // what packages draw themselves (terrains): the nearest wins
    float t = 0.0f;
    EntityId entity = kInvalidEntity;
    if (packageRaycast(o, d, t, entity) && t < best && (play.running() || !edit.meta(entity).locked)) hit = entity;
    return hit;
}

EntityId SceneViewPanel::pickWithIcons(ImVec2 mouse) const {
    EntityId hit = pick(mouse);
    for (const SceneIcon& icon : icons_)
        if ((icon.screen.x - mouse.x) * (icon.screen.x - mouse.x) + (icon.screen.y - mouse.y) * (icon.screen.y - mouse.y) < 14.0f * 14.0f &&
            (context_.play.running() || !context_.scenes.scene().meta(icon.entity).locked))
            hit = icon.entity;
    return hit;
}

bool SceneViewPanel::packageRaycast(Vec3 origin, Vec3 direction, float& distance, EntityId& entity) const {
    World* world = context_.editor.viewedWorld();
    if (!world) return false;
    bool any = false;
    float best = 1e9f;
    context_.forEachPackage("raycastScene", [&](EditorPackage& m) {
        float t = 0.0f;
        EntityId e = kInvalidEntity;
        if (m.raycastScene(*world, origin, direction, t, e) && t >= 0.0f && t < best) {
            best = t;
            entity = e;
            any = true;
        }
    });
    if (any) distance = best;
    return any;
}

std::vector<EntityId> SceneViewPanel::entitiesInRect(ImVec2 lo, ImVec2 hi) const {
    std::vector<EntityId> out;
    auto inside = [&](ImVec2 p) { return p.x >= lo.x && p.x <= hi.x && p.y >= lo.y && p.y <= hi.y; };
    auto take = [&](EntityId e) {
        if (!context_.play.running() && context_.scenes.scene().meta(e).locked) return;
        if (std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    };
    // models and markers: the center of their bounds on screen; lights, cameras, empty entities: their icon
    for (const DrawRef& ref : drawn_) {
        Vec3 mn, mx;
        drawnBounds(ref, mn, mx);
        const auto& in = ref.instance;
        const Vec3 local{(mn.x + mx.x) * 0.5f * in.scale[0], (mn.y + mx.y) * 0.5f * in.scale[1], (mn.z + mx.z) * 0.5f * in.scale[2]};
        ImVec2 c;
        if (overlayProject(Vec3{in.position[0], in.position[1], in.position[2]} + me::rotate(quatFromYawPitchRoll(in.yaw, in.pitch, in.roll), local), c) && inside(c)) take(ref.entity);
    }
    for (const SceneIcon& icon : icons_)
        if (inside(icon.screen)) take(icon.entity);
    return out;
}

void SceneViewPanel::focusOn(EntityId e) {
    for (const DrawRef& ref : drawn_) {
        if (ref.entity != e) continue;
        Vec3 mn, mx;
        drawnBounds(ref, mn, mx);
        const auto& in = ref.instance;
        float size = std::max({(mx.x - mn.x) * in.scale[0], (mx.y - mn.y) * in.scale[1], (mx.z - mn.z) * in.scale[2], 1.0f});
        Vec3 center{in.position[0], in.position[1] + (mn.y + mx.y) * 0.5f * in.scale[1], in.position[2]};
        camera_.focus(center, std::clamp(size * 2.5f, 4.0f, 400.0f));
        return;
    }
    // no mesh (an icon): its position
    if (World* world = context_.editor.viewedWorld(); world && world->alive(e))
        if (const Transform* t = world->get<Transform>(e)) camera_.focus(t->position, 6.0f);
}

void SceneViewPanel::drawEntityIcons(World& world, ImDrawList* draw) {
    PlayService& play = context_.play;
    if (!context_.settings.showEntityIcons) return;
    const ComponentRegistry& reg = world.registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId modelId = reg.idOf(kModelName);
    const ComponentId serverOnlyId = reg.idOf(kServerOnlyName);
    // drawn by its package and clickable through EditorPackage::raycastScene: no icon needed
    const ComponentId terrainId = reg.idOf("MultiEngine.Terrain");
    const ComponentId audioId = reg.idOf("MultiEngine.AudioEmitter");
    if (transformId == kInvalidComponent) return;
    ClientHost* viewer = play.running() && play.interpolate() ? play.viewedClient() : nullptr;
    const float size = ImGui::GetFontSize() * 0.95f;
    for (EntityId e : world.entitiesWith(transformId)) {
        if (const auto* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr; model && model->mesh != 0) continue;
        if (serverOnlyId != kInvalidComponent && world.has(serverOnlyId, e)) continue;  // the purple marker block
        if (terrainId != kInvalidComponent && world.has(terrainId, e)) continue;
        if (render::isLightOnly(world, e, modelId) || render::isCameraOnly(world, e, modelId)) continue;  // their own icons
        if (!play.running() && !showHiddenEntities_ && context_.scenes.scene().meta(e).hidden) continue;
        Transform t = *static_cast<const Transform*>(world.get(transformId, e));
        if (viewer) viewer->sampleTransform(e, t);
        ImVec2 c;
        if (!overlayProject(t.position, c)) continue;
        // what kind of thing it is: a sound, the game's own data (C#), anything else
        ui::Icon icon = ui::Icon::Entity;
        if (audioId != kInvalidComponent && world.has(audioId, e)) icon = ui::Icon::Audio;
        else if (const std::vector<ComponentId>* components = world.componentsOf(e))
            for (ComponentId id : *components)
                if (componentIcon(reg.get(id).name) == ui::Icon::Script) {
                    icon = ui::Icon::Script;
                    break;
                }
        const bool selectedOne = context_.selection.isPrimary(e);
        const ImU32 color = selectedOne ? ui::accentColor() : ui::color(ui::Role::PictureText, 0.85f);
        draw->AddCircleFilled(c, size * 0.75f, ui::color(ui::Role::PictureShade, selectedOne ? 0.9f : 0.67f), 20);
        draw->AddCircle(c, size * 0.75f, color, 20, selectedOne ? 2.0f : 1.0f);
        ui::drawIcon(draw, icon, c, size * 0.8f, color);
        icons_.push_back({e, c});
    }
}

bool SceneViewPanel::overlayProject(Vec3 p, ImVec2& out) const {
    float sx, sy, depth;
    if (!render::projectToScreen(lastViewProj_, p, sx, sy, depth) || sx < -0.1f || sx > 1.1f || sy < -0.1f || sy > 1.1f) return false;
    out = ImVec2(origin_.x + sx * size_.x, origin_.y + sy * size_.y);
    return true;
}

// ============================================================================ gizmo + toolbar

bool SceneViewPanel::drawGizmo() {
    SelectionService& selection = context_.selection;
    // Play mode: the world in the Scene view (changes are live and gone after Stop, like any play mode change).
    World* world = context_.editor.viewedWorld();
    if (!world || !selection.hasEntity() || !world->alive(selection.primary())) return false;
    Transform* t = world->get<Transform>(selection.primary());
    if (!t) return false;

    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(origin_.x, origin_.y, size_.x, size_.y);
    const float aspect = size_.y > 0 ? size_.x / size_.y : 1.0f;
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
        Quat rotation;
        decompose(model, position, rotation, scale);
        // Only take what this operation changes (avoids float noise in the other values).
        if (op == ImGuizmo::TRANSLATE) t->position = position;
        if (op == ImGuizmo::ROTATE) t->rotation = rotation;
        if (op == ImGuizmo::SCALE) t->scale = scale;
        // an attached entity: the gizmo moves its place on the parent (updateAttachments would undo it)
        if (Attachment* a = world->get<Attachment>(selection.primary()); a && a->parent != selection.primary() && world->alive(a->parent))
            if (const Transform* pt = world->get<Transform>(a->parent)) attachKeepingPlace(*a, *pt, *t);
        if (!context_.play.running()) context_.scenes.scene().markChanged(
            op == ImGuizmo::TRANSLATE ? tr("Move") : op == ImGuizmo::ROTATE ? tr("Rotate") : tr("Scale"));
    }
    return ImGuizmo::IsOver() || ImGuizmo::IsUsing();
}

// The editor's tools in the Scene view's palette (ScenePalette.cpp): the transform gizmo's three operations. The one
// used last is the palette's default (Esc / Q go back to it).
void SceneViewPanel::registerTransformTools() {
    struct Op {
        const char* id;
        const char* label;
        const char* tip;
        const char* key;
        ImGuiKey imguiKey;
        ui::Icon icon;
    };
    static const Op kOps[] = {
        {"editor.move", TR_NOOP("Move"), TR_NOOP("Select entities and move them with the gizmo"), "W", ImGuiKey_W, ui::Icon::Move},
        {"editor.rotate", TR_NOOP("Rotate"), TR_NOOP("Select entities and rotate them with the gizmo"), "E", ImGuiKey_E, ui::Icon::Rotate},
        {"editor.scale", TR_NOOP("Scale"), TR_NOOP("Select entities and scale them with the gizmo"), "R", ImGuiKey_R, ui::Icon::Scale},
    };
    palette_.setOwner("editor");
    for (int i = 0; i < 3; ++i) {
        const Op& op = kOps[i];
        PaletteTool t;
        t.id = op.id;
        t.group = "Transform";
        t.label = op.label;
        t.tooltip = op.tip;
        t.shortcut = op.key;
        t.key = op.imguiKey;
        t.icon = op.icon;
        t.activate = [this, i, id = std::string(op.id)] {
            gizmoOperation_ = i;
            palette_.setDefault(id);
        };
        palette_.add(std::move(t));
    }
    palette_.setDefault(kOps[0].id);
    palette_.activateDefault();
}

void SceneViewPanel::drawToolbar() {
    PlayService& play = context_.play;
    if (!ui::beginToolbar("##sceneToolbar")) return;
    using ui::Icon;
    if (ui::toolbarToggle("space", gizmoLocal_ ? Icon::Local : Icon::World, gizmoLocal_ ? tr("Local") : tr("World"), false,
                          tr("Move and rotate along the world's axes or the entity's own axes")))
        gizmoLocal_ = !gizmoLocal_;
    if (ui::toolbarToggle("snap", Icon::Snap, nullptr, snap_, tr("Snap to steps (hold Ctrl while dragging to invert)"))) snap_ = !snap_;
    if (ui::toolbarDropdown("snapSteps", Icon::None, nullptr, tr("Snap steps"))) ImGui::OpenPopup("snapSteps");
    if (ImGui::BeginPopup("snapSteps")) {
        if (ui::beginProperties("##snap")) {
            ui::propertyRow(tr("Move"));
            ui::dragFloat("##move", &snapMove_, 0.05f, 0.0001f, 100000.0f, "%.3f");
            ui::propertyRow(tr("Rotate"));
            ui::dragFloat("##rotate", &snapAngle_, 0.5f, 0.01f, 360.0f, "%.2f°");
            ui::propertyRow(tr("Scale"));
            ui::dragFloat("##scale", &snapScale_, 0.01f, 0.0001f, 1000.0f, "%.3f");
            ui::endProperties();
        }
        ImGui::EndPopup();
    }
    ui::toolbarSeparator();
    // Gizmos: what is drawn on top of the scene (core + packages)
    if (ui::toolbarDropdown("gizmos", Icon::Eye, tr("Gizmos"), tr("What is drawn over the scene"))) ImGui::OpenPopup("gizmos");
    if (ImGui::BeginPopup("gizmos")) {
        if (ImGui::MenuItem(tr("Show server-only markers"), nullptr, &context_.settings.showServerMarkers)) context_.editor.saveEditorSettings();
        if (ImGui::MenuItem(tr("Show entity icons"), nullptr, &context_.settings.showEntityIcons)) context_.editor.saveEditorSettings();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Entities that nothing renders (no Model: sounds, effects, volumes, empty entities) are an icon in the Scene view, clickable like lights."));
        ImGui::MenuItem(tr("Show hidden entities"), nullptr, &showHiddenEntities_);
        context_.forEachPackage("drawMenu", [](EditorPackage& m) { m.drawMenu(Menu::Gizmos); });
        ImGui::EndPopup();
    }
    // Draw mode: debug views of the renderer (the Scene view only; the Game view always draws normally)
    if (ui::toolbarDropdown("drawMode", Icon::Light, nullptr, tr("Draw mode: debug views of shadows and lighting"))) ImGui::OpenPopup("drawMode");
    if (ImGui::BeginPopup("drawMode")) {
        using V = render::SceneRenderer::ShadowDebugView;
        static const std::pair<V, const char*> kModes[] = {
            {V::None, "Shaded"},
            {V::Cascades, "Shadow cascades"},
            {V::TexelDensity, "Shadow texel density"},
            {V::Updates, "Shadow updates this frame"},
            {V::ContactShadows, "Contact shadows"},
            {V::LightSources, "Light sources"},
            {V::SsgiLight, "Screen-space GI: indirect light"},
            {V::SsgiAccumulated, "Screen-space GI: accumulated, unfiltered"},
            {V::SsgiRaw, "Screen-space GI: raw trace"},
            {V::SsgiVisibility, "Screen-space GI: visibility (AO)"},
            {V::SsgiHistory, "Screen-space GI: history length"},
        };
        for (const auto& [mode, label] : kModes)
            if (ImGui::MenuItem(tr(label), nullptr, shadowDebug_ == mode)) shadowDebug_ = mode;
        ImGui::EndPopup();
    }
    if (ui::toolbarDropdown("camera", Icon::Camera, nullptr, tr("Scene camera"))) ImGui::OpenPopup("sceneCamera");
    if (ImGui::BeginPopup("sceneCamera")) {
        if (ui::beginProperties("##camera")) {
            ui::propertyRow(tr("Speed"), tr("Metres per second while flying (mouse wheel while holding the right button)."));
            ui::dragFloat("##speed", &camera_.speed, 0.2f, 0.01f, 100000.0f, "%.2f");
            float fov = camera_.fovY * 57.29578f;
            ui::propertyRow(tr("Field of view"));
            if (ui::sliderFloat("##fov", &fov, 20.0f, 120.0f, "%.0f°", 5.0f, 170.0f)) camera_.fovY = fov / 57.29578f;
            ui::propertyRow(tr("Far clip"));
            ui::dragFloat("##far", &camera_.zFar, 10.0f, 10.0f, 1000000.0f, "%.0f");
            ui::endProperties();
        }
        if (ImGui::MenuItem(tr("Frame selected"), "F", false, context_.selection.primary() != kInvalidEntity)) context_.editing.requestFocus();
        if (ImGui::MenuItem(tr("Reset camera"))) {
            const float speed = camera_.speed;
            camera_ = EditorCamera{};
            camera_.speed = speed;
        }
        ImGui::EndPopup();
    }
    // packages (the modeler's modes, ...)
    context_.forEachPackage("drawSceneToolbar", [](EditorPackage& m) { m.drawSceneToolbar(); });
    // C# [ToolbarItem("Scene")] methods
    context_.toolbarItems("Scene");
    // right side: which world this is (play mode: a server instance or a client, chosen here or in the Hierarchy)
    const std::string info = play.running() ? trf("{}  |  {} objects", play.viewedName(), drawn_.size())
                                      : trf("{}  |  {} objects", context_.scenes.displayName(), drawn_.size());
    const bool clientWorld = play.running() && play.viewed() > 0;
    const float infoW = ImGui::CalcTextSize(info.c_str()).x + (clientWorld ? ImGui::CalcTextSize(tr("Interpolation")).x + ImGui::GetFrameHeight() * 2 : 0.0f) +
                        (play.running() ? ImGui::GetFrameHeight() * 2 : 0.0f);
    ui::toolbarAlignRight(infoW + ImGui::GetStyle().ItemSpacing.x * 2);
    if (clientWorld) {
        if (ui::toolbarToggle("interp", Icon::Client, tr("Interpolation"), play.interpolate(),
                              tr("Show the client's smoothed positions (what its player sees) instead of the last received ones.")))
            play.setInterpolate(!play.interpolate());
    }
    if (play.running()) {
        if (ui::toolbarDropdown("sceneWorld", play.viewsServer() ? Icon::Server : Icon::Client, info.c_str(),
                                tr("Which world the Scene view, the Hierarchy and the Inspector show")))
            ImGui::OpenPopup("sceneWorld");
        if (ImGui::BeginPopup("sceneWorld")) {
            host_.playWorldItems();
            ImGui::EndPopup();
        }
    } else {
        ui::toolbarText(info.c_str());
    }
    ui::endToolbar();
}

// ============================================================================ viewport panel

void SceneViewPanel::draw() {
    SelectionService& selection = context_.selection;
    PlayService& play = context_.play;
    EditScene& edit = context_.scenes.scene();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    bool open = ImGui::Begin(windowTitle("Scene", "Viewport").c_str());
    ImGui::PopStyleVar();
    undoService().bindShared("scene");
    visible_ = false;
    if (!open) {  // a hidden tab (e.g. the Game view in front): not rendered
        active_ = false;
        ImGui::End();
        return;
    }
    drawToolbar();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
    ImVec2 avail = ImGui::GetContentRegionAvail();
    requestedSize_ = ImVec2(std::max(avail.x, 16.0f), std::max(avail.y, 16.0f));
    origin_ = ImGui::GetCursorScreenPos();
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(static_cast<uint64_t>(texture_))), size_);
    const bool hovered = ImGui::IsItemHovered();
    ImGuiIO& io = ImGui::GetIO();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    dockId_ = ImGui::GetWindowDockID();
    visible_ = true;

    // --- camera first: everything drawn on top of the scene below (gizmo, collider outlines,
    // labels) must use the same camera as the scene image rendered at the end of this frame,
    // otherwise the overlays trail one frame behind while the camera moves.
    // Hold RMB to fly. The Scene view always has the editor's camera, in play mode too (the
    // player's view is the Game view).
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) flying_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) flying_ = false;
    if (flying_) {
        ImGui::SetWindowFocus();
        camera_.rotate(io.MouseDelta.x, io.MouseDelta.y);
        float f = (ImGui::IsKeyDown(ImGuiKey_W) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_S) ? 1.0f : 0.0f);
        float r = (ImGui::IsKeyDown(ImGuiKey_D) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_A) ? 1.0f : 0.0f);
        float u = (ImGui::IsKeyDown(ImGuiKey_E) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(ImGuiKey_Q) ? 1.0f : 0.0f);
        camera_.move(f, r, u, io.DeltaTime, io.KeyShift);
        if (io.MouseWheel != 0) camera_.speed = std::clamp(camera_.speed * (io.MouseWheel > 0 ? 1.2f : 1.0f / 1.2f), 0.01f, 100000.0f);
    } else if (hovered && io.MouseWheel != 0) {
        camera_.move(io.MouseWheel * 8.0f, 0, 0, 1.0f / 60.0f, io.KeyShift);
    }
    if (context_.editing.takeFocusRequest()) {  // F / menu: applied before the view is fixed for this frame
        focusOn(selection.primary());
    }
    frameView_ = currentView();
    frameViewValid_ = true;
    lastViewProj_ = frameView_.viewProj();

    // --- drop models / prefabs from the content browser onto the ground, materials onto models
    if (!play.running() && ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET", ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* droppedInfo = context_.editor.assets().find(dropped);
            const ImU32 yellow = ui::overlayColor(ui::Hue::Amber);
            if (droppedInfo && (droppedInfo->type == AssetType::Material || droppedInfo->type == AssetType::ShaderGraph)) {
                // the entity under the cursor gets a ring; dropping assigns the material to its Model
                const EntityId target = pick(ImGui::GetMousePos());
                Model* model = target != kInvalidEntity ? edit.world().get<Model>(target) : nullptr;
                for (const DrawRef& ref : drawn_) {
                    if (!model || ref.entity != target) continue;
                    ImVec2 c;
                    if (overlayProject(Vec3{ref.instance.position[0], ref.instance.position[1], ref.instance.position[2]}, c))
                        draw->AddCircle(c, 16.0f, yellow, 24, 2.5f);
                }
                if (model && p->IsDelivery()) {
                    model->material = dropped;
                    edit.markChanged();
                    selection.select(target);
                }
            } else {
                Vec3 at = groundPointUnder(ImGui::GetMousePos());
                ImVec2 c;
                if (overlayProject(at, c)) {
                    draw->AddCircle(c, 10.0f, yellow, 24, 2.0f);
                    draw->AddLine(ImVec2(c.x - 14, c.y), ImVec2(c.x + 14, c.y), ui::overlayColor(ui::Hue::Amber, 0.78f));
                    draw->AddLine(ImVec2(c.x, c.y - 14), ImVec2(c.x, c.y + 14), ui::overlayColor(ui::Hue::Amber, 0.78f));
                }
                if (p->IsDelivery()) host_.placeAsset(dropped, at);
            }
        }
        ImGui::EndDragDropTarget();
    }

    // --- what modules draw in the scene (collider wireframes, ...)
    {
        if (shadowDebug_ == render::SceneRenderer::ShadowDebugView::LightSources) {
            // what the view's colors mean (surfacelight.slang has the same ones)
            const std::pair<ImU32, const char*> legend[] = {{ui::overlayColor(ui::Hue::Blue), tr("Sky / Ambient Light")},
                                                            {ui::overlayColor(ui::Hue::Green), tr("The object's own light")},
                                                            {ui::overlayColor(ui::Hue::Yellow), tr("Lightmap")},
                                                            {ui::overlayColor(ui::Hue::Violet), tr("Light probes")},
                                                            {ui::overlayColor(ui::Hue::Orange), tr("Striped: waits for a bake")}};
            const float line = ImGui::GetTextLineHeightWithSpacing(), pad = line * 0.4f;
            float width = 0.0f;
            for (const auto& [color, text] : legend) width = std::max(width, ImGui::CalcTextSize(text).x);
            const ImVec2 at(origin_.x + size_.x - width - line - pad * 5, origin_.y + size_.y - line * static_cast<float>(std::size(legend)) - pad * 3);
            draw->AddRectFilled(at, ImVec2(at.x + width + line + pad * 3, at.y + line * static_cast<float>(std::size(legend)) + pad), ui::color(ui::Role::PictureShade, 0.67f), ui::rounding(ui::Shape::Popup));
            for (size_t i = 0; i < std::size(legend); ++i) {
                const ImVec2 p(at.x + pad, at.y + pad * 0.5f + line * static_cast<float>(i));
                draw->AddRectFilled(ImVec2(p.x, p.y + line * 0.15f), ImVec2(p.x + line * 0.7f, p.y + line * 0.85f), legend[i].first);
                draw->AddText(ImVec2(p.x + line, p.y), ui::color(ui::Role::PictureText), legend[i].second);
            }
        }
        SceneOverlay overlay;
        overlay.draw = draw;
        overlay.viewProj = lastViewProj_;
        overlay.origin = origin_;
        overlay.size = size_;
        overlay.world = context_.editor.viewedWorld();
        overlay.selected = selection.entity();
        overlay.playing = play.running();
        context_.forEachPackage("drawSceneOverlay", [&](EditorPackage& m) { m.drawSceneOverlay(overlay); });
    }

    // --- lights have no mesh: an icon to see and click them; the selected one shows its shape
    // (sun: direction, point: range, spot: cone, area: the emitting surface)
    icons_.clear();
    if (World* world = context_.editor.viewedWorld()) {
        const ComponentRegistry& reg = world->registry();
        const ComponentId transformId = reg.idOf(kTransformName);
        const ComponentId modelId = reg.idOf(kModelName);
        const ComponentId sunId = reg.idOf(kDirectionalLightName);
        const ComponentId pointId = reg.idOf(kPointLightName);
        const ComponentId spotId = reg.idOf(kSpotLightName);
        const ComponentId areaId = reg.idOf(kAreaLightName);
        const ComponentId cameraId = reg.idOf(kCameraName);
        auto line3 = [&](Vec3 a, Vec3 b, ImU32 color, float thickness) {
            float ax, ay, bx, by;
            if (render::clipSegmentToScreen(lastViewProj_, a, b, ax, ay, bx, by))
                draw->AddLine(ImVec2(origin_.x + ax * size_.x, origin_.y + ay * size_.y),
                              ImVec2(origin_.x + bx * size_.x, origin_.y + by * size_.y), color, thickness);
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
        // the light's own color (RGBA packed as ImGui does), with another alpha
        auto lightColor = [](uint32_t c, uint32_t alpha) { return ImU32{(c & 0x00ffffffu) | (alpha << 24)}; };
        if (transformId != kInvalidComponent) {
            for (EntityId e : world->entitiesWith(transformId)) {
                const bool isCamera = render::isCameraOnly(*world, e, modelId);
                if (!isCamera && !render::isLightOnly(*world, e, modelId)) continue;
                if (!play.running() && !showHiddenEntities_ && edit.meta(e).hidden) continue;
                Transform t = *static_cast<const Transform*>(world->get(transformId, e));
                if (ClientHost* viewer = play.running() && play.interpolate() ? play.viewedClient() : nullptr) viewer->sampleTransform(e, t);
                ImVec2 c;
                if (!overlayProject(t.position, c)) continue;
                const bool selectedOne = selection.isPrimary(e);
                if (isCamera) {  // a small camera; the selected one shows what it sees (its frustum, up to a few meters)
                    const ImU32 color = selectedOne ? ui::overlayColor(ui::Hue::Sky) : ui::overlayColor(ui::Hue::Sky, 0.67f);
                    draw->AddRectFilled(ImVec2(c.x - 8, c.y - 5), ImVec2(c.x + 4, c.y + 5), color, ui::rounding(ui::Shape::Frame));
                    draw->AddTriangleFilled(ImVec2(c.x + 4, c.y), ImVec2(c.x + 10, c.y - 5), ImVec2(c.x + 10, c.y + 5), color);
                    const auto* cam = cameraId != kInvalidComponent ? static_cast<const Camera*>(world->get(cameraId, e)) : nullptr;
                    if (selectedOne && cam) {
                        float r[3][3];
                        render::rotationMatrix(t.rotation, r);
                        const Vec3 right{r[0][0], r[1][0], r[2][0]}, up{r[0][1], r[1][1], r[2][1]}, forward{-r[0][2], -r[1][2], -r[2][2]};
                        const float aspect = host_.gameAspect();
                        const bool ortho = cam->projection == static_cast<uint32_t>(CameraProjection::Orthographic);
                        const float tanHalf = std::tan(std::clamp(cam->fieldOfView, 1.0f, 179.0f) * 3.14159265f / 360.0f);
                        auto rect = [&](float d, Vec3 out[4]) {
                            const float h = ortho ? cam->orthographicSize : tanHalf * d, w = h * aspect;
                            const Vec3 center = t.position + forward * d;
                            out[0] = center - right * w - up * h;
                            out[1] = center + right * w - up * h;
                            out[2] = center + right * w + up * h;
                            out[3] = center - right * w + up * h;
                        };
                        Vec3 nearRect[4], farRect[4];
                        const float nearD = std::max(cam->nearClip, 0.01f);
                        rect(nearD, nearRect);
                        rect(std::clamp(cam->farClip, nearD + 0.01f, nearD + 4.0f), farRect);
                        const ImU32 lineColor = ui::overlayColor(ui::Hue::Sky, 0.78f);
                        for (int i = 0; i < 4; ++i) {
                            line3(nearRect[i], nearRect[(i + 1) % 4], lineColor, 1.5f);
                            line3(farRect[i], farRect[(i + 1) % 4], lineColor, 1.5f);
                            line3(ortho ? nearRect[i] : static_cast<Vec3>(t.position), farRect[i], lineColor, 1.0f);
                        }
                    }
                    icons_.push_back({e, c});
                    continue;
                }
                const ImU32 color = selectedOne ? ui::overlayColor(ui::Hue::Yellow) : ui::overlayColor(ui::Hue::Yellow, 0.67f);
                const ImU32 shapeColor = selectedOne ? ui::overlayColor(ui::Hue::Yellow, 0.78f) : ui::overlayColor(ui::Hue::Yellow, 0.27f);
                float r[3][3];
                render::rotationMatrix(t.rotation, r);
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
                        const ImU32 col = pass == 0 ? shapeColor : (selectedOne ? ui::overlayColor(ui::Hue::Yellow, 0.35f) : 0);
                        if (!col) continue;
                        circle3(end, right, up, radius, col);
                        if (pass == 0)
                            for (int i = 0; i < 4; ++i) {
                                const float a = static_cast<float>(i) * 1.5707963f;
                                line3(t.position, end + right * (std::cos(a) * radius) + up * (std::sin(a) * radius), col, 1.5f);
                            }
                    }
                } else if (area) {
                    draw->AddRectFilled(ImVec2(c.x - 6, c.y - 6), ImVec2(c.x + 6, c.y + 6), lightColor(area->color, 255), ui::rounding(ui::Shape::Frame));
                    draw->AddRect(ImVec2(c.x - 8, c.y - 8), ImVec2(c.x + 8, c.y + 8), color, ui::rounding(ui::Shape::Frame), 1.5f);
                    // the emitting surface (always: it is the light's size) + where it shines
                    const ImU32 col = selectedOne ? color : ui::overlayColor(ui::Hue::Yellow, 0.47f);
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
                    draw->AddCircleFilled(c, 8.0f, ui::overlayColor(ui::Hue::Steel, selectedOne ? 1.0f : 0.67f), 16);
                    draw->AddCircle(c, 8.0f, color, 16, 1.5f);
                }
                icons_.push_back({e, c});
            }
        }
        drawEntityIcons(*world, draw);
    }

    // --- labels of server-only markers (spawners, start points, ...)
    if (!play.running() && context_.settings.showServerMarkers) {
        const ComponentId nameId = edit.registry().idOf(kNameName);
        for (const DrawRef& ref : drawn_) {
            if (!ref.marker) continue;
            Vec3 top{ref.instance.position[0], ref.instance.position[1] + ref.instance.scale[1] * 1.2f, ref.instance.position[2]};
            float sx, sy, depth;
            if (!render::projectToScreen(lastViewProj_, top, sx, sy, depth) || sx < 0 || sx > 1 || sy < 0 || sy > 1) continue;
            const auto* n = nameId != kInvalidComponent ? static_cast<const Name*>(edit.world().get(nameId, ref.entity)) : nullptr;
            const char* text = n && n->text[0] ? n->text : "ServerOnly";
            ImVec2 size = ImGui::CalcTextSize(text);
            ImVec2 pos(origin_.x + sx * size_.x - size.x * 0.5f, origin_.y + sy * size_.y - size.y);
            draw->AddRectFilled(ImVec2(pos.x - 4, pos.y - 1), ImVec2(pos.x + size.x + 4, pos.y + size.y + 1), ui::color(ui::Role::PictureShade, 0.67f), ui::rounding(ui::Shape::Pill, size.y + 2));
            draw->AddText(pos, ui::overlayColor(ui::Hue::Violet), text);
        }
    }

    // --- the tool palette (left side) and the active tool's options (top right): over the scene image
    palette_.update();
    const float paletteWidth = palette_.draw(origin_, size_);

    // --- the active palette tool, then every package's handles (modeling, painting): may take the mouse and keys
    SceneToolInput tool;
    {
        const float aspect = size_.y > 0 ? size_.x / size_.y : 1.0f;
        tool.draw = draw;
        tool.view = camera_.view();
        tool.projection = camera_.projection(aspect);
        tool.viewProj = lastViewProj_;
        tool.projectionGL = camera_.projectionGL(aspect);
        tool.origin = origin_;
        tool.size = size_;
        tool.cameraPosition = camera_.position;
        tool.cameraForward = camera_.forward();
        tool.world = context_.editor.viewedWorld();
        tool.selected = selection.entity();
        tool.playing = play.running();
        tool.hovered = hovered && !flying_;
        tool.flying = flying_;
        tool.focused = ImGui::IsWindowFocused();
        tool.mouse = ImGui::GetMousePos();
        viewportRay(tool.mouse, tool.rayOrigin, tool.rayDirection);
        tool.raycastPackages = [this](Vec3 origin, Vec3 direction, float& distance) {
            EntityId hit = kInvalidEntity;
            return packageRaycast(origin, direction, distance, hit);
        };
        tool.gizmoOperation = gizmoOperation_;
        tool.gizmoLocal = gizmoLocal_;
        tool.snap = snap_;
        tool.snapMove = snapMove_;
        tool.snapAngle = snapAngle_;
        tool.snapScale = snapScale_;
        tool.paletteWidth = paletteWidth;
        tool.optionsWidth = palette_.optionsWidth();
        palette_.runScene(tool);
        context_.forEachPackage("sceneTool", [&](EditorPackage& m) { m.sceneTool(tool); });
    }

    // --- gizmo (only with a transform tool: other tools own the mouse), then the toolbar on top of it
    const bool overGizmo = tool.captureMouse || tool.hideGizmo || !palette_.editorToolActive() ? false : drawGizmo();
    if (ImGuizmo::IsUsing() && !gizmoWasUsing_) selection.showEntities();
    gizmoWasUsing_ = ImGuizmo::IsUsing();
    const bool overUi = ImGui::IsAnyItemHovered();
    active_ = hovered || ImGui::IsWindowFocused();

    // --- picking (play mode too: the entities of the world in the view): a click selects what is under the
    // mouse (icons are on top of the scene), a drag from empty space selects everything in the rectangle
    const ImVec2 mouse = ImGui::GetMousePos();
    if (hovered && !overUi && !overGizmo && !tool.captureMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        boxSelecting_ = true;
        boxStart_ = mouse;
        ImGui::SetWindowFocus();
    }
    if (boxSelecting_ && (tool.captureMouse || ImGuizmo::IsUsing())) boxSelecting_ = false;
    if (boxSelecting_) {
        const bool dragged = std::abs(mouse.x - boxStart_.x) > 4.0f || std::abs(mouse.y - boxStart_.y) > 4.0f;
        const ImVec2 lo(std::min(boxStart_.x, mouse.x), std::min(boxStart_.y, mouse.y)), hi(std::max(boxStart_.x, mouse.x), std::max(boxStart_.y, mouse.y));
        if (dragged) {
            draw->AddRectFilled(lo, hi, ui::accentColor(0.15f));
            draw->AddRect(lo, hi, ui::accentColor(0.8f));
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            boxSelecting_ = false;
            const bool add = io.KeyCtrl || io.KeyShift;
            if (!dragged) {
                const EntityId hit = pickWithIcons(mouse);
                if (play.running()) {
                    selection.select(hit);
                } else {
                    context_.editing.click(hit, add, false);  // Ctrl/Shift+click: add to the selection
                }
            } else {
                std::vector<EntityId> inside = entitiesInRect(lo, hi);
                if (play.running()) {
                    selection.select(inside.empty() ? kInvalidEntity : inside.back());
                } else {
                    context_.editing.syncSelection();
                    std::vector<EntityId> chosen = add ? selection.list() : std::vector<EntityId>{};
                    for (EntityId e : inside)
                        if (std::find(chosen.begin(), chosen.end(), e) == chosen.end()) chosen.push_back(e);
                    context_.editor.selectEntities(chosen);
                }
            }
        }
    }

    // --- keys (view hovered or focused): the palette's (tool keys, Esc / Q: the default tool), then the view's
    if (active_ && !flying_ && !io.WantTextInput) palette_.keys(tool);
    if (active_ && !flying_ && !io.WantTextInput && !tool.captureKeyboard) {
        if (ImGui::IsKeyPressed(ImGuiKey_F)) context_.editing.requestFocus();
        if (!play.running() && selection.hasEntity()) {
            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) context_.editing.deleteSelection();
            else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) context_.editing.duplicateSelection();
        }
    }
    ImGui::End();
}

// ============================================================================ rendering

render::SceneView SceneViewPanel::currentView() const {
    PlayService& play = context_.play;
    render::SceneView view;
    const float aspect = size_.y > 0 ? size_.x / size_.y : 1.0f;
    view.view = camera_.view();
    view.projection = camera_.projection(aspect);
    view.cameraPosition = camera_.position;
    view.fovY = camera_.fovY;
    view.nearPlane = camera_.zNear;
    view.farPlane = camera_.zFar;
    view.gridExtent = std::max(400.0f, camera_.position.y * 8.0f);
    view.time = static_cast<float>(context_.time());
    view.deltaTime = ImGui::GetIO().DeltaTime;
    if (const World* world = context_.editor.viewedWorld()) {
        const ClientHost* viewer = play.running() && play.interpolate() ? play.viewedClient() : nullptr;
        render::collectLighting(*world, view.lighting, viewer);
        render::collectEnvironment(*world, kInvalidEntity, view.cameraPosition, context_.editor.projectSettings().get<RenderingSettings>().defaultVolumeProfile,
                                   view.environment, viewer);
    }
    return view;
}

void SceneViewPanel::collect() {
    render::SceneRenderer& renderer = context_.editor.renderer();
    SelectionService& selection = context_.selection;
    PlayService& play = context_.play;
    drawItems_.clear();
    drawn_.clear();

    if (World* world = context_.editor.viewedWorld()) {
        const ComponentRegistry& reg = world->registry();
        const ComponentId transformId = reg.idOf(kTransformName);
        const ComponentId modelId = reg.idOf(kModelName);
        const ComponentId serverOnlyId = reg.idOf(kServerOnlyName);
        ClientHost* viewer = play.running() ? play.viewedClient() : nullptr;
        const bool selectionVisible = !selection.showsFile();

        BlendShapeWeights::instance().prune(*world);
        for (EntityId e : world->entitiesWith(transformId)) {
            Transform t = *static_cast<const Transform*>(world->get(transformId, e));
            if (viewer && play.interpolate()) viewer->sampleTransform(e, t);
            const Model* model = modelId != kInvalidComponent ? static_cast<const Model*>(world->get(modelId, e)) : nullptr;
            render::DeformedModel deformed;  // cloth, ropes
            model = render::deformedModel(*world, e, model, deformed);
            if (model && model->mesh == 0) model = nullptr;  // a Model without a mesh draws nothing (an icon instead)
            const bool marker = serverOnlyId != kInvalidComponent && world->has(serverOnlyId, e);
            // Only what renders is drawn: an entity without a Model is nothing for the renderer (lights, cameras and
            // empty entities get an icon in the overlay, colliders a wireframe, terrains are drawn by their package).
            if (!model && !marker) continue;
            if (marker && !play.running() && !context_.settings.showServerMarkers) continue;
            if (!play.running() && !showHiddenEntities_ && context_.scenes.scene().meta(e).hidden) continue;  // hidden in the Hierarchy

            render::DrawItem item;
            item.entity = e;  // motion vectors (TAA)
            render::SceneInstance& in = item.instance;
            in.position[0] = t.position.x;
            in.position[1] = t.position.y;
            in.position[2] = t.position.z;
            toYawPitchRoll(t.rotation, in.yaw, in.pitch, in.roll);
            in.scale[0] = t.scale.x;
            in.scale[1] = t.scale.y;
            in.scale[2] = t.scale.z;
            if (model) {
                item.mesh = renderer.meshFor(model->mesh);
                item.material = renderer.materialFor(model->material);
                item.castShadows = (model->flags & kModelNoShadowCasting) == 0;
                item.layers = model->layers;
                item.waitsForBake = render::lightBakingOf(*world, e).lightmap;
                in.tint = model->tint;
                render::reportModelProblems(*world, e, *model, item, renderer);  // a missing / broken mesh or material: one warning
                render::applyDeformedOrPose(renderer, *world, e, deformed, item);  // play mode: the client's pose (package me.animation)
            } else {  // ServerOnly without a model (spawners, player starts, ...): a small purple block, editor only
                item.castShadows = false;
                in.scale[0] *= 0.8f;
                in.scale[1] *= 0.4f;
                in.scale[2] *= 0.8f;
                in.tint = render::packTint(0.62f, 0.38f, 1.0f);
            }
            if (viewer && world->owner(e) == viewer->id())  // this client's own character
                in.tint = render::multiplyTints(in.tint, render::packTint(0.7f, 1.0f, 0.7f));
            in.highlight = (selectionVisible && (e == selection.primary() || (!play.running() && selection.contains(e)))) ? 1.0f : 0.0f;
            render::appendModelItems(renderer, item, model, drawItems_);  // a part per material of the model
            drawn_.push_back({e, item.mesh, in, marker, item.vertices != nullptr, item.boundsMin, item.boundsMax});
        }
    }
}

void SceneViewPanel::render(rhi::CommandList& cmd, uint32_t frameIndex) {
    render::SceneRenderer& renderer = context_.editor.renderer();
    // The view fixed by draw() this frame (the overlays used the same one).
    render::SceneView view = frameViewValid_ ? frameView_ : currentView();
    frameViewValid_ = false;
    lastViewProj_ = view.viewProj();
    if (!visible_) return;
    // what packages add near the camera (trees): not entities, so nothing to pick
    if (const World* world = context_.editor.viewedWorld()) {
        render::collectExtensionItems(*world, renderer, {render::itemView(view)}, drawItems_);
        render::lightDrawItems(*world, renderer, {render::itemView(view)}, drawItems_);
        const SkinPoseView poseView = render::skinPoseView(view);  // (what this view shows is posed every frame, as in the game's)
        if (SkinPoseSource* source = skinPoseSource()) source->viewed(*world, &poseView, 1);
    }
    renderer.setShadowDebugView(shadowDebug_);  // this view only
    renderer.setLabel("Scene view");
    renderer.render(cmd, frameIndex, view, drawItems_);
    renderer.setShadowDebugView(render::SceneRenderer::ShadowDebugView::None);
}

void SceneViewPanel::updateTarget(render::AppWindow& window) {
    render::SceneRenderer& renderer = context_.editor.renderer();
    uint32_t w = static_cast<uint32_t>(std::max(1.0f, requestedSize_.x));
    uint32_t h = static_cast<uint32_t>(std::max(1.0f, requestedSize_.y));
    renderer.ensureTarget(w, h);
    texture_ = window.sceneTexture(renderer.colorView());
    size_ = {static_cast<float>(w), static_cast<float>(h)};
}

}  // namespace me::editor
