#include "VegetationEditor.h"

#include <algorithm>
#include <cmath>

#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"
#include "me/terrain/TerrainStore.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

constexpr size_t kHistoryBytes = size_t{256} << 20;

fs::path uniqueFile(const fs::path& folder, const std::string& base, const char* extension) {
    std::error_code ec;
    for (int i = 1;; ++i) {
        const fs::path p = folder / (base + (i == 1 ? std::string() : " " + std::to_string(i)) + extension);
        if (!fs::exists(p, ec)) return p;
    }
}

Vegetation* vegetationOf(World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kVegetationName);
    return id == kInvalidComponent || !world.alive(entity) ? nullptr : static_cast<Vegetation*>(world.get(id, entity));
}

}  // namespace

// ============================================================================ lifetime

void VegetationEditor::attach(EditorContext& context) {
    EditorPackage::attach(context);
    VegetationStore::instance().setEditing(true);
    registerUndo();
}

void VegetationEditor::detach() {
    context_->removeUndoParticipant(kVegetationPackageId);
    VegetationStore::instance().clear();
    VegetationStore::instance().setEditing(false);
}

void VegetationEditor::onEvent(EditorEvent event) {
    if (event == EditorEvent::SceneSaved) {
        std::string error;
        if (!saveAll(&error)) logError("vegetation: {}", error);
    } else if (event == EditorEvent::FilesChanged) {
        for (const AssetInfo* a : context_->assets().all())
            if (a->type == AssetType::Vegetation || a->type == AssetType::VegetationMap) VegetationStore::instance().fileChanged(a->id);
    }
}

void VegetationEditor::onPlayStarted() {
    endStroke();
    std::string error;
    if (!saveAll(&error)) logError("vegetation: {}", error);
}

void VegetationEditor::update(float /*dt*/) {
    available_ = false;
    if (!context_->playSession()) {
        World& world = context_->editWorld();
        const ComponentId id = world.registry().idOf(kVegetationName);
        if (id != kInvalidComponent) world.forEachWith(id, [&](EntityId, const void* data) { available_ |= static_cast<const Vegetation*>(data)->set != 0; });
    }
}

bool VegetationEditor::saveAll(std::string* error) {
    bool ok = true;
    VegetationStore& store = VegetationStore::instance();
    for (const uint64_t id : store.unsaved()) {
        std::string e;
        if (store.save(id, &e)) continue;
        ok = false;
        if (error) *error = e;
    }
    return ok;
}

// ============================================================================ files

uint64_t VegetationEditor::createSet(const fs::path& folder, const char* name) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = uniqueFile(folder, name, ".vegetation");
    std::string error;
    if (!VegetationSet().save(file, &error)) {
        logError("vegetation: {}", error);
        return 0;
    }
    return context_->assets().ensure(file);
}

// What is painted on a terrain lies next to its data, with its name: a texel per 2 m or so.
uint64_t VegetationEditor::createMap(const VegetationTile& tile) {
    const AssetInfo* terrain = context_->assets().find(tile.terrain.terrain.data);
    Vegetation* v = vegetationOf(context_->editWorld(), tile.terrain.entity);
    if (!terrain || !v) return 0;
    uint32_t resolution = 128;
    while (resolution < 4096 && static_cast<float>(resolution) * 2.0f < tile.terrain.info.size) resolution *= 2;
    VegetationMap map;
    map.create(resolution);
    const fs::path file = uniqueFile(terrain->path.parent_path(), pathToUtf8(terrain->path.stem()), ".vegmap");
    std::string error;
    if (!map.save(file, &error)) {
        logError("vegetation: {}", error);
        return 0;
    }
    v->map = context_->assets().ensure(file);
    context_->markSceneChanged();
    return v->map;
}

std::shared_ptr<VegetationSet> VegetationEditor::editableSet(uint64_t asset) { return VegetationStore::instance().editSet(asset); }

