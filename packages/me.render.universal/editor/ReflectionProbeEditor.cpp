// Editor part of package me.render.universal: reflection probes (docs/design/reflection-probes.md). Entity > Reflection
// Probe, the component in the inspector (Bake, Bake all, Refresh), its box in the scene view, baking into .reflectionprobe
// files, and the tool reflection_probes_bake for AI assistants. Decals (DecalEditor.h) are the other thing in this library.
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <set>

#include <nlohmann/json.hpp>

#include "DecalEditor.h"
#include "me/assets/AssetManager.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/LongWork.h"
#include "me/netcode/NetComponents.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/ReflectionProbe.h"
#include "me/rendering/RenderingSettings.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me::editor {
namespace fs = std::filesystem;
namespace {

class ReflectionProbeEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        decals_.attach(context);
    }
    void registerPaletteTools(ScenePalette& palette) override { decals_.registerPaletteTools(palette); }

    void drawMenu(Menu menu) override {
        if (menu != Menu::Entity) return;
        decals_.drawMenu();
        if (ImGui::MenuItem(tr("Reflection Probe"))) {
            const EntityId e = context_->createEntity("Reflection Probe");
            World& world = context_->editWorld();
            world.add(context_->registry().idOf(kReflectionProbeName), e);
            world.add(context_->registry().idOf(kClientOnlyName), e);
            context_->markSceneChanged();
        }
    }

    // ================================================================ inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        static const std::vector<const char*> kModes = {"Baked", "On demand", "Live"};
        if (c.name != kReflectionProbeName) return decals_.customizeField(c, f, out);
        const auto* p = reinterpret_cast<const ReflectionProbe*>(data);
        if (f.name == "size") {
            out.tooltip = "Meters: the box in which surfaces reflect this probe, placed, turned and scaled by the Transform. Make it as big as the room, up to its "
                          "walls: reflections are stretched to it.";
        } else if (f.name == "captureOffset") {
            out.tooltip = "Where the picture is taken, in meters from the middle of the box. Move it out of furniture.";
        } else if (f.name == "blendDistance") {
            out.min = 0.0f;
            out.max = 1000.0f;
            out.tooltip = "Meters outside the box over which the probe fades into its neighbour or the sky.";
        } else if (f.name == "boxProjection") {
            out.kind = FieldWidget::Kind::Checkbox;
            out.tooltip = "Stretches the picture to the box, so walls, windows and floors are reflected where they are. Off: for places without walls (outdoors).";
        } else if (f.name == "intensity") {
            out.min = 0.0f;
            out.max = 1000.0f;
        } else if (f.name == "brightnessAdaptation") {
            out.kind = FieldWidget::Kind::Slider;
            out.min = 0.0f;
            out.max = 1.0f;
            out.tooltip = "How much reflections follow the light of the place a surface is in: darker in dark corners. Works where that light is "
                          "known: with screen-space GI, light probes or a lightmap.";
        } else if (f.name == "priority") {
            out.tooltip = "Where boxes overlap, the higher one covers the others. The same: the smaller box covers the bigger one.";
        } else if (f.name == "drawDistance") {
            out.min = 0.0f;
            out.max = 100000.0f;
            out.tooltip = "Meters from the camera to the box beyond which the probe is not shown (0: always shown).";
        } else if (f.name == "mode") {
            out.kind = FieldWidget::Kind::Enum;
            out.options = kModes;
            out.tooltip = "Baked: the picture comes from a file and costs nothing in the game. On demand: taken in the game when the probe is first seen, and again when code asks "
                          "(ReflectionProbe.RequestRefresh) or it moves. Live: taken again and again, for places that change.";
        } else if (f.name == "refreshRequest") {
            out.kind = FieldWidget::Kind::Hidden;  // game code's
        } else if (f.name == "baked") {
            out.kind = p && p->mode != static_cast<uint32_t>(ReflectionProbeMode::Baked) ? FieldWidget::Kind::Hidden : FieldWidget::Kind::Default;
            out.assetTypes = 1u << static_cast<uint32_t>(AssetType::ReflectionProbe);
            out.tooltip = "What the probe saw when it was baked (Bake writes it). Empty: the game takes the picture when the probe is first seen.";
        } else {
            return false;
        }
        return true;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name != kReflectionProbeName) return false;
        const auto* p = static_cast<const ReflectionProbe*>(world.get(c.id, e));
        if (!p) return false;
        const bool edited = &world == &context_->editWorld();
        const bool baked = p->mode == static_cast<uint32_t>(ReflectionProbeMode::Baked);
        if (baked && p->baked == 0) ui::hint(tr("Not baked yet: the game takes the picture when the probe is first seen."));
        ImGui::BeginDisabled(!edited || !jobs_.empty());
        if (baked) {
            if (ui::button(tr("Bake"), ui::Icon::Camera, tr("Takes the picture now and saves it in Assets/Lighting"))) bake({e}, 2);
            ImGui::SameLine();
            if (ui::button(tr("Bake All"), ui::Icon::None, tr("Every baked probe of the scene, twice: the second time shiny things reflect the other probes"))) bake(bakedProbes(), 2);
            ImGui::SameLine();
        }
        ImGui::EndDisabled();
        if (ui::button(tr("Refresh"), ui::Icon::Refresh, tr("New pictures of the probes without a file, after the scene around them changed"))) context_->renderer().refreshReflectionProbes();
        if (!jobs_.empty()) ui::hint(trf("Baking: {} left", jobs_.size()).c_str());
        return false;
    }

    void onEvent(EditorEvent event) override {
        // (what the scene view shows of probes without a file follows the scene when it is saved)
        if (event == EditorEvent::SceneSaved) context_->renderer().refreshReflectionProbes();
        if (event == EditorEvent::SceneOpened) finishJobs(tr("another scene was opened"));
    }
    void onPlayStarted() override { finishJobs(tr("play mode started")); }
    void detach() override { finishJobs("the package was switched off"); }

    // ================================================================ scene view
    void drawSceneOverlay(const SceneOverlay& view) override {
        decals_.drawSceneOverlay(view);
        if (!view.world) return;
        const ComponentId probeId = view.world->registry().idOf(kReflectionProbeName), transformId = view.world->registry().idOf(kTransformName);
        if (probeId == kInvalidComponent || transformId == kInvalidComponent) return;
        for (EntityId e : view.world->entitiesWith(probeId)) {
            const auto* p = static_cast<const ReflectionProbe*>(view.world->get(probeId, e));
            const auto* t = static_cast<const Transform*>(view.world->get(transformId, e));
            if (!p || !t) continue;
            const bool selected = e == view.selected;
            float r[3][3];
            rotationMatrix(t->rotation, r);
            auto world = [&](const Vec3& l) {
                return Vec3(t->position) + Vec3{r[0][0] * l.x + r[0][1] * l.y + r[0][2] * l.z, r[1][0] * l.x + r[1][1] * l.y + r[1][2] * l.z,
                                                r[2][0] * l.x + r[2][1] * l.y + r[2][2] * l.z};
            };
            auto box = [&](const Vec3& h, ImU32 color) {
                static const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
                Vec3 corners[8];
                for (int i = 0; i < 8; ++i) corners[i] = world({(i & 1) ? h.x : -h.x, (i & 2) ? h.y : -h.y, (i & 4) ? h.z : -h.z});
                for (const auto& edge : kEdges) view.line(corners[edge[0]], corners[edge[1]], color);
            };
            const Vec3 half{std::abs(p->size.x * t->scale.x) * 0.5f, std::abs(p->size.y * t->scale.y) * 0.5f, std::abs(p->size.z * t->scale.z) * 0.5f};
            box(half, selected ? ui::accentColor() : ui::overlayColor(ui::Hue::Yellow, 0.39f));
            if (!selected) continue;
            const float blend = std::max(p->blendDistance, 0.0f);
            if (blend > 0.0f) box({half.x + blend, half.y + blend, half.z + blend}, ui::overlayColor(ui::Hue::Yellow, 0.24f));
            // where the picture is taken
            const Vec3 at{p->captureOffset.x * t->scale.x, p->captureOffset.y * t->scale.y, p->captureOffset.z * t->scale.z};
            const float arm = 0.15f;
            for (const Vec3& a : {Vec3{arm, 0, 0}, Vec3{0, arm, 0}, Vec3{0, 0, arm}}) view.line(world(at - a), world(at + a), ui::accentColor(), 2.0f);
        }
    }

    // ================================================================ baking
    void update(float) override {
        work_.running(!jobs_.empty());
        if (jobs_.empty()) return;
        const Job job = jobs_.front();
        World& world = context_->editWorld();
        const ComponentId probeId = context_->registry().idOf(kReflectionProbeName);
        auto* probe = world.alive(job.entity) ? static_cast<ReflectionProbe*>(world.get(probeId, job.entity)) : nullptr;
        if (!probe) {
            jobs_.pop_front();
            if (jobs_.empty()) finishJobs({});
            return;
        }
        render::SceneRenderer& renderer = context_->renderer();
        // what the renderer draws of the scene: all of it, or only what never moves when the scene says what that is
        std::vector<render::DrawItem> all, items;
        render::collectDrawItems(world, renderer, nullptr, all);
        const ComponentId staticId = context_->registry().idOf(kStaticName);
        const bool marked = staticId != kInvalidComponent && !world.entitiesWith(staticId).empty();
        for (const render::DrawItem& i : all)
            if (!marked || world.has(staticId, i.entity)) items.push_back(i);
        render::SceneView view;
        render::collectLighting(world, view.lighting);
        const auto found = std::find_if(view.lighting.reflectionProbes.begin(), view.lighting.reflectionProbes.end(),
                                        [&](const render::SceneReflectionProbe& p) { return p.entity == job.entity; });
        if (found == view.lighting.reflectionProbes.end()) {
            jobs_.pop_front();
            return;
        }
        const render::SceneReflectionProbe scene = *found;
        view.cameraPosition = scene.capturePosition();
        view.farPlane = 5000.0f;
        const RenderingSettings settings = context_->projectSettings().get<RenderingSettings>();
        render::collectEnvironment(world, kInvalidEntity, view.cameraPosition, settings.defaultVolumeProfile, view.environment);
        render::collectExtensionItems(world, renderer, {render::itemView(view)}, items);
        // models and textures still being read: a little later
        const auto now = std::chrono::steady_clock::now();
        if (waitingSince_ == std::chrono::steady_clock::time_point{}) waitingSince_ = now;
        bool loading = renderer.loadingAssets() > 0;
        for (const render::DrawItem& i : items) loading |= !renderer.materialTexturesAtLeast(i.material, 1024);  // (texture streaming)
        if (loading && now - waitingSince_ < std::chrono::seconds(60)) return;
        waitingSince_ = {};
        jobs_.pop_front();

        uint32_t resolution = 128;  // as sharp as the best quality level shows it
        for (const QualityLevel& q : settings.qualityLevels) resolution = std::max(resolution, q.reflectionProbeResolution);
        ReflectionProbeAsset picture;
        std::string error;
        if (!renderer.bakeReflectionProbe(view, items, scene, resolution, picture)) {
            error = "the renderer could not take the picture";
        } else {
            const fs::path file = fileOf(world, job.entity, probe->baked);
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            if (writeReflectionProbe(file, picture, &error)) {
                const bool fresh = probe->baked == 0;
                const AssetId id = context_->assets().ensure(file);
                // (at once, not read back: the next picture may show this one in what is shiny)
                AssetManager::instance().put<ReflectionProbeAsset>(id, std::make_shared<ReflectionProbeAsset>(std::move(picture)));
                if (probe->baked != id) {
                    probe->baked = id;
                    context_->markSceneChanged();
                }
                refreshFiles_ = refreshFiles_ || fresh;
                written_.insert(file.lexically_relative(context_->project().root).generic_string());
            }
        }
        if (!error.empty()) {
            logError("reflection probes: {}", error);
            problems_.push_back(error);
        }
        if (jobs_.empty()) finishJobs({});
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "reflection_probes_bake",
            .title = "Bake reflection probes",
            .description =
                "Takes the pictures of ReflectionProbe entities of the edited scene (what shiny surfaces in their boxes reflect) and saves them as .reflectionprobe files in "
                "Assets/Lighting; the probes' 'baked' field then points at them. Bake again after moving walls, furniture or lights. Entities marked Static are in the pictures; "
                "a scene without any has everything in them. Returns the files written. To make a probe: create an entity in the middle of a room, add "
                "MultiEngine.ReflectionProbe and set 'size' to the room's size. Save the scene afterwards.",
            .input = ToolSchema().integerArray("entities", "Ids of the probes to bake (default: every probe of the scene in the mode Baked)"),
            .timeoutSeconds = 300,
            .handler =
                [this](const ToolArgs& args, ToolCall& call) {
                    if (context_->playSession()) throw ToolError("play mode is running: stop it first (play_stop)");
                    if (!jobs_.empty()) throw ToolError("probes are being baked already: try again in a moment");
                    std::vector<EntityId> entities;
                    if (args.has("entities")) {
                        const ComponentId id = context_->registry().idOf(kReflectionProbeName);
                        for (const nlohmann::json& e : args.get("entities")) {
                            const EntityId entity = e.get<EntityId>();
                            if (!context_->editWorld().alive(entity) || !context_->editWorld().has(id, entity))
                                throw ToolError("entity " + std::to_string(entity) + " has no MultiEngine.ReflectionProbe component");
                            entities.push_back(entity);
                        }
                    } else {
                        entities = bakedProbes();
                    }
                    if (entities.empty()) throw ToolError("the scene has no reflection probe in the mode Baked (mode 0)");
                    reply_ = call.defer();
                    bake(entities, 2);
                    return ToolResult{};
                },
        });
    }

