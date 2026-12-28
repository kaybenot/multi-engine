// Editor part of package me.navigation: Project Settings > Navigation, the Navigation window (bake in the
// background, incremental, auto-bake, statistics), the navigation mesh in the scene view (polygons in the
// colors of their areas, tile borders, links, tiles out of date), inspector widgets and MCP tools.
#include <algorithm>
#include <bit>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>
#include <ImGuizmo.h>

#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/core/JobSystem.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/core/Math.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/I18n.h"
#include "me/editor/LongWork.h"
#include "me/editor/SceneTools.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/maps/MapCells.h"
#include "me/maps/Maps.h"
#include "me/navigation/NavMesh.h"
#include "me/navigation/NavMeshBuild.h"
#include "me/navigation/NavMeshFiles.h"
#include "me/navigation/NavQuery.h"
#include "me/navigation/NavWalkable.h"
#include "me/navigation/NavigationClient.h"
#include "me/navigation/NavigationComponents.h"
#include "me/navigation/NavigationSettings.h"
#include "me/navigation/NavigationSystem.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/replication/ServerHost.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/ProjectSettings.h"
#include "me/world/Builtins.h"
#include "me/world/WalkableGround.h"
#include "me/world/World.h"

namespace me::editor {

namespace {

namespace fs = std::filesystem;
constexpr const char* kPackageId = "me.navigation";
constexpr const char* kLinkToolId = "me.navigation.link";
constexpr const char* kWindowId = "Navigation";

ImU32 withAlpha(uint32_t rgba, uint32_t alpha) { return (rgba & 0x00FFFFFFu) | (alpha << 24); }

// What the edited scene's map is: where its navigation mesh goes.
struct Target {
    fs::path folder;
    std::string map;       // the map's name ("" = the scene alone)
    float mapCellSize = 0.0f;
    std::vector<std::string> otherScenes;  // the map's other scenes (relative), baked from disk
    std::string problem;   // why there is no target (unsaved scene)
};

class NavigationEditor final : public EditorPackage {
public:
    ~NavigationEditor() override { cancelBake(); }
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        // packages that place something where characters can walk (acoustic probes)
        setWalkableGroundSource([this] {
            refreshTarget();  // (another scene may have been opened in this frame)
            const int64_t stamp = target_.folder.empty() ? 0 : nav::navMeshStamp(target_.folder);
            if (stamp != loadedStamp_ || target_.folder != loadedFolder_) loadFromDisk(stamp);
            return WalkableGrounds{nav::walkableGrounds(display_), !stale_.empty()};
        });
    }
    void detach() override {
        setWalkableGroundSource({});
        cancelBake();
    }

    // ---------------------------------------------------------------- frame
    void update(float) override {
        finishBake();
        work_.running(baking());
        const auto now = std::chrono::steady_clock::now();
        const NavigationSettings& settings = context_->projectSettings().get<NavigationSettings>();
        const bool overlay = showMesh();
        // what the scene's map has on disk (baked elsewhere, by a tool, or the scene changed)
        if (now >= nextDiskCheck_) {
            nextDiskCheck_ = now + std::chrono::milliseconds(700);
            refreshTarget();
            const int64_t stamp = target_.folder.empty() ? 0 : nav::navMeshStamp(target_.folder);
            if (stamp != loadedStamp_ || target_.folder != loadedFolder_) loadFromDisk(stamp);
        }
        // out-of-date tiles (and auto-bake): hashes of the scene's tiles in the background, when what they are made
        // from changed. Asking that every few seconds (inputStamp) reads no geometry: the scene's triangles are
        // copied for the hashes (gather, on this thread) only after a change.
        if ((overlay || settings.bake.autoBake || windowVisible_) && !baking() && !hashing_ && now >= nextHashCheck_ && !target_.folder.empty() &&
            !context_->playSession()) {
            nextHashCheck_ = now + std::chrono::milliseconds(2000);
            const uint64_t stamp = inputStamp(settings);
            if (stamp != checkedStamp_) {
                checkedStamp_ = stamp;
                startHashCheck();
            } else if (settings.bake.autoBake && !stale_.empty() && autoBakedStamp_ != stamp) {
                // auto-bake: nothing changed since the last check (no edits for a moment) and something is stale
                autoBakedStamp_ = stamp;  // (once per input: a bake that fails is not started again and again)
                startBake();
            }
        }
        finishHashCheck(settings);
    }

    void onEvent(EditorEvent event) override {
        if (event == EditorEvent::SceneOpened || event == EditorEvent::SceneSaved || event == EditorEvent::FilesChanged)
            nextDiskCheck_ = std::chrono::steady_clock::time_point{};
    }

    void windows(std::vector<WindowEntry>& out) const override { out.push_back({kWindowId, tr("Tools"), tr("Navigation"), nullptr, false}); }

    void drawWindows() override {
        bool& open = context_->windowOpen(kWindowId);
        windowVisible_ = false;
        if (!open) return;
        if (ImGui::Begin((std::string(tr("Navigation")) + "###" + kWindowId).c_str(), &open)) {
            context_->undo().bindShared("projectSettings");  // agent types, areas, auto-bake: ProjectSettings/Navigation.json
            windowVisible_ = true;
            drawWindow();
        }
        ImGui::End();
    }

    void drawMenu(Menu menu) override {
        if (menu != Menu::Gizmos) return;
        bool on = showMesh();
        if (ImGui::MenuItem(tr("Show navigation mesh"), nullptr, &on)) setPref("showMesh", on);
    }

