// Package me.animation.studio (editor only): the Animation Studio window, .rig files (Create menu, opening them),
// "Open in Animation Studio" for clips, and the animation_rig tool for AI assistants.
#include <algorithm>
#include <memory>

#include <nlohmann/json.hpp>

#include "StudioRigFiles.h"
#include "StudioWindow.h"
#include "me/animation/AnimationSettings.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/HitCapsules.h"
#include "me/animation/PoseTools.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {

ToolResult runStudioTool(EditorContext& editor, const ToolArgs& args);  // StudioTool.cpp
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
constexpr const char* kWindow = "AnimationStudio";

class AnimationStudioEditor final : public EditorPackage {
public:
    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        studio_ = std::make_unique<StudioWindow>(context);
    }
    void detach() override { studio_.reset(); }

    void windows(std::vector<WindowEntry>& out) const override { out.push_back({kWindow, tr("Animation"), tr("Animation Studio")}); }
    void drawWindows() override {
        bool& open = context_->windowOpen(kWindow);
        if (open) studio_->drawWindow(open);
    }
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) override { studio_->renderOffscreen(cmd, frameIndex); }

    bool openAsset(const AssetInfo& asset) override {
        if (asset.path.extension() == ".clip") {  // character clips (me.animation passes them on)
            anim::ClipSource clip;
            if (!anim::readClipSource(asset.path, clip) || !anim::characterClip(clip)) return false;
            studio_->openClip(asset.path);
            show();
            return true;
        }
        if (asset.path.extension() != ".rig") return false;
        studio_->openRig(asset.path);
        show();
        return true;
    }
    void drawFileContextMenu(const AssetInfo& asset) override {
        const fs::path ext = asset.path.extension();
        if (ext == ".clip" && ImGui::MenuItem(tr("Open in Animation Studio"))) {
            studio_->openClip(asset.path);
            show();
        }
        if (asset.type == AssetType::Model && ImGui::MenuItem(tr("Pose in Animation Studio"))) {
            studio_->showModel(asset.id);
            show();
        }
    }
    void drawCreateMenu(const fs::path& folder) override {
        if (ImGui::MenuItem(tr("Rig (empty)"))) {
            anim::Rig rig;
            rig.templateName = "empty";
            const fs::path file = uniqueFile(folder, "New Rig", ".rig");
            std::string error;
            if (!anim::writeRig(file, rig, &error)) {
                logError("{}", error);
                return;
            }
            context_->refreshAssets();
            context_->selectFile(file);
        }
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add({
            .name = "animation_rig",
            .title = "Rig a skinned model (joint limits, IK chains, hit capsules)",
            .description =
                "Rigs of Animation Studio (.rig): joint limits (hinge: one axis with a min/max angle; ball: a cone with two "
                "half-angles and a twist range; locked axes; stiffness), IK chains, controls and selection sets of a skeleton. "
                "A model uses a rig through its .meta; its skeleton then carries the limits, so posing in the editor and run-time "
                "IK keep to them. op 'show' (the model's rig, or `rig`), 'create' (a rig from template humanoid | chains | empty, "
                "written next to the model and assigned to it), 'setLimit' (bone + limit {type, axis [x,y,z] in the bone's frame, "
                "min, max (degrees, hinge), swing [a, b], twist [min, max] (degrees, ball), lockRotation [x,y,z], lockTranslation, "
                "stiffness}; type 'free' with no locks removes the limit), 'assign' (`rig` becomes the model's rig; an empty rig "
                "removes it), 'hitCapsules' (what Animation.RaycastBones tests, bone by bone: `source` automatic (made from the "
                "vertices the bone moves), custom (the rig's) or none, with from, to and radius in the bone's frame and `scale`, how "
                "many meters one unit of that frame is), 'setHitCapsules' (bone + capsules [{from, to, radius}] of its own; an empty "
                "list: the bone has none; automatic true: back to the automatic one; mergeBelow true: one capsule around the bone and "
                "every bone below it, which get none; mirror true: the partner on the other side too; autoOthers: whether bones the "
                "rig says nothing about have their automatic one). Saving re-bakes every model that uses the rig.",
            .input = ToolSchema()
                         .choice("op", "What to do", {"show", "create", "setLimit", "assign", "hitCapsules", "setHitCapsules"}, true)
                         .string("model", "The skinned model, e.g. 'Assets/Characters/Hero.fbx'")
                         .string("rig", "A .rig file (default: the model's rig)")
                         .choice("template", "create: the template", {"humanoid", "quadruped", "chains", "empty"})
                         .string("bone", "setLimit, setHitCapsules: the bone")
                         .object("limit", "setLimit: the joint limit, as in a .rig file's \"joints\"")
                         .property("capsules", {{"type", "array"}, {"items", {{"type", "object"}}}, {"description", "setHitCapsules: [{from: [x, y, z], to: [x, y, z], radius}] in the bone's frame"}})
                         .boolean("automatic", "setHitCapsules: back to the capsule made from the model")
                         .boolean("mergeBelow", "setHitCapsules: one capsule around the bone and all bones below it")
                         .boolean("mirror", "setHitCapsules: also the bone's partner on the other side")
                         .boolean("autoOthers", "setHitCapsules: automatic capsules on the bones the rig does not set"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runRigTool(args); },
        });
        tools.add({
            .name = "animation_studio",
            .title = "Animate a character clip (pose with IK, chain clips, root motion)",
            .description =
                "What Animation Studio does to a .clip, without the window. op 'pose': `bone` goes to `target` (model space, meters) at "
                "`time` with IK within the model's rig limits (limits false: ignore them; fullBody: the body follows), and the bones "
                "that moved get rotation keys; answers where the bone got to. op 'follow': the clip continues `previous` (a .clip): "
                "a follows link, handing over at `at` seconds into it (default: its first exit pose, else its end); makeEntry also "
                "stores an entry variant (a correction from that clip's pose that fades out over entryDuration s); remove drops the "
                "link and its entry. op 'exitPose': `time` adds or removes an exit pose marker (where the next clip can take over); "
                "answers the clip's exit poses. op 'sequence': the chain of clips the follows links make, with where each starts and "
                "hands over. op 'rootMotion': action measure (the travel in the keys, the root velocity, the speed the planted feet "
                "need), inPlace (take the travel out of the hips' keys into rootVelocity), restore (put it back), fromFeet (set "
                "rootVelocity from the feet), set (`velocity`). `model` is the skinned model (default: the model the clip was "
                "converted from).",
            .input = ToolSchema()
                         .choice("op", "What to do", {"pose", "follow", "exitPose", "sequence", "rootMotion"}, true)
                         .string("clip", "The .clip, e.g. 'Assets/Animations/Attack2.clip'", true)
                         .string("model", "The skinned model the clip is for")
                         .string("bone", "pose: the bone to move")
                         .vec3("target", "pose: where the bone goes (model space, meters)")
                         .number("time", "pose: seconds; exitPose: where to add or remove a marker")
                         .boolean("limits", "pose: keep to the joint limits (default true)")
                         .boolean("fullBody", "pose: the body above the chain follows")
                         .string("previous", "follow: the .clip this one continues")
                         .number("at", "follow: seconds into the previous clip where it hands over (-1: its exit pose, else its end)")
                         .boolean("makeEntry", "follow: also store an entry variant from the previous clip's pose")
                         .number("entryDuration", "follow: the entry's length in seconds (default 0.25)")
                         .boolean("remove", "follow: remove the link and its entry")
                         .choice("action", "rootMotion: what to do (default measure)", {"measure", "inPlace", "restore", "fromFeet", "set"})
                         .vec3("velocity", "rootMotion set: the root velocity (m/s, model space)"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runStudioTool(*context_, args); },
        });
    }