private:
    DecalEditor decals_;
    struct Job {
        EntityId entity = kInvalidEntity;
    };
    std::deque<Job> jobs_;
    LongWork work_{"Baking reflection probes"};
    std::chrono::steady_clock::time_point waitingSince_{};
    bool refreshFiles_ = false;
    std::set<std::string> written_;
    std::vector<std::string> problems_;
    ToolReply reply_;

    std::vector<EntityId> bakedProbes() const {
        std::vector<EntityId> out;
        World& world = context_->editWorld();
        const ComponentId id = context_->registry().idOf(kReflectionProbeName);
        if (id == kInvalidComponent) return out;
        for (EntityId e : world.entitiesWith(id))
            if (static_cast<const ReflectionProbe*>(world.get(id, e))->mode == static_cast<uint32_t>(ReflectionProbeMode::Baked)) out.push_back(e);
        return out;
    }

    void bake(const std::vector<EntityId>& entities, int passes) {
        written_.clear();
        problems_.clear();
        for (int pass = 0; pass < passes; ++pass)
            for (EntityId e : entities) jobs_.push_back({e});
    }

    // Its own file (a new name when it has none, or another probe of the scene has the same one: a copied entity).
    fs::path fileOf(World& world, EntityId e, AssetId current) const {
        const ComponentId id = context_->registry().idOf(kReflectionProbeName);
        std::error_code ec;
        if (const AssetInfo* info = current ? context_->assets().find(current) : nullptr) {
            bool shared = false;
            for (EntityId other : world.entitiesWith(id)) shared = shared || (other != e && static_cast<const ReflectionProbe*>(world.get(id, other))->baked == current);
            if (!shared) return info->path;
        }
        const fs::path scene = context_->sceneFile();
        const fs::path folder = context_->project().root / "Assets" / "Lighting" / (scene.empty() ? fs::path("Untitled") : scene.stem());
        std::string stem = "Reflection Probe";
        const ComponentId nameId = context_->registry().idOf(kNameName);
        if (const auto* name = nameId != kInvalidComponent ? static_cast<const Name*>(world.get(nameId, e)) : nullptr; name && name->text[0]) {
            stem.clear();
            for (const char c : std::string(name->text, strnlen(name->text, sizeof(name->text)))) stem += std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32 ? '_' : c;
        }
        fs::path file = folder / (stem + ".reflectionprobe");
        for (int i = 2; fs::exists(file, ec); ++i) file = folder / (stem + " " + std::to_string(i) + ".reflectionprobe");
        return file;
    }

    // The last one is done (reason: why the rest was given up).
    void finishJobs(const std::string& reason) {
        if (jobs_.empty() && written_.empty() && problems_.empty() && !reply_) return;
        jobs_.clear();
        waitingSince_ = {};
        if (std::exchange(refreshFiles_, false)) context_->refreshAssets();
        if (!written_.empty()) logInfo("reflection probes: {} baked", written_.size());
        if (reply_) {
            nlohmann::json result = {{"files", written_}};
            if (!problems_.empty()) result["problems"] = problems_;
            if (!reason.empty()) result["stopped"] = reason;
            reply_.finish(written_.empty() ? ToolResult::error(problems_.empty() ? "nothing was baked: " + reason : problems_.front()) : ToolResult::json(result));
            reply_ = {};
        }
        written_.clear();
        problems_.clear();
    }
};

}  // namespace

std::unique_ptr<EditorPackage> createRenderEditor() { return std::make_unique<ReflectionProbeEditor>(); }

}  // namespace me::editor
