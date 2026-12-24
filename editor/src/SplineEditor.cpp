#include "SplineEditor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

#include <ImGuizmo.h>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/SplineShapes.h"
#include "me/editor/Widgets.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

constexpr float kDegrees = 57.29578f;

Vec3 scaledBy(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }
Vec3 unscaledBy(Vec3 v, Vec3 s) {
    const auto over = [](float a, float b) { return std::abs(b) > 1e-6f ? a / b : a; };
    return {over(v.x, s.x), over(v.y, s.y), over(v.z, s.z)};
}

constexpr const char* kKindLabels[] = {TR_NOOP("Smooth (Catmull-Rom)"), TR_NOOP("With handles (Bezier)"), TR_NOOP("Smoothest, near the points (B-spline)"),
                                       TR_NOOP("Straight"), TR_NOOP("Even shares (roads)")};
static_assert(std::size(kKindLabels) == kSplineKinds);
constexpr const char* kKindNames[] = {"smooth", "bezier", "bspline", "straight", "uniform"};  // for tools
static_assert(std::size(kKindNames) == kSplineKinds);
constexpr const char* kHandleLabels[] = {TR_NOOP("By itself"), TR_NOOP("In one line"), TR_NOOP("Corner")};

constexpr uint32_t mode(SplineHandleMode m) { return static_cast<uint32_t>(m); }

// Handles in one line: the other one turned opposite to the one that was changed, as long as it was.
void align(SplineHandles& h, bool outChanged) {
    const Vec3 lead = outChanged ? h.out : h.in;
    Vec3& other = outChanged ? h.in : h.out;
    if (lengthSq(lead) > 1e-12f) other = normalize(lead) * -std::sqrt(lengthSq(other));
}

}  // namespace

void setSplineShape(EditorContext& context, World& world, EntityId spline, const SplineShape& shape) {
    size_t from = 0;
    EntityId at = spline;
    while (true) {
        const size_t count = std::min<size_t>(shape.points.size() - from, kSplinePoints);
        const bool more = from + count < shape.points.size();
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
        std::fill(std::begin(s->handles), std::end(s->handles), SplineHandles{});
        for (size_t i = 0; i < count; ++i) {
            s->points[i] = shape.points[from + i];
            if (from + i < shape.handles.size()) s->handles[i] = shape.handles[from + i];
        }
        s->next = more ? next : kInvalidEntity;
        from += count;
        if (more) {
            at = next;
            continue;
        }
        while (next != kInvalidEntity && next != spline && world.alive(next) && world.get<Spline>(next)) {  // not needed any more
            const EntityId after = world.get<Spline>(next)->next;
            context.destroyEntity(next);
            next = after;
        }
        return;
    }
}

// ---------------------------------------------------------------- scene view

void SplineEditor::registerPaletteTools(ScenePalette& palette) {
    PaletteTool t;
    t.id = kSplineToolId;
    t.group = TR_NOOP("Curves");
    t.label = TR_NOOP("Curve points");
    t.tooltip = TR_NOOP(
        "Drag the points of the selected Spline (Shift: up and down) or the diamonds between them (a new point). Ctrl+click adds a point at the end, "
        "Alt+click removes one. A click on a point picks this tool too. On a curve with handles, the clicked point shows its own.");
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
    t.options = [this] {
        bool ground = onGround();
        const EntityId e = context_->selectedEntity();
        ImGui::BeginDisabled(staysOnGround_ && staysOnGround_(e));
        if (ImGui::Checkbox(tr("On the ground"), &ground)) {
            context_->packageSettings("core")["splineOnGround"] = ground;
            context_->saveEditorSettings();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("Points are dragged and added on the terrain under the mouse. Off: on a level plane, up and down with Shift."));
    };
    palette.add(std::move(t));
}

void SplineEditor::sceneTool(SceneToolInput& view) {
    if (!view.transformToolActive() || ImGuizmo::IsUsing()) return;
    points(view);
    if (points_ || ends_) context_->scenePalette()->activate(kSplineToolId);
}

bool SplineEditor::onGround() const {
    if (staysOnGround_ && staysOnGround_(context_->selectedEntity())) return true;
    const nlohmann::json& s = context_->packageSettings("core");
    return s.is_object() && s.value("splineOnGround", false);
}

void SplineEditor::end() {
    points_.end(*context_);
    ends_.end(*context_);
}