private:
    void show() {
        context_->windowOpen(kWindow) = true;
        context_->focusWindow(kWindow);
    }

    fs::path resolve(const std::string& p) const {
        fs::path path = pathFromUtf8(p);
        if (path.is_relative()) path = context_->assets().root() / path;
        return path.lexically_normal();
    }

    ToolResult runRigTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        const std::string op = args.string("op");
        const AssetInfo* model = args.has("model") ? assets.findByPath(resolve(args.string("model"))) : nullptr;
        if (args.has("model") && !model) return ToolResult::error("no such model: " + args.string("model"));
        std::string error;
        if (op == "create") {
            if (!model) return ToolResult::error("create needs a model");
            anim::RigTemplate kind = anim::RigTemplate::Humanoid;
            anim::rigTemplateFrom(args.string("template", "humanoid"), kind);
            const fs::path file = createRigForModel(assets, *model, kind, &error);
            if (file.empty()) return ToolResult::error(error);
            context_->refreshAssets();
            anim::Rig rig;
            anim::readRig(file, rig);
            std::string relative = pathToUtf8(file.lexically_relative(assets.root()));
            std::replace(relative.begin(), relative.end(), '\\', '/');
            return ToolResult::json({{"rig", relative}, {"joints", rig.joints.size()}, {"chains", rig.chains.size()}, {"controls", rig.controls.size()}});
        }
        if (op == "hitCapsules") return hitCapsuleList(model);
        // the rig: given, else the model's
        fs::path rigFile;
        if (args.has("rig") && !args.string("rig").empty()) rigFile = resolve(args.string("rig"));
        else if (model)
            if (const AssetInfo* r = assets.find(modelRig(*model))) rigFile = r->path;
        if (op == "assign") {
            if (!model) return ToolResult::error("assign needs a model");
            const uint64_t id = rigFile.empty() ? 0 : assets.ensure(rigFile);
            if (!rigFile.empty() && !fs::exists(rigFile)) return ToolResult::error("no such rig: " + pathToUtf8(rigFile));
            if (!assignRig(assets, *model, id, &error)) return ToolResult::error(error);
            return ToolResult::json({{"model", model->relative}, {"rig", id ? AssetDatabase::idToString(id) : std::string()}});
        }
        if (rigFile.empty()) return ToolResult::error("the model has no rig (op 'create' makes one)");
        json j;
        if (!scene::readJson(rigFile, j, &error)) return ToolResult::error(error);
        if (op == "show") return ToolResult::json(j);
        if (op == "setLimit") {
            const std::string bone = args.string("bone");
            if (bone.empty()) return ToolResult::error("setLimit needs a bone");
            if (!j.contains("joints") || !j["joints"].is_object()) j["joints"] = json::object();
            const json& limit = args.get("limit");
            if (!limit.is_object()) return ToolResult::error("setLimit needs a limit object");
            j["joints"][bone] = limit;
            anim::Rig rig;
            if (!anim::Rig::fromJson(j, rig, &error)) return ToolResult::error(error);
            // a limit that limits nothing is left out
            rig.joints.erase(std::remove_if(rig.joints.begin(), rig.joints.end(), [](const anim::RigJoint& r) { return !r.limit.any(); }), rig.joints.end());
            if (!anim::writeRig(rigFile, rig, &error)) return ToolResult::error(error);
            const int models = rebakeModelsUsing(assets, assets.ensure(rigFile));
            const anim::RigJoint* joint = rig.joint(bone);
            return ToolResult::json({{"bone", bone}, {"limit", joint ? rig.toJson()["joints"][bone] : json()}, {"modelsRebaked", models}});
        }
        if (op == "setHitCapsules") return setHitCapsules(args, model, rigFile);
        return ToolResult::error("unknown op: " + op);
    }

    // What hits are tested against on a model, bone by bone, as its skeleton has it now.
    ToolResult hitCapsuleList(const AssetInfo* model) {
        const auto skeleton = model ? anim::AnimationAssets::instance().skeleton(model->id) : nullptr;
        if (!skeleton || skeleton->bones.empty()) return ToolResult::error("hitCapsules needs `model`, a model with a skeleton");
        std::vector<anim::BoneTransform> local(skeleton->bones.size());
        for (size_t b = 0; b < local.size(); ++b) local[b] = skeleton->bones[b].rest;
        std::vector<anim::Mat34> rest;
        anim::localToModel(*skeleton, local, rest);
        const float least = context_->projectSettings().get<anim::AnimationSettings>().hitCapsuleMinRadius;
        const auto capsules = anim::hitCapsules(*skeleton, least);
        json bones = json::array();
        for (size_t b = 0; b < skeleton->bones.size(); ++b) {
            const int bone = static_cast<int>(b);
            const bool set = std::any_of(skeleton->capsules.begin(), skeleton->capsules.end(), [&](const anim::BoneCapsule& c) { return c.bone == bone; });
            json list = json::array();
            for (const anim::BoneCapsule& c : capsules)
                if (c.bone == bone) list.push_back({{"from", {c.a.x, c.a.y, c.a.z}}, {"to", {c.b.x, c.b.y, c.b.z}}, {"radius", c.radius}});
            if (list.empty() && !set) continue;  // too thin, or it moves nothing
            const std::string source = list.empty() ? "none" : set ? "custom" : "automatic";
            bones.push_back({{"bone", skeleton->bones[b].name}, {"source", source}, {"scale", anim::decompose(rest[b]).scale.x}, {"capsules", list}});
        }
        return ToolResult::json({{"bones", bones}, {"autoOthers", skeleton->autoCapsules}});
    }

    ToolResult setHitCapsules(const ToolArgs& args, const AssetInfo* model, const fs::path& rigFile) {
        AssetDatabase& assets = context_->assets();
        std::string error;
        anim::Rig rig;
        if (!anim::readRig(rigFile, rig, &error)) return ToolResult::error(error);
        const std::string bone = args.string("bone");
        if (args.has("autoOthers")) rig.autoHitCapsules = args.boolean("autoOthers", true);
        else if (bone.empty()) return ToolResult::error("setHitCapsules needs a bone (or autoOthers)");
        if (!bone.empty()) {
            // the bones by name: merging and mirroring need the skeleton
            const uint64_t shown = model ? model->id : rig.skeleton;
            const auto skeleton = shown ? anim::AnimationAssets::instance().skeleton(shown) : nullptr;
            const int b = skeleton ? skeleton->find(bone) : -1;
            if (skeleton && b < 0) return ToolResult::error("no such bone: " + bone);
            const bool merge = args.boolean("mergeBelow", false), mirror = args.boolean("mirror", false);
            if ((merge || mirror) && !skeleton) return ToolResult::error("mergeBelow and mirror need `model`");
            std::vector<std::pair<int, std::vector<anim::BoneCapsule>>> changes;  // bone index (-1: `bone`, no skeleton), its capsules
            const anim::BoneCapsule none{b, {}, {}, 0.0f};
            if (merge) {
                anim::BoneCapsule c;
                if (!anim::coverCapsule(*skeleton, b, c)) return ToolResult::error("the bones below " + bone + " move no vertices");
                changes.push_back({b, {c}});
                for (int i = b + 1; i < static_cast<int>(skeleton->bones.size()); ++i)
                    for (int p = skeleton->bones[static_cast<size_t>(i)].parent; p >= b; p = skeleton->bones[static_cast<size_t>(p)].parent)
                        if (p == b) {
                            changes.push_back({i, {{i, {}, {}, 0.0f}}});
                            break;
                        }
            } else if (args.boolean("automatic", false)) {
                changes.push_back({b, {}});
            } else {
                const json& given = args.get("capsules");
                if (!given.is_array()) return ToolResult::error("setHitCapsules needs `capsules`, `automatic` or `mergeBelow`");
                json parsed = json::array();
                for (json c : given) {
                    if (!c.is_object()) return ToolResult::error("a capsule is {from, to, radius}");
                    c["bone"] = bone;
                    parsed.push_back(std::move(c));
                }
                anim::Rig read;  // read as a .rig file reads them
                json file = json::object();
                file["hitCapsules"] = std::move(parsed);
                if (!anim::Rig::fromJson(file, read, &error)) return ToolResult::error(error);
                std::vector<anim::BoneCapsule> list;
                for (const anim::RigHitCapsule& c : read.hitCapsules) list.push_back({b, c.a, c.b, c.radius});
                if (list.empty()) list.push_back(none);
                changes.push_back({b, std::move(list)});
            }
            if (mirror) {
                const std::vector<int> partners = anim::mirrorMap(*skeleton, nullptr);
                for (size_t i = 0, n = changes.size(); i < n; ++i) {
                    const int partner = partners[static_cast<size_t>(changes[i].first)];
                    if (partner < 0 || partner == changes[i].first) continue;
                    std::vector<anim::BoneCapsule> other;
                    for (const anim::BoneCapsule& c : changes[i].second) other.push_back(anim::mirrorCapsule(*skeleton, c, partner));
                    changes.push_back({partner, std::move(other)});
                }
            }
            for (const auto& [index, list] : changes) rig.setHitCapsules(index < 0 ? bone : skeleton->bones[static_cast<size_t>(index)].name, list);
        }
        if (!anim::writeRig(rigFile, rig, &error)) return ToolResult::error(error);
        const int models = rebakeModelsUsing(assets, assets.ensure(rigFile));
        return ToolResult::json({{"hitCapsules", rig.toJson().value("hitCapsules", json::array())}, {"autoOthers", rig.autoHitCapsules}, {"modelsRebaked", models}});
    }

    std::unique_ptr<StudioWindow> studio_;
};
}  // namespace

std::unique_ptr<EditorPackage> createAnimationStudioEditor() { return std::make_unique<AnimationStudioEditor>(); }

}  // namespace me::editor