void VegetationEditor::touchSet(uint64_t asset) {
    if (touchedSets_.insert(asset).second) registerUndo();  // the step before this change must know the set as it is now
}

void VegetationEditor::setEdited(uint64_t asset) {
    VegetationStore::instance().setChanged(asset);
    context_->markSceneChanged();
}

// ============================================================================ menus and settings

void VegetationEditor::drawMenu(Menu menu) {
    if (menu != Menu::Entity) return;
    const EntityId selected = context_->selectedEntity();
    World& world = context_->editWorld();
    const ComponentId terrain = world.registry().idOf(kTerrainName), id = world.registry().idOf(kVegetationName);
    const bool can = !context_->playSession() && world.alive(selected) && terrain != kInvalidComponent && id != kInvalidComponent && world.has(terrain, selected) &&
                     !world.has(id, selected);
    if (ImGui::MenuItem(tr("Vegetation on Terrain"), nullptr, false, can)) {
        if (auto* v = static_cast<Vegetation*>(world.add(id, selected))) {
            *v = Vegetation{};
            v->set = createSet(context_->assets().assetsDir() / "Terrains", "Vegetation");
        }
        context_->markSceneChanged();
    }
    ImGui::SetItemTooltip("%s", tr("Trees, bushes, stones and grass on the selected terrain."));
}

void VegetationEditor::drawCreateMenu(const fs::path& folder) {
    if (ImGui::MenuItem(tr("Vegetation")))
        if (const AssetInfo* info = context_->assets().find(createSet(folder, "New Vegetation"))) context_->selectFile(info->path);
}

bool VegetationEditor::drawSettingsPage(const std::string& page, ProjectSettings& settings) {
    if (page != "Vegetation") return false;
    VegetationSettings s = settings.get<VegetationSettings>();
    bool changed = false;
    ImGui::TextWrapped("%s", tr("Plants are worked out near the cameras and near what moves: a world of any size takes the same memory."));
    ImGui::Spacing();
    if (ui::beginProperties("##vegetation")) {
        ui::propertyRow(tr("Distance"), tr("Multiplies the distances all plants are drawn to."));
        changed |= ui::sliderFloat("##distance", &s.distance, 0.1f, 4.0f, "%.2f x", 0.0f, 1000.0f);
        ui::propertyRow(tr("Density"), tr("Share of the plants that is drawn. What characters bump into stays the same."));
        changed |= ui::sliderFloat("##density", &s.density, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        int memory = static_cast<int>(s.memoryMegabytes);
        ui::propertyRow(tr("Memory"), tr("Plants kept in memory when nothing shows them, so that going back does not work them out again. 0: no limit."));
        if (ImGui::DragInt("##memory", &memory, 4.0f, 0, 1 << 20, "%d MB", ImGuiSliderFlags_AlwaysClamp)) s.memoryMegabytes = static_cast<uint32_t>(memory), changed = true;
        ui::endProperties();
    }
    if (changed) settings.set(s);
    return changed;
}

// ============================================================================ the brush

void VegetationEditor::registerPaletteTools(ScenePalette& palette) {
    PaletteTool t;
    t.id = kPlantToolId;
    t.group = TR_NOOP("Terrain");
    t.label = TR_NOOP("Plants");
    t.tooltip = TR_NOOP("Add and remove plants on top of the rules of the vegetation (Shift: the other way around, [ and ]: brush size)");
    t.icon = ui::Icon::Plus;
    t.available = [this] { return available_; };
    t.unavailableHint = TR_NOOP("Select a terrain and add vegetation to it first (Entity > Vegetation on Terrain).");
    t.deactivate = [this] { endStroke(); };
    t.scene = [this](SceneToolInput& view) { sceneBrush(view); };
    t.options = [this] { drawBrushOptions(); };
    palette.add(std::move(t));
}

std::vector<uint32_t> VegetationEditor::brushPlants(const VegetationSet& set) const {
    std::vector<uint32_t> out;
    for (const Plant& p : set.plants)
        if (p.enabled && !unpainted_.count(p.id)) out.push_back(p.id);
    return out;
}

void VegetationEditor::beginStroke() {
    stroking_ = true;
    stroke_.clear();
    context_->holdUndoStep(true);
}

void VegetationEditor::endStroke() {
    if (!stroking_) return;
    stroking_ = false;
    bool changed = false;
    for (auto& [asset, s] : stroke_) {
        const std::shared_ptr<VegetationMap> map = VegetationStore::instance().editMap(asset);
        if (!map || s.rect.empty()) continue;
        Delta d;
        d.map = asset;
        d.rect = s.rect;
        const size_t n = map->resolution();
        const auto cut = [&](const Plane& from) {
            Plane out;
            for (int z = s.rect.z0; z < s.rect.z1; ++z) {
                const auto row = from.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(z) * n);
                out.insert(out.end(), row + s.rect.x0, row + s.rect.x1);
            }
            return out;
        };
        for (const auto& [plant, before] : s.before)
            if (const Plane* now = map->values(plant)) {
                d.planes.push_back({plant, {cut(before), cut(*now)}});
                historyBytes_ += d.planes.back().second.first.size() * 2;
            }
        d.before = revision_[asset];
        d.after = revision_[asset] = ++revisions_;
        history_.push_back(std::move(d));
        changed = true;
    }
    stroke_.clear();
    while (historyBytes_ > kHistoryBytes && history_.size() > 1) {  // the oldest strokes cannot be undone any more
        for (const auto& [plant, values] : history_.front().planes) historyBytes_ -= values.first.size() * 2;
        history_.erase(history_.begin());
    }
    context_->holdUndoStep(false);
    if (changed) context_->markSceneChanged();
}