bool SplineEditor::handles(SceneToolInput& view, SplineShape& shape) {
    const int picked = points_.picked();
    if (shape.kind != SplineKind::Bezier || picked < 0 || points_ || static_cast<size_t>(picked) >= shape.points.size()) {
        ends_.end(*context_);
        return false;
    }
    const auto i = static_cast<size_t>(picked);
    const Transform t = *view.world->get<Transform>(view.selected);
    const Quat rotation = normalize(t.rotation);
    const auto toWorld = [&](Vec3 p) { return t.position + rotate(rotation, scaledBy(p, t.scale)); };
    SplineHandles h = shape.handlesOf(i);
    const Vec3 point = shape.points[i].position;
    const Vec3 where[] = {toWorld(point + h.in), toWorld(point + h.out)};
    const ImU32 color = ui::overlayColor(ui::Hue::Amber);
    for (Vec3 end : where) view.line(toWorld(point), end, color, 1.5f);
    ScenePointsOptions options;
    options.fixed = true;
    options.color = color;
    // under the mouse the point itself goes first: a handle of no length lies on it
    ImVec2 at;
    const bool overPoint = !ends_ && view.project(toWorld(point), at) && std::hypot(at.x - view.mouse.x, at.y - view.mouse.y) < 9.0f;
    const bool hovered = view.hovered;
    view.hovered = hovered && !overPoint;
    const ScenePointsEdit edit = ends_.update(*context_, view, where, options);
    view.hovered = hovered;
    if (edit.kind != ScenePointsEdit::Kind::Move) return false;
    const bool out = edit.index == 1;
    (out ? h.out : h.in) = unscaledBy(rotate(conjugate(rotation), edit.position - t.position), t.scale) - point;
    if (h.mode == mode(SplineHandleMode::Auto)) h.mode = mode(SplineHandleMode::Aligned);
    if (h.mode == mode(SplineHandleMode::Aligned)) align(h, out);
    shape.handles.resize(shape.points.size());
    shape.handles[i] = h;
    return true;
}

void SplineEditor::points(SceneToolInput& view) {
    const bool usable = !view.playing && view.world && view.selected != kInvalidEntity && view.world->alive(view.selected) &&
                        view.world->get<Spline>(view.selected) && view.world->get<Transform>(view.selected);
    if (!usable || edited_ != view.selected) {
        end();
        points_.pick(-1);
        edited_ = usable ? view.selected : kInvalidEntity;
        if (!usable) return;
    }
    World& world = *view.world;
    const Transform t = *world.get<Transform>(view.selected);
    const Quat rotation = normalize(t.rotation);
    SplineShape shape = splineShape(world, view.selected);
    if (handles(view, shape)) setSplineShape(*context_, world, view.selected, shape);
    std::vector<Vec3> where;
    where.reserve(shape.points.size());
    for (const SplinePoint& p : shape.points) where.push_back(t.position + rotate(rotation, scaledBy(p.position, t.scale)));

    ScenePointsOptions options;
    options.closed = shape.closed && shape.points.size() > 2;
    options.append = !view.transformToolActive();
    const auto middle = [&](size_t i) {  // of a piece, as the entity stands
        SplineShape halves = shape;
        halves.split(i, 0.5f);
        return t.position + rotate(rotation, scaledBy(halves.points[i + 1].position, t.scale));
    };
    options.between = middle;
    if (onGround())
        options.ground = [&](Vec3& hit) {
            float along = 0.0f;
            if (!ground_ || !ground_(view.rayOrigin, view.rayDirection, along)) return false;
            hit = view.rayOrigin + view.rayDirection * along;
            return true;
        };
    const bool hovered = view.hovered;
    if (!points_) view.hovered = hovered && !ends_ && !view.captureMouse;  // (the mouse is on a handle: the points are only drawn)
    const ScenePointsEdit edit = points_.update(*context_, view, where, options);
    view.hovered = hovered;
    if (edit.kind == ScenePointsEdit::Kind::None) return;
    const Vec3 own = unscaledBy(rotate(conjugate(rotation), edit.position - t.position), t.scale);
    shape.handles.resize(shape.points.size());
    const auto at = static_cast<std::ptrdiff_t>(edit.index);
    switch (edit.kind) {
        case ScenePointsEdit::Kind::Move: shape.points[edit.index].position = own; break;
        case ScenePointsEdit::Kind::Insert:
            if (edit.index < shape.points.size() || options.closed) {
                shape.split(edit.index - 1, 0.5f);
            } else {
                shape.points.push_back({own, shape.points.empty() ? 0.0f : shape.points.back().roll});
                shape.handles.emplace_back();
            }
            break;
        case ScenePointsEdit::Kind::Remove:
            shape.points.erase(shape.points.begin() + at);
            shape.handles.erase(shape.handles.begin() + at);
            break;
        default: return;
    }
    setSplineShape(*context_, world, view.selected, shape);
}

