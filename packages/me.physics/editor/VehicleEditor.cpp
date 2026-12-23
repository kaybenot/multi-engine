#include "VehicleEditor.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/physics/PhysicsComponents.h"
#include "me/physics/VehicleComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

// What each field is, in the Inspector (English; translated by the editor). Fields that are not here have none.
struct Hint {
    const char* field;
    const char* text;
};
const Hint kVehicleHints[] = {
    {"type", TR_NOOP("Wheels: cars and trucks. Motorcycle: leans into bends. Tracks: tanks, steer by the difference between the two sides.")},
    {"throttle", TR_NOOP("Gas, -1 .. 1: below 0 it brakes, then drives backwards. The client of the player who owns the vehicle sets the controls; without an owner, the server's code.")},
    {"steer", TR_NOOP("-1 (left) .. 1 (right).")},
    {"handbrake", TR_NOOP("0 .. 1, on the wheels with a hand brake torque.")},
    {"clutch", TR_NOOP("How far the pedal is down, 0 .. 1.")},
    {"gear", TR_NOOP("-1 reverse, 0 neutral, 1 and up forward.")},
    {"engineOn", TR_NOOP("Off: the engine gives no torque (no fuel, broken).")},
    {"maxTorque", TR_NOOP("N·m at the peak turns.")},
    {"minRpm", TR_NOOP("Turns per minute it idles at.")},
    {"peakRpm", TR_NOOP("Turns per minute at which it gives its maximum torque.")},
    {"torqueAtMin", TR_NOOP("Share of the maximum torque at a standstill of the engine.")},
    {"torqueAtMax", TR_NOOP("Share of the maximum torque at the maximum turns.")},
    {"engineInertia", TR_NOOP("kg·m²: how slowly it revs up and down.")},
    {"engineDamping", TR_NOOP("How much the engine slows down without gas.")},
    {"manualGears", TR_NOOP("The driver shifts (gear, clutch) instead of the gear box by itself.")},
    {"autoReverse", TR_NOOP("Throttle against the direction of travel brakes first, then drives the other way.")},
    {"gears", TR_NOOP("Forward gears, spaced evenly from the first to the top gear.")},
    {"firstGear", TR_NOOP("Turns of the engine for one turn of the gear box's output.")},
    {"gearRatios", TR_NOOP("Every forward gear by itself instead, e.g. 2.66 1.78 1.3 1 0.74")},
    {"finalDrive", TR_NOOP("Gear box turns per turn of the wheels. Larger: more pull, a lower top speed.")},
    {"shiftTime", TR_NOOP("Seconds without torque at the wheels while shifting.")},
    {"clutchTime", TR_NOOP("Seconds until the clutch grips again after a shift.")},
    {"shiftDelay", TR_NOOP("Seconds before it may shift again.")},
    {"clutchStrength", TR_NOOP("How firmly the clutch ties the engine to the wheels.")},
    {"wheelSlipRatio", TR_NOOP("Limited slip between the two wheels of an axle: how many times faster one may turn before all torque goes to the other. 0: open, just above 1: nearly locked.")},
    {"axleSlipRatio", TR_NOOP("Limited slip between the driven axles. 0: open, just above 1: nearly locked.")},
    {"tractionControl", TR_NOOP("0 .. 1: takes gas away while the driven wheels spin. 0: burn rubber.")},
    {"steerTime", TR_NOOP("Seconds from straight ahead to full lock, so that keys feel like a steering wheel.")},
    {"steerHalfSpeed", TR_NOOP("m/s at which the wheels turn only half as far. 0: as far at any speed.")},
    {"downforce", TR_NOOP("N per (m/s)²: presses the vehicle to the road the faster it goes.")},
    {"drag", TR_NOOP("N per (m/s)²: air resistance; with the engine's power it sets the top speed.")},
    {"maxTilt", TR_NOOP("How far it may lean from upright. 0: it may roll over.")},
    {"balance", TR_NOOP("Held upright while its wheels are on the ground. Off: it falls over (no rider, a crash).")},
    {"maxLean", TR_NOOP("In a bend; it steers no further than that lean carries.")},
    {"leanFrequency", TR_NOOP("Hz: how quickly it leans, whatever it weighs.")},
    {"leanDamping", TR_NOOP("0: sways, 1: leans without overshooting.")},
    {"trackInertia", TR_NOOP("kg·m² of a track with its wheels: how slowly it speeds up.")},
    {"trackDamping", TR_NOOP("How much a track slows down by itself.")},
    {"trackTurn", TR_NOOP("Speed of the inner track at full lock, as a share of the outer one's. Less: tighter bends.")},
    {"pivotSpeed", TR_NOOP("m/s of the tracks when it turns on the spot (steering without gas). 0: it cannot.")},
};
const Hint kWheelHints[] = {
    {"position", TR_NOOP("The wheel's center at rest, in the vehicle's space. An attached wheel rests where it is attached instead.")},
    {"bone", TR_NOOP("A bone of the vehicle's model that is this wheel. Empty: this entity is the wheel.")},
    {"inertia", TR_NOOP("kg·m². 0: from the radius.")},
    {"travelUp", TR_NOOP("Meters it can move up from its place at rest.")},
    {"travelDown", TR_NOOP("Meters it can hang down from its place at rest.")},
    {"springFrequency", TR_NOOP("Hz, whatever the vehicle weighs: 1.2 soft, 1.6 a road car, 3 a race car.")},
    {"springDamping", TR_NOOP("0: keeps bouncing, 1: comes to rest without overshooting.")},
    {"antiRoll", TR_NOOP("N per meter that the two wheels of the axle differ in height. More: leans less in bends.")},
    {"maxSteer", TR_NOOP("How far it turns at full lock. 0: does not steer. Below 0: the other way (rear wheels).")},
    {"drive", TR_NOOP("Share of the engine's torque, relative to the other wheels. 0: not driven.")},
    {"brakeTorque", TR_NOOP("N·m of the foot brake.")},
    {"handbrakeTorque", TR_NOOP("N·m of the hand brake. 0: it does not reach this wheel.")},
    {"grip", TR_NOOP("Along the tire: 1 is a road car's. The ground's friction counts below 0.2 (ice: 0.03).")},
    {"sideGrip", TR_NOOP("Sideways: 1 is a road car's. Less on the rear wheels lets it drift.")},
};