bool VegetationEditor::dab(World& world, Vec3 point, float dt, PlantBrush brush) {
    VegetationStore& store = VegetationStore::instance();
    const float radius = std::max(size_ * 0.5f, 0.1f);
    bool any = false;
    for (VegetationTile& tile : vegetationIn(world)) {
        if (tile.terrain.distance(point) > radius) continue;
        const std::vector<uint32_t> plants = brushPlants(*tile.set);
        if (plants.empty()) continue;
        if (!tile.vegetation.map) {
            if (brush == PlantBrush::Rules) continue;  // nothing is painted there
            tile.vegetation.map = createMap(tile);
        }
        const std::shared_ptr<VegetationMap> map = store.editMap(tile.vegetation.map);
        if (!map || !map->valid()) continue;
        const int n = static_cast<int>(map->resolution());
        const float texel = tile.terrain.info.size / static_cast<float>(n);
        const float x = (point.x - tile.terrain.origin.x) / texel, z = (point.z - tile.terrain.origin.z) / texel, r = radius / texel;
        const TerrainRect rect{std::max(static_cast<int>(std::floor(x - r)), 0), std::max(static_cast<int>(std::floor(z - r)), 0), std::min(static_cast<int>(std::ceil(x + r)) + 1, n),
                               std::min(static_cast<int>(std::ceil(z + r)) + 1, n)};
        if (rect.empty()) continue;
        Stroke& s = stroke_[tile.vegetation.map];
        for (const uint32_t plant : plants) {
            if (brush == PlantBrush::Rules && !map->values(plant)) continue;
            Plane& values = map->paint(plant);
            s.before.try_emplace(plant, values);
            const float target = brush == PlantBrush::Add ? 255.0f : brush == PlantBrush::Remove ? 0.0f : static_cast<float>(VegetationMap::kNeutral);
            for (int tz = rect.z0; tz < rect.z1; ++tz)
                for (int tx = rect.x0; tx < rect.x1; ++tx) {
                    const float dx = static_cast<float>(tx) + 0.5f - x, dz = static_cast<float>(tz) + 0.5f - z;
                    const float d = std::sqrt(dx * dx + dz * dz) / std::max(r, 0.5f);
                    if (d >= 1.0f) continue;
                    const float soft = d <= hardness_ ? 1.0f : (1.0f - d) / std::max(1.0f - hardness_, 1e-3f);
                    uint8_t& value = values[static_cast<size_t>(tz) * static_cast<size_t>(n) + static_cast<size_t>(tx)];
                    const float now = static_cast<float>(value), step = std::max(255.0f * soft * strength_ * dt, 1.0f);
                    value = static_cast<uint8_t>(std::lround(now < target ? std::min(now + step, target) : std::max(now - step, target)));
                }
        }
        s.rect.merge(rect);
        map->changed(rect);
        store.mapChanged(tile.vegetation.map);
        any = true;
    }
    return any;
}

