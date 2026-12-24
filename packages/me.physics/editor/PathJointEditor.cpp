#include "PathJointEditor.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {
Vec3 scaledBy(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }
}  // namespace

void PathJointEditor::drawPath(const SceneOverlay& view, World& world, const Joint& joint, Vec3 anchor, ImU32 color) {
    const PlacedSpline path = placedSpline(world, joint.spline);
    if (!path.curve) return;
    const float length = path.curve->length();
    if (joint.limits && joint.limitMax >= joint.limitMin) {
        const float lo = path.curve->closed() ? joint.limitMin : std::clamp(joint.limitMin, 0.0f, length);
        const float hi = path.curve->closed() ? std::min(joint.limitMax, lo + length) : std::clamp(joint.limitMax, lo, length);
        const int n = std::clamp(static_cast<int>((hi - lo) * 2.0f), 8, 600);
        Vec3 last = path.at(lo).position;
        for (int i = 1; i <= n; ++i) {
            const Vec3 p = path.at(lo + (hi - lo) * static_cast<float>(i) / static_cast<float>(n)).position;
            view.line(last, p, color, 3.0f);
            last = p;
        }
        for (float end : {lo, hi}) {
            const PlacedSplinePlace p = path.at(end);
            view.line(p.position - p.up * 0.25f, p.position + p.up * 0.25f, color, 3.0f);
        }
    }
    const PlacedSplinePlace place = path.at(path.closest(anchor));
    view.line(anchor, place.position, color, 1.5f);
    view.line(place.position, place.position + place.tangent * 0.6f, color, 2.5f);
    if (static_cast<JointMotor>(joint.motor) == JointMotor::Position) {  // where the motor takes it
        const PlacedSplinePlace target = path.at(joint.motorTarget);
        const Vec3 side = cross(target.tangent, target.up) * 0.35f;
        view.line(target.position - side, target.position + side, color, 3.0f);
        view.line(target.position, target.position + target.up * 0.7f, color, 2.0f);
    }
}

void PathJointEditor::putOnPath(World& world, EntityId body, const Joint& joint, const PlacedSpline& path, float along, bool turn) {
    Transform* t = world.get<Transform>(body);
    if (!t) return;
    const Vec3 anchor = scaledBy(joint.anchor, t->scale);
    const Quat own = normalize(t->rotation);
    const PlacedSplinePlace to = path.at(along);
    Quat rotation = own;
    if (turn) {
        SplinePlace frame;  // what looks along the curve and what is up, in the body's space
        if (lengthSq(joint.normal) > 1e-12f) {
            frame.tangent = lengthSq(joint.axis) > 1e-12f ? normalize(joint.axis) : Vec3{0, 0, -1};
            const Vec3 up = joint.normal - frame.tangent * dot(joint.normal, frame.tangent);
            if (lengthSq(up) > 1e-8f) frame.up = normalize(up);
        }
        rotation = to.rotation() * conjugate(frame.rotation());
    } else if (static_cast<PathTurn>(joint.pathTurn) != PathTurn::Keep && static_cast<PathTurn>(joint.pathTurn) != PathTurn::Free) {
        const PlacedSplinePlace from = path.at(path.closest(t->position + rotate(own, anchor)));
        rotation = to.rotation() * conjugate(from.rotation()) * own;
    }
    t->rotation = normalize(rotation);
    t->position = to.position - rotate(t->rotation, anchor);
}

bool PathJointEditor::drawPathExtras(World& world, EntityId e, Joint& joint) {
    bool changed = false;
    const auto label = [&](EntityId s) {
        const Name* name = world.get<Name>(s);
        return name && name->text[0] ? std::string(name->text) : trf("Entity {}", s);
    };
    const bool none = joint.spline == kInvalidEntity;
    const std::string current = none ? std::string(tr("None")) : world.alive(joint.spline) ? label(joint.spline) : trf("Entity {} (missing)", joint.spline);
    if (ImGui::BeginCombo(tr("Path (Spline)"), current.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (EntityId s : world.entitiesWith(world.registry().idOf(kSplineName))) {
            ImGui::PushID(static_cast<int>(s));
            if (ImGui::Selectable(label(s).c_str(), s == joint.spline)) {
                joint.spline = s;
                changed = true;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The entity whose curve the body moves along (Entity > Spline makes one)."));
    const PlacedSpline path = placedSpline(world, joint.spline);
    if (!path.curve) {
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs an entity with a Spline: the joint waits for one."));
        return changed;
    }
    const EntityId body = joint.body != kInvalidEntity ? joint.body : e;
    const Transform* t = world.alive(body) ? world.get<Transform>(body) : nullptr;
    if (!t || context_->playSession()) return changed;
    const Vec3 anchor = t->position + rotate(normalize(t->rotation), scaledBy(joint.anchor, t->scale));
    float along = path.closest(anchor);
    const float length = path.curve->length();
    if (ImGui::SliderFloat(tr("Place"), &along, 0.0f, length, "%.2f m")) {
        putOnPath(world, body, joint, path, along, false);
        changed = true;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Moves the body along the curve, in meters from its first point. It starts there."));
    if (ui::button(tr("Turn along the path"), ui::Icon::None,
                   tr("Puts the body on the curve, looking along it (its -Z, or the axis and the normal when a normal is given)."))) {
        putOnPath(world, body, joint, path, along, true);
        changed = true;
    }
    return changed;
}

}  // namespace me::editor
