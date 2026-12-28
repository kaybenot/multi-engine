// The editor's part of me.lightprobes: the inspector of a Light Probe Volume with its bake (in the background), the probes in the
// scene view, menu entries, and the tools lightprobes_bake and lightprobes_status.
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/LongWork.h"
#include "me/editor/Platform.h"
#include "me/lightbaking/BakeScene.h"
#include "me/lightprobes/LightProbeComponents.h"
#include "me/lightprobes/ProbeBake.h"
#include "me/lightprobes/ProbeFile.h"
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
using lightprobes::BakedProbes;
using lightprobes::ProbeBake;
using render::ProbeGrid;
using render::ProbeTile;
constexpr const char* kPackageId = "me.lightprobes";
constexpr const char* kExtension = ".lightprobes";

/// How a volume is baked: kept in the .meta of its file, so that the next bake is like the last one.
struct BakeQuality {
    int samples = 4096, bounces = 8;
    float noise = 5.0f;  // percent
    int mostTimes = 16;
    float tolerance = 5.0f;                // percent the light between probes may be off by
    int sunDirections = 16, daySamples = 512;  // for volumes that follow the day
    float portionMs = 8.0f;
};

std::string nameOf(const World& world, EntityId e) {
    const Name* name = world.get<Name>(e);
    return name && name->text[0] ? std::string(name->text) : trf("Entity {}", e);
}

class LightProbesEditor final : public EditorPackage {
public:
    ~LightProbesEditor() override { drop("The editor closed the project."); }
    void detach() override { drop("The editor closed the project."); }

