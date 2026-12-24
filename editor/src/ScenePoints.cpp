#include "me/editor/ScenePoints.h"

#include <algorithm>
#include <cmath>

#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"

namespace me::editor {

namespace {

// Where the mouse points on the horizontal plane at `height`. False: at the horizon or above it.
bool onPlane(const SceneToolInput& view, float height, Vec3& out) {
    if (std::abs(view.rayDirection.y) < 1e-4f) return false;
    const float along = (height - view.rayOrigin.y) / view.rayDirection.y;
    if (along <= 0.0f || along > 1.0e5f) return false;
    out = view.rayOrigin + view.rayDirection * along;
    return true;
}

float snapped(float v, float step) { return step > 0.0f ? std::round(v / step) * step : v; }

}  // namespace

void ScenePoints::end(EditorContext& context) {
    if (dragged_ < 0) return;
    dragged_ = -1;
    context.holdUndoStep(false);
    context.markSceneChanged();
}

ScenePointsEdit ScenePoints::update(EditorContext& context, SceneToolInput& view, std::span<const Vec3> points, const ScenePointsOptions& options) {
    ScenePointsEdit edit;
    const ImGuiIO& io = ImGui::GetIO();
    const int count = static_cast<int>(points.size());
    if (dragged_ >= count) end(context);
    if (picked_ >= count) picked_ = -1;

    const auto isOver = [&](ImVec2 at, float radius) {
        const float dx = at.x - view.mouse.x, dy = at.y - view.mouse.y;
        return view.hovered && dx * dx + dy * dy < radius * radius;
    };
    const bool full = options.fixed || options.maxPoints != 0 && points.size() >= options.maxPoints;
    int hovered = -1, between = -1;
    Vec3 betweenAt;
    for (int i = 0; i < count; ++i) {
        ImVec2 s;
        if (view.project(points[i], s) && isOver(s, 9.0f)) hovered = i;
    }
    // the diamonds first, so points are drawn over them
    for (int i = 0; !full && i < (options.closed ? count : count - 1); ++i) {
        const Vec3 p = options.between ? options.between(static_cast<size_t>(i)) : (points[i] + points[(i + 1) % count]) * 0.5f;
        ImVec2 s;
        if (!view.project(p, s)) continue;
        const bool over = hovered < 0 && dragged_ < 0 && isOver(s, 7.0f);
        if (over) {
            between = i;
            betweenAt = p;
        }
        const float r = over ? 5.0f : 4.0f;
        view.draw->AddQuadFilled(ImVec2(s.x, s.y - r), ImVec2(s.x + r, s.y), ImVec2(s.x, s.y + r), ImVec2(s.x - r, s.y),
                                 ui::color(ui::Role::PictureMark, over ? 0.9f : 0.47f));
    }
    for (int i = 0; i < count; ++i) {
        ImVec2 s;
        if (!view.project(points[i], s)) continue;
        view.draw->AddCircleFilled(s, 6.0f, i == dragged_ || i == hovered ? ui::color(ui::Role::PictureMark) : options.color ? options.color : ui::accentColor());
        view.draw->AddCircle(s, i == picked_ && !options.fixed ? 8.0f : 6.0f, i == picked_ && !options.fixed ? ui::color(ui::Role::PictureMark) : ui::color(ui::Role::PictureBack, 0.63f), 0, 1.5f);
    }

    Vec3 ground;
    const bool adds = options.append && view.hovered && io.KeyCtrl && !full && hovered < 0 && between < 0 && dragged_ < 0 &&
                      (options.ground ? options.ground(ground) : onPlane(view, count ? points[count - 1].y : 0.0f, ground));
    if (hovered >= 0 || between >= 0 || dragged_ >= 0 || adds) {
        view.captureMouse = true;
        view.hideGizmo = true;
    }
    const auto drag = [&](int index, Vec3 from) {
        dragged_ = picked_ = index;
        height_ = from.y;
        context.holdUndoStep(true);
    };

    if (view.hovered && dragged_ < 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (hovered >= 0 && io.KeyAlt && !options.fixed) {
            if (points.size() > options.minPoints) {
                edit = {ScenePointsEdit::Kind::Remove, static_cast<size_t>(hovered), points[hovered]};
                picked_ = -1;
                context.markSceneChanged();
            }
        } else if (hovered >= 0) {
            drag(hovered, points[hovered]);
        } else if (between >= 0) {
            edit = {ScenePointsEdit::Kind::Insert, static_cast<size_t>(between) + 1, betweenAt};
            drag(between + 1, betweenAt);
        } else if (adds) {
            edit = {ScenePointsEdit::Kind::Insert, points.size(), ground};
            picked_ = count;
            context.markSceneChanged();
        }
        return edit;
    }
    if (dragged_ < 0) return edit;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        end(context);
        return edit;
    }
    if (io.MouseDelta.x == 0.0f && io.MouseDelta.y == 0.0f) return edit;  // a click alone moves nothing
    Vec3 p = points[dragged_];
    if (options.ground) {
        if (!options.ground(p)) return edit;
    } else if (io.KeyShift) {
        // up and down: as far as the mouse goes on the screen, at the point's distance from the camera
        ImVec2 at, above;
        const float unit = std::max(0.1f, 0.05f * std::sqrt(lengthSq(p - view.cameraPosition)));
        const float pixels = view.project(p, at) && view.project(p + Vec3{0, unit, 0}, above) ? std::max(8.0f, std::abs(above.y - at.y)) : 50.0f;
        height_ -= io.MouseDelta.y * unit / pixels;
        p.y = view.snap ? snapped(height_, view.snapMove) : height_;
    } else {
        if (!onPlane(view, height_, p)) return edit;
        p.y = points[dragged_].y;
        if (view.snap) {
            p.x = snapped(p.x, view.snapMove);
            p.z = snapped(p.z, view.snapMove);
        }
    }
    return {ScenePointsEdit::Kind::Move, static_cast<size_t>(dragged_), p};
}

}  // namespace me::editor
