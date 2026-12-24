// Editor side of package me.terrain: creating terrains and volumes, saving, undo of brush strokes,
// baking the Terrain Volumes into the terrains under them, menus and tools for AI assistants.
#include "TerrainEditor.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "me/core/Hash.h"
#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/SplineShapes.h"
#include "me/netcode/NetComponents.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/World.h"

namespace me::editor {

// ============================================================================ helpers

EntityId terrainOf(const World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kTerrainName);
    return id != kInvalidComponent && world.alive(entity) && world.has(id, entity) ? entity : kInvalidEntity;
}

Terrain* terrainComponent(World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kTerrainName);
    return id == kInvalidComponent || !world.alive(entity) ? nullptr : static_cast<Terrain*>(world.get(id, entity));
}

TerrainVolume* volumeComponent(World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kTerrainVolumeName);
    return id == kInvalidComponent || !world.alive(entity) ? nullptr : static_cast<TerrainVolume*>(world.get(id, entity));
}

std::optional<TerrainInstance> editableTerrain(const World& world, EntityId entity) {
    for (const TerrainTile& t : terrainTiles(world)) {
        if (t.entity != entity) continue;
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(t.terrain.data);
        if (!d || !d->valid() || d->runtimeOnly()) return std::nullopt;
        return TerrainInstance{t.entity, t.origin, t.terrain, std::move(d)};
    }
    return std::nullopt;
}

std::vector<TerrainInstance> editableTerrains(const World& world, const VolumeBounds& bounds) {
    std::vector<TerrainInstance> out;
    for (const TerrainTile& t : terrainTiles(world)) {
        if (!bounds.overlaps({t.origin.x, t.origin.z, t.origin.x + t.info.size, t.origin.z + t.info.size})) continue;
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(t.terrain.data);
        if (d && d->valid() && !d->runtimeOnly()) out.push_back({t.entity, t.origin, t.terrain, std::move(d)});
    }
    return out;
}

const Transform* transformOf(const World& world, EntityId entity) {
    const ComponentId id = world.registry().idOf(kTransformName);
    return id == kInvalidComponent ? nullptr : static_cast<const Transform*>(world.get(id, entity));
}

namespace {

fs::path uniqueFile(const fs::path& folder, std::string base, const char* extension) {
    for (char& c : base)  // an entity's name may have anything in it
        if (static_cast<unsigned char>(c) < 32 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos) c = '_';
    std::error_code ec;
    for (int i = 1;; ++i) {
        const fs::path p = folder / (base + (i == 1 ? std::string() : " " + std::to_string(i)) + extension);
        if (!fs::exists(p, ec)) return p;
    }
}

uint64_t hashBytes(const void* data, size_t size) { return fnv1a64(std::string_view(static_cast<const char*>(data), size)); }

}  // namespace

// ============================================================================ lifetime

void TerrainEditor::attach(EditorContext& context) {
    EditorPackage::attach(context);
    TerrainStore::instance().setEditing(true);
    brush_.size = 24.0f;
    brush_.strength = 0.5f;
    registerUndo();
    TerrainGenerators::instance().setHost(this);
}

void TerrainEditor::detach() {
    stopDerivedFiles();
    endPreviews();
    TerrainGenerators::instance().setHost(nullptr);
    context_->removeUndoParticipant(kTerrainPackageId);
    TerrainStore::instance().setDebugView(TerrainDebugView::None);
    TerrainStore::instance().clear();
    TerrainStore::instance().setEditing(false);
}

void TerrainEditor::onEvent(EditorEvent event) {
    if (event == EditorEvent::SceneSaved) {
        std::string error;
        if (!saveAll(&error)) logError("terrain: {}", error);
    } else if (event == EditorEvent::SceneOpened) {
        watched_.clear();
        terrainOrigins_.clear();
        terrainMaterials_.clear();
        watchPrimed_ = false;
        pendingBounds_.clear();
        mode_ = TerrainMode::None;
        updateDerivedFiles();
    } else if (event == EditorEvent::FilesChanged) {
        updateDerivedFiles();
    }
}

void TerrainEditor::stopDerivedFiles() {
    if (!derived_) return;
    derived_->cancel = true;
    derived_->done.wait();
    derived_.reset();
}

// What the terrains of the scene need beside their files (collision, coarser copies) and what is not there: a
// project fresh from version control, or saved by an older engine.
void TerrainEditor::updateDerivedFiles() {
    stopDerivedFiles();
    if (context_->playSession()) return;
    std::vector<uint64_t> ids;
    for (const TerrainTile& t : terrainTiles(context_->editWorld()))
        if (const auto d = TerrainStore::instance().loaded(t.terrain.data); !d || !d->dirty()) ids.push_back(t.terrain.data);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    // (looked up here: the asset database belongs to this thread)
    std::vector<TerrainStore::DerivedFiles> files;
    for (const uint64_t id : ids)
        if (TerrainStore::DerivedFiles f; TerrainStore::derivedFiles(context_->assets(), id, f)) files.push_back(std::move(f));
    if (files.empty()) return;
    derived_ = std::make_unique<DerivedFiles>();
    derived_->done = runAsync([files = std::move(files), cancel = &derived_->cancel] {
        int made = 0;
        for (const TerrainStore::DerivedFiles& f : files) {
            if (*cancel) break;
            std::string error;
            if (TerrainStore::updateDerivedFiles(f, &error)) ++made;
            else if (!error.empty()) logWarn("terrain: {}", error);
        }
        return made;
    });
}

bool TerrainEditor::buildContent(BuildContent& build, std::string* error) {
    std::error_code ec;
    int copied = 0;
    for (const AssetInfo* asset : context_->assets().all()) {
        const AssetInfo& info = *asset;
        if (info.type != AssetType::Terrain) continue;
        TerrainStore::DerivedFiles f;
        if (!TerrainStore::derivedFiles(context_->assets(), info.id, f)) continue;
        std::string problem;
        if (!TerrainStore::updateDerivedFiles(f, &problem) && !problem.empty()) {
            if (error) *error = "terrain " + info.relative + ": " + problem;
            return false;
        }
        if (!build.client) continue;  // (the collision files are copied with everybody's)
        const fs::path to = build.content / "Library" / "Imported";
        fs::create_directories(to, ec);
        for (const fs::path& lod : f.lods) {
            if (!fs::exists(lod, ec)) continue;
            fs::copy_file(lod, to / lod.filename(), fs::copy_options::overwrite_existing, ec);
            if (ec) {
                if (error) *error = "cannot copy " + lod.filename().string() + ": " + ec.message();
                return false;
            }
            ++copied;
        }
    }
    build.files += copied;
    if (copied) build.log("build:   terrain copies for the distance (" + std::to_string(copied) + " files)");
    return true;
}

