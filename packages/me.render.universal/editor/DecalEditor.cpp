#include "DecalEditor.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <string>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/netcode/NetComponents.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

constexpr const char* kPackageId = "me.render.universal";
constexpr const char* kPlaceToolId = "me.render.universal.decal";
constexpr float kDegrees = 3.14159265f / 180.0f;

// Like Decals.RotationOnto (C#): the picture on a surface, its top up, on floors and ceilings towards -Z.
Quat rotationOnto(const Vec3& normal, float turn) {
    const Vec3 z = normalize(normal);
    const Vec3 x = normalize(cross(std::abs(z.y) > 0.99f ? Vec3{0, 0, -1} : Vec3{0, 1, 0}, z)), y = cross(z, x);
    const float r[3][3] = {{x.x, y.x, z.x}, {x.y, y.y, z.y}, {x.z, y.z, z.z}};
    return normalize(quatFromMatrix(r) * quatFromYawPitchRoll(0.0f, 0.0f, turn));
}

// The nearest triangle in front of the ray (nearer than t), its normal towards the ray.
bool hitMesh(const MeshData& mesh, const Vec3& origin, const Vec3& direction, float& t, Vec3& normal) {
    bool any = false;
    const auto at = [&](uint32_t i) { return Vec3{mesh.vertices[i].position[0], mesh.vertices[i].position[1], mesh.vertices[i].position[2]}; };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const uint32_t ia = mesh.indices[i], ib = mesh.indices[i + 1], ic = mesh.indices[i + 2];
        if (std::max({ia, ib, ic}) >= mesh.vertices.size()) continue;
        const Vec3 a = at(ia), e1 = at(ib) - a, e2 = at(ic) - a, p = cross(direction, e2);
        const float det = dot(e1, p);
        if (std::abs(det) < 1e-12f) continue;
        const Vec3 s = origin - a;
        const float u = dot(s, p) / det;
        if (u < 0.0f || u > 1.0f) continue;
        const Vec3 q = cross(s, e1);
        const float v = dot(direction, q) / det;
        if (v < 0.0f || u + v > 1.0f) continue;
        const float d = dot(e2, q) / det;
        if (d <= 0.0f || d >= t) continue;
        t = d;
        normal = cross(e1, e2);
        any = true;
    }
    return any;
}

bool hitsBounds(const MeshData& mesh, const Vec3& origin, const Vec3& direction, float limit) {
    float near = 0.0f, far = limit;
    const float o[3] = {origin.x, origin.y, origin.z}, d[3] = {direction.x, direction.y, direction.z};
    const float lo[3] = {mesh.boundsMin.x, mesh.boundsMin.y, mesh.boundsMin.z}, hi[3] = {mesh.boundsMax.x, mesh.boundsMax.y, mesh.boundsMax.z};
    for (int a = 0; a < 3; ++a) {
        if (std::abs(d[a]) < 1e-12f) {
            if (o[a] < lo[a] || o[a] > hi[a]) return false;
            continue;
        }
        const float t1 = (lo[a] - o[a]) / d[a], t2 = (hi[a] - o[a]) / d[a];
        near = std::max(near, std::min(t1, t2) - 1e-4f);
        far = std::min(far, std::max(t1, t2) + 1e-4f);
        if (near > far) return false;
    }
    return true;
}

template <class Line>
void drawBox(const Line& line, const Vec3& center, const Quat& rotation, const Vec3& half, ImU32 color, bool arrow) {
    static const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    const auto world = [&](const Vec3& l) { return center + rotate(rotation, l); };
    Vec3 corners[8];
    for (int i = 0; i < 8; ++i) corners[i] = world({(i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z});
    for (const auto& edge : kEdges) line(corners[edge[0]], corners[edge[1]], color, 1.5f);
    if (!arrow) return;
    // which way the picture goes, and the side its top is on
    const float head = std::min({half.x, half.y, half.z}) * 0.35f;
    line(world({0, 0, half.z}), world({0, 0, -half.z}), color, 2.0f);
    line(world({0, 0, -half.z}), world({head, 0, -half.z + head}), color, 2.0f);
    line(world({0, 0, -half.z}), world({-head, 0, -half.z + head}), color, 2.0f);
    line(world({-head, half.y - head, half.z}), world({0, half.y, half.z}), color, 2.0f);
    line(world({head, half.y - head, half.z}), world({0, half.y, half.z}), color, 2.0f);
}

}  // namespace

