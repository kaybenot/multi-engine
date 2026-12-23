// Editor side of package me.softbody: Entity > Cloth and Ropes, inspector widgets, the Hold and Reach brushes of the Scene
// view's palette (they write .softbody files), wind arrows and Project Settings > Soft Bodies.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/SceneTools.h"
#include "me/editor/Widgets.h"
#include "me/physics/PhysicsSettings.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/runtime/ProjectSettings.h"
#include "me/softbody/SoftBodyComponents.h"
#include "me/softbody/SoftBodyModel.h"
#include "me/softbody/SoftBodySystem.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

namespace fs = std::filesystem;

constexpr const char* kPackage = "me.softbody";
constexpr const char* kPaintTool = "me.softbody.paint";

enum class Brush { Hold, Reach, Free };

class SoftBodyEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        // the painted files are part of the scene's undo steps
        context.addUndoParticipant(
            kPackage, [this] { return nlohmann::json(files_); },
            [this](const nlohmann::json& j) {
                if (!j.is_object()) return;
                for (const auto& [name, text] : j.items())
                    if (text.is_string() && files_[name] != text.get<std::string>()) write(AssetDatabase::idFromString(name), text.get<std::string>());
            });
    }
    void detach() override { context_->removeUndoParticipant(kPackage); }
    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::SceneOpened || event == EditorEvent::FilesChanged) surface_ = {};
        if (event == EditorEvent::SceneOpened) files_.clear();
    }

    // ---------------------------------------------------------------- creating

    void drawMenu(Menu menu) override {
        if (menu != Menu::Entity || !ImGui::BeginMenu(tr("Cloth and Ropes"))) return;
        if (ImGui::MenuItem(tr("Cloth"))) create("Cloth", [](SoftBody& s) { s.pins = kPinTop; });
        if (ImGui::MenuItem(tr("Flag"))) create("Flag", [](SoftBody& s) { s.pins = kPinLeft, s.mass = 0.3f; });
        if (ImGui::MenuItem(tr("Rope"))) create("Rope", [](SoftBody& s) { s.form = static_cast<uint32_t>(SoftBodyForm::Rope), s.pins = kPinStart, s.mass = 1.0f; });
        if (ImGui::MenuItem(tr("Jelly"))) create("Jelly", [](SoftBody& s) {
                s.form = static_cast<uint32_t>(SoftBodyForm::Model), s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
                s.mass = 5.0f, s.stretch = 0.4f, s.airDrag = 0.0f;
            }, BuiltinMesh::Sphere);
        if (ImGui::MenuItem(tr("Balloon"))) create("Balloon", [](SoftBody& s) {
                s.form = static_cast<uint32_t>(SoftBodyForm::Model), s.simulate = static_cast<uint32_t>(SoftBodySimulate::Server);
                s.mass = 0.2f, s.pressure = 300.0f, s.firmness = 0.1f, s.damping = 0.5f, s.gravityScale = 0.1f;
            }, BuiltinMesh::Sphere);
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Wind"))) {
            const EntityId e = context_->createEntity("Wind");
            if (auto* w = e == kInvalidEntity ? nullptr : static_cast<Wind*>(context_->editWorld().add(context_->registry().idOf(kWindName), e))) *w = Wind{};
            context_->markSceneChanged();
        }
        ImGui::EndMenu();
    }

    // ---------------------------------------------------------------- the inspector

    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        if (c.name == kWindName) {
            out.min = 0.0f;
            out.max = FLT_MAX;
            if (f.name == "speed") out.tooltip = TR_NOOP("m/s along the entity's forward axis (-Z): a breeze ~3, a strong wind ~12, a storm ~25."), out.min = -FLT_MAX;
            else if (f.name == "turbulence") out.tooltip = TR_NOOP("How much gusts change the wind: 0 = steady, 1 = between calm and twice as strong.");
            else if (f.name == "gustSize") out.tooltip = TR_NOOP("Meters from one gust to the next.");
            else if (f.name == "radius") out.tooltip = TR_NOOP("Meters around the entity, fading out towards the edge. 0 = the whole world.");
            else return false;
            return true;
        }
        if (c.name != kSoftBodyName) return false;
        const auto* s = reinterpret_cast<const SoftBody*>(data);
        const SoftBody fallback;
        if (!s) s = &fallback;
        const auto form = static_cast<SoftBodyForm>(s->form);
        const bool model = form == SoftBodyForm::Model, cloth = form == SoftBodyForm::Cloth, rope = form == SoftBodyForm::Rope;
        const auto show = [&](bool yes, const char* tooltip, float min = 0.0f, float max = 0.0f) {
            if (!yes) out.kind = FieldWidget::Kind::Hidden;
            out.tooltip = tooltip;
            out.min = min;
            out.max = max;
            return true;
        };
        const auto slider = [&](bool yes, const char* tooltip) {
            show(yes, tooltip, 0.0f, 1.0f);
            if (yes) out.kind = FieldWidget::Kind::Slider;
            return true;
        };
        const std::string& n = f.name;
        if (n == "form") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Model"), TR_NOOP("Cloth"), TR_NOOP("Rope")};
            out.tooltip = TR_NOOP("Cloth and Rope are made here and drawn with the Model's material. Model: the Model's mesh becomes soft (a closed one is jelly, a balloon).");
            return true;
        }
        if (n == "simulate") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Clients"), TR_NOOP("Server")};
            out.tooltip = TR_NOOP("Clients: for looks, every player's own, nothing sent. Server: a part of the game: bodies rest on it, rays hit it, and players see it where it is.");
            return true;
        }
        if (n == "paint") return show(!rope, TR_NOOP("Which points are held and how far others may move (.softbody). Paint it with the tool below."));
        if (n == "width" || n == "height") return show(cloth, TR_NOOP("Meters."), 0.001f, FLT_MAX);
        if (n == "columns" || n == "rows") return show(cloth, TR_NOOP("Squares the cloth is made of. More: finer folds, and more work."), 1.0f, FLT_MAX);
        if (n == "length") return show(rope, TR_NOOP("Meters. Longer than the way between its ends: it hangs through."), 0.001f, FLT_MAX);
        if (n == "radius") return show(rope, TR_NOOP("Meters."), 0.0001f, FLT_MAX);
        if (n == "segments") return show(rope, TR_NOOP("Pieces the rope is made of. More: softer bends, and more work."), 1.0f, FLT_MAX);
        if (n == "sides") return show(rope, TR_NOOP("Corners of the round section it is drawn with."), 3.0f, FLT_MAX);
        if (n == "pins" || n == "attachedPins" || n == "attached" || n == "flags") return show(false, nullptr);  // drawComponentExtras
        if (n == "attachedOffset") return show(!model && s->attached != kInvalidEntity, TR_NOOP("Where on that entity: meters along its axes, like the anchors of a Joint."));
        if (n == "mass") {
            out.header = TR_NOOP("Material");
            return show(true, TR_NOOP("kg, the whole of it."), 0.0001f, FLT_MAX);
        }
        if (n == "stretch") return slider(true, TR_NOOP("0 = does not stretch, 1 = like a rubber band."));
        if (n == "shear") return slider(!rope, TR_NOOP("How easily squares become diamonds: canvas ~0.1, wool ~0.6."));
        if (n == "bend") return slider(true, TR_NOOP("0 = stiff like a sheet of metal, 1 = folds freely like silk."));
        if (n == "maxStretch") return show(true, TR_NOOP("No point gets farther from what holds it than this many times its distance at rest. 0 = no limit."), 0.0f, FLT_MAX);
        if (n == "firmness") return slider(model, TR_NOOP("Closed models: how strongly they go back to their shape. 0 = a bag, 0.5 = jelly, 1 = hard rubber."));
        if (n == "pressure") return show(model, TR_NOOP("Closed models: pressure inside, in pascals at the size at rest. A balloon ~300, a ball ~5000."), 0.0f, FLT_MAX);
        if (n == "wobble") return show(model, TR_NOOP("Closed models: about how many seconds they wobble after a hit. 0 = not at all."), 0.0f, FLT_MAX);
        if (n == "damping") return show(true, TR_NOOP("The part of its speed it loses per second."), 0.0f, FLT_MAX);
        if (n == "friction") return show(true, TR_NOOP("On what it touches: 0 = ice, 1 = rubber."), 0.0f, FLT_MAX);
        if (n == "restitution") return show(true, TR_NOOP("How much it bounces off: 0 = not, 1 = as fast as it came."), 0.0f, FLT_MAX);
        if (n == "gravityScale") return show(true, TR_NOOP("Multiplier of the gravity. Negative: it rises, like a balloon with helium."));
        if (n == "thickness") return show(true, TR_NOOP("Meters its points keep from what they touch. More when it cuts into things."), 0.0f, FLT_MAX);
        if (n == "airDrag") return show(true, TR_NOOP("How much the air and the Wind entities move it. 0 = not at all."), 0.0f, FLT_MAX);
        if (n == "iterations") return show(true, TR_NOOP("Work of the solver per step. More: stiffer, less stretch when something pulls hard."), 1.0f, FLT_MAX);
        if (n == "teleportDistance")
            return show(true, TR_NOOP("Meters. When what holds it jumps farther than this in a frame, it comes along instead of being dragged. 0 = never."), 0.0f, FLT_MAX);
        if (n == "layer") {
            const PhysicsSettings p = context_->projectSettings().get<PhysicsSettings>();
            std::vector<std::string> names;  // rebuilt only when they change: the options point into it
            for (uint32_t i = 0; i < std::max<uint32_t>(1, static_cast<uint32_t>(p.layers.size())); ++i) names.push_back(p.layerName(i));
            if (names != layerNames_) layerNames_ = std::move(names);
            out.kind = FieldWidget::Kind::Enum;
            out.options.clear();
            for (const std::string& name : layerNames_) out.options.push_back(name.c_str());
            out.tooltip = TR_NOOP("Collision layer (Project Settings > Physics > Collision layers): what it touches.");
            return true;
        }
        return false;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kSoftBodyName) return false;
        auto* s = static_cast<SoftBody*>(world.get(context_->registry().idOf(kSoftBodyName), e));
        if (!s) return false;
        bool changed = false;
        const auto form = static_cast<SoftBodyForm>(s->form);
        if (form != SoftBodyForm::Model) {
            changed |= pinBoxes(tr("Held by this entity"), "own", s->pins, form);
            changed |= attachedCombo(world, e, s->attached);
            if (s->attached != kInvalidEntity) changed |= pinBoxes(tr("Held by the attached entity"), "attached", s->attachedPins, form);
        }
        if (form == SoftBodyForm::Cloth) {
            changed |= ImGui::CheckboxFlags(tr("One sided"), &s->flags, static_cast<unsigned>(kSoftBodyOneSided));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Draws only the front. For materials that draw both sides themselves."));
        }
        const Model* model = world.get<Model>(e);
        if (!model) ui::helpBox(tr("Add a Model: its material is what the cloth or rope is drawn with."), 1);
        if (form != SoftBodyForm::Rope && !context_->playSession()) {
            ScenePalette* palette = context_->scenePalette();
            const bool active = palette && palette->isActive(kPaintTool);
            if (palette && ui::button(tr("Paint What Is Held"), ui::Icon::Palette, tr("Brushes in the Scene view: hold points, or say how far they may move"), active)) {
                if (active) palette->activateDefault();
                else palette->activate(kPaintTool);
            }
        }
        if (form == SoftBodyForm::Model && model) {
            const Surface& surface = surfaceOf(world, e);
            if (surface.skinned && s->paint == 0) ui::helpBox(tr("A model with bones follows them until some of it is painted free or with a reach."), 0);
            if (surface.points.size() > 4000)
                ui::helpBox(trf("The model has {} points. Soft bodies are quick to a few thousand that move: paint only those free, or use a simpler model.", surface.points.size()).c_str(), 1);
        }
        return changed;
    }

    // ---------------------------------------------------------------- the scene view

    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world) return;
        const ComponentRegistry& r = view.world->registry();
        const ComponentId windId = r.idOf(kWindName), transformId = r.idOf(kTransformName);
        if (windId == kInvalidComponent || transformId == kInvalidComponent) return;
        for (EntityId e : view.world->entitiesWith(windId)) {
            const auto* w = static_cast<const Wind*>(view.world->get(windId, e));
            const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
            if (!t) continue;
            const ImU32 color = e == view.selected ? ui::accentColor() : ui::overlayColor(ui::Hue::Sky, 0.55f);
            const float length = std::clamp(std::abs(w->speed) * 0.2f, 0.5f, 4.0f) * (w->speed < 0.0f ? -1.0f : 1.0f);
            const Vec3 forward = forwardOf(t->rotation), right = rotate(t->rotation, {1, 0, 0}), up = rotate(t->rotation, {0, 1, 0});
            for (const Vec3 offset : {Vec3{}, right * 0.3f, right * -0.3f, up * 0.3f, up * -0.3f}) {
                const Vec3 from = t->position + offset, to = from + forward * length;
                view.line(from, to, color);
                view.line(to, to - forward * (0.25f * length) + right * 0.1f, color);
                view.line(to, to - forward * (0.25f * length) - right * 0.1f, color);
            }
            if (w->radius > 0.0f && e == view.selected)
                for (int axis = 0; axis < 3; ++axis)
                    for (int i = 0; i < 48; ++i) {
                        const auto at = [&](int k) {
                            const float a = 6.2831853f * static_cast<float>(k) / 48.0f, x = std::cos(a) * w->radius, y = std::sin(a) * w->radius;
                            return t->position + (axis == 0 ? Vec3{0, x, y} : axis == 1 ? Vec3{x, 0, y} : Vec3{x, y, 0});
                        };
                        view.line(at(i), at(i + 1), color, 1.0f);
                    }
        }
    }

    void registerPaletteTools(ScenePalette& palette) override {
        PaletteTool t;
        t.id = kPaintTool;
        t.group = TR_NOOP("Soft Body");
        t.label = TR_NOOP("Paint What Is Held");
        t.tooltip = TR_NOOP("Paint points of a cloth or a soft model that are held, or how far they may move (Shift: free, [ and ]: brush size)");
        t.icon = ui::Icon::Palette;
        t.available = [this] { return !context_->playSession() && paintable(context_->selectedEntity()) != nullptr; };
        t.unavailableHint = TR_NOOP("Select an entity with a SoftBody (a cloth or a model).");
        t.deactivate = [this] { endStroke(); };
        t.scene = [this](SceneToolInput& view) { paint(view); };
        t.options = [this] { paintOptions(); };
        palette.add(std::move(t));
    }

    // ---------------------------------------------------------------- settings

    std::vector<std::string> settingsPages() const override { return {"Soft Bodies"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Soft Bodies") return false;
        SoftBodySettings s = settings.get<SoftBodySettings>();
        bool changed = ui::sliderFloat(tr("Steps per second"), &s.simulationRate, 30.0f, 240.0f, "%.0f", 1.0f, FLT_MAX, 1.0f);
        ui::hint(tr("On clients, for what they show. More: stiffer cloth and fewer things cut through it. The server steps with its physics (Project Settings > Physics)."));
        int steps = static_cast<int>(std::min<uint32_t>(s.maxStepsPerFrame, INT32_MAX));
        if (ui::sliderInt(tr("Most steps per frame"), &steps, 1, 16, "%d", 1)) s.maxStepsPerFrame = static_cast<uint32_t>(steps), changed = true;
        ui::hint(tr("A slower frame than that slows soft bodies down instead of the game."));
        changed |= ui::sliderFloat(tr("Follow the server"), &s.followRate, 0.0f, 30.0f, "%.1f /s", 0.0f, FLT_MAX, 0.1f);
        ui::hint(tr("How fast a client's copy of a soft body the server simulates goes to where the server has it."));
        if (changed) settings.set(s);
        return changed;
    }

private:
    template <class F>
    void create(const char* name, F&& setup, BuiltinMesh mesh = static_cast<BuiltinMesh>(0)) {
        const EntityId e = context_->createEntity(name);
        if (e == kInvalidEntity) return;
        World& world = context_->editWorld();
        if (auto* model = static_cast<Model*>(world.add(context_->registry().idOf(kModelName), e))) *model = Model{static_cast<uint64_t>(mesh)};
        if (auto* s = static_cast<SoftBody*>(world.add(context_->registry().idOf(kSoftBodyName), e))) *s = SoftBody{}, setup(*s);
        if (mesh == static_cast<BuiltinMesh>(0))  // hangs from the ground otherwise
            if (auto* t = world.get<Transform>(e)) t->position.y += 2.0f;
        context_->markSceneChanged();
    }

    static std::string labelOf(const World& world, EntityId e) {
        if (!world.alive(e)) return trf("Entity {} (missing)", e);
        const Name* name = world.get<Name>(e);
        return trf("{} (#{})", name && name->text[0] ? name->text : tr("Entity"), e);
    }

    static bool attachedCombo(const World& world, EntityId e, EntityId& attached) {
        bool changed = false;
        const std::string current = attached == kInvalidEntity ? std::string(tr("Nothing")) : labelOf(world, attached);
        if (ImGui::BeginCombo(tr("Also held by"), current.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("Nothing"), attached == kInvalidEntity)) attached = kInvalidEntity, changed = true;
            for (EntityId other : world.entitiesWith(world.registry().idOf(kTransformName))) {
                if (other == e) continue;
                ImGui::PushID(static_cast<int>(other));
                if (ImGui::Selectable(labelOf(world, other).c_str(), other == attached)) attached = other, changed = true;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Another entity that holds a part of it: the second post of a rope, the hand that pulls a curtain."));
        return changed;
    }

    static bool pinBoxes(const char* title, const char* id, uint32_t& pins, SoftBodyForm form) {
        struct Pin {
            uint32_t bit;
            const char* label;
        };
        static const Pin kCloth[] = {{kPinTop, TR_NOOP("Top")},          {kPinBottom, TR_NOOP("Bottom")},           {kPinLeft, TR_NOOP("Left")},
                                     {kPinRight, TR_NOOP("Right")},      {kPinTopLeft, TR_NOOP("Top left")},        {kPinTopRight, TR_NOOP("Top right")},
                                     {kPinBottomLeft, TR_NOOP("Bottom left")}, {kPinBottomRight, TR_NOOP("Bottom right")}};
        static const Pin kRope[] = {{kPinStart, TR_NOOP("Start")}, {kPinEnd, TR_NOOP("End")}};
        bool changed = false;
        ImGui::PushID(id);
        ImGui::TextUnformatted(title);
        const bool rope = form == SoftBodyForm::Rope;
        const Pin* list = rope ? kRope : kCloth;
        const int count = rope ? 2 : 8;
        if (ImGui::BeginTable("##pins", 2)) {
            for (int i = 0; i < count; ++i) {
                ImGui::TableNextColumn();
                changed |= ImGui::CheckboxFlags(tr(list[i].label), &pins, list[i].bit);
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
        return changed;
    }

    // ---------------------------------------------------------------- painting

    // What the selected entity's points are now: of its mesh at rest, with the reach of its .softbody.
    struct Surface {
        EntityId entity = kInvalidEntity;
        uint64_t key = 0;
        std::vector<Vec3> points;  // in the entity's space
        std::vector<uint32_t> triangles;
        std::vector<float> reach;
        bool skinned = false;
    };

    SoftBody* paintable(EntityId e) {
        World& world = context_->editWorld();
        if (e == kInvalidEntity || !world.alive(e)) return nullptr;
        auto* s = static_cast<SoftBody*>(world.get(context_->registry().idOf(kSoftBodyName), e));
        return s && static_cast<SoftBodyForm>(s->form) != SoftBodyForm::Rope ? s : nullptr;
    }

    const Surface& surfaceOf(World& world, EntityId e) {
        const auto* s = static_cast<const SoftBody*>(world.get(context_->registry().idOf(kSoftBodyName), e));
        const Model* model = world.get<Model>(e);
        std::shared_ptr<const MeshData> mesh;
        uint64_t meshId = 0;
        if (s && static_cast<SoftBodyForm>(s->form) == SoftBodyForm::Cloth) {
            meshId = gridMeshId(std::max(s->columns, 1u), std::max(s->rows, 1u), true);
        } else if (s && model) {
            meshId = model->mesh;
        }
        if (meshId != 0) {
            auto made = std::make_shared<MeshData>();
            if (surface_.entity == e && builtMesh_ == meshId) mesh = built_;
            else if (builtinMesh(meshId, *made)) mesh = built_ = made, builtMesh_ = meshId;
            else {
                registerRenderingAssetLoaders();
                mesh = AssetManager::instance().load<MeshData>(meshId).get();
            }
        }
        const std::shared_ptr<const SoftBodyPaint> paint = s ? softBodyPaint(s->paint) : nullptr;
        const uint64_t key = s && mesh ? softBodyShapeKey(*s, meshId, reinterpret_cast<uintptr_t>(mesh.get()), reinterpret_cast<uintptr_t>(paint.get())) | 1 : 0;
        if (surface_.entity == e && surface_.key == key) return surface_;
        surface_ = {};
        surface_.entity = e;
        surface_.key = key;
        paint_ = paint;  // (kept: the key is its address)
        mesh_ = mesh;
        if (!mesh) return surface_;
        std::vector<Vec3> vertices;
        vertices.reserve(mesh->vertices.size());
        const bool cloth = static_cast<SoftBodyForm>(s->form) == SoftBodyForm::Cloth;
        for (const MeshVertex& v : mesh->vertices)
            vertices.push_back({v.position[0] * (cloth ? s->width : 1.0f), v.position[1] * (cloth ? s->height : 1.0f), v.position[2]});
        const WeldedMesh welded = weld(vertices);
        surface_.points = welded.points;
        surface_.skinned = mesh->skinned();
        surface_.triangles.reserve(mesh->indices.size());
        for (uint32_t i : mesh->indices) surface_.triangles.push_back(i < welded.pointOf.size() ? welded.pointOf[i] : 0);
        if (paint) surface_.reach = softBodyReach(*paint, surface_.points);
        else surface_.reach.assign(surface_.points.size(), surface_.skinned ? 0.0f : -1.0f);
        return surface_;
    }

    void paint(SceneToolInput& view) {
        const EntityId e = view.selected;
        SoftBody* s = paintable(e);
        const Transform* t = s ? context_->editWorld().get<Transform>(e) : nullptr;
        if (!s || !t || view.playing) return;
        view.hideGizmo = true;
        surfaceOf(context_->editWorld(), e);
        Surface& surface = surface_;
        if (surface.points.empty()) return;
        if (view.focused || view.hovered) {
            if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) brushSize_ = std::max(brushSize_ / 1.25f, 0.001f);
            if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) brushSize_ *= 1.25f;
        }
        // the points, colored by how far they may go
        float most = 0.0f;
        for (float r : surface.reach) most = std::max(most, r);
        std::vector<Vec3> world(surface.points.size());
        for (size_t i = 0; i < world.size(); ++i) world[i] = fromEntitySpace(*t, surface.points[i]);
        const uint32_t pins = static_cast<SoftBodyForm>(s->form) == SoftBodyForm::Cloth ? s->pins | (s->attached != kInvalidEntity ? s->attachedPins : 0) : 0;
        const ImU32 held = ui::overlayColor(ui::Hue::Red), free = ui::overlayColor(ui::Hue::Sky, 0.7f);
        for (size_t i = 0; i < world.size(); ++i) {
            ImVec2 p;
            if (!view.project(world[i], p) || p.x < view.origin.x || p.y < view.origin.y || p.x > view.origin.x + view.size.x || p.y > view.origin.y + view.size.y) continue;
            const float r = surface.reach[i];
            const ImU32 color = r == 0.0f ? held : r < 0.0f ? free : ui::overlayColor(r < most * 0.34f ? ui::Hue::Orange : r < most * 0.67f ? ui::Hue::Yellow : ui::Hue::Lime);
            view.draw->AddCircleFilled(p, r == 0.0f ? 4.0f : 2.5f, color, 8);
            if (r != 0.0f && pins != 0 && softBodyPinned(pins, surface.points[i], s->width, s->height)) view.draw->AddCircle(p, 4.5f, held, 12, 1.5f);  // by its edges and corners
        }

        const bool busy = stroking_;
        if (!view.hovered && !busy) return;
        view.captureMouse = true;
        // where the mouse is on the surface: from both sides
        float nearest = FLT_MAX;
        for (size_t i = 0; i + 2 < surface.triangles.size(); i += 3) {
            const Vec3 a = world[surface.triangles[i]], b = world[surface.triangles[i + 1]], c = world[surface.triangles[i + 2]];
            const Vec3 u = b - a, v = c - a, p = cross(view.rayDirection, v);
            const float det = dot(u, p);
            if (std::abs(det) < 1e-12f) continue;
            const Vec3 from = view.rayOrigin - a, q = cross(from, u);
            const float x = dot(from, p) / det, y = dot(view.rayDirection, q) / det, d = dot(v, q) / det;
            if (x >= 0.0f && y >= 0.0f && x + y <= 1.0f && d > 0.0f) nearest = std::min(nearest, d);
        }
        if (nearest < FLT_MAX) {
            const Vec3 at = view.rayOrigin + view.rayDirection * nearest;
            // the brush: a ring facing the camera
            const Vec3 right = normalize(cross(view.cameraForward, std::abs(view.cameraForward.y) < 0.99f ? Vec3{0, 1, 0} : Vec3{1, 0, 0})), up = cross(right, view.cameraForward);
            const Brush brush = ImGui::GetIO().KeyShift ? Brush::Free : brush_;
            const ImU32 ring = brush == Brush::Hold ? held : brush == Brush::Free ? free : ui::overlayColor(ui::Hue::Yellow);
            for (int i = 0; i < 32; ++i) {
                const auto on = [&](int k) { return at + right * (std::cos(0.19634954f * static_cast<float>(k)) * brushSize_) + up * (std::sin(0.19634954f * static_cast<float>(k)) * brushSize_); };
                view.line(on(i), on(i + 1), ring, 2.0f);
            }
            if (view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                stroking_ = true;
                strokeAt_ = at;
                context_->holdUndoStep(true);
            }
            if (stroking_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const float value = brush == Brush::Hold ? 0.0f : brush == Brush::Free ? -1.0f : reach_;
                // all the way from where the mouse was the frame before
                const Vec3 way = at - strokeAt_;
                const float wayLength = std::max(lengthSq(way), 1e-12f);
                for (size_t i = 0; i < world.size(); ++i) {
                    const Vec3 nearestOnWay = strokeAt_ + way * std::clamp(dot(world[i] - strokeAt_, way) / wayLength, 0.0f, 1.0f);
                    if (distanceSq(world[i], nearestOnWay) <= brushSize_ * brushSize_ && surface.reach[i] != value) surface.reach[i] = value, touched_ = true;
                }
                strokeAt_ = at;
            }
        }
        if (stroking_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) endStroke();
    }

    void paintOptions() {
        const EntityId e = context_->selectedEntity();
        if (!paintable(e)) return;
        int brush = static_cast<int>(brush_);
        if (ImGui::RadioButton(tr("Hold"), &brush, static_cast<int>(Brush::Hold))) brush_ = Brush::Hold;
        ImGui::SameLine();
        if (ImGui::RadioButton(tr("Reach"), &brush, static_cast<int>(Brush::Reach))) brush_ = Brush::Reach;
        ImGui::SameLine();
        if (ImGui::RadioButton(tr("Free"), &brush, static_cast<int>(Brush::Free))) brush_ = Brush::Free;
        ui::sliderFloat(tr("Brush size"), &brushSize_, 0.01f, 1.0f, "%.3f m", 0.0001f, FLT_MAX, 0.005f);
        if (brush_ == Brush::Reach) {
            ui::sliderFloat(tr("May move"), &reach_, 0.01f, 1.0f, "%.3f m", 0.0001f, FLT_MAX, 0.005f);
            ui::hint(tr("Points may get this far from where the model (its bones) has them."));
        }
        ImGui::Separator();
        const Surface& surface = surfaceOf(context_->editWorld(), e);
        const auto all = [&](float value) {
            surface_.reach.assign(surface_.points.size(), value);
            touched_ = true;
            endStroke();
        };
        if (ui::button(tr("Hold All"))) all(0.0f);
        ImGui::SameLine();
        if (ui::button(tr("Free All"))) all(-1.0f);
        const bool any = std::find(surface.reach.begin(), surface.reach.end(), 0.0f) != surface.reach.end();
        ImGui::BeginDisabled(!any);
        ui::sliderFloat(tr("Per meter"), &slope_, 0.0f, 1.0f, "%.2f", 0.0f, FLT_MAX, 0.01f);
        if (ui::button(tr("Reach by Distance"), ui::Icon::None, tr("Every point that is not held may move this much per meter from the nearest held one: a cape that is firm at the shoulders and loose at the hem"))) {
            gradeSoftBodyReach(surface_.points, slope_, surface_.reach);
            touched_ = true;
            endStroke();
        }
        ImGui::EndDisabled();
        const auto count = std::count(surface.reach.begin(), surface.reach.end(), 0.0f);
        ui::hint(trf("{} points, {} held", surface.points.size(), count).c_str());
    }

    // The stroke is over: into the .softbody file, as one undo step.
    void endStroke() {
        const bool was = stroking_;
        stroking_ = false;
        if (touched_ && surface_.entity != kInvalidEntity) {
            touched_ = false;
            if (SoftBody* s = paintable(surface_.entity)) {
                SoftBodyPaint paint;
                paint.points.reserve(surface_.points.size());
                for (size_t i = 0; i < surface_.points.size(); ++i) paint.points.push_back({surface_.points[i], surface_.reach[i]});
                if (s->paint == 0 || !context_->assets().find(s->paint)) s->paint = createFile(surface_.entity);
                if (s->paint != 0) {
                    remember(s->paint);
                    write(s->paint, softBodyPaintJson(paint));
                }
                context_->markSceneChanged();
            }
        }
        if (was) context_->holdUndoStep(false);
    }

    uint64_t createFile(EntityId e) {
        const Name* name = context_->editWorld().get<Name>(e);
        const std::string stem = name && name->text[0] ? name->text : "Cloth";
        const fs::path folder = context_->assets().assetsDir() / "Models";
        std::error_code ec;
        fs::create_directories(folder, ec);
        fs::path file = folder / pathFromUtf8(stem + ".softbody");
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / pathFromUtf8(stem + " " + std::to_string(i) + ".softbody");
        std::string error;
        if (!writeSoftBodyPaint(file, {}, &error)) {
            logError("soft body: {}", error);
            return 0;
        }
        return context_->assets().ensure(file);
    }
    // What a file held before the first change of this session: the undo step before it goes back there.
    void remember(uint64_t id) {
        const std::string name = AssetDatabase::idToString(id);
        const AssetInfo* info = context_->assets().find(id);
        SoftBodyPaint before;
        if (files_.count(name) || !info || !readSoftBodyPaint(info->path, before, nullptr)) return;
        files_[name] = softBodyPaintJson(before);
    }
    void write(uint64_t id, const std::string& text) {
        const AssetInfo* info = context_->assets().find(id);
        SoftBodyPaint paint;
        std::string error;
        if (!info || !parseSoftBodyPaint(text, paint, &error) || !writeSoftBodyPaint(info->path, paint, &error)) {
            logError("soft body: {}", error.empty() ? "the .softbody file is gone" : error);
            return;
        }
        files_[AssetDatabase::idToString(id)] = text;
        AssetManager::instance().invalidate<SoftBodyPaint>(id);
        surface_ = {};
    }

    std::vector<std::string> layerNames_;
    std::map<std::string, std::string> files_;  // painted in this session: id -> what is in the file (undo)
    Surface surface_;
    std::shared_ptr<const SoftBodyPaint> paint_;
    std::shared_ptr<const MeshData> mesh_, built_;
    uint64_t builtMesh_ = 0;
    Brush brush_ = Brush::Hold;
    float brushSize_ = 0.1f, reach_ = 0.2f, slope_ = 0.3f;
    bool stroking_ = false, touched_ = false;
    Vec3 strokeAt_;
};

}  // namespace

std::unique_ptr<EditorPackage> createSoftBodyEditor() { return std::make_unique<SoftBodyEditor>(); }

}  // namespace me::editor
