// Editor side of package me.splines: Entity > Along a Curve and the inspector of its components.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include "me/assets/AssetManager.h"
#include "me/assets/Mesh.h"
#include "me/core/Math.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/rendering/RenderingAssets.h"
#include "me/splines/AlongSpline.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

std::string labelOf(const World& world, EntityId e) {
    if (!world.alive(e)) return trf("Entity {} (missing)", e);
    const Name* name = world.get<Name>(e);
    return trf("{} (#{})", name && name->text[0] ? name->text : tr("Entity"), e);
}

// Markers of package me.netcode: loaded from the scene by every client, and not sent by the server.
constexpr const char* kStatic = "MultiEngine.Static";
constexpr const char* kClientOnly = "MultiEngine.ClientOnly";

bool marked(const World& world, EntityId e, const char* marker) {
    const ComponentId id = world.registry().idOf(marker);
    return id != kInvalidComponent && world.has(id, e);
}

Spline newCurve() {
    Spline s;
    s.count = 3;
    s.points[0].position = Vec3{-6.0f, 0.0f, 0.0f};
    s.points[1].position = Vec3{0.0f, 0.0f, -3.0f};
    s.points[2].position = Vec3{6.0f, 0.0f, 0.0f};
    return s;
}

class SplineToolsEditor final : public EditorPackage {
public:
    // ---------------------------------------------------------------- creating

    void drawMenu(Menu menu) override {
        if (menu != Menu::Entity || !ImGui::BeginMenu(tr("Along a Curve"), context_->playSession() == nullptr)) return;
        const auto item = [&](const char* label, const char* tooltip) {
            const bool clicked = ImGui::MenuItem(label);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
            return clicked;
        };
        // (of the selected curve; none selected: a new one)
        if (item(tr("Objects"), tr("A model every few meters along the selected curve, or along a new one: posts, lamps, trees by a road.")))
            create<SplineObjects>("Objects Along a Curve", kSplineObjectsName, [](SplineObjects& c, EntityId spline) {
                c.spline = spline;
                c.mesh = static_cast<uint64_t>(BuiltinMesh::Cylinder);
            }, true);
        if (item(tr("Bent Model"), tr("A model repeated along the selected curve, or along a new one, and bent to it: rails, pipes, walls, bridges.")))
            create<SplineMesh>("Model Along a Curve", kSplineMeshName, [](SplineMesh& c, EntityId spline) {
                c.spline = spline;
                c.mesh = static_cast<uint64_t>(BuiltinMesh::Cube);
                c.scale = 0.5f;
            }, true);
        if (item(tr("Follower"), tr("An entity that moves along the selected curve in the game: a platform, a train, a camera.")))
            create<SplineFollow>("Follower", kSplineFollowName, [](SplineFollow& c, EntityId spline) { c.spline = spline; }, false);
        ImGui::EndMenu();
    }

