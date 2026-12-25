// The inspector of terrains (package me.terrain): the Terrain component's tools, brush, layers and
// settings, the Terrain Volume's extras, and the terrain material asset.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "TerrainEditor.h"
#include "me/assets/Material.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/SplineShapes.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/terrain/TerrainHeightmap.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

const char* const kShapeNames[] = {TR_NOOP("Plateau"), TR_NOOP("Ramp"),   TR_NOOP("Road"),     TR_NOOP("River Bed"), TR_NOOP("Hill"),  TR_NOOP("Mountain"),
                                   TR_NOOP("Crater"),  TR_NOOP("Ridge"),  TR_NOOP("Valley"),   TR_NOOP("Terraces"),  TR_NOOP("Noise"), TR_NOOP("Smooth")};
const char* const kBlendNames[] = {TR_NOOP("Auto"), TR_NOOP("Set (cut and fill)"), TR_NOOP("Raise only"), TR_NOOP("Lower only"), TR_NOOP("Add")};

bool isSplineShape(uint32_t s) { return s == static_cast<uint32_t>(TerrainShape::Road) || s == static_cast<uint32_t>(TerrainShape::River); }
bool hasEmbankment(uint32_t s) { return s <= static_cast<uint32_t>(TerrainShape::River); }

ImU32 layerColor(const TerrainLayer& l) { return 0xFF000000u | (l.color & 0x00FFFFFFu); }

struct SculptButton {
    BrushTool tool;
    SculptExtra extra;
    const char* label;
    const char* hint;
};
const SculptButton kSculpt[] = {
    {BrushTool::Raise, SculptExtra::None, TR_NOOP("Raise"), TR_NOOP("Raises the ground (Shift: lowers)")},
    {BrushTool::Lower, SculptExtra::None, TR_NOOP("Lower"), TR_NOOP("Lowers the ground (Shift: raises)")},
    {BrushTool::Smooth, SculptExtra::None, TR_NOOP("Smooth"), TR_NOOP("Softens bumps and edges (Shift: sharpens)")},
    {BrushTool::Flatten, SculptExtra::None, TR_NOOP("Flatten"), TR_NOOP("Pulls the ground towards the target height (Ctrl+click: take it from the ground)")},
    {BrushTool::SetHeight, SculptExtra::None, TR_NOOP("Set Height"), TR_NOOP("Sets the ground to the target height at once")},
    {BrushTool::Noise, SculptExtra::None, TR_NOOP("Noise"), TR_NOOP("Adds natural bumps (Shift: the opposite pattern)")},
    {BrushTool::Terrace, SculptExtra::None, TR_NOOP("Terrace"), TR_NOOP("Cuts slopes into steps")},
    {BrushTool::Erosion, SculptExtra::None, TR_NOOP("Erosion"), TR_NOOP("Rain carves gullies and leaves sediment below: realistic mountains")},
    {BrushTool::Thermal, SculptExtra::None, TR_NOOP("Thermal"), TR_NOOP("Loose material slides down until slopes are stable (softens cliffs into scree)")},
    {BrushTool::Raise, SculptExtra::Ramp, TR_NOOP("Ramp"), TR_NOOP("Drag from the bottom to the top: a straight ramp between the two points")},
    {BrushTool::Raise, SculptExtra::Stamp, TR_NOOP("Stamp"), TR_NOOP("Click to stamp a shape (hill, mountain, crater, ...) into the ground")},
};

}  // namespace

// ============================================================================ fields

bool TerrainEditor::customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) {
    if (c.name == kTerrainName) {
        if (f.name == "data") out.tooltip = "The heights, painted layers and holes (.terrain). Several entities may show the same data.";
        else if (f.name == "material") out.tooltip = "The layers and their rules (.terrainmat), shared by neighboring terrains. None: grass, dirt, rock and snow.";
        else if (f.name == "detail") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 1.0f;
            out.max = 4.0f;
            out.tooltip = "Level of detail: 1 = the default, 2 = full detail twice as far (more triangles).";
        } else if (f.name == "castShadows") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.label = "Cast Shadows";
        } else if (f.name == "collision") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.tooltip = "A height field collider on the server and the clients (package Physics): characters walk on it, bodies land on it.";
        } else if (f.name == "friction") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f;
            out.max = 1.0f;
        } else if (f.name == "layers") {
            out.tooltip = "Rendering layers (a bit mask, layer 0 = 1).";
        } else if (f.name == "generator" || f.name == "generatorAsset" || f.name == "generatorSeed" || f.name == "generatorAuto") {
            out.kind = FieldWidget::Kind::Hidden;  // Settings > Generator
        } else {
            return false;
        }
        return true;
    }
    if (c.name == kTerrainWorldName) {
        if (f.name == "size") {
            out.label = "Terrain Size";
            out.tooltip = "Meters per side of one terrain. Smaller ones are ready sooner, larger ones are fewer.";
        } else if (f.name == "resolution") {
            out.tooltip = "Height samples per side of one terrain: 129, 257, 513, 1025, ... Size / (resolution - 1) is the distance between them.";
        } else if (f.name == "minHeight") {
            out.tooltip = "Meters from this entity: the lowest the ground can be. Heights are kept in 65536 steps between Min Height and Max Height.";
        } else if (f.name == "maxHeight") {
            out.tooltip = "Meters from this entity: the highest the ground can be. Heights beyond it are cut off.";
        } else if (f.name == "serverDistance") {
            out.tooltip = "Meters around players in which the server has ground: at least as far as anything it simulates near them.";
        } else if (f.name == "clientDistance") {
            out.tooltip = "Meters around cameras in which clients make ground to draw. The camera's Far Clip should not be much larger.";
        } else if (f.name == "extent") {
            out.tooltip = "Meters from this entity to each side the world reaches, rounded up to whole terrains. 0: it has no end.";
        } else {
            return false;
        }
        return true;
    }
    if (c.name == kTerrainAnchorName) {
        if (f.name != "radius") return false;
        out.tooltip = "Meters around this entity in which the server keeps the ground of a Terrain World, also with no player near. 0: the world's Server Distance.";
        return true;
    }
    if (c.name == kTerrainVolumeName) {
        static const std::vector<const char*> shapes(std::begin(kShapeNames), std::end(kShapeNames));
        static const std::vector<const char*> blends(std::begin(kBlendNames), std::end(kBlendNames));
        const auto* v = reinterpret_cast<const TerrainVolume*>(data);
        const uint32_t shape = v ? v->shape : 0;
        if (f.name == "shape") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = shapes;
        } else if (f.name == "blend") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = blends;
            out.tooltip = "How the shape meets the ground. Auto: plateaus, ramps and roads cut and fill, rivers only dig, the rest adds.";
        } else if (f.name == "size") {
            out.tooltip = isSplineShape(shape) ? "River: y = how deep the bed is below the points. Roads ignore it."
                                               : "Meters: width (x), height or depth of the shape (y), length (z). Plateaus: the top is at the Transform's height.";
        } else if (f.name == "falloff") {
            out.min = 0.0f;
            out.max = 50.0f;
            out.tooltip = "Meters over which the edge blends into the ground.";
        } else if (f.name == "slope") {
            out.kind = hasEmbankment(shape) ? FieldWidget::Kind::Slider : FieldWidget::Kind::Hidden;
            out.min = 5.0f;
            out.max = 80.0f;
            out.label = "Embankment Slope";
            out.tooltip = "Degrees: the steepest the ground gets between the shape and the terrain around. Under the characters' max slope "
                          "(about 45) it is walkable; steeper makes cliffs that block the way.";
        } else if (f.name == "strength" || f.name == "noise" || f.name == "paintStrength") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f;
            out.max = 1.0f;
            if (f.name == "noise") out.tooltip = "Natural irregularity: ridges and gullies on mountains, a broken outline on plateaus.";
        } else if (f.name == "noiseScale") {
            out.min = 1.0f;
            out.max = 200.0f;
            out.tooltip = "Meters: the size of the noise's features.";
        } else if (f.name == "step") {
            const bool used = shape == static_cast<uint32_t>(TerrainShape::Terraces) || shape == static_cast<uint32_t>(TerrainShape::Smooth);
            out.kind = used ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.label = shape == static_cast<uint32_t>(TerrainShape::Smooth) ? "Radius" : "Step Height";
            out.min = 0.1f;
            out.max = 50.0f;
        } else if (f.name == "width") {
            out.kind = isSplineShape(shape) ? FieldWidget::Kind::Default : FieldWidget::Kind::Hidden;
            out.min = 0.5f;
            out.max = 100.0f;
            out.tooltip = "Meters: the flat band along the points.";
        } else if (f.name == "ellipse") {
            out.kind = isSplineShape(shape) ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Checkbox;
            out.tooltip = "Round footprint (off: rectangle).";
        } else if (f.name == "spline" || f.name == "paintLayer" || f.name == "points" || f.name == "pointCount") {
            out.kind = FieldWidget::Kind::Hidden;  // drawn by drawVolumeInspector / edited in the scene view
        } else if (f.name == "priority") {
            out.tooltip = "Order: lower first; later volumes shape what earlier ones made (a road over a plateau: higher priority).";
        } else if (f.name == "seed") {
            out.tooltip = "Another pattern of the same noise.";
        } else {
            return false;
        }
        return true;
    }
    return false;
}

