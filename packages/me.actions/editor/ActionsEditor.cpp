// Editor part of package me.actions: Create > Action, the importer (.action -> Library/Imported/<id>.action, baked
// from the clip), the Action window, Project Settings > Actions (the tags), the Inspector of an .action and the
// action_asset tool for AI assistants.
#include <algorithm>
#include <fstream>

#include "ActionEditorShared.h"
#include "me/actions/Actions.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorTools.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {

namespace fs = std::filesystem;
using nlohmann::json;
using namespace me::actions;

namespace {

json defaultAction() {
    return {{"version", 1},
            {"length", 0.6},
            {"priority", 0},
            {"tracks", json::array()},
            {"events", json::array()},
            {"rootMotion", {{"source", "none"}}},
            {"volumes", json::array()}};
}

class ActionsEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        window_ = std::make_unique<ActionWindow>(context);
    }
    void detach() override { window_.reset(); }

    void drawCreateMenu(const fs::path& folder) override {
        if (!ImGui::MenuItem(tr("Action"))) return;
        fs::path file = folder / "NewAction.action";
        for (int i = 2; fs::exists(file); ++i) file = folder / ("NewAction" + std::to_string(i) + ".action");
        std::ofstream(file) << defaultAction().dump(2) << "\n";
        context_->refreshAssets();
        context_->selectFile(file);
        openFile(file);
    }

    bool importsFile(const fs::path& file) const override { return file.extension() == ".action"; }
    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override {
        auto changed = importOutdatedActions(assets, force);
        if (!changed.empty()) ActionLibrary::instance().clear();  // the runtime reads them again
        return changed;
    }

    bool openAsset(const AssetInfo& asset) override {
        if (asset.path.extension() != ".action") return false;
        openFile(asset.path);
        return true;
    }

    bool drawAssetInspector(const AssetInfo& asset) override {
        if (asset.path.extension() != ".action") return false;
        ActionDef def;
        std::string error;
        if (!readActionSource(asset.path, def, nullptr, &error)) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error.c_str());
            return true;
        }
        def.resolveTags(context_->projectSettings().get<ActionsSettings>().tags);
        ImGui::Text("%s", trf("Length {:.3f} s, priority {}", netTimeToSeconds(def.length), def.priority).c_str());
        if (def.clip) ImGui::Text("%s", trf("Clip: {} ({})", def.clipName, AssetDatabase::idToString(def.clip)).c_str());
        for (const ActionTrack& t : def.tracks) {
            std::string ranges;
            for (const PhaseRange& r : t.ranges) {
                char text[64];
                std::snprintf(text, sizeof(text), "%s[%.3f, %.3f]", ranges.empty() ? "" : " ", netTimeToSeconds(r.begin), netTimeToSeconds(r.end));
                ranges += text;
            }
            ImGui::BulletText("%s: %s%s", t.tag.c_str(), ranges.c_str(), t.tagIndex < 0 ? tr(" (not a tag of the project)") : "");
        }
        for (const ActionEventDef& e : def.events)
            ImGui::BulletText("%s", trf("event {} at {:.3f} s{}", e.name, netTimeToSeconds(e.time), e.server ? tr(" (server)") : "").c_str());
        for (const ActionVolume& v : def.volumes) ImGui::BulletText("%s", trf("volume {} ({} samples)", v.name, v.samples.size()).c_str());
        if (ui::button(tr("Open in the Action window"))) openFile(asset.path);
        return true;
    }

    void windows(std::vector<WindowEntry>& out) const override { out.push_back({"Action", tr("Gameplay"), tr("Action")}); }
    void drawWindows() override {
        bool& open = context_->windowOpen("Action");
        if (open) window_->drawWindow(open);
        else window_->stopPreview();
    }
    void drawSceneOverlay(const SceneOverlay& view) override {
        if (context_->windowOpen("Action")) window_->sceneOverlay(view);
    }

    std::vector<std::string> settingsPages() const override { return {"Actions"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Actions") return false;
        ActionsSettings s = settings.get<ActionsSettings>();
        bool changed = false;
        ImGui::TextWrapped("%s", tr("Tags of action ranges (windows of an attack, a block, cancelling, buffering inputs, ...). The engine does not "
                                    "know what they mean: game code asks Actions.IsInWindow(entity, ActionTags.X, time). C#: ActionTags.<Name>."));
        for (size_t i = 0; i < s.tags.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            char name[64] = {};
            std::snprintf(name, sizeof(name), "%s", s.tags[i].c_str());
            ImGui::SetNextItemWidth(220);
            if (ImGui::InputText("##tag", name, sizeof(name))) s.tags[i] = name, changed = true;
            ImGui::SameLine();
            ImGui::TextDisabled("%zu", i);
            ImGui::SameLine();
            if (ui::smallButton("x")) {
                s.tags.erase(s.tags.begin() + static_cast<long>(i));
                changed = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (s.tags.size() < static_cast<size_t>(kMaxTags) && ui::smallButton(tr("+ tag"))) {
            s.tags.push_back("tag" + std::to_string(s.tags.size()));
            changed = true;
        }
        changed |= ui::sliderFloat(tr("Max back-dating"), &s.maxBackdateMs, 0.0f, 500.0f, "%.0f ms", 0.0f, 2000.0f, 1.0f);
        ui::hint(tr("How far back the server lets an action start: to the time of the input that started it, as the player saw it."));
        if (changed) settings.set(s);
        return changed;
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "action_asset",
            .title = "Create or change an .action",
            .description =
                "Reads, creates or changes a timed action (.action, package me.actions): length (s), clip {asset (id), name, speed, mask: over an Animator only these bones (upperBody, lowerBody, head, arms, leftArm, rightArm, legs; omitted: all)}, "
                "priority, tracks [{tag, ranges: [[from, to], ...]}] (tags from Project Settings > Actions), events [{time, name, server, "
                "params}], rootMotion {source: none|manual|baked, keys: [[t, x, y, z, yaw]], drive: {mode: controller, range: [from, to], "
                "horizontal: curve|none, vertical: none|curve, gravity (scale), control (0..1: the player's walking added), jump (bool), "
                "direction: param|start|facing|world, impulses: [{time, velocity: [x, y, -z forward], set}]}}: with a drive the root motion "
                "moves the CharacterController (dash, launch, knockback), predicted by the owner's client, the same on the server "
                "(direction param: Actions.DirectionParam(yaw) as the start's param; impulse-only actions: horizontal none), "
                "volumes [{name, bone, radius, from, to}], aim {chain: [bones, parents first, up to 4], weights: [shares of the "
                "rotation], pitch: [min, max], yaw: [min, max] (radians; pitch up +, yaw left +), range: [from, to], blend (s)}: the start's "
                "aim (Actions.Start(..., aim: Actions.Aim(pitch, yaw))) turns these bones about their joints on every client and the "
                "volumes they carry the same way in Actions.Sweep (the server's hits follow what players see). "
                "Given `action` (JSON) replaces those keys of the file (the rest stays); bake: true bakes root motion, volumes and the "
                "aim's joints from the clip. Returns the file's JSON and what the compiled action holds (ranges in s, tags resolved).",
            .input = ToolSchema()
                         .string("path", "The .action file, e.g. 'Assets/Combat/Slash.action' (created when missing)")
                         .object("action", "Keys to set (see the description); omitted: only read")
                         .boolean("bake", "Bake root motion and volumes from the clip"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runTool(args); },
        });
    }

private:
    void openFile(const fs::path& file) {
        window_->open(file);
        context_->windowOpen("Action") = true;
        context_->focusWindow("Action");
    }

    ToolResult runTool(const ToolArgs& args) {
        const std::string rel = args.string("path");
        if (rel.empty() || fs::path(rel).extension() != ".action") return ToolResult::error("path must name an .action file");
        const fs::path file = context_->project().root / pathFromUtf8(rel);
        json doc = defaultAction();
        if (fs::exists(file)) {
            std::ifstream f(file);
            doc = json::parse(f, nullptr, false);
            if (!doc.is_object()) return ToolResult::error(rel + " is not valid JSON");
        }
        const bool writes = args.has("action") || args.boolean("bake", false);
        if (args.has("action")) {
            const json& changes = args.get("action");
            if (!changes.is_object()) return ToolResult::error("action must be an object");
            for (const auto& [k, v] : changes.items()) doc[k] = v;
        }
        ActionDef def;
        std::string error;
        if (!parseActionJson(doc, def, &error)) return ToolResult::error(error);
        if (args.boolean("bake", false)) {
            uint64_t model = 0;
            if (auto m = doc.find("bakeModel"); m != doc.end() && m->is_string()) model = std::strtoull(m->get<std::string>().c_str(), nullptr, 16);
            if (!bakeAction(def, model, &error)) return ToolResult::error(error);
            const json baked = actionToJson(def);
            copyBakedRootMotion(baked, doc);  // keys and source only: the drive stays
            if (baked.contains("volumes")) doc["volumes"] = baked["volumes"];
        }
        if (writes) {
            std::error_code ec;
            fs::create_directories(file.parent_path(), ec);
            std::ofstream(file) << doc.dump(2) << "\n";
            context_->refreshAssets();
            window_->reloadIfShowing(file);
        }
        def.resolveTags(context_->projectSettings().get<ActionsSettings>().tags);
        json tracks = json::array();
        for (const ActionTrack& t : def.tracks) {
            json ranges = json::array();
            for (const PhaseRange& r : t.ranges) ranges.push_back({netTimeToSeconds(r.begin), netTimeToSeconds(r.end)});
            tracks.push_back({{"tag", t.tag}, {"tagIndex", t.tagIndex}, {"ranges", ranges}});
        }
        return ToolResult::json({{"path", rel},
                                 {"written", writes},
                                 {"source", doc},
                                 {"compiled",
                                  {{"length", netTimeToSeconds(def.length)},
                                   {"tracks", tracks},
                                   {"events", def.events.size()},
                                   {"rootMotionKeys", def.rootMotion.size()},
                                   {"drive", def.drive.enabled},
                                   {"volumes", def.volumes.size()},
                                   {"aim", def.aim.enabled},
                                   {"aimJointSamples", def.aim.samples.size()}}}});
    }

    std::unique_ptr<ActionWindow> window_;
};

}  // namespace

std::unique_ptr<EditorPackage> createActionsEditor() { return std::make_unique<ActionsEditor>(); }

}  // namespace me::editor
