// Editor part of package me.animation: blend trees (.blendtree) - Create menu, the inspector that
// edits them (motions, thresholds / positions, a preview of the weights) - and animator
// controllers (.animator) - the Animator window (AnimatorWindow.h) - with the animation_blendtree
// and animation_controller tools for AI assistants.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "AnimationWindow.h"
#include "AnimatorWindow.h"
#include "HitCapsuleOverlay.h"
#include "InspectorPreview.h"
#include "PreviewWindow.h"
#include "PoseLibraryWindow.h"
#include "RagdollOverlay.h"
#include "RetargetWindow.h"
#include "ClipTool.h"
#include "me/animation/ClipSource.h"
#include "me/animation/ClipTools.h"
#include "me/animation/CurveTools.h"
#include "me/animation/Retarget.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/AnimatorController.h"
#include "me/animation/BlendTree.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorPackage.h"
#include "me/editor/EditorTools.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"

namespace me::editor {
namespace fs = std::filesystem;
void setAnimationEditorContext(EditorContext* context);  // AnimationEditorApi.cpp: the C# editor API's tools
void setScriptPreviewContext(EditorContext* context);     // ScriptPreview.cpp: 3D previews of C# editor windows
void renderScriptPreviews(rhi::CommandList& cmd, uint32_t frameIndex);
using anim::BlendMotion;
using anim::BlendTree;
using anim::BlendTreeType;

namespace {

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 1; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

// Clip metadata of a model (names, lengths, root velocity), as imported.
std::shared_ptr<const anim::AnimationClipSet> clipsOf(uint64_t model) { return anim::AnimationAssets::instance().clips(model, true); }

const anim::AnimationClip* clipOf(const BlendMotion& m) {
    auto set = clipsOf(m.model);
    return set ? set->find(m.clip) : nullptr;
}

// Thresholds (1D: speed) or positions (2D: X = right, Y = forward, i.e. -Z of the model) from the
// clips' root velocity, as the import measured it before making the clips "in place".
void computeFromRootVelocity(BlendTree& tree) {
    for (BlendMotion& m : tree.motions) {
        const anim::AnimationClip* c = clipOf(m);
        if (!c) continue;
        const Vec3 v = c->rootVelocity * std::fabs(m.speed);
        if (tree.type == BlendTreeType::Simple1D) {
            m.threshold = std::sqrt(v.x * v.x + v.z * v.z);
        } else {
            m.x = v.x;
            m.y = -v.z;
        }
    }
}

// Every clip of every model in a folder (animations downloaded one per file).
void addFolderClips(const AssetDatabase& assets, const fs::path& folder, BlendTree& tree) {
    std::vector<const AssetInfo*> models;
    for (const AssetInfo* info : assets.all())
        if (info->type == AssetType::Model && info->path.parent_path() == folder) models.push_back(info);
    std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
    for (const AssetInfo* info : models) {
        auto set = clipsOf(info->id);
        if (!set) continue;
        for (const anim::AnimationClip& c : set->clips) {
            const bool known = std::any_of(tree.motions.begin(), tree.motions.end(), [&](const BlendMotion& m) { return m.model == info->id && m.clip == c.name; });
            if (known) continue;
            BlendMotion m;
            m.model = info->id;
            m.clip = c.name;
            tree.motions.push_back(m);
        }
    }
}

bool save(const fs::path& path, const BlendTree& tree) {
    std::string error;
    if (writeBlendTree(path, tree, &error)) return true;
    logError("{}", error);
    return false;
}

class AnimationEditor final : public EditorPackage {
public:
    void drawCreateMenu(const fs::path& folder) override {
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Animation"))) {
            if (ImGui::MenuItem(tr("Blend Tree (1D)"))) create(folder, BlendTreeType::Simple1D);
            if (ImGui::MenuItem(tr("Blend Tree (2D)"))) create(folder, BlendTreeType::Freeform2D);
            if (ImGui::MenuItem(tr("Animator Controller"))) createController(folder);
            if (ImGui::MenuItem(tr("Animation Clip"))) createClip(folder);
            if (ImGui::MenuItem(tr("Pose Library"))) {
                const fs::path file = PoseLibraryWindow::create(folder);
                if (!file.empty()) context_->refreshAssets(), context_->selectFile(file);
            }
            ImGui::EndMenu();
        }
    }

    // .clip files compile into Library/Imported/<id>.anim (what every process plays)
    bool importsFile(const fs::path& file) const override { return file.extension() == ".clip"; }
    std::vector<AssetId> importAssets(AssetDatabase& assets, bool force) override { return anim::importOutdatedClips(assets, force); }

    // Project Settings > Animation: pose update LOD and hit capsules (me/animation/AnimationSettings.h)
    std::vector<std::string> settingsPages() const override { return {"Animation"}; }
    bool drawSettingsPage(const std::string& page, ProjectSettings& settings) override {
        if (page != "Animation") return false;
        anim::AnimationSettings s = settings.get<anim::AnimationSettings>();
        bool changed = false;
        ImGui::SeparatorText(tr("Pose update LOD"));
        changed |= ImGui::Checkbox(tr("Fewer poses far away"), &s.poseLod);
        ui::hint(tr("Skinned models far from every camera get new bones less often; their clips still run every frame, and a transition "
                    "that starts poses them at once."));
        ImGui::BeginDisabled(!s.poseLod);
        const char* steps[] = {tr("Every 2nd frame beyond"), tr("Every 4th frame beyond"), tr("Every 8th frame beyond")};
        for (int i = 0; i < 3; ++i) changed |= ui::sliderFloat(steps[i], &s.lodDistances[i], 0.0f, 300.0f, "%.0f m", 0.0f, 100000.0f, 1.0f);
        ui::hint(tr("Meters from the nearest camera. 0 switches a step off."));
        changed |= ui::sliderInt(tr("Outside the view: times less often"), &s.offscreenInterval, 1, 16, "%d", 1, 100000);
        ui::hint(tr("Models no camera sees get new bones this many times less often still, and at once when they come into view. 1: as often as the ones in view."));
        ImGui::BeginDisabled(s.offscreenInterval <= 1);
        changed |= ui::sliderFloat(tr("Margin around the view"), &s.offscreenMargin, 0.0f, 30.0f, "%.1f m", 0.0f, 100000.0f, 0.1f);
        ui::hint(tr("Models this close to the edge of the picture count as seen: their shadows may fall into it."));
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SeparatorText(tr("Hit capsules"));
        changed |= ui::sliderFloat(tr("Thinnest bone"), &s.hitCapsuleMinRadius, 0.0f, 0.1f, "%.3f m", 0.0f, 1.0f, 0.001f);
        ui::hint(tr("Bones that move vertices get a capsule from their box (Animation.RaycastBones); thinner ones (finger tips, helper bones) get none. Capsules set in a rig stay, however thin."));
        if (changed) settings.set(s);
        return true;
    }

