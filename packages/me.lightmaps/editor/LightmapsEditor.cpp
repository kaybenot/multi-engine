// The editor's part of me.lightmaps: the Lightmaps window (what is baked, how fine, day and night), the bake in the background,
// the inspector of the component, and the tools lightmaps_bake and lightmaps_status.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "../render/LightmapRendering.h"
#include "LightmapBaker.h"
#include "MeshUnwrap.h"
#ifdef ME_LIGHTMAPS_DENOISER
#include "OidnDenoiser.h"
#endif
#include "me/assets/AssetManager.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/LongWork.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/editor/Widgets.h"
#include "me/lightbaking/Denoise.h"
#include "me/lightmaps/LightmapComponents.h"
#include "me/netcode/NetComponents.h"
#include "me/maps/MapCells.h"
#include "me/maps/Maps.h"
#include "me/packages/Package.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace {

namespace fs = std::filesystem;
using lightmaps::LightmapBakeSettings;
constexpr const char* kWindowId = "Lightmaps";
constexpr const char* kExtension = ".lightmap";

nlohmann::json toJson(const LightmapBakeSettings& s) {
    return {{"texelsPerMeter", s.texelsPerMeter}, {"pageSize", s.pageSize},           {"samples", s.samples},
            {"bounces", s.bounces},               {"supersampling", s.supersampling}, {"directional", s.directional},
            {"shadowMasks", s.shadowMasks},       {"shadowSamples", s.shadowSamples}, {"occlusionOnly", s.occlusionOnly},
            {"occlusionDistance", s.occlusionDistance}, {"denoise", s.denoise},       {"maxBackfaces", s.maxBackfaces}};
}
// What is not there keeps its value. False: a value of another type.
bool fromJson(const nlohmann::json& j, LightmapBakeSettings& s) {
    if (!j.is_object()) return false;
    try {
        const auto count = [&](const char* name, uint32_t& v) {
            if (const auto it = j.find(name); it != j.end()) v = static_cast<uint32_t>(std::clamp(it->get<double>(), 1.0, 4e9));
        };
        s.texelsPerMeter = j.value("texelsPerMeter", s.texelsPerMeter);
        count("pageSize", s.pageSize);
        count("samples", s.samples);
        count("bounces", s.bounces);
        count("supersampling", s.supersampling);
        s.directional = j.value("directional", s.directional);
        s.shadowMasks = j.value("shadowMasks", s.shadowMasks);
        count("shadowSamples", s.shadowSamples);
        s.occlusionOnly = j.value("occlusionOnly", s.occlusionOnly);
        s.occlusionDistance = j.value("occlusionDistance", s.occlusionDistance);
        s.denoise = j.value("denoise", s.denoise);
        s.maxBackfaces = j.value("maxBackfaces", s.maxBackfaces);
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    s = s.usable();
    return true;
}

fs::path metaOf(const fs::path& file) { return fs::path(file) += ".meta"; }

class LightmapsEditor final : public EditorPackage {
public:
    ~LightmapsEditor() override { drop(); }
    void detach() override { drop(); }

    // ---------------------------------------------------------------- frame
    void update(float) override {
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextLook_) {
            nextLook_ = now + std::chrono::milliseconds(700);
            look();
        }
        if (wanted_) {
            wanted_ = false;
            std::string why;
            if (!start(&why)) summary_ = why;
        }
        if (bake_ && bake_->update()) finish();
        work_.running(bake_ != nullptr);
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::SceneOpened || event == EditorEvent::SceneSaved || event == EditorEvent::FilesChanged) nextLook_ = {};
        if (event == EditorEvent::SceneOpened) summary_.clear(), notes_.clear();
    }

    void windows(std::vector<WindowEntry>& out) const override { out.push_back({kWindowId, tr("Tools"), tr("Lightmaps"), nullptr, false}); }

    void drawWindows() override {
        bool& open = context_->windowOpen(kWindowId);
        if (!open) return;
        ImGui::SetNextWindowSize(ImVec2(460, 620), ImGuiCond_FirstUseEver);
        if (ImGui::Begin((std::string(tr("Lightmaps")) + "###" + kWindowId).c_str(), &open)) {
            context_->undo().bindNone();  // how to bake, not the scene: kept with every bake
            drawWindow();
        }
        ImGui::End();
    }

    // ---------------------------------------------------------------- inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* /*data*/, FieldWidget& out) override {
        if (c.name != kLightmapsName) return false;
        if (f.name == "data") {
            out.tooltip = TR_NOOP("The bake that is shown (.lightmap). The Lightmaps window makes them.");
        } else if (f.name == "next") {
            out.tooltip = TR_NOOP("Another bake of the same place that the light goes over into: night, the power switched off. Its pages must have the same size.");
        } else if (f.name == "blend") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f, out.max = 1.0f;
            out.tooltip = TR_NOOP("0: all of Data, 1: all of Next. The game moves it from one to the other.");
        } else if (f.name == "strength") {
            out.min = 0.0f, out.max = 1e6f;
            out.tooltip = TR_NOOP("Times the baked light.");
        } else if (f.name == "memoryMB") {
            out.label = tr("Memory (MB)");
            out.min = 0.0f, out.max = 1e6f;
            out.tooltip = TR_NOOP("Graphics memory for pages. The ones nearest to the camera are loaded, farther ones are shown from their small versions.");
        } else if (f.name == "fade") {
            out.min = 0.0f, out.max = 1000.0f;
            out.tooltip = TR_NOOP("Seconds a page that has just loaded takes to replace its small version.");
        }
        return true;
    }
    bool drawComponentExtras(World&, EntityId, const ComponentDesc& c) override {
        if (c.name == kLightmapsName && ui::button(tr("Open Lightmaps"))) {
            context_->windowOpen(kWindowId) = true;
            context_->focusWindow(kWindowId);
        }
        return false;
    }

    void registerTools(ToolRegistry& tools) override;