bool TerrainEditor::drawSettingsPage(const std::string& page, ProjectSettings& settings) {
    if (page != "Terrain") return false;
    TerrainSettings s = settings.get<TerrainSettings>();
    bool changed = false;
    ImGui::TextWrapped("%s", tr("A world may have any number of terrains side by side: those around the camera are loaded in full, those farther away from coarser copies of their data."));
    ImGui::Spacing();
    if (ui::beginProperties("##terrain")) {
        ui::propertyRow(tr("Full detail distance"), tr("Within this distance a terrain is drawn from all of its data; twice as far from a copy with half the samples a side, and so on. A terrain's Detail multiplies it. 0: always all of the data."));
        changed |= ImGui::DragFloat("##full", &s.fullDetailDistance, 10.0f, 0.0f, 1.0e6f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
        int memory = static_cast<int>(s.memoryMegabytes), upload = static_cast<int>(s.uploadMegabytes), cache = static_cast<int>(std::min<uint32_t>(s.cacheMegabytes, 1u << 30));
        ui::propertyRow(tr("Memory for unused terrains"), tr("Terrain data nothing uses right now stays in memory up to this much, so that going back does not load it again. 0: no limit."));
        if (ImGui::DragInt("##memory", &memory, 8.0f, 0, 1 << 20, "%d MB", ImGuiSliderFlags_AlwaysClamp)) s.memoryMegabytes = static_cast<uint32_t>(memory), changed = true;
        ui::propertyRow(tr("Upload per frame"), tr("How much terrain data goes to the graphics card in one frame while terrains come closer. Less: smoother frames; more: details are there sooner."));
        if (ImGui::DragInt("##upload", &upload, 0.2f, 1, 1024, "%d MB", ImGuiSliderFlags_AlwaysClamp)) s.uploadMegabytes = static_cast<uint32_t>(upload), changed = true;
        ui::propertyRow(tr("Disk space for generated terrains"), tr("Terrains made while playing (Terrain World) are kept in the player's cache folder up to this much, so that coming back does not make them again. 0: no limit."));
        if (ImGui::DragInt("##cache", &cache, 16.0f, 0, 1 << 30, "%d MB", ImGuiSliderFlags_AlwaysClamp)) s.cacheMegabytes = static_cast<uint32_t>(cache), changed = true;
        ui::propertyRow(tr("Changed ground visible from"), tr("Players this near are sent what game code changed on the ground (Terrain.Raise, Paint, ...); farther away they see it as it was. 0: the view distance of the network settings."));
        changed |= ImGui::DragFloat("##changes", &s.changesDistance, 5.0f, 0.0f, 1.0e6f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
        ui::endProperties();
    }
    if (changed) settings.set(s);
    return changed;
}

void TerrainEditor::onPlayStarted() {
    // the play mode's server reads the collision files: they must show what is drawn
    std::string error;
    if (!saveAll(&error)) logError("terrain: {}", error);  // previews end there
    if (derived_) derived_->done.wait();
    stroking_ = rampDragging_ = false;
}

bool TerrainEditor::saveAll(std::string* error) {
    endPreviews();  // previews are never saved
    TerrainStore& store = TerrainStore::instance();
    bool ok = true;
    const std::vector<uint64_t> unsaved = store.unsavedData();
    const bool making = derived_ != nullptr && !unsaved.empty();
    if (making) stopDerivedFiles();  // (it may be writing the same files)
    for (uint64_t id : unsaved) {
        std::string e;
        if (!store.save(id, &e)) {
            ok = false;
            if (error) *error = e;
        }
    }
    for (uint64_t id : store.unsavedMaterials()) {
        std::string e;
        if (!store.saveMaterial(id, &e)) {
            ok = false;
            if (error) *error = e;
        }
    }
    if (making) updateDerivedFiles();
    return ok;
}

// ============================================================================ creating

uint64_t TerrainEditor::createMaterialFile(const fs::path& folder, const char* name) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = uniqueFile(folder, name, ".terrainmat");
    std::string error;
    if (!TerrainMaterial::defaultMaterial().save(file, &error)) {
        logError("terrain: {}", error);
        return 0;
    }
    return context_->assets().ensure(file);
}

EntityId TerrainEditor::createTerrain(const char* name, uint32_t resolution, float size, Vec3 position, uint64_t material, const TerrainData* edgeFrom,
                                      int edgeSide) {
    AssetDatabase& assets = context_->assets();
    const fs::path folder = assets.assetsDir() / "Terrains";
    std::error_code ec;
    fs::create_directories(folder, ec);
    auto data = std::make_shared<TerrainData>();
    data->create(resolution, size, 0.0f);
    if (edgeFrom && edgeFrom->valid() && edgeFrom->resolution() == data->resolution()) {
        // a neighbor: its shared edge copied, stretched across (seamless from the start)
        const int n = static_cast<int>(data->resolution());
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {
                float h = 0.0f;
                switch (edgeSide) {
                    case 0: h = edgeFrom->heightAt(n - 1, z); break;  // we are at +X
                    case 1: h = edgeFrom->heightAt(0, z); break;      // -X
                    case 2: h = edgeFrom->heightAt(x, n - 1); break;  // +Z
                    default: h = edgeFrom->heightAt(x, 0); break;     // -Z
                }
                data->baseHeights()[static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x)] = h;
            }
        data->bakeDelta();  // the copied edge is where it starts, not sculpting
        data->copyBaseToFinal({0, 0, n, n});
        data->finalChangedAll();
    }
    const fs::path file = uniqueFile(folder, name, ".terrain");
    std::string error;
    if (!data->save(file, &error)) {
        logError("terrain: {}", error);
        return kInvalidEntity;
    }
    const AssetId dataId = assets.ensure(file);
    TerrainStore::instance().put(dataId, data);
    if (!data->writeCollision(assets.importedPath(dataId, ".hcol"), &error) || !TerrainStore::writeLods(assets, dataId, *data, &error))
        logError("terrain: {}", error);
    if (!material) material = createMaterialFile(folder, name);
    const EntityId e = context_->createEntity(name);
    World& world = context_->editWorld();
    if (auto* t = static_cast<Transform*>(world.get(context_->registry().idOf(kTransformName), e))) {
        *t = Transform{};
        t->position = position;
    }
    if (auto* t = static_cast<Terrain*>(world.add(context_->registry().idOf(kTerrainName), e))) {
        *t = Terrain{};
        t->data = dataId;
        t->material = material;
    }
    // part of the level: the server and every client load it from the scene, nothing is replicated
    if (const ComponentId staticId = context_->registry().idOf(kStaticName); staticId != kInvalidComponent) world.add(staticId, e);
    context_->markSceneChanged();
    mode_ = TerrainMode::Sculpt;
    return e;
}