    // ---------------------------------------------------------------- frame
    void update(float) override {
        if (building_.valid() && building_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) startTracing();
        if (bake_ && bake_->update()) finish();
        if (!busy() && !queue_.empty()) {
            const EntityId next = queue_.front();
            queue_.pop_front();
            std::string why;
            if (!start(next, &why)) ended(next, false, why);
        }
        work_.running(busy() || !queue_.empty());
    }
    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::SceneOpened) {
            drop("Another scene was opened.");
            reports_.clear();
        }
    }
    std::string statusText() const override { return busy() ? trf("Light probes {} %", static_cast<int>(progress() * 100.0f)) : std::string(); }

    // ---------------------------------------------------------------- menus
    void drawMenu(Menu menu) override {
        if (menu == Menu::Gizmos) {
            bool on = showProbes();
            if (ImGui::MenuItem(tr("Show light probes"), nullptr, &on)) setPref("showProbes", on);
            return;
        }
        if (menu != Menu::Entity || !ImGui::BeginMenu(tr("Light Probes"), context_->playSession() == nullptr)) return;
        const auto item = [&](const char* label, const char* tooltip) {
            const bool clicked = ImGui::MenuItem(label);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
            return clicked;
        };
        if (item(tr("Light Probe Volume"), tr("A box of probes: they hold the baked light for everything that moves in it.")))
            if (const EntityId e = context_->createEntity("Light Probe Volume"); e != kInvalidEntity) {
                context_->editWorld().add<LightProbeVolume>(e);
                context_->markSceneChanged();
            }
        if (item(tr("Light Probe"), tr("A probe placed by hand, for volumes that have probes only near such points.")))
            if (const EntityId e = context_->createEntity("Light Probe"); e != kInvalidEntity) {
                context_->editWorld().add<LightProbe>(e);
                context_->markSceneChanged();
            }
        if (item(tr("Light Probe Field"), tr("Probes around the cameras, worked out while the game runs: for generated worlds.")))
            if (const EntityId e = context_->createEntity("Light Probe Field"); e != kInvalidEntity) {
                context_->editWorld().add<LightProbeField>(e);
                context_->markSceneChanged();
            }
        ImGui::Separator();
        ImGui::BeginDisabled(busy() || volumes().empty());
        if (item(tr("Bake All Volumes"), tr("Bakes every Light Probe Volume of the scene, one after another."))) enqueue(volumes());
        ImGui::EndDisabled();
        ImGui::EndMenu();
    }

    // ---------------------------------------------------------------- inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t*, FieldWidget& out) override {
        const std::string& n = f.name;
        const auto tip = [&](const char* text, float min = 0.0f, float max = 0.0f) {
            out.tooltip = text;
            out.min = min;
            out.max = max;
            return true;
        };
        if (c.name == kLightProbeName && n == "range") return tip(TR_NOOP("Meters around it in which the volume's probes are baked. The 8 nearest ones always are."), 0.0f, FLT_MAX);
        if (c.name == kLightProbeFieldName) {
            if (n == "spacing") return tip(TR_NOOP("Meters between probes. Half of it: eight times the work."), 0.1f, FLT_MAX);
            if (n == "range") return tip(TR_NOOP("Meters around a camera, on the ground, that get probes. Beyond, the light of the sky takes over."), 1.0f, FLT_MAX);
            if (n == "height") return tip(TR_NOOP("Meters above and below a camera that get probes."), 1.0f, FLT_MAX);
            if (n == "reach") return tip(TR_NOOP("Meters around a change of the world in which probes are worked out again."), 0.0f, FLT_MAX);
            if (n == "quality") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Auto"), TR_NOOP("Full"), TR_NOOP("Sky only")};
                return tip(TR_NOOP("Full: the sky, the sun and lamps, with what surfaces reflect of them. Sky only: how much of the sky every place sees, with few rays. Auto: Full on cards that trace rays in hardware."));
            }
            if (n == "samples") return tip(TR_NOOP("Rays per probe for each kind of light. More: less noise, more time until the light is there."), 1.0f, FLT_MAX);
            if (n == "bounces") return tip(TR_NOOP("Surfaces light visits at most."), 1.0f, FLT_MAX);
            if (n == "suns") return tip(TR_NOOP("Places of the sun every probe keeps once the sun moves. 0: a moving sun is not reflected."));
            if (n == "gpuTime") return out.label = tr("GPU (ms)"), tip(TR_NOOP("Of a frame, about, while there is something to work out."), 0.05f, FLT_MAX);
            if (n == "intensity") return tip(TR_NOOP("Times the light."), 0.0f, FLT_MAX);
            if (n == "priority") return tip(TR_NOOP("Where volumes overlap the higher one counts. -1: volumes baked in the editor count first."));
            return false;
        }
        if (c.name != kLightProbeVolumeName) return false;
        if (n == "data") return out.label = tr("Baked Light"), out.assetTypes = 1u << static_cast<uint32_t>(AssetType::LightProbes), tip(TR_NOOP("The light it shows (.lightprobes). It moves and turns with the entity: every copy of a prefab uses the same file."));
        if (n == "size") return tip(TR_NOOP("Meters, along the entity's axes. The scale of the entity does not count."));
        if (n == "center") return tip(TR_NOOP("The middle of the box, from the entity."));
        if (n == "spacing") return tip(TR_NOOP("Meters between probes where they are closest: at walls and objects and where the light changes. Half of it: up to eight times the probes."), 0.05f, FLT_MAX);
        if (n == "widest") return out.label = tr("Widest Spacing"), tip(TR_NOOP("Meters between probes in open places, at most. The bake chooses where they stand closer. As small as Spacing: as close everywhere."), 0.0f, FLT_MAX);
        if (n == "scope") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("The world around it"), TR_NOOP("Prefab")};
            return tip(TR_NOOP("What the bake sees. Prefab: only what lies entirely in the box, so that the prefab can be placed and turned anywhere. It takes the light of the day there, and that of a Light Probe Field around it."));
        }
        if (n == "followDay") return out.kind = FieldWidget::Kind::Checkbox, out.label = tr("Follow the Day"), tip(TR_NOOP("The baked light changes with the sky and the sun while the game runs. Takes a longer bake and more memory."));
        if (n == "loadDistance") return tip(TR_NOOP("Meters from the camera up to which the light is loaded and shown. 0: everywhere."), 0.0f, FLT_MAX);
        if (n == "placement") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = {TR_NOOP("Everywhere"), TR_NOOP("Near Light Probes")};
            return tip(TR_NOOP("Everywhere: the whole box. Near Light Probes: only around the Light Probe entities in it, for places where characters go."));
        }
        if (n == "intensity") return tip(TR_NOOP("Times the baked light."), 0.0f, FLT_MAX);
        if (n == "blendDistance") return tip(TR_NOOP("Meters inside the box' sides over which its light goes over into other volumes' or the sky's."), 0.0f, FLT_MAX);
        if (n == "priority") return tip(TR_NOOP("Where volumes overlap the higher one counts. The same: the one with closer probes."));
        return false;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kLightProbeVolumeName) return false;
        const auto* v = world.get<LightProbeVolume>(e);
        if (!v) return false;
        if (!world.get<Transform>(e)) {
            warn(tr("Needs a Transform."));
            return false;
        }
        const bool editing = &world == &context_->editWorld() && context_->playSession() == nullptr;
        const std::shared_ptr<const BakedProbes> baked = lightprobes::probesOf(v->data);
        const lightprobes::ProbeLayout layout = lightprobes::probeLayout(v->size, v->spacing);
        if (baked) {
            ImGui::TextDisabled("%s", trf("{} probes, {:.0f} KB, {} in walls", baked->probes, static_cast<double>(baked->tileBytes) / 1024.0, baked->inWalls).c_str());
            if (outOfDate(*v, *baked)) warn(tr("The box or its probes changed since the bake: bake it again."));
        } else if (!v->data) {
            ImGui::TextDisabled("%s", trf("Not baked yet. At most {} probes.", layout.probes()).c_str());
        }
        if (v->placement == static_cast<uint32_t>(ProbePlacement::Points) && pointsIn(world, e).empty())
            warn(tr("No Light Probe entity stands in the box: Entity > Light Probes > Light Probe."));

        if (!editing) return false;
        BakeQuality& q = qualityOf(v->data);
        ImGui::BeginDisabled(busy());
        ImGui::DragInt(tr("Samples"), &q.samples, 8.0f, 1, INT32_MAX);
        hint(tr("Paths of light per probe. More: less noise, more time."));
        ImGui::DragFloat(tr("Noise (%)"), &q.noise, 0.05f, 0.1f, 100.0f, "%.1f");
        hint(tr("Probes whose light is less certain than this get more paths: mostly those in dark places, which would become blotchy."));
        ImGui::DragInt(tr("Most Samples (x)"), &q.mostTimes, 0.1f, 1, 4096);
        hint(tr("How many times the usual number of paths such a probe may get. 1: every probe gets the same."));
        ImGui::DragInt(tr("Bounces"), &q.bounces, 0.1f, 1, INT32_MAX);
        hint(tr("Surfaces light visits at most. Bright closed rooms need more, open places hardly notice."));
        if (lightprobes::widestLevel(v->spacing, v->widest) > 0) {
            ImGui::DragFloat(tr("Tolerance (%)"), &q.tolerance, 0.1f, 0.1f, 100.0f, "%.1f");
            hint(tr("How far the light between probes may be off before they stand closer. Less: more probes."));
        }
        if (followsDay(*v)) {
            ImGui::DragInt(tr("Sun Directions"), &q.sunDirections, 0.1f, 0, 1024);
            hint(tr("Places of the sun that are baked, spread over the sky, one of them where it stands now: between them the light goes over from one to the next. 0: only the sky changes."));
            ImGui::DragInt(tr("Day Samples"), &q.daySamples, 4.0f, 1, INT32_MAX);
            hint(tr("Paths of light per probe for the sky's colors and each place of the sun."));
        }
        ImGui::DragFloat(tr("GPU (ms)"), &q.portionMs, 0.1f, 0.5f, 1000.0f, "%.1f");
        hint(tr("More: the bake is done sooner, the editor moves less smoothly meanwhile."));
        ImGui::EndDisabled();
        q.samples = std::max(q.samples, 1);
        q.noise = std::max(q.noise, 0.1f);
        q.mostTimes = std::max(q.mostTimes, 1);
        q.bounces = std::max(q.bounces, 1);
        q.tolerance = std::max(q.tolerance, 0.1f);
        q.sunDirections = std::max(q.sunDirections, 0);
        q.daySamples = std::max(q.daySamples, 1);
        if (busy()) {
            // on a slow card a bake can take minutes: how long, for the choice between waiting and fewer samples
            const float done = progress();
            const double gone = std::chrono::duration<double>(std::chrono::steady_clock::now() - running_.began).count();
            const double left = gone * (1.0 - done) / std::max(done, 0.01f);
            std::string text;
            if (bake_ && done > 0.1f && gone > 2.0) text = left < 90.0 ? trf("about {:.0f} s left", left) : trf("about {:.0f} min left", left / 60.0);
            ImGui::ProgressBar(done, ImVec2(-90.0f, 0), text.empty() ? nullptr : text.c_str());
            ImGui::SameLine();
            if (ui::button(tr("Cancel"))) drop("The bake was cancelled.");
        } else {
            if (ui::button(v->data ? tr("Bake Again") : tr("Bake"), ui::Icon::None, nullptr, false, 140)) enqueue({e});
            if (volumes().size() > 1) {
                ImGui::SameLine();
                if (ui::button(tr("Bake All Volumes"))) enqueue(volumes());
            }
        }
        if (const auto it = reports_.find(e); it != reports_.end()) {
            if (it->second.failed) warn(it->second.text.c_str());
            else ImGui::TextWrapped("%s", it->second.text.c_str());
            for (const std::string& n : it->second.notes) warn(n.c_str());
        }
        return false;
    }

    // ---------------------------------------------------------------- scene view
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (!view.world || !showProbes()) return;
        const World& world = *view.world;
        const ImU32 color = ui::overlayColor(ui::Hue::Yellow);
        if (view.selected != kInvalidEntity && world.alive(view.selected)) {
            const auto* v = world.get<LightProbeVolume>(view.selected);
            const auto* t = world.get<Transform>(view.selected);
            if (v && t) {
                drawBox(view, *t, v->center, v->size, color);
                drawProbes(view, *v, *t);
            }
        }
        const ComponentId id = world.registry().idOf(kLightProbeName);
        if (id == kInvalidComponent) return;
        for (const EntityId e : world.entitiesWith(id)) {
            const auto* t = world.get<Transform>(e);
            ImVec2 at;
            if (!t || !view.project(t->position, at)) continue;
            view.draw->AddQuadFilled(ImVec2(at.x, at.y - 6), ImVec2(at.x + 6, at.y), ImVec2(at.x, at.y + 6), ImVec2(at.x - 6, at.y), color);
            if (e != view.selected) continue;
            const float r = std::max(static_cast<const LightProbe*>(world.get(id, e))->range, 0.0f);
            for (int axis = 0; axis < 3; ++axis)
                for (int i = 0; i < 48; ++i) {
                    const auto on = [&](int k) {
                        const float a = static_cast<float>(k) / 48.0f * 6.2831853f, x = std::cos(a) * r, y = std::sin(a) * r;
                        return Vec3(t->position) + (axis == 0 ? Vec3{0, x, y} : axis == 1 ? Vec3{x, 0, y} : Vec3{x, y, 0});
                    };
                    view.line(on(i), on(i + 1), color, 1.0f);
                }
        }
    }

    void registerTools(ToolRegistry& tools) override;