void DecalEditor::attach(EditorContext& context) {
    context_ = &context;
    const nlohmann::json& all = context_->packageSettings(kPackageId);
    const auto it = all.is_object() ? all.find("decalTool") : all.end();
    if (!all.is_object() || it == all.end() || !it->is_object()) return;
    material_ = it->value("material", uint64_t{0});
    width_ = std::max(it->value("width", width_), 0.001f);
    height_ = std::max(it->value("height", height_), 0.001f);
    depth_ = std::max(it->value("depth", depth_), 0.001f);
    turn_ = it->value("turn", turn_);
    randomTurn_ = it->value("randomTurn", randomTurn_);
}

void DecalEditor::saveOptions() {
    context_->packageSettings(kPackageId)["decalTool"] = {{"material", material_}, {"width", width_}, {"height", height_}, {"depth", depth_}, {"turn", turn_}, {"randomTurn", randomTurn_}};
    context_->saveEditorSettings();
}

void DecalEditor::drawMenu() {
    if (ImGui::MenuItem(tr("Decal"))) create(nullptr, {0, 1, 0});
    ImGui::SetItemTooltip("%s", tr("A picture on the ground in front of the camera. To put them on walls and models, use Decal in the Scene view's tools."));
}

// Without a position: in front of the camera, where new entities go.
void DecalEditor::create(const Vec3* position, const Vec3& normal) {
    const EntityId e = context_->createEntity("Decal");
    World& world = context_->editWorld();
    if (auto* t = world.get<Transform>(e)) {
        if (position) t->position = *position;
        t->rotation = rotationOnto(normal, turn_ * kDegrees);
    }
    world.add(context_->registry().idOf(kDecalName), e);
    world.add(context_->registry().idOf(kClientOnlyName), e);
    if (auto* d = static_cast<Decal*>(world.get(context_->registry().idOf(kDecalName), e))) {
        d->size = {width_, height_, depth_};
        if (material_ && context_->assets().find(material_)) d->material = material_;
    }
    context_->markSceneChanged();
}

// ==================================================================================== inspector

bool DecalEditor::customizeField(const ComponentDesc& c, const FieldDesc& f, FieldWidget& out) {
    if (c.name != kDecalName) return false;
    if (f.name == "size") {
        out.tooltip = "Meters: width and height of the picture and how deep the box reaches (half in front of its middle, half behind). Surfaces in the box get the picture. "
                      "The Transform scales it too.";
    } else if (f.name == "color") {
        out.kind = FieldWidget::Kind::Color;
        out.tooltip = "Multiplied with the material's color.";
    } else if (f.name == "opacity") {
        out.kind = FieldWidget::Kind::Slider;
        out.min = 0.0f;
        out.max = 1.0f;
    } else if (f.name == "emission") {
        out.min = 0.0f;
        out.max = 100000.0f;
        out.tooltip = "Multiplies the material's emission: 0 turns the glow off.";
    } else if (f.name == "affectsColor") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.tooltip = "The surface takes the decal's color.";
    } else if (f.name == "affectsNormal") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.tooltip = "The material's normal map bends the surface; its own bumps stay.";
    } else if (f.name == "affectsSmoothness") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.tooltip = "The surface becomes as smooth and metallic as the decal. This alone, without the color, makes a wet spot.";
    } else if (f.name == "maxAngle") {
        out.min = 0.0f;
        out.max = 180.0f;
        out.tooltip = "Degrees between a surface and the picture beyond which it gets nothing, so a decal on the floor does not run down the side of a step. 180: every surface in the box.";
    } else if (f.name == "depthFade") {
        out.kind = FieldWidget::Kind::Slider;
        out.min = 0.0f;
        out.max = 1.0f;
        out.tooltip = "The part of the box's depth over which the decal fades out towards its front and back.";
    } else if (f.name == "drawDistance") {
        out.min = 0.0f;
        out.max = 100000.0f;
        out.tooltip = "Meters from the camera beyond which it is not shown (0: always shown).";
    } else if (f.name == "priority") {
        out.tooltip = "Where decals overlap, the higher one covers the others.";
    } else if (f.name == "material") {
        out.tooltip = "What it looks like. Decals read the maps and values of Standard Lit; the nodes of a shader graph do not run.";
    } else {
        return false;
    }
    return true;
}

// =================================================================================== scene view