    void attach(EditorContext& context) override {
        EditorPackage::attach(context);
        setAnimationEditorContext(&context);
        setScriptPreviewContext(&context);
        animation_ = std::make_unique<AnimationWindow>(context);
        previewWindow_ = std::make_unique<PreviewWindow>(context);
        inspectorPreview_ = std::make_unique<InspectorPreview>(context);
        retarget_ = std::make_unique<RetargetWindow>(context);
        poseLibrary_ = std::make_unique<PoseLibraryWindow>(context, *animation_);
        hitCapsules_ = std::make_unique<HitCapsuleOverlay>(context);
        ragdolls_ = std::make_unique<RagdollOverlay>(context);
    }
    void detach() override {  // the edit world gets its own values back
        setAnimationEditorContext(nullptr);
        setScriptPreviewContext(nullptr);
        hitCapsules_.reset();
        poseLibrary_.reset();
        animation_.reset();
        previewWindow_.reset();
        inspectorPreview_.reset();
        retarget_.reset();
        ragdolls_.reset();
    }
    // the previews render only when they were drawn this frame (a hidden window costs nothing)
    void renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) override {
        previewWindow_->renderOffscreen(cmd, frameIndex);
        inspectorPreview_->renderOffscreen(cmd, frameIndex);
        retarget_->renderOffscreen(cmd, frameIndex);
        renderScriptPreviews(cmd, frameIndex);  // the ones C# editor windows drew this frame
    }
    void drawAssetInspectorExtras(const AssetInfo& asset) override {
        if (asset.type != AssetType::Model) return;
        inspectorPreview_->drawModel(asset, *previewWindow_, context_->windowOpen("AnimationPreview"));
        // the clip shown in the preview: corrected without touching the import, or copied out
        const PreviewMotion& shown = inspectorPreview_->motion();
        if (shown.asset != asset.id || shown.clip.empty()) return;
        if (ui::button(tr("Edit (correction layer)"))) editImported(asset, shown.clip);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("A .clip over this clip: its tracks correct the import, and a new import of the file keeps the corrections."));
        ImGui::SameLine();
        if (ui::button(tr("Extract as clip"))) extractImported(asset, shown.clip);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A .clip of its own with this clip's keys (reduced), to edit freely."));
    }

    // A correction layer (.clip with a base) over a clip of an imported model, opened in the Animation window.
    void editImported(const AssetInfo& model, const std::string& clip) {
        anim::ClipSource layer;
        layer.base = {model.id, clip};
        auto set = anim::AnimationAssets::instance().clips(model.id, anim::ClipLoad::Metadata);
        const anim::AnimationClip* c = set ? set->find(clip) : nullptr;
        layer.length = c ? c->duration : 1.0f;
        layer.loop = c ? c->loops() : true;
        const fs::path file = uniqueFile(model.path.parent_path(), clip + " (corrected)", ".clip");
        layer.name = pathToUtf8(file.stem());
        std::string error;
        if (!anim::writeClipSource(file, layer, &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        openClip(file);
    }

    // A clip of an imported model as a .clip of its own (keys reduced).
    void extractImported(const AssetInfo& model, const std::string& clip) {
        auto set = anim::AnimationAssets::instance().clips(model.id, anim::ClipLoad::All);
        const anim::AnimationClip* c = set ? set->find(clip) : nullptr;
        if (!c) return;
        anim::ClipSource source = anim::sourceFromClip(*c);
        const anim::ReduceResult r = anim::reduceKeys(source, anim::ReduceSettings{});
        const fs::path file = uniqueFile(model.path.parent_path(), clip, ".clip");
        source.name = pathToUtf8(file.stem());
        std::string error;
        if (!anim::writeClipSource(file, source, &error)) {
            logError("{}", error);
            return;
        }
        logInfo("animation: {} ({} keys of {})", pathToUtf8(file.filename()), r.keysAfter, r.keysBefore);
        context_->refreshAssets();
        context_->selectFile(file);
    }

    bool openAsset(const AssetInfo& asset) override {
        if (asset.type != AssetType::Animation) return false;
        if (asset.path.extension() == ".clip") {
            // character clips open in Animation Studio when it is enabled (it is the main animation editor)
            if (context_->packages().enabled("me.animation.studio")) {
                anim::ClipSource clip;
                if (anim::readClipSource(asset.path, clip) && anim::characterClip(clip)) return false;
            }
            openClip(asset.path);
            return true;
        }
        if (asset.path.extension() == ".poselib") {
            poseLibrary_->open(asset.path);
            context_->windowOpen("PoseLibrary") = true;
            context_->focusWindow("PoseLibrary");
            return true;
        }
        if (asset.path.extension() == ".retarget") {
            retarget_->openProfile(asset.path);
            context_->windowOpen("Retarget") = true;
            context_->focusWindow("Retarget");
            return true;
        }
        if (asset.path.extension() != ".animator") return false;
        openController(asset.path);
        return true;
    }

    void drawFileContextMenu(const AssetInfo& asset) override {
        if (asset.type == AssetType::Animation && asset.path.extension() == ".animator" && ImGui::MenuItem(tr("Open Animator"))) openController(asset.path);
        if (asset.type == AssetType::Animation && asset.path.extension() == ".clip" && ImGui::MenuItem(tr("Open in the Animation window"))) openClip(asset.path);
    }

    // the start ticks are the engine's (written while a game runs): not edited in the Inspector
    bool customizeField(const ComponentDesc& component, const FieldDesc& field, const uint8_t*, FieldWidget& out) override {
        if ((component.name == kAnimationPlayerName && (field.name == "startTick" || field.name == "startTime")) ||
            (component.name == kAnimatorName && field.name == "startTick")) {
            out.kind = FieldWidget::Kind::Hidden;
            return true;
        }
        if (component.name == kAnimationTargetName && field.name == "id") {
            out.readOnly = true;
            out.tooltip = "Given by the Animation window: clips name this part by it.";
            return true;
        }
        if (component.name == kRagdollPartName) {  // made and removed by the server
            out.readOnly = true;
            return true;
        }
        if (component.name == kRagdollLimbName) {
            if (field.name == "owner") out.tooltip = TR_NOOP("The character this limb belongs to. Nothing: this entity.");
            else if (field.name == "bone") out.tooltip = TR_NOOP("Hash of the name of the bone the limb begins with. Usually set by game code (Animation.StartRagdollLimb).");
            else out.tooltip = TR_NOOP("Of the limb's motors. 0: hangs limp, 1: holds the animated pose with a person's strength.");
            return true;
        }
        if (component.name == kRagdollName) {
            static const std::unordered_map<std::string_view, const char*> tooltips{
                {"active", TR_NOOP("The model is a ragdoll: physics moves its bones. Usually switched on by game code (Animation.StartRagdoll).")},
                {"strength", TR_NOOP("Of the motors that hold the animated pose. 0: limp, 1: a person's strength, more: stiffer.")},
                {"balance", TR_NOOP("Of what holds the hips where the animation has them. 0: it falls, 1: it stands.")},
                {"mass", TR_NOOP("kg of all bodies together.")},
                {"torque", TR_NOOP("N·m of a joint's motor at strength 1. 0: from the mass and the model's size.")},
                {"force", TR_NOOP("N that hold the hips at balance 1. 0: four times the weight.")},
                {"frequency", TR_NOOP("Hz: how stiffly the motors go to the pose.")},
                {"damping", TR_NOOP("Of the motors. 1: no overshoot, less: keeps swinging.")},
                {"friction", TR_NOOP("N·m that resist the turning of a limp joint.")},
                {"swing", TR_NOOP("How far a bone without a limit in the rig swings to each side.")},
                {"twist", TR_NOOP("How far a bone without a limit in the rig twists each way.")},
                {"minSize", TR_NOOP("Bones smaller than this part of the model get no body.")},
                {"fade", TR_NOOP("Seconds back to the animation when it is switched off.")},
                {"layer", TR_NOOP("Collision layer (number) of the bodies. One that ignores itself: limbs do not collide with each other.")},
                {"flags", TR_NOOP("1: the entity follows its fallen body. 2: a humanoid gets a body for every bone that is large enough. 4: a humanoid that stands catches a push with steps.")},
                {"inertia", TR_NOOP("The bodies are at least this many times as hard to turn as across their length. Keeps strong motors from shaking.")},
                {"iterations", TR_NOOP("How many times per step the solver works on the joints. 0: as on others. Strong motors need about 20.")},
                {"stepLength", TR_NOOP("Meters from under the hips that a foot reaches with a step. 0: 0.65 of a leg.")},
                {"stepTime", TR_NOOP("Seconds of one step. Quicker steps catch harder pushes.")},
                {"stepHeight", TR_NOOP("Meters a foot rises with a step. 0: a tenth of a leg.")},
                {"fallStrength", TR_NOOP("Times the strength once steps could not keep it up. 0: falls limp, 1: as stiff as it stood.")},
                {"state", TR_NOOP("How it is doing with steps: 0 held, 1 stepping, 2 fallen. Written by the server.")},
            };
            if (const auto it = tooltips.find(field.name); it != tooltips.end()) out.tooltip = it->second;
            if (field.name == "active") out.kind = FieldWidget::Kind::Checkbox;
            if (field.name == "state") out.readOnly = true;
            if (field.name == "swing" || field.name == "twist") out.kind = FieldWidget::Kind::Degrees;
            return true;
        }
        return false;
    }

    void windows(std::vector<WindowEntry>& out) const override {
        out.push_back({"Animator", tr("Animation"), tr("Animator")});
        out.push_back({"Animation", tr("Animation"), tr("Animation")});
        out.push_back({"AnimationPreview", tr("Animation"), tr("Animation Preview")});
        out.push_back({"Retarget", tr("Animation"), tr("Retarget")});
        out.push_back({"PoseLibrary", tr("Animation"), tr("Pose Library")});
    }
    void drawWindows() override {
        bool& open = context_->windowOpen("Animator");
        if (open) animator_.drawWindow(*context_, open);
        bool& poses = context_->windowOpen("PoseLibrary");
        if (poses) poseLibrary_->drawWindow(poses);
        bool& retarget = context_->windowOpen("Retarget");
        if (retarget) retarget_->drawWindow(retarget);
        bool& preview = context_->windowOpen("AnimationPreview");
        if (preview) previewWindow_->drawWindow(preview);
        bool& clips = context_->windowOpen("Animation");
        if (clips) animation_->drawWindow(clips);
        else animation_->stopPreview();  // closed: the scene shows its own values
    }
    void drawMenu(Menu menu) override {
        if (menu == Menu::Gizmos) {
            hitCapsules_->drawMenu();
            ragdolls_->drawMenuItem();
        }
    }
    bool drawComponentExtras(World& world, EntityId entity, const ComponentDesc& component) override {
        if (component.name == kRagdollName || component.name == kRagdollLimbName) ragdolls_->drawInspector(world, entity);
        return false;
    }
    void drawSceneOverlay(const SceneOverlay& view) override {
        hitCapsules_->draw(view);
        animation_->sceneOverlay(view);
        ragdolls_->draw(view);
    }
    void registerPaletteTools(ScenePalette& palette) override { animation_->registerPaletteTools(palette); }
    void sceneTool(SceneToolInput& view) override { animation_->sceneTool(view); }
    void onPlayStarted() override { animation_->onPlayStarted(); }
    void onPlayStopped() override { animation_->onPlayStopped(); }

    bool drawAssetInspector(const AssetInfo& info) override {
        if (info.type != AssetType::Animation) return false;
        if (info.path.extension() == ".animator") return drawControllerInspector(info);
        if (info.path.extension() == ".clip") return drawClipInspector(info);
        if (info.path.extension() != ".blendtree") return false;  // .retarget, .poselib: their own windows
        if (path_ != info.path) {  // another file: (re)load it
            path_ = info.path;
            std::string error;
            loaded_ = readBlendTree(path_, tree_, &error);
            if (!loaded_) error_ = error;
            previewX_ = previewY_ = 0.0f;
        }
        if (!loaded_) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
            return true;
        }
        bool changed = false;
        ImGui::SeparatorText(tr("Blend Tree"));
        int type = tree_.type == BlendTreeType::Simple1D ? 0 : 1;
        const char* types[] = {tr("1D (one parameter)"), tr("2D (two parameters)")};
        if (ImGui::Combo(tr("Type"), &type, types, 2)) {
            tree_.type = type == 0 ? BlendTreeType::Simple1D : BlendTreeType::Freeform2D;
            changed = true;
        }
        changed |= inputText(tree_.type == BlendTreeType::Simple1D ? tr("Parameter") : tr("Parameter X (right)"), tree_.parameterX);
        if (tree_.type == BlendTreeType::Freeform2D) changed |= inputText(tr("Parameter Y (forward)"), tree_.parameterY);
        ::me::editor::ui::hint(tr("Game code: Animation.SetFloat(entity, name, value); Animation.Play(entity, thisBlendTree)."));

        ImGui::SeparatorText(tr("Motions"));
        changed |= drawMotions();
        if (ui::button(tr("Add motion"))) {
            tree_.motions.push_back({});
            changed = true;
        }
        ImGui::SameLine();
        if (ui::button(tr("Add all clips in this folder"))) {
            addFolderClips(context_->assets(), path_.parent_path(), tree_);
            changed = true;
        }
        if (ui::button(tr("Thresholds from root speed"))) {
            computeFromRootVelocity(tree_);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("1D: how fast each clip moved its character (m/s). 2D: where it moved (X right, Y forward). From the import, "
                                       "before the clips were made in place: give the animation files the same Rotate Y as the character."));

        ImGui::SeparatorText(tr("Preview"));
        drawPreview();
        if (changed) save(path_, tree_);
        inspectorPreview_->drawMotion(info, previewX_, previewY_, *previewWindow_, context_->windowOpen("AnimationPreview"));
        return true;
    }

    void registerTools(ToolRegistry& tools) override {
        tools.add(clipTool(context_));
        tools.add({
            .name = "animation_retarget",
            .title = "Retarget clips onto another skeleton",
            .description =
                "Makes clips of one skeleton into .clip files of another (offline: the game plays ordinary clips). source: a model file "
                "with clips (FBX, glTF, BVH motion capture, ...); target: the model to animate; mode 'humanoid' (people: bones found by name "
                "on Mixamo, UE Mannequin, Rigify, VRM, CMU BVH skeletons, rest poses aligned so T- and A-poses agree, hips scaled by leg "
                "length, footIk keeps feet planted), 'names' (a source -> target bone table, filled in from normalized names when omitted) or "
                "'chains' (any creature: sourceChains / targetChains [{name, start, end}] and chains [{source, target, rotation: "
                "relative|copy|off, translation: none|scaled|absolute, ik}]). profile: a .retarget file with all of it. clips: the names "
                "to retarget (default all). output: the folder (default Assets/Animations/Retargeted). detect: true only returns the "
                "humanoid bones found on both. The humanoid / chains given are also saved into the models' .meta when saveRig is true.",
            .input = ToolSchema()
                         .string("source", "The model file whose clips are retargeted, e.g. 'Assets/Mocap/walk.bvh'")
                         .string("target", "The model the clips are for, e.g. 'Assets/Characters/Hero.fbx'")
                         .choice("mode", "humanoid (default), names or chains", {"humanoid", "names", "chains"})
                         .string("profile", "A .retarget file (its settings are used; the others given here override them)")
                         .stringArray("clips", "Clip names (default every clip of the source)")
                         .string("output", "Folder for the .clip files")
                         .property("names", {{"type", "array"}, {"description", "names mode: [[sourceBone, targetBone], ...]"}, {"items", {{"type", "array"}}}})
                         .object("sourceHumanoid", "humanoid mode: {\"Hips\": \"bone\", \"LeftUpperArm\": ...} (default: found by name)")
                         .object("targetHumanoid", "humanoid mode: the target's bones")
                         .property("sourceChains", {{"type", "array"}, {"items", {{"type", "object"}}}})
                         .property("targetChains", {{"type", "array"}, {"items", {{"type", "object"}}}})
                         .property("chains", {{"type", "array"}, {"items", {{"type", "object"}}}})
                         .boolean("scaleHips", "Scale the hips' movement (default true)")
                         .boolean("footIk", "humanoid: feet where the source's are")
                         .boolean("saveRig", "Save the humanoid descriptions / chains into the models' .meta")
                         .boolean("detect", "Only return the humanoid bones found on both models"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runRetargetTool(args); },
        });
        tools.add({
            .name = "animation_preview",
            .title = "Preview a clip on an entity",
            .description =
                "Shows a .clip on an entity of the open scene at a time, in the editor's Scene view (the Animation window's "
                "preview): the fields its tracks drive take the clip's values and bones are posed, but the scene does not change "
                "(saving, undo and play mode see the scene's own values). stop: true ends the preview. Returns the values the "
                "tracks show (the next frame shows them in the view).",
            .input = ToolSchema()
                         .integer("entity", "An entity of the open scene (the clip's self)")
                         .string("path", "The .clip, e.g. 'Assets/Animations/Door.clip'")
                         .number("time", "Seconds into the clip")
                         .boolean("stop", "End the preview (the fields get their own values back)")
                         .string("previewModel", "Instead: show this skinned model (asset id) in the Animation Preview window; returns its renders so far and the CPU ms of the last one")
                         .string("previewClip", "With previewModel: a clip of the model (or of previewClipFile)")
                         .string("previewClipFile", "With previewModel: a .clip / .blendtree / model file (asset id) holding the clip"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runPreviewTool(args); },
        });
        tools.add({
            .name = "animation_pose",
            .title = "Pose bones of a clip",
            .description =
                "Poses the skeleton of an entity's Model in a .clip at a time, the way the Animation window does (keys at that "
                "time, one undo step of the window, then saved). op: 'bones' (only report), 'mirrorPose' (left <-> right at the time), "
                "'mirrorClip' (the whole clip's bone motion mirrored), 'ik' (bone reaches target, a world point; chain = bones that "
                "turn: 2 bends a limb, more uses FABRIK), 'move' (bone moved by offset, world), 'rotate' (bone's local rotation set to "
                "euler degrees), 'insert' (a pose of a .poselib keyed with weight, mirrored if asked), 'capture' (the pose shown - every "
                "bone, or bone and the bones below it - stored in a .poselib under pose). pins: bones that stay where they are while "
                "the others move (their chains bend). Returns every bone's world position afterwards and its mirror partner.",
            .input = ToolSchema()
                         .integer("entity", "An entity of the open scene with a skinned Model", true)
                         .string("path", "The .clip, e.g. 'Assets/Animations/Wave.clip'", true)
                         .choice("op", "What to do (default bones)", {"bones", "mirrorPose", "mirrorClip", "ik", "move", "rotate", "insert", "capture"})
                         .number("time", "Seconds into the clip (default 0)")
                         .string("bone", "ik / move / rotate: the bone; capture: the top of the bones to store")
                         .property("target", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "ik: [x, y, z] world"}})
                         .property("offset", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "move: [x, y, z] world"}})
                         .property("euler", {{"type", "array"}, {"items", {{"type", "number"}}}, {"description", "rotate: [pitch, yaw, roll] degrees"}})
                         .integer("chain", "ik and pins: bones that turn (2..6, default 2)")
                         .stringArray("pins", "Bones that keep their place (e.g. ['LeftFoot', 'RightFoot'] while the hips move down)")
                         .string("library", "insert / capture: the .poselib, e.g. 'Assets/Animations/Hands.poselib' (capture creates it)")
                         .string("pose", "insert / capture: the pose's name")
                         .number("weight", "insert: 0..1 (default 1)")
                         .boolean("mirrored", "insert: the pose mirrored")
                         .boolean("save", "Write the .clip (default true)"),
            .handler =
                [this](const ToolArgs& args, ToolCall&) {
                    const EntityId e = static_cast<EntityId>(args.integer("entity", 0));
                    if (!context_->editWorld().alive(e)) throw ToolError("no entity " + std::to_string(e) + " in the open scene");
                    const fs::path path = resolvePath(args.string("path"));
                    if (path.extension() != ".clip" || !fs::exists(path)) throw ToolError("'" + args.string("path") + "' is not a .clip");
                    context_->selectEntity(e);
                    openClip(path);
                    nlohmann::json out;
                    std::string error;
                    if (!animation_->poseTool(e, path, args.all(), out, error)) throw ToolError(error);
                    return ToolResult::json(out);
                },
        });
        tools.add({
            .name = "animation_blendtree",
            .title = "Create / change a blend tree",
            .description =
                "Writes a .blendtree under Assets/: clips mixed by one parameter (type '1d': thresholds, e.g. idle 0 / walk 1.4 / run "
                "4 by 'Speed') or two (type '2d': positions, X = right, Y = forward, e.g. strafing). Motions name a model file and one of "
                "its clips (model_import lists clips with their rootSpeed). fromRootVelocity = true sets thresholds / positions from how "
                "fast and where each clip moved (needs the animation files imported with the character's rotateY). folderClips = a "
                "folder whose models' clips are all added. Game code plays it with Animation.Play(entity, blendTreeAssetRef) and drives "
                "it with Animation.SetFloat(entity, parameter, value). Returns the tree with every motion's clip length and root speed.",
            .input = ToolSchema()
                         .string("path", "The .blendtree, e.g. 'Assets/Models/Player/Locomotion.blendtree' (created if missing)", true)
                         .choice("type", "1d (default) or 2d", {"1d", "2d"})
                         .string("parameterX", "1D: the parameter (default 'Speed'); 2D: the horizontal one (right)")
                         .string("parameterY", "2D: the vertical parameter (forward)")
                         .property("motions",
                                   {{"type", "array"},
                                    {"description", "Replaces the motions: [{\"model\": \"Assets/.../walking.fbx\", \"clip\": \"walking\", \"threshold\": 1.4} "
                                                    "or with \"position\": [x, y]; optional \"speed\"}]"},
                                    {"items", {{"type", "object"}}}})
                         .string("folderClips", "Add every clip of the models in this folder, e.g. 'Assets/Models/Player'")
                         .boolean("fromRootVelocity", "Set thresholds / positions from the clips' root velocity"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runTool(args); },
        });
        tools.add({
            .name = "animation_controller",
            .title = "Create / change an animator controller",
            .description =
                "Writes an .animator under Assets/: a state machine of animations. The server runs it "
                "(state, gameplay events), clients follow its state and blend the poses. Give the whole controller: parameters "
                "[{name, type: float|bool|trigger, default}], states [{name, motion: a model file (+ clip) or a .blendtree, speed, loop, "
                "position: [x, y] in the graph, events: [{name, time: 0..1 of the state, server: true = gameplay event on the server, false = "
                "cosmetic on clients}]}], defaultState, transitions [{from: state or 'Any', to, conditions: [{parameter, op: > < == != true "
                "false trigger, value}], exitTime (normalized, omit for none), duration (seconds of fade), blend (inertial by default: only the new state plays and the pose difference decays; crossfade: both play, mixed)}]. layers: up to 3 more state "
                "machines over the base, on the same parameters [{name, blend: override|additive, weight 0..1, weightParameter (a float "
                "parameter multiplying it), mask: {preset: upperBody|lowerBody|head|arms|leftArm|rightArm|legs, bones: [names, each with "
                "the bones below], exclude: [...]}, states, transitions, defaultState}] - e.g. an upper-body attack layer over walking. "
                "Omitted parts are kept from the existing file. Game code: Animation.UseController(entity, controller) on the server "
                "(component Animator), Animation.SetFloat / SetBool / SetTrigger, Animation.IsInState(entity, state[, layer]), "
                "Animation.SetLayerWeight(entity, layer, weight); events arrive as AnimationEvent on the EventBus (gameplay events of "
                "every layer on the server).",
            .input = ToolSchema()
                         .string("path", "The .animator, e.g. 'Assets/Models/Player/Player.animator' (created if missing)", true)
                         .property("parameters", {{"type", "array"}, {"description", "Replaces the parameters"}, {"items", {{"type", "object"}}}})
                         .property("states", {{"type", "array"}, {"description", "Replaces the states (motion: an asset path or id)"}, {"items", {{"type", "object"}}}})
                         .property("transitions", {{"type", "array"}, {"description", "Replaces the transitions"}, {"items", {{"type", "object"}}}})
                         .string("defaultState", "The state an entity starts in (default: the first one)")
                         .property("layers", {{"type", "array"}, {"description", "Replaces the layers (each with its own states and transitions)"}, {"items", {{"type", "object"}}}})
                         .boolean("open", "Show it in the editor's Animator window"),
            .handler = [this](const ToolArgs& args, ToolCall&) { return runControllerTool(args); },
        });
    }