private:
    struct Set {
        std::string name;
        fs::path file;
        AssetId id = 0;
        uint64_t bytes = 0;
    };

    void drop() {
        for (ToolReply& r : waiting_) r.finish(ToolResult::error("The bake was cancelled."));
        waiting_.clear();
        bake_.reset();
        tracer_.reset();
        if (broughtDenoiser_) lightbaking::setDenoiser({});
        broughtDenoiser_ = false;
    }

    // ---------------------------------------------------------------- where bakes are
    void look() {
        folder_.clear();
        map_.clear();
        problem_.clear();
        otherScenes_ = 0;
        const fs::path scene = context_->sceneFile();
        if (scene.empty()) {
            problem_ = tr("Save the scene first: its light is kept next to its map (or scene) file.");
            sets_.clear();
            return;
        }
        MapRegistry maps;
        maps.load(context_->projectSettings(), context_->assets(), context_->project().startupScene);
        const fs::path normal = scene.lexically_normal(), root = context_->project().root;
        const auto same = [&](const std::string& path) { return !path.empty() && (root / pathFromUtf8(path)).lexically_normal() == normal; };
        for (const MapDefinition& m : maps.maps()) {
            if (!same(m.cells) && std::none_of(m.scenes.begin(), m.scenes.end(), same)) continue;
            folder_ = lightbaking::lightFolder(m, context_->assets());
            map_ = m.name;
            otherScenes_ = m.scenes.size() - static_cast<size_t>(std::count_if(m.scenes.begin(), m.scenes.end(), same));
            break;
        }
        if (folder_.empty()) folder_ = lightbaking::lightFolderOf(scene);
        folder_ /= "lightmaps";
        std::vector<Set> sets;
        std::error_code ec;
        for (auto it = fs::directory_iterator(folder_, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            if (it->path().extension() != kExtension) continue;
            Set s;
            s.name = pathToUtf8(it->path().stem());
            s.file = it->path();
            const AssetInfo* info = context_->assets().findByPath(it->path());
            s.id = info ? info->id : 0;
            std::error_code ignored;
            s.bytes = fs::file_size(it->path(), ignored);
            sets.push_back(std::move(s));
        }
        std::sort(sets.begin(), sets.end(), [](const Set& a, const Set& b) { return a.name < b.name; });
        sets_ = std::move(sets);
        if (folder_ != shownFolder_) {  // another map: how it was baked last
            shownFolder_ = folder_;
            if (!sets_.empty()) choose(sets_.front());
        }
    }
    void choose(const Set& set) {
        settings_.name = set.name;
        nlohmann::json meta;
        if (scene::readJson(metaOf(set.file), meta) && meta.is_object() && meta.contains("bake")) fromJson(meta["bake"], settings_);
    }

    // ---------------------------------------------------------------- the bake
    bool start(std::string* why) {
        const auto fail = [&](std::string text) {
            if (why) *why = std::move(text);
            return false;
        };
        if (bake_) return fail(tr("A bake is running already."));
        if (context_->playSession()) return fail(tr("Stop play mode first."));
        look();
        if (folder_.empty()) return fail(problem_);
        if (settings_.name.empty() || settings_.name.find_first_of("/\\:*?\"<>|") != std::string::npos || settings_.name.front() == '.')
            return fail(tr("The bake needs a name that can be a file's."));
        std::string error;
        render::SceneRenderer& renderer = context_->renderer();
        if (!tracer_) tracer_ = raytracing::PathTracer::create(renderer.device(), renderer.shaderDirectory(), raytracing::PathTracer::Choice::Auto, &error);
        if (!tracer_) return fail(error);

#ifdef ME_LIGHTMAPS_DENOISER
        if (settings_.denoise && !lightbaking::hasDenoiser()) {  // (package me.lightbaking is switched off in this project)
            lightbaking::setDenoiser(lightbaking::oidnDenoiser(native::executableDirectory() / "oidn" / "lib"));
            broughtDenoiser_ = true;
        }
#endif

        notes_.clear();
        const uint32_t unwrapped = unwrapModels();
        if (unwrapped) notes_.push_back(trf("Models that got lightmap UVs: {}.", unwrapped));
        World& world = context_->editWorld();
        lightbaking::BakeSceneSettings scene;
        scene.origin = middle(world);
        render::SceneRenderer::SkyLight sky;
        const bool skyLit = litBySky(world, scene.origin);
        if (skyLit && renderer.readSkyLight(sky)) scene.sky = raytracing::RaySky{sky.up, sky.horizon, sky.down};
        else if (skyLit) notes_.push_back(tr("The sky has not been drawn yet, so the Ambient Light was baked: look at the Scene view, then bake again."));
        lightbaking::BakeScene seen;
        if (!lightbaking::collectBakeScene(world, scene, seen, &error)) return fail(error);
        if (scene.sky)  // the air takes some of the sun away
            for (size_t i = 0; i < seen.desc.lights.size(); ++i)
                if (seen.desc.lights[i].type == raytracing::RayLight::Type::Directional) {
                    Vec3& c = seen.desc.lights[i].color;
                    c = {c.x * sky.sun.x, c.y * sky.sun.y, c.z * sky.sun.z};
                    break;  // (the main one)
                }
        lightmaps::BakeMeshes meshes;
        for (const uint64_t id : seen.meshes) {
            if (!id || meshes.count(id)) continue;
            if (MeshData builtin; builtinMesh(id, builtin)) meshes[id] = std::make_shared<const MeshData>(std::move(builtin));
            else meshes[id] = AssetManager::instance().get<MeshData>(id);
        }
        if (otherScenes_) notes_.push_back(trf("Only this scene was baked, not the {} other scenes of its map.", otherScenes_));
        if (context_->sceneRegion()) notes_.push_back(tr("Only the cells of the map that are open were baked."));
        bakedFile_ = folder_ / pathFromUtf8(settings_.name + kExtension);
        bakedSettings_ = settings_ = settings_.usable();
        bake_ = lightmaps::LightmapBake::start(*tracer_, std::move(seen), std::move(meshes), settings_, bakedFile_);
        summary_.clear();
        logInfo("lightmaps: baking {}", pathToUtf8(bakedFile_.lexically_relative(context_->project().root)));
        return true;
    }

    // Models that will have a lightmap need places in it: their importer makes them.
    uint32_t unwrapModels() {
        World& world = context_->editWorld();
        const ComponentId model = world.registry().idOf(kModelName);
        std::vector<uint64_t> asked;
        uint32_t count = 0;
        if (model == kInvalidComponent) return 0;
        for (const EntityId e : world.entitiesWith(model)) {
            const uint64_t mesh = static_cast<const Model*>(world.get(model, e))->mesh;
            if (!mesh || builtinMeshName(mesh) || std::find(asked.begin(), asked.end(), mesh) != asked.end() || !render::lightBakingOf(world, e).lightmap) continue;
            asked.push_back(mesh);
            const AssetInfo* info = context_->assets().find(mesh);
            if (!info || info->type != AssetType::Model) continue;
            const std::shared_ptr<const MeshData> data = AssetManager::instance().get<MeshData>(mesh);
            if (data && !data->skinned() && !data->hasLightUvs() && enableLightUvs(info->path)) ++count;
        }
        if (count) context_->refreshAssets();
        return count;
    }

    static WorldPosition middle(const World& world) {
        const ComponentId marker = world.registry().idOf(kStaticName);
        double x = 0, y = 0, z = 0, n = 0;
        if (marker != kInvalidComponent)
            for (const EntityId e : world.entitiesWith(marker))
                if (const auto* t = world.get<Transform>(e)) x += t->position.exactX(), y += t->position.exactY(), z += t->position.exactZ(), n += 1;
        return n > 0 ? WorldPosition::at(std::round(x / n), std::round(y / n), std::round(z / n)) : WorldPosition{};
    }

    // Whether the surroundings' light is a sky's (Volume > Visual Environment) where the bake is.
    bool litBySky(const World& world, const WorldPosition& at) {
        EnvironmentSettings env;
        render::collectEnvironment(world, kInvalidEntity, at, context_->projectSettings().get<RenderingSettings>().defaultVolumeProfile, env);
        return env.sky.type != static_cast<int32_t>(SkyType::None) && env.sky.ambientFromSky;
    }

    void finish() {
        const lightmaps::LightmapBake::Report report = bake_->report();
        const std::string error = bake_->error();
        bake_.reset();
        notes_.insert(notes_.end(), report.notes.begin(), report.notes.end());
        ToolResult result;
        if (!error.empty()) {
            summary_ = trf("Not baked: {}", error);
            logError("lightmaps: {}", summary_);
            result = ToolResult::error(summary_);
        } else {
            summary_ = trf("Baked in {:.1f} s. Objects: {}, pages: {}, {:.1f} MB.", report.seconds, report.objects, report.pages, static_cast<double>(report.fileBytes) / 1048576.0);
            logInfo("lightmaps: {}", summary_);
            const AssetId id = context_->assets().ensure(bakedFile_);
            nlohmann::json meta;
            if (scene::readJson(metaOf(bakedFile_), meta) && meta.is_object()) {
                meta["bake"] = toJson(bakedSettings_);
                scene::writeJson(metaOf(bakedFile_), meta);
            }
            render::reloadLightmaps();
            context_->refreshAssets();
            const bool shown = show(id);
            look();
            nlohmann::json j = status();
            j["seconds"] = report.seconds;
            j["gpuSeconds"] = report.gpuSeconds;
            j["objects"] = report.objects;
            j["pages"] = report.pages;
            j["texels"] = report.texels;
            j["lightsWithShadowMask"] = report.masked;
            j["asset"] = AssetDatabase::idToString(id);
            j["shownByTheScene"] = shown;
            result = ToolResult::json(j);
        }
        for (const std::string& n : report.notes) logWarn("lightmaps: {}", n);
        for (ToolReply& r : waiting_) r.finish(result);
        waiting_.clear();
    }

    // ---------------------------------------------------------------- the scene's component
    Lightmaps* component(EntityId* entity = nullptr) {
        World& world = context_->editWorld();
        const ComponentId id = world.registry().idOf(kLightmapsName);
        if (id == kInvalidComponent || world.entitiesWith(id).empty()) return nullptr;
        const EntityId e = world.entitiesWith(id).front();
        if (entity) *entity = e;
        return static_cast<Lightmaps*>(world.get(id, e));
    }
    // A bake no scene shows would look like none: the first one gets the component. False: the scene shows another one already.
    bool show(AssetId id, bool replace = false) {
        World& world = context_->editWorld();
        Lightmaps* l = component();
        if (l && (l->data == id || l->next == id)) return true;
        if (l && l->data && context_->assets().find(l->data) && !replace) return false;
        if (!l) {
            const EntityId e = world.create();
            world.add<Transform>(e);
            std::snprintf(world.add<Name>(e)->text, sizeof(Name::text), "%s", "Lightmaps");
            l = world.add<Lightmaps>(e);
        }
        l->data = id;
        context_->markSceneChanged();
        return true;
    }

    nlohmann::json status() {
        nlohmann::json sets = nlohmann::json::array();
        const Lightmaps* l = component();
        for (const Set& s : sets_)
            sets.push_back({{"name", s.name},
                            {"asset", AssetDatabase::idToString(s.id)},
                            {"bytes", s.bytes},
                            {"shown", l && l->data == s.id ? "data" : l && l->next == s.id ? "next" : "no"}});
        const render::LightmapStats stats = render::lightmapStats(context_->renderer());
        return {{"map", map_},
                {"folder", folder_.empty() ? std::string() : pathToUtf8(folder_.lexically_relative(context_->project().root))},
                {"baking", bake_ != nullptr},
                {"progress", bake_ ? bake_->progress() : 0.0f},
                {"bakes", sets},
                {"settings", toJson(settings_)},
                {"drawn", {{"objects", stats.objects}, {"pages", stats.pages}, {"loadedPages", stats.loadedPages}, {"gpuBytes", stats.gpuBytes}}},
                {"notes", notes_}};
    }

    // ---------------------------------------------------------------- window
    static void hint(const char* text) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
    }
    static void number(const char* label, uint32_t& value, const char* text, uint32_t least = 1) {
        int v = static_cast<int>(std::min<uint32_t>(value, INT32_MAX));
        if (ImGui::DragInt(label, &v, std::max(static_cast<float>(v) * 0.01f, 0.05f), static_cast<int>(least), INT32_MAX)) value = static_cast<uint32_t>(std::max(v, static_cast<int>(least)));
        hint(text);
    }

    void drawWindow() {
        if (!problem_.empty()) {
            ImGui::TextWrapped("%s", problem_.c_str());
            return;
        }
        ImGui::TextDisabled("%s", map_.empty() ? tr("Scene (no map)") : trf("Map {}", map_).c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", pathToUtf8(folder_.lexically_relative(context_->project().root)).c_str());

        char name[128];
        std::snprintf(name, sizeof name, "%s", settings_.name.c_str());
        ImGui::BeginDisabled(bake_ != nullptr);
        if (ImGui::InputText(tr("Name"), name, sizeof name)) settings_.name = name;
        hint(tr("One bake per light the place can have: Day, Night, Power off. A name that is there already is baked again."));

        ImGui::SeparatorText(tr("What is baked"));
        int what = settings_.occlusionOnly ? 1 : 0;
        const char* kinds[] = {tr("Light"), tr("Occlusion only")};
        if (ImGui::Combo(tr("Contents"), &what, kinds, 2)) settings_.occlusionOnly = what == 1;
        hint(tr("Light: all of the Baked lights, what surfaces reflect of the Mixed ones, the sky and glowing materials.\nOcclusion only: how open every place is to the sky, for scenes whose light changes all the time. The sky stays live."));
        if (settings_.occlusionOnly) {
            ImGui::DragFloat(tr("Distance (m)"), &settings_.occlusionDistance, 0.1f, 0.01f, 1e6f, "%.2f");
            hint(tr("What is farther away does not cover the sky."));
        } else {
            ImGui::Checkbox(tr("Directional"), &settings_.directional);
            hint(tr("Also where the light comes from: normal maps stay visible in it. Twice the memory of plain light."));
            ImGui::Checkbox(tr("Shadow masks"), &settings_.shadowMasks);
            hint(tr("The shadows of Mixed lights: the sun's beyond the shadow distance, those of lamps without a shadow map. Up to four lights may reach the same place."));
        }

        ImGui::SeparatorText(tr("Quality"));
        ImGui::DragFloat(tr("Texels per meter"), &settings_.texelsPerMeter, 0.05f, 0.001f, 10000.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        hint(tr("How fine the light is. Twice as many: four times the time and memory. An entity's Light Baking component makes it finer or coarser."));
        number(tr("Samples"), settings_.samples, tr("Paths of light per texel. More: less noise for the denoiser to take out, and more time."));
        number(tr("Bounces"), settings_.bounces, tr("Surfaces light visits at most. Bright closed rooms need more, open places hardly notice."));
        if (settings_.shadowMasks && !settings_.occlusionOnly) number(tr("Shadow samples"), settings_.shadowSamples, tr("Rays per texel and light for the shadow masks."));
        ImGui::Checkbox(tr("Denoise"), &settings_.denoise);
        if (ImGui::TreeNode(tr("Advanced"))) {
            number(tr("Points per texel"), settings_.supersampling, tr("Places looked at in every texel, in each direction: smoother edges of shadows. The samples are shared among them."));
            const char* sizes[] = {"256", "512", "1024", "2048", "4096", "8192"};
            int size = 0;
            while (size < 5 && (256u << size) < settings_.pageSize) ++size;
            if (ImGui::Combo(tr("Page size"), &size, sizes, 6)) settings_.pageSize = 256u << size;
            hint(tr("Pages are loaded around the camera one by one: small ones follow it more closely, an object must fit into one. Bakes that go over into each other need the same."));
            ImGui::DragFloat(tr("Backfaces"), &settings_.maxBackfaces, 0.005f, 0.01f, 1.0f, "%.2f");
            hint(tr("Texels that see more of the insides of objects than this are covered: they take the light next to them, so that no dark edge shows where objects meet."));
            ImGui::DragFloat(tr("GPU time per frame (ms)"), &settings_.portionMs, 0.1f, 0.5f, 1000.0f, "%.1f");
            hint(tr("More: the bake is done sooner, the editor moves less smoothly meanwhile."));
            ImGui::TreePop();
        }
        ImGui::EndDisabled();

        ImGui::Spacing();
        if (bake_) {
            ImGui::ProgressBar(bake_->progress(), ImVec2(-90.0f, 0));
            ImGui::SameLine();
            if (ui::button(tr("Cancel"))) {
                for (ToolReply& r : waiting_) r.finish(ToolResult::error("The bake was cancelled."));
                waiting_.clear();
                bake_.reset();
                summary_ = tr("Cancelled: the old bake stays.");
            }
        } else {
            const bool again = std::any_of(sets_.begin(), sets_.end(), [&](const Set& s) { return s.name == settings_.name; });
            ImGui::BeginDisabled(context_->playSession() != nullptr);
            if (ui::button(again ? tr("Bake Again") : tr("Bake"), ui::Icon::None, nullptr, false, 140)) wanted_ = true;  // (in update(): models may be imported)
            ImGui::EndDisabled();
        }
        if (!summary_.empty()) ImGui::TextWrapped("%s", summary_.c_str());
        for (const std::string& n : notes_) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Warn));
            ImGui::TextWrapped("%s", n.c_str());
            ImGui::PopStyleColor();
        }

        ImGui::SeparatorText(tr("Bakes"));
        Lightmaps* l = component();
        if (sets_.empty()) ImGui::TextDisabled("%s", tr("Nothing is baked yet. Mark what never moves as Static, and set the lights to Baked or Mixed."));
        else if (ImGui::BeginTable("##bakes", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
            for (const Set& s : sets_) {
                ImGui::PushID(s.name.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(s.name.c_str(), s.name == settings_.name)) choose(s);
                hint(tr("Shows how it was baked, to do it again."));
                ImGui::TableNextColumn();
                ImGui::Text("%.1f MB", static_cast<double>(s.bytes) / 1048576.0);
                ImGui::TableNextColumn();
                const bool first = l && l->data == s.id;
                ImGui::BeginDisabled(first || !s.id || context_->playSession() != nullptr);
                if (ui::smallButton(first ? tr("Shown") : tr("Show"))) show(s.id, true);
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        const render::LightmapStats stats = render::lightmapStats(context_->renderer());
        if (stats.pages)
            ImGui::TextDisabled("%s", trf("{} objects drawn with them, {} of {} pages loaded, {:.1f} MB", stats.objects, stats.loadedPages, stats.pages,
                                          static_cast<double>(stats.gpuBytes) / 1048576.0).c_str());
    }

    fs::path folder_, shownFolder_, bakedFile_;
    std::string map_, problem_, summary_;
    size_t otherScenes_ = 0;
    std::vector<Set> sets_;
    std::vector<std::string> notes_;
    LightmapBakeSettings settings_, bakedSettings_;
    std::unique_ptr<raytracing::PathTracer> tracer_;
    std::unique_ptr<lightmaps::LightmapBake> bake_;
    LongWork work_{"Baking lightmaps"};
    bool broughtDenoiser_ = false;
    std::vector<ToolReply> waiting_;  // MCP calls waiting for the bake
    bool wanted_ = false;
    std::chrono::steady_clock::time_point nextLook_{};
};

void LightmapsEditor::registerTools(ToolRegistry& tools) {
    tools.add({
        .name = "lightmaps_bake",
        .title = "Bake lightmaps",
        .description = "Bakes the light of the edited scene into lightmaps (package me.lightmaps) and waits until it is done. Entities with a "
                       "Model and the Static marker get one; lights count by their mode (Baked: all of it, Mixed: only what surfaces "
                       "reflect and the shadow mask, Live: nothing), as do the sky and glowing materials. The first bake of a scene adds the "
                       "Lightmaps component that shows it. Several bakes with different names (Day, Night) can be mixed while the game "
                       "runs (Lightmaps.next, blend). Returns pages, texels, seconds and notes about what could not be used. "
                       "Settings that are left out keep the values of the last bake with that name.",
        .input = ToolSchema()
                     .string("name", "Name of the bake (default: the last one, at first \"Day\")")
                     .number("texelsPerMeter", "How fine the light is (default 10); twice as much takes four times as long")
                     .integer("samples", "Paths per texel (default 256; 32 for a quick look)")
                     .integer("bounces", "Surfaces light visits at most (default 8)")
                     .integer("pageSize", "Texels a page is wide: a power of two (default 1024)")
                     .boolean("directional", "Normal maps stay visible in the light (default true)")
                     .boolean("shadowMasks", "Shadows of Mixed lights beyond the shadow distance (default true)")
                     .boolean("occlusionOnly", "No light, only how open every place is to the sky (default false)")
                     .number("occlusionDistance", "Meters: what covers the sky for occlusionOnly (default 10)")
                     .boolean("denoise", "Take the noise out (default true)"),
        .timeoutSeconds = 3600,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                if (bake_) throw ToolError("A bake is running already (lightmaps_status shows its progress).");
                look();
                if (args.has("name")) {
                    settings_.name = args.string("name");
                    for (const Set& s : sets_)
                        if (s.name == settings_.name) choose(s);
                }
                nlohmann::json given = args.all();
                given.erase("name");
                if (!fromJson(given, settings_)) throw ToolError("A setting has a value of the wrong type.");
                std::string why;
                if (!start(&why)) throw ToolError(why);
                waiting_.push_back(call.defer());
                return ToolResult::text("");
            },
    });
    tools.add({
        .name = "lightmaps_status",
        .title = "Lightmaps status",
        .description = "The baked light of the edited scene's map: its bakes with their sizes and which of them the scene shows, a running bake's "
                       "progress (0-1), the settings of the next one, and what the renderer has of them (objects drawn with a lightmap, pages "
                       "loaded, graphics memory).",
        .input = ToolSchema(),
        .readOnly = true,
        .handler = [this](const ToolArgs&, ToolCall&) {
            look();
            return ToolResult::json(status());
        },
    });
}

}  // namespace

std::unique_ptr<EditorPackage> createLightmapsEditor() { return std::make_unique<LightmapsEditor>(); }

}  // namespace me::editor