void SplineEditor::drawSceneOverlay(const SceneOverlay& view) {
    if (!view.world) return;
    World& world = *view.world;
    const ComponentId id = world.registry().idOf(kSplineName);
    if (id == kInvalidComponent) return;
    std::vector<EntityId> parts;  // those that only continue another one
    for (EntityId e : world.entitiesWith(id))
        if (const EntityId next = world.get<Spline>(e)->next; next != kInvalidEntity) parts.push_back(next);
    std::sort(parts.begin(), parts.end());
    for (EntityId e : world.entitiesWith(id)) {
        const bool selected = e == view.selected;
        if ((view.playing && !selected) || std::binary_search(parts.begin(), parts.end(), e)) continue;
        const PlacedSpline path = placedSpline(world, e);
        if (!path) continue;
        const ImU32 color = ui::overlayColor(ui::Hue::Cyan, selected ? 1.0f : 0.5f);
        const float length = path.curve->length();
        const int n = std::clamp(static_cast<int>(length * 2.0f), 64, 600);
        Vec3 last = path.at(0.0f).position;
        for (int i = 1; i <= n; ++i) {
            const Vec3 p = path.at(length * static_cast<float>(i) / static_cast<float>(n)).position;
            view.line(last, p, color, selected ? 2.5f : 1.5f);
            last = p;
        }
        if (!selected) continue;
        const ImU32 faint = ui::overlayColor(ui::Hue::Cyan, 0.6f);
        // a curve that passes by its points: the lines between them, so it shows which bend is whose
        if (const SplineShape shape = splineShape(world, e); shape.kind == SplineKind::BSpline) {
            const Transform* t = world.get<Transform>(e);
            const auto toWorld = [&](size_t i) { return path.position + rotate(path.rotation, t ? scaledBy(shape.points[i].position, t->scale) : shape.points[i].position); };
            const size_t count = shape.points.size();
            for (size_t i = 0; i + 1 < count + (shape.closed && count > 2 ? 1 : 0); ++i) view.line(toWorld(i), toWorld((i + 1) % count), ui::overlayColor(ui::Hue::Cyan, 0.3f), 1.0f);
        }
        // sleepers across it (how it banks), every fourth with an arrow the way it goes
        const float spacing = std::max(1.0f, length / 200.0f);
        for (int i = 0; static_cast<float>(i) * spacing <= length; ++i) {
            const PlacedSplinePlace p = path.at(static_cast<float>(i) * spacing);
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

// ---------------------------------------------------------------- inspector

bool SplineEditor::customizeField(const ComponentDesc& component, const FieldDesc& f, const uint8_t*, FieldWidget& out) {
    if (component.name != kSplineName) return false;
    if (f.name == "count" || f.name == "points" || f.name == "next" || f.name == "handles") {  // the list below the fields
        out.kind = FieldWidget::Kind::Hidden;
    } else if (f.name == "kind") {
        out.kind = FieldWidget::Kind::Enum;
        out.options.assign(std::begin(kKindLabels), std::end(kKindLabels));
        out.tooltip = TR_NOOP(
            "How the curve goes from point to point.\nSmooth: through every point, by itself. With handles: through every point, each with handles that say "
            "which way and how far it swings. Smoothest: near the points, only through the first and the last one (cameras, fast tracks). Straight: "
            "corners at the points. Even shares: what roads and rivers of terrains are.");
    } else if (f.name == "closed") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.tooltip = TR_NOOP("The last point is joined to the first (needs three points).");
    } else if (f.name == "carryUp") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.label = tr("Carry up along");
        out.tooltip = TR_NOOP("Off: up is as close to the entity's Y as the curve allows (rails, roads, cables). On: up is carried along the curve, so it goes "
                              "over the top of a loop upside down (roller coasters).");
    } else {
        return false;
    }
    return true;
}

bool SplineEditor::drawHandles(SplineShape& shape, size_t point) {
    shape.handles.resize(shape.points.size());
    SplineHandles& h = shape.handles[point];
    bool changed = false;
    ImGui::PushID("handles");
    int current = static_cast<int>(std::min<uint32_t>(h.mode, 2));
    ImGui::TextUnformatted(trf("Handles of point {}", point + 1).c_str());
    if (!ui::beginProperties("##handles")) {
        ImGui::PopID();
        return false;
    }
    ui::propertyRow(tr("Bend"), tr("By itself: a smooth curve without setting anything. In one line: you set the handles and the curve stays smooth. Corner: each handle its own way."));
    if (ImGui::BeginCombo("##mode", tr(kHandleLabels[current]))) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::Selectable(tr(kHandleLabels[i]), i == current) && i != current) {
                if (current == 0) h = shape.handlesOf(point);  // from where it is now
                h.mode = static_cast<uint32_t>(i);
                if (i == 1) align(h, true);
                if (i == 0) h = {};
                changed = true;
            }
        ImGui::EndCombo();
    }
    SplineHandles shown = shape.handlesOf(point);
    ImGui::BeginDisabled(h.mode == mode(SplineHandleMode::Auto));
    ui::propertyRow(tr("From"), tr("Where the curve comes from, relative to the point. The longer, the wider the bend."));
    const bool in = ImGui::DragFloat3("##in", &shown.in.x, 0.05f, 0.0f, 0.0f, "%.2f");
    ui::propertyRow(tr("To"), tr("Where the curve goes to, relative to the point. The longer, the wider the bend."));
    const bool out = ImGui::DragFloat3("##out", &shown.out.x, 0.05f, 0.0f, 0.0f, "%.2f");
    ImGui::EndDisabled();
    ui::endProperties();
    if (in || out) {
        if (shown.mode == mode(SplineHandleMode::Aligned)) align(shown, out);
        h = shown;
        changed = true;
    }
    ImGui::PopID();
    return changed;
}