    // ---------------------------------------------------------------- inspector
    bool customizeField(const ComponentDesc& c, const FieldDesc& f, const uint8_t* data, FieldWidget& out) override {
        const NavigationSettings& s = context_->projectSettings().get<NavigationSettings>();
        auto agentTypes = [&] {
            names_.clear();
            for (const NavAgentType& a : s.agentTypes) names_.push_back(a.name);
            out.kind = FieldWidget::Kind::Enum;
            out.options.clear();
            for (const std::string& n : names_) out.options.push_back(n.c_str());
        };
        auto areas = [&] {
            areaNames_.clear();
            for (uint32_t i = 0; i < std::max<size_t>(s.areas.size(), 4); ++i) areaNames_.push_back(s.areaName(i));
            out.kind = FieldWidget::Kind::Enum;
            out.options.clear();
            for (const std::string& n : areaNames_) out.options.push_back(n.c_str());
        };
        if (c.name == kNavAgentName) {
            if (f.name == "agentType") {
                agentTypes();
                out.tooltip = TR_NOOP("Project Settings > Navigation > Agent types: its size decides which mesh it walks on.");
                return true;
            }
            if (f.name == "motion") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Direct"), TR_NOOP("CharacterController")};
                out.tooltip = TR_NOOP("Direct: the navigation system moves the Transform along the mesh (crowds, no physics).\nCharacterController: it sets CharacterController.move and physics moves the character.");
                return true;
            }
            if (f.name == "quality") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("None"), TR_NOOP("Separation"), TR_NOOP("Avoidance")};
                return true;
            }
            if (f.name == "autoTraverseLinks") {
                out.kind = FieldWidget::Kind::Checkbox;
                out.tooltip = TR_NOOP("Crosses NavLinks by itself in a straight line; off: waits on them until game code calls Navigation.CompleteLink.");
                return true;
            }
            if (f.name == "angularSpeed") {
                out.tooltip = TR_NOOP("Degrees per second.");
                return true;
            }
            if (f.name == "reserved") {
                out.kind = FieldWidget::Kind::Hidden;
                return true;
            }
        } else if (c.name == kNavAgentStateName || c.name == kNavDestinationName) {
            out.readOnly = c.name == kNavAgentStateName;
            if (f.name == "reserved") out.kind = FieldWidget::Kind::Hidden;
            if (f.name == "status") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Idle"), TR_NOOP("Pending"), TR_NOOP("Moving"), TR_NOOP("Arrived"), TR_NOOP("Failed"), TR_NOOP("OnLink")};
            }
            if (f.name == "mode") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Move"), TR_NOOP("Stop")};
            }
            return true;
        } else if (c.name == kNavModifierName || c.name == kNavObstacleName) {
            if (f.name == "shape") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Box"), TR_NOOP("Cylinder")};
                return true;
            }
            if (f.name == "area") {
                areas();
                return true;
            }
            if (f.name == "mode") {
                out.kind = FieldWidget::Kind::Enum;
                out.options = {TR_NOOP("Area"), TR_NOOP("Cut")};
                out.tooltip = TR_NOOP("Area: the mesh inside gets the area. Cut: no mesh inside.");
                return true;
            }
            if (f.name == "carve") {
                out.kind = FieldWidget::Kind::Checkbox;
                out.tooltip = TR_NOOP("Cut out of the mesh at run time (tiles around it are rebuilt); off: agents only avoid it.");
                return true;
            }
            if (f.name == "size") {
                out.tooltip = TR_NOOP("Box: full size. Cylinder: X = diameter, Y = height. Transform.scale applies.");
                return true;
            }
        } else if (c.name == kNavLinkName) {
            if (f.name == "area") {
                areas();
                return true;
            }
            if (f.name == "bidirectional" || f.name == "autoTraverse") {
                out.kind = FieldWidget::Kind::Checkbox;
                return true;
            }
            if (f.name == "start" || f.name == "end") {
                out.tooltip = TR_NOOP("Relative to the entity (turned and moved with it). Both ends must be near the mesh.");
                return true;
            }
        }
        return false;
    }

    bool drawComponentExtras(World& world, EntityId e, const ComponentDesc& c) override {
        if (c.name == kNavAgentName) {
            const NavAgent* a = world.get<NavAgent>(e);
            const ComponentId cc = world.registry().idOf("MultiEngine.CharacterController");
            if (a && a->motion == static_cast<uint32_t>(NavMotion::CharacterController) && (cc == kInvalidComponent || !world.has(cc, e)))
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a CharacterController (or use Direct)."));
        }
        if ((c.name == kNavModifierName || c.name == kNavLinkName) && !world.get<Transform>(e))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Needs a Transform."));
        return false;
    }

    // ---------------------------------------------------------------- project settings
    std::vector<std::string> settingsPages() const override { return {"Navigation"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Navigation") return false;
        NavigationSettings s = settings.get<NavigationSettings>();
        bool changed = drawSettings(s);
        if (changed) settings.set(s);
        return changed;
    }

    // ---------------------------------------------------------------- scene view
    void registerPaletteTools(ScenePalette& palette) override {
        PaletteTool t;
        t.id = kLinkToolId;
        t.group = TR_NOOP("Navigation");
        t.label = TR_NOOP("Link ends");
        t.tooltip = TR_NOOP("Drag the start and the end of the selected NavLink (Shift: up and down). A click on an end picks this tool too.");
        t.icon = ui::Icon::Link;
        t.available = [this] {
            if (context_->playSession()) return false;
            const World& world = context_->editWorld();
            const EntityId e = context_->selectedEntity();
            return e != kInvalidEntity && world.alive(e) && world.get<NavLink>(e) && world.get<Transform>(e);
        };
        t.unavailableHint = TR_NOOP("Select an entity with a NavLink.");
        t.deactivate = [this] { endDrag(); };
        t.scene = [this](SceneToolInput& view) { linkEnds(view); };
        palette.add(std::move(t));
    }

    // The ends are also shown while a transform tool is active: pressing on one picks the Link ends tool and drags it.
    void sceneTool(SceneToolInput& view) override {
        if (!view.transformToolActive() || ImGuizmo::IsUsing()) return;
        linkEnds(view);
        if (dragging_ >= 0) context_->scenePalette()->activate(kLinkToolId);
    }

    // Handles of the selected NavLink: drag its start or end (on a horizontal plane; Shift: up and down).
    void linkEnds(SceneToolInput& view) {
        if (view.playing || !view.world || view.selected == kInvalidEntity || !view.world->alive(view.selected)) {
            endDrag();
            return;
        }
        NavLink* link = view.world->get<NavLink>(view.selected);
        Transform* t = view.world->get<Transform>(view.selected);
        if (!link || !t) {
            endDrag();
            return;
        }
        const Quat rot = normalize(t->rotation);
        const Vec3 ends[2] = {t->position + rotate(rot, link->start), t->position + rotate(rot, link->end)};
        int hover = -1;
        ImVec2 screen[2];
        bool visible[2];
        for (int k = 0; k < 2; ++k) {
            visible[k] = view.project(ends[k], screen[k]);
            const float dx = screen[k].x - view.mouse.x, dy = screen[k].y - view.mouse.y;
            if (visible[k] && view.hovered && dx * dx + dy * dy < 81.0f) hover = k;
        }
        if (hover >= 0 || dragging_ >= 0) {
            view.captureMouse = true;
            view.hideGizmo = true;
        }
        if (dragging_ < 0 && hover >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            dragging_ = hover;
            dragY_ = ends[hover].y;
            context_->holdUndoStep(true);
        }
        if (dragging_ >= 0) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                endDrag();
            } else {
                Vec3 p = ends[dragging_];
                if (ImGui::GetIO().KeyShift) {
                    p.y -= ImGui::GetIO().MouseDelta.y * 0.02f;  // up and down
                    dragY_ = p.y;
                } else if (std::abs(view.rayDirection.y) > 1e-4f) {
                    const float along = (dragY_ - view.rayOrigin.y) / view.rayDirection.y;
                    if (along > 0.0f) p = view.rayOrigin + view.rayDirection * along;
                }
                (dragging_ == 0 ? link->start : link->end) = rotate(conjugate(rot), p - t->position);
                context_->markSceneChanged();
            }
        }
        for (int k = 0; k < 2; ++k) {
            if (!visible[k]) continue;
            const bool hot = k == hover || k == dragging_;
            const ImU32 c = hot ? ui::overlayColor(ui::Hue::Yellow) : ui::overlayColor(ui::Hue::Cyan);
            view.draw->AddCircleFilled(screen[k], hot ? 7.0f : 5.5f, c);
            view.draw->AddText(ImVec2(screen[k].x + 8.0f, screen[k].y - 7.0f), c, k == 0 ? tr("start") : tr("end"));
        }
    }
    void endDrag() {
        if (dragging_ < 0) return;
        dragging_ = -1;
        context_->holdUndoStep(false);
    }

    void drawSceneOverlay(const SceneOverlay& view) override;
    void onPlayStopped() override { clientMesh_ = ClientMesh{}; }

    // ---------------------------------------------------------------- tools
    void registerTools(ToolRegistry& tools) override;

