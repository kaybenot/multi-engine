#include "LensFlareEditor.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include <imgui.h>

#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/rendering/RenderingAssets.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

constexpr const char* kShapeLabels[] = {TR_NOOP("Ghost (the aperture)"), TR_NOOP("Ring"), TR_NOOP("Glow"), TR_NOOP("Starburst"), TR_NOOP("Streak"), TR_NOOP("Texture")};
constexpr const char* kShapeShort[] = {TR_NOOP("Ghost"), TR_NOOP("Ring"), TR_NOOP("Glow"), TR_NOOP("Starburst"), TR_NOOP("Streak"), TR_NOOP("Texture")};
[[maybe_unused]] constexpr const char* kPresetLabels[] = {TR_NOOP("Photo Lens"), TR_NOOP("Old Lens"), TR_NOOP("Anamorphic Lens"), TR_NOOP("Glow and Halo")};  // LensFlare.cpp

int shapeIndex(const LensFlareElement& e) { return std::clamp(e.shape, 0, 5); }

float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(std::max(c, 0.0f), 1.0f / 2.4f) - 0.055f; }
float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

}  // namespace

void LensFlareEditor::drawCreateMenu(const fs::path& folder) {
    if (!ImGui::BeginMenu(tr("Lens Flare"))) return;
    for (const LensFlarePreset& preset : lensFlarePresets()) {
        if (!ImGui::MenuItem(tr(preset.label))) continue;
        std::error_code ec;
        fs::create_directories(folder, ec);
        const std::string stem = std::string(preset.label) + " Flare";
        fs::path file = folder / (stem + ".lensflare");
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / (stem + " " + std::to_string(i) + ".lensflare");
        std::string error;
        if (!writeLensFlare(file, preset.look, &error)) {
            logError("{}", error);
            continue;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }
    ImGui::EndMenu();
}

void LensFlareEditor::save() {
    for (auto& [id, edit] : edits_) {
        if (!edit.dirty) continue;
        edit.dirty = false;
        std::string error;
        if (const AssetInfo* info = context_->assets().find(id); info && !writeLensFlare(info->path, edit.look, &error)) logError("{}", error);
    }
}

void LensFlareEditor::filesChanged() {
    std::erase_if(edits_, [](const auto& edit) { return !edit.second.dirty; });
    AssetManager::instance().invalidateAll<LensFlareLook>(true);
}

LensFlareEditor::Edit& LensFlareEditor::editable(const AssetInfo& info) {
    if (auto it = edits_.find(info.id); it != edits_.end()) return it->second;
    Edit edit;
    std::string error;
    if (!readLensFlare(info.path, edit.look, &error)) logWarn("{}", error);
    return edits_.emplace(info.id, std::move(edit)).first->second;
}

void LensFlareEditor::changed(AssetId id) {
    Edit& edit = edits_[id];
    edit.dirty = true;
    registerRenderingAssetLoaders();
    AssetManager::instance().put(id, std::make_shared<LensFlareLook>(edit.look));  // the views show it right away
}

bool LensFlareEditor::elementFields(LensFlareElement& e) {
    bool changed = false;
    const auto shape = static_cast<LensFlareShape>(shapeIndex(e));
    const auto number = [&](const char* label, const char* tooltip, float& value, float low, float high, float hardLow = -FLT_MAX, float hardHigh = FLT_MAX) {
        ui::propertyRow(tr(label), tr(tooltip));
        ImGui::PushID(label);
        changed |= ui::sliderFloat("##v", &value, low, high, "%.3f", hardLow, hardHigh);
        ImGui::PopID();
    };
    ui::propertyRow(tr("Name"));
    char name[64];
    std::snprintf(name, sizeof(name), "%s", e.name.c_str());
    if (ImGui::InputText("##name", name, sizeof(name))) {
        e.name = name;
        changed = true;
    }
    ui::propertyRow(tr("Shape"));
    const char* labels[6];
    for (int i = 0; i < 6; ++i) labels[i] = tr(kShapeLabels[i]);
    int index = shapeIndex(e);
    if (ImGui::Combo("##shape", &index, labels, 6)) {
        e.shape = index;
        changed = true;
    }
    if (shape == LensFlareShape::Texture) {
        ui::propertyRow(tr("Texture"), tr("Black where it shows nothing (its light is added), or with alpha."));
        changed |= combo_("##texture", e.texture, AssetType::Texture);
    }
    ui::propertyRow(tr("Intensity"), tr("How bright it is (nits) for every lux of light that reaches the lens."));
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::DragFloat("##intensity", &e.intensity, std::max(e.intensity * 0.01f, 1e-6f), 0.0f, FLT_MAX, "%.6f");
    ui::propertyRow(tr("Color"), tr("Multiplied with the light's color."));
    float c[3] = {toSrgb(e.color[0]), toSrgb(e.color[1]), toSrgb(e.color[2])};
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::ColorEdit3("##color", c, ImGuiColorEditFlags_Float)) {
        for (size_t i = 0; i < 3; ++i) e.color[i] = toLinear(c[i]);
        changed = true;
    }
    number("Position", "On the line from the light through the middle of the picture. 0: on the light, 1: in the middle, 2: as far on the other side.", e.position, -1, 3);
    number("Size", "Radius, in heights of the picture.", e.size, 0, 1, 0);
    number("Stretch", "Times the width. Anamorphic lenses: 0.5.", e.stretch, 0.1f, 4, 0.001f);
    number("Rotation", "Degrees.", e.rotation, -180, 180);
    ui::propertyRow(tr("Turns with the Line"), tr("Turned along the line from the light to the middle of the picture."));
    changed |= ImGui::Checkbox("##turns", &e.turnsWithLine);
    switch (shape) {
        case LensFlareShape::Ghost:
            number("Soft Edge", "How much of the size its edge takes.", e.softness, 0, 1, 0, 1);
            number("Hollow", "0: evenly filled, 1: only the rim.", e.hollow, 0, 1, 0, 1);
            break;
        case LensFlareShape::Ring: number("Width", "How wide the ring is, as a part of the size.", e.softness, 0.001f, 0.5f, 0.001f, 1); break;
        case LensFlareShape::Glow: number("Core", "How big the bright middle is, as a part of the size.", e.softness, 0.01f, 1, 0.001f, 1); break;
        case LensFlareShape::Starburst: number("Width", "How wide a ray is, as a part of the size.", e.softness, 0.001f, 0.1f, 0.0001f, 1); break;
        case LensFlareShape::Streak: number("Width", "How wide the line is, as a part of the size.", e.softness, 0.0005f, 0.1f, 0.0001f, 1); break;
        case LensFlareShape::Texture: break;
    }
    number("Color Shift", "How much farther along the line red lies than blue.", e.colorPosition, -0.2f, 0.2f);
    number("Color Size", "How much bigger red is than blue, as a part of the size.", e.colorSize, -0.5f, 0.5f, -1.9f, 1.9f);
    if (shape == LensFlareShape::Ghost) {
        number("Cut Size", "The front lens cuts the ghost with a circle: its radius in heights of the picture. 0: not cut.", e.clipSize, 0, 2, 0);
        number("Cut Position", "Where the middle of that circle lies on the line.", e.clipPosition, -3, 3);
    }
    return changed;
}