void VegetationEditor::sceneBrush(SceneToolInput& view) {
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - frame_).count(), 0.0f, 0.1f);
    frame_ = now;
    if (view.playing || !view.world) return endStroke();
    World& world = *view.world;
    const ImGuiIO& io = ImGui::GetIO();
    if ((view.hovered || view.focused) && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) size_ = std::max(0.5f, size_ / 1.15f);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) size_ = std::min(4000.0f, size_ * 1.15f);
    }
    float along = 0.0f;
    uint32_t entity = 0;
    onGround_ = !view.flying && (view.hovered || stroking_) && raycastTerrain(world, view.rayOrigin, view.rayDirection, 100000.0f, along, entity);
    if (onGround_) point_ = view.rayOrigin + view.rayDirection * along;
    if (view.hovered) {
        view.captureMouse = true;  // clicks paint, they do not select
        view.hideGizmo = true;
    }
    PlantBrush brush = brush_;
    if (io.KeyShift && brush != PlantBrush::Rules) brush = brush == PlantBrush::Add ? PlantBrush::Remove : PlantBrush::Add;
    if (onGround_) {
        const ImU32 color = ui::overlayColor(brush == PlantBrush::Add ? ui::Hue::Green : brush == PlantBrush::Remove ? ui::Hue::Coral : ui::Hue::Sky);
        constexpr int kSegments = 56;
        Vec3 previous{};
        for (int i = 0; i <= kSegments; ++i) {
            const float a = static_cast<float>(i) / kSegments * 6.2831853f;
            Vec3 p = point_ + Vec3{std::cos(a) * size_ * 0.5f, 0.0f, std::sin(a) * size_ * 0.5f};
            const TerrainSample s = sampleTerrain(world, p, false);
            p.y = (s.found ? s.height : point_.y) + 0.15f;
            if (i > 0) view.line(previous, p, color, 2.0f);
            previous = p;
        }
    }
    constexpr float kPerSecond = 4.0f;  // a full dab in a quarter of a second at strength 1
    if (onGround_ && view.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        beginStroke();
        last_ = point_;
        dab(world, point_, std::max(dt, 1.0f / 60.0f) * kPerSecond, brush);
    } else if (stroking_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!onGround_) return;
        const Vec3 way{point_.x - last_.x, 0.0f, point_.z - last_.z};
        const int steps = std::clamp(static_cast<int>(std::sqrt(lengthSq(way)) / std::max(size_ * 0.25f, 0.1f)), 1, 64);
        for (int i = 1; i <= steps; ++i) {
            const Vec3 at = last_ + way * (static_cast<float>(i) / static_cast<float>(steps));
            dab(world, at, (steps > 1 ? 1.0f / 15.0f : dt) * kPerSecond, brush);  // (dragged quickly: every place gets its share)
        }
        last_ = point_;
    } else {
        endStroke();
    }
}