private:
    // ---------------------------------------------------------------- preferences
    bool pref(const char* key, bool fallback) const {
        const auto& s = context_->packageSettings(kPackageId);
        return s.is_object() ? s.value(key, fallback) : fallback;
    }
    void setPref(const char* key, bool value) {
        context_->packageSettings(kPackageId)[key] = value;
        context_->saveEditorSettings();
    }
    bool showMesh() const { return pref("showMesh", true); }

    // ---------------------------------------------------------------- the scene's map
    void refreshTarget() {
        Target t;
        const fs::path scene = context_->sceneFile();
        if (scene.empty()) {
            t.problem = tr("Save the scene first: its navigation mesh is kept next to its map (or scene) file.");
            target_ = std::move(t);
            return;
        }
        const Project& project = context_->project();
        MapRegistry maps;
        maps.load(context_->projectSettings(), context_->assets(), project.startupScene);
        const fs::path normal = scene.lexically_normal();
        for (const MapDefinition& m : maps.maps()) {
            bool match = !m.cells.empty() && (project.root / pathFromUtf8(m.cells)).lexically_normal() == normal;
            std::vector<std::string> others;
            for (const std::string& s : m.scenes) {
                if ((project.root / pathFromUtf8(s)).lexically_normal() == normal) match = true;
                else others.push_back(s);
            }
            if (!match) continue;
            t.folder = nav::navMeshFolder(m, context_->assets());
            t.map = m.name;
            t.mapCellSize = m.streaming.enabled ? m.streaming.cellSize : 0.0f;
            t.otherScenes = std::move(others);
            break;
        }
        if (t.folder.empty()) t.folder = nav::navMeshFolderOf(scene);
        target_ = std::move(t);
    }

    void loadFromDisk(int64_t stamp) {
        loadedStamp_ = stamp;
        loadedFolder_ = target_.folder;
        display_.reset();
        debug_.clear();
        baked_ = nav::NavMeshBake{};
        stale_.clear();
        checkedStamp_ = 0;  // another mesh: its tiles are compared with the scene again
        if (!stamp) return;
        std::string error;
        if (!nav::readNavMeshFolder(target_.folder, baked_, false, &error)) {
            loadError_ = error;
            return;
        }
        loadError_.clear();
        setDisplay(baked_);
    }

    void setDisplay(const nav::NavMeshBake& bake) {
        std::string error;
        display_ = nav::createNavMeshSet(bake, &error);
        debug_.clear();
        if (!display_) {
            loadError_ = error;
            return;
        }
        display_->folder = target_.folder;  // (what the bake does not hold, like the graph of long paths, is read from there)
        for (const nav::LoadedAgentMesh& a : display_->agents) debug_.push_back(nav::debugMesh(*a.mesh));
    }

    // What the tiles' hashes are made from, as one number, without reading any geometry (nav::bakeInputStamp),
    // with where the mesh goes and the map's other scenes (when their files were written): the same stamp as at
    // the last check, the same tiles out of date.
    uint64_t inputStamp(const NavigationSettings& settings) {
        uint64_t h = nav::bakeInputStamp(context_->editWorld(), settings, &context_->assets());
        const auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
        mix(static_cast<uint64_t>(fs::hash_value(target_.folder)));
        mix(static_cast<uint64_t>(std::hash<float>{}(target_.mapCellSize)));
        for (const std::string& rel : target_.otherScenes) {
            std::error_code ec;
            const auto written = fs::last_write_time(context_->project().root / pathFromUtf8(rel), ec);
            mix(static_cast<uint64_t>(std::hash<std::string>{}(rel)));
            mix(ec ? 0ull : static_cast<uint64_t>(written.time_since_epoch().count()));
        }
        return h;
    }

    // Everything the bake needs, copied on the main thread.
    nav::BakeInput gather() {
        const NavigationSettings& settings = context_->projectSettings().get<NavigationSettings>();
        nav::BakeInput in = nav::gatherBakeInput(context_->editWorld(), settings, &context_->assets());
        in.mapCellSize = target_.mapCellSize;
        // the map's other scenes, as they are on disk
        for (const std::string& rel : target_.otherScenes) {
            nlohmann::json scene;
            std::string error;
            if (!scene::readJson(context_->project().root / pathFromUtf8(rel), scene, &error)) {
                in.notes.push_back(rel + ": " + error);
                continue;
            }
            World other(context_->registry());
            scene::loadWorld(other, scene, nullptr, nullptr, true);
            nav::BakeInput part = nav::gatherBakeInput(other, settings, &context_->assets());
            for (auto& m : part.meshes) in.meshes.push_back(std::move(m));
            for (auto& h : part.heightFields) in.heightFields.push_back(std::move(h));
            for (auto& v : part.volumes) in.volumes.push_back(v);
            for (auto& l : part.links) in.links.push_back(l);
            for (auto& w : part.waters) in.waters.push_back(w);
            for (auto& p : part.placed) in.placed.push_back(std::move(p));
            in.bounds.add(part.bounds);
            in.skippedNotStatic += part.skippedNotStatic;
        }
        return in;
    }

    // ---------------------------------------------------------------- bake
    struct BakeJob {
        JobSystem::Handle work;  // a Background job of the process's job system
        nav::BakeProgress progress;
        nav::NavMeshBake result;
        std::vector<std::string> warnings, notes;
        std::string error;
        fs::path folder;
        std::atomic<bool> done{false};
        bool ok = false;
        std::chrono::steady_clock::time_point started;
        std::vector<ToolReply> waiting;  // MCP calls waiting for it (bake_navmesh)
    };
    bool baking() const { return job_ != nullptr; }

    bool startBake(std::string* why = nullptr) {
        if (baking()) {
            if (why) *why = "a bake is already running";
            return false;
        }
        refreshTarget();
        if (target_.folder.empty()) {
            if (why) *why = target_.problem;
            return false;
        }
        auto job = std::make_unique<BakeJob>();
        job->folder = target_.folder;
        job->started = std::chrono::steady_clock::now();
        auto input = std::make_shared<nav::BakeInput>(gather());
        job->notes = input->notes;
        BakeJob* j = job.get();
        j->work = JobSystem::instance().run([j, input] {
            nav::NavMeshBake previous;
            std::string ignored;
            const bool hasPrevious = nav::readNavMeshFolder(j->folder, previous, true, &ignored);
            if (!nav::bakeNavMesh(*input, hasPrevious ? &previous : nullptr, j->result, &j->progress, {}, &j->warnings)) {
                j->error = "cancelled";
            } else if (!nav::writeNavMeshFolder(j->folder, j->result, &j->error)) {
            } else {
                j->ok = true;
            }
            j->done = true;
        }, JobSystem::Priority::Background);
        job_ = std::move(job);
        lastBakeSummary_.clear();
        return true;
    }

    void cancelBake() {
        if (!job_) return;
        job_->progress.cancel = true;
        JobSystem::instance().wait(job_->work);
        for (ToolReply& r : job_->waiting) r.finish(ToolResult::error("The bake was cancelled."));
        job_.reset();
    }

    void finishBake() {
        if (!job_ || !job_->done) return;
        JobSystem::instance().wait(job_->work);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - job_->started).count();
        nlohmann::json report;
        if (job_->ok) {
            lastBakeSummary_ = trf("Baked in {:.1f} s: {} tiles built, {} unchanged.", seconds, job_->progress.tilesBuilt.load(), job_->progress.tilesKept.load());
            logInfo("navigation: {} ({})", lastBakeSummary_, job_->folder.string());
            baked_ = std::move(job_->result);
            loadedStamp_ = nav::navMeshStamp(job_->folder);
            loadedFolder_ = job_->folder;
            setDisplay(baked_);
            stale_.clear();
            report = status();
            report["built"] = job_->progress.tilesBuilt.load();
            report["kept"] = job_->progress.tilesKept.load();
            report["seconds"] = seconds;
        } else {
            lastBakeSummary_ = trf("Bake failed: {}", job_->error);
            logError("navigation: {}", lastBakeSummary_);
        }
        for (const std::string& w : job_->warnings) logWarn("navigation: {}", w);
        bakeNotes_ = job_->notes;
        bakeNotes_.insert(bakeNotes_.end(), job_->warnings.begin(), job_->warnings.end());
        for (ToolReply& r : job_->waiting) r.finish(job_->ok ? ToolResult::json(report) : ToolResult::error(lastBakeSummary_));
        job_.reset();
    }

    // ---------------------------------------------------------------- out-of-date tiles
    struct HashJob {
        JobSystem::Handle work;  // a Background job of the process's job system
        std::vector<std::vector<nav::TileHash>> hashes;  // per agent type
        std::vector<std::string> notes;
        std::atomic<bool> done{false};
        ~HashJob() {  // closing the editor (or the project) while it runs: wait for it
            JobSystem::instance().wait(work);
        }
    };
    void startHashCheck() {
        auto job = std::make_unique<HashJob>();
        auto input = std::make_shared<nav::BakeInput>(gather());
        job->notes = input->notes;
        HashJob* j = job.get();
        j->work = JobSystem::instance().run([j, input] {
            for (uint32_t a = 0; a < input->settings.agentTypes.size(); ++a) j->hashes.push_back(nav::tileHashes(*input, a));
            j->done = true;
        }, JobSystem::Priority::Background);
        hashJob_ = std::move(job);
        hashing_ = true;
    }
    void finishHashCheck(const NavigationSettings& settings) {
        if (!hashJob_ || !hashJob_->done) return;
        JobSystem::instance().wait(hashJob_->work);
        // a tile is stale when its hash differs from the baked one, when it is new, or when it was baked and is gone
        std::vector<std::pair<int32_t, int32_t>> stale;
        uint64_t fingerprint = 1469598103934665603ull;
        for (size_t a = 0; a < hashJob_->hashes.size(); ++a) {
            const nav::AgentMesh* baked = a < settings.agentTypes.size() ? baked_.find(settings.agentTypes[a].name) : nullptr;
            std::unordered_set<uint64_t> seen;
            for (const nav::TileHash& h : hashJob_->hashes[a]) {
                fingerprint = (fingerprint ^ h.hash) * 1099511628211ull;
                seen.insert(nav::tileKey(h.x, h.z));
                const nav::TileData* t = baked ? baked->find(h.x, h.z) : nullptr;
                if (!t || t->hash != h.hash) stale.emplace_back(h.x, h.z);
            }
            if (baked)
                for (const nav::TileData& t : baked->tiles)
                    if (!seen.count(nav::tileKey(t.x, t.z))) stale.emplace_back(t.x, t.z);
        }
        std::sort(stale.begin(), stale.end());
        stale.erase(std::unique(stale.begin(), stale.end()), stale.end());
        stale_ = std::move(stale);
        notes_ = hashJob_->notes;
        hashJob_.reset();
        hashing_ = false;
        // auto-bake: the scene did not change since the last check (no edits for a moment) and something is stale
        if (settings.bake.autoBake && !stale_.empty() && fingerprint == lastFingerprint_ && !baking()) {
            autoBakedStamp_ = checkedStamp_;
            startBake();
        }
        lastFingerprint_ = fingerprint;
    }

    nlohmann::json status() const {
        nlohmann::json agents = nlohmann::json::array();
        if (display_)
            for (const nav::LoadedAgentMesh& a : display_->agents) {
                const auto graph = display_->hierarchyOf(a.type.name);
                agents.push_back({{"agentType", a.type.name},
                                  {"tiles", a.tiles},
                                  {"polygons", a.polygons},
                                  {"bytes", a.bytes},
                                  {"graphPortals", graph ? graph->nodes.size() : 0},
                                  {"graphBytes", graph ? graph->bytes() : 0}});
            }
        // play mode: what the navigation systems of the server's instances say (agents, paths, ms per tick)
        nlohmann::json play = nlohmann::json::array();
        if (PlaySession* session = context_->playSession())
            for (const auto& instance : session->server().instances())
                if (const NavigationSystem* system = instance->findSystem<NavigationSystem>()) {
                    nlohmann::json described = nlohmann::json::object();
                    system->describe(described);
                    nlohmann::json entry{{"instance", instance->name()}};
                    for (const auto& v : described["navigation"]["values"]) entry[v[0].get<std::string>()] = v[1];
                    play.push_back(std::move(entry));
                }
        return {{"map", target_.map},
                {"folder", target_.folder.empty() ? std::string() : fs::relative(target_.folder, context_->project().root).generic_string()},
                {"baked", display_ != nullptr},
                {"baking", baking()},
                {"progress", job_ ? nlohmann::json{{"done", job_->progress.tilesDone.load()}, {"total", job_->progress.tilesTotal.load()}} : nlohmann::json()},
                {"outOfDateTiles", stale_.size()},
                {"agentTypes", agents},
                {"playInstances", play},
                {"notes", notes_}};
    }

    // ---------------------------------------------------------------- UI
    void drawWindow();
    bool drawSettings(NavigationSettings& s);

    Target target_;
    fs::path loadedFolder_;
    int64_t loadedStamp_ = -1;
    nav::NavMeshBake baked_;                 // what is on disk (tile hashes)
    std::shared_ptr<nav::NavMeshSet> display_;
    std::vector<nav::DebugMesh> debug_;      // per agent type of display_
    std::string loadError_;
    std::unique_ptr<BakeJob> job_;
    LongWork work_{"Baking the navigation mesh"};
    std::unique_ptr<HashJob> hashJob_;
    bool hashing_ = false;
    uint64_t lastFingerprint_ = 0;
    uint64_t checkedStamp_ = 0;    // inputStamp() of the last check of the tiles' hashes (0: check again)
    uint64_t autoBakedStamp_ = 0;  // inputStamp() auto-bake last started a bake for
    std::vector<std::pair<int32_t, int32_t>> stale_;
    std::vector<std::string> notes_, bakeNotes_;
    std::string lastBakeSummary_;
    std::chrono::steady_clock::time_point nextDiskCheck_{}, nextHashCheck_{};
    bool windowVisible_ = false;
    int overlayAgent_ = 0;
    // play mode: the scene view's overlay of agents and of a streaming client's tiles
    static Vec3 viewEye(const SceneOverlay& view);
    void drawMesh(const SceneOverlay& view, const nav::DebugMesh& mesh, Vec3 eye, const std::vector<std::pair<int32_t, int32_t>>* stale);
    const nav::DebugMesh* drawPlayMode(const SceneOverlay& view, Vec3 eye);
    void drawAgents(const SceneOverlay& view, const NavigationSystem& system, Vec3 eye);
    struct ClientMesh {
        const nav::LoadedAgentMesh* source = nullptr;  // (compared, never read: reset when play mode stops)
        uint32_t tiles = 0;
        uint64_t bytes = 0;
        nav::DebugMesh debug;
    };
    ClientMesh clientMesh_;
    int dragging_ = -1;  // the NavLink end being dragged (0 start, 1 end)
    float dragY_ = 0.0f;
    std::vector<std::string> names_, areaNames_;  // what enum options point into
};