private:
    struct Report {
        std::string text;
        std::vector<std::string> notes;
        bool failed = false;
    };
    struct Waiting {  // an MCP call and the volumes it still waits for
        ToolReply reply;
        std::vector<EntityId> left;
    };

    static void hint(const char* text) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", text);
    }
    static void warn(const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Warn));
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    }
    bool showProbes() const {
        const auto& s = context_->packageSettings(kPackageId);
        return s.is_object() ? s.value("showProbes", true) : true;
    }
    void setPref(const char* key, bool value) {
        context_->packageSettings(kPackageId)[key] = value;
        context_->saveEditorSettings();
    }

    // ---------------------------------------------------------------- the scene
    std::vector<EntityId> volumes() const {
        const World& world = context_->editWorld();
        const ComponentId id = world.registry().idOf(kLightProbeVolumeName);
        if (id == kInvalidComponent) return {};
        const auto& found = world.entitiesWith(id);
        return {found.begin(), found.end()};
    }
    // The Light Probes a volume bakes around, with their ranges.
    static std::vector<std::pair<WorldPosition, float>> pointsIn(const World& world, EntityId volume) {
        std::vector<std::pair<WorldPosition, float>> out;
        const ComponentId id = world.registry().idOf(kLightProbeName);
        const auto* v = world.get<LightProbeVolume>(volume);
        const auto* t = world.get<Transform>(volume);
        if (id == kInvalidComponent || !v || !t) return out;
        const Quat back = conjugate(normalize(t->rotation));
        for (const EntityId e : world.entitiesWith(id)) {
            const auto* at = world.get<Transform>(e);
            if (!at) continue;
            const Vec3 local = rotate(back, at->position - t->position) - v->center;
            if (std::abs(local.x) > std::abs(v->size.x) * 0.5f || std::abs(local.y) > std::abs(v->size.y) * 0.5f || std::abs(local.z) > std::abs(v->size.z) * 0.5f) continue;
            out.emplace_back(at->position, static_cast<const LightProbe*>(world.get(id, e))->range);
        }
        return out;
    }
    static bool outOfDate(const LightProbeVolume& v, const BakedProbes& b) {
        const auto differ = [](float x, float y) { return std::abs(x - y) > 1e-3f; };
        return differ(v.size.x, b.size.x) || differ(v.size.y, b.size.y) || differ(v.size.z, b.size.z) || differ(v.center.x, b.center.x) || differ(v.center.y, b.center.y) ||
               differ(v.center.z, b.center.z) || differ(v.spacing, b.spacing) || v.placement != b.placement ||
               lightprobes::widestLevel(v.spacing, v.widest) != lightprobes::widestLevel(b.spacing, b.widest) || followsDay(v) != (b.followDay != 0);
    }
    // (a prefab does not know the sky and the sun it will stand under)
    static bool followsDay(const LightProbeVolume& v) { return v.followDay != 0 || v.scope == static_cast<uint32_t>(ProbeScope::Prefab); }

    // Beside the map (or the scene, the prefab) that is edited.
    fs::path folder(std::string* why) const {
        const fs::path scene = context_->sceneFile();
        if (scene.empty()) {
            if (why) *why = tr("Save the scene first: its light is kept next to its map (or scene) file.");
            return {};
        }
        MapRegistry maps;
        maps.load(context_->projectSettings(), context_->assets(), context_->project().startupScene);
        const fs::path normal = scene.lexically_normal(), root = context_->project().root;
        const auto same = [&](const std::string& path) { return !path.empty() && (root / pathFromUtf8(path)).lexically_normal() == normal; };
        fs::path light;
        for (const MapDefinition& m : maps.maps())
            if (same(m.cells) || std::any_of(m.scenes.begin(), m.scenes.end(), same)) {
                light = lightbaking::lightFolder(m, context_->assets());
                break;
            }
        return (light.empty() ? lightbaking::lightFolderOf(scene) : light) / "probes";
    }
    // Where a volume's light goes: to its old file, unless another volume shows that too (a copy of an entity gets a light of
    // its own).
    fs::path fileOf(const World& world, EntityId e, const fs::path& folder) const {
        const uint64_t data = world.get<LightProbeVolume>(e)->data;
        bool shared = false;
        for (const EntityId other : volumes()) shared |= other != e && world.get<LightProbeVolume>(other)->data == data;
        if (const AssetInfo* info = data && !shared ? context_->assets().find(data) : nullptr) return info->path;
        std::string name = nameOf(world, e);
        for (char& c : name)
            if (static_cast<unsigned char>(c) < 32 || std::string_view("/\\:*?\"<>|.").find(c) != std::string_view::npos) c = '_';
        std::error_code ec;
        fs::path file = folder / pathFromUtf8(name + kExtension);
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / pathFromUtf8(name + " " + std::to_string(i) + kExtension);
        return file;
    }
    static fs::path metaOf(const fs::path& file) { return fs::path(file) += ".meta"; }
    BakeQuality& qualityOf(uint64_t data) {
        const auto [it, added] = quality_.try_emplace(data);
        if (!added) return it->second;
        const AssetInfo* info = data ? context_->assets().find(data) : nullptr;
        nlohmann::json meta;
        if (info && scene::readJson(metaOf(info->path), meta) && meta.is_object() && meta.contains("bake") && meta["bake"].is_object()) {
            const nlohmann::json& b = meta["bake"];
            const auto number = [&](const char* key, double least, double most, auto& to) {
                if (b.contains(key) && b[key].is_number()) to = static_cast<std::decay_t<decltype(to)>>(std::clamp(b[key].template get<double>(), least, most));
            };
            number("samples", 1.0, 2e9, it->second.samples);
            number("bounces", 1.0, 2e9, it->second.bounces);
            number("noise", 0.1, 100.0, it->second.noise);
            number("mostTimes", 1.0, 65536.0, it->second.mostTimes);
            number("tolerance", 0.1, 100.0, it->second.tolerance);
            number("sunDirections", 0.0, 1024.0, it->second.sunDirections);
            number("daySamples", 1.0, 2e9, it->second.daySamples);
        }
        return it->second;
    }

    // ---------------------------------------------------------------- the bake
    bool busy() const { return building_.valid() || bake_ != nullptr; }
    float progress() const { return bake_ ? 0.05f + 0.95f * bake_->progress() : 0.02f; }

    void enqueue(const std::vector<EntityId>& which) {
        for (const EntityId e : which)
            if (std::find(queue_.begin(), queue_.end(), e) == queue_.end()) queue_.push_back(e);
    }

    // The scene of the bake, from the edited world: on this thread. Its trees, in the background. Then the probes, a portion a frame.
    bool start(EntityId e, std::string* why) {
        const auto fail = [&](std::string text) {
            if (why) *why = std::move(text);
            return false;
        };
        if (context_->playSession()) return fail(tr("Stop play mode first."));
        const World& world = context_->editWorld();
        const auto* v = world.alive(e) ? world.get<LightProbeVolume>(e) : nullptr;
        const auto* t = v ? world.get<Transform>(e) : nullptr;
        if (!t) return fail(tr("There is no such Light Probe Volume any more."));
        std::string error;
        const fs::path to = folder(&error);
        if (to.empty()) return fail(error);
        render::SceneRenderer& renderer = context_->renderer();
        if (!tracer_) tracer_ = raytracing::PathTracer::create(renderer.device(), renderer.shaderDirectory(), raytracing::PathTracer::Choice::Auto, &error);
        if (tracer_ && !distances_) distances_ = raytracing::DistanceTracer::create(renderer.device(), renderer.shaderDirectory(), tracer_->method(), &error);
        if (!tracer_ || !distances_) return fail(error);

        running_ = {};
        running_.entity = e;
        running_.volume = *v;
        running_.quality = qualityOf(v->data);
        running_.file = fileOf(world, e, to);
        running_.began = std::chrono::steady_clock::now();
        const Quat rotation = normalize(t->rotation);
        // (the scene counts from the middle of the box: rays are floats)
        lightbaking::BakeSceneSettings scene;
        scene.origin = t->position + rotate(rotation, v->center);
        if (v->scope == static_cast<uint32_t>(ProbeScope::Prefab)) scene.only = lightbaking::BakeBox{scene.origin, rotation, v->size * 0.5f};
        EnvironmentSettings env;
        render::collectEnvironment(world, kInvalidEntity, scene.origin, context_->projectSettings().get<RenderingSettings>().defaultVolumeProfile, env);
        render::SceneRenderer::SkyLight sky;
        if (env.sky.type != static_cast<int32_t>(SkyType::None) && env.sky.ambientFromSky) {
            if (renderer.readSkyLight(sky)) scene.sky = raytracing::RaySky{sky.up, sky.horizon, sky.down};
            else running_.notes.push_back(tr("The sky has not been drawn yet, so the Ambient Light was baked: look at the Scene view, then bake again."));
        }
        lightbaking::BakeScene seen;
        if (!lightbaking::collectBakeScene(world, scene, seen, &error)) return fail(error);
        if (scene.sky)  // the air takes some of the sun away
            for (raytracing::RayLight& l : seen.desc.lights)
                if (l.type == raytracing::RayLight::Type::Directional) {
                    l.color = {l.color.x * sky.sun.x, l.color.y * sky.sun.y, l.color.z * sky.sun.z};
                    break;  // (the main one)
                }
        lightprobes::ProbeBakeSettings& s = running_.settings;
        if (followsDay(*v)) {
            s.followDay = true;
            s.daySamples = static_cast<uint32_t>(running_.quality.daySamples);
            s.day.up = seen.desc.sky.up;
            s.day.horizon = seen.desc.sky.horizon;
            s.day.down = seen.desc.sky.down;
            // The sun of the day is not one of the lamps: what it adds is worked out as it moves.
            const ComponentId sun = world.registry().idOf(kDirectionalLightName);
            if (sun != kInvalidComponent && !seen.desc.lights.empty() && !world.entitiesWith(sun).empty() && seen.lightEntities.front() == world.entitiesWith(sun).front()) {
                const raytracing::RayLight& l = seen.desc.lights.front();
                s.day.toSun = l.direction * -1.0f;
                s.day.sun = l.color;
                if (l.direct) running_.notes.push_back(tr("The sun moves with the day, so only what surfaces reflect of it was baked: set its mode to Mixed."));
                seen.desc.lights.erase(seen.desc.lights.begin());
                seen.lightEntities.erase(seen.lightEntities.begin());
            }
            // (one of them where it stands now: the light of this hour is exact)
            s.suns = render::spreadSuns(static_cast<uint32_t>(running_.quality.sunDirections), lengthSq(s.day.sun) > 0.0f ? s.day.toSun : Vec3{});
        }
        if (seen.desc.instances.empty() && scene.only) running_.notes.push_back(tr("Nothing lies entirely in the box: make it larger, and mark the prefab's walls as Static."));
        else if (seen.desc.instances.empty()) running_.notes.push_back(tr("Nothing stands in the way of light: mark what never moves as Static."));
        if (seen.desc.lights.empty() && !(lengthSq(s.day.sun) > 0.0f)) running_.notes.push_back(tr("Only the sky was baked: set the mode of lights to Baked or Mixed."));
        running_.notes.insert(running_.notes.end(), seen.notes.begin(), seen.notes.end());

        s.center = {};
        s.rotation = rotation;
        s.size = v->size;
        s.spacing = v->spacing;
        s.widest = v->widest;
        s.tolerance = running_.quality.tolerance * 0.01f;
        s.everywhere = v->placement != static_cast<uint32_t>(ProbePlacement::Points);
        s.samples = static_cast<uint32_t>(running_.quality.samples);
        s.bounces = static_cast<uint32_t>(running_.quality.bounces);
        s.noise = running_.quality.noise * 0.01f;
        s.mostTimes = static_cast<uint32_t>(running_.quality.mostTimes);
        s.portionMs = running_.quality.portionMs;
        if (!s.everywhere) {
            for (const auto& [at, range] : pointsIn(world, e)) s.points.push_back({at - scene.origin, range});
            if (s.points.empty()) return fail(tr("No Light Probe entity stands in the box: Entity > Light Probes > Light Probe."));
        }
        building_ = std::async(std::launch::async, [desc = std::move(seen.desc), trees = tracer_->needsTrees()] {
            Built out;
            if (!raytracing::buildRayScene(desc, {.trees = trees}, out.data, &out.error) && out.error.empty()) out.error = "the scene cannot be traced";
            return out;
        });
        reports_.erase(e);
        return true;
    }

    void startTracing() {
        Built built = building_.get();
        std::shared_ptr<raytracing::RayScene> scene;
        if (built.error.empty()) scene = tracer_->createScene(std::move(built.data), &built.error);
        if (scene) bake_ = ProbeBake::create(*tracer_, *distances_, std::move(scene), running_.settings, &built.error);
        if (!bake_) ended(running_.entity, false, built.error);
    }

    void finish() {
        const std::shared_ptr<const ProbeGrid> grid = bake_->grid();
        const ProbeBake::Stats stats = bake_->stats();
        std::string error = bake_->error();
        bake_.reset();
        const EntityId e = running_.entity;
        World& world = context_->editWorld();
        auto* v = world.alive(e) ? world.get<LightProbeVolume>(e) : nullptr;
        if (!grid) return ended(e, false, error);
        if (!v) return ended(e, false, tr("There is no such Light Probe Volume any more."));
        auto baked = std::make_shared<BakedProbes>();
        const LightProbeVolume& from = running_.volume;
        baked->grid = grid;
        baked->corner = from.center + lightprobes::probeLayout(from.size, from.spacing).corner;
        baked->size = from.size;
        baked->center = from.center;
        baked->spacing = from.spacing;
        baked->widest = from.widest;
        baked->placement = from.placement;
        baked->followDay = followsDay(from) ? 1 : 0;
        baked->tileBytes = grid->bytes();
        baked->samples = running_.settings.samples;
        baked->probes = stats.probes;
        baked->inWalls = stats.inWalls;
        if (!lightprobes::saveProbes(*baked, running_.file, &error)) return ended(e, false, error);
        const AssetId id = context_->assets().ensure(running_.file);
        nlohmann::json meta;
        if (scene::readJson(metaOf(running_.file), meta) && meta.is_object()) {
            meta["bake"] = {{"samples", running_.quality.samples}, {"bounces", running_.quality.bounces}, {"tolerance", running_.quality.tolerance},
                            {"noise", running_.quality.noise}, {"mostTimes", running_.quality.mostTimes},
                            {"sunDirections", running_.quality.sunDirections}, {"daySamples", running_.quality.daySamples}};
            scene::writeJson(metaOf(running_.file), meta);
        }
        quality_[id] = running_.quality;
        lightprobes::putProbes(id, baked);
        context_->refreshAssets();
        if (v->data != id) {
            v->data = id;
            context_->markSceneChanged();
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - running_.began).count();
        // (a probe's light is an average over its cells: a few percent of noise do not show)
        if (stats.noise > 0.25f && stats.probes > 0) running_.notes.push_back(trf("The noisiest probe is off by about {} %: more samples make it calmer.", static_cast<int>(stats.noise * 100.0f)));
        ended(e, true, trf("Baked in {:.1f} s: {} probes, {} of them in walls, {:.0f} KB.", seconds, stats.probes, stats.inWalls, static_cast<double>(grid->bytes()) / 1024.0));
    }

    // One volume is through, well or not.
    void ended(EntityId e, bool good, const std::string& text) {
        Report r;
        r.failed = !good;
        r.text = good ? text : trf("Not baked: {}", text);
        if (running_.entity == e) r.notes = std::move(running_.notes);
        const World& world = context_->editWorld();
        const std::string who = world.alive(e) ? nameOf(world, e) : std::to_string(e);
        if (good) logInfo("light probes: {}: {}", who, r.text);
        else logError("light probes: {}: {}", who, r.text);
        for (const std::string& n : r.notes) logWarn("light probes: {}: {}", who, n);
        reports_[e] = std::move(r);
        for (size_t i = 0; i < waiting_.size();) {
            std::erase(waiting_[i].left, e);
            if (!waiting_[i].left.empty()) {
                ++i;
                continue;
            }
            waiting_[i].reply.finish(ToolResult::json(status()));
            waiting_.erase(waiting_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    void drop(const char* why) {
        for (Waiting& w : waiting_) w.reply.finish(ToolResult::error(why));
        waiting_.clear();
        queue_.clear();
        bake_.reset();
        if (building_.valid()) building_.wait(), building_ = {};
    }

    nlohmann::json status() const {
        const World& world = context_->editWorld();
        nlohmann::json list = nlohmann::json::array();
        for (const EntityId e : volumes()) {
            const auto* v = world.get<LightProbeVolume>(e);
            nlohmann::json j = {{"entity", e}, {"name", nameOf(world, e)}, {"baked", v->data != 0}};
            if (const auto baked = lightprobes::probesOf(v->data, true)) {
                j["probes"] = baked->probes;
                j["probesInWalls"] = baked->inWalls;
                j["bytes"] = baked->tileBytes;
                j["followsDay"] = baked->followDay != 0;
                j["samples"] = baked->samples;
                j["outOfDate"] = outOfDate(*v, *baked);
                if (const AssetInfo* info = context_->assets().find(v->data)) j["file"] = pathToUtf8(info->path.lexically_relative(context_->project().root));
            }
            if (const auto it = reports_.find(e); it != reports_.end()) {
                j["lastBake"] = it->second.text;
                if (!it->second.notes.empty()) j["notes"] = it->second.notes;
            }
            list.push_back(std::move(j));
        }
        nlohmann::json out = {{"volumes", list}, {"baking", busy()}, {"waiting", queue_.size()}};
        if (busy()) out["entity"] = running_.entity, out["progress"] = progress();
        return out;
    }

    // ---------------------------------------------------------------- drawing
    static void drawBox(const SceneOverlay& view, const Transform& t, Vec3 center, Vec3 size, ImU32 color) {
        const Quat rotation = normalize(t.rotation);
        const auto corner = [&](int i) {
            return Vec3(t.position + rotate(rotation, center + Vec3{(i & 1 ? 0.5f : -0.5f) * size.x, (i & 2 ? 0.5f : -0.5f) * size.y, (i & 4 ? 0.5f : -0.5f) * size.z}));
        };
        for (int i = 0; i < 8; ++i)
            for (const int bit : {1, 2, 4})
                if (!(i & bit)) view.line(corner(i), corner(i | bit), color);
    }

    // Where a view looks from: the place that is in the middle of the picture at no distance. None: it has no such place.
    static std::optional<Vec3> eyeOf(const render::Mat4& viewProj) {
        const auto row = [&](int r) { return Vec3{viewProj.m[0][r], viewProj.m[1][r], viewProj.m[2][r]}; };
        const Vec3 x = row(0), y = row(1), w = row(3);
        const float all = dot(x, cross(y, w));
        if (std::abs(all) < 1e-12f) return std::nullopt;
        return (cross(y, w) * viewProj.m[3][0] + cross(w, x) * viewProj.m[3][1] + cross(x, y) * viewProj.m[3][3]) * (-1.0f / all);
    }

    // The baked probes as dots in their light; before the bake the places they will have. Only where they do not cover each other.
    void drawProbes(const SceneOverlay& view, const LightProbeVolume& v, const Transform& t) {
        const Quat rotation = normalize(t.rotation);
        const std::shared_ptr<const BakedProbes> baked = lightprobes::probesOf(v.data);
        const bool fresh = baked && !outOfDate(v, *baked);
        const auto place = [&](Vec3 local, float spacing, ImVec2& at, float& radius) {
            const Vec3 p = t.position + rotate(rotation, local);
            ImVec2 beside;
            if (!view.project(p, at) || at.x < view.origin.x || at.y < view.origin.y || at.x > view.origin.x + view.size.x || at.y > view.origin.y + view.size.y) return false;
            // how many pixels to the next probe: the widest of three ways
            float apart = 0.0f;
            for (const Vec3 step : {Vec3{spacing, 0, 0}, Vec3{0, spacing, 0}, Vec3{0, 0, spacing}})
                if (view.project(p + step, beside)) apart = std::max(apart, std::hypot(beside.x - at.x, beside.y - at.y));
            radius = std::clamp(apart * 0.12f, 0.0f, 7.0f);
            return apart >= 9.0f;
        };
        ImVec2 at;
        float radius = 0.0f;
        if (!fresh) {
            const lightprobes::ProbeLayout layout = lightprobes::probeLayout(v.size, v.spacing);
            if (layout.probes() > 200000) return;  // (a cloud nobody could read)
            const ImU32 color = ui::overlayColor(ui::Hue::Yellow, 0.45f);
            for (uint32_t z = 0; z <= layout.bricks[2] * 3; ++z)
                for (uint32_t y = 0; y <= layout.bricks[1] * 3; ++y)
                    for (uint32_t x = 0; x <= layout.bricks[0] * 3; ++x)
                        if (place(v.center + layout.corner + Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * v.spacing, v.spacing, at, radius))
                            view.draw->AddCircleFilled(at, std::min(radius, 2.5f), color, 8);
            return;
        }
        const ProbeGrid& g = *baked->grid;
        const float side = g.spacing * 3.0f * static_cast<float>(g.tileBricks);
        const std::optional<Vec3> eye = eyeOf(view.viewProj);
        const float reach = side + g.spacing * static_cast<float>(1u << 6) * 100.0f;
        float brightest = 1e-6f;  // of what is in sight
        for (uint32_t i = 0; i < g.tileCount(); ++i) {
            const Vec3 corner = baked->corner + Vec3{static_cast<float>(i % g.tilesX()), static_cast<float>(i / g.tilesX() % g.tilesY()), static_cast<float>(i / g.tilesX() / g.tilesY())} * side;
            const Vec3 middle = t.position + rotate(rotation, corner + Vec3{0.5f, 0.5f, 0.5f} * side);
            // (farther away its probes cover each other)
            if (!g.has(i) || (eye && lengthSq(middle - *eye) > reach * reach)) continue;
            const std::shared_ptr<const render::ProbeTile> tile = g.tile(i);
            if (!tile) continue;  // (it is being read)
            for (size_t b = 0; b < tile->bricks.size(); ++b) {
                const ProbeGrid::Brick& brick = tile->bricks[b];
                const float spacing = g.spacing * static_cast<float>(1u << brick.level);
                for (uint32_t k = 0; k < ProbeGrid::kBrickProbes; ++k) {
                    const uint32_t map = brick.probes == ProbeGrid::kNone ? ProbeTile::kOpen : tile->corners[size_t{brick.probes} * ProbeGrid::kBrickProbes + k].map;
                    if (map == ProbeTile::kUnknown || map == ProbeTile::kInWall) continue;
                    const uint16_t* l = &tile->light[b * ProbeGrid::kLightValues + size_t{k} * 4];
                    const Vec3 light = Vec3{render::fromHalf(l[0]), render::fromHalf(l[1]), render::fromHalf(l[2])} * tile->scale;
                    const Vec3 local = corner + Vec3{static_cast<float>(brick.x), static_cast<float>(brick.y), static_cast<float>(brick.z)} * (g.spacing * 3.0f) +
                                       Vec3{static_cast<float>(k & 3), static_cast<float>((k >> 2) & 3), static_cast<float>(k >> 4)} * spacing;
                    if (!place(local, spacing, at, radius)) continue;
                    brightest = std::max({brightest, light.x, light.y, light.z});
                    const auto shown = [&](float c) { return linearToSrgb(std::clamp(c / brightest_ * 2.0f, 0.0f, 1.0f)); };
                    view.draw->AddCircleFilled(at, radius, ImGui::ColorConvertFloat4ToU32(ImVec4(shown(light.x), shown(light.y), shown(light.z), 1.0f)), 12);
                    view.draw->AddCircle(at, radius, ui::color(ui::Role::PictureShade, 0.5f), 12);
                }
            }
        }
        brightest_ = brightest;
    }

    struct Built {
        raytracing::RaySceneData data;
        std::string error;
    };
    struct Running {
        EntityId entity = kInvalidEntity;
        LightProbeVolume volume;
        BakeQuality quality;
        lightprobes::ProbeBakeSettings settings;
        fs::path file;
        std::vector<std::string> notes;
        std::chrono::steady_clock::time_point began;
    } running_;
    std::unique_ptr<raytracing::PathTracer> tracer_;
    std::unique_ptr<raytracing::DistanceTracer> distances_;
    std::future<Built> building_;
    std::unique_ptr<ProbeBake> bake_;
    LongWork work_{"Baking light probes"};
    std::deque<EntityId> queue_;
    std::unordered_map<EntityId, Report> reports_;
    std::unordered_map<uint64_t, BakeQuality> quality_;  // per file (0: volumes without one)
    std::vector<Waiting> waiting_;
    float brightest_ = 1.0f;  // of the probes in sight, a frame ago
};

void LightProbesEditor::registerTools(ToolRegistry& tools) {
    tools.add({
        .name = "lightprobes_bake",
        .title = "Bake light probes",
        .description = "Bakes the light of Light Probe Volumes of the edited scene (package me.lightprobes) and waits until it is done. Characters, "
                       "particles, fog, water and everything else without baked light of its own takes its surrounding light from the probes, by "
                       "position. Probes stand Spacing apart at walls and objects and up to Widest Spacing where nothing is near. Entities with the Static marker stand in the light's way and reflect it; lights count by their mode (Baked: all "
                       "of it, Mixed: only what surfaces reflect, Live: nothing), as do the sky and glowing materials. Returns the same as "
                       "lightprobes_status, with notes about what could not be used. A volume with scope = 1 (a prefab) sees only what lies entirely in its box. One with followDay = 1 is baked so that its light "
                       "follows the sky and the sun: the sun's mode should be Mixed then.",
        .input = ToolSchema()
                     .integer("entity", "The entity with the LightProbeVolume (default: all of the scene's volumes)")
                     .integer("samples", "Paths of light per probe (default: as in its last bake, at first 4096)")
                     .integer("bounces", "Surfaces light visits at most (default: as in its last bake, at first 8)")
                     .number("noise", "Percent: probes whose light is less certain than this get more paths (default: as in its last bake, at first 5)")
                     .integer("mostTimes", "How many times the usual number of paths such a probe may get (default: as in its last bake, at first 16; 1: every probe gets the same)")
                     .integer("daySamples", "With followDay: paths per probe for each of the sky's three colors and each place of the sun; what decides how calm the light of such a volume is (default: as in its last bake, at first 512)")
                     .number("tolerance", "Percent the light between probes may be off by before they stand closer (default: as in its last bake, at first 5)"),
        .timeoutSeconds = 3600,
        .handler =
            [this](const ToolArgs& args, ToolCall& call) {
                if (context_->playSession()) throw ToolError("Stop play mode first.");
                const World& world = context_->editWorld();
                std::vector<EntityId> which = volumes();
                if (args.has("entity")) {
                    const auto e = static_cast<EntityId>(args.integer("entity"));
                    if (!world.alive(e) || !world.get<LightProbeVolume>(e)) throw ToolError("Entity " + std::to_string(e) + " has no LightProbeVolume.");
                    which = {e};
                }
                if (which.empty()) throw ToolError("The scene has no LightProbeVolume: add the component to an entity first.");
                if (std::string why; folder(&why).empty()) throw ToolError(why);
                for (const EntityId e : which) {
                    BakeQuality& q = qualityOf(world.get<LightProbeVolume>(e)->data);
                    q.samples = static_cast<int>(std::clamp<int64_t>(args.integer("samples", q.samples), 1, INT32_MAX));
                    q.bounces = static_cast<int>(std::clamp<int64_t>(args.integer("bounces", q.bounces), 1, INT32_MAX));
                    q.noise = static_cast<float>(std::clamp(args.number("noise", static_cast<double>(q.noise)), 0.1, 100.0));
                    q.mostTimes = static_cast<int>(std::clamp<int64_t>(args.integer("mostTimes", q.mostTimes), 1, 65536));
                    q.daySamples = static_cast<int>(std::clamp<int64_t>(args.integer("daySamples", q.daySamples), 1, INT32_MAX));
                    q.tolerance = static_cast<float>(std::clamp(args.number("tolerance", static_cast<double>(q.tolerance)), 0.1, 100.0));
                }
                enqueue(which);
                waiting_.push_back({call.defer(), which});
                return ToolResult::text("");
            },
    });
    tools.add({
        .name = "lightprobes_status",
        .title = "Light probes status",
        .description = "The Light Probe Volumes of the edited scene: whether they are baked, how many probes they have and how much memory they take, "
                       "whether the volume changed since its bake (outOfDate), what the last bake said, and a running bake's progress (0-1).",
        .input = ToolSchema(),
        .readOnly = true,
        .handler = [this](const ToolArgs&, ToolCall&) { return ToolResult::json(status()); },
    });
}

}  // namespace

std::unique_ptr<EditorPackage> createLightProbesEditor() { return std::make_unique<LightProbesEditor>(); }

}  // namespace me::editor
