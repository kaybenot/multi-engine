// The scene view of terrains (package me.terrain): brushes under the mouse, the ramp and the
// stamp, volume outlines and the points of roads and rivers, clicks on terrains and volumes.
#include <algorithm>
#include <cmath>

#include "TerrainEditor.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

constexpr float kPi = 3.14159265358979f;

// Where a volume's marker is (clicked to select it).
Vec3 markerOf(const PlacedVolume& pv) {
    const uint32_t s = pv.volume.shape;
    if ((s == static_cast<uint32_t>(TerrainShape::Road) || s == static_cast<uint32_t>(TerrainShape::River)) && pv.volume.pointCount > 0)
        return pv.position + pv.volume.points[0];
    return pv.position;
}

ImU32 toolColor(TerrainMode mode, BrushTool tool, bool invert) {
    if (mode == TerrainMode::Paint) return tool == BrushTool::RestoreAuto || invert ? ui::overlayColor(ui::Hue::Orange) : ui::overlayColor(ui::Hue::Sky);
    if (mode == TerrainMode::Holes) return invert ? ui::overlayColor(ui::Hue::Green) : ui::overlayColor(ui::Hue::Red);
    switch (tool) {
        case BrushTool::Raise: return invert ? ui::overlayColor(ui::Hue::Coral) : ui::overlayColor(ui::Hue::Green);
        case BrushTool::Lower: return invert ? ui::overlayColor(ui::Hue::Green) : ui::overlayColor(ui::Hue::Coral);
        case BrushTool::Smooth: return ui::overlayColor(ui::Hue::Sky);
        case BrushTool::Flatten:
        case BrushTool::SetHeight: return ui::overlayColor(ui::Hue::Amber);
        case BrushTool::Erosion:
        case BrushTool::Thermal: return ui::overlayColor(ui::Hue::Sand);
        default: return ui::color(ui::Role::PictureMark, 0.9f);
    }
}

}  // namespace

// ============================================================================ picking

bool TerrainEditor::raycastScene(const World& world, Vec3 origin, Vec3 direction, float& distance, EntityId& entity) {
    float best = 1e9f;
    bool any = false;
    float t = 0.0f;
    uint32_t e = 0;
    if (raycastTerrain(world, origin, direction, 100000.0f, t, e)) {
        best = t;
        entity = e;
        any = true;
    }
    // volumes have no surface: their markers (a small ball, bigger far away) are clicked
    for (const PlacedVolume& pv : volumesOf(world)) {
        const Vec3 m = markerOf(pv);
        const Vec3 to = m - origin;
        const float along = dot(to, direction);
        if (along <= 0.0f) continue;
        const float r = std::max(0.8f, along * 0.012f);
        const float d2 = lengthSq(to) - along * along;
        if (d2 > r * r) continue;
        const float hit = along - std::sqrt(r * r - d2);
        if (hit < best) {
            best = hit;
            entity = static_cast<EntityId>(pv.id);
            any = true;
        }
    }
    if (any) distance = best;
    return any;
}

// ============================================================================ overlay

void TerrainEditor::drawSceneOverlay(const SceneOverlay& view) {
    if (!view.world || view.playing) return;
    const World& world = *view.world;
    for (const PlacedVolume& pv : volumesOf(world)) {
        const bool selected = static_cast<EntityId>(pv.id) == view.selected;
        const ImU32 color = selected ? ui::accentColor() : ui::overlayColor(ui::Hue::Amber, 0.43f);
        const float thickness = selected ? 2.2f : 1.3f;
        const auto shape = static_cast<TerrainShape>(pv.volume.shape);
        std::vector<Vec3> outline = volumeOutline(pv, 64);
        const bool spline = shape == TerrainShape::Road || shape == TerrainShape::River;
        // footprints lie on the ground (plateaus and ramps show their top)
        for (Vec3& p : outline) {
            if (spline) {
                p.y += 0.3f;
                continue;
            }
            const TerrainSample s = sampleTerrain(world, p, false);
            if (shape == TerrainShape::Plateau) p.y = pv.position.y + 0.2f;
            else if (s.found) p.y = s.height + 0.3f;
        }
        for (size_t i = 0; i + 1 < outline.size(); ++i) view.line(outline[i], outline[i + 1], color, thickness);
        if (spline && selected) {
            // the flat band's edges
            const float half = std::max(pv.volume.width, 0.1f) * 0.5f;
            const std::vector<Vec3> pts = volumeSpline(pv, 2.0f);
            for (size_t i = 0; i + 1 < pts.size(); ++i) {
                Vec3 dir = pts[i + 1] - pts[i];
                dir.y = 0.0f;
                const float len = std::sqrt(lengthSq(dir));
                if (len < 1e-4f) continue;
                const Vec3 side{-dir.z / len * half, 0.0f, dir.x / len * half};
                view.line(pts[i] + side + Vec3{0, 0.3f, 0}, pts[i + 1] + side + Vec3{0, 0.3f, 0}, ui::overlayColor(ui::Hue::Amber, 0.35f), 1.0f);
                view.line(pts[i] - side + Vec3{0, 0.3f, 0}, pts[i + 1] - side + Vec3{0, 0.3f, 0}, ui::overlayColor(ui::Hue::Amber, 0.35f), 1.0f);
            }
        }
        if (shape == TerrainShape::Ramp) {  // which way it rises
            const float c = std::cos(pv.yaw), s = std::sin(pv.yaw);
            const float hz = std::abs(pv.volume.size.z) * 0.5f;
            const Vec3 fwd{s, 0.0f, c};
            const Vec3 a = pv.position - fwd * (hz * 0.6f), b = pv.position + fwd * (hz * 0.6f) + Vec3{0, pv.volume.size.y * 0.8f, 0};
            view.line(a, b, color, thickness);
        }
        ImVec2 m;
        if (view.project(markerOf(pv), m)) {
            const float r = selected ? 6.0f : 4.5f;
            view.draw->AddQuadFilled(ImVec2(m.x, m.y - r), ImVec2(m.x + r, m.y), ImVec2(m.x, m.y + r), ImVec2(m.x - r, m.y), color);
        }
    }
}

