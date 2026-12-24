// The Inspector of vegetation: the plants of a set, on the component and on the .vegetation file.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "VegetationEditor.h"
#include "me/assets/Mesh.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/terrain/TerrainMaterial.h"
#include "me/terrain/TerrainStore.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

bool colorField(const char* id, uint32_t& color) {
    float c[3];
    for (int i = 0; i < 3; ++i) c[i] = static_cast<float>((color >> (i * 8)) & 255) / 255.0f;
    if (!ImGui::ColorEdit3(id, c)) return false;
    color &= 0xFF000000u;
    for (int i = 0; i < 3; ++i) color |= static_cast<uint32_t>(std::lround(std::clamp(c[i], 0.0f, 1.0f) * 255.0f)) << (i * 8);
    return true;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

constexpr float kAnyHeight = 100000.0f;

}  // namespace

bool VegetationEditor::customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t*, FieldWidget& out) {
    if (c.name != kVegetationName) return false;
    if (f.name == "set") {
        out.label = "Plants";
        out.tooltip = "What grows here (.vegetation), shared by neighboring terrains.";
    } else if (f.name == "map") {
        out.label = "Painted";
        out.tooltip = "What was painted on this terrain with the Plants tool (.vegmap). Made with the first stroke.";
    } else if (f.name == "seed") {
        out.tooltip = "Other places for the same plants. Neighbors with the same seed continue each other.";
    } else if (f.name == "amount") {
        out.kind = FieldWidget::Kind::Slider;
        out.min = 0.0f;
        out.max = 1.0f;
        out.tooltip = "Multiplies the amount of every plant on this terrain.";
    } else if (f.name == "distance") {
        out.min = 0.0f;
        out.max = 1000.0f;
        out.tooltip = "Multiplies the distances plants are drawn to on this terrain.";
    } else if (f.name == "collision") {
        out.kind = FieldWidget::Kind::Checkbox;
        out.tooltip = "Characters and bodies bump into the plants that have Collision, on the server and the clients (package Physics).";
    } else {
        return false;
    }
    return true;
}

