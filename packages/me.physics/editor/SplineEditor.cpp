#include "SplineEditor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <ImGuizmo.h>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

constexpr const char* kPointsToolId = "me.physics.spline";
constexpr float kDegrees = 57.29578f;

Vec3 scaledBy(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }
Vec3 unscaledBy(Vec3 v, Vec3 s) {
    const auto over = [](float a, float b) { return std::abs(b) > 1e-6f ? a / b : a; };
    return {over(v.x, s.x), over(v.y, s.y), over(v.z, s.z)};
}

}  // namespace

SplinePlace SplineEditor::Placed::at(float distance) const {
    SplinePlace p = curve->at(distance);
    p.position = position + rotate(rotation, p.position);
    p.tangent = rotate(rotation, p.tangent);
    p.up = rotate(rotation, p.up);
    return p;
}

float SplineEditor::Placed::closest(Vec3 point) const { return curve->closest(rotate(conjugate(rotation), point - position)); }

SplineEditor::Placed SplineEditor::placed(const World& world, EntityId spline) {
    Placed out;
    const Transform* t = spline != kInvalidEntity && world.alive(spline) && world.get<Spline>(spline) ? world.get<Transform>(spline) : nullptr;
    if (!t) return out;
    out.curve = curves_.curve(world, spline);
    out.position = t->position;
    out.rotation = normalize(t->rotation);
    return out;
}

void SplineEditor::setPoints(World& world, EntityId spline, const std::vector<SplinePoint>& points) {
    size_t from = 0;
    EntityId at = spline;
    while (true) {
        const size_t count = std::min<size_t>(points.size() - from, kSplinePoints);
        const bool more = from + count < points.size();
        EntityId next = world.get<Spline>(at)->next;
        const bool has = next != kInvalidEntity && world.alive(next) && world.get<Spline>(next);
        if (more && !has) {
            next = world.create();
            world.add<Transform>(next);
            std::snprintf(world.add<Name>(next)->text, sizeof(Name::text), "%s", "Spline points");
            world.add<Spline>(next)->count = 0;
        }
        Spline* s = world.get<Spline>(at);  // (after the changes above: components may have moved)
        s->count = static_cast<uint32_t>(count);
        std::fill(std::begin(s->points), std::end(s->points), SplinePoint{});
        std::copy_n(points.begin() + static_cast<std::ptrdiff_t>(from), count, s->points);
        s->next = more ? next : kInvalidEntity;
        from += count;
        if (more) {
            at = next;
            continue;
        }
        while (next != kInvalidEntity && next != spline && world.alive(next) && world.get<Spline>(next)) {  // not needed any more
            const EntityId after = world.get<Spline>(next)->next;
            context_->destroyEntity(next);
            next = after;
        }
        return;
    }
}

// ---------------------------------------------------------------- scene view

void SplineEditor::registerPaletteTool(ScenePalette& palette) {
    PaletteTool t;
    t.id = kPointsToolId;
    t.group = TR_NOOP("Physics");
    t.label = TR_NOOP("Curve points");
    t.tooltip = TR_NOOP(
        "Drag the points of the selected Spline (Shift: up and down) or the diamonds between them (a new point). Ctrl+click adds a point at the end, "
        "Alt+click removes one. A click on a point picks this tool too.");
    t.icon = ui::Icon::Link;
    t.available = [this] {
        if (context_->playSession()) return false;
        const World& world = context_->editWorld();
        const EntityId e = context_->selectedEntity();
        return e != kInvalidEntity && world.alive(e) && world.get<Spline>(e) && world.get<Transform>(e);
    };
    t.unavailableHint = TR_NOOP("Select an entity with a Spline.");
    t.deactivate = [this] { end(); };
    t.scene = [this](SceneToolInput& view) { points(view); };
    palette.add(std::move(t));
}

void SplineEditor::sceneTool(SceneToolInput& view) {
    if (!view.transformToolActive() || ImGuizmo::IsUsing()) return;
    points(view);
    if (handles_) context_->scenePalette()->activate(kPointsToolId);
}

void SplineEditor::end() { handles_.end(*context_); }