// ============================================================================ the tool

// ---- the palette

void TerrainEditor::registerPaletteTools(ScenePalette& palette) {
    struct Brush {
        const char* id;
        TerrainMode mode;
        const char* label;
        const char* tip;
        ui::Icon icon;
    };
    static const Brush kBrushes[] = {
        {kSculptToolId, TerrainMode::Sculpt, TR_NOOP("Sculpt"), TR_NOOP("Shape the ground with brushes, a ramp or a stamp ([ and ]: brush size)"), ui::Icon::Tool},
        {kPaintToolId, TerrainMode::Paint, TR_NOOP("Paint"), TR_NOOP("Paint layers over the material's rules (Shift: removes them)"), ui::Icon::Palette},
        {kHolesToolId, TerrainMode::Holes, TR_NOOP("Holes"), TR_NOOP("Cut holes for cave entrances (Shift: fill)"), ui::Icon::Minus},
    };
    for (const Brush& b : kBrushes) {
        PaletteTool t;
        t.id = b.id;
        t.group = TR_NOOP("Terrain");
        t.label = b.label;
        t.tooltip = b.tip;
        t.icon = b.icon;
        t.available = [this] { return terrainExists_ && !context_->playSession(); };
        t.unavailableHint = TR_NOOP("Create a terrain first (Entity > Terrain).");
        t.activate = [this, mode = b.mode] {
            if (mode_ != mode) endBrush();
            mode_ = mode;
        };
        t.deactivate = [this, mode = b.mode] {
            if (mode_ != mode) return;
            endBrush();
            mode_ = TerrainMode::None;
        };
        t.scene = [this](SceneToolInput& view) { sceneBrush(view); };
        t.options = [this, mode = b.mode] { drawToolOptions(mode); };
        palette.add(std::move(t));
    }
    PaletteTool points;
    points.id = kSplineToolId;
    points.group = TR_NOOP("Terrain");
    points.label = TR_NOOP("Points");
    points.tooltip = TR_NOOP("Edit the points of the selected road or river: drag them, Ctrl+click the ground to add one at the end, Alt+click one to remove it");
    points.icon = ui::Icon::Link;
    points.available = [this] { return splineSelected_ && !context_->playSession(); };
    points.unavailableHint = TR_NOOP("Select a road or a river (a Terrain Volume).");
    points.activate = [this] { splineActive_ = true; };
    points.deactivate = [this] {
        endSpline();
        splineActive_ = false;
    };
    points.scene = [this](SceneToolInput& view) { sceneSpline(view); };
    palette.add(std::move(points));
}

void TerrainEditor::syncPalette() {
    ScenePalette* palette = context_->scenePalette();
    if (!palette) return;
    const char* wanted = mode_ == TerrainMode::Sculpt ? kSculptToolId : mode_ == TerrainMode::Paint ? kPaintToolId
                       : mode_ == TerrainMode::Holes  ? kHolesToolId
                                                      : nullptr;
    const std::string& active = palette->active();
    if (wanted) {
        if (active != wanted && !palette->activate(wanted)) mode_ = TerrainMode::None;  // not available (no terrain yet)
    } else if (active == kSculptToolId || active == kPaintToolId || active == kHolesToolId) {
        palette->activateDefault();
    }
}

