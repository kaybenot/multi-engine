// Generators of other packages (TerrainGenerator.h): the registry, the terrain editor as their
// host (generating, live previews, regenerating on save) and the Generator part of the Terrain
// inspector.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "TerrainEditor.h"
#include "me/core/Log.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/world/World.h"

namespace me {

TerrainGenerators& TerrainGenerators::instance() {
    static TerrainGenerators generators;
    return generators;
}

void TerrainGenerators::add(TerrainGenerator* generator) {
    if (generator && std::find(generators_.begin(), generators_.end(), generator) == generators_.end()) generators_.push_back(generator);
}

void TerrainGenerators::remove(TerrainGenerator* generator) { generators_.erase(std::remove(generators_.begin(), generators_.end(), generator), generators_.end()); }

TerrainGenerator* TerrainGenerators::find(std::string_view type) const {
    for (TerrainGenerator* g : generators_)
        if (type == g->type()) return g;
    return nullptr;
}

}  // namespace me

namespace me::editor {
namespace {

std::string generatorType(const Terrain& t) { return std::string(t.generator, strnlen(t.generator, sizeof(t.generator))); }

// Bilinear resampling of a square grid of `from` x `from` values to `to` x `to` (corners on corners).
template <class T, class Out>
void resampleSquare(const std::vector<T>& src, uint32_t from, uint32_t to, Out&& out) {
    const float scale = to > 1 ? static_cast<float>(from - 1) / static_cast<float>(to - 1) : 0.0f;
    for (uint32_t z = 0; z < to; ++z)
        for (uint32_t x = 0; x < to; ++x) {
            const float fx = static_cast<float>(x) * scale, fz = static_cast<float>(z) * scale;
            const uint32_t x0 = std::min(static_cast<uint32_t>(fx), from - 1), z0 = std::min(static_cast<uint32_t>(fz), from - 1);
            const uint32_t x1 = std::min(x0 + 1, from - 1), z1 = std::min(z0 + 1, from - 1);
            const float tx = fx - static_cast<float>(x0), tz = fz - static_cast<float>(z0);
            auto at = [&](uint32_t px, uint32_t pz) { return static_cast<float>(src[size_t{pz} * from + px]); };
            const float top = at(x0, z0) + (at(x1, z0) - at(x0, z0)) * tx, bottom = at(x0, z1) + (at(x1, z1) - at(x0, z1)) * tx;
            out(size_t{z} * to + x, top + (bottom - top) * tz);
        }
}

uint32_t sideOf(size_t values) { return static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(values)))); }

}  // namespace

// ============================================================================ host

std::vector<GeneratedTerrain> TerrainEditor::terrains(uint64_t asset) {
    std::vector<GeneratedTerrain> out;
    if (context_->playSession()) return out;
    for (const TerrainTile& t : terrainTiles(context_->editWorld())) {
        if (asset && t.terrain.generatorAsset != asset) continue;
        GeneratedTerrain g;
        g.entity = t.entity;
        g.name = context_->assets().displayName(t.terrain.data);
        g.request.asset = t.terrain.generatorAsset;
        g.request.seed = t.terrain.generatorSeed;
        g.request.origin = t.origin;
        g.request.size = t.info.size;
        g.request.resolution = t.info.resolution;
        out.push_back(std::move(g));
    }
    return out;
}

const std::vector<float>* TerrainEditor::generatedLayer(uint32_t entity) {
    if (context_->playSession()) return nullptr;
    // during a live preview: what it had before (not the preview itself)
    if (const auto preview = previews_.find(entity); preview != previews_.end()) return &preview->second.generated;
    const std::optional<TerrainInstance> t = editableTerrain(context_->editWorld(), entity);
    return t ? &t->data->generatedHeights() : nullptr;  // (the store holds on to it while editing)
}

uint32_t TerrainEditor::selectedTerrain() { return context_->playSession() ? 0u : terrainOf(context_->editWorld(), context_->selectedEntity()); }