// ---------------------------------------------------------------- window

void NavigationEditor::drawWindow() {
    NavigationSettings settings = context_->projectSettings().get<NavigationSettings>();
    if (!target_.problem.empty()) {
        ImGui::TextWrapped("%s", target_.problem.c_str());
        return;
    }
    ImGui::TextDisabled("%s", target_.map.empty() ? tr("Scene (no map)") : trf("Map {}", target_.map).c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", fs::relative(target_.folder, context_->project().root).generic_string().c_str());

    // bake
    if (baking()) {
        const uint32_t total = std::max(1u, job_->progress.tilesTotal.load()), done = job_->progress.tilesDone.load();
        char text[64];
        std::snprintf(text, sizeof(text), "%u / %u", done, total);
        ImGui::ProgressBar(static_cast<float>(done) / static_cast<float>(total), ImVec2(-80.0f, 0), text);
        ImGui::SameLine();
        if (ui::button(tr("Cancel"))) cancelBake();
    } else {
        ImGui::BeginDisabled(context_->playSession() != nullptr);
        if (ui::button(tr("Bake"), ui::Icon::None, nullptr, false, 120)) {
            std::string why;
            if (!startBake(&why)) lastBakeSummary_ = why;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("Builds the tiles whose geometry or settings changed since the last bake, in the background."));
        ImGui::SameLine();
        bool autoBake = settings.bake.autoBake;
        if (ImGui::Checkbox(tr("Auto-bake"), &autoBake)) {
            NavigationSettings changed = settings;
            changed.bake.autoBake = autoBake;
            context_->projectSettings().set(changed);
            context_->saveProjectSettings();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Bakes the changed tiles a moment after the scene stops changing."));
    }
    if (!lastBakeSummary_.empty()) ImGui::TextWrapped("%s", lastBakeSummary_.c_str());
    if (!stale_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", trf("{} tiles out of date", stale_.size()).c_str());
    for (const std::string& n : notes_) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", n.c_str());
    if (!loadError_.empty() && !display_) ImGui::TextDisabled("%s", loadError_.c_str());

    // statistics
    ImGui::SeparatorText(tr("Navigation mesh"));
    if (!display_) {
        ImGui::TextDisabled("%s", tr("Not baked yet."));
    } else if (ImGui::BeginTable("##agents", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn(tr("Agent type"));
        ImGui::TableSetupColumn(tr("Tiles"));
        ImGui::TableSetupColumn(tr("Polygons"));
        ImGui::TableSetupColumn(tr("Memory"));
        ImGui::TableHeadersRow();
        for (const nav::LoadedAgentMesh& a : display_->agents) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(a.type.name.c_str());
            if (settings.findAgentType(a.type.name) < 0) {
                ImGui::SameLine();
                ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("(not in the settings)"));
            }
            ImGui::TableNextColumn();
            ImGui::Text("%u", a.tiles);
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(a.polygons));
            ImGui::TableNextColumn();
            ImGui::Text("%.2f MB", static_cast<double>(a.bytes) / (1024.0 * 1024.0));
        }
        ImGui::EndTable();
    }

    // the overlay
    ImGui::SeparatorText(tr("Scene view"));
    ::me::editor::UndoService::Ignore viewOptions;  // how the Scene view shows navigation: not undone
    bool on = showMesh();
    if (ImGui::Checkbox(tr("Show navigation mesh"), &on)) setPref("showMesh", on);
    bool tiles = pref("showTiles", false);
    if (ImGui::Checkbox(tr("Tile borders"), &tiles)) setPref("showTiles", tiles);
    bool agentsOn = pref("showAgents", true);
    if (ImGui::Checkbox(tr("Agents in play mode"), &agentsOn)) setPref("showAgents", agentsOn);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The server's world: agents in the colors of their status; the selected one's path, corners and velocities (yellow: wanted, green: after avoiding others). A client's world of a streaming map: the tiles that client has."));
    if (display_ && display_->agents.size() > 1) {
        std::vector<const char*> agents;
        for (const nav::LoadedAgentMesh& a : display_->agents) agents.push_back(a.type.name.c_str());
        overlayAgent_ = std::clamp(overlayAgent_, 0, static_cast<int>(agents.size()) - 1);
        ImGui::Combo(tr("Agent type"), &overlayAgent_, agents.data(), static_cast<int>(agents.size()));
    }
    ImGui::Spacing();
    ImGui::TextDisabled("%s", tr("Agent types, areas and bake settings: Project Settings > Navigation."));
}

bool NavigationEditor::drawSettings(NavigationSettings& s) {
    bool changed = false;
    ImGui::TextWrapped("%s", tr("Agent types (one navigation mesh each), areas and how meshes are baked. Bake again after changing them (Window > Tools > Navigation)."));

    ImGui::SeparatorText(tr("Agent types"));
    int remove = -1;
    for (size_t i = 0; i < s.agentTypes.size(); ++i) {
        NavAgentType& a = s.agentTypes[i];
        ImGui::PushID(static_cast<int>(i));
        char name[64];
        std::snprintf(name, sizeof(name), "%s", a.name.c_str());
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::InputText("##name", name, sizeof(name))) {
            a.name = name;
            changed = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        changed |= ImGui::DragFloat("##radius", &a.radius, 0.01f, 0.01f, 10000.0f, "r %.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Radius (m)"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70.0f);
        changed |= ImGui::DragFloat("##height", &a.height, 0.01f, 0.02f, 10000.0f, "h %.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Height (m)"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80.0f);
        changed |= ImGui::DragFloat("##climb", &a.maxClimb, 0.01f, 0.0f, a.height, "step %.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Highest step it walks up (m)"));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80.0f);
        float degrees = a.maxSlope * 180.0f / 3.14159265f;
        if (ImGui::DragFloat("##slope", &degrees, 0.5f, 0.0f, 89.0f, "%.0f°")) {
            a.maxSlope = degrees * 3.14159265f / 180.0f;
            changed = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Steepest walkable slope"));
        ImGui::SameLine();
        changed |= ImGui::Checkbox(tr("Swims"), &a.swim);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Walks on the surface of deep water (area Water) instead of around it."));
        ImGui::SameLine();
        ImGui::BeginDisabled(s.agentTypes.size() <= 1);
        if (ui::smallButton("x")) remove = static_cast<int>(i);
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (remove >= 0) {
        s.agentTypes.erase(s.agentTypes.begin() + remove);
        changed = true;
    }
    ImGui::BeginDisabled(s.agentTypes.size() >= NavigationSettings::kMaxAgentTypes);
    if (ui::button(tr("Add agent type"))) {
        NavAgentType a;
        a.name = "Agent" + std::to_string(s.agentTypes.size());
        s.agentTypes.push_back(a);
        changed = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ui::button(tr("Humanoid from the CharacterController"))) {
        s.agentTypes[0] = NavAgentType{};  // the defaults are the CharacterController's
        changed = true;
    }

    ImGui::SeparatorText(tr("Areas"));
    ImGui::TextDisabled("%s", tr("Cost: how much walking a meter of it counts (paths prefer cheap areas). C#: NavAreas.<Name>."));
    for (size_t i = 0; i < s.areas.size(); ++i) {
        NavArea& a = s.areas[i];
        ImGui::PushID(1000 + static_cast<int>(i));
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%2zu", i);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        if (i < 4) {
            ImGui::TextUnformatted(s.areaName(static_cast<uint32_t>(i)).c_str());
        } else {
            char name[64];
            std::snprintf(name, sizeof(name), "%s", a.name.c_str());
            if (ImGui::InputTextWithHint("##name", tr("(unused)"), name, sizeof(name))) {
                a.name = name;
                changed = true;
            }
        }
        ImGui::SameLine(220.0f);
        if (i != kNavAreaNotWalkable) {
            ImGui::SetNextItemWidth(80.0f);
            changed |= ImGui::DragFloat("##cost", &a.cost, 0.05f, 0.01f, 10000.0f, "%.2f");
            ImGui::SameLine();
        }
        ImVec4 color = ImGui::ColorConvertU32ToFloat4(s.areaColor(static_cast<uint32_t>(i)));
        if (ImGui::ColorEdit3("##color", &color.x, ImGuiColorEditFlags_NoInputs)) {
            a.color = ImGui::ColorConvertFloat4ToU32(color) | 0xFF000000u;
            changed = true;
        }
        ImGui::PopID();
    }
    ImGui::BeginDisabled(s.areas.size() >= NavigationSettings::kMaxAreas);
    if (ui::button(tr("Add area"))) {
        s.areas.push_back({"Area" + std::to_string(s.areas.size()), 1.0f, 0});
        changed = true;
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText(tr("Bake"));
    NavBakeSettings& b = s.bake;
    changed |= ui::dragFloat(tr("Voxel size (m)"), &b.cellSize, 0.005f, 0.05f, 2.0f, "%.3f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Smaller: more exact edges, slower bakes. About half the agent's radius."));
    changed |= ui::dragFloat(tr("Voxel height (m)"), &b.cellHeight, 0.005f, 0.02f, 1.0f, "%.3f");
    changed |= ui::dragFloat(tr("Tile size (m)"), &b.tileSize, 1.0f, 4.0f, 256.0f, "%.0f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Streaming maps: a cell of the map should hold a whole number of tiles (256 m = 8 x 32 m)."));
    changed |= ui::dragFloat(tr("Smallest island (m²)"), &b.minRegionArea, 0.1f, 0.0f, 10000.0f, "%.1f");
    changed |= ui::dragFloat(tr("Edge error (voxels)"), &b.maxSimplificationError, 0.05f, 0.1f, 10.0f, "%.2f");
    changed |= ui::dragFloat(tr("Detail sampling (voxels)"), &b.detailSampleDistance, 0.1f, 0.0f, 64.0f, "%.1f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How closely the mesh follows the ground's height (0: no detail mesh)."));
    {
        // the collision layers of Project Settings > Physics, by name (package me.physics is optional: read as JSON)
        std::vector<std::string> layers;
        if (const nlohmann::json* physics = context_->projectSettings().findSection("Physics"); physics && physics->is_object())
            for (const nlohmann::json& n : physics->value("layers", nlohmann::json::array())) layers.push_back(n.is_string() ? n.get<std::string>() : std::string());
        if (layers.empty()) layers.push_back("Default");
        auto layerName = [&](uint32_t i) { return i < layers.size() && !layers[i].empty() ? layers[i] : "Layer " + std::to_string(i); };
        if (ImGui::BeginCombo(tr("Collision layers"), b.physicsLayers == ~0u ? tr("Everything") : trf("{} layers", std::popcount(b.physicsLayers)).c_str())) {
            for (uint32_t i = 0; i < layers.size(); ++i) {
                bool layerOn = (b.physicsLayers >> i & 1u) != 0;
                if (ImGui::Checkbox(layerName(i).c_str(), &layerOn)) {
                    b.physicsLayers = layerOn ? b.physicsLayers | (1u << i) : b.physicsLayers & ~(1u << i);
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Colliders on these layers are walked on (and walked around)."));
    }

    ImGui::SeparatorText(tr("Run time"));
    NavRuntimeSettings& r = s.runtime;
    auto dragU32 = [&](const char* label, uint32_t& v, int lo, int hi, const char* tip) {
        int i = static_cast<int>(v);
        if (ImGui::DragInt(label, &i, 1.0f, lo, hi)) {
            v = static_cast<uint32_t>(std::clamp(i, lo, hi));
            changed = true;
        }
        if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    dragU32(tr("A* nodes per tick"), r.nodesPerTick, 64, 1 << 30, tr("Path finding of an instance per tick, for all requests together (a fixed budget)."));
    dragU32(tr("Searches at once"), r.querySlots, 1, 1 << 16, tr("Paths computed side by side; more requests wait in a queue."));
    dragU32(tr("Search size (nodes)"), r.maxSearchNodes, 128, 65535, tr("Longer paths are planned over tiles first."));
    dragU32(tr("Tile rebuilds per tick"), r.tileRebuildsPerTick, 1, 1 << 16, tr("Around carving obstacles."));
    dragU32(tr("Shared target (agents)"), r.sharedTargetAgents, 0, 100000, tr("This many agents going to one place share a flow field (0: never)."));
    changed |= ui::dragFloat(tr("Flow field radius (m)"), &r.flowFieldRadius, 1.0f, 10.0f, 5000.0f, "%.0f");
    changed |= ui::dragFloat(tr("Long path distance (m)"), &r.longPathDistance, 1.0f, 0.0f, 100000.0f, "%.0f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Longer paths (straight line) are planned over the graph of tiles first, then searched exactly a few tiles at a time (0: never)."));
    changed |= ImGui::Checkbox(tr("Make tiles while playing"), &r.liveTiles);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The server makes the mesh in the background where terrain is generated around players, and again where game code changes the ground."));
    ImGui::BeginDisabled(!r.liveTiles);
    changed |= ui::dragFloat(tr("Mesh around players (m)"), &r.liveDistance, 1.0f, 0.0f, 100000.0f, "%.0f");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("On generated terrain: how far around players and Terrain Anchors there is a mesh. Four times as many tiles for twice the distance."));
    ImGui::EndDisabled();
    changed |= ImGui::Checkbox(tr("Navigation mesh on clients"), &r.clientNavMesh);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Clients load the mesh too: Navigation queries in client code (a path preview), debugging. Agents always run on the server."));
    ImGui::Spacing();
    if (ui::button(tr("Reset to defaults"))) {
        s = NavigationSettings{};
        changed = true;
    }
    return changed;
}

// ---------------------------------------------------------------- scene view

void NavigationEditor::drawSceneOverlay(const SceneOverlay& view) {
    if (!view.world) return;
    const NavigationSettings& settings = context_->projectSettings().get<NavigationSettings>();
    // gizmos of the selected NavLink / NavModifier
    if (view.selected != kInvalidEntity && view.world->alive(view.selected)) {
        const Transform* t = view.world->get<Transform>(view.selected);
        if (t) {
            const Quat rot = normalize(t->rotation);
            if (const NavLink* l = view.world->get<NavLink>(view.selected)) {
                const Vec3 a = t->position + rotate(rot, l->start), b = t->position + rotate(rot, l->end);
                const ImU32 c = ui::overlayColor(ui::Hue::Cyan);
                Vec3 prev = a;
                for (int i = 1; i <= 12; ++i) {  // an arc
                    const float f = static_cast<float>(i) / 12.0f;
                    const Vec3 p = a + (b - a) * f + Vec3{0.0f, std::sin(f * 3.14159f) * 0.8f, 0.0f};
                    view.line(prev, p, c, 2.0f);
                    prev = p;
                }
                ImVec2 sa, sb;
                if (view.project(a, sa)) view.draw->AddCircleFilled(sa, 5.0f, c);
                if (view.project(b, sb)) view.draw->AddCircle(sb, 6.0f, c, 0, 2.0f);
            }
            auto volume = [&](uint32_t shape, Vec3 size, ImU32 color) {
                const Vec3 s{size.x * t->scale.x, size.y * t->scale.y, size.z * t->scale.z};
                if (shape == static_cast<uint32_t>(NavShape::Cylinder)) {
                    const float r = 0.5f * std::abs(s.x), h = 0.5f * std::abs(s.y);
                    Vec3 prevTop{}, prevBottom{};
                    for (int i = 0; i <= 24; ++i) {
                        const float a = 6.2831853f * static_cast<float>(i) / 24.0f;
                        const Vec3 top = t->position + Vec3{std::cos(a) * r, h, std::sin(a) * r}, bottom = t->position + Vec3{std::cos(a) * r, -h, std::sin(a) * r};
                        if (i) {
                            view.line(prevTop, top, color);
                            view.line(prevBottom, bottom, color);
                        }
                        if (i % 6 == 0) view.line(top, bottom, color);
                        prevTop = top;
                        prevBottom = bottom;
                    }
                    return;
                }
                Vec3 p[8];
                for (int i = 0; i < 8; ++i)
                    p[i] = t->position + rotate(rot, Vec3{(i & 1 ? 0.5f : -0.5f) * s.x, (i & 2 ? 0.5f : -0.5f) * s.y, (i & 4 ? 0.5f : -0.5f) * s.z});
                const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
                for (const auto& e : edges) view.line(p[e[0]], p[e[1]], color);
            };
            if (const NavModifier* m = view.world->get<NavModifier>(view.selected))
                volume(m->shape, m->size, m->mode == static_cast<uint32_t>(NavModifierMode::Cut) ? ui::overlayColor(ui::Hue::Red)
                                                                                                  : withAlpha(settings.areaColor(m->area), 255));
            if (const NavObstacle* o = view.world->get<NavObstacle>(view.selected)) volume(o->shape, o->size, ui::overlayColor(ui::Hue::Orange));
        }
    }
    const Vec3 eye = viewEye(view);
    // play mode: the server's agents, or what a client has of the mesh
    const nav::DebugMesh* clientMesh = drawPlayMode(view, eye);
    if (!showMesh()) return;
    if (clientMesh) {
        drawMesh(view, *clientMesh, eye, nullptr);  // a client of a streaming map: only the tiles it has
        return;
    }
    if (debug_.empty()) return;
    const int agent = std::clamp(overlayAgent_, 0, static_cast<int>(debug_.size()) - 1);
    drawMesh(view, debug_[static_cast<size_t>(agent)], eye, &stale_);
}

Vec3 NavigationEditor::viewEye(const SceneOverlay& view) {
    // the camera, to draw only what is near (big worlds): unproject the view's center
    const Mat4 inv = inverse(view.viewProj);
    auto unproject = [&](float z) {
        const float x = inv.m[2][0] * z + inv.m[3][0];
        const float y = inv.m[2][1] * z + inv.m[3][1];
        const float zz = inv.m[2][2] * z + inv.m[3][2];
        const float w = inv.m[2][3] * z + inv.m[3][3];
        return Vec3{x / w, y / w, zz / w};
    };
    // the eye is the point clip space has at w = 0 (perspective); orthographic: the view's middle
    const float ew = inv.m[2][3];
    return std::abs(ew) > 1e-9f ? Vec3{inv.m[2][0] / ew, inv.m[2][1] / ew, inv.m[2][2] / ew} : unproject(0.5f);
}

void NavigationEditor::drawMesh(const SceneOverlay& view, const nav::DebugMesh& mesh, Vec3 eye, const std::vector<std::pair<int32_t, int32_t>>* stale) {
    const NavigationSettings& settings = context_->projectSettings().get<NavigationSettings>();
    const float range = 220.0f, range2 = range * range;
    ImDrawList* draw = view.draw;
    ImVec2 pts[6];
    for (const nav::DebugPolygon& p : mesh.polygons) {
        const Vec3 d = p.verts[0] - eye;
        if (d.x * d.x + d.z * d.z > range2) continue;
        bool visible = true;
        for (uint32_t i = 0; i < p.count && visible; ++i) visible = view.project(p.verts[i] + Vec3{0.0f, 0.05f, 0.0f}, pts[i]);
        const uint32_t color = settings.areaColor(p.area);
        if (visible && p.count >= 3) draw->AddConvexPolyFilled(pts, static_cast<int>(p.count), withAlpha(color, 70));
        for (uint32_t j = 0; j < p.count; ++j) {
            const bool boundary = (p.boundary >> j & 1u) != 0;
            if (!boundary && !visible) continue;
            const Vec3 a = p.verts[j] + Vec3{0.0f, 0.05f, 0.0f}, b = p.verts[(j + 1) % p.count] + Vec3{0.0f, 0.05f, 0.0f};
            view.line(a, b, boundary ? withAlpha(color, 255) : withAlpha(color, 90), boundary ? 2.0f : 1.0f);
        }
    }
    for (const nav::DebugLink& l : mesh.links) {
        const ImU32 c = withAlpha(settings.areaColor(l.area), 255);
        Vec3 prev = l.start;
        for (int i = 1; i <= 10; ++i) {
            const float f = static_cast<float>(i) / 10.0f;
            const Vec3 p = l.start + (l.end - l.start) * f + Vec3{0.0f, std::sin(f * 3.14159f) * 0.6f, 0.0f};
            view.line(prev, p, c, 2.0f);
            prev = p;
        }
    }
    const bool tiles = pref("showTiles", false);
    const float ts = display_ ? display_->tileSize : 32.0f;
    auto rect = [&](int32_t x, int32_t z, float y, ImU32 color, float thickness) {
        const WorldPosition c0 = WorldPosition::at(static_cast<double>(x) * ts, y, static_cast<double>(z) * ts);
        const WorldPosition c1 = c0 + Vec3{ts, 0, 0}, c2 = c0 + Vec3{ts, 0, ts}, c3 = c0 + Vec3{0, 0, ts};
        view.line(c0, c1, color, thickness);
        view.line(c1, c2, color, thickness);
        view.line(c2, c3, color, thickness);
        view.line(c3, c0, color, thickness);
    };
    std::unordered_map<uint64_t, float> tileY;
    for (const nav::DebugTile& t : mesh.tiles) {
        tileY[nav::tileKey(t.x, t.z)] = t.bmin.y;
        const WorldPosition c = WorldPosition::at((static_cast<double>(t.x) + 0.5) * ts, 0.0, (static_cast<double>(t.z) + 0.5) * ts);
        const Vec3 d = c - eye;
        if (tiles && d.x * d.x + d.z * d.z < range2 * 2.0f) rect(t.x, t.z, t.bmin.y, ui::color(ui::Role::PictureMark, 0.24f), 1.0f);
    }
    if (stale)
        for (const auto& [x, z] : *stale) {
            auto it = tileY.find(nav::tileKey(x, z));
            rect(x, z, it == tileY.end() ? eye.y - 10.0f : it->second, ui::overlayColor(ui::Hue::Orange, 0.78f), 2.0f);
        }
}

// Play mode in the scene view. The server's world: every agent near the camera (a ring in the color of its status, its
// velocity), and the selected one's path (the next corners of its corridor), velocities and status. A client's world
// of a streaming map: the tiles the client has (returned, drawn instead of the baked mesh), and how many.
const nav::DebugMesh* NavigationEditor::drawPlayMode(const SceneOverlay& view, Vec3 eye) {
    PlaySession* play = view.playing ? context_->playSession() : nullptr;
    if (!play || !view.world || !pref("showAgents", true)) return nullptr;
    for (const auto& instance : play->server().instances()) {
        if (&instance->world() != view.world) continue;
        if (const NavigationSystem* system = instance->findSystem<NavigationSystem>()) drawAgents(view, *system, eye);
        return nullptr;
    }
    for (int i = 0; i < play->clientCount(); ++i) {
        ClientHost& client = play->client(i);
        if (&client.world() != view.world) continue;
        const NavigationClient* nc = client.findSystem<NavigationClient>();
        if (!nc || !nc->streamer()) return nullptr;
        const nav::LoadedAgentMesh* mesh = nc->agentMesh(static_cast<uint32_t>(std::max(overlayAgent_, 0)));
        if (!mesh || !mesh->mesh) return nullptr;
        const nav::NavMeshStreamer::Stats st = nc->streamer()->stats();
        if (clientMesh_.source != mesh || clientMesh_.tiles != mesh->tiles || clientMesh_.bytes != mesh->bytes) {
            clientMesh_.source = mesh;
            clientMesh_.tiles = mesh->tiles;
            clientMesh_.bytes = mesh->bytes;
            clientMesh_.debug = nav::debugMesh(*mesh->mesh);
        }
        const std::string text = trf("Client navigation mesh: {} cells, {} tiles ({} being read)", st.cells, st.tiles, st.pending);
        view.draw->AddText(ImVec2(view.origin.x + 10.0f, view.origin.y + view.size.y - 26.0f), ui::overlayColor(ui::Hue::Cyan), text.c_str());
        return &clientMesh_.debug;
    }
    return nullptr;
}

void NavigationEditor::drawAgents(const SceneOverlay& view, const NavigationSystem& system, Vec3 eye) {
    const World& world = *view.world;
    const NavigationSettings& settings = context_->projectSettings().get<NavigationSettings>();
    const ComponentId agentId = world.registry().idOf(kNavAgentName);
    if (agentId == kInvalidComponent) return;
    auto statusColor = [](uint32_t status) -> ImU32 {
        switch (static_cast<NavStatus>(status)) {
            case NavStatus::Pending: return ui::overlayColor(ui::Hue::Yellow);
            case NavStatus::Moving: return ui::overlayColor(ui::Hue::Green);
            case NavStatus::Arrived: return ui::overlayColor(ui::Hue::Blue);
            case NavStatus::Failed: return ui::overlayColor(ui::Hue::Red);
            case NavStatus::OnLink: return ui::overlayColor(ui::Hue::Violet);
            default: return ui::overlayColor(ui::Hue::Gray);
        }
    };
    const float range2 = 120.0f * 120.0f;
    uint32_t drawn = 0;
    for (EntityId e : world.entitiesWith(agentId)) {
        const Transform* t = world.get<Transform>(e);
        const NavAgent* a = world.get<NavAgent>(e);
        if (!t || !a) continue;
        const Vec3 d = t->position - eye;
        if (d.x * d.x + d.z * d.z > range2 || ++drawn > 4000) continue;
        const NavAgentState* s = world.get<NavAgentState>(e);
        const ImU32 color = statusColor(s ? s->status : 0);
        const float r = a->agentType < settings.agentTypes.size() ? settings.agentTypes[a->agentType].radius : 0.4f;
        Vec3 prev = t->position + Vec3{r, 0.05f, 0.0f};
        for (int k = 1; k <= 12; ++k) {
            const float ang = 6.2831853f * static_cast<float>(k) / 12.0f;
            const Vec3 p = t->position + Vec3{std::cos(ang) * r, 0.05f, std::sin(ang) * r};
            view.line(prev, p, color, e == view.selected ? 2.5f : 1.5f);
            prev = p;
        }
        if (s) view.line(t->position + Vec3{0.0f, 0.1f, 0.0f}, t->position + Vec3{0.0f, 0.1f, 0.0f} + s->velocity * 0.5f, color, 1.5f);
    }
    // the selected agent
    NavigationSystem::AgentDebug dbg;
    if (view.selected == kInvalidEntity || !system.debugAgent(view.selected, dbg)) return;
    const Vec3 up{0.0f, 0.15f, 0.0f};
    Vec3 prev = dbg.position + up;
    for (const WorldPosition& c : dbg.corners) {
        view.line(prev, c + up, ui::color(ui::Role::PictureMark, 0.9f), 2.0f);
        ImVec2 sc;
        if (view.project(c + up, sc)) view.draw->AddCircleFilled(sc, 3.5f, ui::color(ui::Role::PictureMark, 0.9f));
        prev = c + up;
    }
    ImVec2 st;
    if (view.project(dbg.target + up, st)) view.draw->AddCircle(st, 7.0f, dbg.partial ? ui::overlayColor(ui::Hue::Amber) : ui::color(ui::Role::PictureMark), 0, 2.0f);
    const Vec3 at = dbg.position + Vec3{0.0f, 0.3f, 0.0f};
    view.line(at, at + dbg.desiredVelocity * 0.5f, ui::overlayColor(ui::Hue::Yellow), 2.5f);   // where steering wants to go
    view.line(at, at + dbg.velocity * 0.5f, ui::overlayColor(ui::Hue::Green), 2.5f);          // after avoidance
    static const char* const kStatus[] = {"Idle", "Pending", "Moving", "Arrived", "Failed", "OnLink"};
    const NavAgentState* s = world.get<NavAgentState>(view.selected);
    std::string text = dbg.status < 6 ? kStatus[dbg.status] : "?";
    if (s) text += trf("  {:.1f} m left  {:.1f} m/s", s->remainingDistance, std::sqrt(dbg.velocity.x * dbg.velocity.x + dbg.velocity.z * dbg.velocity.z));
    if (dbg.partial) text += std::string("  ") + tr("(path planned further on the way)");
    ImVec2 sp;
    if (view.project(dbg.position + Vec3{0.0f, 2.2f, 0.0f}, sp)) {
        view.draw->AddText(ImVec2(sp.x + 1.0f, sp.y + 1.0f), ui::color(ui::Role::PictureBack, 0.78f), text.c_str());
        view.draw->AddText(sp, statusColor(dbg.status), text.c_str());
    }
}

// ---------------------------------------------------------------- MCP tools

void NavigationEditor::registerTools(ToolRegistry& tools) {
    tools.add({
        .name = "bake_navmesh",
        .title = "Bake the navigation mesh",
        .description = "Bakes the navigation mesh of the edited scene's map (package me.navigation) for every agent type of Project "
                       "Settings > Navigation: only tiles whose geometry or settings changed are built again. Static entities with a "
                       "Collider, terrains, NavModifier volumes, NavLinks and water count. Waits until the bake is done and returns "
                       "the statistics (tiles built / kept, polygons, seconds).",
        .input = ToolSchema(),
        .timeoutSeconds = 600,
        .handler =
            [this](const ToolArgs&, ToolCall& call) {
                if (context_->playSession()) throw ToolError("Stop play mode first (play_stop).");
                std::string why;
                if (!startBake(&why) && !baking()) throw ToolError(why);
                job_->waiting.push_back(call.defer());
                return ToolResult::text("");
            },
    });
    tools.add({
        .name = "navmesh_status",
        .title = "Navigation mesh status",
        .description = "The navigation mesh of the edited scene's map: where it is kept, whether it is baked, tiles / polygons / bytes per "
                       "agent type, how many tiles are out of date (the scene changed since the bake), a running bake's progress, and "
                       "notes (colliders not marked Static, missing collision files). Also the graph of long paths per agent type (portals, "
                       "bytes) and, in play mode, every server instance's navigation: agents, moving, waiting for a path, ms per tick.",
        .input = ToolSchema(),
        .readOnly = true,
        .handler = [this](const ToolArgs&, ToolCall&) {
            refreshTarget();
            return ToolResult::json(status());
        },
    });
    tools.add({
        .name = "find_path",
        .title = "Find a path on the navigation mesh",
        .description = "A path between two points on the baked navigation mesh of the edited scene's map: its corners (from, ..., to), "
                       "its length and whether it reaches the destination (complete) or only gets as close as it can (partial). "
                       "agentType: a name from Project Settings > Navigation (default: the first).",
        .input = ToolSchema().vec3("from", "Start (world)", true).vec3("to", "Destination (world)", true).string("agentType", "Agent type name"),
        .readOnly = true,
        .handler =
            [this](const ToolArgs& args, ToolCall&) {
                if (!display_ || display_->agents.empty()) throw ToolError("The map has no navigation mesh: bake it first (bake_navmesh).");
                const nav::LoadedAgentMesh* mesh = &display_->agents[0];
                if (args.has("agentType")) {
                    mesh = display_->find(args.string("agentType"));
                    if (!mesh) throw ToolError("No agent type named '" + args.string("agentType") + "' in the navigation mesh.");
                }
                nav::NavQuery q;
                q.init(mesh->mesh.get());
                nav::AreaFilter filter;
                filter.setAreas(context_->projectSettings().get<NavigationSettings>(), ~0u);
                WorldPosition corners[256];
                nav::PathResult result = nav::PathResult::None;
                const int n = q.findPath(args.vec3("from"), args.vec3("to"), filter, corners, 256, &result);
                if (n == 0) return ToolResult::json({{"found", false}, {"reason", "a point is not on (or near) the mesh"}});
                nlohmann::json list = nlohmann::json::array();
                float length = 0.0f;
                for (int i = 0; i < n; ++i) {
                    list.push_back({corners[i].x, corners[i].y, corners[i].z});
                    if (i) {
                        const Vec3 d = corners[i] - corners[i - 1];
                        length += std::sqrt(dot(d, d));
                    }
                }
                return ToolResult::json({{"found", true}, {"complete", result == nav::PathResult::Complete}, {"length", length}, {"corners", list}});
            },
    });
}

}  // namespace

std::unique_ptr<EditorPackage> createNavigationEditor() { return std::make_unique<NavigationEditor>(); }

}  // namespace me::editor