EntityId TerrainEditor::toolTerrain(const World& world) const {
    if (const EntityId selected = terrainOf(world, context_->selectedEntity()); selected != kInvalidEntity) return selected;
    EntityId first = kInvalidEntity;
    for (const TerrainTile& t : terrainTiles(world)) {
        if (first == kInvalidEntity) first = static_cast<EntityId>(t.entity);
        if (brushOnTerrain_ && t.contains(brushPoint_.x, brushPoint_.z)) return static_cast<EntityId>(t.entity);
    }
    return first;
}

void TerrainEditor::endBrush() {
    if (stroking_) endStroke();
    rampDragging_ = false;
}

void TerrainEditor::endSpline() {
    if (dragPoint_ < 0) return;
    dragPoint_ = -1;
    context_->holdUndoStep(false);
    context_->markSceneChanged();
}

// ---- the points of a selected road / river (the Points tool)

void TerrainEditor::sceneSpline(SceneToolInput& view) {
    if (view.playing || !view.world) return endSpline();
    World& world = *view.world;
    ImGuiIO& io = ImGui::GetIO();
    if (TerrainVolume* v = volumeComponent(world, view.selected)) {
        const Transform* t = transformOf(world, view.selected);
        const auto shape = static_cast<TerrainShape>(v->shape);
        if (t && (shape == TerrainShape::Road || shape == TerrainShape::River)) {
            const uint32_t count = std::min(v->pointCount, kVolumeMaxPoints);
            int hovered = -1, hoveredMid = -1;
            for (uint32_t i = 0; i < count; ++i) {
                ImVec2 s;
                if (!view.project(t->position + v->points[i], s)) continue;
                const float dx = s.x - view.mouse.x, dy = s.y - view.mouse.y;
                const bool over = dx * dx + dy * dy < 9.0f * 9.0f;
                if (over) hovered = static_cast<int>(i);
                const ImU32 c = static_cast<int>(i) == dragPoint_ || over ? ui::color(ui::Role::PictureMark) : ui::accentColor();
                view.draw->AddCircleFilled(s, 6.0f, c);
                view.draw->AddCircle(s, 6.0f, ui::color(ui::Role::PictureBack, 0.63f), 0, 1.5f);
                if (i + 1 < count) {
                    ImVec2 mid;
                    if (view.project(t->position + (v->points[i] + v->points[i + 1]) * 0.5f, mid)) {
                        const float mx = mid.x - view.mouse.x, my = mid.y - view.mouse.y;
                        const bool overMid = mx * mx + my * my < 7.0f * 7.0f && hovered < 0;
                        if (overMid) hoveredMid = static_cast<int>(i);
                        const float r = 4.0f;
                        view.draw->AddQuadFilled(ImVec2(mid.x, mid.y - r), ImVec2(mid.x + r, mid.y), ImVec2(mid.x, mid.y + r), ImVec2(mid.x - r, mid.y),
                                                 overMid ? ui::color(ui::Role::PictureMark, 0.9f) : ui::color(ui::Role::PictureMark, 0.47f));
                    }
                }
            }
            float hitT = 0.0f;
            uint32_t hitE = 0;
            const bool onGround = raycastTerrain(world, view.rayOrigin, view.rayDirection, 100000.0f, hitT, hitE);
            const Vec3 ground = view.rayOrigin + view.rayDirection * hitT;
            if (hovered >= 0 || hoveredMid >= 0 || dragPoint_ >= 0 || (io.KeyCtrl && onGround && view.hovered)) {
                view.captureMouse = true;
                view.hideGizmo = true;
            }
            if (view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                if (hovered >= 0 && io.KeyAlt) {
                    if (count > 2) {
                        for (uint32_t i = static_cast<uint32_t>(hovered); i + 1 < count; ++i) v->points[i] = v->points[i + 1];
                        --v->pointCount;
                        context_->markSceneChanged();
                    }
                } else if (hovered >= 0) {
                    dragPoint_ = hovered;
                    dragVolume_ = view.selected;
                    context_->holdUndoStep(true);
                } else if (hoveredMid >= 0 && count < kVolumeMaxPoints) {
                    for (uint32_t i = count; i > static_cast<uint32_t>(hoveredMid) + 1; --i) v->points[i] = v->points[i - 1];
                    v->points[hoveredMid + 1] = (v->points[hoveredMid] + v->points[hoveredMid + 2]) * 0.5f;
                    ++v->pointCount;
                    dragPoint_ = hoveredMid + 1;
                    dragVolume_ = view.selected;
                    context_->holdUndoStep(true);
                } else if (io.KeyCtrl && onGround && count < kVolumeMaxPoints) {
                    v->points[count] = ground - t->position;
                    ++v->pointCount;
                    context_->markSceneChanged();
                }
            }
            if (dragPoint_ >= 0 && dragVolume_ == view.selected) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    if (onGround && static_cast<uint32_t>(dragPoint_) < count) v->points[dragPoint_] = ground - t->position;
                } else {
                    dragPoint_ = -1;
                    context_->holdUndoStep(false);
                    context_->markSceneChanged();
                }
            }
            return;
        }
    }
    endSpline();
}

