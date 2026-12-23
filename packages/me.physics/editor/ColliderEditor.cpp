#include "ColliderEditor.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <ImGuizmo.h>

#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/physics/CollisionMesh.h"
#include "me/physics/ConvexHull.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

constexpr float kPi = 3.14159265f;

Vec3 scaled(Vec3 v, Vec3 s) { return {v.x * s.x, v.y * s.y, v.z * s.z}; }

// Where a line comes closest to a ray, as a distance along the line (both directions of length 1).
bool closestOnLine(Vec3 origin, Vec3 direction, Vec3 rayOrigin, Vec3 rayDirection, float& along) {
    const Vec3 w = origin - rayOrigin;
    const float b = render::dot(direction, rayDirection), d = render::dot(direction, w), e = render::dot(rayDirection, w);
    const float denominator = 1.0f - b * b;
    if (denominator < 1e-4f) return false;  // looking along it
    along = (b * e - d) / denominator;
    return true;
}

}  // namespace

bool colliderPose(const World& world, EntityId e, const ClientHost* viewer, ColliderPose& pose) {
    const ColliderComponents ids(world.registry());
    pose = {};
    pose.body = colliderBody(world, ids, e);
    if (pose.body == kInvalidEntity || !world.alive(pose.body)) return false;
    const Transform* at = world.get(ids.transform, pose.body);
    if (!at) return false;
    Transform t = *at;
    if (viewer) viewer->sampleTransform(pose.body, t);
    const ColliderPlace place = colliderPlace(world, ids, e);
    const Quat r = normalize(t.rotation);
    pose.position = t.position + rotate(r, place.position);
    pose.rotation = normalize(r * place.rotation);
    if (const Transform* own = world.get(ids.transform, e)) pose.scale = own->scale;
    return true;
}

std::vector<EntityId> shapesOfBody(const World& world, EntityId body) {
    std::vector<EntityId> parts;
    const ColliderComponents ids(world.registry());
    if (ids.collider.id == kInvalidComponent) return parts;
    for (EntityId e : world.entitiesWith(ids.collider.id))
        if (colliderBody(world, ids, e) == body) parts.push_back(e);
    std::sort(parts.begin(), parts.end(), [&](EntityId a, EntityId b) { return (a == body) != (b == body) ? a == body : a < b; });
    return parts;
}

// ---------------------------------------------------------------- outlines

