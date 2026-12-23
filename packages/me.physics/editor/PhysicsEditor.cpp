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

#include "VehicleEditor.h"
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

#include "SplineEditor.h"

namespace me::editor {

namespace {

constexpr const char* kModuleId = "me.physics";

class PhysicsEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        splines_.attach(context);
    }
    void registerPaletteTools(ScenePalette& palette) override { splines_.registerPaletteTool(palette); }
    void sceneTool(SceneToolInput& view) override { splines_.sceneTool(view); }
    void onPlayStarted() override { splines_.end(); }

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
        if (c.name == kSplineName) return splines_.customizeSplineField(f, out);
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
            if (f.name == "ignore") {
                out.kind = FieldWidget::Kind::Hidden;  // drawn below the fields
                return true;
            }
            if (f.name == "internal") {
                if (reinterpret_cast<const Collider*>(data)->ignore == kInvalidEntity) out.kind = FieldWidget::Kind::Hidden;
                else out.kind = FieldWidget::Kind::Checkbox;
                out.tooltip = TR_NOOP("Collides only with colliders that ignore the same entity; no query or zone finds it.");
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
            if (f.name == "minInertia") {
                out.tooltip = TR_NOOP("kg·m². Above 0: at least this hard to turn about every axis. Calms thin bodies in chains of stiff joints (ropes, ragdolls).");
                return true;
            }
            return customizeBodyField(f, *reinterpret_cast<const RigidBody*>(data), out);
        } else if (c.name == kPhysicsSurfaceName) {
            return customizeSurfaceField(f, out);
        } else if (c.name == kJointName) {
            return customizeJointField(f, *reinterpret_cast<const Joint*>(data), out);
        } else if (customizeVehicleField(c, f, data, out)) {
            return true;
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

    // How a body moves and what the solver spends on it: only what dynamic bodies use is shown for them alone.
    bool customizeBodyField(const FieldDesc& f, const RigidBody& body, FieldWidget& out) {
        if (f.name == "reportContacts") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.tooltip = TR_NOOP("The server raises CollisionStarted / CollisionEnded for what this body touches: impact sounds, damage, things that break.");
            return true;
        }
        if (f.name == "lockAxes") {
            out.kind = FieldWidget::Kind::Hidden;  // six checkboxes below the fields
            return true;
        }
        struct Dynamic {
            const char* field;
            FieldWidget::Kind kind;
            const char* tooltip;
            const char* header;
        };
        static constexpr FieldWidget::Kind kNumber = FieldWidget::Kind::Default, kTick = FieldWidget::Kind::Checkbox;
        static const Dynamic fields[] = {
            {"angularVelocity", kNumber, TR_NOOP("rad/s around the world's axes: how it spins when the scene starts."), nullptr},
            {"continuous", kTick,
             TR_NOOP("Continuous collision detection: swept along its path, so it does not fly through thin walls. For small, fast things (bullets, balls); costs more."), TR_NOOP("Simulation")},
            {"centerOfMass", kNumber, TR_NOOP("Moves the center of mass from where the shape has it, in the entity's space. A low one keeps vehicles and boats upright."), nullptr},
            {"inertiaScale", kNumber, TR_NOOP("Times the shape's moment of inertia: above 1 harder to turn, below 1 easier."), nullptr},
            {"maxSpeed", kNumber, TR_NOOP("The highest speed (m/s). 0: no limit."), nullptr},
            {"maxAngularSpeed", kNumber, TR_NOOP("The highest turning speed (rad/s). 0: no limit. Raise it for fast wheels and propellers."), nullptr},
            {"allowSleep", kTick, TR_NOOP("Falls asleep when it comes to rest and costs nothing until something touches it."), nullptr},
            {"gyroscopic", kTick, TR_NOOP("Long and flat bodies tumble in flight as real ones do (a thrown hammer, a spinning top)."), nullptr},
            {"smoothContacts", kTick, TR_NOOP("No bumps at the inner edges of a mesh floor, for rolling balls and sliding pucks. Costs more."), nullptr},
            {"iterations", kNumber, TR_NOOP("Solver passes over the speeds of this body and what it touches. 0: Project Settings > Physics. More for high stacks and heavy things on light ones."), nullptr},
            {"positionIterations", kNumber, TR_NOOP("Solver passes that push it apart from what it sank into. 0: Project Settings > Physics."), nullptr},
        };
        for (const Dynamic& d : fields) {
            if (f.name != d.field) continue;
            if (body.motion != static_cast<uint32_t>(BodyMotion::Dynamic)) {
                out.kind = FieldWidget::Kind::Hidden;
                return true;
            }
            out.kind = d.kind;
            out.tooltip = d.tooltip;
            if (d.header) out.header = d.header;
            return true;
        }
        return false;
    }