// ---- brushes (the Sculpt, Paint and Holes tools): on every terrain under the brush

void TerrainEditor::sceneBrush(SceneToolInput& view) {
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - lastFrame_).count(), 0.0f, 0.1f);
    lastFrame_ = now;
    if (view.playing || !view.world || mode_ == TerrainMode::None) return endBrush();
    World& world = *view.world;
    ImGuiIO& io = ImGui::GetIO();
    if ((view.hovered || view.focused) && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) brush_.size = std::max(0.5f, brush_.size / 1.15f);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) brush_.size = std::min(4000.0f, brush_.size * 1.15f);
        // Esc during a ramp drag drops the ramp (the tool stays); otherwise the palette goes back to moving entities
        if (rampDragging_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            rampDragging_ = false;
            view.escapeHandled = true;
        }
    }
    float hitT = 0.0f;
    uint32_t hitE = 0;
    brushOnTerrain_ = !view.flying && raycastTerrain(world, view.rayOrigin, view.rayDirection, 100000.0f, hitT, hitE);
    // over the palette or a panel the brush is not shown (a stroke or a ramp that started on the terrain goes on)
    if (!view.hovered && !stroking_ && !rampDragging_) brushOnTerrain_ = false;
    if (brushOnTerrain_) brushPoint_ = view.rayOrigin + view.rayDirection * hitT;
    if (view.hovered) {
        view.captureMouse = true;  // clicks paint, they do not select
        view.hideGizmo = true;
    }
    const bool invert = io.KeyShift;
    const ImU32 color = toolColor(mode_, mode_ == TerrainMode::Paint ? brush_.tool : sculptTool_, invert);

    // ramp: drag from the bottom to the top
    if (mode_ == TerrainMode::Sculpt && extra_ == SculptExtra::Ramp) {
        if (brushOnTerrain_ && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            rampDragging_ = true;
            rampStart_ = brushPoint_;
        }
        if (rampDragging_) {
            const Vec3 end = brushPoint_;
            const Vec3 dir = end - rampStart_;
            const float len = std::sqrt(dir.x * dir.x + dir.z * dir.z);
            if (len > 1e-3f) {
                const Vec3 side{-dir.z / len * rampWidth_ * 0.5f, 0.0f, dir.x / len * rampWidth_ * 0.5f};
                view.line(rampStart_ + side, end + side, color, 2.0f);
                view.line(rampStart_ - side, end - side, color, 2.0f);
                view.line(rampStart_ - side, rampStart_ + side, color, 2.0f);
                view.line(end - side, end + side, color, 2.0f);
                const float grade = std::atan2(std::abs(dir.y), len) * 180.0f / kPi;
                ImVec2 s;
                if (view.project(end, s))
                    view.draw->AddText(ImVec2(s.x + 12, s.y - 8), grade > 45.0f ? ui::overlayColor(ui::Hue::Coral) : ui::color(ui::Role::PictureMark, 0.9f),
                                       trf("{:.0f} m, {:.1f} deg", len, grade).c_str());
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                rampDragging_ = false;
                if (len > 0.5f) {
                    const VolumeBounds along{std::min(rampStart_.x, end.x) - rampWidth_, std::min(rampStart_.z, end.z) - rampWidth_,
                                             std::max(rampStart_.x, end.x) + rampWidth_, std::max(rampStart_.z, end.z) + rampWidth_};
                    for (const TerrainInstance& ti : editableTerrains(world, along)) {
                        shadowOf(ti.terrain.data, *ti.data);
                        const BrushResult r = applyRamp(*ti.data, rampStart_ - ti.origin, end - ti.origin, rampWidth_, brush_.hardness, 1.0f);
                        if (r.heights.empty()) continue;
                        compose(ti, volumesOf(world), r.heights);
                        recordChange(ti.terrain.data, *ti.data, r.heights, {});
                    }
                    context_->markSceneChanged();
                }
            }
        }
        if (brushOnTerrain_) {
            ImVec2 s;
            if (view.project(brushPoint_, s)) view.draw->AddCircle(s, 5.0f, color, 0, 2.0f);
        }
        return;
    }

    // stamp: one click
    if (mode_ == TerrainMode::Sculpt && extra_ == SculptExtra::Stamp) {
        if (!brushOnTerrain_) return;
        PlacedVolume pv{stamp_, brushPoint_, brush_.rotation * kPi / 180.0f, 0};
        std::vector<Vec3> outline = volumeOutline(pv, 48);
        for (Vec3& q : outline) {
            const TerrainSample s = sampleTerrain(world, q, false);
            q.y = (s.found ? s.height : q.y) + 0.3f;
        }
        for (size_t i = 0; i + 1 < outline.size(); ++i) view.line(outline[i], outline[i + 1], color, 2.0f);
        if (view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            for (const TerrainInstance& ti : editableTerrains(world, volumeBounds(pv, brushPoint_.y - 10000.0f, brushPoint_.y + 10000.0f))) {
                shadowOf(ti.terrain.data, *ti.data);
                const TerrainRect r = stampVolume(*ti.data, ti.origin, pv, brush_.strength);
                if (r.empty()) continue;
                compose(ti, volumesOf(world), r);
                recordChange(ti.terrain.data, *ti.data, r, ti.data->paintRectOf(r));
            }
            context_->markSceneChanged();
        }
        return;
    }

    // Ctrl+click: the target height of flatten / set height from the ground
    if (brushOnTerrain_ && io.KeyCtrl && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && mode_ == TerrainMode::Sculpt) {
        brush_.targetHeight = brushPoint_.y;
        return;
    }

    // ---- the brush under the mouse: its outline on the ground, the hardness inside
    if (brushOnTerrain_) {
        const float radius = brush_.size * 0.5f;
        for (int ring = 0; ring < 2; ++ring) {
            const float r = ring == 0 ? radius : radius * std::clamp(brush_.hardness, 0.05f, 0.98f);
            constexpr int kSegments = 56;
            Vec3 prev{};
            for (int i = 0; i <= kSegments; ++i) {
                const float a = static_cast<float>(i) / kSegments * 2.0f * kPi;
                Vec3 p = brushPoint_ + Vec3{std::cos(a) * r, 0.0f, std::sin(a) * r};
                const TerrainSample s = sampleTerrain(world, p, false);
                p.y = (s.found ? s.height : brushPoint_.y) + 0.15f;
                if (i > 0) view.line(prev, p, ring == 0 ? color : (color & 0x00FFFFFFu) | 0x70000000u, ring == 0 ? 2.0f : 1.2f);
                prev = p;
            }
        }
        const TerrainSample here = sampleTerrain(world, brushPoint_, mode_ == TerrainMode::Paint);
        ImVec2 s;
        if (view.project(brushPoint_, s)) {
            std::string text = trf("{:.1f} m", brushPoint_.y);
            if (here.found) text += trf("  {:.0f} deg", here.slope);
            if (mode_ == TerrainMode::Sculpt && (sculptTool_ == BrushTool::Flatten || sculptTool_ == BrushTool::SetHeight))
                text += trf("  -> {:.1f} m", brush_.targetHeight);
            view.draw->AddText(ImVec2(s.x + 14, s.y + 8), ui::color(ui::Role::PictureMark, 0.86f), text.c_str());
        }
    }

    // ---- strokes: dabs along the mouse's path, `spacing` brush sizes apart
    if (brushOnTerrain_ && view.hovered && !io.KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        beginStroke();
        lastDab_ = brushPoint_;
        hasLastDab_ = true;
        dab(world, brushPoint_, std::max(dt, 1.0f / 60.0f), invert);
    } else if (stroking_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (brushOnTerrain_) {
            const float step = std::max(brush_.size * brush_.spacing, 0.05f);
            const Vec3 d = brushPoint_ - lastDab_;
            const float len = std::sqrt(d.x * d.x + d.z * d.z);
            if (!hasLastDab_ || len < step) {
                dab(world, brushPoint_, dt, invert);  // holding still: the brush keeps working
            } else {
                const int n = std::min(static_cast<int>(len / step), 64);
                for (int i = 1; i <= n; ++i) dab(world, lastDab_ + d * (static_cast<float>(i) / static_cast<float>(n)), dt / static_cast<float>(n), invert);
            }
            lastDab_ = brushPoint_;
            hasLastDab_ = true;
        }
    } else if (stroking_) {
        endStroke();
    }
}

}  // namespace me::editor