    // ---------------------------------------------------------------- the inspector

    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        const std::string& n = f.name;
        const auto hidden = [&] {
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        };
        const auto tip = [&](const char* text, float min = 0.0f, float max = 0.0f) {
            out.tooltip = text;
            out.min = min;
            out.max = max;
            return true;
        };
        const auto choice = [&](std::vector<const char*> options, const char* text) {
            out.kind = FieldWidget::Kind::Enum;
            out.options = std::move(options);
            out.tooltip = text;
            return true;
        };
        const bool objects = c.name == kSplineObjectsName, mesh = c.name == kSplineMeshName, follow = c.name == kSplineFollowName;
        if (!objects && !mesh && !follow) return false;
        if (n == "spline" || n == "lookAt" || n == "flags") return hidden();  // drawComponentExtras
        if (n == "start") return tip(TR_NOOP("Meters left empty at the start of the curve."), 0.0f, FLT_MAX);
        if (n == "end") return tip(TR_NOOP("Meters left empty at the end of the curve."), 0.0f, FLT_MAX);
        if (n == "layers") return tip(TR_NOOP("Rendering layers, as those of a Model."));
        if (n == "material") return tip(TR_NOOP("A material for all of it. None: the model's own."));
        if (n == "align")
            return choice({TR_NOOP("Along the curve"), TR_NOOP("Standing straight"), TR_NOOP("Keep its rotation")},
                          TR_NOOP("Along the curve: uphill and in its banks too. Standing straight: only to where the curve goes (posts, trees)."));
        if (objects) {
            const auto* s = reinterpret_cast<const SplineObjects*>(data);
            if (n == "mesh") return tip(TR_NOOP("The model that is placed."));
            if (n == "spacing") return tip(TR_NOOP("Meters from one to the next, along the curve."), 0.01f, FLT_MAX);
            if (n == "offset") return tip(TR_NOOP("Meters from the curve: right, up and back."));
            if (n == "rotation") return out.kind = FieldWidget::Kind::Degrees, tip(TR_NOOP("How the model is turned."));
            if (n == "scaleMin") return out.header = TR_NOOP("Variety"), tip(TR_NOOP("Each has a size between this one and the next."));
            if (n == "scaleMax") return tip(TR_NOOP("Each has a size between the one before and this."));
            if (n == "randomAlong") return tip(TR_NOOP("Meters each may stand off its place, along the curve."), 0.0f, FLT_MAX);
            if (n == "randomAside") return tip(TR_NOOP("Meters each may stand off its place, to either side."), 0.0f, FLT_MAX);
            if (n == "randomYaw") return out.kind = FieldWidget::Kind::Degrees, tip(TR_NOOP("How far each may be turned, either way."));
            if (n == "seed") return tip(TR_NOOP("Another number gives other places, sizes and turns."));
            if (n == "collision") {
                out.header = TR_NOOP("Collision");
                return choice({TR_NOOP("None"), TR_NOOP("Box"), TR_NOOP("Capsule")}, TR_NOOP("What bodies and characters bump into, on the server and the clients."));
            }
            if ((n == "collisionSize" || n == "collisionCenter") && s && s->collision == 0) return hidden();
            if (n == "collisionSize") return tip(TR_NOOP("Meters at scale 1. A capsule is X wide and Y high."));
            if (n == "collisionCenter") return tip(TR_NOOP("The middle of it, from where the object stands."));
        }
        if (mesh) {
            const auto* s = reinterpret_cast<const SplineMesh*>(data);
            if (n == "mesh") return tip(TR_NOOP("The model of one piece. It bends where it has vertices: a long piece needs some along its length."));
            if (n == "axis") return choice({TR_NOOP("Z"), TR_NOOP("X")}, TR_NOOP("Which way the model is long."));
            if (n == "length") return tip(TR_NOOP("Meters one piece takes. 0 = as long as the model."), 0.0f, FLT_MAX);
            if (n == "offset") return tip(TR_NOOP("Meters from the curve: right and up."));
            if (n == "scale") return tip(TR_NOOP("Of its width and height."), 0.001f, FLT_MAX);
            if (n == "collision") {
                out.header = TR_NOOP("Collision");
                return choice({TR_NOOP("None"), TR_NOOP("Box")}, TR_NOOP("Boxes along the curve, which bodies and characters bump into and walk on."));
            }
            if ((n == "collisionSize" || n == "collisionCenter") && s && s->collision == 0) return hidden();
            if (n == "collisionSize") return tip(TR_NOOP("Width and height in meters, at scale 1."));
            if (n == "collisionCenter") return tip(TR_NOOP("The middle of it in the model: right and up."));
        }
        if (follow) {
            const auto* s = reinterpret_cast<const SplineFollow*>(data);
            const bool timed = s && s->duration > 0.0f;
            if (n == "speed") return timed ? hidden() : tip(TR_NOOP("m/s, negative: backwards."));
            if (n == "duration") return tip(TR_NOOP("Seconds from one end to the other. 0 = Speed counts."), 0.0f, FLT_MAX);
            if (n == "progress") return timed ? tip(TR_NOOP("How far along it is (0..1) at which part of the time (0..1). Without keys: evenly.")) : hidden();
            if (n == "time") return tip(TR_NOOP("Seconds it is on its way when the game starts."));
            if (n == "mode") return choice({TR_NOOP("Stop"), TR_NOOP("From the start again"), TR_NOOP("There and back")}, TR_NOOP("What it does at the end of the curve."));
            if (n == "run")
                return choice({TR_NOOP("Server"), TR_NOOP("Clients")}, TR_NOOP("Server: everybody sees it at the same place, and bodies ride on it. Clients: every player's own, nothing is sent (cameras, birds)."));
            if (n == "paused") return out.kind = FieldWidget::Kind::Checkbox, tip(TR_NOOP("It stays where it is."));
            if (n == "offset") return tip(TR_NOOP("Meters from the curve: right, up and back."));
        }
        return false;
    }

    bool drawComponentExtras(World& world, EntityId entity, const ComponentDesc& c) override {
        if (c.name == kSplineObjectsName) {
            auto* s = static_cast<SplineObjects*>(world.get(world.registry().idOf(kSplineObjectsName), entity));
            return s && extras(world, entity, *s, false);
        }
        if (c.name == kSplineMeshName) {
            auto* s = static_cast<SplineMesh*>(world.get(world.registry().idOf(kSplineMeshName), entity));
            return s && extras(world, entity, *s, true);
        }
        if (c.name != kSplineFollowName) return false;
        auto* s = static_cast<SplineFollow*>(world.get(world.registry().idOf(kSplineFollowName), entity));
        if (!s || !ui::beginProperties("##splineFollow")) return false;
        bool changed = splineCombo(world, entity, s->spline, false);
        ui::propertyRow(tr("Look at"), tr("It is turned to this entity all the time: a camera that keeps something in view."));
        if (ImGui::BeginCombo("##lookAt", s->lookAt == kInvalidEntity ? tr("Nothing") : labelOf(world, s->lookAt).c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("Nothing"), s->lookAt == kInvalidEntity)) s->lookAt = kInvalidEntity, changed = true;
            changed |= entities(world, entity, kTransformName, s->lookAt);
            ImGui::EndCombo();
        }
        ui::endProperties();
        const PlacedSpline spline = placedSpline(world, s->spline);
        if (s->spline == kInvalidEntity) ui::hint(tr("Choose the curve it moves along."));
        else if (!spline) ui::hint(tr("That entity has no Spline with two points."));
        else if (ui::button(tr("Put It There"), ui::Icon::None, tr("Moves the entity to where it is when the game starts."), false, -1.0f)) {
            if (auto* t = world.get<Transform>(entity)) followedPlace(spline, *s, t->position, t->rotation), changed = true;
        }
        // (one that the server moves needs its curve only there)
        if (spline && static_cast<SplineFollowRun>(s->run) == SplineFollowRun::Clients) changed |= curveMark(world, entity, s->spline);
        return changed;
    }