    static bool customizeSurfaceField(const FieldDesc& f, FieldWidget& out) {
        if (f.name == "friction") {
            out.tooltip = TR_NOOP("0: ice, 0.5: default, 1: rubber. In place of the RigidBody's friction.");
            return true;
        }
        if (f.name == "restitution") {
            out.tooltip = TR_NOOP("Bounciness: 0 none, 1 keeps all its speed. In place of the RigidBody's restitution.");
            return true;
        }
        if (f.name == "frictionCombine" || f.name == "restitutionCombine") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Default"), TR_NOOP("Average"), TR_NOOP("Minimum"), TR_NOOP("Multiply"), TR_NOOP("Maximum")};
            out.tooltip = TR_NOOP("How the values of two touching surfaces make one. Ice: Minimum (slippery whatever lies on it), rubber: Maximum. When the two differ, the later one in this list is used.");
            return true;
        }
        if (f.name == "velocity") {
            out.header = TR_NOOP("Moving surface");
            out.tooltip = TR_NOOP("m/s in the entity's own space: the surface carries along what lies on it while the entity stands still (a conveyor belt).");
            return true;
        }
        if (f.name == "spin") {
            out.tooltip = TR_NOOP("rad/s around the entity's origin: carries what lies on it around (a turntable: Y).");
            return true;
        }
        if (f.name == "oneWay") {
            out.header = TR_NOOP("One-way platform");
            out.tooltip = TR_NOOP("The direction, in the entity's own space, in which things pass through it; from the other side they land on it. Y: a platform to jump up through. Zero: solid.");
            return true;
        }
        return false;
    }

    // Only the fields the joint's type uses; angles in degrees.
    bool customizeJointField(const FieldDesc& f, const Joint& joint, FieldWidget& out) {
        const auto type = static_cast<JointKind>(joint.type);
        const bool hinge = type == JointKind::Hinge, slider = type == JointKind::Slider, distance = type == JointKind::Distance;
        const bool cone = type == JointKind::Cone, six = type == JointKind::SixDof, gear = type == JointKind::Gear, pulley = type == JointKind::Pulley;
        const bool rack = type == JointKind::RackAndPinion, couples = gear || rack;  // of two other joints
        const bool path = type == JointKind::Path;
        const bool limited = hinge || slider || distance || cone || pulley || path;
        const bool posed = cone || six;  // the motor turns it to a pose instead of an angle
        const bool motorized = hinge || slider || path || posed;
        const bool driven = motorized && joint.motor != static_cast<uint32_t>(JointMotor::Off), holds = driven && joint.motor == static_cast<uint32_t>(JointMotor::Position);
        if (f.name == "type") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Fixed"), TR_NOOP("Hinge"),  TR_NOOP("Slider"), TR_NOOP("Point"), TR_NOOP("Distance"),
                           TR_NOOP("Cone"),  TR_NOOP("Six degrees of freedom"), TR_NOOP("Gear"), TR_NOOP("Pulley"), TR_NOOP("Rack and pinion"),
                           TR_NOOP("Path")};
            out.tooltip = TR_NOOP(
                "Fixed: welded. Hinge: turns around the axis (doors, wheels). Slider: moves along the axis (drawers, lifts).\n"
                "Point: a ball and socket (hanging lamps). Distance: keeps two points apart (ropes, chains, springs).\n"
                "Cone: a ball and socket within a cone, with limited twist (ragdoll shoulders, hips, necks).\n"
                "Six degrees of freedom: every move and turn locked, limited or free.\n"
                "Gear: two hinged bodies turn together (gears, belts). Pulley: a rope over two fixed points (lifts, counterweights).\n"
                "Rack and pinion: a hinged body turns and a sliding one moves together (steering, gates).\n"
                "Path: stays on the curve of a Spline (mine carts, lifts, cable cars).");
            return true;
        }
        if (f.name == "connected" || f.name == "body" || f.name == "spline" || f.name == "freeAxes" || f.name == "motorAxes") {  // drawn below the fields
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if ((f.name == "anchor" && couples) || (f.name == "axis" && !(hinge || slider || cone || six || path)) || (f.name == "normal" && !(cone || six || path)) ||
            (f.name == "connectedAnchor" && !(distance || pulley)) || (f.name == "limits" && !limited) ||
            ((f.name == "limitMin" || f.name == "limitMax") && (!limited || !joint.limits)) ||
            ((f.name == "spring" || f.name == "damping") && !(hinge || slider || distance || six)) ||
            (f.name == "friction" && !motorized) || (f.name == "motor" && !motorized) ||
            (f.name == "motorTarget" && !(driven && !posed)) || (f.name == "motorStrength" && !driven) || (f.name == "motorTorque" && !(driven && six)) ||
            (f.name == "motorRotation" && !(holds && posed)) || (f.name == "motorPosition" && !(holds && six)) ||
            (f.name == "motorAngularVelocity" && !(driven && posed)) || (f.name == "motorVelocity" && !(driven && six)) ||
            ((f.name == "motorFrequency" || f.name == "motorDamping") && !holds) || (f.name == "hasReference" && type == JointKind::Point) ||
            ((f.name == "hasReference" || f.name == "reference") && (distance || couples || pulley || path)) || (f.name == "reference" && !joint.hasReference) ||
            (f.name == "breakForce" && gear) || (f.name == "breakTorque" && (type == JointKind::Point || distance || pulley)) ||
            (f.name == "pathTurn" && !path) || (f.name == "motorSpeed" && !(holds && !posed)) ||
            ((f.name == "coneAngle" || f.name == "coneAngle2") && !cone) || (f.name == "ratio" && !(couples || pulley)) ||
            ((f.name == "pulleyPoint" || f.name == "connectedPulleyPoint") && !pulley) ||
            ((f.name == "linearMin" || f.name == "linearMax" || f.name == "angularMin" || f.name == "angularMax") && !six)) {
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (f.name == "anchor") {
            out.tooltip = pulley ? TR_NOOP("Where the rope is tied to the body, in the body's space.")
                          : path ? TR_NOOP("The point of the body that stays on the curve (its wheels, the hook above a cabin), in the body's space.")
                                 : TR_NOOP("Where the bodies are joined, in the body's space.");
            return true;
        }
        if (f.name == "axis") {
            out.tooltip = hinge    ? TR_NOOP("The axis it turns around, in the body's space.")
                          : cone   ? TR_NOOP("Along the bone (away from the pivot), in the body's space: it swings within the cone and twists around it.")
                          : path   ? TR_NOOP("With a normal: the direction of the body that looks along the curve, in its space.")
                          : six    ? TR_NOOP("The joint's X axis, in the body's space.")
                                   : TR_NOOP("The direction it moves along, in the body's space.");
            return true;
        }
        if (f.name == "normal") {
            out.tooltip = path ? TR_NOOP("The body's up: when given, the body is turned so that its axis goes along the curve and this up. Zero: it stays as it stands to the curve now.")
                        : cone ? TR_NOOP("A direction across the axis: the first cone angle is towards it, the second across it. Zero: any.")
                               : TR_NOOP("The joint's Y axis (made square to the axis). Zero: any.");
            return true;
        }
        if (f.name == "connectedAnchor") {
            out.tooltip = TR_NOOP("The point on the connected body, in its space (in world space when connected to the world).");
            return true;
        }
        if (f.name == "limits" || f.name == "collideConnected" || f.name == "broken") {
            out.kind = FieldWidget::Kind::Checkbox;
            if (f.name == "limits")
                out.tooltip = path ? TR_NOOP("Keep it on a stretch of the curve (the ends stop it anyway, unless the curve is closed).")
                            : cone ? TR_NOOP("Limit how far it twists around the axis (free otherwise).")
                                   : TR_NOOP("Limit how far it turns or slides (Distance, Pulley: how short and long it gets), from where it starts.");
            if (f.name == "collideConnected") out.tooltip = TR_NOOP("The two joined bodies collide with each other (otherwise they pass through each other).");
            if (f.name == "broken") out.tooltip = TR_NOOP("Set when the joint broke during play. Untick to join the bodies again where they are.");
            return true;
        }
        if ((f.name == "limitMin" || f.name == "limitMax") && (hinge || cone)) {
            out.kind = FieldWidget::Kind::Degrees;
            out.tooltip = f.name == "limitMin" ? TR_NOOP("-180 .. 0 degrees from the start pose.") : TR_NOOP("0 .. 180 degrees from the start pose.");
            return true;
        }
        if (f.name == "limitMin" || f.name == "limitMax") {
            out.tooltip = path     ? TR_NOOP("Meters from the first point of the curve. On a closed one also across the start (-5 .. 5).")
                          : slider ? TR_NOOP("Meters from the start position (minimum <= 0 <= maximum).") : TR_NOOP("Length in meters.");
            return true;
        }
        if (f.name == "coneAngle" || f.name == "coneAngle2") {
            out.kind = FieldWidget::Kind::Degrees;
            out.tooltip = f.name == "coneAngle" ? TR_NOOP("How far the axis may swing towards the normal (0 .. 180 degrees).")
                                                : TR_NOOP("How far the axis may swing across the normal (0 .. 180 degrees).");
            return true;
        }
        if (f.name == "ratio") {
            out.tooltip = gear ? TR_NOOP("How far the connected body turns for each turn of this one, the other way (2: it has half the teeth; negative: the same way).")
                   : rack ? TR_NOOP("Meters the sliding body moves for each radian the hinged one turns: the gear's radius. Negative: the other way.")
                               : TR_NOOP("The connected side's share of the rope (2: a block and tackle, it moves half as far).");
            return true;
        }
        if (f.name == "pulleyPoint" || f.name == "connectedPulleyPoint") {
            out.tooltip = f.name == "pulleyPoint" ? TR_NOOP("The fixed point in the world that the rope from this body runs over.")
                                                  : TR_NOOP("The fixed point in the world that the rope from the connected body runs over.");
            return true;
        }
        if (f.name == "linearMin" || f.name == "linearMax") {
            out.tooltip = TR_NOOP("Meters along X (the axis), Y (the normal) and Z, from the start pose. Minimum = maximum: locked.");
            return true;
        }
        if (f.name == "angularMin" || f.name == "angularMax") {
            out.kind = FieldWidget::Kind::Degrees;
            out.tooltip = TR_NOOP("Degrees around X (twist), Y and Z, -180 .. 180, from the start pose. Minimum = maximum: locked.");
            return true;
        }
        if (f.name == "spring") {
            out.tooltip = TR_NOOP("Hz. 0: hard limits. Above 0 the limits (Distance: the length) are a spring.");
            return true;
        }
        if (f.name == "motor") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Off"), TR_NOOP("Velocity"), TR_NOOP("Position")};
            out.tooltip = posed ? TR_NOOP("Velocity: keeps turning (rad/s) or moving (m/s). Position: turns and moves to a pose and holds it, like a muscle.")
                                : TR_NOOP("Velocity: keeps turning (rad/s) or sliding (m/s). Position: goes to an angle (rad) or position (m) and holds it.");
            if (path) out.tooltip = TR_NOOP("Velocity: keeps going along the curve (m/s, negative: back). Position: goes to a place on it (meters from the first point) and holds it.");
            return true;
        }
        if (f.name == "motorStrength") {
            out.tooltip = six ? TR_NOOP("Maximum force (N) of the motor's moves. A weak motor can be pushed back.")
                              : TR_NOOP("Maximum torque (N·m) or force (N). A weak motor can be pushed back.");
            return true;
        }
        if (f.name == "motorTorque") {
            out.tooltip = TR_NOOP("Maximum torque (N·m) of the motor's turns. A weak motor can be pushed back.");
            return true;
        }
        if (f.name == "motorRotation") {
            out.tooltip = TR_NOOP("The turn from the start pose to hold, about the body's own axes.");
            return true;
        }
        if (f.name == "motorPosition") {
            out.tooltip = TR_NOOP("Where to hold the body along X (the axis), Y (the normal) and Z: meters from the start pose.");
            return true;
        }
        if (f.name == "motorAngularVelocity") {
            out.tooltip = holds ? TR_NOOP("How fast the target turns by itself, rad/s around X (the axis), Y (the normal) and Z. Zero: it stands still.")
                                : TR_NOOP("rad/s around X (the axis), Y (the normal) and Z.");
            return true;
        }
        if (f.name == "motorVelocity") {
            out.tooltip = holds ? TR_NOOP("How fast the target moves by itself, m/s along X (the axis), Y (the normal) and Z. Zero: it stands still.")
                                : TR_NOOP("m/s along X (the axis), Y (the normal) and Z.");
            return true;
        }
        if (f.name == "motorFrequency") {
            out.tooltip = TR_NOOP("Hz: how stiffly the motor goes to its target (2: softly, 10: snaps to it).");
            return true;
        }
        if (f.name == "motorDamping") {
            out.tooltip = TR_NOOP("0: keeps swinging around the target. 1: no overshoot.");
            return true;
        }
        if (f.name == "hasReference") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.label = tr("Given start pose");
            out.tooltip = TR_NOOP("Limits and motor targets count from the rotation below instead of from where the bodies stand when the joint is made.");
            return true;
        }
        if (f.name == "reference") {
            out.tooltip = TR_NOOP("The body's rotation as seen from the connected body (from the world without one) at which the angles are 0.");
            return true;
        }
        if (f.name == "iterations") {
            out.tooltip = TR_NOOP("How many times per step the solver works on this joint. 0: as on others. Long chains with strong motors need more (20) or they shake.");
            return true;
        }
        if (f.name == "pathTurn") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("With the curve"), TR_NOOP("Freely"), TR_NOOP("Not at all"), TR_NOOP("With the curve, swings sideways"),
                           TR_NOOP("Freely around the curve's up"), TR_NOOP("With the curve, swings forward and back")};
            out.label = tr("Turns");
            out.tooltip = TR_NOOP(
                "How the body turns on the way. With the curve: carts, trains, roller coasters. Freely: something hanging from a zip line. Not at all: lifts, platforms.\n"
                "Swings sideways: a chair under a cable. Swings forward and back: a cable car's cabin that stays level on a slope.");
            return true;
        }
        if (f.name == "motorSpeed") {
            out.tooltip = TR_NOOP("The motor goes to its target at most this fast (rad/s, m/s), and waits while something holds the body up. 0: as fast as its strength allows.");
            return true;
        }
        if (f.name == "disabled") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.tooltip = TR_NOOP("The joint holds nothing for now; unticked, it joins the bodies again as they were at the start (a clutch, a magnet).");
            return true;
        }
        if (f.name == "priority") {
            out.tooltip = TR_NOOP("Joints with a higher priority give way least when joints disagree. 0: like every other.");
            return true;
        }
        if (f.name == "positionIterations") {
            out.tooltip = TR_NOOP("How many times per step the solver pulls drifted bodies together again. 0: as on others (at least 8 on a path). Long bridges sag less with more.");
            return true;
        }
        if (f.name == "force" || f.name == "torque") {
            out.readOnly = true;
            out.tooltip = TR_NOOP("During play: how much the joint holds now, in N (force) and N·m (torque).");
            return true;
        }
        if (f.name == "breakForce" || f.name == "breakTorque") {
            out.tooltip = TR_NOOP("The joint breaks above this force (N) / torque (N·m), with a JointBroken event. 0: never.");
            return true;
        }
        if (f.name == "position") {
            out.readOnly = true;
            out.tooltip = TR_NOOP("During play: the hinge's angle (rad), the slider's position, the distance's or pulley's length, or how far along its path the body is (m).");
            return true;
        }
        return false;
    }

    static std::string entityLabel(const World& world, EntityId e) {
        if (const Name* name = world.get<Name>(e); name && name->text[0]) return std::string(name->text);
        return trf("Entity {}", e);
    }

    // Six checkboxes for the axes of a six degrees of freedom joint or of a body (bits of JointAxes).
    static bool drawAxes(const char* title, const char* tooltip, uint32_t& axes) {
        ImGui::PushID(title);
        ImGui::TextUnformatted(title);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
        const char* names[6] = {TR_NOOP("Move X"), TR_NOOP("Move Y"), TR_NOOP("Move Z"), TR_NOOP("Turn X"), TR_NOOP("Turn Y"), TR_NOOP("Turn Z")};
        bool changed = false;
        for (uint32_t i = 0; i < 6; ++i) {
            bool on = (axes & (1u << i)) != 0;
            if (i % 3) ImGui::SameLine();
            if (ImGui::Checkbox(tr(names[i]), &on)) {
                axes = on ? axes | (1u << i) : axes & ~(1u << i);
                changed = true;
            }
        }
        ImGui::PopID();
        return changed;
    }

    // Which body the joint moves, what it connects to (the world or another body of the scene), a six degrees of
    // freedom joint's free and driven axes.
    bool drawJointExtras(World& world, EntityId e) {
        Joint* joint = world.get<Joint>(e);
        if (!joint) return false;
        bool changed = false;
        const bool ownBody = joint->body == kInvalidEntity;
        const std::string bodyLabel = ownBody ? std::string(tr("This entity")) : world.alive(joint->body) ? entityLabel(world, joint->body)
                                                                                                         : trf("Entity {} (missing)", joint->body);
        if (ImGui::BeginCombo(tr("Body"), bodyLabel.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("This entity"), ownBody)) {
                joint->body = kInvalidEntity;
                changed = true;
            }
            for (EntityId other : world.entitiesWith(world.registry().idOf(kRigidBodyName))) {
                if (other == e) continue;
                ImGui::PushID(static_cast<int>(other));
                if (ImGui::Selectable(entityLabel(world, other).c_str(), other == joint->body)) {
                    joint->body = other;
                    changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The body the joint moves. Another entity's: one more joint on that body (anchor and axis are in its space)."));
        const EntityId body = ownBody ? e : joint->body;
        if (world.alive(body) && (!world.get<Collider>(body) || !world.get<RigidBody>(body)))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a Collider and a RigidBody (the body that is joined)."));
        const auto type = static_cast<JointKind>(joint->type);
        if (type == JointKind::Gear)
            ImGui::TextWrapped("%s", tr("Both bodies need a Hinge joint of their own: the gear turns with them."));
        if (type == JointKind::RackAndPinion)
            ImGui::TextWrapped("%s", tr("One body needs a Hinge joint of its own, the other a Slider: turning one moves the other."));
        if (type == JointKind::Path) changed |= splines_.drawPathExtras(world, e, *joint);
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
        if (type == JointKind::Gear && toWorld)
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("A gear needs a connected body."));
        if (type == JointKind::RackAndPinion && toWorld)
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("A rack and pinion needs a connected body."));
        if (type == JointKind::SixDof) {
            changed |= drawAxes(tr("Free (no limits)"), tr("Axes that move or turn freely. The others stay within their minimum and maximum."), joint->freeAxes);
            if (joint->motor != static_cast<uint32_t>(JointMotor::Off))
                changed |= drawAxes(tr("Driven by the motor"), tr("Axes the motor moves or turns. The others are left to whatever pushes the body."), joint->motorAxes);
        }
        return changed;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name == kJointName) return drawJointExtras(world, e);
        if (c.name == kVehicleName || c.name == kVehicleWheelName) return drawVehicleExtras(*context_, world, e, c);
        if (c.name == kSplineName) return splines_.drawInspector(world, e);
        if (c.name == kRigidBodyName && !world.get<Collider>(e)) {
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a Collider (the shape that collides)."));
            return false;
        }
        if (c.name == kRigidBodyName) {
            RigidBody* body = world.get<RigidBody>(e);
            if (body->motion != static_cast<uint32_t>(BodyMotion::Dynamic)) return false;
            return drawAxes(tr("Locked axes"), tr("Axes of the world it does not move along or turn around. A side view: Move Z, Turn X, Turn Y."), body->lockAxes);
        }
        if (c.name == kPhysicsSurfaceName) {
            const Collider* collider = world.get<Collider>(e);
            if (!collider || collider->trigger)
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a solid Collider (the surface it describes)."));
            return false;
        }
        if (c.name != kColliderName) return false;
        const bool changed = drawIgnored(world, e);
        return drawColliderSource(world, e) || changed;
    }

    // The entity a collider passes through.
    bool drawIgnored(World& world, EntityId e) {
        Collider* collider = world.get<Collider>(e);
        if (!collider || collider->trigger) return false;
        bool changed = false;
        const bool none = collider->ignore == kInvalidEntity;
        const std::string current = none ? std::string(tr("Nothing")) : world.alive(collider->ignore) ? entityLabel(world, collider->ignore)
                                                                                                     : trf("Entity {} (missing)", collider->ignore);
        if (ImGui::BeginCombo(tr("Passes through"), current.c_str(), ImGuiComboFlags_HeightLarge)) {
            auto offer = [&](EntityId other, const std::string& label) {
                ImGui::PushID(static_cast<int>(other));
                if (ImGui::Selectable(label.c_str(), other == collider->ignore)) {
                    collider->ignore = other;
                    changed = true;
                }
                ImGui::PopID();
            };
            offer(kInvalidEntity, tr("Nothing"));
            for (const char* name : {kCharacterControllerName, kColliderName})
                for (EntityId other : world.entitiesWith(world.registry().idOf(name)))
                    if (other != e && (name == kCharacterControllerName || !world.get<CharacterController>(other))) offer(other, entityLabel(world, other));
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("An entity this one never collides with; queries that ignore it skip this one too (a shield and who holds it)."));
        return changed;
    }

    // Where a mesh collider's triangles come from; a button that fits other shapes to the model.
    bool drawColliderSource(World& world, EntityId e) {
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
                         .boolean("continuous", "Dynamic bodies: continuous collision detection, for small fast things that must not fly through walls (default false)")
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
                        rb->continuous = args.boolean("continuous", false) ? 1u : 0u;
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
        registerVehicleTool(*context_, tools);
        splines_.registerTools(tools);
    }

    void registerJointTool(ToolRegistry& tools) {
        tools.add({
            .name = "physics_add_joint",
            .title = "Join two bodies",
            .description =
                "Gives an entity of the edited scene a Joint: its body (Collider + RigidBody, added as a dynamic body when missing) "
                "is joined to another entity's body or to the world. 'fixed' welds, 'hinge' turns around axis through anchor (doors), "
                "'slider' moves along axis (drawers), 'point' is a ball and socket (lamps), 'distance' keeps anchor and connectedAnchor "
                "apart (ropes), 'cone' is a ragdoll joint (axis along the bone swings coneAngle towards normal and coneAngle2 across it; "
                "limits = twist), 'sixdof' locks every move and turn of the frame (axis = X, normal = Y) unless linearMin/Max, "
                "angularMin/Max or freeAxes (scene_update_entity) open it, 'gear' makes two hinged bodies turn together (each needs a "
                "hinge of its own: give the gear an empty entity and body), 'pulley' runs a rope from anchor over pulleyPoint and "
                "connectedPulleyPoint (world) to connectedAnchor, 'rack' makes a hinged and a sliding body move together (ratio = the "
                "gear's radius; an empty entity and body, like a gear), 'path' keeps anchor on the curve of spline (physics_set_spline makes one): "
                "mine carts, lifts, cable cars; pathTurn says how the body turns on the way, limits and a position motor's target are meters from the "
                "curve's first point, and with normal the body is turned to have axis along the curve and normal up. Several joints on one body: put each extra joint on an entity of its "
                "own (scene_create_entity) and pass body. The pose in the scene is angle / position 0. Limits: radians for hinges and cone "
                "twist (min -pi..0, max 0..pi), meters otherwise. One undo step; set other Joint fields (spring, friction, breakForce) "
                "with scene_update_entity.",
            .input = ToolSchema()
                         .integer("id", "Entity id of the joined body", true)
                         .choice("type", "Joint type", {"fixed", "hinge", "slider", "point", "distance", "cone", "sixdof", "gear", "pulley", "rack", "path"}, true)
                         .integer("connected", "Entity id of the other body (default: the world)")
                         .integer("body", "Entity id of the body the joint moves, when it is not the entity itself (one more joint on that body)")
                         .integer("spline", "Path: entity id of the Spline")
                         .choice("pathTurn", "Path: the body turns with the curve (follow, default), freely, not at all (keep: lifts), or with the curve "
                                             "but swinging sideways (roll), around its up (yaw), forward and back (pitch: cable cars)",
                                 {"follow", "free", "keep", "roll", "yaw", "pitch"})
                         .number("motorSpeed", "Hinge, slider, path with a position motor: goes to its target at most this fast (rad/s, m/s; default 0: as fast as it can)")
                         .vec3("normal", "Path: the body's up (then axis goes along the curve). Cone: the direction coneAngle swings towards; sixdof: the Y axis (default: any)")
                         .number("coneAngle", "Cone: radians the axis may swing towards normal (default 0.5)")
                         .number("coneAngle2", "Cone: radians across normal (default 0.5)")
                         .number("ratio", "Gear: how far the connected body turns per turn of this one (default 1); pulley: the connected side's share; rack: meters per radian, the gear's radius")
                         .vec3("pulleyPoint", "Pulley: the world point over which the rope from anchor runs")
                         .vec3("connectedPulleyPoint", "Pulley: the world point over which the rope from connectedAnchor runs")
                         .vec3("anchor", "Where they are joined, in the entity's space (default 0, 0, 0)")
                         .vec3("axis", "Hinge / slider axis in the entity's space (default 0, 1, 0)")
                         .vec3("connectedAnchor", "Distance: the point on the connected body (its space), or in world space without one")
                         .number("limitMin", "Lower limit (sets limits on together with limitMax)")
                         .number("limitMax", "Upper limit")
                         .choice("motor", "Motor of a hinge, slider, path, cone or sixdof (default off)", {"off", "velocity", "position"})
                         .number("motorTarget", "Hinge, slider, path: rad/s or m/s (velocity), rad or m (position)")
                         .vec3("motorAngles", "Cone, sixdof with a position motor: the pose to hold, radians about the body's own x, y and z from the start pose")
                         .vec3("motorPosition", "Sixdof with a position motor: where to hold the body, meters along the frame's axes from the start pose")
                         .vec3("motorAngularVelocity", "Cone, sixdof: rad/s around the frame's axes")
                         .vec3("motorVelocity", "Sixdof: m/s along the frame's axes")
                         .number("motorStrength", "Max torque (N·m: hinge, cone) / force (N: slider, moves of a sixdof) of the motor (default 1000)")
                         .number("motorTorque", "Sixdof: max torque (N·m) of the motor's turns (default 1000)")
                         .number("motorFrequency", "Position motors: stiffness in Hz (default 2; 10 snaps to the target)")
                         .number("motorDamping", "Position motors: 0 keeps swinging, 1 no overshoot (default 1)")
                         .number("breakForce", "Newtons above which it breaks (default 0: never)"),
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                    World& world = context_->editWorld();
                    const auto e = static_cast<EntityId>(args.integer("id"));
                    if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                    Joint joint;
                    const std::string type = args.string("type", "hinge");
                    const std::vector<std::string> types{"fixed", "hinge", "slider", "point", "distance", "cone", "sixdof", "gear", "pulley", "rack", "path"};
                    joint.type = static_cast<uint32_t>(std::find(types.begin(), types.end(), type) - types.begin());
                    if (joint.type >= types.size()) throw ToolError("Unknown joint type '" + type + "'.");
                    if (args.has("connected")) {
                        joint.connected = static_cast<EntityId>(args.integer("connected"));
                        if (joint.connected == e) throw ToolError("An entity cannot be joined to itself.");
                        if (joint.connected != kInvalidEntity && !world.alive(joint.connected))
                            throw ToolError("No entity " + std::to_string(joint.connected) + " to connect to.");
                    }
                    if (args.has("body")) {
                        joint.body = static_cast<EntityId>(args.integer("body"));
                        if (joint.body == e) joint.body = kInvalidEntity;
                        if (joint.body != kInvalidEntity && !world.alive(joint.body)) throw ToolError("No entity " + std::to_string(joint.body) + " to move.");
                    }
                    const EntityId body = joint.body != kInvalidEntity ? joint.body : e;
                    if (joint.connected == body) throw ToolError("A body cannot be joined to itself.");
                    if (joint.type == static_cast<uint32_t>(JointKind::Gear) && joint.connected == kInvalidEntity)
                        throw ToolError("A gear needs a connected body (both bodies need a hinge of their own).");
                    if (joint.type == static_cast<uint32_t>(JointKind::RackAndPinion) && joint.connected == kInvalidEntity)
                        throw ToolError("A rack and pinion needs a connected body (one body with a hinge, the other with a slider).");
                    const bool path = joint.type == static_cast<uint32_t>(JointKind::Path);
                    if (path) {
                        joint.spline = static_cast<EntityId>(args.integer("spline"));
                        if (!world.alive(joint.spline) || !world.get<Spline>(joint.spline))
                            throw ToolError("Entity " + std::to_string(joint.spline) + " has no Spline (physics_set_spline makes one).");
                        const std::vector<std::string> turns{"follow", "free", "keep", "roll", "yaw", "pitch"};
                        const auto turn = std::find(turns.begin(), turns.end(), args.string("pathTurn", "follow"));
                        if (turn == turns.end()) throw ToolError("Unknown pathTurn '" + args.string("pathTurn", "") + "'.");
                        joint.pathTurn = static_cast<uint32_t>(turn - turns.begin());
                    }
                    joint.motorSpeed = static_cast<float>(std::max(0.0, args.number("motorSpeed", 0.0)));
                    joint.anchor = args.vec3("anchor", {});
                    joint.axis = args.vec3("axis", path ? Vec3{0, 0, -1} : Vec3{0, 1, 0});
                    joint.connectedAnchor = args.vec3("connectedAnchor", {});
                    joint.normal = args.vec3("normal", {});
                    joint.coneAngle = static_cast<float>(args.number("coneAngle", 0.5));
                    joint.coneAngle2 = static_cast<float>(args.number("coneAngle2", 0.5));
                    joint.ratio = static_cast<float>(args.number("ratio", 1.0));
                    joint.pulleyPoint = args.vec3("pulleyPoint", {});
                    joint.connectedPulleyPoint = args.vec3("connectedPulleyPoint", {});
                    if (args.has("limitMin") || args.has("limitMax")) {
                        joint.limits = 1;
                        joint.limitMin = static_cast<float>(args.number("limitMin", 0.0));
                        joint.limitMax = static_cast<float>(args.number("limitMax", 0.0));
                    }
                    const std::string motor = args.string("motor", "off");
                    joint.motor = static_cast<uint32_t>(motor == "velocity" ? JointMotor::Velocity : motor == "position" ? JointMotor::Position : JointMotor::Off);
                    joint.motorTarget = static_cast<float>(args.number("motorTarget", 0.0));
                    joint.motorStrength = static_cast<float>(args.number("motorStrength", 1000.0));
                    const Vec3 angles = args.vec3("motorAngles", {});
                    joint.motorRotation = normalize(axisAngle({0, 0, 1}, angles.z) * axisAngle({0, 1, 0}, angles.y) * axisAngle({1, 0, 0}, angles.x));
                    joint.motorPosition = args.vec3("motorPosition", {});
                    joint.motorAngularVelocity = args.vec3("motorAngularVelocity", {});
                    joint.motorVelocity = args.vec3("motorVelocity", {});
                    joint.motorTorque = static_cast<float>(args.number("motorTorque", 1000.0));
                    joint.motorFrequency = static_cast<float>(args.number("motorFrequency", 2.0));
                    joint.motorDamping = static_cast<float>(args.number("motorDamping", 1.0));
                    joint.breakForce = static_cast<float>(std::max(0.0, args.number("breakForce", 0.0)));
                    nlohmann::json out{{"id", e}, {"type", type}, {"connected", joint.connected}, {"body", body}};
                    if (!world.get<Collider>(body)) {
                        *world.add<Collider>(body) = Collider{};
                        out["addedCollider"] = true;
                    }
                    if (!world.get<RigidBody>(body)) {
                        *world.add<RigidBody>(body) = RigidBody{};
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
        if (menu == Menu::Entity) {
            if (ImGui::MenuItem(tr("Spline"), nullptr, false, context_->playSession() == nullptr)) splines_.createSpline();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A curve for bodies to ride on (a Path joint): rails, a cable, a lift's shaft."));
            return;
        }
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
        changed |= ImGui::DragFloat(tr("Simulation rate (Hz)"), &p.simulationRate, 1.0f, 1.0f, 100000.0f, "%.0f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Collision steps per second. Higher is more precise (fast objects) and costs more CPU."));
        int maxBodies = static_cast<int>(p.maxBodies);
        if (ImGui::DragInt(tr("Max bodies (server)"), &maxBodies, 64.0f, 256, 1 << 23)) {
            p.maxBodies = static_cast<uint32_t>(std::max(256, maxBodies));
            changed = true;
        }
        changed |= ui::dragFloat(tr("Character push strength (N)"), &p.characterPushStrength, 5.0f, 0.0f, 1.0e9f, "%.1f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How hard characters push dynamic bodies (crates, barrels)."));
        changed |= drawSolver(p);
        changed |= drawLayers(p);
        ImGui::Spacing();
        if (ui::button(tr("Reset to defaults"))) {
            p = PhysicsSettings{};
            changed = true;
        }
        if (changed) settings.set(p);
        return changed;
    }

    // What every body starts from: surfaces, sleeping, how hard the solver works.
    static bool drawSolver(PhysicsSettings& p) {
        bool changed = false;
        auto number = [&](const char* label, uint32_t& value, float speed, int min, int max, const char* tooltip) {
            int v = static_cast<int>(value);
            if (ImGui::DragInt(label, &v, speed, min, max, "%d", ImGuiSliderFlags_AlwaysClamp)) {
                value = static_cast<uint32_t>(std::clamp(v, min, max));
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
        };
        auto real = [&](const char* label, float& value, float speed, float max, const char* tooltip) {
            changed |= ui::dragFloat(label, &value, speed, 0.0f, max, "%.3f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
        };
        ImGui::SeparatorText(tr("Surfaces"));
        real(tr("Default friction"), p.defaultFriction, 0.01f, 1000.0f, tr("Of colliders with neither a RigidBody nor a PhysicsSurface."));
        real(tr("Default restitution"), p.defaultRestitution, 0.01f, 1000.0f, tr("Of colliders with neither a RigidBody nor a PhysicsSurface."));
        real(tr("Bounce above (m/s)"), p.bounceSpeed, 0.01f, 1.0e6f, tr("Slower impacts do not bounce, so that things come to rest."));
        ImGui::SeparatorText(tr("Sleeping"));
        real(tr("Fall asleep after (s)"), p.sleepTime, 0.01f, 1.0e6f, tr("How long a body lies still before it falls asleep. 0: bodies never sleep."));
        real(tr("Still below (m/s)"), p.sleepSpeed, 0.001f, 1.0e6f, tr("Slower than this counts as lying still."));
        ImGui::SeparatorText(tr("Solver"));
        number(tr("Speed iterations"), p.solverIterations, 0.1f, 1, 255, tr("Passes over the speeds of touching and joined bodies. More: firmer stacks and joints, more CPU. One body can ask for its own (RigidBody.Iterations)."));
        number(tr("Position iterations"), p.positionIterations, 0.1f, 0, 255, tr("Passes that push apart bodies that sank into each other."));
        number(tr("Max body pairs (server)"), p.maxBodyPairs, 64.0f, 0, 1 << 26, tr("Bodies near each other at once. 0: as many as the bodies."));
        number(tr("Max contacts (server)"), p.maxContacts, 64.0f, 0, 1 << 26, tr("Pairs of bodies that touch at once; more than this and some fall through each other. 0: half of the bodies."));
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
    SplineEditor splines_;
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
    const ComponentId surfaceId = reg.idOf(kPhysicsSurfaceName);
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
        // where a moved center of mass is (of the shapes whose own one the editor knows)
        if (rb && selectedOne && rb->motion == static_cast<uint32_t>(BodyMotion::Dynamic) && lengthSq(rb->centerOfMass) > 0.0f && c->shape != static_cast<uint32_t>(ColliderShape::Mesh)) {
            const Vec3 com = center + Vec3{rb->centerOfMass.x * s.x, rb->centerOfMass.y * s.y, rb->centerOfMass.z * s.z};
            const ImU32 mark = ui::overlayColor(ui::Hue::Yellow);
            for (Vec3 d : {Vec3{0.12f, 0, 0}, Vec3{0, 0.12f, 0}, Vec3{0, 0, 0.12f}}) view.line(toWorld(com - d), toWorld(com + d), mark, 2.0f);
            circle(com, {1, 0, 0}, {0, 0, 1}, 0.08f, mark);
            circle(com, {1, 0, 0}, {0, 1, 0}, 0.08f, mark);
        }
        // which way a moving surface carries, and which way a one-way platform lets through
        if (const auto* surface = surfaceId != kInvalidComponent && !c->trigger ? static_cast<const PhysicsSurface*>(world->get(surfaceId, e)) : nullptr) {
            const Vec3 up{0, 1, 0}, side{1, 0, 0};
            auto arrow = [&](Vec3 from, Vec3 along, float length, ImU32 mark) {
                const Vec3 d = normalize(along), across = normalize(cross(d, std::abs(d.y) < 0.9f ? up : side)), tip = from + d * length;
                view.line(toWorld(from), toWorld(tip), mark, 2.0f);
                for (float k : {-1.0f, 1.0f}) view.line(toWorld(tip), toWorld(tip - d * 0.15f + across * (0.1f * k)), mark, 2.0f);
            };
            if (lengthSq(surface->velocity) > 0.0f)
                arrow(center, surface->velocity, std::clamp(std::sqrt(lengthSq(surface->velocity)), 0.3f, 5.0f), ui::overlayColor(ui::Hue::Yellow));
            if (lengthSq(surface->oneWay) > 0.0f) arrow(center, surface->oneWay, 1.0f, ui::overlayColor(ui::Hue::Cyan));
            if (lengthSq(surface->spin) > 0.0f) {
                const Vec3 n = normalize(surface->spin), u = normalize(cross(n, std::abs(n.y) < 0.9f ? up : side)), v = cross(n, u);
                const float radius = 0.5f, end = 4.712389f;  // three quarters of a turn, then the head
                circle({}, u, v, radius, ui::overlayColor(ui::Hue::Yellow), 0.0f, end);
                arrow(v * -radius - u * 0.2f, u, 0.35f, ui::overlayColor(ui::Hue::Yellow));
            }
        }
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

    drawVehicles(view, viewer, showAll());
    splines_.drawCurves(view, showAll());
    // joints: the selected entity's, and every joint while all colliders are shown
    if (const ComponentId jointId = reg.idOf(kJointName); jointId != kInvalidComponent) {
        if (showAll()) {
            for (EntityId e : world->entitiesWith(jointId)) drawJoint(view, *world, e, e == view.selected);
        } else if (view.selected != kInvalidEntity && world->alive(view.selected)) {
            for (EntityId e : world->entitiesWith(jointId)) {  // its own joint and those of other entities on its body
                const Joint* joint = world->get<Joint>(e);
                if (e == view.selected || joint->body == view.selected) drawJoint(view, *world, e, true);
            }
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
// slider, a cone for a cone joint, the frame's axes for six degrees of freedom), the rope of a pulley, and a line to
// what it is connected to. Red once broken.
void PhysicsEditor::drawJoint(const SceneOverlay& view, World& world, EntityId e, bool selected) {
    const Joint* joint = world.get<Joint>(e);
    if (!joint) return;
    const EntityId body = joint->body != kInvalidEntity ? joint->body : e;  // anchor and axis are in its space
    const Transform* t = world.alive(body) ? world.get<Transform>(body) : nullptr;
    if (!t) return;
    Transform shown = *t;
    ClientHost* viewer = view.playing ? context_->viewedClient() : nullptr;
    if (viewer) viewer->sampleTransform(body, shown);
    const Quat r = normalize(shown.rotation);
    auto scaled = [](Vec3 v, Vec3 s) { return Vec3{v.x * s.x, v.y * s.y, v.z * s.z}; };
    const auto type = static_cast<JointKind>(joint->type);
    const Vec3 anchor = type == JointKind::Gear || type == JointKind::RackAndPinion ? shown.position : shown.position + rotate(r, scaled(joint->anchor, shown.scale));
    ImU32 color = joint->broken ? ui::overlayColor(ui::Hue::Red) : ui::overlayColor(ui::Hue::Yellow);
    if (!selected) color = (color & 0x00FFFFFFu) | (150u << 24);

    // the anchor: a small cross
    const float k = 0.08f;
    view.line(anchor - Vec3{k, 0, 0}, anchor + Vec3{k, 0, 0}, color, 2.0f);
    view.line(anchor - Vec3{0, k, 0}, anchor + Vec3{0, k, 0}, color, 2.0f);
    view.line(anchor - Vec3{0, 0, k}, anchor + Vec3{0, 0, k}, color, 2.0f);

    const Vec3 axisLocal = lengthSq(joint->axis) > 1e-12f ? normalize(joint->axis) : Vec3{0, 1, 0};
    const Vec3 axis = rotate(r, axisLocal);
    // the frame's second axis: `normal` made square to the axis, or any (as physics picks it)
    const Vec3 across = joint->normal - axisLocal * dot(joint->normal, axisLocal);
    const Vec3 other = std::abs(axisLocal.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
    const Vec3 u = rotate(r, lengthSq(across) > 1e-8f ? normalize(across) : normalize(cross(axisLocal, other)));
    const Vec3 v = cross(axis, u);
    auto arc = [&](Vec3 center, Vec3 a, Vec3 b, float from, float to, float radius, int n) {
        Vec3 prev{};
        for (int i = 0; i <= n; ++i) {
            const float angle = from + (to - from) * static_cast<float>(i) / n;
            const Vec3 p = center + a * (std::cos(angle) * radius) + b * (std::sin(angle) * radius);
            if (i) view.line(prev, p, color);
            prev = p;
        }
    };
    const float pi = 3.1415927f;
    if (type == JointKind::Hinge) {
        view.line(anchor - axis * 0.5f, anchor + axis * 0.5f, color, 2.0f);
        // the range it may turn through, in the plane across the axis (all the way round without limits)
        const float from = joint->limits ? std::clamp(joint->limitMin, -pi, 0.0f) : -pi;
        const float to = joint->limits ? std::clamp(joint->limitMax, 0.0f, pi) : pi;
        const float radius = 0.35f;
        arc(anchor, u, v, from, to, radius, 32);
        if (joint->limits) {
            view.line(anchor, anchor + u * (std::cos(from) * radius) + v * (std::sin(from) * radius), color);
            view.line(anchor, anchor + u * (std::cos(to) * radius) + v * (std::sin(to) * radius), color);
        }
    } else if (type == JointKind::Slider) {
        const float lo = joint->limits ? std::min(0.0f, joint->limitMin) : -1.0f, hi = joint->limits ? std::max(0.0f, joint->limitMax) : 1.0f;
        view.line(anchor + axis * lo, anchor + axis * hi, color, 2.0f);
        if (joint->limits)
            for (float d : {lo, hi}) view.line(anchor + axis * d - u * 0.1f, anchor + axis * d + u * 0.1f, color, 2.0f);
    } else if (type == JointKind::Cone) {
        // the bone and the cone it may swing within (an ellipse: coneAngle towards the normal, coneAngle2 across)
        const float length = 0.4f;
        view.line(anchor, anchor + axis * length, color, 2.0f);
        const float a1 = std::clamp(joint->coneAngle, 0.0f, pi), a2 = std::clamp(joint->coneAngle2, 0.0f, pi);
        const int n = 32;
        Vec3 prev{};
        for (int i = 0; i <= n; ++i) {
            const float phi = 2.0f * pi * static_cast<float>(i) / n;
            // the direction swung by an angle between a1 and a2, interpolated around the ellipse
            const float c = std::cos(phi), s = std::sin(phi);
            const float swing = std::sqrt(c * c * a1 * a1 + s * s * a2 * a2);
            const Vec3 side = u * c + v * s;
            const Vec3 p = anchor + (axis * std::cos(swing) + side * std::sin(swing)) * length;
            if (i) view.line(prev, p, color);
            if (i % 8 == 0) view.line(anchor, p, color);
            prev = p;
        }
    } else if (type == JointKind::SixDof) {
        // the frame: X (the axis) and Y (the normal) long, Z short
        view.line(anchor, anchor + axis * 0.4f, color, 2.0f);
        view.line(anchor, anchor + u * 0.3f, color, 2.0f);
        view.line(anchor, anchor + v * 0.2f, color);
    } else if (type == JointKind::Path) {
        splines_.drawPath(view, world, *joint, anchor, color);
    } else if (type == JointKind::Pulley) {
        // the rope: up from the anchor over the two pulleys and down to the connected anchor
        view.line(anchor, joint->pulleyPoint, color, 2.0f);
        view.line(joint->pulleyPoint, joint->connectedPulleyPoint, color, 2.0f);
        arc(joint->pulleyPoint, {1, 0, 0}, {0, 1, 0}, 0, 2 * pi, 0.1f, 16);
        arc(joint->connectedPulleyPoint, {1, 0, 0}, {0, 1, 0}, 0, 2 * pi, 0.1f, 16);
    }

    // what it is connected to: the connected anchor (Distance, Pulley), else the connected entity's origin; nothing for the world
    const bool toPoint = type == JointKind::Distance || type == JointKind::Pulley;
    Vec3 target;
    bool hasTarget = false;
    if (joint->connected != kInvalidEntity && world.alive(joint->connected)) {
        if (const Transform* ct = world.get<Transform>(joint->connected)) {
            Transform connected = *ct;
            if (viewer) viewer->sampleTransform(joint->connected, connected);
            target = toPoint ? connected.position + rotate(normalize(connected.rotation), scaled(joint->connectedAnchor, connected.scale)) : connected.position;
            hasTarget = true;
        }
    } else if (toPoint) {
        target = joint->connectedAnchor;
        hasTarget = true;
    }
    if (!hasTarget) return;
    if (type == JointKind::Pulley) view.line(joint->connectedPulleyPoint, target, color, 2.0f);
    else view.line(anchor, target, color, type == JointKind::Distance ? 2.0f : 1.0f);
}

}  // namespace

std::unique_ptr<EditorPackage> createPhysicsEditor() { return std::make_unique<PhysicsEditor>(); }

}  // namespace me::editor