bool wheelOf(const World& world, EntityId wheel, EntityId vehicle) {
    const auto* w = world.get<VehicleWheel>(wheel);
    const auto* a = world.get<Attachment>(wheel);
    return w && (w->vehicle != kInvalidEntity ? w->vehicle == vehicle : a && a->parent == vehicle);
}

std::string labelOf(World& world, EntityId e) {
    if (const Name* name = world.get<Name>(e); name && name->text[0]) return name->text;
    return "#" + std::to_string(e);
}

// Radius and width of a wheel from its model: round about its X axis.
void sizeFromModel(EditorContext& context, World& world, EntityId e, VehicleWheel& wheel) {
    const Model* model = world.get<Model>(e);
    const Transform* t = world.get<Transform>(e);
    if (!model || !model->mesh || !t) return;
    render::SceneRenderer& renderer = context.renderer();
    const auto mesh = renderer.meshFor(model->mesh);
    if (mesh == render::SceneRenderer::kMeshNone || mesh == render::SceneRenderer::kMeshLoading || renderer.isErrorMesh(mesh)) return;
    Vec3 low, high;
    renderer.meshBounds(mesh, low, high);
    const Vec3 size{(high.x - low.x) * std::abs(t->scale.x), (high.y - low.y) * std::abs(t->scale.y), (high.z - low.z) * std::abs(t->scale.z)};
    if (size.y > 0.01f) wheel.radius = 0.5f * std::max(size.y, size.z);
    if (size.x > 0.01f) wheel.width = size.x;
}

VehicleKind kindOf(const World& world, EntityId vehicle) {
    const Vehicle* v = world.get<Vehicle>(vehicle);
    return v ? static_cast<VehicleKind>(v->type) : VehicleKind::Wheeled;
}

VehicleWheel wheelAt(Vec3 position, VehicleKind kind) {
    VehicleWheel w;
    if (kind == VehicleKind::Tracked) {
        w.width = 0.4f, w.antiRoll = 0.0f;
        return w;
    }
    if (kind == VehicleKind::Motorcycle) {
        w.radius = 0.31f, w.width = 0.1f, w.springFrequency = 2.0f, w.antiRoll = 0.0f;
        if (position.z < 0.0f) w.maxSteer = 0.52f, w.brakeTorque = 500.0f;
        else w.drive = 1.0f, w.brakeTorque = 250.0f;
        return w;
    }
    if (position.z < 0.0f) w.maxSteer = 0.6f;  // in front
    else w.drive = 1.0f, w.handbrakeTorque = 4000.0f;
    return w;
}