bool SplineEditor::drawComponentExtras(World& world, EntityId e, const ComponentDesc& component) {
    if (component.name != kSplineName || !world.get<Spline>(e)) return false;
    SplineShape shape = splineShape(world, e);
    std::vector<SplinePoint>& all = shape.points;
    const PlacedSpline path = placedSpline(world, e);
    if (path) ImGui::TextUnformatted(trf("{} points, {:.2f} m", all.size(), path.curve->length()).c_str());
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
            const bool picked = e == edited_ && points_.picked() == i;
            if (ImGui::Selectable(label, picked, ImGuiSelectableFlags_AllowOverlap)) {
                edited_ = e;
                points_.pick(i);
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
    const int picked = e == edited_ ? points_.picked() : -1;
    if (shape.kind == SplineKind::Bezier) {
        if (picked >= 0 && picked < static_cast<int>(all.size())) changed |= drawHandles(shape, static_cast<size_t>(picked));
        else ui::hint(tr("Click a point (its number, or in the scene view) to set its handles."));
    }
    if (inserted >= 0) {
        const auto i = static_cast<size_t>(inserted);
        if (i + 1 < all.size()) {
            shape.split(i, 0.5f);
        } else {
            SplinePoint p = all[i];
            p.position = p.position + (i > 0 ? all[i].position - all[i - 1].position : Vec3{0, 0, -5});  // on the same way
            all.push_back(p);
        }
        edited_ = e;
        points_.pick(inserted + 1);
        changed = true;
    } else if (removed >= 0) {
        shape.handles.resize(all.size());
        all.erase(all.begin() + removed);
        shape.handles.erase(shape.handles.begin() + removed);
        points_.pick(-1);
        changed = true;
    }
    if (ui::button(tr("Reverse"), ui::Icon::None, tr("The curve goes the other way: the last point becomes the first."))) {
        shape.reverse();
        points_.pick(-1);
        changed = true;
    }
    if (changed) setSplineShape(*context_, world, e, shape);
    return changed;
}

// ---------------------------------------------------------------- creating, tools for AI assistants

void SplineEditor::drawMenu(Menu menu) {
    if (menu != Menu::Entity) return;
    if (ImGui::MenuItem(tr("Spline"), nullptr, false, context_->playSession() == nullptr)) createSpline();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A curve in space: rails, a cable, a road, the way of a camera."));
}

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
        .name = "spline_set",
        .title = "Make or change a curve",
        .description =
            "A curve through points (a Spline component): rails, a lift's shaft, a cable, a road, the way of a camera. Bodies ride on it with "
            "physics_add_joint type 'path'. kind: smooth (through the points), bezier (with handles), bspline (near the points, the smoothest), "
            "straight, uniform (roads). Without id it makes a new entity. Points are in world space unless local = true; any number of them. One undo step. "
            "Returns the curve's length and where along it each point is, for limits and motor targets.",
        .input = ToolSchema()
                     .integer("id", "Entity to give the curve to or whose curve to change (default: a new entity at the first point)")
                     .string("name", "Name of a new entity (default Spline)")
                     .property("points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 4}}},
                                          {"description", "Points [x, y, z] or [x, y, z, roll]: roll in radians banks the curve there, to the right when looking along it"}},
                               true)
                     .choice("kind", "How it goes from point to point (default: as it is, smooth for a new one)", {std::begin(kKindNames), std::end(kKindNames)})
                     .property("handles", {{"type", "array"}, {"items", {{"type", {"array", "null"}}, {"items", {{"type", "number"}}}, {"minItems", 6}, {"maxItems", 6}}},
                                           {"description", "bezier: for each point null (a smooth bend by itself) or [inX, inY, inZ, outX, outY, outZ], relative to the "
                                                           "point: where the curve comes from and where it goes to. Not opposite to each other: a corner"}})
                     .boolean("local", "Points are in the entity's space (default false)")
                     .boolean("closed", "The last point is joined to the first (default: as it is, false for a new one)")
                     .boolean("carryUp", "Up is carried along the curve, for loops (default: as it is, false for a new one)"),
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                World& world = context_->editWorld();
                const nlohmann::json& given = args.get("points");
                if (!given.is_array() || given.size() < 2) throw ToolError("points: at least two points [x, y, z].");
                SplineShape shape;
                std::vector<SplinePoint>& points = shape.points;
                for (const auto& p : given) {
                    if (!p.is_array() || (p.size() != 3 && p.size() != 4) || !std::all_of(p.begin(), p.end(), [](const auto& v) { return v.is_number(); }))
                        throw ToolError("points: each is [x, y, z] or [x, y, z, roll], numbers only.");
                    points.push_back({{p[0].template get<float>(), p[1].template get<float>(), p[2].template get<float>()}, p.size() == 4 ? p[3].template get<float>() : 0.0f});
                }
                const nlohmann::json& ends = args.get("handles");
                if (ends.is_array()) {
                    if (ends.size() != given.size()) throw ToolError("handles: one entry (or null) for each point.");
                    for (const auto& h : ends) {
                        SplineHandles& to = shape.handles.emplace_back();
                        if (h.is_null()) continue;
                        if (!h.is_array() || h.size() != 6 || !std::all_of(h.begin(), h.end(), [](const auto& v) { return v.is_number(); }))
                            throw ToolError("handles: each is null or [inX, inY, inZ, outX, outY, outZ].");
                        to.in = {h[0].template get<float>(), h[1].template get<float>(), h[2].template get<float>()};
                        to.out = {h[3].template get<float>(), h[4].template get<float>(), h[5].template get<float>()};
                        const float straight = std::sqrt(lengthSq(to.in) * lengthSq(to.out));
                        to.mode = mode(straight > 0.0f && dot(to.in, to.out) < -0.9999f * straight ? SplineHandleMode::Aligned : SplineHandleMode::Free);
                    }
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
                    const Quat back = conjugate(normalize(t.rotation));
                    for (SplinePoint& p : points) p.position = unscaledBy(rotate(back, p.position - t.position), t.scale);
                    for (SplineHandles& h : shape.handles) {
                        h.in = unscaledBy(rotate(back, h.in), t.scale);
                        h.out = unscaledBy(rotate(back, h.out), t.scale);
                    }
                }
                setSplineShape(*context_, world, e, shape);
                Spline* s = world.get<Spline>(e);
                if (args.has("kind")) {
                    const std::string kind = args.string("kind");
                    const auto found = std::find(std::begin(kKindNames), std::end(kKindNames), kind);
                    if (found == std::end(kKindNames)) throw ToolError("Unknown kind '" + kind + "'.");
                    s->kind = static_cast<uint32_t>(found - std::begin(kKindNames));
                } else if (ends.is_array()) {
                    s->kind = static_cast<uint32_t>(SplineKind::Bezier);
                }
                s->closed = args.boolean("closed", s->closed != 0) ? 1u : 0u;
                s->carryUp = args.boolean("carryUp", s->carryUp != 0) ? 1u : 0u;
                context_->markSceneChanged();
                nlohmann::json out{{"id", e}, {"points", points.size()}, {"closed", s->closed != 0}, {"kind", kKindNames[std::min(s->kind, kSplineKinds - 1)]}};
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
