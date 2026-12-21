// Editor part of the physics module: inspector widgets for the physics components, "Fit to
// model", collider wireframes in the scene view and the Physics page of the project settings.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/PhysicsSettings.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

constexpr const char* kModuleId = "me.physics";

class PhysicsEditor final : public EditorPackage {
public:
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        if (f.name == "layer" && (c.name == kColliderName || c.name == kCharacterControllerName)) {
            // the project's layer names (Project Settings > Physics)
            const PhysicsSettings p = context_->projectSettings().get<PhysicsSettings>();
            std::vector<std::string> names;  // rebuilt only when they change: options of other fields point into it
            for (uint32_t i = 0; i < std::max<uint32_t>(1, static_cast<uint32_t>(p.layers.size())); ++i) names.push_back(p.layerName(i));
            if (names != layerNames_) layerNames_ = std::move(names);
            out.kind = FieldWidget::Kind::Enum;
            out.options.clear();
            for (const std::string& name : layerNames_) out.options.push_back(name.c_str());
            out.tooltip = TR_NOOP("Collision layer (Project Settings > Physics > Collision layers): which other layers it collides with, and which queries find it.");
            return true;
        }
        if (c.name == kColliderName) {
            const auto shape = static_cast<ColliderShape>(reinterpret_cast<const Collider*>(data)->shape);
            if (f.name == "shape") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Box"), TR_NOOP("Sphere"), TR_NOOP("Capsule"), TR_NOOP("Mesh")};
                out.tooltip = TR_NOOP("Mesh: the model's own triangles (stairs, ramps, level geometry). Exact for static colliders; dynamic bodies collide with its convex hull.");
                return true;
            }
            // only the sizes the chosen shape uses
            const bool mesh = shape == ColliderShape::Mesh;
            if ((f.name == "size" && shape != ColliderShape::Box) || (f.name == "radius" && (shape == ColliderShape::Box || mesh)) ||
                (f.name == "height" && shape != ColliderShape::Capsule) || (f.name == "center" && mesh) || (f.name == "mesh" && !mesh)) {
                out.kind = FieldWidget::Kind::Hidden;
                return true;
            }
            if (f.name == "mesh") {
                out.tooltip = TR_NOOP("The model whose triangles collide. Empty: the entity's Model.");
                return true;
            }
            if (f.name == "trigger") {
                out.kind = FieldWidget::Kind::Checkbox;
                out.tooltip = TR_NOOP(
                    "A zone: nothing collides with it. Bodies and characters that come in and go out raise TriggerEntered / TriggerExited (server: gameplay; clients: cosmetics).");
                return true;
            }
        } else if (c.name == kRigidBodyName) {
            if (f.name == "motion") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Static"), TR_NOOP("Kinematic"), TR_NOOP("Dynamic")};
                out.tooltip = TR_NOOP(
                    "Static: never moves. Kinematic: moved by game code (doors, platforms), pushes others.\nDynamic: simulated on the server (falls, collides, can be pushed).");
                return true;
            }
            if (f.name == "lockRotation") {
                out.kind = FieldWidget::Kind::Checkbox;
                return true;
            }
        } else if (c.name == kJointName) {
            return customizeJointField(f, *reinterpret_cast<const Joint*>(data), out);
        } else if (c.name == kCharacterControllerName) {
            if (f.name == "grounded") {
                out.kind = FieldWidget::Kind::Checkbox;
                return true;
            }
            if (f.name == "maxSlope") {
                out.kind = FieldWidget::Kind::Degrees;
                return true;
            }
        }
        return false;
    }

    // Only the fields the joint's type uses; angles of hinges in degrees.
    bool customizeJointField(const FieldDesc& f, const Joint& joint, FieldWidget& out) {
        const auto type = static_cast<JointKind>(joint.type);
        const bool hinge = type == JointKind::Hinge, slider = type == JointKind::Slider, distance = type == JointKind::Distance;
        const bool limited = hinge || slider || distance;
        const bool motorized = hinge || slider;
        if (f.name == "type") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Fixed"), TR_NOOP("Hinge"), TR_NOOP("Slider"), TR_NOOP("Point"), TR_NOOP("Distance")};
            out.tooltip = TR_NOOP(
                "Fixed: welded. Hinge: turns around the axis (doors, wheels). Slider: moves along the axis (drawers, lifts).\n"
                "Point: a ball and socket (hanging lamps). Distance: keeps two points apart (ropes, chains, springs).");
            return true;
        }
        if (f.name == "connected") {  // drawn below the fields, as a list of the scene's bodies
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if ((f.name == "axis" && !(hinge || slider)) || (f.name == "connectedAnchor" && !distance) || (f.name == "limits" && !limited) ||
            ((f.name == "limitMin" || f.name == "limitMax") && (!limited || !joint.limits)) ||
            ((f.name == "spring" || f.name == "damping") && !limited) ||
            ((f.name == "motor" || f.name == "friction") && !motorized) ||
            ((f.name == "motorTarget" || f.name == "motorStrength") && (!motorized || joint.motor == static_cast<uint32_t>(JointMotor::Off))) ||
            (f.name == "breakTorque" && (type == JointKind::Point || distance))) {
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (f.name == "anchor") {
            out.tooltip = TR_NOOP("Where the bodies are joined, in this entity's space.");
            return true;
        }
        if (f.name == "axis") {
            out.tooltip = hinge ? TR_NOOP("The axis it turns around, in this entity's space.") : TR_NOOP("The direction it moves along, in this entity's space.");
            return true;
        }
        if (f.name == "connectedAnchor") {
            out.tooltip = TR_NOOP("The point on the connected body, in its space (in world space when connected to the world).");
            return true;
        }
        if (f.name == "limits" || f.name == "collideConnected" || f.name == "broken") {
            out.kind = FieldWidget::Kind::Checkbox;
            if (f.name == "limits") out.tooltip = TR_NOOP("Limit how far it turns or slides (Distance: how short and long it gets), from where it starts.");
            if (f.name == "collideConnected") out.tooltip = TR_NOOP("The two joined bodies collide with each other (otherwise they pass through each other).");
            if (f.name == "broken") out.tooltip = TR_NOOP("Set when the joint broke during play. Untick to join the bodies again where they are.");
            return true;
        }
        if ((f.name == "limitMin" || f.name == "limitMax") && hinge) {
            out.kind = FieldWidget::Kind::Degrees;
            out.tooltip = f.name == "limitMin" ? TR_NOOP("-180 .. 0 degrees from the start pose.") : TR_NOOP("0 .. 180 degrees from the start pose.");
            return true;
        }
        if (f.name == "limitMin" || f.name == "limitMax") {
            out.tooltip = slider ? TR_NOOP("Meters from the start position (minimum <= 0 <= maximum).") : TR_NOOP("Length in meters.");
            return true;
        }
        if (f.name == "spring") {
            out.tooltip = TR_NOOP("Hz. 0: hard limits. Above 0 the limits (Distance: the length) are a spring.");
            return true;
        }
        if (f.name == "motor") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Off"), TR_NOOP("Velocity"), TR_NOOP("Position")};
            out.tooltip = TR_NOOP("Velocity: keeps turning (rad/s) or sliding (m/s). Position: goes to an angle (rad) or position (m) and holds it.");
            return true;
        }
        if (f.name == "motorStrength") {
            out.tooltip = TR_NOOP("Maximum torque (N·m) or force (N). A weak motor can be pushed back.");
            return true;
        }
        if (f.name == "breakForce" || f.name == "breakTorque") {
            out.tooltip = TR_NOOP("The joint breaks above this force (N) / torque (N·m), with a JointBroken event. 0: never.");
            return true;
        }
        if (f.name == "position") {
            out.readOnly = true;
            out.tooltip = TR_NOOP("During play: the hinge's angle (rad), the slider's position or the distance's length (m).");
            return true;
        }
        return false;
    }

    static std::string entityLabel(const World& world, EntityId e) {
        if (const Name* name = world.get<Name>(e); name && name->text[0]) return std::string(name->text);
        return trf("Entity {}", e);
    }

    // What the joint connects to: the world or another body of the scene.
    bool drawJointExtras(World& world, EntityId e) {
        Joint* joint = world.get<Joint>(e);
        if (!joint) return false;
        bool changed = false;
        if (!world.get<Collider>(e) || !world.get<RigidBody>(e))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a Collider and a RigidBody (the body that is joined)."));
        const bool toWorld = joint->connected == kInvalidEntity;
        const std::string current = toWorld ? std::string(tr("The world")) : world.alive(joint->connected) ? entityLabel(world, joint->connected)
                                                                                                             : trf("Entity {} (missing)", joint->connected);
        if (ImGui::BeginCombo(tr("Connected to"), current.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("The world"), toWorld)) {
                joint->connected = kInvalidEntity;
                changed = true;
            }
            for (EntityId other : world.entitiesWith(world.registry().idOf(kColliderName))) {
                if (other == e || world.get<Collider>(other)->trigger) continue;
                ImGui::PushID(static_cast<int>(other));
                if (ImGui::Selectable(entityLabel(world, other).c_str(), other == joint->connected)) {
                    joint->connected = other;
                    changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The body this one is joined to (it needs a Collider). The world: held in place."));
        if (!toWorld && world.alive(joint->connected) && !world.get<Collider>(joint->connected))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The connected entity has no Collider: the joint waits for one."));
        return changed;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name == kJointName) return drawJointExtras(world, e);
        if (c.name == kRigidBodyName && !world.get<Collider>(e)) {
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a Collider (the shape that collides)."));
            return false;
        }
        if (c.name != kColliderName) return false;
        if (const Collider* col = world.get<Collider>(e); col && col->shape == static_cast<uint32_t>(ColliderShape::Mesh)) {
            const Model* model = world.get<Model>(e);
            const uint64_t asset = col->mesh ? col->mesh : model ? model->mesh : 0;
            std::error_code ec;
            if (!asset) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No mesh: pick one, or give the entity a Model."));
            else if (!std::filesystem::exists(context_->assets().importedPath(asset, ".col"), ec))
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("This model has no collision mesh yet: reimport it (a 1 m box collides until then)."));
            return false;
        }
        // Size the collider from the model's bounds (in the model's own space; Transform.scale is
        // applied on top by physics, like for the mesh).
        const Model* model = world.get<Model>(e);
        if (!model || !model->mesh) return false;
        render::SceneRenderer& renderer = context_->renderer();
        const auto handle = renderer.meshFor(model->mesh);
        ImGui::BeginDisabled(handle == render::SceneRenderer::kMeshNone || handle == render::SceneRenderer::kMeshLoading || renderer.isErrorMesh(handle));
        bool clicked = ui::button(tr("Fit to model"));
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("Sets the size and center from the model's bounds."));
        if (!clicked) return false;
        return fitToModel(*model, *world.get<Collider>(e));
    }

    // Size and center of a collider from the model's bounds (false when the mesh is not loaded).
    bool fitToModel(const Model& model, Collider& col) {
        render::SceneRenderer& renderer = context_->renderer();
        const auto mesh = renderer.meshFor(model.mesh);
        if (!model.mesh || mesh == render::SceneRenderer::kMeshNone || mesh == render::SceneRenderer::kMeshLoading || renderer.isErrorMesh(mesh)) return false;
        Vec3 mn, mx;
        renderer.meshBounds(mesh, mn, mx);
        Vec3 size{mx.x - mn.x, mx.y - mn.y, mx.z - mn.z};
        col.center = {(mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f, (mn.z + mx.z) * 0.5f};
        switch (static_cast<ColliderShape>(col.shape)) {
            case ColliderShape::Sphere: col.radius = 0.5f * std::max({size.x, size.y, size.z}); break;
            case ColliderShape::Capsule:
                col.radius = 0.5f * std::max(size.x, size.z);
                col.height = std::max(size.y, 2.0f * col.radius);
                break;
            default: col.size = size; break;
        }
        return true;
    }

    // Tools for AI assistants (MCP).
    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "physics_make_physical",
            .title = "Add physics to an entity",
            .description =
                "Gives an entity of the edited scene a Collider (box, sphere or capsule, sized from its model unless told "
                "otherwise) and optionally a RigidBody: 'static' (walls, ground: never moves), 'kinematic' (moved by game code), "
                "'dynamic' (falls and collides, simulated on the server); trigger = true makes it a zone (TriggerEntered / TriggerExited events). "
                "One undo step. For finer control set the Collider / "
                "RigidBody fields with scene_update_entity.",
            .input = ToolSchema()
                         .integer("id", "Entity id", true)
                         .choice("shape", "Collider shape (default box)", {"box", "sphere", "capsule"})
                         .choice("body", "Rigid body (default: none, which collides like static)", {"none", "static", "kinematic", "dynamic"})
                         .number("mass", "kg for dynamic bodies (default: from the volume)")
                         .boolean("fitToModel", "Size the collider from the model (default true)")
                         .boolean("trigger", "A zone instead of a solid collider: nothing collides with it, entries and exits raise TriggerEntered / TriggerExited (default false)")
                         .string("layer", "Collision layer by name (Project Settings > Physics > Collision layers; default: Default)"),
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                    World& world = context_->editWorld();
                    const auto e = static_cast<EntityId>(args.integer("id"));
                    if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                    const std::string shape = args.string("shape", "box");
                    const std::string body = args.string("body", "none");
                    uint32_t layer = 0;
                    if (args.has("layer")) {
                        const PhysicsSettings p = context_->projectSettings().get<PhysicsSettings>();
                        const std::string want = args.string("layer");
                        layer = PhysicsSettings::kMaxLayers;
                        for (uint32_t i = 0; i < PhysicsSettings::kMaxLayers && layer == PhysicsSettings::kMaxLayers; ++i)
                            if (p.layerName(i) == want) layer = i;
                        if (layer == PhysicsSettings::kMaxLayers) throw ToolError("No collision layer named '" + want + "' (Project Settings > Physics).");
                    }
                    Collider* col = world.add<Collider>(e);
                    col->shape = static_cast<uint32_t>(shape == "sphere" ? ColliderShape::Sphere : shape == "capsule" ? ColliderShape::Capsule : ColliderShape::Box);
                    col->trigger = args.boolean("trigger", false) ? 1u : 0u;
                    col->layer = layer;
                    bool fitted = false;
                    if (args.boolean("fitToModel", true))
                        if (const Model* model = world.get<Model>(e)) fitted = fitToModel(*model, *col);
                    if (body != "none") {
                        RigidBody* rb = world.add<RigidBody>(e);
                        rb->motion = static_cast<uint32_t>(body == "static" ? BodyMotion::Static : body == "kinematic" ? BodyMotion::Kinematic : BodyMotion::Dynamic);
                        if (args.has("mass")) rb->mass = static_cast<float>(std::max(0.0, args.number("mass")));
                    } else {
                        world.remove(context_->registry().idOf(kRigidBodyName), e);
                    }
                    context_->markSceneChanged();
                    nlohmann::json out{{"id", e}, {"collider", shape}, {"fittedToModel", fitted}, {"body", body}, {"trigger", col->trigger != 0}};
                    if (!fitted) out["note"] = "Not fitted to a model (no Model, or its mesh is not loaded): default size 1 m.";
                    return ToolResult::json(out);
                },
        });
        tools.add({
            .name = "physics_show_colliders",
            .title = "Show colliders",
            .description = "Draws the collision shapes of all entities in the scene view (otherwise only the selected one's), "
                           "e.g. before view_screenshot to check them.",
            .input = ToolSchema().boolean("show", "On or off", true),
            .readOnly = true,
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    context_->packageSettings(kModuleId)["showAllColliders"] = args.boolean("show", true);
                    context_->saveEditorSettings();
                    return ToolResult::text(args.boolean("show", true) ? "Colliders are shown." : "Colliders are hidden.");
                },
        });
        registerJointTool(tools);
    }

    void registerJointTool(ToolRegistry& tools) {
        tools.add({
            .name = "physics_add_joint",
            .title = "Join two bodies",
            .description =
                "Gives an entity of the edited scene a Joint: its body (Collider + RigidBody, added as a dynamic body when missing) "
                "is joined to another entity's body or to the world. 'fixed' welds, 'hinge' turns around axis through anchor (doors), "
                "'slider' moves along axis (drawers), 'point' is a ball and socket (lamps), 'distance' keeps anchor and connectedAnchor "
                "apart (ropes). The pose in the scene is angle / position 0. Limits: radians for hinges (min -pi..0, max 0..pi), meters "
                "otherwise. One undo step; set other Joint fields (spring, friction, breakForce) with scene_update_entity.",
            .input = ToolSchema()
                         .integer("id", "Entity id of the joined body", true)
                         .choice("type", "Joint type", {"fixed", "hinge", "slider", "point", "distance"}, true)
                         .integer("connected", "Entity id of the other body (default: the world)")
                         .vec3("anchor", "Where they are joined, in the entity's space (default 0, 0, 0)")
                         .vec3("axis", "Hinge / slider axis in the entity's space (default 0, 1, 0)")
                         .vec3("connectedAnchor", "Distance: the point on the connected body (its space), or in world space without one")
                         .number("limitMin", "Lower limit (sets limits on together with limitMax)")
                         .number("limitMax", "Upper limit")
                         .choice("motor", "Motor of a hinge or slider (default off)", {"off", "velocity", "position"})
                         .number("motorTarget", "rad/s or m/s (velocity), rad or m (position)")
                         .number("motorStrength", "Max torque (N·m) / force (N) of the motor (default 1000)")
                         .number("breakForce", "Newtons above which it breaks (default 0: never)"),
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                    World& world = context_->editWorld();
                    const auto e = static_cast<EntityId>(args.integer("id"));
                    if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                    Joint joint;
                    const std::string type = args.string("type", "hinge");
                    const std::vector<std::string> types{"fixed", "hinge", "slider", "point", "distance"};
                    joint.type = static_cast<uint32_t>(std::find(types.begin(), types.end(), type) - types.begin());
                    if (joint.type >= types.size()) throw ToolError("Unknown joint type '" + type + "'.");
                    if (args.has("connected")) {
                        joint.connected = static_cast<EntityId>(args.integer("connected"));
                        if (joint.connected == e) throw ToolError("An entity cannot be joined to itself.");
                        if (joint.connected != kInvalidEntity && !world.alive(joint.connected))
                            throw ToolError("No entity " + std::to_string(joint.connected) + " to connect to.");
                    }
                    joint.anchor = args.vec3("anchor", {});
                    joint.axis = args.vec3("axis", {0, 1, 0});
                    joint.connectedAnchor = args.vec3("connectedAnchor", {});
                    if (args.has("limitMin") || args.has("limitMax")) {
                        joint.limits = 1;
                        joint.limitMin = static_cast<float>(args.number("limitMin", 0.0));
                        joint.limitMax = static_cast<float>(args.number("limitMax", 0.0));
                    }
                    const std::string motor = args.string("motor", "off");
                    joint.motor = static_cast<uint32_t>(motor == "velocity" ? JointMotor::Velocity : motor == "position" ? JointMotor::Position : JointMotor::Off);
                    joint.motorTarget = static_cast<float>(args.number("motorTarget", 0.0));
                    joint.motorStrength = static_cast<float>(args.number("motorStrength", 1000.0));
                    joint.breakForce = static_cast<float>(std::max(0.0, args.number("breakForce", 0.0)));
                    nlohmann::json out{{"id", e}, {"type", type}, {"connected", joint.connected}};
                    if (!world.get<Collider>(e)) {
                        *world.add<Collider>(e) = Collider{};
                        out["addedCollider"] = true;
                    }
                    if (!world.get<RigidBody>(e)) {
                        *world.add<RigidBody>(e) = RigidBody{};
                        out["addedRigidBody"] = "dynamic";
                    }
                    *world.add<Joint>(e) = joint;
                    if (joint.connected != kInvalidEntity && !world.get<Collider>(joint.connected))
                        out["note"] = "The connected entity has no Collider: the joint waits until it has one (physics_make_physical).";
                    context_->markSceneChanged();
                    return ToolResult::json(out);
                },
        });
    }

    void drawMenu(Menu menu) override {
        if (menu != Menu::Gizmos) return;
        bool all = showAll();
        if (ImGui::MenuItem(tr("Show all colliders"), nullptr, &all)) {
            context_->packageSettings(kModuleId)["showAllColliders"] = all;
            context_->saveEditorSettings();
        }
    }

    void drawSceneOverlay(const SceneOverlay& view) override;
    void drawJoint(const SceneOverlay& view, World& world, EntityId e, bool selected);

    std::vector<std::string> settingsPages() const override { return {"Physics"}; }

    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Physics") return false;
        PhysicsSettings p = settings.get<PhysicsSettings>();
        bool changed = false;
        ImGui::TextWrapped("%s", tr("Used by the server and by client-side prediction. Changes apply the next time you press Play (and in new game builds)."));
        ImGui::Spacing();
        changed |= ImGui::DragFloat3(tr("Gravity (m/s²)"), &p.gravity.x, 0.05f, -10000.0f, 10000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        changed |= ImGui::DragFloat(tr("Simulation rate (Hz)"), &p.simulationRate, 1.0f, 10.0f, 1000.0f, "%.0f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Collision steps per second. Higher is more precise (fast objects) and costs more CPU."));
        int maxBodies = static_cast<int>(p.maxBodies);
        if (ImGui::DragInt(tr("Max bodies (server)"), &maxBodies, 64.0f, 256, 1 << 22)) {
            p.maxBodies = static_cast<uint32_t>(std::max(256, maxBodies));
            changed = true;
        }
        changed |= ui::dragFloat(tr("Character push strength (N)"), &p.characterPushStrength, 5.0f, 0.0f, 1.0e9f, "%.1f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How hard characters push dynamic bodies (crates, barrels)."));
        changed |= drawLayers(p);
        ImGui::Spacing();
        if (ui::button(tr("Reset to defaults"))) {
            p = PhysicsSettings{};
            changed = true;
        }
        if (changed) settings.set(p);
        return changed;
    }

    // Collision layers: names (C#: PhysicsLayers.<Name>) and the matrix of who collides with whom.
    bool drawLayers(PhysicsSettings& p) {
        bool changed = false;
        ImGui::SeparatorText(tr("Collision layers"));
        ImGui::TextWrapped("%s", tr("Colliders and characters pick a layer; queries (Raycast, OverlapSphere, SphereCast) take a mask. "
                                    "C# gets the names as PhysicsLayers.<Name>. Unticked pairs pass through each other."));
        for (size_t i = 0; i < p.layers.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%s", p.layers[i].c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%2zu", i);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::InputTextWithHint("##name", tr("(unused)"), buf, sizeof(buf))) {
                p.layers[i] = buf;
                changed = true;
            }
            int same = 0;
            for (const std::string& other : p.layers) same += !p.layers[i].empty() && other == p.layers[i];
            if (same > 1) {
                ImGui::SameLine();
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("same name twice"));
            }
            ImGui::PopID();
        }
        ImGui::BeginDisabled(p.layers.size() >= PhysicsSettings::kMaxLayers);
        if (ui::button(tr("Add layer"))) {
            p.layers.push_back("Layer" + std::to_string(p.layers.size()));
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(p.layers.size() <= 1);
        if (ui::button(tr("Remove last"))) {
            const uint32_t last = static_cast<uint32_t>(p.layers.size() - 1);
            for (uint32_t b = 0; b < PhysicsSettings::kMaxLayers; ++b) p.setCollides(last, b, true);  // a fresh layer later collides with all
            p.layers.pop_back();
            changed = true;
        }
        ImGui::EndDisabled();

        // the matrix: rows top to bottom, columns right to left, each pair once
        const int n = static_cast<int>(p.layers.size());
        if (n > 0 && ImGui::BeginTable("##matrix", n + 1, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV)) {
            ImGui::TableSetupColumn("");
            for (int c = n - 1; c >= 0; --c) ImGui::TableSetupColumn(p.layerName(static_cast<uint32_t>(c)).c_str(), ImGuiTableColumnFlags_AngledHeader);
            ImGui::TableAngledHeadersRow();
            for (int r = 0; r < n; ++r) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.layerName(static_cast<uint32_t>(r)).c_str());
                for (int c = n - 1; c >= 0; --c) {
                    ImGui::TableNextColumn();
                    if (c < r) continue;
                    ImGui::PushID(r * 64 + c);
                    bool on = p.collides(static_cast<uint32_t>(r), static_cast<uint32_t>(c));
                    if (ImGui::Checkbox("##pair", &on)) {
                        p.setCollides(static_cast<uint32_t>(r), static_cast<uint32_t>(c), on);
                        changed = true;
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", trf("{} and {}", p.layerName(static_cast<uint32_t>(r)), p.layerName(static_cast<uint32_t>(c))).c_str());
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
        return changed;
    }

private:
    // Edges of a mesh collider's triangles (pairs of points), for the wireframe; read again when
    // the collision file changes.
    struct CollisionEdges {
        std::filesystem::file_time_type stamp{};
        std::vector<Vec3> points;
    };
    const CollisionEdges& collisionEdges(uint64_t asset) {
        static const CollisionEdges none;
        if (!asset) return none;
        const std::filesystem::path file = context_->assets().importedPath(asset, ".col");
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(file, ec);
        if (ec) return none;
        CollisionEdges& edges = edges_[asset];
        if (edges.stamp == stamp && !edges.points.empty()) return edges;
        edges = {stamp, {}};
        CollisionMesh mesh;
        if (!readCollisionMesh(file, mesh)) return edges;
        // only edges where the surface bends (or ends): no diagonals across flat quads
        std::map<std::pair<uint32_t, uint32_t>, std::vector<Vec3>> normals;
        for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const Vec3 p0 = mesh.vertices[mesh.indices[i]], p1 = mesh.vertices[mesh.indices[i + 1]], p2 = mesh.vertices[mesh.indices[i + 2]];
            const Vec3 n = render::normalize(render::cross(p1 - p0, p2 - p0));
            for (int k = 0; k < 3; ++k) {
                uint32_t a = mesh.indices[i + k], b = mesh.indices[i + (k + 1) % 3];
                if (a > b) std::swap(a, b);
                if (a != b) normals[{a, b}].push_back(n);
            }
        }
        for (const auto& [edge, ns] : normals) {
            if (ns.size() == 2 && render::dot(ns[0], ns[1]) > 0.999f) continue;
            edges.points.push_back(mesh.vertices[edge.first]);
            edges.points.push_back(mesh.vertices[edge.second]);
        }
        return edges;
    }
    std::unordered_map<uint64_t, CollisionEdges> edges_;
    std::vector<std::string> layerNames_;  // what the layer fields' options point into

    bool showAll() const {
        const auto& s = context_->packageSettings(kModuleId);
        return s.is_object() && s.value("showAllColliders", false);
    }
};