// Makes wheels of what is attached to the vehicle and called a wheel; without any, adds four at the corners of its
// collider (a motorcycle: two in line, tracks: five on each side). The front ones steer, the rear ones drive.
std::vector<EntityId> addWheels(EditorContext& context, World& world, EntityId vehicle) {
    std::vector<EntityId> wheels;
    for (EntityId e : attachedTo(world, vehicle)) {
        std::string name = labelOf(world, e);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (name.find("wheel") == std::string::npos || world.get<VehicleWheel>(e)) continue;
        VehicleWheel w = wheelAt(world.get<Attachment>(e)->localPosition, kindOf(world, vehicle));
        sizeFromModel(context, world, e, w);
        *world.add<VehicleWheel>(e) = w;
        wheels.push_back(e);
    }
    if (!wheels.empty()) return wheels;
    const Collider* c = world.get<Collider>(vehicle);
    const Transform* t = world.get<Transform>(vehicle);
    const Transform at = t ? *t : Transform{};
    const Vec3 size = c && c->shape == static_cast<uint32_t>(ColliderShape::Box) ? c->size : Vec3{1.8f, 0.6f, 4.2f};
    const Vec3 center = c ? c->center : Vec3{0, 0.6f, 0};
    struct Place {
        std::string name;
        float x, y, z;  // x, z: shares of the collider
    };
    std::vector<Place> places;
    const VehicleKind kind = kindOf(world, vehicle);
    if (kind == VehicleKind::Motorcycle) {
        const float apart = std::max(0.45f, 0.7f / std::max(size.z, 0.1f));  // (wheels do not overlap)
        places = {{"Wheel front", 0, 0.31f, -apart}, {"Wheel rear", 0, 0.31f, apart}};
    } else if (kind == VehicleKind::Tracked) {
        for (int i = 0; i < 10; ++i) places.push_back({(i % 2 ? "Wheel right " : "Wheel left ") + std::to_string(i / 2 + 1), i % 2 ? 0.5f : -0.5f, 0.35f, -0.4f + 0.2f * static_cast<float>(i / 2)});
    } else {
        places = {{"Wheel front left", -0.45f, 0.35f, -0.32f}, {"Wheel front right", 0.45f, 0.35f, -0.32f}, {"Wheel rear left", -0.45f, 0.35f, 0.32f}, {"Wheel rear right", 0.45f, 0.35f, 0.32f}};
    }
    for (const Place& p : places) {
        const Vec3 local{(center.x + p.x * size.x) * at.scale.x, p.y, (center.z + p.z * size.z) * at.scale.z};
        const EntityId e = world.create();
        Attachment a;
        a.parent = vehicle;
        a.localPosition = local;
        *world.add<Transform>(e) = attachedTransform(at, a, Transform{});
        *world.add<Attachment>(e) = a;
        std::snprintf(world.add<Name>(e)->text, sizeof(Name::text), "%s", p.name.c_str());
        *world.add<VehicleWheel>(e) = wheelAt(local, kind);
        wheels.push_back(e);
    }
    return wheels;
}

}  // namespace