void LensFlareEditor::inspector(const AssetInfo& info) {
    LensFlareLook& look = editable(info).look;
    ui::hint(tr("What a lens makes of a bright light. Use it as the Look of the Lens Flare effect in a volume profile, or of a Lens Flare component on one light. "
                "The views show changes at once."));
    bool edited = false;
    if (ui::button(tr("Start From..."), ui::Icon::Refresh, tr("Replaces everything here with one of the engine's looks. Ghosts are worked out from the glass of real lenses."))) ImGui::OpenPopup("presets");
    if (ImGui::BeginPopup("presets")) {
        for (const LensFlarePreset& preset : lensFlarePresets())
            if (ImGui::MenuItem(tr(preset.label))) {
                look = preset.look;
                edited = true;
            }
        ImGui::EndPopup();
    }
    if (ui::beginProperties("##aperture")) {
        ui::propertyRow(tr("Aperture Blades"), tr("Ghosts have as many sides. Starbursts: as many rays, twice as many when it is odd. Below 3: a round opening without rays."));
        edited |= ui::sliderInt("##blades", &look.blades, 0, 12, "%d", 0, 64);
        ui::propertyRow(tr("Round Blades"), tr("0: straight edges, 1: a circle."));
        edited |= ui::sliderFloat("##round", &look.bladeRoundness, 0, 1, "%.2f", 0, 1);
        ui::propertyRow(tr("Aperture Rotation"), tr("Degrees."));
        edited |= ui::sliderFloat("##rotation", &look.bladeRotation, 0, 120, "%.1f");
        ui::endProperties();
    }
    size_t remove = SIZE_MAX, copy = SIZE_MAX, up = SIZE_MAX, down = SIZE_MAX;
    for (size_t i = 0; i < look.elements.size(); ++i) {
        LensFlareElement& e = look.elements[i];
        ImGui::PushID(static_cast<int>(i));
        const std::string label = (e.name.empty() ? std::string(tr(kShapeShort[shapeIndex(e)])) : e.name) + "###element";
        const ui::HeaderResult header = ui::sectionHeader(label.c_str(), e.enabled ? ui::Icon::Eye : ui::Icon::EyeOff, tr(kShapeShort[shapeIndex(e)]), look.elements.size() <= 3);
        if (header.menu) ImGui::OpenPopup("elementMenu");
        if (ImGui::BeginPopup("elementMenu")) {
            if (ImGui::MenuItem(e.enabled ? tr("Hide") : tr("Show"))) {
                e.enabled = !e.enabled;
                edited = true;
            }
            if (ImGui::MenuItem(tr("Duplicate"))) copy = i;
            if (ImGui::MenuItem(tr("Move Up"), nullptr, false, i > 0)) up = i;
            if (ImGui::MenuItem(tr("Move Down"), nullptr, false, i + 1 < look.elements.size())) down = i;
            if (ImGui::MenuItem(tr("Remove"))) remove = i;
            ImGui::EndPopup();
        }
        if (header.open) {
            ImGui::BeginDisabled(!e.enabled);
            if (ui::beginProperties("##element")) {
                edited |= elementFields(e);
                ui::endProperties();
            }
            ImGui::EndDisabled();
        }
        ImGui::PopID();
    }
    ImGui::Spacing();
    if (ui::button(tr("Add Element"), ui::Icon::Plus, nullptr, false, -FLT_MIN)) ImGui::OpenPopup("addElement");
    if (ImGui::BeginPopup("addElement")) {
        for (int s = 0; s < 6; ++s)
            if (ImGui::MenuItem(tr(kShapeLabels[s]))) {
                LensFlareElement e;
                e.shape = s;
                switch (static_cast<LensFlareShape>(s)) {
                    case LensFlareShape::Ghost: e.position = 1.4f; break;
                    case LensFlareShape::Ring: e.size = 0.4f, e.softness = 0.05f, e.colorSize = 0.12f; break;
                    case LensFlareShape::Glow: e.size = 0.5f, e.intensity = 0.05f; break;
                    case LensFlareShape::Starburst: e.size = 0.3f, e.intensity = 0.3f, e.softness = 0.012f; break;
                    case LensFlareShape::Streak: e.size = 1.5f, e.intensity = 0.1f, e.softness = 0.003f; break;
                    case LensFlareShape::Texture: e.intensity = 0.01f; break;
                }
                look.elements.push_back(std::move(e));
                edited = true;
            }
        ImGui::EndPopup();
    }
    if (copy != SIZE_MAX) look.elements.insert(look.elements.begin() + static_cast<std::ptrdiff_t>(copy) + 1, LensFlareElement(look.elements[copy]));
    if (up != SIZE_MAX) std::swap(look.elements[up], look.elements[up - 1]);
    if (down != SIZE_MAX) std::swap(look.elements[down], look.elements[down + 1]);
    if (remove != SIZE_MAX) look.elements.erase(look.elements.begin() + static_cast<std::ptrdiff_t>(remove));
    if (edited || copy != SIZE_MAX || up != SIZE_MAX || down != SIZE_MAX || remove != SIZE_MAX) changed(info.id);
}

bool LensFlareEditor::customizeField(const FieldDesc& f, FieldWidget& out) const {
    if (f.name == "intensity") {
        out.min = 0.0f;
        out.max = 100.0f;
        out.tooltip = "Multiplies the brightness of the flare. 0: this light shows none.";
    } else if (f.name == "size") {
        out.min = 0.0f;
        out.max = 10.0f;
        out.tooltip = "Meters: how big the lamp is. The flare fades while something covers this much of it. Not used by directional lights.";
    } else if (f.name == "look") {
        out.assetTypes = 1u << static_cast<uint32_t>(AssetType::LensFlare);
        out.tooltip = "What it looks like (.lensflare). None: the look of the Lens Flare effect in the volumes, which must be on for any flare to show.";
    } else {
        return false;
    }
    return true;
}

}  // namespace me::editor