bool TerrainEditor::generate(uint32_t entity) {
    endPreview(entity);
    World& world = context_->editWorld();
    if (const std::optional<TerrainInstance> found = editableTerrain(world, entity)) {
        const TerrainInstance& t = *found;
        const std::string type = generatorType(t.terrain);
        TerrainGenerator* generator = TerrainGenerators::instance().find(type);
        if (!generator) {
            logError("{}", trf("terrain: the generator {} is not available (its package is not enabled)", type.empty() ? "-" : type));
            return false;
        }
        if (!t.terrain.generatorAsset) {
            logError("{}", tr("terrain: pick what the generator generates from (Settings > Generator)"));
            return false;
        }
        TerrainGeneratorRequest request;
        request.asset = t.terrain.generatorAsset;
        request.seed = t.terrain.generatorSeed;
        request.origin = t.origin;
        request.size = t.data->size();
        request.resolution = t.data->resolution();
        request.maskResolution = t.data->paintResolution();
        request.current = generatedLayer(entity);
        TerrainGeneratorResult result;
        const auto start = std::chrono::steady_clock::now();
        if (!generator->generate(request, result) || result.heights.size() != size_t{request.resolution} * request.resolution) {
            logError("{}", trf("terrain: generating failed: {}", result.error.empty() ? std::string("no heights") : result.error));
            return false;
        }
        TerrainData& d = *t.data;
        changeHeights(
            world, entity, t.terrain.data, d,
            [&](TerrainData& data) {
                data.setGenerated(result.heights);
                data.setMasks(std::move(result.masks));
                return true;
            },
            true);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        logInfo("{}", trf("terrain: {} generated in {:.0f} ms", context_->assets().displayName(t.terrain.data), ms));
        return true;
    }
    return false;
}

void TerrainEditor::preview(uint32_t entity, const TerrainGeneratorResult& result, uint32_t resolution) {
    if (context_->playSession() || stroking_ || resolution < 2 || result.heights.size() != size_t{resolution} * resolution) return;
    World& world = context_->editWorld();
    if (const std::optional<TerrainInstance> t = editableTerrain(world, entity)) {
        TerrainData& d = *t->data;
        if (!previews_.count(entity)) previews_[entity] = {d.baseHeights(), d.generatedHeights(), d.masks(), d.dirty()};
        std::vector<float> heights(d.generatedHeights().size());
        resampleSquare(result.heights, resolution, d.resolution(), [&](size_t i, float v) { heights[i] = v; });
        d.setGenerated(heights);
        std::vector<TerrainMask> masks;
        const uint32_t pr = d.paintResolution();
        for (const TerrainMask& m : result.masks) {
            const uint32_t side = sideOf(m.values.size());
            if (side < 2 || size_t{side} * side != m.values.size()) continue;
            TerrainMask& out = masks.emplace_back();
            out.name = m.name;
            out.values.resize(size_t{pr} * pr);
            resampleSquare(m.values, side, pr, [&](size_t i, float v) { out.values[i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 255.0f))); });
        }
        d.setMasks(std::move(masks));
        recomposeAll(world, entity);
    }
}

void TerrainEditor::endPreview(uint32_t entity) {
    auto it = previews_.find(entity);
    if (it == previews_.end()) return;
    Preview saved = std::move(it->second);
    previews_.erase(it);
    World& world = context_->editWorld();
    if (const std::optional<TerrainInstance> t = editableTerrain(world, entity)) {
        TerrainData& d = *t->data;
        if (saved.base.size() != d.baseHeights().size()) return;  // resampled meanwhile: keep what is there
        d.baseHeights() = std::move(saved.base);
        d.generatedHeights() = std::move(saved.generated);
        d.setMasks(std::move(saved.masks));
        recomposeAll(world, entity);
        d.setDirty(saved.dirty);
    }
}

void TerrainEditor::endPreviews() {
    while (!previews_.empty()) endPreview(previews_.begin()->first);
}

void TerrainEditor::sourceSaved(uint64_t asset) {
    if (!asset || context_->playSession()) return;
    for (const TerrainTile& t : terrainTiles(context_->editWorld()))
        if (t.terrain.generatorAsset == asset && t.terrain.generatorAuto) generate(t.entity);
}