void VegetationEditor::drawBrushOptions() {
    static const struct {
        PlantBrush brush;
        const char *label, *hint;
    } kBrushes[] = {
        {PlantBrush::Add, TR_NOOP("Add"), TR_NOOP("More plants, also where the rules want none")},
        {PlantBrush::Remove, TR_NOOP("Remove"), TR_NOOP("Fewer plants, down to none")},
        {PlantBrush::Rules, TR_NOOP("Restore"), TR_NOOP("Erases what was painted: the rules decide again")},
    };
    const float width = std::max(60.0f, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f);
    for (const auto& b : kBrushes) {
        if (b.brush != PlantBrush::Add) ImGui::SameLine();
        if (ui::button(tr(b.label), ui::Icon::None, tr(b.hint), brush_ == b.brush, width)) brush_ = b.brush;
    }
    if (ui::beginProperties("##plantBrush")) {
        ui::propertyRow(tr("Size"), tr("Diameter in meters ([ and ] in the scene view)"));
        ui::sliderFloat("##size", &size_, 1.0f, 300.0f, "%.1f m", 0.5f, 4000.0f);
        ui::propertyRow(tr("Strength"), tr("How fast the brush works"));
        ui::sliderFloat("##strength", &strength_, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        ui::propertyRow(tr("Hardness"), tr("0: soft all the way to the center, 1: a crisp edge"));
        ui::sliderFloat("##hardness", &hardness_, 0.0f, 1.0f, "%.2f", 0.0f, 1.0f);
        ui::endProperties();
    }
    // which plants: of the selected terrain, or of the first one with vegetation
    World& world = context_->editWorld();
    std::shared_ptr<const VegetationSet> set;
    for (const VegetationTile& t : vegetationIn(world))
        if (!set || t.terrain.entity == context_->selectedEntity()) set = t.set;
    if (!set || set->plants.empty()) return ui::hint(tr("The vegetation has no plants yet: add some in the Inspector of the terrain."));
    ImGui::SeparatorText(tr("Plants"));
    for (const Plant& p : set->plants) {
        ImGui::PushID(static_cast<int>(p.id));
        bool painted = !unpainted_.count(p.id);
        if (ImGui::Checkbox(p.name.c_str(), &painted)) painted ? static_cast<void>(unpainted_.erase(p.id)) : static_cast<void>(unpainted_.insert(p.id));
        ImGui::PopID();
    }
}

// ============================================================================ undo

void VegetationEditor::registerUndo() {
    context_->addUndoParticipant(
        kVegetationPackageId,
        [this] {
            nlohmann::json maps = nlohmann::json::object(), sets = nlohmann::json::object();
            for (const auto& [asset, revision] : revision_)
                if (revision) maps[AssetDatabase::idToString(asset)] = revision;
            for (const uint64_t asset : touchedSets_)
                if (const auto s = VegetationStore::instance().set(asset)) sets[AssetDatabase::idToString(asset)] = s->toJson();
            return nlohmann::json{{"maps", std::move(maps)}, {"sets", std::move(sets)}};
        },
        [this](const nlohmann::json& state) { restoreUndo(state); });
}

void VegetationEditor::apply(const Delta& d, bool forward) {
    const std::shared_ptr<VegetationMap> map = VegetationStore::instance().editMap(d.map);
    if (!map || d.rect.x1 > static_cast<int>(map->resolution()) || d.rect.z1 > static_cast<int>(map->resolution())) return;
    const size_t n = map->resolution(), width = static_cast<size_t>(d.rect.width());
    for (const auto& [plant, values] : d.planes) {
        const Plane& from = forward ? values.second : values.first;
        Plane& to = map->paint(plant);
        for (size_t z = 0; z * width < from.size(); ++z)
            std::copy_n(from.begin() + static_cast<std::ptrdiff_t>(z * width), width,
                        to.begin() + static_cast<std::ptrdiff_t>((z + static_cast<size_t>(d.rect.z0)) * n + static_cast<size_t>(d.rect.x0)));
    }
    map->changed(d.rect);
    VegetationStore::instance().mapChanged(d.map);
}

void VegetationEditor::restoreUndo(const nlohmann::json& state) {
    if (!state.is_object()) return;
    endStroke();
    // maps: stroke by stroke to the revision they had (missing: as loaded)
    const nlohmann::json maps = state.value("maps", nlohmann::json::object());
    for (auto& [asset, current] : revision_) {
        const std::string key = AssetDatabase::idToString(asset);
        const uint64_t target = maps.contains(key) && maps[key].is_number_unsigned() ? maps[key].get<uint64_t>() : 0;
        while (current != target) {
            const bool forward = target > current;
            const Delta* step = nullptr;
            for (const Delta& d : history_)
                if (d.map == asset && (forward ? d.before == current && d.after <= target : d.after == current)) step = &d;
            if (!step) break;  // forgotten
            apply(*step, forward);
            current = forward ? step->after : step->before;
        }
    }
    const nlohmann::json sets = state.value("sets", nlohmann::json::object());
    for (auto it = sets.begin(); it != sets.end(); ++it) {
        const uint64_t asset = AssetDatabase::idFromString(it.key());
        const std::shared_ptr<VegetationSet> s = editableSet(asset);
        if (!s || s->toJson() == it.value()) continue;
        s->fromJson(it.value());
        VegetationStore::instance().setChanged(asset);
    }
}

// ============================================================================ tools for AI assistants

void VegetationEditor::registerTools(ToolRegistry& tools) {
    const auto requireEdit = [this] {
        if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
    };
    tools.add({
        .name = "vegetation_set",
        .title = "Say what grows on a terrain",
        .description =
            "Gives a terrain vegetation (component Vegetation) or changes it: `plants` replaces the list of plants of its .vegetation file. A plant: "
            "name, kind (model or grass), mesh (id of a model), material, spacing (m between neighbors), amount (0..1), layers ([{layer, amount}] "
            "names of terrain layers), heightMin / heightMax, slopeMin / slopeMax (degrees), patchAmount, patchScale, scaleMin / scaleMax, align, "
            "tilt, sink, colorA / colorB (#rrggbbaa), drawDistance, shadowDistance, impostorDistance, wind, bladeHeight, bladeWidth, blades and bend (grass), "
            "collision, collisionRadius, collisionHeight. Everything else keeps its default; "
            "give a plant its `id` back to keep what was painted for it. Without `plants` it only answers. Returns the set's asset id and its plants.",
        .input = ToolSchema()
                     .integer("terrain", "Entity id of the terrain", true)
                     .property("plants", {{"type", "array"}, {"items", {{"type", "object"}}}, {"description", "The plants, the most important first"}}),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            World& world = context_->editWorld();
            const auto entity = static_cast<EntityId>(args.integer("terrain"));
            const ComponentId terrain = world.registry().idOf(kTerrainName), id = world.registry().idOf(kVegetationName);
            if (!world.alive(entity) || !world.has(terrain, entity)) throw ToolError("No terrain with this entity id.");
            Vegetation* v = vegetationOf(world, entity);
            const nlohmann::json& plants = args.get("plants");
            if (plants.is_array()) {
                requireEdit();
                if (!v) {
                    v = static_cast<Vegetation*>(world.add(id, entity));
                    *v = Vegetation{};
                }
                if (!v->set) v->set = createSet(context_->assets().assetsDir() / "Terrains", "Vegetation");
                const std::shared_ptr<VegetationSet> set = editableSet(v->set);
                if (!set) throw ToolError("The vegetation file could not be made (see the console).");
                VegetationSet made;
                for (const nlohmann::json& p : plants) {
                    if (!p.is_object()) throw ToolError("Every plant is an object.");
                    Plant& plant = made.add(p.value("kind", std::string()) == "grass" ? PlantKind::Grass : PlantKind::Model, "Plant");
                    plant.read(p);
                }
                VegetationSet checked;
                std::string error;
                if (!checked.fromJson(made.toJson(), &error)) throw ToolError(error);
                touchSet(v->set);
                set->plants = std::move(checked.plants);
                setEdited(v->set);
            }
            if (!v || !v->set) return ToolResult::json({{"set", nullptr}, {"plants", nlohmann::json::array()}});
            const std::shared_ptr<const VegetationSet> set = VegetationStore::instance().set(v->set);
            return ToolResult::json({{"set", AssetDatabase::idToString(v->set)}, {"plants", set ? set->toJson()["plants"] : nlohmann::json::array()}});
        },
    });
    tools.add({
        .name = "vegetation_paint",
        .title = "Paint plants",
        .description = "Adds plants, removes them or gives a place back to the rules, in circles on the terrains (e.g. to clear a road or a village).",
        .input = ToolSchema()
                     .choice("mode", "add: everywhere in the circle; remove: none there; rules: as the vegetation's rules say", {"add", "remove", "rules"}, true)
                     .property("points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}}}, {"description", "Centers of the circles: [x, z] in the world"}}, true)
                     .number("size", "Diameter in meters (default 20)")
                     .number("hardness", "0: soft all the way to the center, 1: a crisp edge (default 0.8)")
                     .property("plants", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Names of the plants (default: all)"}}),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            requireEdit();
            const std::string mode = args.string("mode");
            const PlantBrush brush = mode == "add" ? PlantBrush::Add : mode == "remove" ? PlantBrush::Remove : PlantBrush::Rules;
            const float size = size_, strength = strength_, hardness = hardness_;
            const std::unordered_set<uint32_t> unpainted = unpainted_;
            size_ = std::clamp(static_cast<float>(args.number("size", 20.0)), 0.5f, 100000.0f);
            hardness_ = std::clamp(static_cast<float>(args.number("hardness", 0.8)), 0.0f, 1.0f);
            strength_ = 1.0f;
            unpainted_.clear();
            World& world = context_->editWorld();
            if (const nlohmann::json& names = args.get("plants"); names.is_array() && !names.empty())
                for (const VegetationTile& t : vegetationIn(world))
                    for (const Plant& p : t.set->plants)
                        if (std::find(names.begin(), names.end(), nlohmann::json(p.name)) == names.end()) unpainted_.insert(p.id);
            int painted = 0;
            beginStroke();
            for (const nlohmann::json& p : args.get("points"))
                if (p.is_array() && p.size() >= 2 && p[0].is_number() && p.back().is_number())
                    painted += dab(world, {p[0].get<float>(), 0.0f, p.back().get<float>()}, 1.0f, brush);
            endStroke();
            size_ = size, strength_ = strength, hardness_ = hardness;
            unpainted_ = unpainted;
            return ToolResult::json({{"painted", painted}});
        },
    });
    tools.add({
        .name = "vegetation_near",
        .title = "Find a plant",
        .description = "The plant nearest to a place, and how many plants are in memory: to check what grows where.",
        .input = ToolSchema().vec3("position", "World position", true).number("radius", "Meters (default 20)"),
        .handler = [this](const ToolArgs& args, ToolCall&) {
            const World* world = context_->viewedWorld();
            if (!world) throw ToolError("No scene is open.");
            const PlantHit hit = plantNear(*world, args.vec3("position"), static_cast<float>(args.number("radius", 20.0)));
            const VegetationStore::Stats stats = VegetationStore::instance().stats();
            nlohmann::json out{{"found", hit.found}, {"plantsInMemory", stats.plants}, {"bytes", stats.bytes}};
            if (hit.found) {
                out["name"] = hit.name;
                out["terrain"] = hit.entity;
                out["position"] = {hit.position.x, hit.position.y, hit.position.z};
                out["scale"] = hit.scale;
            }
            return ToolResult::json(out);
        },
    });
}

}  // namespace me::editor