bool customizeVehicleField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) {
    const auto hint = [&](const auto& hints) {
        for (const Hint& h : hints)
            if (f.name == h.field) out.tooltip = h.text;
        return out.tooltip != nullptr;
    };
    if (c.name == kVehicleName) {
        const Vehicle& v = *reinterpret_cast<const Vehicle*>(data);
        const bool manual = v.manualGears != 0, listed = v.gearRatios[0] != 0;
        const bool tracked = v.type == static_cast<uint32_t>(VehicleKind::Tracked);
        const bool bike = f.name == "balance" || f.name == "maxLean" || f.name == "leanFrequency" || f.name == "leanDamping";
        const bool track = f.name == "trackInertia" || f.name == "trackDamping" || f.name == "trackTurn" || f.name == "pivotSpeed";
        const bool wheeled = f.name == "wheelSlipRatio" || f.name == "axleSlipRatio" || f.name == "tractionControl" || f.name == "steerHalfSpeed";  // (nothing to do with tracks)
        const bool spaced = f.name == "gears" || f.name == "firstGear" || f.name == "topGear";
        const bool automatic = f.name == "autoReverse" || f.name == "shiftUpRpm" || f.name == "shiftDownRpm" || f.name == "shiftDelay" || f.name == "shiftTime" || f.name == "clutchTime";
        if (((f.name == "clutch" || f.name == "gear") && !manual) || (automatic && manual) || (spaced && listed) || (bike && v.type != static_cast<uint32_t>(VehicleKind::Motorcycle)) || (track && !tracked) || (tracked && wheeled)) {
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (f.name == "type") out.kind = FieldWidget::Kind::Enum, out.options = {TR_NOOP("Wheels"), TR_NOOP("Motorcycle"), TR_NOOP("Tracks")};
        if (f.name == "throttle") out.header = TR_NOOP("Controls");
        if (f.name == "engineOn") out.header = TR_NOOP("Engine");
        if (f.name == "manualGears") out.header = TR_NOOP("Gears");
        if (f.name == "balance") out.header = TR_NOOP("Leaning");
        if (f.name == "trackInertia") out.header = TR_NOOP("Tracks");
        if (f.name == (tracked ? "steerTime" : "tractionControl")) out.header = TR_NOOP("Handling");
        if (f.name == "engineOn" || f.name == "manualGears" || f.name == "autoReverse" || f.name == "balance") out.kind = FieldWidget::Kind::Checkbox;
        if (f.name == "maxTilt" || f.name == "maxLean") out.kind = FieldWidget::Kind::Degrees;
        if (f.name == "throttle" || f.name == "steer") out.kind = FieldWidget::Kind::Slider, out.min = -1.0f, out.max = 1.0f;
        if (f.name == "brake" || f.name == "handbrake" || f.name == "clutch" || f.name == "tractionControl" || f.name == "trackTurn")
            out.kind = FieldWidget::Kind::Slider, out.min = 0.0f, out.max = 1.0f;
        hint(kVehicleHints);
        return true;
    }
    if (c.name == kVehicleWheelName) {
        const VehicleWheel& w = *reinterpret_cast<const VehicleWheel*>(data);
        if (f.name == "vehicle" || (f.name == "position" && w.vehicle == kInvalidEntity && !w.bone[0])) {
            out.kind = FieldWidget::Kind::Hidden;  // (the vehicle: below the fields)
            return true;
        }
        if (f.name == "travelUp") out.header = TR_NOOP("Suspension");
        if (f.name == "maxSteer") out.header = TR_NOOP("Steering, engine and brakes"), out.kind = FieldWidget::Kind::Degrees;
        if (f.name == "slip") out.header = TR_NOOP("Now");
        if (f.name == "steerAngle") out.kind = FieldWidget::Kind::Degrees;
        if (f.name == "grounded") out.kind = FieldWidget::Kind::Checkbox;
        out.readOnly = f.name == "slip" || f.name == "skid" || f.name == "spin" || f.name == "steerAngle" || f.name == "lift" || f.name == "grounded" || f.name == "contact";
        hint(kWheelHints);
        return true;
    }
    if (c.name == kVehicleStateName) {
        out.readOnly = true;
        return true;
    }
    return false;
}

bool drawVehicleExtras(EditorContext& context, World& world, EntityId e, const ComponentDesc& c) {
    const auto warn = [](const char* text) { ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", text); };
    if (c.name == kVehicleName) {
        const RigidBody* body = world.get<RigidBody>(e);
        if (!world.get<Collider>(e) || !body || body->motion != static_cast<uint32_t>(BodyMotion::Dynamic)) warn(tr("Needs a Collider and a dynamic RigidBody."));
        bool changed = false;
        if (Vehicle* v = world.get<Vehicle>(e); v->type != static_cast<uint32_t>(VehicleKind::Wheeled)) {  // a car's values do not suit them
            if (ui::button(tr("Usual values for this type"))) {
                *v = vehicleOf(static_cast<VehicleKind>(v->type));
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Engine, gears and steering of a motorcycle of about 240 kg or a tracked vehicle of about 4000 kg, to start from. The values above are replaced."));
        }
        int wheels = 0;
        for (EntityId w : world.entitiesWith(world.registry().idOf(kVehicleWheelName))) wheels += wheelOf(world, w, e);
        if (wheels) {
            ImGui::TextUnformatted(trf("{} wheels", wheels).c_str());
            return changed;
        }
        warn(tr("It has no wheels yet."));
        const bool clicked = ui::button(tr("Add wheels"));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Makes wheels of the attached entities whose name has \"wheel\" in it; without any, adds new ones: four at the corners, two in line for a motorcycle, five on each side for tracks. The front ones steer, the rear ones drive."));
        return (clicked && !addWheels(context, world, e).empty()) || changed;
    }
    VehicleWheel* wheel = world.get<VehicleWheel>(e);
    const Attachment* attached = world.get<Attachment>(e);
    bool changed = false;
    const bool own = wheel->vehicle == kInvalidEntity;
    const std::string current = own ? std::string(tr("What it is attached to")) : world.alive(wheel->vehicle) ? labelOf(world, wheel->vehicle) : trf("Entity {} (missing)", wheel->vehicle);
    if (ImGui::BeginCombo(tr("Vehicle"), current.c_str())) {
        if (ImGui::Selectable(tr("What it is attached to"), own)) wheel->vehicle = kInvalidEntity, changed = true;
        for (EntityId v : world.entitiesWith(world.registry().idOf(kVehicleName))) {
            ImGui::PushID(static_cast<int>(v));
            if (ImGui::Selectable(labelOf(world, v).c_str(), v == wheel->vehicle)) wheel->vehicle = v, changed = true;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const EntityId vehicle = !own ? wheel->vehicle : attached ? attached->parent : kInvalidEntity;
    if (vehicle == kInvalidEntity || !world.alive(vehicle) || !world.get<Vehicle>(vehicle)) warn(tr("Belongs to no Vehicle: attach it to one, or pick one."));
    return changed;
}

void drawVehicles(const SceneOverlay& view, ClientHost* viewer, bool all) {
    World& world = *view.world;
    const ComponentId wheelId = world.registry().idOf(kVehicleWheelName);
    if (wheelId == kInvalidComponent) return;
    for (EntityId e : world.entitiesWith(wheelId)) {
        const VehicleWheel& w = *world.get<VehicleWheel>(e);
        const Attachment* a = world.get<Attachment>(e);
        const EntityId vehicle = w.vehicle != kInvalidEntity ? w.vehicle : a ? a->parent : kInvalidEntity;
        if (vehicle == kInvalidEntity || !world.alive(vehicle) || (!all && view.selected != e && view.selected != vehicle)) continue;
        const Transform* t = world.get<Transform>(vehicle);
        if (!t) continue;
        Transform at = *t;
        if (viewer) viewer->sampleTransform(vehicle, at);
        const Quat r = normalize(at.rotation);
        const Vec3 up = rotate(r, {0, 1, 0}), right = rotate(r, {1, 0, 0}), ahead = rotate(r, {0, 0, -1});
        const bool mounted = a && a->parent == vehicle && !a->bone[0];
        // (while playing an attached wheel's Attachment is where it is now)
        const Vec3 local = mounted ? a->localPosition - Vec3{0, view.playing ? w.lift : 0.0f, 0} : Vec3{w.position.x * at.scale.x, w.position.y * at.scale.y, w.position.z * at.scale.z};
        const Vec3 rest = at.position + rotate(r, local);
        const ImU32 color = ui::overlayColor(w.drive > 0.0f ? ui::Hue::Orange : ui::Hue::Yellow, view.selected == e ? 1.0f : 0.7f);
        const Vec3 center = rest + up * w.lift;
        const Vec3 along = normalize(ahead * std::cos(w.steerAngle) + right * std::sin(w.steerAngle));
        const Vec3 across = cross(along, up);
        for (const float side : {-0.5f, 0.5f}) {
            Vec3 before{};
            for (int i = 0; i <= 24; ++i) {
                const float angle = 6.2831853f * static_cast<float>(i) / 24.0f;
                const Vec3 p = center + across * (side * w.width) + (along * std::cos(angle) + up * std::sin(angle)) * w.radius;
                if (i) view.line(before, p, color);
                before = p;
            }
        }
        // how far its center moves
        const Vec3 top = rest + up * w.travelUp, bottom = rest - up * w.travelDown;
        view.line(bottom, top, color, 2.0f);
        for (const Vec3& end : {top, bottom}) view.line(end - along * 0.06f, end + along * 0.06f, color, 2.0f);
    }
}

void registerVehicleTool(EditorContext& context, ToolRegistry& tools) {
    tools.add({
        .name = "physics_make_vehicle",
        .title = "Make a vehicle",
        .description =
            "Makes an entity of the edited scene a vehicle that players drive (C#: World.SetOwner(car, player); the owner's client calls "
            "World.Get<Vehicle>(car).SetControls(...)): adds a Collider and a dynamic RigidBody when missing, a Vehicle, and wheels: the entities "
            "given in `wheels` (they are attached to it), else those attached to it whose name has 'wheel' in it, else new ones: four at the "
            "corners of its box collider, two in line for a motorcycle, five on each side for tracks. `type` also sets the engine and gears that suit it. Forward is -Z: wheels in front steer, those behind drive and have the hand brake. Tune the Vehicle and "
            "VehicleWheel fields (maxTorque, gears, springFrequency, grip, drive, maxSteer) with scene_update_entity. One undo step.",
        .input = ToolSchema().integer("id", "Entity id of the vehicle's body", true).choice("type", "What it runs on (default wheels, or what its Vehicle has)", {"wheels", "motorcycle", "tracks"}).number("mass", "kg (default 1300, a motorcycle 240, tracks 4000, or what its RigidBody has)").integerArray("wheels", "Entity ids of the wheels' models"),
        .handler =
            [&context](const ToolArgs& args, ToolCall&) {
                if (context.playSession()) throw ToolError("Stop play mode first (play_stop).");
                World& world = context.editWorld();
                const auto e = static_cast<EntityId>(args.integer("id"));
                if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                std::vector<EntityId> given;
                if (args.has("wheels"))
                    for (const nlohmann::json& id : args.get("wheels")) {
                        if (!id.is_number_integer() || !world.alive(id.get<EntityId>()) || id.get<EntityId>() == e || !world.get<Transform>(id.get<EntityId>()))
                            throw ToolError("wheels: no such entity: " + id.dump());
                        given.push_back(id.get<EntityId>());
                    }
                if (!world.get<Transform>(e)) *world.add<Transform>(e) = Transform{};
                nlohmann::json out{{"id", e}};
                VehicleKind kind = kindOf(world, e);
                if (args.has("type")) kind = args.string("type") == "motorcycle" ? VehicleKind::Motorcycle : args.string("type") == "tracks" ? VehicleKind::Tracked : VehicleKind::Wheeled;
                const bool bike = kind == VehicleKind::Motorcycle, tracked = kind == VehicleKind::Tracked;
                if (!world.get<Collider>(e)) {
                    Collider c;
                    c.size = bike ? Vec3{0.4f, 0.6f, 0.8f} : tracked ? Vec3{2.4f, 0.8f, 5.0f} : Vec3{1.8f, 0.6f, 4.2f};
                    c.center = {0, tracked ? 0.9f : 0.6f, 0};
                    *world.add<Collider>(e) = c;
                    out["addedCollider"] = {{"shape", "box"}, {"size", {c.size.x, c.size.y, c.size.z}}};
                }
                const bool fresh = !world.get<RigidBody>(e);
                if (fresh) *world.add<RigidBody>(e) = RigidBody{};
                RigidBody* body = world.get<RigidBody>(e);
                body->motion = static_cast<uint32_t>(BodyMotion::Dynamic);
                if (args.has("mass")) body->mass = static_cast<float>(std::max(1.0, args.number("mass")));
                else if (fresh) body->mass = bike ? 240.0f : tracked ? 4000.0f : 1300.0f;
                if (!world.get<Vehicle>(e)) *world.add<Vehicle>(e) = vehicleOf(kind);
                else if (kindOf(world, e) != kind) *world.get<Vehicle>(e) = vehicleOf(kind);
                for (EntityId w : given) {
                    const Transform &at = *world.get<Transform>(e), &wheel = *world.get<Transform>(w);
                    const Quat back = conjugate(normalize(at.rotation));
                    Attachment a;
                    a.parent = e;
                    a.localPosition = rotate(back, wheel.position - at.position);
                    a.localRotation = normalize(back * wheel.rotation);
                    *world.add<Attachment>(w) = a;
                    VehicleWheel made = wheelAt(a.localPosition, kind);
                    sizeFromModel(context, world, w, made);
                    *world.add<VehicleWheel>(w) = made;
                }
                bool any = false;
                for (EntityId w : world.entitiesWith(world.registry().idOf(kVehicleWheelName))) any |= wheelOf(world, w, e);
                if (!any) given = addWheels(context, world, e);
                nlohmann::json wheels = nlohmann::json::array();
                for (EntityId w : world.entitiesWith(world.registry().idOf(kVehicleWheelName)))
                    if (wheelOf(world, w, e)) wheels.push_back({{"id", w}, {"radius", world.get<VehicleWheel>(w)->radius}, {"steers", world.get<VehicleWheel>(w)->maxSteer != 0.0f}, {"driven", world.get<VehicleWheel>(w)->drive > 0.0f}});
                out["wheels"] = wheels;
                context.markSceneChanged();
                return ToolResult::json(out);
            },
    });
}

}  // namespace me::editor