void DecalEditor::drawSceneOverlay(const SceneOverlay& view) {
    if (!view.world) return;
    const ComponentId decalId = view.world->registry().idOf(kDecalName), transformId = view.world->registry().idOf(kTransformName);
    if (decalId == kInvalidComponent || transformId == kInvalidComponent) return;
    // the box of the selected ones only: a scene can have thousands
    const std::vector<EntityId> selected = view.playing ? std::vector<EntityId>{view.selected} : context_->selectedEntities();
    for (EntityId e : selected) {
        if (e == kInvalidEntity || !view.world->alive(e)) continue;
        const auto* d = static_cast<const Decal*>(view.world->get(decalId, e));
        const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
        if (!d || !t) continue;
        const Vec3 half{std::abs(d->size.x * t->scale.x) * 0.5f, std::abs(d->size.y * t->scale.y) * 0.5f, std::abs(d->size.z * t->scale.z) * 0.5f};
        drawBox([&](Vec3 a, Vec3 b, ImU32 c, float w) { view.line(a, b, c, w); }, Vec3(t->position), t->rotation, half, ui::accentColor(), true);
    }
}

std::shared_ptr<const MeshData> DecalEditor::meshOf(uint64_t id) {
    if (const auto it = meshes_.find(id); it != meshes_.end()) return it->second;
    MeshData made;
    std::shared_ptr<const MeshData> mesh;
    if (builtinMesh(id, made)) mesh = std::make_shared<const MeshData>(std::move(made));
    else mesh = AssetManager::instance().loadNow<MeshData>(id).get();
    meshes_[id] = mesh;
    return mesh;
}

// The nearest surface under the mouse: models by their triangles (skinned ones as they are stored), terrain, else the plane y = 0.
DecalEditor::Surface DecalEditor::surfaceUnder(const SceneToolInput& view) {
    Surface out;
    const World& world = *view.world;
    const Vec3 o = view.rayOrigin, d = view.rayDirection;
    float best = 1e6f;
    const ComponentId modelId = world.registry().idOf(kModelName), transformId = world.registry().idOf(kTransformName);
    if (modelId != kInvalidComponent && transformId != kInvalidComponent)
        for (EntityId e : world.entitiesWith(modelId)) {
            const auto* m = static_cast<const Model*>(world.get(modelId, e));
            const auto* t = static_cast<const Transform*>(world.get(transformId, e));
            if (!m || !t || !m->mesh || std::abs(t->scale.x * t->scale.y * t->scale.z) < 1e-9f) continue;
            const Quat back = conjugate(t->rotation);
            Vec3 lo = rotate(back, o - Vec3(t->position)), ld = rotate(back, d);
            lo = {lo.x / t->scale.x, lo.y / t->scale.y, lo.z / t->scale.z};
            ld = {ld.x / t->scale.x, ld.y / t->scale.y, ld.z / t->scale.z};  // (not normalized: distances stay the world's)
            const std::shared_ptr<const MeshData> mesh = meshOf(m->mesh);
            Vec3 n;
            if (!mesh || !hitsBounds(*mesh, lo, ld, best) || !hitMesh(*mesh, lo, ld, best, n)) continue;
            n = normalize(rotate(t->rotation, Vec3{n.x / t->scale.x, n.y / t->scale.y, n.z / t->scale.z}));
            out.normal = dot(n, d) > 0.0f ? n * -1.0f : n;
            out.hit = true;
        }
    // terrains and the like: how the ground lies from two more rays next to it
    float along = 0.0f;
    if (view.raycastPackages && view.raycastPackages(o, d, along) && along < best) {
        best = along;
        const Vec3 p = o + d * along, side = normalize(cross(d, std::abs(d.y) < 0.9f ? Vec3{0, 1, 0} : Vec3{1, 0, 0})), up = cross(side, d);
        const float step = std::max(along * 0.002f, 0.05f);
        float a = 0.0f, b = 0.0f;
        out.normal = {0, 1, 0};
        if (view.raycastPackages(o + side * step, d, a) && view.raycastPackages(o + up * step, d, b)) {
            const Vec3 n = cross(o + side * step + d * a - p, o + up * step + d * b - p);
            if (lengthSq(n) > 1e-12f) out.normal = normalize(dot(n, d) > 0.0f ? n * -1.0f : n);
        }
        out.hit = true;
    }
    if (!out.hit && d.y < -1e-3f && o.y > 0.0f) {
        best = -o.y / d.y;
        out.hit = best < 1000.0f;
        out.normal = {0, 1, 0};
    }
    out.position = o + d * best;
    return out;
}