private:
    fs::path resolvePath(const std::string& p) const {
        fs::path path = pathFromUtf8(p);
        if (path.is_relative()) path = context_->project().root / path;
        return path.lexically_normal();
    }

    ToolResult runRetargetTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        auto modelOf = [&](const std::string& ref) -> const AssetInfo* {
            if (ref.empty()) return nullptr;
            if (const AssetInfo* i = assets.find(AssetDatabase::idFromString(ref))) return i;
            const AssetInfo* i = assets.findByPath(resolvePath(ref));
            if (!i || i->type != AssetType::Model) throw ToolError("'" + ref + "' is not a model file");
            return i;
        };
        anim::RetargetProfile profile;
        if (args.has("profile")) {
            std::string error;
            if (!anim::readRetargetProfile(resolvePath(args.string("profile")), profile, &error)) throw ToolError(error);
        }
        if (const AssetInfo* s = modelOf(args.string("source", ""))) profile.source = s->id;
        if (const AssetInfo* t = modelOf(args.string("target", ""))) profile.target = t->id;
        if (!profile.source || !profile.target) throw ToolError("source and target are needed (or a profile with them)");
        auto src = anim::AnimationAssets::instance().skeleton(profile.source), dst = anim::AnimationAssets::instance().skeleton(profile.target);
        if (!src || !dst) throw ToolError("the source or the target has no skeleton (import them first)");
        const AssetInfo* sourceInfo = assets.find(profile.source);
        const AssetInfo* targetInfo = assets.find(profile.target);
        const ModelRig sourceRig = readModelRig(sourceInfo->path), targetRig = readModelRig(targetInfo->path);
        if (!profile.sourceHumanoid.mapped()) profile.sourceHumanoid = sourceRig.humanoid.mapped() ? sourceRig.humanoid : anim::detectHumanoid(*src);
        if (!profile.targetHumanoid.mapped()) profile.targetHumanoid = targetRig.humanoid.mapped() ? targetRig.humanoid : anim::detectHumanoid(*dst);
        if (profile.sourceChains.empty()) profile.sourceChains = sourceRig.chains;
        if (profile.targetChains.empty()) profile.targetChains = targetRig.chains;
        if (args.boolean("detect", false))
            return ToolResult::json(nlohmann::json{{"sourceHumanoid", profile.sourceHumanoid.toJson()}, {"sourceComplete", profile.sourceHumanoid.complete()},
                                                   {"targetHumanoid", profile.targetHumanoid.toJson()}, {"targetComplete", profile.targetHumanoid.complete()}});
        // what the call gives overrides the profile
        nlohmann::json j = profile.toJson();
        for (const char* key : {"mode", "names", "sourceChains", "targetChains", "chains", "scaleHips", "footIk"})
            if (args.has(key)) j[key] = args.get(key);
        if (args.has("sourceHumanoid")) j["sourceHumanoid"] = args.get("sourceHumanoid");
        if (args.has("targetHumanoid")) j["targetHumanoid"] = args.get("targetHumanoid");
        std::string error;
        if (!anim::RetargetProfile::fromJson(j, profile, &error)) throw ToolError(error);
        if (args.boolean("saveRig", false)) {
            writeModelRig(sourceInfo->path, {profile.sourceHumanoid, profile.sourceChains});
            writeModelRig(targetInfo->path, {profile.targetHumanoid, profile.targetChains});
        }
        fs::path folder = resolvePath(args.string("output", "Assets/Animations/Retargeted"));
        std::vector<std::string> errors;
        const std::vector<fs::path> files = retargetToFiles(*context_, profile, args.strings("clips"), folder, errors);
        nlohmann::json written = nlohmann::json::array();
        for (const fs::path& f : files) written.push_back(pathToUtf8(f.lexically_relative(context_->project().root).generic_u8string()));
        nlohmann::json out{{"written", written}, {"mode", anim::retargetModeName(profile.mode)}};
        if (!errors.empty()) out["problems"] = errors;
        if (files.empty() && !errors.empty()) throw ToolError(errors.front());
        return ToolResult::json(out);
    }

    ToolResult runPreviewTool(const ToolArgs& args) {
        if (args.has("previewModel")) {  // the Animation Preview window: a model and a clip, and what it costs
            const uint64_t model = AssetDatabase::idFromString(args.string("previewModel"));
            if (args.has("previewClipFile") || args.has("previewClip"))
                previewWindow_->show(model, {args.has("previewClipFile") ? AssetDatabase::idFromString(args.string("previewClipFile")) : model, args.string("previewClip", "")});
            context_->windowOpen("AnimationPreview") = true;
            return ToolResult::json(nlohmann::json{{"renders", previewWindow_->renders()}, {"lastRenderMs", previewWindow_->lastRenderMs()}});
        }
        if (args.boolean("stop", false)) {
            animation_->stopPreview();
            return ToolResult::json(nlohmann::json{{"stopped", true}});
        }
        const EntityId e = static_cast<EntityId>(args.integer("entity", 0));
        if (!context_->editWorld().alive(e)) throw ToolError("no entity " + std::to_string(e) + " in the open scene");
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != ".clip" || !fs::exists(path)) throw ToolError("'" + args.string("path") + "' is not a .clip");
        context_->selectEntity(e);
        openClip(path);
        std::string error;
        nlohmann::json values;
        if (!animation_->previewNow(e, path, static_cast<float>(args.number("time", 0.0)), values, &error)) throw ToolError(error);
        return ToolResult::json(nlohmann::json{{"entity", e}, {"time", args.number("time", 0.0)}, {"values", values}});
    }

    ToolResult runControllerTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != ".animator") throw ToolError("The path must end with .animator.");
        const auto rel = path.lexically_relative(assets.assetsDir().lexically_normal());
        if (rel.empty() || *rel.begin() == "..") throw ToolError("The controller must be under Assets/.");
        std::error_code ec;
        nlohmann::json j = nlohmann::json::object();
        if (fs::exists(path, ec)) {
            anim::AnimatorController existing;
            std::string error;
            if (!anim::readAnimatorController(path, existing, &error)) throw ToolError(error);
            j = existing.toJson();
        }
        if (args.has("parameters")) j["parameters"] = args.get("parameters");
        if (args.has("transitions")) j["transitions"] = args.get("transitions");
        if (args.has("defaultState")) j["defaultState"] = args.string("defaultState");
        // motions given as paths -> ids (a model's first clip when none is named); new states laid out in rows
        auto resolveStates = [&](nlohmann::json& states) {
            if (!states.is_array()) throw ToolError("states must be an array.");
            for (size_t i = 0; i < states.size(); ++i) {
                nlohmann::json& sj = states[i];
                if (!sj.is_object()) throw ToolError("Every state is an object: {\"name\", \"motion\", ...}.");
                if (!sj.contains("position")) sj["position"] = {static_cast<float>(i % 4) * 200.0f - 300.0f, static_cast<float>(i / 4) * 110.0f};
                const std::string ref = sj.value("motion", std::string());
                if (ref.empty() || AssetDatabase::idFromString(ref)) continue;
                const AssetInfo* info = assets.findByPath(resolvePath(ref));
                if (!info || (info->type != AssetType::Model && info->path.extension() != ".blendtree" && info->path.extension() != ".clip"))
                    throw ToolError("'" + ref + "' is not a model, a .clip or a blend tree.");
                sj["motion"] = AssetDatabase::idToString(info->id);
                if (info->type == AssetType::Model && !sj.contains("clip"))
                    if (auto set = clipsOf(info->id); set && !set->clips.empty()) sj["clip"] = set->clips.front().name;
            }
        };
        if (args.has("states")) {
            nlohmann::json states = args.get("states");
            resolveStates(states);
            j["states"] = states;
            if (!j.contains("defaultState") && !states.empty()) j["defaultState"] = states.front().value("name", std::string());
        }
        if (args.has("layers")) {
            nlohmann::json layers = args.get("layers");
            if (!layers.is_array()) throw ToolError("layers must be an array.");
            if (layers.size() > static_cast<size_t>(anim::AnimatorController::kMaxLayers - 1)) throw ToolError("at most 3 layers (and the base)");
            for (nlohmann::json& lj : layers) {
                if (!lj.is_object()) throw ToolError("Every layer is an object: {\"name\", \"states\", ...}.");
                if (lj.contains("states")) {
                    resolveStates(lj["states"]);
                    if (!lj.contains("defaultState") && !lj["states"].empty()) lj["defaultState"] = lj["states"].front().value("name", std::string());
                }
            }
            j["layers"] = layers;
        }
        j["version"] = 1;
        anim::AnimatorController controller;
        std::string error;
        std::vector<std::string> warnings;
        if (!anim::AnimatorController::fromJson(j, controller, &error, &warnings)) throw ToolError(error);
        for (int l = 0; l < controller.layerCount(); ++l)
            for (const anim::AnimatorStateDef& s : controller.layerMachine(l).states) {
                const std::string where = l == 0 ? std::string() : "layer " + controller.layers[static_cast<size_t>(l) - 1].name + ": ";
                if (!s.motion) {
                    if (l == 0) warnings.push_back("state '" + s.name + "' has no motion (bind pose)");  // a layer's empty state is normal
                } else if (const AssetInfo* info = assets.find(s.motion); info && info->type == AssetType::Model) {
                    auto set = clipsOf(s.motion);
                    if (!set || !set->find(s.clip)) warnings.push_back(where + "state '" + s.name + "': no clip '" + s.clip + "' in " + info->relative);
                }
            }
        if (controller.parameters.size() > static_cast<size_t>(me::AnimationParameters::kSlots))
            warnings.push_back("more than 8 parameters: an entity holds only 8");
        fs::create_directories(path.parent_path(), ec);
        if (!anim::writeAnimatorController(path, controller, &error)) throw ToolError(error);
        context_->refreshAssets();
        animator_.reloadIfShowing(path);
        if (args.boolean("open", false)) openController(path);
        const AssetInfo* info = assets.findByPath(path);
        nlohmann::json out = controller.toJson();
        auto readable = [&](nlohmann::json& states) {  // motions as paths, for the reader
            for (nlohmann::json& sj : states)
                if (const AssetInfo* m = assets.find(AssetDatabase::idFromString(sj.value("motion", std::string())))) sj["motion"] = m->relative;
        };
        readable(out["states"]);
        if (out.contains("layers"))
            for (nlohmann::json& lj : out["layers"]) readable(lj["states"]);
        out["path"] = info ? info->relative : pathToUtf8(path);
        out["assetId"] = info ? AssetDatabase::idToString(info->id) : "";
        if (!warnings.empty()) out["warnings"] = warnings;
        return ToolResult::json(out);
    }

    void openClip(const fs::path& path) {
        animation_->open(path);
        context_->windowOpen("Animation") = true;
        context_->focusWindow("Animation");
    }

    void openController(const fs::path& path) {
        if (animator_.file() != path) animator_.open(path);
        context_->windowOpen("Animator") = true;
        context_->focusWindow("Animator");
    }

    void createClip(const fs::path& folder) {
        anim::ClipSource clip;
        const fs::path file = uniqueFile(folder, "New Clip", ".clip");
        clip.name = pathToUtf8(file.stem());
        std::string error;
        if (!anim::writeClipSource(file, clip, &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }

    void createController(const fs::path& folder) {
        anim::AnimatorController c;
        anim::AnimatorStateDef idle;
        idle.name = "Idle";
        idle.hash = anim::nameHash(idle.name);
        c.states.push_back(idle);
        const fs::path file = uniqueFile(folder, "New Animator", ".animator");
        std::string error;
        if (!anim::writeAnimatorController(file, c, &error)) {
            logError("{}", error);
            return;
        }
        context_->refreshAssets();
        context_->selectFile(file);
    }

    // A .clip: what it holds, open it, its preview on a model.
    bool drawClipInspector(const AssetInfo& info) {
        std::error_code ec;
        const auto stamp = fs::last_write_time(info.path, ec);
        if (clipPath_ != info.path || stamp != clipStamp_) {
            clipPath_ = info.path;
            clipStamp_ = stamp;
            clipError_.clear();
            clipLoaded_ = anim::readClipSource(info.path, clip_, &clipError_);
        }
        ImGui::SeparatorText(tr("Animation Clip"));
        if (!clipLoaded_) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", clipError_.c_str());
            return true;
        }
        if (ui::button(tr("Open in the Animation window"))) openClip(info.path);
        size_t bones = 0, fields = 0, keys = 0;
        for (const anim::SourceTrack& t : clip_.tracks) {
            (t.isBone() ? bones : fields) += 1;
            for (const anim::Curve& c : t.curves) keys += c.keys.size();
        }
        ImGui::Text("%s: %.2f s, %s %s", tr("Length"), clip_.length, clip_.loop ? tr("loop") : tr("once"), clip_.base.valid() ? tr("(correction layer)") : "");
        ImGui::Text("%s: %zu, %s: %zu, %s: %zu, %s: %zu", tr("Bone tracks"), bones, tr("Field tracks"), fields, tr("Keys"), keys, tr("Events"), clip_.events.size());
        for (const std::string& p : clip_.validate()) ui::helpBox(p.c_str(), 2);
        ui::hint(tr("Game code: Animation.Play(entity, thisClip); or the clip of an Animator state or a blend tree."));
        if (bones) inspectorPreview_->drawMotion(info, 0.0f, 0.0f, *previewWindow_, context_->windowOpen("AnimationPreview"));
        return true;
    }

    bool drawControllerInspector(const AssetInfo& info) {
        std::error_code ec;
        const auto stamp = fs::last_write_time(info.path, ec);
        if (controllerPath_ != info.path || stamp != controllerStamp_) {  // another file, or the Animator window saved it
            controllerPath_ = info.path;
            controllerStamp_ = stamp;
            std::string error;
            controllerLoaded_ = anim::readAnimatorController(info.path, controller_, &error);
            controllerError_ = error;
        }
        ImGui::SeparatorText(tr("Animator Controller"));
        if (!controllerLoaded_) {
            ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", controllerError_.c_str());
            return true;
        }
        if (ui::button(tr("Open Animator"))) openController(info.path);
        ImGui::Text("%s: %zu, %s: %zu, %s: %zu", tr("States"), controller_.states.size(), tr("Transitions"), controller_.transitions.size(), tr("Parameters"),
                    controller_.parameters.size());
        for (size_t i = 0; i < controller_.states.size(); ++i) {
            const anim::AnimatorStateDef& s = controller_.states[i];
            ImGui::BulletText("%s%s  -  %s", s.name.c_str(), static_cast<int>(i) == controller_.defaultState ? tr(" (default)") : "",
                              s.motion ? (s.clip.empty() ? context_->assets().displayName(s.motion).c_str() : s.clip.c_str()) : "-");
        }
        ::me::editor::ui::hint(tr("Server code: add the Animator component with this controller; Animation.SetFloat / SetBool / SetTrigger drive it."));
        return true;
    }

    ToolResult runTool(const ToolArgs& args) {
        AssetDatabase& assets = context_->assets();
        const fs::path path = resolvePath(args.string("path"));
        if (path.extension() != ".blendtree") throw ToolError("The path must end with .blendtree.");
        const auto rel = path.lexically_relative(assets.assetsDir().lexically_normal());
        if (rel.empty() || *rel.begin() == "..") throw ToolError("The blend tree must be under Assets/.");
        BlendTree tree;
        std::error_code ec;
        if (fs::exists(path, ec)) {
            std::string error;
            if (!readBlendTree(path, tree, &error)) throw ToolError(error);
        }
        if (args.has("type")) tree.type = args.string("type") == "2d" ? BlendTreeType::Freeform2D : BlendTreeType::Simple1D;
        if (args.has("parameterX")) tree.parameterX = args.string("parameterX");
        if (args.has("parameterY")) tree.parameterY = args.string("parameterY");
        auto modelId = [&](const std::string& ref) -> uint64_t {
            if (const AssetId id = AssetDatabase::idFromString(ref); id && assets.find(id)) return id;
            const AssetInfo* info = assets.findByPath(resolvePath(ref));
            // a model's clips, or a .clip of the project (a retargeted or edited clip plays in a blend tree too)
            const bool clipFile = info && info->type == AssetType::Animation && info->path.extension() == ".clip";
            if (!info || (info->type != AssetType::Model && !clipFile))
                throw ToolError("'" + ref + "' is not a model or a .clip asset.");
            return info->id;
        };
        if (args.has("motions")) {
            const nlohmann::json& list = args.get("motions");
            if (!list.is_array()) throw ToolError("motions must be an array.");
            tree.motions.clear();
            for (const nlohmann::json& mj : list) {
                if (!mj.is_object()) throw ToolError("Every motion is an object: {\"model\", \"clip\", ...}.");
                BlendMotion m;
                m.model = modelId(mj.value("model", std::string()));
                m.clip = mj.value("clip", std::string());
                m.threshold = mj.value("threshold", 0.0f);
                if (mj.contains("position") && mj["position"].is_array() && mj["position"].size() == 2) {
                    m.x = mj["position"][0].get<float>();
                    m.y = mj["position"][1].get<float>();
                }
                m.speed = mj.value("speed", 1.0f);
                tree.motions.push_back(std::move(m));
            }
        }
        if (args.has("folderClips")) {
            const fs::path folder = resolvePath(args.string("folderClips"));
            if (!fs::is_directory(folder, ec)) throw ToolError("'" + args.string("folderClips") + "' is not a folder.");
            addFolderClips(assets, folder, tree);
        }
        if (args.boolean("fromRootVelocity", false)) computeFromRootVelocity(tree);
        nlohmann::json problems = nlohmann::json::array();
        nlohmann::json motions = nlohmann::json::array();
        for (const BlendMotion& m : tree.motions) {
            const anim::AnimationClip* c = clipOf(m);
            if (!c) problems.push_back("no clip '" + m.clip + "' in " + assets.displayName(m.model));
            nlohmann::json mj{{"model", assets.find(m.model) ? assets.find(m.model)->relative : AssetDatabase::idToString(m.model)}, {"clip", m.clip}};
            if (tree.type == BlendTreeType::Simple1D) mj["threshold"] = m.threshold;
            else mj["position"] = {m.x, m.y};
            if (c) {
                mj["seconds"] = c->duration;
                mj["rootSpeed"] = std::sqrt(c->rootVelocity.x * c->rootVelocity.x + c->rootVelocity.z * c->rootVelocity.z);
            }
            motions.push_back(std::move(mj));
        }
        fs::create_directories(path.parent_path(), ec);
        std::string error;
        if (!writeBlendTree(path, tree, &error)) throw ToolError(error);
        context_->refreshAssets();
        if (path == path_) path_.clear();  // the inspector reloads it
        const AssetInfo* info = assets.findByPath(path);
        nlohmann::json out{{"path", info ? info->relative : pathToUtf8(path)},
                           {"assetId", info ? AssetDatabase::idToString(info->id) : ""},
                           {"type", tree.type == BlendTreeType::Simple1D ? "1d" : "2d"},
                           {"parameterX", tree.parameterX},
                           {"motions", motions}};
        if (tree.type == BlendTreeType::Freeform2D) out["parameterY"] = tree.parameterY;
        if (!problems.empty()) out["problems"] = problems;
        return ToolResult::json(out);
    }

    void create(const fs::path& folder, BlendTreeType type) {
        BlendTree tree;
        tree.type = type;
        if (type == BlendTreeType::Freeform2D) tree.parameterX = "X", tree.parameterY = "Y";
        const fs::path file = uniqueFile(folder, type == BlendTreeType::Simple1D ? "New Blend Tree" : "New 2D Blend Tree", ".blendtree");
        if (!save(file, tree)) return;
        context_->refreshAssets();
        context_->selectFile(file);
    }

    static bool inputText(const char* label, std::string& value) {
        char buf[64];
        std::strncpy(buf, value.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (!ImGui::InputText(label, buf, sizeof(buf)) && !ImGui::IsItemDeactivatedAfterEdit()) return false;
        if (value == buf) return false;
        value = buf;
        return true;
    }

    bool drawMotions() {
        bool changed = false;
        AssetDatabase& assets = context_->assets();
        const bool oneD = tree_.type == BlendTreeType::Simple1D;
        int remove = -1;
        if (!ImGui::BeginTable("##motions", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) return false;
        ImGui::TableSetupColumn(tr("Model"), ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn(tr("Clip"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn(oneD ? tr("Threshold") : tr("Position"), ImGuiTableColumnFlags_WidthStretch, oneD ? 0.6f : 1.0f);
        ImGui::TableSetupColumn(tr("Speed"), ImGuiTableColumnFlags_WidthStretch, 0.5f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 22.0f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < tree_.motions.size(); ++i) {
            BlendMotion& m = tree_.motions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const std::string modelName = m.model ? assets.displayName(m.model) : tr("(model)");
            if (ImGui::BeginCombo("##model", modelName.c_str())) {
                std::vector<const AssetInfo*> models;
                for (const AssetInfo* info : assets.all())
                    if (info->type == AssetType::Model) models.push_back(info);
                std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
                for (const AssetInfo* info : models)
                    if (ImGui::Selectable(info->relative.c_str(), info->id == m.model)) {
                        m.model = info->id;
                        if (auto set = clipsOf(m.model); set && !set->clips.empty() && !set->find(m.clip)) m.clip = set->clips.front().name;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            // drop a model from the Project panel on the row
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                    AssetId id;
                    std::memcpy(&id, p->Data, sizeof(id));
                    if (const AssetInfo* info = assets.find(id); info && info->type == AssetType::Model) {
                        m.model = id;
                        if (auto set = clipsOf(m.model); set && !set->clips.empty() && !set->find(m.clip)) m.clip = set->clips.front().name;
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            const bool missing = m.model && !clipOf(m);
            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
            if (ImGui::BeginCombo("##clip", m.clip.empty() ? "-" : m.clip.c_str())) {
                if (auto set = clipsOf(m.model))
                    for (const anim::AnimationClip& c : set->clips)
                        if (ImGui::Selectable(c.name.c_str(), c.name == m.clip)) {
                            m.clip = c.name;
                            changed = true;
                        }
                ImGui::EndCombo();
            }
            if (missing) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The model has no clip with this name."));
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            if (oneD) {
                ImGui::DragFloat("##t", &m.threshold, 0.01f, 0, 0, "%.2f");
            } else {
                float p[2] = {m.x, m.y};
                if (ImGui::DragFloat2("##p", p, 0.01f, 0, 0, "%.2f")) m.x = p[0], m.y = p[1];
            }
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            ImGui::DragFloat("##s", &m.speed, 0.01f, -4.0f, 4.0f, "%.2f");
            changed |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::TableNextColumn();
            if (ui::smallButton("x")) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (remove >= 0) {
            tree_.motions.erase(tree_.motions.begin() + remove);
            changed = true;
        }
        return changed;
    }

    // The weights of the motions for a parameter value picked here (no game running needed).
    void drawPreview() {
        if (tree_.motions.empty()) {
            ImGui::TextDisabled("%s", tr("No motions yet."));
            return;
        }
        const bool oneD = tree_.type == BlendTreeType::Simple1D;
        float lo = 0, hi = 1, loY = -1, hiY = 1;
        for (const BlendMotion& m : tree_.motions) {
            lo = std::min(lo, oneD ? m.threshold : m.x);
            hi = std::max(hi, oneD ? m.threshold : m.x);
            loY = std::min(loY, m.y);
            hiY = std::max(hiY, m.y);
        }
        std::vector<float> w;
        if (oneD) {
            ImGui::SliderFloat(tree_.parameterX.c_str(), &previewX_, lo, hi, "%.2f");
            blendWeights(tree_, previewX_, 0, w);
        } else {
            // a square plot: motions as dots, the preview point dragged with the mouse
            const float size = std::min(ImGui::GetContentRegionAvail().x, 260.0f);
            const ImVec2 o = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(o, ImVec2(o.x + size, o.y + size), ui::color(ui::Role::Canvas));
            const float ext = std::max({std::fabs(lo), std::fabs(hi), std::fabs(loY), std::fabs(hiY), 0.5f}) * 1.15f;
            auto toScreen = [&](float x, float y) { return ImVec2(o.x + (x / ext * 0.5f + 0.5f) * size, o.y + (0.5f - y / ext * 0.5f) * size); };
            dl->AddLine(toScreen(-ext, 0), toScreen(ext, 0), ui::color(ui::Role::GridMajor));
            dl->AddLine(toScreen(0, -ext), toScreen(0, ext), ui::color(ui::Role::GridMajor));
            ImGui::InvisibleButton("##plot", ImVec2(size, size));
            if (ImGui::IsItemActive()) {
                const ImVec2 mp = ImGui::GetIO().MousePos;
                previewX_ = ((mp.x - o.x) / size - 0.5f) * 2.0f * ext;
                previewY_ = (0.5f - (mp.y - o.y) / size) * 2.0f * ext;
            }
            blendWeights(tree_, previewX_, previewY_, w);
            for (size_t i = 0; i < tree_.motions.size(); ++i) {
                const ImVec2 p = toScreen(tree_.motions[i].x, tree_.motions[i].y);
                dl->AddCircleFilled(p, 3.0f + 6.0f * w[i], ui::hueColor(ui::Hue::Pink));
                dl->AddText(ImVec2(p.x + 6, p.y - 7), ui::color(ui::Role::Text), tree_.motions[i].clip.c_str());
            }
            dl->AddCircle(toScreen(previewX_, previewY_), 5.0f, ui::color(ui::Role::Highlight), 0, 2.0f);
            ImGui::Text("%s = %.2f, %s = %.2f", tree_.parameterX.c_str(), previewX_, tree_.parameterY.c_str(), previewY_);
        }
        for (size_t i = 0; i < tree_.motions.size(); ++i) {
            ImGui::ProgressBar(w[i], ImVec2(80, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted(tree_.motions[i].clip.empty() ? "-" : tree_.motions[i].clip.c_str());
        }
    }

    fs::path path_;
    BlendTree tree_;
    bool loaded_ = false;
    std::string error_;
    float previewX_ = 0, previewY_ = 0;
    AnimatorWindow animator_;
    fs::path clipPath_;
    fs::file_time_type clipStamp_{};
    anim::ClipSource clip_;
    bool clipLoaded_ = false;
    std::string clipError_;
    std::unique_ptr<AnimationWindow> animation_;
    std::unique_ptr<PreviewWindow> previewWindow_;
    std::unique_ptr<InspectorPreview> inspectorPreview_;
    std::unique_ptr<RetargetWindow> retarget_;
    std::unique_ptr<PoseLibraryWindow> poseLibrary_;
    std::unique_ptr<HitCapsuleOverlay> hitCapsules_;
    std::unique_ptr<RagdollOverlay> ragdolls_;  // the planned bodies in the Scene view
    fs::path controllerPath_;
    fs::file_time_type controllerStamp_{};
    anim::AnimatorController controller_;
    bool controllerLoaded_ = false;
    std::string controllerError_;
};

}  // namespace

std::unique_ptr<EditorPackage> createAnimationEditor() { return std::make_unique<AnimationEditor>(); }

}  // namespace me::editor