bool VegetationEditor::assetPicker(const char* id, uint64_t& asset, AssetType type) {
    bool changed = false;
    ImGui::PushID(id);
    const char* builtin = type == AssetType::Model ? builtinMeshName(asset) : nullptr;
    const std::string shown = builtin ? std::string(tr(builtin)) : asset && context_->assets().find(asset) ? context_->assets().displayName(asset) : std::string(asset ? tr("Missing") : tr("None"));
    if (ui::button(shown.c_str(), ui::Icon::None, nullptr, false, ImGui::CalcItemWidth())) ImGui::OpenPopup("pick");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
            const AssetId dropped = *static_cast<const AssetId*>(p->Data);
            if (const AssetInfo* info = context_->assets().find(dropped); info && info->type == type) asset = dropped, changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("pick")) {
        static char filter[64] = {};
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##filter", tr("Search"), filter, sizeof(filter));
        const std::string wanted = lower(filter);
        const auto entry = [&](const std::string& label, uint64_t value) {
            if (!wanted.empty() && lower(label).find(wanted) == std::string::npos) return;
            ImGui::PushID(static_cast<int>(value ^ (value >> 32)));
            if (ImGui::Selectable(label.c_str(), asset == value)) {
                asset = value;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        };
        ImGui::BeginChild("list", ImVec2(320.0f, 260.0f));
        entry(tr("None"), 0);
        for (const AssetInfo* a : context_->assets().all())
            if (a->type == type) entry(a->relative, a->id);
        if (type == AssetType::Model)
            for (const BuiltinMesh m : {BuiltinMesh::Sphere, BuiltinMesh::Cylinder, BuiltinMesh::Capsule, BuiltinMesh::Cube}) entry(tr(builtinMeshName(static_cast<uint64_t>(m))), static_cast<uint64_t>(m));
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

bool VegetationEditor::drawPlant(Plant& p, const TerrainMaterial* ground) {
    bool changed = false;
    const bool grass = p.kind == PlantKind::Grass;
    if (ui::beginProperties("##plant")) {
        ui::propertyRow(tr("Name"));
        char name[96] = {};
        std::strncpy(name, p.name.c_str(), sizeof(name) - 1);
        if (ImGui::InputText("##name", name, sizeof(name))) p.name = name, changed = true;
        if (!grass) {
            ui::propertyRow(tr("Model"), tr("Drop a model here"));
            changed |= assetPicker("mesh", p.mesh, AssetType::Model);
            ui::propertyRow(tr("Material"), tr("None: the materials of the model"));
            changed |= assetPicker("material", p.material, AssetType::Material);
        }
        ui::endProperties();
    }
    ImGui::SeparatorText(tr("How many"));
    if (ui::beginProperties("##many")) {
        ui::propertyRow(tr("Spacing"), tr("Meters between neighbors"));
        changed |= ui::sliderFloat("##spacing", &p.spacing, grass ? 0.1f : 0.5f, grass ? 3.0f : 40.0f, "%.2f m", 0.05f, 1000.0f);
        ui::propertyRow(tr("Amount"), tr("Share of the places that are taken"));
        changed |= ui::sliderFloat("##amount", &p.amount, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        ui::propertyRow(tr("Irregular"), tr("0: in rows (an orchard), 1: anywhere"));
        changed |= ui::sliderFloat("##jitter", &p.jitter, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        ui::propertyRow(tr("Keep Clear"), tr("Meters around it where the plants below it in the list do not grow"));
        changed |= ui::sliderFloat("##radius", &p.radius, 0.0f, 10.0f, "%.2f m", 0.0f, 1000.0f);
        ui::endProperties();
    }
    ImGui::SeparatorText(tr("Where"));
    if (ui::beginProperties("##where")) {
        ui::propertyRow(tr("Terrain Layers"), tr("The layers it grows on. None: on all of them"));
        std::string shown;
        for (const Plant::LayerAmount& l : p.layers) shown += (shown.empty() ? "" : ", ") + l.layer;
        if (ImGui::BeginCombo("##layers", shown.empty() ? tr("All") : shown.c_str())) {
            std::vector<std::string> names;
            if (ground)
                for (const TerrainLayer& l : ground->layers) names.push_back(l.name);
            for (const Plant::LayerAmount& l : p.layers)
                if (std::find(names.begin(), names.end(), l.layer) == names.end()) names.push_back(l.layer);  // (of another terrain)
            for (const std::string& layer : names) {
                const auto at = std::find_if(p.layers.begin(), p.layers.end(), [&](const Plant::LayerAmount& l) { return l.layer == layer; });
                bool on = at != p.layers.end();
                if (ImGui::Checkbox(layer.c_str(), &on)) {
                    on ? static_cast<void>(p.layers.push_back({layer, 1.0f})) : static_cast<void>(p.layers.erase(at));
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        for (Plant::LayerAmount& l : p.layers) {
            ui::propertyRow(("  " + l.layer).c_str(), tr("How much of it grows on this layer"));
            changed |= ui::sliderFloat(("##layer" + l.layer).c_str(), &l.amount, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        }
        ui::propertyRow(tr("Slope"), tr("Degrees of the ground it grows on"));
        changed |= ImGui::DragFloatRange2("##slope", &p.slopeMin, &p.slopeMax, 0.2f, 0.0f, 90.0f, "%.0f", "%.0f", ImGuiSliderFlags_AlwaysClamp);
        bool heights = p.heightMin > -kAnyHeight || p.heightMax < kAnyHeight;
        ui::propertyRow(tr("Only At Heights"), tr("Meters above the terrain's entity"));
        if (ImGui::Checkbox("##heights", &heights)) {
            p.heightMin = heights ? 0.0f : -kAnyHeight;
            p.heightMax = heights ? 100.0f : kAnyHeight;
            changed = true;
        }
        if (heights) {
            ui::propertyRow("");
            changed |= ImGui::DragFloatRange2("##heightRange", &p.heightMin, &p.heightMax, 0.5f, -kAnyHeight, kAnyHeight, "%.0f m", "%.0f m", ImGuiSliderFlags_AlwaysClamp);
        }
        ui::propertyRow(tr("Patches"), tr("0: evenly, 1: only in patches with nothing between them"));
        changed |= ui::sliderFloat("##patches", &p.patchAmount, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        if (p.patchAmount > 0.0f) {
            ui::propertyRow(tr("Patch Size"));
            changed |= ui::sliderFloat("##patchScale", &p.patchScale, 2.0f, 300.0f, "%.0f m", 0.5f, 100000.0f);
            ui::propertyRow(tr("Patch Rarity"), tr("Higher: fewer and smaller patches"));
            changed |= ui::sliderFloat("##patchThreshold", &p.patchThreshold, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        }
        ui::endProperties();
    }
    ImGui::SeparatorText(tr("Each One"));
    if (ui::beginProperties("##each")) {
        ui::propertyRow(tr("Scale"), tr("Between the smallest and the largest"));
        changed |= ImGui::DragFloatRange2("##scale", &p.scaleMin, &p.scaleMax, 0.01f, 0.01f, 1000.0f, "%.2f", "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyRow(tr("Follow Ground"), tr("0: upright, 1: along the slope"));
        changed |= ui::sliderFloat("##align", &p.align, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        ui::propertyRow(tr("Tilt"), tr("Degrees it leans at most, in any direction"));
        changed |= ui::sliderFloat("##tilt", &p.tilt, 0.0f, 30.0f, "%.1f", 0.0f, 180.0f);
        ui::propertyRow(tr("Sink"), tr("Meters into the ground, so that nothing floats on slopes"));
        changed |= ui::dragFloat("##sink", &p.sink, 0.01f, -1000.0f, 1000.0f, "%.2f m");
        ui::propertyRow(tr("Tint"), tr("Every one gets a color between these two"));
        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
        changed |= colorField("##colorA", p.colorA);
        changed |= colorField("##colorB", p.colorB);
        ImGui::PopItemWidth();
        ui::endProperties();
    }
    if (grass) {
        ImGui::SeparatorText(tr("Blades"));
        if (ui::beginProperties("##blades")) {
            ui::propertyRow(tr("Per Place"), tr("Blades that stand together in one place of the grid"));
            int blades = static_cast<int>(p.blades);
            if (ui::sliderInt("##blades", &blades, 1, 16, "%d", 1, 64)) {
                p.blades = static_cast<uint32_t>(blades);
                changed = true;
            }
            ui::propertyRow(tr("Height"), tr("At scale 1"));
            changed |= ui::sliderFloat("##bladeHeight", &p.bladeHeight, 0.05f, 2.0f, "%.2f m", 0.01f, 100.0f);
            ui::propertyRow(tr("Width"), tr("At the ground, at scale 1"));
            changed |= ui::sliderFloat("##bladeWidth", &p.bladeWidth, 0.005f, 0.2f, "%.3f m", 0.001f, 10.0f);
            ui::propertyRow(tr("Bend"), tr("0: straight, 1: bent over"));
            changed |= ui::sliderFloat("##bend", &p.bend, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
            ui::endProperties();
        }
    }
    ImGui::SeparatorText(tr("Drawing"));
    if (ui::beginProperties("##drawing")) {
        ui::propertyRow(tr("Distance"), tr("Meters it is drawn to; it gets sparser over the last third. 0: as far as the camera sees"));
        changed |= ui::sliderFloat("##drawDistance", &p.drawDistance, 0.0f, grass ? 200.0f : 3000.0f, "%.0f m", 0.0f, 1.0e6f);
        ui::propertyRow(tr("Shadows"), tr("Meters from the camera within which it casts shadows. 0: always, -1: never"));
        changed |= ui::sliderFloat("##shadowDistance", &p.shadowDistance, -1.0f, 500.0f, "%.0f m", -1.0f, 1.0e6f);
        if (!grass) {
            ui::propertyRow(tr("Flat Pictures"), tr("Meters from which a flat picture stands for the model. 0: where it is small on the screen, -1: never"));
            changed |= ui::sliderFloat("##impostorDistance", &p.impostorDistance, -1.0f, 1000.0f, "%.0f m", -1.0f, 1.0e6f);
        }
        ui::propertyRow(tr("Wind"), tr("How much it moves in the wind (volume effect Wind). 0: not at all"));
        changed |= ui::sliderFloat("##wind", &p.wind, 0.0f, 2.0f, "%.2f", 0.0f, 100.0f);
        ui::endProperties();
    }
    if (!grass) {
        ImGui::SeparatorText(tr("Collision"));
        if (ui::beginProperties("##collision")) {
            ui::propertyRow(tr("Collision"), tr("Characters and bodies bump into an upright capsule: the trunk"));
            changed |= ImGui::Checkbox("##on", &p.collision);
            if (p.collision) {
                ui::propertyRow(tr("Radius"), tr("At scale 1"));
                changed |= ui::sliderFloat("##collisionRadius", &p.collisionRadius, 0.05f, 3.0f, "%.2f m", 0.01f, 1000.0f);
                ui::propertyRow(tr("Height"), tr("At scale 1"));
                changed |= ui::sliderFloat("##collisionHeight", &p.collisionHeight, 0.1f, 20.0f, "%.2f m", 0.01f, 1000.0f);
            }
            ui::endProperties();
        }
    }
    return changed;
}

bool VegetationEditor::drawSet(uint64_t asset, const TerrainMaterial* ground) {
    const std::shared_ptr<VegetationSet> set = editableSet(asset);
    if (!set) {
        ui::helpBox(tr("Not a vegetation file (or a newer version)."), 2);
        return false;
    }
    std::vector<Plant> plants = set->plants;  // edited on a copy: the undo step before the change keeps the original
    bool changed = false;
    ImGui::BeginDisabled(context_->playSession() != nullptr);
    uint32_t& selected = selected_[asset];
    int remove = -1, move = -1, copy = -1;
    for (size_t i = 0; i < plants.size(); ++i) {
        Plant& p = plants[i];
        ImGui::PushID(static_cast<int>(p.id));
        changed |= ImGui::Checkbox("##enabled", &p.enabled);
        ImGui::SetItemTooltip("%s", tr("Off: it does not grow, and nothing painted is lost"));
        ImGui::SameLine();
        ImGui::SetNextItemOpen(selected == p.id);
        const std::string label = p.name + (p.kind == PlantKind::Model && !p.mesh ? std::string("  (") + tr("no model") + ")" : std::string()) + "###plant";
        const bool open = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth);
        if (ImGui::IsItemToggledOpen()) selected = open ? p.id : 0;
        if (ImGui::BeginPopupContextItem("plantMenu")) {
            if (i > 0 && ImGui::MenuItem(tr("Move Up"))) move = static_cast<int>(i) - 1;
            if (i + 1 < plants.size() && ImGui::MenuItem(tr("Move Down"))) move = static_cast<int>(i);
            if (ImGui::MenuItem(tr("Duplicate"))) copy = static_cast<int>(i);
            if (ImGui::MenuItem(tr("Remove"))) remove = static_cast<int>(i);
            ImGui::EndPopup();
        }
        if (open) {
            changed |= drawPlant(p, ground);
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (plants.empty()) ui::hint(tr("Add plants, or drop a model on Add Plant."));
    VegetationSet made;  // (gives new plants their ids)
    made.plants = plants;
    const auto add = [&](PlantKind kind, const std::string& name, uint64_t mesh) {
        Plant& p = made.add(kind, name.c_str());
        p.mesh = mesh;
        selected = p.id;
        changed = true;
    };
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ui::button(tr("Add Plant"), ui::Icon::Plus, tr("A tree, a bush, a stone: a model"), false, width)) add(PlantKind::Model, tr("Plant"), 0);
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"))
            if (const AssetInfo* info = context_->assets().find(*static_cast<const AssetId*>(p->Data)); info && info->type == AssetType::Model)
                add(PlantKind::Model, context_->assets().displayName(info->id), info->id);
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine();
    if (ui::button(tr("Add Grass"), ui::Icon::Plus, tr("Blades of grass, dense, near the camera"), false, width)) add(PlantKind::Grass, tr("Grass"), 0);
    ImGui::EndDisabled();
    if (made.plants.size() == plants.size()) made.plants = plants;
    if (move >= 0) std::swap(made.plants[static_cast<size_t>(move)], made.plants[static_cast<size_t>(move) + 1]);
    if (copy >= 0) {
        Plant p = made.plants[static_cast<size_t>(copy)];
        const uint32_t id = made.add(p.kind, p.name.c_str()).id;
        made.plants.pop_back();
        selected = p.id = id;
        made.plants.insert(made.plants.begin() + copy + 1, std::move(p));
    }
    if (remove >= 0) made.plants.erase(made.plants.begin() + remove);
    if (!changed && move < 0 && copy < 0 && remove < 0) return false;
    touchSet(asset);
    set->plants = std::move(made.plants);
    setEdited(asset);
    return true;
}

bool VegetationEditor::drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) {
    if (component.name != kVegetationName) return false;
    auto* v = static_cast<Vegetation*>(world.get(world.registry().idOf(kVegetationName), entity));
    const ComponentId terrainId = world.registry().idOf(kTerrainName);
    const auto* terrain = terrainId == kInvalidComponent ? nullptr : static_cast<const Terrain*>(world.get(terrainId, entity));
    if (!v) return false;
    if (!terrain) {
        ui::helpBox(tr("Vegetation grows on the Terrain of the same entity: this one has none."), 1);
        return false;
    }
    const bool playing = context_->playSession() != nullptr;
    if (!v->set) {
        ui::hint(tr("A vegetation file lists the plants and where they grow. Neighboring terrains can share one."));
        ImGui::BeginDisabled(playing);
        const bool create = ui::button(tr("Create Vegetation"), ui::Icon::Plus, nullptr, false, -1.0f);
        ImGui::EndDisabled();
        if (!create) return false;
        v->set = createSet(context_->assets().assetsDir() / "Terrains", "Vegetation");
        return true;
    }
    if (ScenePalette* palette = context_->scenePalette(); palette && !playing) {
        const bool painting = palette->isActive(kPlantToolId);
        if (ui::button(tr("Paint Plants"), ui::Icon::Palette, tr("The Plants tool of the Scene view's palette (Esc: back to moving entities)"), painting, -1.0f))
            painting ? palette->activateDefault() : static_cast<void>(palette->activate(kPlantToolId));
    }
    ImGui::Spacing();
    if (ui::sectionHeader(tr("Plants"), ui::Icon::Grid, context_->assets().displayName(v->set).c_str(), true, 0, false).open)
        drawSet(v->set, TerrainStore::instance().material(terrain->material).get());
    return false;
}

bool VegetationEditor::drawAssetInspector(const AssetInfo& asset) {
    if (asset.type == AssetType::Vegetation) {
        ui::sectionHeader(tr("Vegetation"), ui::Icon::Grid, nullptr, true, 0, false);
        ui::hint(tr("The plants at the top come first: those below keep out of their way."));
        // the layers to choose from: of a terrain it grows on
        std::shared_ptr<TerrainMaterial> ground;
        for (const VegetationTile& t : vegetationIn(context_->editWorld()))
            if (t.vegetation.set == asset.id && !ground) ground = TerrainStore::instance().material(t.terrain.terrain.material);
        if (!ground) ground = TerrainStore::instance().material(0);
        drawSet(asset.id, ground.get());
        if (ui::button(tr("Save"), ui::Icon::Check, nullptr, false, -1.0f)) {
            std::string error;
            status_ = VegetationStore::instance().save(asset.id, &error) ? std::string(tr("Saved.")) : error;
        }
        if (!status_.empty()) ImGui::TextDisabled("%s", status_.c_str());
        return true;
    }
    if (asset.type == AssetType::VegetationMap) {
        ui::sectionHeader(tr("Painted Plants"), ui::Icon::Grid, nullptr, true, 0, false);
        const std::shared_ptr<const VegetationMap> map = VegetationStore::instance().map(asset.id);
        if (!map) {
            ui::helpBox(tr("Not a file of painted plants (or a newer version)."), 2);
            return true;
        }
        ImGui::Text("%s", trf("{} x {} texels, {} painted plants", map->resolution(), map->resolution(), map->plants().size()).c_str());
        ui::hint(tr("Paint with the Plants tool of the Scene view's palette."));
        return true;
    }
    return false;
}

std::unique_ptr<EditorPackage> createVegetationEditor() { return std::make_unique<VegetationEditor>(); }

}  // namespace me::editor