// ============================================================================ inspector

bool TerrainEditor::drawGenerator(EntityId entity, Terrain& t, TerrainData& data) {
    bool changed = false;
    ImGui::SeparatorText(tr("Generator"));
    const TerrainGenerators& registry = TerrainGenerators::instance();
    const std::string type = generatorType(t);
    TerrainGenerator* generator = registry.find(type);
    if (registry.all().empty() && type.empty()) {
        ui::hint(tr("No generator package is enabled (e.g. Terrain Graph). The heights come from sculpting and heightmap imports."));
    } else if (ui::beginProperties("##generator")) {
        ui::propertyRow(tr("Generator"), tr("What makes the generated heights and the masks"));
        const std::string current = generator ? tr(generator->displayName()) : type.empty() ? std::string(tr("None")) : type;
        if (ImGui::BeginCombo("##type", current.c_str())) {
            if (ImGui::Selectable(tr("None"), type.empty())) {
                std::memset(t.generator, 0, sizeof(t.generator));
                changed = true;
            }
            for (TerrainGenerator* g : registry.all())
                if (ImGui::Selectable(tr(g->displayName()), g == generator)) {
                    std::memset(t.generator, 0, sizeof(t.generator));
                    std::strncpy(t.generator, g->type(), sizeof(t.generator) - 1);
                    if (generator != g) t.generatorAsset = 0;
                    changed = true;
                }
            ImGui::EndCombo();
        }
        if (generator) {
            ui::propertyRow(tr("Source"), tr("The file it generates from (drag one here from the Project panel)"));
            const std::string shown = t.generatorAsset ? context_->assets().displayName(t.generatorAsset) : std::string(tr("None"));
            if (ImGui::BeginCombo("##source", shown.c_str())) {
                for (const AssetInfo* a : context_->assets().all())
                    if (a->path.extension() == generator->assetExtension() && ImGui::Selectable(a->relative.c_str(), a->id == t.generatorAsset)) {
                        t.generatorAsset = a->id;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET")) {
                    const AssetId dropped = *static_cast<const AssetId*>(p->Data);
                    const AssetInfo* info = context_->assets().find(dropped);
                    if (info && info->path.extension() == generator->assetExtension()) {
                        t.generatorAsset = dropped;
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ui::propertyRow(tr("Seed"), tr("Another variation of the same source"));
            int seed = static_cast<int>(t.generatorSeed);
            if (ImGui::DragInt("##seed", &seed, 0.2f, 0, 1000000)) {
                t.generatorSeed = static_cast<uint32_t>(std::max(seed, 0));
                changed = true;
            }
            ui::propertyRow(tr("Regenerate On Save"), tr("Generated again whenever the source is saved"));
            bool autoGenerate = t.generatorAuto != 0;
            if (ImGui::Checkbox("##auto", &autoGenerate)) {
                t.generatorAuto = autoGenerate ? 1u : 0u;
                changed = true;
            }
        }
        ui::endProperties();
    }
    if (!type.empty() && !generator)
        ui::helpBox(trf("The generator {} is not available: its package is not enabled. The terrain keeps the heights and masks it was last "
                        "generated with.",
                        type)
                        .c_str(),
                    1);
    if (generator) {
        ImGui::BeginDisabled(!t.generatorAsset);
        if (ui::button(tr("Generate"), ui::Icon::Refresh, tr("Replaces the generated heights and the masks; sculpting, painting, holes and volumes stay (one undo step)"),
                       false, -1.0f)) {
            if (changed) context_->markSceneChanged();  // the settings first
            changed = false;
            status_ = generate(entity) ? tr("Generated.") : tr("Generating failed (see the console).");
        }
        ImGui::EndDisabled();
    }
    if (!data.masks().empty()) {
        std::string names;
        for (const TerrainMask& m : data.masks()) names += (names.empty() ? "" : ", ") + m.name;
        ui::hint(trf("Masks: {} (layer rules of the material can use them)", names).c_str());
    }
    return changed;
}

}  // namespace me::editor