void PhysicsEditor::drawSceneOverlay(const SceneOverlay& view) {
    World* world = view.world;
    if (!world) return;
    const ComponentRegistry& reg = world->registry();
    const ComponentId transformId = reg.idOf(kTransformName);
    const ComponentId colliderId = reg.idOf(kColliderName);
    const ComponentId bodyId = reg.idOf(kRigidBodyName);
    const ComponentId characterId = reg.idOf(kCharacterControllerName);
    if (transformId == kInvalidComponent || colliderId == kInvalidComponent) return;
    ClientHost* viewer = view.playing ? context_->viewedClient() : nullptr;
    const ComponentId modelId = reg.idOf(kModelName);

    auto drawEntity = [&](EntityId e) {
        Transform t = *static_cast<const Transform*>(world->get(transformId, e));
        if (viewer) viewer->sampleTransform(e, t);
        float r[3][3];
        render::rotationMatrix(t.rotation, r);
        auto toWorld = [&](Vec3 v) {  // v: local, already scaled
            return Vec3{t.position.x + r[0][0] * v.x + r[0][1] * v.y + r[0][2] * v.z, t.position.y + r[1][0] * v.x + r[1][1] * v.y + r[1][2] * v.z,
                        t.position.z + r[2][0] * v.x + r[2][1] * v.y + r[2][2] * v.z};
        };
        auto line = [&](Vec3 a, Vec3 b, ImU32 color) { view.line(toWorld(a), toWorld(b), color); };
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

        const bool selectedOne = e == view.selected;
        if (const auto* cc = characterId != kInvalidComponent ? static_cast<const CharacterController*>(world->get(characterId, e)) : nullptr) {
            capsule({0, 0.5f * std::max(cc->height, 2.0f * cc->radius), 0}, cc->radius, std::max(cc->height, 2.0f * cc->radius),
                    ui::overlayColor(ui::Hue::Cyan, selectedOne ? 1.0f : 0.6f));
            return;
        }
        const auto* c = static_cast<const Collider*>(world->get(colliderId, e));
        if (!c) return;
        const auto* rb = bodyId != kInvalidComponent ? static_cast<const RigidBody*>(world->get(bodyId, e)) : nullptr;
        ImU32 color = ui::overlayColor(ui::Hue::Green);                                                                // static
        if (rb && rb->motion == static_cast<uint32_t>(BodyMotion::Dynamic)) color = ui::overlayColor(ui::Hue::Blue);    // dynamic
        if (rb && rb->motion == static_cast<uint32_t>(BodyMotion::Kinematic)) color = ui::overlayColor(ui::Hue::Orange);   // kinematic
        if (c->trigger) color = ui::overlayColor(ui::Hue::Magenta);                                                         // zone
        if (!selectedOne) color = (color & 0x00FFFFFFu) | (150u << 24);
        const Vec3 s = t.scale;
        const Vec3 center{c->center.x * s.x, c->center.y * s.y, c->center.z * s.z};
        switch (static_cast<ColliderShape>(c->shape)) {
            case ColliderShape::Mesh: {
                uint64_t asset = c->mesh;
                if (!asset && modelId != kInvalidComponent)
                    if (const auto* model = static_cast<const Model*>(world->get(modelId, e))) asset = model->mesh;
                const CollisionEdges& edges = collisionEdges(asset);
                for (size_t i = 0; i + 1 < edges.points.size(); i += 2) {
                    const Vec3 a = edges.points[i], b = edges.points[i + 1];
                    line({a.x * s.x, a.y * s.y, a.z * s.z}, {b.x * s.x, b.y * s.y, b.z * s.z}, color);
                }
                break;
            }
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

    // joints: the selected entity's, and every joint while all colliders are shown
    if (const ComponentId jointId = reg.idOf(kJointName); jointId != kInvalidComponent) {
        if (showAll()) {
            for (EntityId e : world->entitiesWith(jointId)) drawJoint(view, *world, e, e == view.selected);
        } else if (view.selected != kInvalidEntity && world->alive(view.selected) && world->has(jointId, view.selected)) {
            drawJoint(view, *world, view.selected, true);
        }
    }

    if (showAll()) {
        for (EntityId e : world->entitiesWith(colliderId)) drawEntity(e);
        if (characterId != kInvalidComponent)
            for (EntityId e : world->entitiesWith(characterId))
                if (!world->has(colliderId, e)) drawEntity(e);
        return;
    }
    // Collision-only entities (no model) are invisible otherwise: always show their outline.
    for (EntityId e : world->entitiesWith(colliderId))
        if (e != view.selected && (modelId == kInvalidComponent || !world->has(modelId, e))) drawEntity(e);
    if (view.selected != kInvalidEntity && world->alive(view.selected) && world->has(transformId, view.selected)) drawEntity(view.selected);
}

// A joint in the scene view: its anchor, its axis with the range the limits allow (an arc for a hinge, a bar for a
// slider), and a line to what it is connected to. Red once broken.
void PhysicsEditor::drawJoint(const SceneOverlay& view, World& world, EntityId e, bool selected) {
    const Joint* joint = world.get<Joint>(e);
    const Transform* t = world.get<Transform>(e);
    if (!joint || !t) return;
    Transform shown = *t;
    if (ClientHost* viewer = view.playing ? context_->viewedClient() : nullptr) viewer->sampleTransform(e, shown);
    const Quat r = normalize(shown.rotation);
    auto scaled = [](Vec3 v, Vec3 s) { return Vec3{v.x * s.x, v.y * s.y, v.z * s.z}; };
    const Vec3 anchor = shown.position + rotate(r, scaled(joint->anchor, shown.scale));
    ImU32 color = joint->broken ? ui::overlayColor(ui::Hue::Red) : ui::overlayColor(ui::Hue::Yellow);
    if (!selected) color = (color & 0x00FFFFFFu) | (150u << 24);

    // the anchor: a small cross
    const float k = 0.08f;
    view.line(anchor - Vec3{k, 0, 0}, anchor + Vec3{k, 0, 0}, color, 2.0f);
    view.line(anchor - Vec3{0, k, 0}, anchor + Vec3{0, k, 0}, color, 2.0f);
    view.line(anchor - Vec3{0, 0, k}, anchor + Vec3{0, 0, k}, color, 2.0f);

    const auto type = static_cast<JointKind>(joint->type);
    const Vec3 axisLocal = lengthSq(joint->axis) > 1e-12f ? normalize(joint->axis) : Vec3{0, 1, 0};
    const Vec3 axis = rotate(r, axisLocal);
    if (type == JointKind::Hinge) {
        view.line(anchor - axis * 0.5f, anchor + axis * 0.5f, color, 2.0f);
        // the range it may turn through, in the plane across the axis (all the way round without limits)
        const Vec3 other = std::abs(axisLocal.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        const Vec3 u = rotate(r, normalize(cross(axisLocal, other)));
        const Vec3 v = cross(axis, u);
        const float from = joint->limits ? std::clamp(joint->limitMin, -3.1415927f, 0.0f) : -3.1415927f;
        const float to = joint->limits ? std::clamp(joint->limitMax, 0.0f, 3.1415927f) : 3.1415927f;
        const float radius = 0.35f;
        const int n = 32;
        Vec3 prev{};
        for (int i = 0; i <= n; ++i) {
            const float a = from + (to - from) * static_cast<float>(i) / n;
            const Vec3 p = anchor + u * (std::cos(a) * radius) + v * (std::sin(a) * radius);
            if (i) view.line(prev, p, color);
            prev = p;
        }
        if (joint->limits) {
            view.line(anchor, anchor + u * (std::cos(from) * radius) + v * (std::sin(from) * radius), color);
            view.line(anchor, anchor + u * (std::cos(to) * radius) + v * (std::sin(to) * radius), color);
        }
    } else if (type == JointKind::Slider) {
        const float lo = joint->limits ? std::min(0.0f, joint->limitMin) : -1.0f, hi = joint->limits ? std::max(0.0f, joint->limitMax) : 1.0f;
        view.line(anchor + axis * lo, anchor + axis * hi, color, 2.0f);
        const Vec3 other = std::abs(axisLocal.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        const Vec3 across = rotate(r, normalize(cross(axisLocal, other))) * 0.1f;
        if (joint->limits)
            for (float d : {lo, hi}) view.line(anchor + axis * d - across, anchor + axis * d + across, color, 2.0f);
    }

    // what it is connected to: the connected anchor (Distance), else the connected entity's origin; nothing for the world
    Vec3 target;
    bool hasTarget = false;
    if (joint->connected != kInvalidEntity && world.alive(joint->connected)) {
        if (const Transform* ct = world.get<Transform>(joint->connected)) {
            Transform other = *ct;
            if (ClientHost* viewer = view.playing ? context_->viewedClient() : nullptr) viewer->sampleTransform(joint->connected, other);
            target = type == JointKind::Distance ? other.position + rotate(normalize(other.rotation), scaled(joint->connectedAnchor, other.scale)) : other.position;
            hasTarget = true;
        }
    } else if (type == JointKind::Distance) {
        target = joint->connectedAnchor;
        hasTarget = true;
    }
    if (hasTarget) view.line(anchor, target, color, type == JointKind::Distance ? 2.0f : 1.0f);
}

}  // namespace

std::unique_ptr<EditorPackage> createPhysicsEditor() { return std::make_unique<PhysicsEditor>(); }

}  // namespace me::editor