EntityId TerrainEditor::createTerrainWorld(const char* name, uint64_t source, uint32_t seed) {
    TerrainGenerator* generator = nullptr;
    for (TerrainGenerator* g : TerrainGenerators::instance().all())
        for (const AssetInfo* a : context_->assets().all())
            if (!generator && a->path.extension() == g->assetExtension() && (!source || a->id == source)) {
                generator = g;
                source = a->id;
            }
    const EntityId e = context_->createEntity(name);
    World& world = context_->editWorld();
    const ComponentRegistry& reg = context_->registry();
    if (auto* t = static_cast<Transform*>(world.get(reg.idOf(kTransformName), e))) *t = Transform{};
    if (auto* t = static_cast<Terrain*>(world.add(reg.idOf(kTerrainName), e))) {
        *t = Terrain{};
        if (generator) {
            std::strncpy(t->generator, generator->type(), sizeof(t->generator) - 1);
            t->generatorAsset = source;
        }
        t->generatorSeed = seed;
        t->material = createMaterialFile(context_->assets().assetsDir() / "Terrains", name);
    }
    if (auto* g = static_cast<TerrainWorld*>(world.add(reg.idOf(kTerrainWorldName), e))) *g = TerrainWorld{};
    context_->markSceneChanged();
    return e;
}
EntityId TerrainEditor::splineOfRoad(World& world, EntityId entity) {
    const TerrainVolume* v = volumeComponent(world, entity);
    const Transform* t = transformOf(world, entity);
    if (!v || !t || (v->shape != static_cast<uint32_t>(TerrainShape::Road) && v->shape != static_cast<uint32_t>(TerrainShape::River))) return kInvalidEntity;
    if (const EntityId spline = volumeSplineEntity(world, entity); spline != kInvalidEntity) return spline;
    // its points were relative to its place only; a Spline also turns and grows with its entity
    SplineShape shape;
    const Quat back = conjugate(normalize(t->rotation));
    const auto over = [](float a, float b) { return std::abs(b) > 1e-6f ? a / b : a; };
    for (uint32_t i = 0; i < std::min(v->pointCount, kVolumeMaxPoints); ++i) {
        const Vec3 p = rotate(back, v->points[i]);
        shape.points.push_back({{over(p.x, t->scale.x), over(p.y, t->scale.y), over(p.z, t->scale.z)}, 0.0f});
    }
    Spline* s = world.add<Spline>(entity);
    s->kind = static_cast<uint32_t>(SplineKind::UniformCatmullRom);
    setSplineShape(*context_, world, entity, shape);
    TerrainVolume* own = volumeComponent(world, entity);
    own->pointCount = 0;
    std::fill(std::begin(own->points), std::end(own->points), Vec3{});
    context_->markSceneChanged();
    return entity;
}

void TerrainEditor::snapToGround(World& world, EntityId spline) {
    const Transform* t = transformOf(world, spline);
    if (!t) return;
    SplineShape shape = splineShape(world, spline);
    const Quat rotation = normalize(t->rotation);
    const Vec3 scale = t->scale, origin = t->position;
    for (SplinePoint& p : shape.points) {
        Vec3 at = origin + rotate(rotation, Vec3{p.position.x * scale.x, p.position.y * scale.y, p.position.z * scale.z});
        const TerrainSample s = sampleTerrain(world, at, false);
        if (!s.found) continue;
        at = rotate(conjugate(rotation), Vec3{at.x, s.height, at.z} - origin);
        const auto over = [](float a, float b) { return std::abs(b) > 1e-6f ? a / b : a; };
        p.position = {over(at.x, scale.x), over(at.y, scale.y), over(at.z, scale.z)};
    }
    setSplineShape(*context_, world, spline, shape);
}

bool TerrainEditor::splineOnGround(const World& world, EntityId entity) const { return volumeSplineEntity(world, entity) == entity; }

EntityId TerrainEditor::createVolume(TerrainShape shape, Vec3 position) {
    const EntityId e = context_->createEntity(terrainShapeName(shape));
    World& world = context_->editWorld();
    const ComponentRegistry& reg = context_->registry();
    auto* t = static_cast<Transform*>(world.get(reg.idOf(kTransformName), e));
    if (t) t->position = position;
    if (auto* v = static_cast<TerrainVolume*>(world.add(reg.idOf(kTerrainVolumeName), e))) {
        *v = defaultVolume(shape);
    }
    // roads and rivers: along a curve with its points on the ground
    if (const EntityId spline = splineOfRoad(world, e); spline != kInvalidEntity) snapToGround(world, spline);
    // edit-time only: the game never needs to send it anywhere
    if (const ComponentId serverOnly = reg.idOf(kServerOnlyName); serverOnly != kInvalidComponent) world.add(serverOnly, e);
    context_->markSceneChanged();
    return e;
}

// ============================================================================ menus

void TerrainEditor::drawMenu(Menu menu) {
    if (menu == Menu::Entity) {
        if (!ImGui::BeginMenu(tr("Terrain"))) return;
        const bool playing = context_->playSession() != nullptr;
        ImGui::BeginDisabled(playing);
        if (ImGui::MenuItem(tr("Terrain (1 km, 1 m detail)"))) createTerrain("Terrain", 1025, 1024.0f, {-512.0f, 0.0f, -512.0f});
        if (ImGui::MenuItem(tr("Large Terrain (4 km, 2 m detail)"))) createTerrain("Terrain", 2049, 4096.0f, {-2048.0f, 0.0f, -2048.0f});
        if (ImGui::MenuItem(tr("Small Terrain (256 m, 0.5 m detail)"))) createTerrain("Terrain", 513, 256.0f, {-128.0f, 0.0f, -128.0f});
        if (ImGui::MenuItem(tr("Endless Terrain (generated while playing)"))) createTerrainWorld("Terrain World", 0, 1);
        ImGui::SetItemTooltip("%s", tr("Ground without an end, made around the players from a terrain graph while the game runs"));
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Terrain Volume"))) {
            static const TerrainShape kShapes[] = {TerrainShape::Plateau, TerrainShape::Ramp,   TerrainShape::Road,    TerrainShape::River,
                                                  TerrainShape::Hill,    TerrainShape::Mountain, TerrainShape::Crater, TerrainShape::Ridge,
                                                  TerrainShape::Valley,  TerrainShape::Terraces, TerrainShape::Noise,  TerrainShape::Smooth};
            for (TerrainShape s : kShapes) {
                if (s == TerrainShape::Hill || s == TerrainShape::Terraces) ImGui::Separator();
                if (ImGui::MenuItem(tr(terrainShapeName(s)))) {
                    // in front of the camera, on the ground (createEntity places it there)
                    createVolume(s, {});
                }
            }
            ImGui::EndMenu();
        }
        ImGui::EndDisabled();
        ImGui::EndMenu();
        return;
    }
    if (menu == Menu::Gizmos) {
        if (!ImGui::BeginMenu(tr("Terrain View"))) return;
        TerrainStore& store = TerrainStore::instance();
        static const std::pair<TerrainDebugView, const char*> kViews[] = {
            {TerrainDebugView::None, TR_NOOP("Normal")},
            {TerrainDebugView::Slope, TR_NOOP("Slope (green walkable, orange steep, red too steep)")},
            {TerrainDebugView::Lod, TR_NOOP("Level of detail")},
            {TerrainDebugView::Layers, TR_NOOP("Layers (their tints)")},
            {TerrainDebugView::Wireframe, TR_NOOP("Wireframe")},
        };
        for (const auto& [v, name] : kViews)
            if (ImGui::MenuItem(tr(name), nullptr, store.debugView() == v)) store.setDebugView(v);
        ImGui::EndMenu();
    }
}