const ColliderOutlines::Edges& ColliderOutlines::edges(uint64_t asset, bool hull) {
    static const Edges none;
    if (!asset) return none;
    const std::filesystem::path file = context_.assets().importedPath(asset, ".col");
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(file, ec);
    if (ec) return none;
    Edges& edges = edges_[hull][asset];
    if (edges.stamp == stamp && !edges.points.empty()) return edges;
    edges = {stamp, {}};
    CollisionMesh mesh;
    if (!readCollisionMesh(file, mesh)) return edges;
    if (hull) mesh.indices = convexHull(mesh.vertices);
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

void ColliderOutlines::draw(const World& world, EntityId e, const Collider& c, const ColliderPose& pose, const Line& drawLine) {
    if (usesModel(c)) {
        uint64_t asset = c.mesh;
        if (!asset)
            if (const Model* model = world.get<Model>(e)) asset = model->mesh;
        const auto toWorld = [&](Vec3 v) { return pose.position + rotate(pose.rotation, scaled(v, pose.scale)); };
        const Edges& list = edges(asset, c.shape == static_cast<uint32_t>(ColliderShape::ConvexHull));
        for (size_t i = 0; i + 1 < list.points.size(); i += 2) drawLine(toWorld(list.points[i]), toWorld(list.points[i + 1]));
        return;
    }
    const ColliderMeasures m = measureCollider(c, pose.scale);
    const Vec3 center = pose.position + rotate(pose.rotation, m.center);
    const Quat rotation = normalize(pose.rotation * m.rotation);
    const auto line = [&](Vec3 a, Vec3 b) { drawLine(center + rotate(rotation, a), center + rotate(rotation, b)); };
    // an arc around `at` in the plane of u and v
    const auto arc = [&](Vec3 at, Vec3 u, Vec3 v, float radius, float from = 0.0f, float to = 2.0f * kPi) {
        const int n = 24;
        Vec3 previous{};
        for (int i = 0; i <= n; ++i) {
            const float a = from + (to - from) * static_cast<float>(i) / n;
            const Vec3 p = at + u * (std::cos(a) * radius) + v * (std::sin(a) * radius);
            if (i) line(previous, p);
            previous = p;
        }
    };
    const Vec3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
    const float half = 0.5f * m.height;
    switch (static_cast<ColliderShape>(c.shape)) {
        case ColliderShape::Sphere:
            arc({}, X, Z, m.radius);
            arc({}, X, Y, m.radius);
            arc({}, Z, Y, m.radius);
            break;
        case ColliderShape::Capsule:
        case ColliderShape::TaperedCapsule: {
            // two balls and the cone that touches both
            const float r0 = m.radius, r1 = c.shape == static_cast<uint32_t>(ColliderShape::Capsule) ? m.radius : m.topRadius;
            const Vec3 low = Y * (r0 - half), high = Y * (half - r1);
            const float apart = high.y - low.y, lean = apart > 1e-4f ? (r0 - r1) / apart : 2.0f;
            if (std::abs(lean) >= 1.0f && apart > 1e-4f) {  // one ball holds the other
                const float r = std::max(r0, r1);
                const Vec3 at = r0 > r1 ? low : high;
                arc(at, X, Z, r);
                arc(at, X, Y, r);
                arc(at, Z, Y, r);
                break;
            }
            const float angle = std::asin(std::clamp(apart > 1e-4f ? lean : 0.0f, -1.0f, 1.0f)), s = std::sin(angle), k = std::cos(angle);
            const Vec3 a = low + Y * (r0 * s), b = high + Y * (r1 * s);
            arc(a, X, Z, r0 * k);
            arc(b, X, Z, r1 * k);
            for (Vec3 d : {X, Z, X * -1.0f, Z * -1.0f}) line(a + d * (r0 * k), b + d * (r1 * k));
            for (Vec3 d : {X, Z}) {
                arc(low, d, Y, r0, -kPi - angle, angle);
                arc(high, d, Y, r1, angle, kPi - angle);
            }
            break;
        }
        case ColliderShape::Cylinder:
        case ColliderShape::TaperedCylinder: {
            const float top = c.shape == static_cast<uint32_t>(ColliderShape::Cylinder) ? m.radius : m.topRadius;
            arc(Y * -half, X, Z, m.radius);
            if (top > 0.0f) arc(Y * half, X, Z, top);
            for (Vec3 d : {X, Z, X * -1.0f, Z * -1.0f}) line(Y * -half + d * m.radius, Y * half + d * top);
            break;
        }
        case ColliderShape::Plane: {
            const float h = m.half.x;
            for (int i = 0; i <= 4; ++i) {  // a grid, and which side is solid
                const float k = h * (static_cast<float>(i) * 0.5f - 1.0f);
                line({k, 0, -h}, {k, 0, h});
                line({-h, 0, k}, {h, 0, k});
            }
            line({}, Y * std::min(1.0f, 0.25f * h));
            break;
        }
        default: {
            Vec3 p[8];
            for (int i = 0; i < 8; ++i) p[i] = {(i & 1) ? m.half.x : -m.half.x, (i & 2) ? m.half.y : -m.half.y, (i & 4) ? m.half.z : -m.half.z};
            const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (const auto& edge : edges) line(p[edge[0]], p[edge[1]]);
            break;
        }
    }
}

// ---------------------------------------------------------------- the tool

namespace {
enum Kind { kSizeX, kSizeY, kSizeZ, kHeight, kRadius, kTopRadius, kPlane };
}

void ColliderTool::registerTool(ScenePalette& palette) {
    PaletteTool t;
    t.id = kColliderToolId;
    t.group = TR_NOOP("Physics");
    t.label = TR_NOOP("Edit collider");
    t.tooltip = TR_NOOP("Drag the dots of the selected collider to resize it (Shift: both sides at once), the gizmo to move or turn it. The model stays where it is.");
    t.drawIcon = [](ImDrawList* draw, ImVec2 center, float size, ImU32 color) {  // an outline with its dots
        const float h = 0.36f * size, dot = std::max(1.5f, 0.11f * size);
        draw->AddRect(ImVec2(center.x - h, center.y - h), ImVec2(center.x + h, center.y + h), color, 0.0f, std::max(1.0f, size / 16.0f));
        for (const ImVec2 d : {ImVec2(-h, 0), ImVec2(h, 0), ImVec2(0, -h), ImVec2(0, h)}) draw->AddCircleFilled(ImVec2(center.x + d.x, center.y + d.y), dot, color);
    };
    t.available = [this] {
        if (context_.playSession()) return false;
        const World& world = context_.editWorld();
        const EntityId e = context_.selectedEntity();
        return e != kInvalidEntity && world.alive(e) && world.get<Collider>(e);
    };
    t.unavailableHint = TR_NOOP("Select an entity with a Collider.");
    t.deactivate = [this] { endDrag(); };
    t.scene = [this](SceneToolInput& view) { scene(view); };
    t.options = [this] { options(); };
    palette.add(std::move(t));
}

std::vector<ColliderTool::Handle> ColliderTool::handles(const Collider& c, const ColliderMeasures& m) const {
    std::vector<Handle> out;
    const float half = 0.5f * m.height;
    const auto around = [&](int kind, float radius, float y) {
        for (Vec3 d : {Vec3{1, 0, 0}, Vec3{-1, 0, 0}, Vec3{0, 0, 1}, Vec3{0, 0, -1}}) out.push_back({kind, d * radius + Vec3{0, y, 0}, d});
    };
    const auto ends = [&] {
        out.push_back({kHeight, {0, half, 0}, {0, 1, 0}});
        out.push_back({kHeight, {0, -half, 0}, {0, -1, 0}});
    };
    switch (static_cast<ColliderShape>(c.shape)) {
        case ColliderShape::Box:
            for (float s : {1.0f, -1.0f}) {
                out.push_back({kSizeX, {s * m.half.x, 0, 0}, {s, 0, 0}});
                out.push_back({kSizeY, {0, s * m.half.y, 0}, {0, s, 0}});
                out.push_back({kSizeZ, {0, 0, s * m.half.z}, {0, 0, s}});
            }
            break;
        case ColliderShape::Sphere:
            around(kRadius, m.radius, 0.0f);
            out.push_back({kRadius, {0, m.radius, 0}, {0, 1, 0}});
            out.push_back({kRadius, {0, -m.radius, 0}, {0, -1, 0}});
            break;
        case ColliderShape::Capsule:
        case ColliderShape::Cylinder:
            ends();
            around(kRadius, m.radius, 0.0f);
            break;
        case ColliderShape::TaperedCapsule:
        case ColliderShape::TaperedCylinder: {
            const bool capsule = c.shape == static_cast<uint32_t>(ColliderShape::TaperedCapsule);
            ends();
            around(kRadius, m.radius, capsule ? m.radius - half : -half);
            // (the tip of a cone: a little beside it, so the dots do not sit on one another)
            around(kTopRadius, std::max(m.topRadius, 0.15f * m.radius), capsule ? half - m.topRadius : half);
            break;
        }
        case ColliderShape::Plane: around(kPlane, m.half.x, 0.0f); break;
        default: break;  // collides as a model: nothing to drag
    }
    return out;
}

Collider ColliderTool::resized(const Collider& start, const ColliderMeasures& m, Vec3 scale, const Handle& handle, float by, bool bothSides) {
    Collider c = start;
    const auto unscaled = [](float v, float s) { return s > 1e-6f ? v / s : v; };
    // one side moves and the other stays: the center goes half the way
    const auto stretch = [&](float& size, float now, float s) {
        const float wanted = std::max(kMinColliderSize, now + (bothSides ? 2.0f * by : by));
        size = unscaled(wanted, s);
        if (bothSides) return;
        const Vec3 moved = rotate(m.rotation, handle.direction * (0.5f * (wanted - now)));
        const auto divided = [](float v, float s) { return std::abs(s) > 1e-6f ? v / s : 0.0f; };
        c.center = start.center + Vec3{divided(moved.x, scale.x), divided(moved.y, scale.y), divided(moved.z, scale.z)};
    };
    switch (handle.kind) {
        case kSizeX: stretch(c.size.x, 2.0f * m.half.x, m.stretch.x); break;
        case kSizeY: stretch(c.size.y, 2.0f * m.half.y, m.stretch.y); break;
        case kSizeZ: stretch(c.size.z, 2.0f * m.half.z, m.stretch.z); break;
        case kHeight: stretch(c.height, m.height, m.stretch.y); break;
        case kRadius: c.radius = unscaled(std::max(kMinColliderSize, m.radius + by), m.round); break;
        case kTopRadius: c.topRadius = unscaled(std::max(0.0f, m.topRadius + by), m.round); break;
        case kPlane: {
            const float wanted = std::max(kMinColliderSize, 2.0f * (m.half.x + by));
            c.size.x = unscaled(wanted, m.stretch.x);
            c.size.z = unscaled(wanted, m.stretch.z);
            break;
        }
    }
    return c;
}

void ColliderTool::scene(SceneToolInput& view) {
    ColliderPose pose;
    Collider* c = !view.playing && view.world && view.selected != kInvalidEntity && view.world->alive(view.selected) ? view.world->get<Collider>(view.selected) : nullptr;
    if (!c || !colliderPose(*view.world, view.selected, nullptr, pose)) {
        endDrag();
        return;
    }
    view.hideGizmo = true;
    if (drag_ && drag_->entity != view.selected) endDrag();
    const ColliderMeasures m = measureCollider(*c, pose.scale);
    const Vec3 center = pose.position + rotate(pose.rotation, m.center);
    const Quat rotation = normalize(pose.rotation * m.rotation);

    const std::vector<Handle> dots = handles(*c, m);
    std::vector<ImVec2> screen(dots.size());
    std::vector<uint8_t> visible(dots.size());
    size_t hover = dots.size();
    float nearest = 81.0f;
    for (size_t i = 0; i < dots.size(); ++i) {
        visible[i] = view.project(center + rotate(rotation, dots[i].position), screen[i]);
        const float dx = screen[i].x - view.mouse.x, dy = screen[i].y - view.mouse.y, d = dx * dx + dy * dy;
        if (visible[i] && view.hovered && d < nearest) {
            nearest = d;
            hover = i;
        }
    }
    const bool onDot = hover < dots.size() || drag_;

    // the gizmo: the shape's center, or its rotation
    if (!usesModel(*c)) {
        const bool turning = turning_ && c->shape != static_cast<uint32_t>(ColliderShape::Sphere);
        render::Mat4 matrix{};
        const Vec3 axes[3] = {rotate(rotation, Vec3{1, 0, 0}), rotate(rotation, Vec3{0, 1, 0}), rotate(rotation, Vec3{0, 0, 1})};
        for (int i = 0; i < 3; ++i) {
            matrix.m[i][0] = axes[i].x;
            matrix.m[i][1] = axes[i].y;
            matrix.m[i][2] = axes[i].z;
            matrix.m[i][3] = 0.0f;
        }
        matrix.m[3][0] = center.x;
        matrix.m[3][1] = center.y;
        matrix.m[3][2] = center.z;
        matrix.m[3][3] = 1.0f;
        ImGuizmo::SetOrthographic(false);
        ImGuizmo::SetDrawlist(view.draw);
        ImGuizmo::SetRect(view.origin.x, view.origin.y, view.size.x, view.size.y);
        ImGuizmo::Enable(!onDot);
        const float snap = turning ? view.snapAngle : view.snapMove;
        const float snaps[3] = {snap, snap, snap};
        const bool changed = ImGuizmo::Manipulate(&view.view.m[0][0], &view.projectionGL.m[0][0], turning ? ImGuizmo::ROTATE : ImGuizmo::TRANSLATE,
                                                  view.gizmoLocal ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &matrix.m[0][0], nullptr, view.snap ? snaps : nullptr);
        ImGuizmo::Enable(true);
        const bool used = !onDot && ImGuizmo::IsUsing();
        if (used != gizmoUsed_) {
            gizmoUsed_ = used;
            context_.holdUndoStep(used);
        }
        if (used || (!onDot && ImGuizmo::IsOver())) view.captureMouse = true;
        if (changed && used) {
            if (turning) {
                float r[3][3];
                for (int i = 0; i < 3; ++i) {
                    const Vec3 axis = render::normalize(Vec3{matrix.m[i][0], matrix.m[i][1], matrix.m[i][2]});
                    r[0][i] = axis.x;
                    r[1][i] = axis.y;
                    r[2][i] = axis.z;
                }
                c->rotation = normalize(conjugate(pose.rotation) * quatFromMatrix(r));
            } else {
                const Vec3 local = rotate(conjugate(pose.rotation), Vec3{matrix.m[3][0], matrix.m[3][1], matrix.m[3][2]} - pose.position);
                const auto divided = [](float v, float s, float keep) { return std::abs(s) > 1e-6f ? v / s : keep; };
                c->center = {divided(local.x, pose.scale.x, c->center.x), divided(local.y, pose.scale.y, c->center.y), divided(local.z, pose.scale.z, c->center.z)};
            }
            context_.markSceneChanged();
        }
    }

    // the dots
    if (onDot) view.captureMouse = true;
    if (!drag_ && hover < dots.size() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        Drag d;
        d.entity = view.selected;
        d.handle = hover;
        d.grabbed = dots[hover];
        d.start = *c;
        d.measures = m;
        d.origin = center + rotate(rotation, dots[hover].position);
        d.direction = rotate(rotation, dots[hover].direction);
        if (closestOnLine(d.origin, d.direction, view.rayOrigin, view.rayDirection, d.grabbedAt)) {
            drag_ = d;
            context_.holdUndoStep(true);
        }
    }
    if (drag_) {
        float along = 0.0f;
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            endDrag();
        } else if (closestOnLine(drag_->origin, drag_->direction, view.rayOrigin, view.rayDirection, along)) {
            float by = along - drag_->grabbedAt;
            if (view.snap && view.snapMove > 0.0f) by = std::round(by / view.snapMove) * view.snapMove;
            const Collider next = resized(drag_->start, drag_->measures, pose.scale, drag_->grabbed, by, ImGui::GetIO().KeyShift);
            if (next.size.x != c->size.x || next.size.y != c->size.y || next.size.z != c->size.z || next.height != c->height || next.radius != c->radius ||
                next.topRadius != c->topRadius || next.center.x != c->center.x || next.center.y != c->center.y || next.center.z != c->center.z) {
                *c = next;
                context_.markSceneChanged();
            }
        }
    }
    for (size_t i = 0; i < dots.size(); ++i) {
        if (!visible[i]) continue;
        const bool hot = drag_ ? i == drag_->handle : i == hover;
        view.draw->AddCircleFilled(screen[i], hot ? 7.0f : 5.0f, ui::overlayColor(hot ? ui::Hue::Yellow : ui::Hue::Cyan));
    }

    // the other shapes of the body: a dot in the middle of each, a click goes on with it
    for (EntityId other : shapesOfBody(*view.world, pose.body)) {
        ColliderPose at;
        if (other == view.selected || !colliderPose(*view.world, other, nullptr, at)) continue;
        const Collider& shape = *view.world->get<Collider>(other);
        const Vec3 middle = usesModel(shape) ? at.position : at.position + rotate(at.rotation, measureCollider(shape, at.scale).center);
        ImVec2 p;
        if (!view.project(middle, p)) continue;
        const float dx = p.x - view.mouse.x, dy = p.y - view.mouse.y;
        const bool hot = view.hovered && !view.captureMouse && dx * dx + dy * dy < 81.0f;
        view.draw->AddCircle(p, hot ? 8.0f : 6.0f, ui::overlayColor(hot ? ui::Hue::Yellow : ui::Hue::Green), 0, 2.0f);
        if (!hot) continue;
        view.captureMouse = true;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            context_.selectEntity(other);
            break;
        }
    }
}