private:
    // An entity with the component: on the selected curve, or on one of its own.
    template <class Component, class Setup>
    void create(const char* name, const char* component, Setup&& setup, bool curve) {
        World& world = context_->editWorld();
        const EntityId selected = context_->selectedEntity();
        const EntityId spline = selected != kInvalidEntity && world.alive(selected) && world.get<Spline>(selected) ? selected : kInvalidEntity;
        const EntityId e = context_->createEntity(name);
        if (e == kInvalidEntity) return;
        if (curve && spline == kInvalidEntity)
            if (Spline* added = world.add<Spline>(e)) *added = newCurve();
        if (auto* c = static_cast<Component*>(world.add(context_->registry().idOf(component), e))) {
            *c = Component{};
            setup(*c, spline);
        }
        // part of the level: everybody has it from the start, wherever they are
        if (const ComponentId id = context_->registry().idOf(kStatic); curve && id != kInvalidComponent) world.add(id, e);
        context_->selectEntity(e);
        context_->markSceneChanged();
    }

    // Clients know an entity from the scene (Static, ClientOnly) or while they are near it (sent by the server), and one
    // from the scene has another number there. So this one and its curve should be known the same way.
    bool curveMark(World& world, EntityId entity, EntityId spline) {
        if (spline == entity || context_->playSession() || context_->registry().idOf(kStatic) == kInvalidComponent) return false;
        const bool fromScene = marked(world, entity, kStatic) || marked(world, entity, kClientOnly);
        const bool curveFromScene = marked(world, spline, kStatic) || marked(world, spline, kClientOnly);
        if (fromScene == curveFromScene) return false;
        if (!fromScene) {
            ImGui::TextWrapped("%s", tr("The curve is Static and this entity is not: players do not find the curve. Mark this one Static or ClientOnly too."));
            return false;
        }
        ImGui::TextWrapped("%s", tr("The curve is not Static: only players near its entity have it, the others see nothing here."));
        if (!ui::button(tr("Mark the Curve Static"), ui::Icon::Static, tr("For a curve that nothing moves in the game."), false, -1.0f)) return false;
        world.add(context_->registry().idOf(kStatic), spline);
        return true;
    }

    static bool entities(const World& world, EntityId self, const char* component, EntityId& chosen) {
        bool changed = false;
        for (const EntityId e : world.entitiesWith(world.registry().idOf(component))) {
            if (e == self) continue;
            ImGui::PushID(static_cast<int>(e));
            if (ImGui::Selectable(labelOf(world, e).c_str(), chosen == e)) chosen = e, changed = true;
            ImGui::PopID();
        }
        return changed;
    }

    static bool splineCombo(const World& world, EntityId entity, EntityId& spline, bool own) {
        bool changed = false;
        ui::propertyRow(tr("Curve"), own ? tr("The curve (Spline) it goes along: its own, or another entity's.") : tr("The curve (Spline) of another entity that it moves along."));
        const char* none = own ? tr("Its own curve") : tr("None");
        if (ImGui::BeginCombo("##spline", spline == kInvalidEntity ? none : labelOf(world, spline).c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(none, spline == kInvalidEntity)) spline = kInvalidEntity, changed = true;
            changed |= entities(world, entity, kSplineName, spline);
            ImGui::EndCombo();
        }
        return changed;
    }

    static std::shared_ptr<const MeshData> modelOf(uint64_t asset) {
        if (builtinMeshName(asset)) {
            auto made = std::make_shared<MeshData>();
            return builtinMesh(asset, *made) ? made : nullptr;
        }
        registerRenderingAssetLoaders();
        return asset ? AssetManager::instance().get<MeshData>(asset) : nullptr;
    }
    static void collisionFrom(const MeshData& m, SplineObjects& s) {
        s.collisionSize = m.boundsMax - m.boundsMin;
        s.collisionCenter = (m.boundsMax + m.boundsMin) * 0.5f;
        if (static_cast<SplineCollision>(s.collision) == SplineCollision::Capsule) s.collisionSize.x = std::min(s.collisionSize.x, s.collisionSize.z);
    }
    static void collisionFrom(const MeshData& m, SplineMesh& s) {
        const Vec3 size = m.boundsMax - m.boundsMin, center = (m.boundsMax + m.boundsMin) * 0.5f;
        s.collisionSize = {s.axis == 1 ? size.z : size.x, size.y, 0.0f};
        s.collisionCenter = {s.axis == 1 ? center.z : center.x, center.y, 0.0f};
    }

    template <class Component>
    bool extras(World& world, EntityId entity, Component& s, bool mesh) {
        bool changed = false;
        if (ui::beginProperties("##splineTool")) {
            changed |= splineCombo(world, entity, s.spline, true);
            ui::propertyRow(tr("Shadows"), tr("Whether it casts shadows."));
            bool shadows = (s.flags & kSplineNoShadowCasting) == 0;
            if (ImGui::Checkbox("##shadows", &shadows)) s.flags ^= kSplineNoShadowCasting, changed = true;
            ui::propertyRow(mesh ? tr("Fit the length") : tr("Fit the spacing"),
                            mesh ? tr("Pieces are made a little longer or shorter, so that the last one ends where the curve does.")
                                 : tr("The spacing is changed a little, so that the last one stands at the end of the curve."));
            bool fit = (s.flags & kSplineKeepSpacing) == 0;
            if (ImGui::Checkbox("##fit", &fit)) s.flags ^= kSplineKeepSpacing, changed = true;
            ui::endProperties();
        }
        const PlacedSpline spline = placedSpline(world, splineOf(s.spline, entity));
        if (!spline) ui::hint(tr("There is no curve: choose one above, or add a Spline to this entity."));
        else changed |= curveMark(world, entity, splineOf(s.spline, entity));
        if (s.collision != 0 && s.mesh != 0 &&
            ui::button(tr("Size From the Model"), ui::Icon::None, tr("Sets the size and the middle of the collision to those of the model."), false, -1.0f))
            if (const std::shared_ptr<const MeshData> model = modelOf(s.mesh)) collisionFrom(*model, s), changed = true;
        if constexpr (std::is_same_v<Component, SplineObjects>)
            if (spline) ui::hint(trf("{} objects on {:.1f} m", objectsAlong(*spline.curve, s).size(), spline.curve->length()).c_str());
        return changed;
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createSplineToolsEditor() { return std::make_unique<SplineToolsEditor>(); }

}  // namespace me::editor