void DecalEditor::registerPaletteTools(ScenePalette& palette) {
    PaletteTool t;
    t.id = kPlaceToolId;
    t.group = TR_NOOP("Decals");
    t.label = TR_NOOP("Decal");
    t.tooltip = TR_NOOP("Click a wall, the ground or a model to put a decal there: dirt, cracks, blood, markings. Ctrl + mouse wheel turns it.");
    t.icon = ui::Icon::Texture;
    t.available = [this] { return !context_->playSession(); };
    t.unavailableHint = TR_NOOP("Stop play mode first.");
    t.activate = [this] { meshes_.clear(); };  // (models may have been imported again)
    t.deactivate = [this] { meshes_.clear(); };
    t.scene = [this](SceneToolInput& view) {
        view.hideGizmo = true;
        if (!view.world || view.playing || view.flying || !view.hovered) return;
        view.captureMouse = true;
        place(view);
    };
    t.options = [this] { drawOptions(); };
    palette.add(std::move(t));
}

void DecalEditor::place(const SceneToolInput& view) {
    const Surface s = surfaceUnder(view);
    if (!s.hit) return;
    ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && io.MouseWheel != 0.0f) {
        turn_ = std::remainder(turn_ + io.MouseWheel * (view.snap ? view.snapAngle : 5.0f), 360.0f);
        saveOptions();
    }
    drawBox([&](Vec3 a, Vec3 b, ImU32 c, float w) { view.line(a, b, c, w); }, s.position, rotationOnto(s.normal, turn_ * kDegrees), Vec3{width_, height_, depth_} * 0.5f,
            ui::accentColor(), true);
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsAnyItemHovered()) return;
    create(&s.position, s.normal);
    if (randomTurn_) {
        static std::minstd_rand random{std::random_device{}()};
        turn_ = std::uniform_real_distribution<float>(-180.0f, 180.0f)(random);
        saveOptions();
    }
}

bool DecalEditor::materialPicker() {
    bool changed = false;
    const auto fits = [](AssetType type) { return type == AssetType::Material || type == AssetType::ShaderGraph; };
    const std::string shown = material_ == 0 ? std::string(tr("None")) : context_->assets().find(material_) ? context_->assets().displayName(material_) : std::string(tr("Missing"));
    if (ui::button(shown.c_str(), ui::Icon::Material, nullptr, false, ImGui::GetContentRegionAvail().x)) ImGui::OpenPopup("pick");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            if (const AssetInfo* info = context_->assets().find(dropped); info && fits(info->type)) material_ = dropped, changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("pick")) {
        static char filter[64] = {};
        ImGui::SetNextItemWidth(320.0f);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##filter", tr("Search"), filter, sizeof(filter));
        const auto lower = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        };
        const std::string wanted = lower(filter);
        ImGui::BeginChild("list", ImVec2(320.0f, 260.0f));
        for (const AssetInfo* a : context_->assets().all()) {
            if (!fits(a->type) || (!wanted.empty() && lower(a->relative).find(wanted) == std::string::npos)) continue;
            ImGui::PushID(a->relative.c_str());
            if (ImGui::Selectable(a->relative.c_str(), a->id == material_)) {
                material_ = a->id;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    return changed;
}

void DecalEditor::drawOptions() {
    bool changed = false;
    if (ui::beginProperties("##decalTool")) {
        ui::propertyRow(tr("Material"), tr("What new decals look like: a material with the properties of Standard Lit. Its base map's transparency cuts out the shape."));
        changed |= materialPicker();
        ui::propertyRow(tr("Width"), tr("Meters"));
        changed |= ui::dragFloat("##width", &width_, 0.01f, 0.001f);
        ui::propertyRow(tr("Height"), tr("Meters"));
        changed |= ui::dragFloat("##height", &height_, 0.01f, 0.001f);
        ui::propertyRow(tr("Depth"), tr("Meters the box reaches, half above the surface and half below. Deeper: follows bumpier surfaces."));
        changed |= ui::dragFloat("##depth", &depth_, 0.01f, 0.001f);
        ui::propertyRow(tr("Turn"), tr("Degrees around the surface's direction. In the scene: Ctrl + mouse wheel."));
        changed |= ui::sliderFloat("##turn", &turn_, -180.0f, 180.0f, "%.0f");
        ui::propertyRow(tr("Random turn"), tr("Every next one lies another way"));
        changed |= ImGui::Checkbox("##random", &randomTurn_);
        ui::endProperties();
    }
    if (material_ == 0) ui::hint(tr("Pick a material: a decal without one is magenta."));
    if (changed) saveOptions();
}

}  // namespace me::editor