void ColliderTool::options() {
    const World& world = context_.editWorld();
    const EntityId e = context_.selectedEntity();
    const Collider* c = e != kInvalidEntity && world.alive(e) ? world.get<Collider>(e) : nullptr;
    if (!c) return;
    if (usesModel(*c)) {
        ImGui::TextWrapped("%s", tr("This shape collides as its model: there is nothing to drag. Attach the entity to its body to place it."));
    } else {
        ImGui::BeginDisabled(c->shape == static_cast<uint32_t>(ColliderShape::Sphere));
        if (ui::button(tr("Move"), ui::Icon::Move, tr("The gizmo moves the shape (Center)."), !turning_)) turning_ = false;
        ImGui::SameLine();
        if (ui::button(tr("Rotate"), ui::Icon::Rotate, tr("The gizmo turns the shape (Rotation)."), turning_)) turning_ = true;
        ImGui::EndDisabled();
    }
    const ColliderComponents ids(world.registry());
    const EntityId body = colliderBody(world, ids, e);
    if (body != kInvalidEntity && world.alive(body))
        if (ui::button(tr("Add collider"), ui::Icon::Plus, tr("One more shape on the same body: a new entity attached to it."))) addPart_(body);
}

void ColliderTool::endDrag() {
    if (drag_ || gizmoUsed_) context_.holdUndoStep(false);
    drag_.reset();
    gizmoUsed_ = false;
}

}  // namespace me::editor