void SplineEditor::points(SceneToolInput& view) {
    const bool usable = !view.playing && view.world && view.selected != kInvalidEntity && view.world->alive(view.selected) &&
                        view.world->get<Spline>(view.selected) && view.world->get<Transform>(view.selected);
    if (!usable || edited_ != view.selected) {
        end();
        handles_.pick(-1);
        edited_ = usable ? view.selected : kInvalidEntity;
        if (!usable) return;
    }
    World& world = *view.world;
    const Transform t = *world.get<Transform>(view.selected);
    const Quat rotation = normalize(t.rotation);
    std::vector<SplinePoint> all = splinePoints(world, view.selected);
    std::vector<Vec3> where;
    where.reserve(all.size());
    for (const SplinePoint& p : all) where.push_back(t.position + rotate(rotation, scaledBy(p.position, t.scale)));

    ScenePointsOptions options;
    options.closed = world.get<Spline>(view.selected)->closed != 0 && all.size() > 2;
    options.append = !view.transformToolActive();
    const Placed path = placed(world, view.selected);
    if (path.curve)
        options.between = [&](size_t i) {  // on the curve, halfway between where it passes the two points
            const float length = path.curve->length();
            const float a = path.closest(where[i]);
            float b = path.closest(where[(i + 1) % where.size()]);
            if (b < a) b = options.closed ? b + length : a;
            return path.at(0.5f * (a + b)).position;
        };
    const ScenePointsEdit edit = handles_.update(*context_, view, where, options);
    if (edit.kind == ScenePointsEdit::Kind::None) return;
    const auto at = all.begin() + static_cast<std::ptrdiff_t>(edit.index);
    const Vec3 own = unscaledBy(rotate(conjugate(rotation), edit.position - t.position), t.scale);
    switch (edit.kind) {
        case ScenePointsEdit::Kind::Move: at->position = own; break;
        case ScenePointsEdit::Kind::Insert: {
            const float before = all[edit.index ? edit.index - 1 : 0].roll, after = all[edit.index % all.size()].roll;
            all.insert(at, SplinePoint{own, edit.index == all.size() && !options.closed ? before : 0.5f * (before + after)});
            break;
        }
        case ScenePointsEdit::Kind::Remove: all.erase(at); break;
        default: return;
    }
    setPoints(world, view.selected, all);
}

void SplineEditor::drawCurves(const SceneOverlay& view, bool all) {
    if (!view.world || (view.playing && !all)) return;
    World& world = *view.world;
    const ComponentId id = world.registry().idOf(kSplineName);
    if (id == kInvalidComponent) return;
    std::vector<EntityId> parts;  // those that only continue another one
    for (EntityId e : world.entitiesWith(id))
        if (const EntityId next = world.get<Spline>(e)->next; next != kInvalidEntity) parts.push_back(next);
    for (EntityId e : world.entitiesWith(id)) {
        if (std::find(parts.begin(), parts.end(), e) != parts.end()) continue;
        const Placed path = placed(world, e);
        if (!path.curve) continue;
        const bool selected = e == view.selected;
        const ImU32 color = ui::overlayColor(ui::Hue::Cyan, selected ? 1.0f : 0.5f);
        const float length = path.curve->length();
        const int n = std::clamp(static_cast<int>(length * 2.0f), 16, 600);
        Vec3 last = path.at(0.0f).position;
        for (int i = 1; i <= n; ++i) {
            const Vec3 p = path.at(length * static_cast<float>(i) / static_cast<float>(n)).position;
            view.line(last, p, color, selected ? 2.5f : 1.5f);
            last = p;
        }
        if (!selected) continue;
        // sleepers across it (how it banks), every fourth with an arrow the way it goes
        const float spacing = std::max(1.0f, length / 200.0f);
        const ImU32 faint = ui::overlayColor(ui::Hue::Cyan, 0.6f);
        for (int i = 0; static_cast<float>(i) * spacing <= length; ++i) {
            const SplinePlace p = path.at(static_cast<float>(i) * spacing);
            const Vec3 side = cross(p.tangent, p.up);
            view.line(p.position - side * 0.3f, p.position + side * 0.3f, faint);
            if (i % 4) continue;
            const Vec3 tip = p.position + p.tangent * 0.4f;
            view.line(p.position - side * 0.3f, tip, faint);
            view.line(p.position + side * 0.3f, tip, faint);
            view.line(p.position, p.position + p.up * 0.4f, ui::overlayColor(ui::Hue::Green, 0.7f));
        }
    }
}

void SplineEditor::drawPath(const SceneOverlay& view, World& world, const Joint& joint, Vec3 anchor, ImU32 color) {
    const Placed path = placed(world, joint.spline);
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
            const SplinePlace p = path.at(end);
            view.line(p.position - p.up * 0.25f, p.position + p.up * 0.25f, color, 3.0f);
        }
    }
    const SplinePlace place = path.at(path.closest(anchor));
    view.line(anchor, place.position, color, 1.5f);
    view.line(place.position, place.position + place.tangent * 0.6f, color, 2.5f);
    if (static_cast<JointMotor>(joint.motor) == JointMotor::Position) {  // where the motor takes it
        const SplinePlace target = path.at(joint.motorTarget);
        const Vec3 side = cross(target.tangent, target.up) * 0.35f;
        view.line(target.position - side, target.position + side, color, 3.0f);
        view.line(target.position, target.position + target.up * 0.7f, color, 2.0f);
    }
}