bool TerrainEditor::drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) {
    if (component.name == kTerrainName) return drawTerrainInspector(world, entity);
    if (component.name == kTerrainVolumeName) return drawVolumeInspector(world, entity);
    return false;
}

// ============================================================================ texture picker

bool TerrainEditor::texturePicker(const char* id, uint64_t& texture) {
    bool changed = false;
    ImGui::PushID(id);
    const AssetInfo* info = texture ? context_->assets().find(texture) : nullptr;
    const std::string shown = info ? context_->assets().displayName(texture) : std::string(tr("None"));
    if (ui::button(shown.c_str(), ui::Icon::None, nullptr, false, ImGui::CalcItemWidth())) ImGui::OpenPopup("pick");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            const AssetInfo* di = context_->assets().find(dropped);
            if (di && di->type == AssetType::Texture) {
                texture = dropped;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("pick")) {
        static char filter[64] = {};
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##filter", tr("Search"), filter, sizeof(filter));
        if (ImGui::Selectable(tr("None"), texture == 0)) {
            texture = 0;
            changed = true;
        }
        std::string f = filter;
        std::transform(f.begin(), f.end(), f.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        ImGui::BeginChild("list", ImVec2(320.0f, 260.0f));
        for (const AssetInfo* a : context_->assets().all()) {
            if (a->type != AssetType::Texture) continue;
            std::string lower = a->relative;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            if (!f.empty() && lower.find(f) == std::string::npos) continue;
            if (ImGui::Selectable(a->relative.c_str(), a->id == texture)) {
                texture = a->id;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

// ============================================================================ brush

bool TerrainEditor::drawBrushSettings() {
    bool changed = false;
    if (!ui::beginProperties("##terrainBrush")) return false;
    ui::propertyRow(tr("Shape"), tr("The brush's mask: how much of the effect each point under it gets"));
    {
        const char* current = tr(brushMaskName(brush_.mask));
        if (ImGui::BeginCombo("##mask", current)) {
            for (uint32_t m = 0; m < static_cast<uint32_t>(BrushMask::Count); ++m) {
                const auto mask = static_cast<BrushMask>(m);
                // a small preview of the mask
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float s = ImGui::GetFrameHeight();
                Brush preview = brush_;
                preview.mask = mask;
                preview.customMask = &customMask_;
                preview.customSize = static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(customMask_.size()))));
                ImDrawList* dl = ImGui::GetWindowDrawList();
                constexpr int kCells = 12;
                for (int y = 0; y < kCells; ++y)
                    for (int x = 0; x < kCells; ++x) {
                        const float u = (static_cast<float>(x) + 0.5f) / kCells * 2.0f - 1.0f, v = (static_cast<float>(y) + 0.5f) / kCells * 2.0f - 1.0f;
                        const auto w = static_cast<int>(std::clamp(brushMask(preview, u, v), 0.0f, 1.0f) * 255.0f);
                        dl->AddRectFilled(ImVec2(at.x + s * x / kCells, at.y + s * y / kCells), ImVec2(at.x + s * (x + 1) / kCells, at.y + s * (y + 1) / kCells),
                                          IM_COL32(w, w, w, 255));  // (data: the brush's mask)
                    }
                ImGui::Dummy(ImVec2(s, s));
                ImGui::SameLine();
                if (ImGui::Selectable(tr(brushMaskName(mask)), brush_.mask == mask, 0, ImVec2(0, s))) {
                    brush_.mask = mask;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
    }
    if (brush_.mask == BrushMask::Texture) {
        ui::propertyRow(tr("Texture"), tr("Its brightness is the mask (white: full effect)"));
        uint64_t t = customMaskAsset_;
        if (texturePicker("##maskTexture", t) || (t && customMask_.empty())) {
            customMaskAsset_ = t;
            customMask_.clear();
            TextureData data;
            if (t && readTexture(context_->assets().importedPath(t, ".tex"), data) && !data.mips.empty()) {
                // square, brightness, at most 256 x 256 (the mip closest above)
                uint32_t w = data.width, h = data.height, level = 0;
                while (level + 1 < data.mips.size() && w > 256 && h > 256) {
                    ++level;
                    w = std::max(1u, w / 2);
                    h = std::max(1u, h / 2);
                }
                const std::vector<uint8_t> pixels = texturePixels(data, level);
                const uint32_t n = pixels.empty() ? 0 : std::min(w, h);
                customMask_.resize(size_t{n} * n);
                for (uint32_t y = 0; y < n; ++y)
                    for (uint32_t x = 0; x < n; ++x) {
                        const uint8_t* p = &pixels[(size_t{y} * w + x) * 4];
                        customMask_[size_t{y} * n + x] = static_cast<uint8_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
                    }
            }
            changed = true;
        }
    }
    ui::propertyRow(tr("Size"), tr("Diameter in meters ([ and ] in the scene view)"));
    changed |= ui::sliderFloat("##size", &brush_.size, 1.0f, 300.0f, "%.1f m", 0.2f, 4000.0f);
    ui::propertyRow(tr("Strength"), tr("How fast the brush works (Shift inverts most brushes)"));
    changed |= ui::sliderFloat("##strength", &brush_.strength, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
    ui::propertyRow(tr("Hardness"), tr("0: soft all the way to the center, 1: a crisp edge"));
    changed |= ui::sliderFloat("##hardness", &brush_.hardness, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
    ui::propertyRow(tr("Rotation"), tr("Degrees (square, streaks and texture masks)"));
    changed |= ui::sliderFloat("##rotation", &brush_.rotation, 0.0f, 360.0f, "%.0f", -3600.0f, 3600.0f);
    ui::propertyRow(tr("Random Rotation"), tr("Every dab turned at random: no repeating pattern"));
    changed |= ImGui::Checkbox("##randomRotation", &randomRotation_);
    ui::propertyRow(tr("Spacing"), tr("Distance between dabs along a stroke, in brush sizes"));
    changed |= ui::sliderFloat("##spacing", &brush_.spacing, 0.02f, 1.0f, "%.2f", 0.01f, 4.0f);
    if (brush_.mask == BrushMask::Noise || brush_.mask == BrushMask::Rocky || brush_.mask == BrushMask::Dots ||
        (mode_ == TerrainMode::Sculpt && sculptTool_ == BrushTool::Noise)) {
        ui::propertyRow(tr("Noise Scale"), tr("Meters: the size of the noise's features"));
        changed |= ui::sliderFloat("##noiseScale", &brush_.noiseScale, 1.0f, 100.0f, "%.1f m", 0.2f, 2000.0f);
    }
    ui::endProperties();
    return changed;
}

// ============================================================================ layers (the material)

bool TerrainEditor::drawLayers(uint64_t asset, TerrainMaterial& material, bool editable) {
    TerrainMaterial m = material;  // edited on a copy: the undo step before the change keeps the original
    bool changed = false;
    ImGui::BeginDisabled(!editable);
    int remove = -1, up = -1;
    for (size_t i = 0; i < m.layers.size(); ++i) {
        TerrainLayer& l = m.layers[i];
        ImGui::PushID(static_cast<int>(i));
        float color[3] = {static_cast<float>(l.color & 255) / 255.0f, static_cast<float>((l.color >> 8) & 255) / 255.0f,
                          static_cast<float>((l.color >> 16) & 255) / 255.0f};
        ImGui::ColorButton("##swatch", ImVec4(color[0], color[1], color[2], 1.0f), ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
        ImGui::SameLine();
        const std::string header = std::to_string(i) + "  " + l.name + (i == 0 ? std::string("  (") + tr("ground") + ")" : std::string()) + "###layer";
        const bool open = ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
        if (ImGui::BeginPopupContextItem("layerMenu")) {
            if (i > 0 && ImGui::MenuItem(tr("Move Down"))) up = static_cast<int>(i) - 1;
            if (i + 1 < m.layers.size() && ImGui::MenuItem(tr("Move Up"))) up = static_cast<int>(i);
            if (m.layers.size() > 1 && ImGui::MenuItem(tr("Remove"))) remove = static_cast<int>(i);
            ImGui::EndPopup();
        }
        if (open) {
            if (ui::beginProperties("##layerProps")) {
                ui::propertyRow(tr("Name"), tr("Shown in C# (Terrain.LayerName): footstep sounds, effects"));
                char name[64] = {};
                std::strncpy(name, l.name.c_str(), sizeof(name) - 1);
                if (ImGui::InputText("##name", name, sizeof(name))) {
                    l.name = name;
                    changed = true;
                }
                ui::propertyRow(tr("Albedo"), tr("Color texture; its brightness is the height for height blending when there is no mask"));
                changed |= texturePicker("albedo", l.albedo);
                ui::propertyRow(tr("Normal Map"));
                changed |= texturePicker("normal", l.normal);
                ui::propertyRow(tr("Mask Map"), tr("R metallic, G occlusion, B height, A smoothness"));
                changed |= texturePicker("mask", l.mask);
                ui::propertyRow(tr("Tint"));
                if (ImGui::ColorEdit3("##tint", color)) {
                    l.color = 0xFF000000u | (static_cast<uint32_t>(std::lround(color[2] * 255.0f)) << 16) |
                              (static_cast<uint32_t>(std::lround(color[1] * 255.0f)) << 8) | static_cast<uint32_t>(std::lround(color[0] * 255.0f));
                    changed = true;
                }
                ui::propertyRow(tr("Tiling"), tr("Meters per repeat of the textures"));
                changed |= ui::sliderFloat("##tiling", &l.tiling, 0.5f, 30.0f, "%.2f m", 0.05f, 1000.0f);
                ui::propertyRow(tr("Smoothness"));
                changed |= ui::sliderFloat("##smooth", &l.smoothness, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                ui::propertyRow(tr("Metallic"));
                changed |= ui::sliderFloat("##metallic", &l.metallic, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                ui::propertyRow(tr("Normal Strength"));
                changed |= ui::sliderFloat("##normalStrength", &l.normalStrength, 0.0f, 2.0f, "%.2f", 0.0f, 8.0f);
                ui::propertyRow(tr("Height Offset"), tr("Pushes the layer up (it wins transitions: rocks through grass) or down"));
                changed |= ui::sliderFloat("##heightOffset", &l.heightOffset, -1.0f, 1.0f, "%.2f", -1.0f, 1.0f);
                ui::propertyRow(tr("Triplanar"), tr("On cliffs the textures are projected from the sides too: no stretching"));
                changed |= ImGui::Checkbox("##triplanar", &l.triplanar);
                ui::endProperties();
            }
            TerrainLayerRule& r = l.rule;
            if (i == 0) {
                ui::hint(tr("The bottom layer covers whatever the layers above leave (and is what new terrains show)."));
            } else if (ImGui::TreeNodeEx(tr("Rule: where it grows by itself"), ImGuiTreeNodeFlags_DefaultOpen)) {
                if (ui::beginProperties("##rule")) {
                    ui::propertyRow(tr("Enabled"), tr("Off: only where painted"));
                    changed |= ImGui::Checkbox("##enabled", &r.enabled);
                    ImGui::BeginDisabled(!r.enabled);
                    ui::propertyRow(tr("Height"), tr("Meters above the terrain's Transform"));
                    changed |= ImGui::DragFloatRange2("##height", &r.heightMin, &r.heightMax, 0.5f, -100000.0f, 100000.0f, "%.1f", "%.1f");
                    ui::propertyRow(tr("Height Blend"), tr("Meters of blending at the height borders"));
                    changed |= ui::sliderFloat("##hf", &r.heightFalloff, 0.0f, 50.0f, "%.1f m", 0.0f, 1000.0f);
                    ui::propertyRow(tr("Height Jitter"), tr("Meters the borders wander: a natural snow line instead of a ruler"));
                    changed |= ui::sliderFloat("##jitter", &r.heightJitter, 0.0f, 50.0f, "%.1f m", 0.0f, 1000.0f);
                    ui::propertyRow(tr("Slope"), tr("Degrees: 0 flat, 90 vertical"));
                    changed |= ImGui::DragFloatRange2("##slope", &r.slopeMin, &r.slopeMax, 0.2f, 0.0f, 90.0f, "%.1f", "%.1f");
                    ui::propertyRow(tr("Slope Blend"));
                    changed |= ui::sliderFloat("##sf", &r.slopeFalloff, 0.0f, 20.0f, "%.1f", 0.0f, 90.0f);
                    ui::propertyRow(tr("Curvature"), tr("-1 ridges and peaks, 0 flat or even slopes, 1 gullies and hollows"));
                    changed |= ImGui::DragFloatRange2("##curv", &r.curvatureMin, &r.curvatureMax, 0.01f, -1.0f, 1.0f, "%.2f", "%.2f");
                    ui::propertyRow(tr("Curvature Blend"));
                    changed |= ui::sliderFloat("##cf", &r.curvatureFalloff, 0.0f, 0.5f, "%.2f", 0.0f, 2.0f);
                    ui::propertyRow(tr("Noise"), tr("0: no noise, 1: only in the noise's patches"));
                    changed |= ui::sliderFloat("##noise", &r.noiseAmount, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    if (r.noiseAmount > 0.0f || r.heightJitter > 0.0f) {
                        ui::propertyRow(tr("Noise Scale"), tr("Meters: the size of the patches"));
                        changed |= ui::sliderFloat("##ns", &r.noiseScale, 1.0f, 200.0f, "%.1f m", 0.1f, 5000.0f);
                        ui::propertyRow(tr("Noise Threshold"), tr("Higher: fewer, smaller patches"));
                        changed |= ui::sliderFloat("##nt", &r.noiseThreshold, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    }
                    ui::propertyRow(tr("Opacity"));
                    changed |= ui::sliderFloat("##opacity", &r.opacity, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    ui::propertyRow(tr("Mask"), tr("A mask of the terrain (from its generator: flow, deposition, ...). Layers that use one are baked into the paint. A mask the terrain does not have is ignored."));
                    {
                        // the masks of the scene's terrains, to pick from
                        std::vector<std::string> names;
                        for (const TerrainTile& tile : terrainTiles(context_->editWorld()))
                            if (const auto d = TerrainStore::instance().loaded(tile.terrain.data))  // (those near the camera)
                                for (const TerrainMask& mk : d->masks())
                                    if (std::find(names.begin(), names.end(), mk.name) == names.end()) names.push_back(mk.name);
                        if (ImGui::BeginCombo("##mask", r.mask.empty() ? tr("None") : r.mask.c_str())) {
                            if (ImGui::Selectable(tr("None"), r.mask.empty())) r.mask.clear(), changed = true;
                            for (const std::string& n : names)
                                if (ImGui::Selectable(n.c_str(), n == r.mask)) r.mask = n, changed = true;
                            ImGui::Separator();
                            char typed[64] = {};
                            std::strncpy(typed, r.mask.c_str(), sizeof(typed) - 1);
                            ImGui::SetNextItemWidth(200.0f);
                            if (ImGui::InputTextWithHint("##maskName", tr("Name"), typed, sizeof(typed), ImGuiInputTextFlags_EnterReturnsTrue)) {
                                r.mask = typed;
                                changed = true;
                                ImGui::CloseCurrentPopup();
                            }
                            ImGui::EndCombo();
                        }
                    }
                    if (!r.mask.empty()) {
                        ui::propertyRow(tr("Mask Range"), tr("Values of the mask (0..1) where the layer grows"));
                        changed |= ImGui::DragFloatRange2("##maskRange", &r.maskMin, &r.maskMax, 0.005f, 0.0f, 1.0f, "%.2f", "%.2f");
                        ui::propertyRow(tr("Mask Blend"));
                        changed |= ui::sliderFloat("##maskFalloff", &r.maskFalloff, 0.0f, 0.5f, "%.2f", 0.0f, 1.0f);
                        ui::propertyRow(tr("Mask Strength"), tr("0: the mask changes nothing, 1: the layer only where the mask allows"));
                        changed |= ui::sliderFloat("##maskStrength", &r.maskStrength, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    }
                    ImGui::EndDisabled();
                    ui::endProperties();
                }
                ImGui::TreePop();
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (remove >= 0) {
        m.layers.erase(m.layers.begin() + remove);
        changed = true;
    }
    if (up >= 0) {
        std::swap(m.layers[static_cast<size_t>(up)], m.layers[static_cast<size_t>(up) + 1]);
        changed = true;
    }
    if (m.layers.size() < TerrainMaterial::kMaxLayers && ui::button(tr("Add Layer"), ui::Icon::Plus, nullptr, false, -1.0f)) {
        TerrainLayer l;
        l.name = "Layer " + std::to_string(m.layers.size());
        l.rule.enabled = true;
        l.rule.noiseAmount = 1.0f;
        l.rule.noiseThreshold = 0.6f;
        m.layers.push_back(l);
        changed = true;
    }
    if (ImGui::TreeNodeEx(tr("Blending and Detail"))) {
        if (ui::beginProperties("##materialGlobal")) {
            ui::propertyRow(tr("Height Blend"), tr("0: soft transitions, 1: sharp ones along the textures' heights (stones poking through sand)"));
            changed |= ui::sliderFloat("##hb", &m.heightBlend, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
            ui::propertyRow(tr("Triplanar Slope"), tr("Degrees: steeper than this, triplanar layers project from the sides"));
            changed |= ui::sliderFloat("##ts", &m.triplanarSlope, 10.0f, 80.0f, "%.0f", 0.0f, 90.0f);
            ui::propertyRow(tr("Far Tiling Mix"), tr("Far away a 4x larger copy of the textures is mixed in: no visible repetition"));
            changed |= ui::sliderFloat("##dt", &m.distanceTiling, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
            ui::propertyRow(tr("Far Mix Starts"), tr("Meters from the camera"));
            changed |= ui::sliderFloat("##ds", &m.distanceStart, 5.0f, 200.0f, "%.0f m", 1.0f, 10000.0f);
            ui::propertyRow(tr("Macro Variation"), tr("Large patches of brighter, darker, warmer and cooler ground"));
            changed |= ui::sliderFloat("##mv", &m.macroVariation, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
            ui::propertyRow(tr("Macro Scale"), tr("Meters: the size of those patches"));
            changed |= ui::sliderFloat("##ms", &m.macroScale, 20.0f, 1000.0f, "%.0f m", 1.0f, 100000.0f);
            ui::propertyRow(tr("Texture Size"), tr("Layer textures are resampled to this (memory: layers x size^2 x 8 bytes)"));
            int size = static_cast<int>(m.textureSize);
            const int sizes[] = {256, 512, 1024, 2048};
            const char* names[] = {"256", "512", "1024", "2048"};
            int index = 2;
            for (int k = 0; k < 4; ++k)
                if (sizes[k] == size) index = k;
            if (ImGui::Combo("##texSize", &index, names, 4)) {
                m.textureSize = static_cast<uint32_t>(sizes[index]);
                changed = true;
            }
            ui::endProperties();
        }
        ImGui::TreePop();
    }
    ImGui::EndDisabled();
    if (changed && editable) {
        touchMaterial(asset);  // undo knows the material as it was
        const uint64_t version = material.version;
        material = std::move(m);
        material.version = version;
        materialEdited(asset);
    }
    return changed;
}

// ============================================================================ the Terrain component

bool TerrainEditor::drawTerrainInspector(World& world, EntityId entity) {
    Terrain* t = terrainComponent(world, entity);
    if (!t) return false;
    const bool playing = context_->playSession() != nullptr;
    TerrainStore& store = TerrainStore::instance();
    std::shared_ptr<TerrainData> data = store.data(t->data);
    bool changed = false;
    if (const ComponentId ground = world.registry().idOf(kTerrainWorldName); !data && ground != kInvalidComponent && world.has(ground, entity)) {
        ui::hint(tr("The ground is generated around the players while the game runs (Terrain World). Every terrain that is made looks and collides as set here."));
        ImGui::BeginDisabled(playing);
        changed = drawGenerator(entity, *t, nullptr);
        ImGui::EndDisabled();
        if (!t->generatorAsset) ui::helpBox(tr("Pick a generator and its source: there is no ground without them."), 1);
        return changed;
    }
    if (!data) {
        ui::helpBox(tr("No terrain data: pick a .terrain file or make a new one."), 1);
        if (!playing && ui::button(tr("New Terrain Data (1 km)"), ui::Icon::Plus, nullptr, false, -1.0f)) {
            const fs::path folder = context_->assets().assetsDir() / "Terrains";
            std::error_code ec;
            fs::create_directories(folder, ec);
            auto d = std::make_shared<TerrainData>();
            d->create(1025, 1024.0f);
            fs::path file = folder / "Terrain.terrain";
            for (int i = 2; fs::exists(file, ec); ++i) file = folder / ("Terrain " + std::to_string(i) + ".terrain");
            std::string error;
            if (d->save(file, &error)) {
                t->data = context_->assets().ensure(file);
                store.put(t->data, d);
                store.save(t->data, &error);
                changed = true;
            } else {
                status_ = error;
            }
        }
        return changed;
    }
    if (playing) {
        ui::hint(tr("Play mode: terrains are edited in the edit scene."));
        return false;
    }
    if (data->runtimeOnly()) return false;
    const Transform* tr0 = transformOf(world, entity);
    const Vec3 origin = tr0 ? static_cast<Vec3>(tr0->position) : Vec3{};

    // ---- tools: sculpting, painting and holes are tools of the Scene view's palette (registerPaletteTools)
    ImGui::Spacing();
    ui::hint(tr("Sculpt, paint and cut holes with the terrain tools of the palette on the left of the Scene view; their options show at the view's top right."));
    if (ui::sectionHeader(tr("Settings"), ui::Icon::Gear, tr("size, resolution, import and export, neighbors"), false, 0, false).open) {
        changed |= drawGenerator(entity, *t, data.get());
        ImGui::SeparatorText(tr("Size"));
        if (ui::beginProperties("##terrainSettings")) {
            ui::propertyRow(tr("Size"), tr("Meters per side (stretches the heights over the new size)"));
            float size = data->size();
            if (ImGui::InputFloat("##size", &size, 0.0f, 0.0f, "%.0f m", ImGuiInputTextFlags_EnterReturnsTrue) && size >= 1.0f &&
                std::abs(size - data->size()) > 1e-3f) {
                data->setSize(size);
                recomposeAll(world, entity);
                changed = true;
            }
            ui::propertyRow(tr("Resolution"), tr("Samples per side: the detail of the heights (cell = size / (resolution - 1))"));
            static const uint32_t kRes[] = {129, 257, 513, 1025, 2049, 4097, 8193};
            const std::string current = std::to_string(data->resolution()) + "  (" + std::to_string(data->cellSize()).substr(0, 4) + " m)";
            if (ImGui::BeginCombo("##res", current.c_str())) {
                for (uint32_t r : kRes)
                    if (ImGui::Selectable(std::to_string(r).c_str(), r == data->resolution()) && r != data->resolution()) {
                        data->resample(r);
                        revision_[t->data] = ++revisionCounter_;  // older strokes cannot be undone over another resolution
                        shadows_.erase(t->data);
                        recomposeAll(world, entity);
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ui::propertyRow(tr("Paint Resolution"), tr("Texels per side of the painted layers"));
            static const uint32_t kPaint[] = {256, 512, 1024, 2048, 4096, 8192};
            if (ImGui::BeginCombo("##paintRes", std::to_string(data->paintResolution()).c_str())) {
                for (uint32_t r : kPaint)
                    if (ImGui::Selectable(std::to_string(r).c_str(), r == data->paintResolution()) && r != data->paintResolution()) {
                        data->resample(data->resolution(), r);
                        revision_[t->data] = ++revisionCounter_;
                        shadows_.erase(t->data);
                        recomposeAll(world, entity);
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ui::endProperties();
        }
        ImGui::TextDisabled("%s", trf("Heights {:.1f} .. {:.1f} m, {} unsaved", data->minHeight() + origin.y, data->maxHeight() + origin.y,
                                     data->dirty() ? tr("changes") : tr("no changes"))
                                      .c_str());
        ImGui::SeparatorText(tr("Sculpting"));
        {
            const float delta = data->largestDelta();
            ui::hint(delta > 0.0f ? trf("The brushes changed the generated heights by up to {:.2f} m. Generating or importing again keeps it.", delta).c_str()
                                  : tr("Nothing sculpted over the generated heights."));
            ImGui::BeginDisabled(delta <= 0.0f);
            if (ui::button(tr("Bake Into Generated"), ui::Icon::Check, tr("The sculpting becomes part of the generated heights (one undo step)"))) {
                changeHeights(world, entity, t->data, *data, [](TerrainData& d) {
                    d.bakeDelta();
                    return true;
                });
                status_ = tr("Sculpting baked into the generated heights.");
            }
            ImGui::SameLine();
            if (ui::button(tr("Clear Sculpting"), ui::Icon::Close, tr("Back to the generated heights: every brush stroke is removed (one undo step)"))) {
                changeHeights(world, entity, t->data, *data, [](TerrainData& d) {
                    d.clearDelta();
                    return true;
                });
                status_ = tr("Sculpting cleared.");
            }
            ImGui::EndDisabled();
        }
        ImGui::SeparatorText(tr("Heightmap"));
        char path[512] = {};
        std::strncpy(path, heightmapPath_.c_str(), sizeof(path) - 1);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##heightmap", tr("Path of a .raw / .r16 / .png file (relative: to the project)"), path, sizeof(path))) heightmapPath_ = path;
        fs::path file = pathFromUtf8(heightmapPath_);
        if (file.is_relative()) file = context_->assets().root() / file;
        if (ui::beginProperties("##heightmapSettings")) {
            ui::propertyRow(tr("Height Range"), tr("Meters of the lowest (0) and the highest (65535) value of the file"));
            ImGui::DragFloatRange2("##range", &heightmap_.minHeight, &heightmap_.maxHeight, 1.0f, -10000.0f, 10000.0f, "0 = %.0f m", "65535 = %.0f m");
            ui::propertyRow(tr("Flip"), tr("Files made the other way around: mirrored along x or z"));
            ImGui::Checkbox("X##flipX", &heightmap_.flipX);
            ImGui::SameLine();
            ImGui::Checkbox("Z##flipZ", &heightmap_.flipZ);
            ui::endProperties();
        }
        if (ui::button(tr("Import"), ui::Icon::Up, tr("Replaces the generated heights (resampled to the terrain's resolution); the sculpting stays on top (one undo step)"))) {
            std::string error;
            Heightmap map;
            if (readHeightmap(file, map, &error))
                changeHeights(world, entity, t->data, *data, [&](TerrainData& d) {
                    d.setGenerated(heightmapToHeights(map, d.resolution(), heightmap_));
                    return true;
                });
            status_ = error.empty() ? trf("Imported a {} x {} heightmap.", map.width, map.height) : error;
        }
        ImGui::SameLine();
        if (ui::button(tr("Export"), ui::Icon::File, exportFinal_ ? tr("Writes the final heights (volumes included)") : tr("Writes the generated heights"))) {
            HeightmapSettings settings = heightmap_;
            const Heightmap map = heightsToHeightmap(exportFinal_ ? data->heights() : data->generatedHeights(), data->resolution(), settings, exportAutoRange_);
            std::string error;
            status_ = writeHeightmap(file, map, &error) ? trf("Exported: 0 = {:.1f} m, 65535 = {:.1f} m", settings.minHeight, settings.maxHeight) : error;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x));
        int what = exportFinal_ ? 1 : 0;
        const char* whats[] = {tr("Generated"), tr("Final")};
        if (ImGui::Combo("##exportWhat", &what, whats, 2)) exportFinal_ = what == 1;
        ImGui::SetItemTooltip("%s", tr("What Export writes: the generated layer, or the final heights (sculpting and volumes included)"));
        ImGui::Checkbox(tr("Export Range From Heights"), &exportAutoRange_);
        ImGui::SetItemTooltip("%s", tr("On: the file uses all 16 bits between the lowest and highest point (the range is shown after exporting). Off: the Height Range above."));
        ImGui::SeparatorText(tr("Neighbors"));
        ui::hint(tr("A new terrain next to this one, sharing its material, its edge matching this one's."));
        const char* sides[] = {"+X", "-X", "+Z", "-Z"};
        for (int s = 0; s < 4; ++s) {
            if (s) ImGui::SameLine();
            if (ui::button(sides[s])) {
                Vec3 p = origin;
                if (s == 0) p.x += data->size();
                if (s == 1) p.x -= data->size();
                if (s == 2) p.z += data->size();
                if (s == 3) p.z -= data->size();
                const uint64_t material = t->material;
                createTerrain("Terrain", data->resolution(), data->size(), p, material, data.get(), s);
                return true;  // the selection changed
            }
        }
        ImGui::SeparatorText(tr("Files"));
        if (ui::button(tr("Save Terrain"), ui::Icon::Check, tr("Saving the scene saves terrains too"))) {
            std::string error;
            status_ = saveAll(&error) ? tr("Saved.") : error;
        }
    }
    if (!status_.empty()) ImGui::TextDisabled("%s", status_.c_str());

    // ---- the material's layers
    ImGui::Spacing();
    if (ui::sectionHeader(tr("Layers"), ui::Icon::Palette, t->material ? context_->assets().displayName(t->material).c_str() : tr("default material"), true,
                          0, false)
            .open) {
        std::shared_ptr<TerrainMaterial> m = store.material(t->material);
        if (!t->material) {
            ui::hint(tr("The default material (grass, dirt, rock, snow). Make a material file to change it."));
            if (ui::button(tr("Create Material"), ui::Icon::Plus, nullptr, false, -1.0f)) {
                t->material = createMaterialFile(context_->assets().assetsDir() / "Terrains", "Terrain");
                changed = true;
            }
        }
        drawLayers(t->material, *m, t->material != 0);
    }
    return changed;
}

// ============================================================================ the Terrain Volume component

bool TerrainEditor::drawVolumeInspector(World& world, EntityId entity) {
    TerrainVolume* v = volumeComponent(world, entity);
    const Transform* t = transformOf(world, entity);
    if (!v || !t) return false;
    bool changed = false;
    PlacedVolume pv;
    if (!placeVolume(world, entity, pv)) return false;
    const auto shape = static_cast<TerrainShape>(v->shape);
    const float grade = volumeGrade(pv);
    if (shape == TerrainShape::Ramp || shape == TerrainShape::Road) {
        const std::string text = trf("Steepest grade: {:.1f} degrees", grade);
        ui::helpBox(text.c_str(), grade > 45.0f ? 1 : 0);
        if (grade > 45.0f) ui::hint(tr("Characters usually walk up to about 45 degrees: make it longer or lower."));
    }
    // the layer it paints: names from the terrain under it
    const TerrainSample under = sampleTerrain(world, t->position, false);
    std::shared_ptr<TerrainMaterial> material = TerrainStore::instance().material(under.found ? under.material : 0);
    if (ui::beginProperties("##volumeExtras")) {
        ui::propertyRow(tr("Paint Layer"), tr("A layer of the terrain's material painted under the shape (roads: the road layer)"));
        const std::string current = v->paintLayer >= 0 && static_cast<size_t>(v->paintLayer) < material->layers.size()
                                        ? material->layers[static_cast<size_t>(v->paintLayer)].name
                                        : std::string(v->paintLayer >= 0 ? std::to_string(v->paintLayer) : tr("None"));
        if (ImGui::BeginCombo("##paintLayer", current.c_str())) {
            if (ImGui::Selectable(tr("None"), v->paintLayer < 0)) v->paintLayer = -1, changed = true;
            for (size_t i = 0; i < material->layers.size(); ++i)
                if (ImGui::Selectable((std::to_string(i) + "  " + material->layers[i].name).c_str(), v->paintLayer == static_cast<int32_t>(i)))
                    v->paintLayer = static_cast<int32_t>(i), changed = true;
            ImGui::EndCombo();
        }
        ui::endProperties();
    }
    if (shape == TerrainShape::Road || shape == TerrainShape::River) {
        ScenePalette* palette = context_->scenePalette();
        if (ui::beginProperties("##volumeSpline")) {  // whose curve
            ui::propertyRow(tr("Follows"), tr("The curve (Spline) it goes along: its own, or another entity's (a road beside rails)."));
            const auto label = [&](EntityId e) {
                if (e == kInvalidEntity) return std::string(tr("Its own curve"));
                const Name* name = world.alive(e) ? world.get<Name>(e) : nullptr;
                return name && name->text[0] ? std::string(name->text) : std::to_string(e);
            };
            if (ImGui::BeginCombo("##spline", label(v->spline).c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable(tr("Its own curve"), v->spline == kInvalidEntity)) v->spline = kInvalidEntity, changed = true;
                for (EntityId e : world.entitiesWith(world.registry().idOf(kSplineName))) {
                    if (e == entity) continue;
                    ImGui::PushID(static_cast<int>(e));
                    if (ImGui::Selectable(label(e).c_str(), v->spline == e)) v->spline = e, changed = true;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ui::endProperties();
        }
        const EntityId spline = volumeSplineEntity(world, entity);
        const bool elsewhere = spline != kInvalidEntity && spline != entity;
        const bool editing = palette && !elsewhere && palette->isActive(kSplineToolId);
        if (elsewhere) {
            ui::hint(tr("It follows the curve of another entity (Follows above): select that one to edit the points."));
        } else if (palette && ui::button(tr("Edit Points"), ui::Icon::Move, tr("The Curve points tool of the Scene view's palette (Esc: back to moving entities)"),
                                         editing, -1.0f)) {
            if (editing) palette->activateDefault();
            else {
                changed |= spline == kInvalidEntity;  // an old scene: the points move to a Spline
                splineOfRoad(world, entity);
                palette->activate(kSplineToolId);
            }
        }
        if (!elsewhere)
            ui::hint(tr("With the Curve points tool: drag the points in the scene view. Ctrl+click on the ground adds a point at the end, Alt+click a point "
                        "removes it, a drag of a diamond between two makes one."));
        ImGui::BeginDisabled(elsewhere);
        if (ui::button(tr("Snap Points to Ground"), ui::Icon::ChevronDown, nullptr, false, -1.0f)) {
            snapToGround(world, splineOfRoad(world, entity));
            changed = true;
        }
        if (ui::button(tr("Even Out Grade"), ui::Icon::None, tr("Heights of the inner points on a straight line between the ends"), false, -1.0f)) {
            const EntityId own = splineOfRoad(world, entity);
            SplineShape path = splineShape(world, own);
            const size_t count = path.points.size();
            float total = 0.0f;
            std::vector<float> along(count, 0.0f);
            for (size_t i = 1; i < count; ++i) {
                const Vec3 d = path.points[i].position - path.points[i - 1].position;
                total += std::sqrt(d.x * d.x + d.z * d.z);
                along[i] = total;
            }
            for (size_t i = 1; i + 1 < count; ++i) {
                const float y0 = path.points.front().position.y, y1 = path.points.back().position.y;
                path.points[i].position.y = y0 + (y1 - y0) * (total > 0 ? along[i] / total : 0.0f);
            }
            setSplineShape(*context_, world, own, path);
            changed = true;
        }
        ImGui::EndDisabled();
    }
    return changed | drawVolumeBake(world, entity, pv);
}

bool TerrainEditor::drawVolumeBake(World& world, EntityId entity, const PlacedVolume& pv) {
    if (ui::button(tr("Bake Into Terrain"), ui::Icon::Check, tr("Makes the shape part of the sculpted ground and removes the volume (undo brings it back)"),
                   false, -1.0f)) {
        for (const TerrainInstance& ti : editableTerrains(world, volumeBounds(pv, pv.position.y - 10000.0f, pv.position.y + 10000.0f))) {
            shadowOf(ti.terrain.data, *ti.data);
            const TerrainRect r = stampVolume(*ti.data, ti.origin, pv, 1.0f);
            if (r.empty()) continue;
            recordChange(ti.terrain.data, *ti.data, r, ti.data->paintRectOf(r));
        }
        context_->destroyEntity(entity);
        context_->markSceneChanged();
        return true;
    }
    return false;
}

// ============================================================================ assets

bool TerrainEditor::drawAssetInspector(const AssetInfo& asset) {
    if (asset.type == AssetType::TerrainMaterial) {
        std::shared_ptr<TerrainMaterial> m = TerrainStore::instance().material(asset.id);
        ui::sectionHeader(tr("Terrain Material"), ui::Icon::Palette, nullptr, true, 0, false);
        ui::hint(tr("Layers stack: the top one takes what its rule wants, the next gets what is left, the bottom one the rest. "
                    "Painting overrides the rules where painted."));
        drawLayers(asset.id, *m, context_->playSession() == nullptr);
        if (ui::button(tr("Save"), ui::Icon::Check, nullptr, false, -1.0f)) {
            std::string error;
            if (!TerrainStore::instance().saveMaterial(asset.id, &error)) status_ = error;
        }
        return true;
    }
    if (asset.type == AssetType::Terrain) {
        ui::sectionHeader(tr("Terrain Data"), ui::Icon::Grid, nullptr, true, 0, false);
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(asset.id);
        if (!d) {
            ui::helpBox(tr("Not a terrain file (or a newer version)."), 2);
            return true;
        }
        ImGui::Text("%s", trf("{} x {} samples over {:.0f} m ({:.2f} m each)", d->resolution(), d->resolution(), d->size(), d->cellSize()).c_str());
        ImGui::Text("%s", trf("Paint: {} x {} texels", d->paintResolution(), d->paintResolution()).c_str());
        ImGui::Text("%s", trf("Heights {:.1f} .. {:.1f} m above its entity", d->minHeight(), d->maxHeight()).c_str());
        ui::hint(tr("Edit it on a Terrain entity with the terrain tools of the Scene view's palette (Sculpt, Paint, Holes)."));
        return true;
    }
    return false;
}

// ============================================================================ the palette tools' options

// The options of the active terrain tool (sculpt, paint, holes), in the Scene view's options panel.
void TerrainEditor::drawToolOptions(TerrainMode mode) {
    TerrainStore& store = TerrainStore::instance();
    World& world = context_->editWorld();
    switch (mode) {
        case TerrainMode::Sculpt: {
            const float w = ImGui::GetContentRegionAvail().x;
            const float bw = std::max(60.0f, (w - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f);  // three per row: the options panel is narrow
            int column = 0;
            for (const SculptButton& b : kSculpt) {
                const bool active = extra_ == b.extra && (b.extra != SculptExtra::None || sculptTool_ == b.tool);
                if (column > 0) ImGui::SameLine();
                if (ui::button(tr(b.label), ui::Icon::None, tr(b.hint), active, bw)) {
                    extra_ = b.extra;
                    if (b.extra == SculptExtra::None) sculptTool_ = b.tool;
                }
                column = (column + 1) % 3;
            }
            for (const SculptButton& b : kSculpt)
                if (extra_ == b.extra && (b.extra != SculptExtra::None || sculptTool_ == b.tool)) ui::hint(tr(b.hint));
            if (extra_ == SculptExtra::Ramp) {
                if (ui::beginProperties("##ramp")) {
                    ui::propertyRow(tr("Width"), tr("Meters"));
                    ui::sliderFloat("##rampWidth", &rampWidth_, 1.0f, 60.0f, "%.1f m", 0.2f, 1000.0f);
                    ui::propertyRow(tr("Hardness"));
                    ui::sliderFloat("##rampHard", &brush_.hardness, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    ui::endProperties();
                }
                break;
            }
            if (extra_ == SculptExtra::Stamp) {
                if (ui::beginProperties("##stamp")) {
                    static const TerrainShape kStamps[] = {TerrainShape::Hill, TerrainShape::Mountain, TerrainShape::Crater, TerrainShape::Ridge,
                                                          TerrainShape::Valley, TerrainShape::Plateau, TerrainShape::Terraces, TerrainShape::Noise};
                    ui::propertyRow(tr("Shape"));
                    if (ImGui::BeginCombo("##stampShape", tr(terrainShapeName(static_cast<TerrainShape>(stamp_.shape))))) {
                        for (TerrainShape s : kStamps)
                            if (ImGui::Selectable(tr(terrainShapeName(s)), stamp_.shape == static_cast<uint32_t>(s))) stamp_ = defaultVolume(s);
                        ImGui::EndCombo();
                    }
                    ui::propertyRow(tr("Size"), tr("Meters: width, height, length"));
                    ImGui::DragFloat3("##stampSize", &stamp_.size.x, 0.5f, -2000.0f, 4000.0f, "%.1f");
                    ui::propertyRow(tr("Noise"));
                    ui::sliderFloat("##stampNoise", &stamp_.noise, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    ui::propertyRow(tr("Opacity"));
                    ui::sliderFloat("##stampOpacity", &brush_.strength, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                    ui::propertyRow(tr("Rotation"));
                    ui::sliderFloat("##stampRot", &brush_.rotation, 0.0f, 360.0f, "%.0f", -3600.0f, 3600.0f);
                    ui::endProperties();
                }
                ui::hint(tr("A shape you want to keep editing is better as a Terrain Volume (Entity > Terrain > Terrain Volume)."));
                break;
            }
            drawBrushSettings();
            if (ui::beginProperties("##sculptExtra")) {
                if (sculptTool_ == BrushTool::Flatten || sculptTool_ == BrushTool::SetHeight) {
                    ui::propertyRow(tr("Target Height"), tr("World y (Ctrl+click on the terrain takes it from there)"));
                    ui::dragFloat("##target", &brush_.targetHeight, 0.1f, -100000.0f, 100000.0f, "%.2f m");
                    if (sculptTool_ == BrushTool::Flatten) {
                        const char* modes[] = {tr("Raise and lower"), tr("Raise only"), tr("Lower only")};
                        int fm = static_cast<int>(brush_.flatten);
                        ui::propertyRow(tr("Flatten"));
                        if (ImGui::Combo("##flatten", &fm, modes, 3)) brush_.flatten = static_cast<FlattenMode>(fm);
                    }
                }
                if (sculptTool_ == BrushTool::Terrace) {
                    ui::propertyRow(tr("Step Height"), tr("Meters"));
                    ui::sliderFloat("##step", &brush_.terraceStep, 0.2f, 20.0f, "%.1f m", 0.05f, 1000.0f);
                }
                if (sculptTool_ == BrushTool::Thermal) {
                    ui::propertyRow(tr("Stable Slope"), tr("Degrees: material slides off anything steeper"));
                    ui::sliderFloat("##talus", &brush_.talus, 10.0f, 70.0f, "%.0f", 5.0f, 85.0f);
                }
                ui::endProperties();
            }
            break;
        }
        case TerrainMode::Paint: {
            const Terrain* target = terrainComponent(world, toolTerrain(world));
            std::shared_ptr<TerrainMaterial> m = store.material(target ? target->material : 0);
            ui::hint(tr("Click a layer, then paint in the scene view (Shift: removes it, the rules show again)."));
            for (size_t i = 0; i < m->layers.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const TerrainLayer& l = m->layers[i];
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float s = ImGui::GetFrameHeight();
                ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + s, at.y + s), layerColor(l), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
                ImGui::Dummy(ImVec2(s, s));
                ImGui::SameLine();
                const bool selected = brush_.tool != BrushTool::RestoreAuto && selectedLayer_ == static_cast<int>(i);
                if (ImGui::Selectable((std::to_string(i) + "  " + l.name).c_str(), selected, 0, ImVec2(0, s))) {
                    selectedLayer_ = static_cast<int>(i);
                    brush_.tool = BrushTool::Paint;
                }
                ImGui::PopID();
            }
            if (ui::button(tr("Restore Rules"), ui::Icon::Refresh, tr("Erases painting: the material's rules decide again"), brush_.tool == BrushTool::RestoreAuto, -1.0f))
                brush_.tool = BrushTool::RestoreAuto;
            drawBrushSettings();
            if (ui::beginProperties("##paintExtra")) {
                ui::propertyRow(tr("Target Weight"), tr("How much of the layer painting leads to (1: only this layer)"));
                ui::sliderFloat("##target", &brush_.paintTarget, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
                ui::propertyRow(tr("Only On Slopes"), tr("Paint only where the slope is within the range (degrees)"));
                ImGui::Checkbox("##fs", &brush_.filterSlope);
                if (brush_.filterSlope) {
                    ui::propertyRow("");
                    ImGui::DragFloatRange2("##slopeRange", &brush_.slopeMin, &brush_.slopeMax, 0.2f, 0.0f, 90.0f, "%.0f", "%.0f");
                }
                ui::propertyRow(tr("Only At Heights"), tr("Paint only between these world heights"));
                ImGui::Checkbox("##fh", &brush_.filterHeight);
                if (brush_.filterHeight) {
                    ui::propertyRow("");
                    ImGui::DragFloatRange2("##heightRange", &brush_.heightMin, &brush_.heightMax, 0.5f, -100000.0f, 100000.0f, "%.1f", "%.1f");
                }
                ui::endProperties();
            }
            break;
        }
        case TerrainMode::Holes:
            ui::hint(tr("Paint holes where the ground should open (caves, tunnels): no ground, no collision. Shift fills them."));
            drawBrushSettings();
            break;
        default: break;
    }
}

}  // namespace me::editor