void TerrainEditor::drawCreateMenu(const fs::path& folder) {
    if (ImGui::MenuItem(tr("Terrain Material"))) {
        const uint64_t id = createMaterialFile(folder, "New Terrain Material");
        if (const AssetInfo* info = context_->assets().find(id)) context_->selectFile(info->path);
    }
}

// ============================================================================ composing volumes

std::vector<PlacedVolume> TerrainEditor::volumesOf(const World& world) const {
    std::vector<PlacedVolume> out;
    const ComponentId volumeId = world.registry().idOf(kTerrainVolumeName);
    if (volumeId == kInvalidComponent) return out;
    for (EntityId e : world.entitiesWith(volumeId))
        if (PlacedVolume v; placeVolume(world, e, v)) out.push_back(std::move(v));
    sortVolumes(out);
    return out;
}

void TerrainEditor::recompose(World& world, EntityId terrain, const TerrainRect& samples) {
    if (samples.empty()) return;
    if (const std::optional<TerrainInstance> t = editableTerrain(world, terrain)) compose(*t, volumesOf(world), samples);
}

void TerrainEditor::compose(const TerrainInstance& t, const std::vector<PlacedVolume>& volumes, const TerrainRect& samples) {
    const std::shared_ptr<TerrainMaterial> material = TerrainStore::instance().material(t.terrain.material);
    composeTerrain(*t.data, t.origin, volumes, samples, material.get());
}

void TerrainEditor::materialRulesChanged(uint64_t asset) {
    const bool masks = TerrainStore::instance().material(asset)->usesMasks();
    // a material that stopped reading masks still has them baked in: once more
    if (masks || maskMaterials_.count(asset)) pendingMaterials_.insert(asset);
    if (masks) maskMaterials_.insert(asset);
    else maskMaterials_.erase(asset);
}

void TerrainEditor::composePendingMaterials() {
    if (pendingMaterials_.empty()) return;
    // while a slider is dragged: at most ~4 times a second
    const auto clock = std::chrono::steady_clock::now();
    if (clock - lastMaterialCompose_ < std::chrono::milliseconds(250) && ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    lastMaterialCompose_ = clock;
    World& world = context_->editWorld();
    for (const TerrainTile& t : terrainTiles(world))
        if (pendingMaterials_.count(t.terrain.material)) recomposeAll(world, t.entity);
    pendingMaterials_.clear();
}

void TerrainEditor::recomposeAll(World& world, EntityId terrain) {
    if (const std::optional<TerrainInstance> t = editableTerrain(world, terrain))
        compose(*t, volumesOf(world), {0, 0, static_cast<int>(t->data->resolution()), static_cast<int>(t->data->resolution())});
}

void TerrainEditor::watchVolumes(const std::vector<TerrainTile>& terrains) {
    World& world = context_->editWorld();
    const std::vector<PlacedVolume> volumes = volumesOf(world);
    float groundMin = 0.0f, groundMax = 0.0f;
    for (size_t i = 0; i < terrains.size(); ++i) {
        const float lo = terrains[i].origin.y + terrains[i].info.minHeight, hi = terrains[i].origin.y + terrains[i].info.maxHeight;
        groundMin = i == 0 ? lo : std::min(groundMin, lo);
        groundMax = i == 0 ? hi : std::max(groundMax, hi);
    }
    std::unordered_map<EntityId, Watched> now;
    for (const PlacedVolume& v : volumes) {
        uint64_t h = hashBytes(&v.volume, sizeof(TerrainVolume));
        h = hashCombine(h, hashBytes(&v.position, sizeof(Vec3)));
        h = hashCombine(h, hashBytes(&v.yaw, sizeof(float)));
        h = hashCombine(h, hashBytes(v.path.points.data(), v.path.points.size() * sizeof(SplinePoint)));
        h = hashCombine(h, hashBytes(v.path.handles.data(), v.path.handles.size() * sizeof(SplineHandles)));
        h = hashCombine(h, static_cast<uint64_t>(v.path.kind) * 2 + v.path.closed);
        now[static_cast<EntityId>(v.id)] = {h, volumeBounds(v, groundMin, groundMax)};
    }
    if (watchPrimed_) {
        for (const auto& [e, w] : now) {
            auto it = watched_.find(e);
            if (it == watched_.end()) {
                pendingBounds_.push_back(w.bounds);
            } else if (it->second.hash != w.hash) {
                pendingBounds_.push_back(it->second.bounds);
                pendingBounds_.push_back(w.bounds);
            }
        }
        for (const auto& [e, w] : watched_)
            if (!now.count(e)) pendingBounds_.push_back(w.bounds);
        // a terrain that moved sits under other parts of the volumes: all of it again
        for (const TerrainTile& t : terrains) {
            auto it = terrainOrigins_.find(t.entity);
            if (it != terrainOrigins_.end() && distanceSq(it->second, t.origin) > 1e-8f && !volumes.empty()) recomposeAll(world, t.entity);
            // another material: its mask rules (or the old one's) are baked into the paint
            auto m = terrainMaterials_.find(t.entity);
            if (m != terrainMaterials_.end() && m->second != t.terrain.material) {
                TerrainStore& store = TerrainStore::instance();
                if (store.material(m->second)->usesMasks() || store.material(t.terrain.material)->usesMasks()) recomposeAll(world, t.entity);
            }
        }
    }
    watched_ = std::move(now);
    terrainOrigins_.clear();
    terrainMaterials_.clear();
    for (const TerrainTile& t : terrains) {
        terrainOrigins_[t.entity] = t.origin;
        terrainMaterials_[t.entity] = t.terrain.material;
    }
    watchPrimed_ = true;
    if (pendingBounds_.empty()) return;
    // while a volume is dragged: at most ~30 times a second
    const auto clock = std::chrono::steady_clock::now();
    if (clock - lastCompose_ < std::chrono::milliseconds(33) && ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    lastCompose_ = clock;
    VolumeBounds around = pendingBounds_.front();
    for (const VolumeBounds& b : pendingBounds_)
        around = {std::min(around.minX, b.minX), std::min(around.minZ, b.minZ), std::max(around.maxX, b.maxX), std::max(around.maxZ, b.maxZ)};
    for (const TerrainInstance& t : editableTerrains(world, around)) {
        TerrainRect rect;
        for (const VolumeBounds& b : pendingBounds_) rect.merge(samplesIn(*t.data, t.origin, b));
        if (!rect.empty()) compose(t, volumes, rect);
    }
    pendingBounds_.clear();
}

void TerrainEditor::update(float /*dt*/) {
    // what the palette's tools need (asked every frame: cheap flags)
    terrainExists_ = false;
    std::vector<TerrainTile> terrains;
    if (!context_->playSession()) {
        World& world = context_->editWorld();
        terrains = terrainTiles(world);
        terrainExists_ = !terrains.empty();
    }
    syncPalette();
    if (!context_->playSession()) {
        watchVolumes(terrains);
        composePendingMaterials();
    }
    // terrains the camera (in play mode too) has left, or a tool looked at, do not stay in memory
    if (const auto now = std::chrono::steady_clock::now(); now - lastRelease_ > std::chrono::seconds(2)) {
        lastRelease_ = now;
        TerrainStore::instance().releaseUnused(20.0);
        if (derived_ && derived_->done.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (const int made = derived_->done.get()) logInfo("{}", trf("terrain: collision and distance data made for {} terrains", made));
            derived_.reset();
        }
    }
}

// ============================================================================ brush strokes

void TerrainEditor::beginStroke() {
    endPreviews();
    stroking_ = true;
    hasLastDab_ = false;
    strokeSamples_.clear();
    strokeTexels_.clear();
    context_->holdUndoStep(true);
}

void TerrainEditor::endStroke() {
    if (!stroking_) return;
    stroking_ = false;
    bool changed = false;
    for (const auto& [asset, samples] : strokeSamples_) {
        std::shared_ptr<TerrainData> d = TerrainStore::instance().data(asset);
        const TerrainRect texels = strokeTexels_[asset];
        if (!d || (samples.empty() && texels.empty())) continue;
        recordChange(asset, *d, samples, texels);
        changed = true;
    }
    strokeSamples_.clear();
    strokeTexels_.clear();
    context_->holdUndoStep(false);
    if (changed) context_->markSceneChanged();
}

void TerrainEditor::dab(World& world, Vec3 point, float dt, bool invert) {
    Brush b = brush_;
    b.invert = invert;
    switch (mode_) {
        case TerrainMode::Sculpt: b.tool = sculptTool_; break;
        case TerrainMode::Paint: b.tool = brush_.tool == BrushTool::RestoreAuto ? BrushTool::RestoreAuto : BrushTool::Paint; break;
        case TerrainMode::Holes: b.tool = BrushTool::Holes; break;
        default: return;
    }
    b.layer = static_cast<uint32_t>(std::max(selectedLayer_, 0));
    if (randomRotation_) b.rotation = static_cast<float>(std::rand() % 360);
    if (b.mask == BrushMask::Texture) {
        b.customMask = &customMask_;
        b.customSize = static_cast<uint32_t>(std::lround(std::sqrt(static_cast<double>(customMask_.size()))));
    }
    const float reach = b.size * 0.75f;
    for (const TerrainInstance& t : editableTerrains(world, {point.x - reach, point.z - reach, point.x + reach, point.z + reach})) {
        TerrainData& d = *t.data;
        const float x = point.x - t.origin.x, z = point.z - t.origin.z;
        if (x < -reach || z < -reach || x > d.size() + reach || z > d.size() + reach) continue;
        const uint64_t asset = t.terrain.data;
        if (!strokeSamples_.count(asset)) {
            shadowOf(asset, d);  // the base as it was before this stroke
            strokeSamples_[asset] = {};
            strokeTexels_[asset] = {};
        }
        Brush local = b;
        local.targetHeight = brush_.targetHeight - t.origin.y;  // the brush keeps world heights
        if (local.filterHeight) {
            local.heightMin -= t.origin.y;
            local.heightMax -= t.origin.y;
        }
        const BrushResult r = applyBrush(d, local, x, z, dt);
        strokeSamples_[asset].merge(r.heights);
        strokeTexels_[asset].merge(r.paint);
        TerrainRect rect = r.heights;
        rect.merge(d.sampleRectOf(r.paint));
        if (!rect.empty()) compose(t, volumesOf(world), rect);
    }
}

// ============================================================================ undo

TerrainEditor::Shadow& TerrainEditor::shadowOf(uint64_t asset, const TerrainData& d) {
    Shadow& s = shadows_[asset];
    if (s.resolution != d.resolution() || s.paintResolution != d.paintResolution() || s.heights.size() != d.baseHeights().size()) {
        s.heights = d.baseHeights();
        s.generated = d.generatedHeights();
        s.holes = d.holes();
        s.masks = d.masks();
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p) {
            const uint8_t* src = d.paint(false, p);
            const size_t bytes = size_t{d.paintResolution()} * d.paintResolution() * 4;
            s.paint[p].assign(src, src + bytes);
        }
        s.resolution = d.resolution();
        s.paintResolution = d.paintResolution();
    }
    return s;
}

TerrainEditor::Region TerrainEditor::capture(const TerrainData& d, const TerrainRect& samples, const TerrainRect& texels) const {
    Region r;
    r.samples = samples;
    r.texels = texels;
    const size_t n = d.resolution(), pn = d.paintResolution();
    for (int z = samples.z0; z < samples.z1; ++z)
        for (int x = samples.x0; x < samples.x1; ++x) {
            const size_t i = static_cast<size_t>(z) * n + static_cast<size_t>(x);
            r.heights.push_back(d.baseHeights()[i]);
            r.generated.push_back(d.generatedHeights()[i]);
            r.holes.push_back(d.holes()[i]);
        }
    if (!texels.empty())
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p) {
            const uint8_t* src = d.paint(false, p);
            for (int z = texels.z0; z < texels.z1; ++z) {
                const uint8_t* row = src + (static_cast<size_t>(z) * pn + static_cast<size_t>(texels.x0)) * 4;
                r.paint[p].insert(r.paint[p].end(), row, row + static_cast<size_t>(texels.width()) * 4);
            }
        }
    return r;
}