// ---------------------------------------------------------------- inspector

bool SplineEditor::customizeSplineField(const FieldDesc& f, FieldWidget& out) const {
    if (f.name == "count" || f.name == "points" || f.name == "next") {  // the list below the fields
        out.kind = FieldWidget::Kind::Hidden;
        return true;
    }
    if (f.name != "closed" && f.name != "carryUp") return false;
    out.kind = FieldWidget::Kind::Checkbox;
    if (f.name == "closed") {
        out.tooltip = TR_NOOP("The last point is joined to the first (needs three points).");
    } else {
        out.label = tr("Carry up along");
        out.tooltip = TR_NOOP("Off: up is as close to the entity's Y as the curve allows (rails, roads, cables). On: up is carried along the curve, so it goes "
                              "over the top of a loop upside down (roller coasters).");
    }
    return true;
}

bool SplineEditor::drawInspector(World& world, EntityId e) {
    if (!world.get<Spline>(e)) return false;
    std::vector<SplinePoint> all = splinePoints(world, e);
    const Placed path = placed(world, e);
    if (path.curve) ImGui::TextUnformatted(trf("{} points, {:.2f} m", all.size(), path.curve->length()).c_str());
    else ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No curve: it needs two points apart from each other."));
    bool changed = false;
    int removed = -1, inserted = -1;
    const float row = ImGui::GetFrameHeightWithSpacing();
    const float height = row * (static_cast<float>(std::min<size_t>(all.size(), 10)) + 1.0f) + 4.0f;
    if (ImGui::BeginTable("##points", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0.0f, height))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("0000").x);
        ImGui::TableSetupColumn(tr("Position"), 0, 3.0f);
        ImGui::TableSetupColumn(tr("Roll"), 0, 1.0f);
        ImGui::TableSetupColumn("##buttons", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight() * 2.0f + ImGui::GetStyle().ItemSpacing.x);
        ImGui::TableHeadersRow();
        for (int i = 0; i < static_cast<int>(all.size()); ++i) {
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            char label[16];
            std::snprintf(label, sizeof(label), "%d", i + 1);
            const bool picked = e == edited_ && handles_.picked() == i;
            if (ImGui::Selectable(label, picked, ImGuiSelectableFlags_AllowOverlap)) {
                edited_ = e;
                handles_.pick(i);
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat3("##position", &all[i].position.x, 0.05f, 0.0f, 0.0f, "%.2f");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            float roll = all[i].roll * kDegrees;
            if (ImGui::DragFloat("##roll", &roll, 0.5f, 0.0f, 0.0f, "%.0f°")) {
                all[i].roll = roll / kDegrees;
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How the curve banks here, in degrees: to the right when looking along it."));
            ImGui::TableNextColumn();
            if (ui::iconButton("add", ui::Icon::Plus, tr("A new point after this one"))) inserted = i;
            ImGui::SameLine();
            ImGui::BeginDisabled(all.size() <= 2);
            if (ui::iconButton("remove", ui::Icon::Minus, tr("Remove this point"))) removed = i;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (inserted >= 0) {
        const auto i = static_cast<size_t>(inserted);
        SplinePoint p = all[i];
        if (i + 1 < all.size()) {
            p.position = (all[i].position + all[i + 1].position) * 0.5f;
            p.roll = 0.5f * (all[i].roll + all[i + 1].roll);
        } else {
            p.position = p.position + (i > 0 ? all[i].position - all[i - 1].position : Vec3{0, 0, -5});  // on the same way
        }
        all.insert(all.begin() + inserted + 1, p);
        edited_ = e;
        handles_.pick(inserted + 1);
        changed = true;
    } else if (removed >= 0) {
        all.erase(all.begin() + removed);
        handles_.pick(-1);
        changed = true;
    }
    if (ui::button(tr("Reverse"), ui::Icon::None, tr("The curve goes the other way: the last point becomes the first."))) {
        std::reverse(all.begin(), all.end());
        for (SplinePoint& p : all) p.roll = -p.roll;  // (right is left the other way)
        handles_.pick(-1);
        changed = true;
    }
    if (changed) setPoints(world, e, all);
    return changed;
}

void SplineEditor::putOnPath(World& world, EntityId body, const Joint& joint, const Placed& path, float along, bool turn) {
    Transform* t = world.get<Transform>(body);
    if (!t) return;
    const Vec3 anchor = scaledBy(joint.anchor, t->scale);
    const Quat own = normalize(t->rotation);
    const SplinePlace to = path.at(along);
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
        const SplinePlace from = path.at(path.closest(t->position + rotate(own, anchor)));
        rotation = to.rotation() * conjugate(from.rotation()) * own;
    }
    t->rotation = normalize(rotation);
    t->position = to.position - rotate(t->rotation, anchor);
}

bool SplineEditor::drawPathExtras(World& world, EntityId e, Joint& joint) {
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
    const Placed path = placed(world, joint.spline);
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
    if (ImGui::SliderFloat(tr("Place on the path"), &along, 0.0f, length, "%.2f m")) {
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

// ---------------------------------------------------------------- creating, tools for AI assistants

void SplineEditor::createSpline() {
    World& world = context_->editWorld();
    const EntityId e = context_->createEntity("Spline");
    Spline s;
    s.count = 3;
    s.points[0] = {{-6.0f, 0.0f, 0.0f}, 0.0f};
    s.points[1] = {{0.0f, 0.0f, -3.0f}, 0.0f};
    s.points[2] = {{6.0f, 0.0f, 0.0f}, 0.0f};
    *world.add<Spline>(e) = s;
    context_->selectEntity(e);
    context_->markSceneChanged();
}

void SplineEditor::registerTools(ToolRegistry& tools) {
    tools.add({
        .name = "physics_set_spline",
        .title = "Make or change a curve",
        .description =
            "A smooth curve through points (a Spline component): rails, a lift's shaft, a cable, a roller coaster. Bodies ride on it with physics_add_joint "
            "type 'path'. Without id it makes a new entity. Points are in world space unless local = true; any number of them. One undo step. "
            "Returns the curve's length and where along it each point is, for limits and motor targets.",
        .input = ToolSchema()
                     .integer("id", "Entity to give the curve to or whose curve to change (default: a new entity at the first point)")
                     .string("name", "Name of a new entity (default Spline)")
                     .property("points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 4}}},
                                          {"description", "Points [x, y, z] or [x, y, z, roll]: roll in radians banks the curve there, to the right when looking along it"}},
                               true)
                     .boolean("local", "Points are in the entity's space (default false)")
                     .boolean("closed", "The last point is joined to the first (default: as it is, false for a new one)")
                     .boolean("carryUp", "Up is carried along the curve, for loops (default: as it is, false for a new one)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                World& world = context_->editWorld();
                const nlohmann::json& given = args.get("points");
                if (!given.is_array() || given.size() < 2) throw ToolError("points: at least two points [x, y, z].");
                std::vector<SplinePoint> points;
                for (const auto& p : given) {
                    if (!p.is_array() || (p.size() != 3 && p.size() != 4) || !std::all_of(p.begin(), p.end(), [](const auto& v) { return v.is_number(); }))
                        throw ToolError("points: each is [x, y, z] or [x, y, z, roll], numbers only.");
                    points.push_back({{p[0].template get<float>(), p[1].template get<float>(), p[2].template get<float>()}, p.size() == 4 ? p[3].template get<float>() : 0.0f});
                }
                const bool local = args.boolean("local", false);
                EntityId e = kInvalidEntity;
                if (args.has("id")) {
                    e = static_cast<EntityId>(args.integer("id"));
                    if (!world.alive(e)) throw ToolError("No entity " + std::to_string(e) + " in the edited scene.");
                } else {
                    e = context_->createEntity(args.string("name", "Spline").c_str());
                    if (!local) *world.get<Transform>(e) = Transform{.position = points.front().position};
                }
                if (!world.get<Transform>(e)) world.add<Transform>(e);
                if (!world.get<Spline>(e)) world.add<Spline>(e);
                if (!local) {
                    const Transform t = *world.get<Transform>(e);
                    for (SplinePoint& p : points) p.position = unscaledBy(rotate(conjugate(normalize(t.rotation)), p.position - t.position), t.scale);
                }
                setPoints(world, e, points);
                Spline* s = world.get<Spline>(e);
                s->closed = args.boolean("closed", s->closed != 0) ? 1u : 0u;
                s->carryUp = args.boolean("carryUp", s->carryUp != 0) ? 1u : 0u;
                context_->markSceneChanged();
                nlohmann::json out{{"id", e}, {"points", points.size()}, {"closed", s->closed != 0}};
                const auto curve = splineCurve(world, e);
                if (!curve) throw ToolError("No two of the points are apart from each other: there is no curve.");
                out["length"] = curve->length();
                nlohmann::json along = nlohmann::json::array();
                const Vec3 scale = world.get<Transform>(e)->scale;
                float last = 0.0f;
                for (const SplinePoint& p : points) {  // from one to the next, so a curve that crosses itself is measured along its own way
                    last = &p == points.data() ? 0.0f : curve->closestFrom(scaledBy(p.position, scale), last, last, curve->length());
                    along.push_back(last);
                }
                out["pointsAt"] = along;
                return ToolResult::json(out);
            },
    });
}

}  // namespace me::editor