TerrainEditor::Region TerrainEditor::captureShadow(const Shadow& s, const TerrainRect& samples, const TerrainRect& texels) const {
    Region r;
    r.samples = samples;
    r.texels = texels;
    const size_t n = s.resolution, pn = s.paintResolution;
    for (int z = samples.z0; z < samples.z1; ++z)
        for (int x = samples.x0; x < samples.x1; ++x) {
            const size_t i = static_cast<size_t>(z) * n + static_cast<size_t>(x);
            r.heights.push_back(s.heights[i]);
            r.generated.push_back(s.generated[i]);
            r.holes.push_back(s.holes[i]);
        }
    if (!texels.empty())
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p)
            for (int z = texels.z0; z < texels.z1; ++z) {
                const uint8_t* row = s.paint[p].data() + (static_cast<size_t>(z) * pn + static_cast<size_t>(texels.x0)) * 4;
                r.paint[p].insert(r.paint[p].end(), row, row + static_cast<size_t>(texels.width()) * 4);
            }
    return r;
}

void TerrainEditor::recordChange(uint64_t asset, TerrainData& d, const TerrainRect& samples, const TerrainRect& texels, bool masks) {
    Shadow& s = shadowOf(asset, d);
    Delta delta;
    delta.asset = asset;
    delta.from = captureShadow(s, samples, texels);
    delta.to = capture(d, samples, texels);
    if (masks) {
        delta.from.hasMasks = delta.to.hasMasks = true;
        delta.from.masks = std::move(s.masks);
        delta.to.masks = d.masks();
        s.masks = d.masks();
    }
    // the shadow follows
    const size_t n = d.resolution(), pn = d.paintResolution();
    for (int z = samples.z0; z < samples.z1; ++z)
        for (int x = samples.x0; x < samples.x1; ++x) {
            const size_t i = static_cast<size_t>(z) * n + static_cast<size_t>(x);
            s.heights[i] = d.baseHeights()[i];
            s.generated[i] = d.generatedHeights()[i];
            s.holes[i] = d.holes()[i];
        }
    if (!texels.empty())
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p)
            for (int z = texels.z0; z < texels.z1; ++z) {
                const size_t row = (static_cast<size_t>(z) * pn + static_cast<size_t>(texels.x0)) * 4;
                std::memcpy(&s.paint[p][row], d.paint(false, p) + row, static_cast<size_t>(texels.width()) * 4);
            }
    // what could be redone from here is gone
    uint64_t cur = revision_[asset];
    for (bool found = true; found;) {
        found = false;
        for (auto it = history_.begin(); it != history_.end(); ++it)
            if (it->asset == asset && it->before == cur) {
                cur = it->after;
                historyBytes_ -= it->bytes;
                history_.erase(it);
                found = true;
                break;
            }
    }
    delta.before = revision_[asset];
    delta.after = ++revisionCounter_;
    auto bytesOf = [](const Region& r) {
        size_t b = (r.heights.size() + r.generated.size()) * sizeof(float) + r.holes.size();
        for (const TerrainMask& m : r.masks) b += m.values.size();
        for (const auto& p : r.paint) b += p.size();
        return b;
    };
    delta.bytes = bytesOf(delta.from) + bytesOf(delta.to);
    revision_[asset] = delta.after;
    historyBytes_ += delta.bytes;
    history_.push_back(std::move(delta));
    constexpr size_t kBudget = size_t{768} << 20;
    while (historyBytes_ > kBudget && history_.size() > 1) {
        historyBytes_ -= history_.front().bytes;
        history_.erase(history_.begin());
    }
    registerUndo();
}

void TerrainEditor::changeHeights(World& world, EntityId entity, uint64_t asset, TerrainData& data, const std::function<bool(TerrainData&)>& change,
                                  bool masks) {
    endPreviews();
    shadowOf(asset, data);  // the data as it is before the change
    if (!change(data)) return;
    const int n = static_cast<int>(data.resolution());
    recordChange(asset, data, {0, 0, n, n}, {}, masks);
    recomposeAll(world, entity);
    context_->markSceneChanged();
}

void TerrainEditor::applyRegion(uint64_t asset, const Region& r) {
    std::shared_ptr<TerrainData> d = TerrainStore::instance().data(asset);
    if (!d || d->runtimeOnly()) return;
    Shadow& s = shadowOf(asset, *d);
    const size_t n = d->resolution(), pn = d->paintResolution();
    size_t k = 0;
    for (int z = r.samples.z0; z < r.samples.z1; ++z)
        for (int x = r.samples.x0; x < r.samples.x1; ++x, ++k) {
            const size_t i = static_cast<size_t>(z) * n + static_cast<size_t>(x);
            if (i >= d->baseHeights().size() || k >= r.heights.size()) continue;
            d->baseHeights()[i] = s.heights[i] = r.heights[k];
            if (k < r.generated.size()) d->generatedHeights()[i] = s.generated[i] = r.generated[k];
            d->holes()[i] = s.holes[i] = r.holes[k];
        }
    if (!r.texels.empty())
        for (uint32_t p = 0; p < TerrainData::kPlanes; ++p) {
            size_t offset = 0;
            for (int z = r.texels.z0; z < r.texels.z1; ++z) {
                const size_t row = (static_cast<size_t>(z) * pn + static_cast<size_t>(r.texels.x0)) * 4;
                const size_t bytes = static_cast<size_t>(r.texels.width()) * 4;
                if (offset + bytes > r.paint[p].size() || row + bytes > s.paint[p].size()) break;
                std::memcpy(d->paint(false, p) + row, r.paint[p].data() + offset, bytes);
                std::memcpy(&s.paint[p][row], r.paint[p].data() + offset, bytes);
                offset += bytes;
            }
        }
    if (r.hasMasks) {
        d->setMasks(r.masks);
        s.masks = d->masks();
    }
    d->setDirty(true);
    World& world = context_->editWorld();
    for (const TerrainTile& t : terrainTiles(world))
        if (t.terrain.data == asset) {
            TerrainRect rect = r.samples;
            rect.merge(d->sampleRectOf(r.texels));
            if (r.hasMasks) rect = {0, 0, static_cast<int>(d->resolution()), static_cast<int>(d->resolution())};
            compose({t.entity, t.origin, t.terrain, d}, volumesOf(world), rect);
        }
}

void TerrainEditor::registerUndo() {
    context_->addUndoParticipant(
        kTerrainPackageId,
        [this] {
            nlohmann::json state = nlohmann::json::object();
            nlohmann::json revisions = nlohmann::json::object();
            for (const auto& [asset, rev] : revision_)
                if (rev) revisions[AssetDatabase::idToString(asset)] = rev;
            state["r"] = std::move(revisions);
            nlohmann::json materials = nlohmann::json::object();
            for (uint64_t m : touchedMaterials_) materials[AssetDatabase::idToString(m)] = TerrainStore::instance().material(m)->toJson().dump();
            state["m"] = std::move(materials);
            return state;
        },
        [this](const nlohmann::json& state) { restoreUndo(state); });
}

void TerrainEditor::restoreUndo(const nlohmann::json& state) {
    if (!state.is_object()) return;
    if (stroking_) endStroke();
    endPreviews();
    restoring_ = true;
    // terrains: walk the revisions to the target (missing = as loaded)
    std::unordered_set<uint64_t> assets;
    for (const auto& [a, r] : revision_) assets.insert(a);
    const nlohmann::json revisions = state.value("r", nlohmann::json::object());
    for (auto it = revisions.begin(); it != revisions.end(); ++it) assets.insert(AssetDatabase::idFromString(it.key()));
    for (uint64_t asset : assets) {
        const std::string key = AssetDatabase::idToString(asset);
        const uint64_t target = revisions.contains(key) && revisions[key].is_number_unsigned() ? revisions[key].get<uint64_t>() : 0;
        uint64_t& cur = revision_[asset];
        for (int guard = 0; cur != target && guard < 100000; ++guard) {
            // back: the delta that led here; forward: the one that leaves from here towards the target
            const Delta* step = nullptr;
            const bool forward = target > cur;
            for (const Delta& d : history_)
                if (d.asset == asset && (forward ? d.before == cur : d.after == cur)) step = &d;
            if (!step) break;  // forgotten (over the memory budget)
            applyRegion(asset, forward ? step->to : step->from);
            cur = forward ? step->after : step->before;
        }
    }
    // materials: as they were
    const nlohmann::json materials = state.value("m", nlohmann::json::object());
    for (auto it = materials.begin(); it != materials.end(); ++it) {
        const uint64_t id = AssetDatabase::idFromString(it.key());
        auto m = TerrainStore::instance().material(id);
        if (!it.value().is_string() || m->toJson().dump() == it.value().get<std::string>()) continue;
        const nlohmann::json j = nlohmann::json::parse(it.value().get<std::string>(), nullptr, false);
        if (j.is_discarded()) continue;
        m->fromJson(j);
        TerrainStore::instance().materialChanged(id);
        materialRulesChanged(id);
    }
    restoring_ = false;
}

void TerrainEditor::touchMaterial(uint64_t asset) {
    if (!asset || touchedMaterials_.count(asset)) return;
    touchedMaterials_.insert(asset);
    registerUndo();  // the step before this change must know the material as it is now
}

void TerrainEditor::materialEdited(uint64_t asset) {
    if (!asset) return;
    TerrainStore::instance().materialChanged(asset);
    materialRulesChanged(asset);
    context_->markSceneChanged();
}

// ============================================================================ tools for AI assistants

void TerrainEditor::registerTools(ToolRegistry& tools) {
    auto requireEdit = [this] {
        if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
    };
    tools.add({
        .name = "terrain_create",
        .title = "Create a terrain",
        .description =
            "Creates a terrain entity: a square heightmap `size` meters wide (resolution samples per side: 257, 513, 1025, 2049 or 4097) "
            "whose corner (not center) is at `position`, with its data file and a material file (grass, dirt on slopes, rock on cliffs, snow "
            "above 140 m) under Assets/Terrains/. Collides (height field) and draws with level of detail automatically. Shape it with "
            "terrain_add_volume (plateaus, ramps, roads, rivers, hills, mountains...) or terrain_sculpt. Returns the entity id.",
        .input = ToolSchema()
                     .number("size", "Meters per side (default 1024)")
                     .integer("resolution", "Samples per side (default 1025)")
                     .vec3("position", "The corner (default: centered on the origin)")
                     .string("name", "Entity name (default Terrain)"),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            requireEdit();
            const float size = static_cast<float>(args.number("size", 1024.0));
            const auto res = static_cast<uint32_t>(args.integer("resolution", 1025));
            const Vec3 pos = args.vec3("position", Vec3{-size * 0.5f, 0.0f, -size * 0.5f});
            const std::string name = args.string("name", "Terrain");
            const EntityId e = createTerrain(name.c_str(), res, size, pos);
            if (!e) throw ToolError("The terrain could not be created (see the console).");
            return ToolResult::json({{"entity", e}});
        },
    });
    tools.add({
        .name = "terrain_create_world",
        .title = "Create an endless generated terrain",
        .description =
            "Creates an entity (Terrain + TerrainWorld) whose ground is generated around the players while the game runs, without an end: the "
            "server and every client make the same terrains from a terrain graph (.terraingraph) and a seed. Nothing is there in the edit scene; "
            "start play mode to see it. Sizes, height range and distances are fields of MultiEngine.TerrainWorld. Returns the entity id.",
        .input = ToolSchema()
                     .string("graph", "The graph file, relative to the project (default: the first one of the project)")
                     .integer("seed", "Another seed is another world (default 1)")
                     .string("name", "Entity name (default Terrain World)"),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            requireEdit();
            uint64_t source = 0;
            if (args.has("graph")) {
                const AssetInfo* info = context_->assets().findByPath(context_->assets().root() / pathFromUtf8(args.string("graph")));
                if (!info) throw ToolError("No file at " + args.string("graph"));
                source = info->id;
            }
            const std::string name = args.string("name", "Terrain World");
            const EntityId e = createTerrainWorld(name.c_str(), source, static_cast<uint32_t>(args.integer("seed", 1)));
            const Terrain* t = terrainComponent(context_->editWorld(), e);
            if (!t || !t->generatorAsset) throw ToolError("Entity " + std::to_string(e) + " was created without a source: the project has no terrain graph, or package me.terrain.graph is off.");
            return ToolResult::json({{"entity", e}, {"graph", context_->assets().displayName(t->generatorAsset)}});
        },
    });
    std::vector<std::string> shapes;
    for (uint32_t s = 0; s < static_cast<uint32_t>(TerrainShape::Count); ++s) shapes.push_back(terrainShapeName(static_cast<TerrainShape>(s)));
    tools.add({
        .name = "terrain_add_volume",
        .title = "Add a terrain volume",
        .description =
            "Adds a Terrain Volume: a non-destructive shape baked into every terrain under it. Plateau (flat top at position.y, embankments "
            "no steeper than `slope` degrees - walkable), Ramp (rises size.y over its length size.z, towards local +Z), Road / River Bed (along "
            "`points`, world offsets from position; flat band `width` meters, river bed size.y meters deep), Hill / Mountain / Crater / Ridge "
            "/ Valley (size.y high or deep over size.x by size.z meters), Terraces (steps of `step` meters), Noise, Smooth. Returns the entity.",
        .input = ToolSchema()
                     .choice("shape", "The shape", shapes, true)
                     .vec3("position", "Center (plateau: its height is the top's)", true)
                     .vec3("size", "[width x, height y, length z] in meters (default: the shape's)")
                     .number("yaw", "Rotation around Y in degrees")
                     .number("slope", "Steepest embankment in degrees")
                     .number("width", "Road / river: width of the flat band")
                     .integer("paintLayer", "Terrain material layer painted under it (-1: none)")
                     .property("points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}}},
                                          {"description", "Road / river: any number of points [x, y, z] relative to position; y is snapped to the ground when "
                                                          "snapToGround is true"}})
                     .boolean("snapToGround", "Road / river points: y on the terrain (default true)"),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            requireEdit();
            const std::string shapeName = args.string("shape");
            TerrainShape shape = TerrainShape::Count;
            for (uint32_t s = 0; s < static_cast<uint32_t>(TerrainShape::Count); ++s)
                if (shapeName == terrainShapeName(static_cast<TerrainShape>(s))) shape = static_cast<TerrainShape>(s);
            if (shape == TerrainShape::Count) throw ToolError("Unknown shape " + shapeName);
            const EntityId e = createVolume(shape, args.vec3("position"));
            World& world = context_->editWorld();
            TerrainVolume* v = volumeComponent(world, e);
            auto* t = const_cast<Transform*>(transformOf(world, e));
            if (!v || !t) throw ToolError("The volume could not be created.");
            t->position = args.vec3("position");
            t->rotation = quatFromYawPitchRoll(static_cast<float>(args.number("yaw", 0.0)) * 3.14159265f / 180.0f);
            if (args.has("size")) v->size = args.vec3("size");
            if (args.has("slope")) v->slope = static_cast<float>(args.number("slope"));
            if (args.has("width")) v->width = static_cast<float>(args.number("width"));
            if (args.has("paintLayer")) v->paintLayer = static_cast<int32_t>(args.integer("paintLayer"));
            const nlohmann::json& pts = args.get("points");
            if (const EntityId spline = splineOfRoad(world, e); spline != kInvalidEntity) {
                if (pts.is_array()) {
                    SplineShape shape;
                    const Quat back = conjugate(normalize(transformOf(world, e)->rotation));  // (offsets are not turned with the yaw)
                    for (const auto& p : pts) {
                        if (!p.is_array() || p.size() != 3) throw ToolError("points: each is [x, y, z].");
                        shape.points.push_back({rotate(back, Vec3{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()}), 0.0f});
                    }
                    setSplineShape(*context_, world, spline, shape);
                }
                if (args.boolean("snapToGround", true)) snapToGround(world, spline);
            }
            context_->markSceneChanged();
            return ToolResult::json({{"entity", e}});
        },
    });
    tools.add({
        .name = "terrain_sculpt",
        .title = "Sculpt or paint a terrain",
        .description =
            "Applies a terrain brush along a path of world points (each point one dab of `seconds` of brushing), like dragging the mouse in "
            "the scene view; one undo step. Tools: Raise, Lower, Smooth, Flatten / Set Height (to `height`, world y), Noise, Terrace, Erosion "
            "(hydraulic), Thermal Erosion, Paint Layer (`layer` index of the material), Restore Rules, Holes.",
        .input = ToolSchema()
                     .choice("tool", "Brush", {"Raise", "Lower", "Smooth", "Flatten", "Set Height", "Noise", "Terrace", "Erosion", "Thermal Erosion",
                                               "Paint Layer", "Restore Rules", "Holes"},
                             true)
                     .property("points", {{"type", "array"}, {"items", {{"type", "array"}, {"items", {{"type", "number"}}}}},
                                          {"description", "World points [x, y, z] (y does not matter)"}},
                               true)
                     .number("size", "Brush diameter in meters (default 24)")
                     .number("strength", "0..1 (default 0.5)")
                     .number("seconds", "Brushing time per point (default 0.25)")
                     .number("height", "Flatten / Set Height: world y")
                     .integer("layer", "Paint Layer: the layer index")
                     .boolean("invert", "Like holding Shift (lower instead of raise, ...)"),
        .handler = [this, requireEdit](const ToolArgs& args, ToolCall&) {
            requireEdit();
            const std::string toolName = args.string("tool");
            BrushTool tool = BrushTool::Count;
            for (uint32_t t = 0; t < static_cast<uint32_t>(BrushTool::Count); ++t)
                if (toolName == brushToolName(static_cast<BrushTool>(t))) tool = static_cast<BrushTool>(t);
            if (tool == BrushTool::Count) throw ToolError("Unknown tool " + toolName);
            const TerrainMode savedMode = mode_;
            const Brush savedBrush = brush_;
            const BrushTool savedSculpt = sculptTool_;
            const int savedLayer = selectedLayer_;
            mode_ = tool == BrushTool::Paint || tool == BrushTool::RestoreAuto ? TerrainMode::Paint : tool == BrushTool::Holes ? TerrainMode::Holes : TerrainMode::Sculpt;
            sculptTool_ = tool;
            brush_.tool = tool;
            brush_.size = static_cast<float>(args.number("size", 24.0));
            brush_.strength = static_cast<float>(args.number("strength", 0.5));
            brush_.targetHeight = static_cast<float>(args.number("height", 0.0));
            selectedLayer_ = static_cast<int>(args.integer("layer", 0));
            const float seconds = static_cast<float>(args.number("seconds", 0.25));
            const bool invert = args.boolean("invert", false);
            World& world = context_->editWorld();
            beginStroke();
            int dabs = 0;
            for (const auto& p : args.get("points")) {
                if (!p.is_array() || p.size() != 3) continue;
                const Vec3 point{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
                for (float left = seconds; left > 1e-4f; left -= 0.05f) dab(world, point, std::min(left, 0.05f), invert);
                ++dabs;
            }
            endStroke();
            mode_ = savedMode;
            brush_ = savedBrush;
            sculptTool_ = savedSculpt;
            selectedLayer_ = savedLayer;
            return ToolResult::json({{"dabs", dabs}});
        },
    });
    tools.add({
        .name = "terrain_sample",
        .title = "Terrain height and surface",
        .description = "The terrain at a world x / z of the edited scene: ground height (world y), normal, slope in degrees, the strongest "
                       "material layer (index and name), every layer's weight (rules and painting) and the painted weights alone, and whether "
                       "there is a hole. Use it to place things on the ground.",
        .input = ToolSchema().vec3("position", "World point (y does not matter)", true),
        .readOnly = true,
        .handler = [this](const ToolArgs& args, ToolCall&) {
            World& world = *context_->viewedWorld();
            const TerrainSample s = sampleTerrain(world, args.vec3("position"), true);
            if (!s.found) return ToolResult::json({{"found", false}});
            auto m = TerrainStore::instance().material(s.material);
            const std::string layer = s.layer < m->layers.size() ? m->layers[s.layer].name : std::string();
            World& w = *context_->viewedWorld();
            nlohmann::json weights = nlohmann::json::object(), painted = nlohmann::json::object();
            for (uint32_t i = 0; i < m->layers.size() && i < TerrainData::kMaxLayers; ++i)
                if (s.weights[i] > 0.005f) weights[m->layers[i].name] = std::round(s.weights[i] * 1000.0f) / 1000.0f;
            const Vec3 at = args.vec3("position");
            for (const TerrainInstance& t : terrainsNear(w, at, 0.0f))
                if (t.entity == s.entity) {
                    float p[TerrainData::kMaxLayers];
                    t.data->paintWeights(at.x - t.origin.x, at.z - t.origin.z, p);
                    for (uint32_t i = 0; i < m->layers.size() && i < TerrainData::kMaxLayers; ++i)
                        if (p[i] > 0.005f) painted[m->layers[i].name] = std::round(p[i] * 1000.0f) / 1000.0f;
                }
            return ToolResult::json({{"found", true},
                                     {"weights", weights},
                                     {"painted", painted},
                                     {"height", s.height},
                                     {"normal", {s.normal.x, s.normal.y, s.normal.z}},
                                     {"slope", s.slope},
                                     {"layer", s.layer},
                                     {"layerName", layer},
                                     {"hole", s.hole},
                                     {"entity", s.entity}});
        },
    });
    tools.add({
        .name = "terrain_view",
        .title = "Terrain debug view",
        .description = "What the scene view shows on terrains: Normal, Slope (green walkable < 35 degrees, orange < 50, red steeper), "
                       "Lod (levels of detail), Layers (the layers' tints), Wireframe.",
        .input = ToolSchema().choice("view", "The view", {"Normal", "Slope", "Lod", "Layers", "Wireframe"}, true),
        .readOnly = true,
        .handler = [](const ToolArgs& args, ToolCall&) {
            static const char* kNames[] = {"Normal", "Slope", "Lod", "Layers", "Wireframe"};
            const std::string v = args.string("view");
            for (int i = 0; i < 5; ++i)
                if (v == kNames[i]) TerrainStore::instance().setDebugView(static_cast<TerrainDebugView>(i));
            return ToolResult::text("ok");
        },
    });
    tools.add({
        .name = "terrain_save",
        .title = "Save terrains",
        .description = "Writes every changed terrain (data, collision) and terrain material to disk. Saving the scene does it too.",
        .input = ToolSchema(),
        .handler = [this](const ToolArgs&, ToolCall&) {
            std::string error;
            if (!saveAll(&error)) throw ToolError(error);
            return ToolResult::text("saved");
        },
    });
}

}  // namespace me::editor

namespace me::editor {
std::unique_ptr<EditorPackage> createTerrainEditor() { return std::make_unique<TerrainEditor>(); }
}  // namespace me::editor
