// Animation Studio: the toolbar, the body picker, the outliner, the inspector (bone, joint limit, rig) and the
// timeline.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "StudioRigFiles.h"
#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/Retarget.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/editor/Timeline.h"

namespace me::editor {
using namespace me::anim;
namespace fs = std::filesystem;

namespace {
constexpr float kDeg = 0.0174532925f;

// Where each humanoid bone sits on the picker's figure (0..1 of its box; the character faces you, so its left is
// on the right).
struct PickerSpot {
    HumanBone bone;
    float x, y;
};
const PickerSpot kSpots[] = {
    {HumanBone::Head, 0.50f, 0.07f},          {HumanBone::Neck, 0.50f, 0.15f},          {HumanBone::UpperChest, 0.50f, 0.22f},
    {HumanBone::Chest, 0.50f, 0.29f},         {HumanBone::Spine, 0.50f, 0.38f},         {HumanBone::Hips, 0.50f, 0.48f},
    {HumanBone::LeftShoulder, 0.60f, 0.19f},  {HumanBone::LeftUpperArm, 0.70f, 0.22f},  {HumanBone::LeftLowerArm, 0.79f, 0.34f},
    {HumanBone::LeftHand, 0.87f, 0.45f},      {HumanBone::RightShoulder, 0.40f, 0.19f}, {HumanBone::RightUpperArm, 0.30f, 0.22f},
    {HumanBone::RightLowerArm, 0.21f, 0.34f}, {HumanBone::RightHand, 0.13f, 0.45f},     {HumanBone::LeftUpperLeg, 0.58f, 0.54f},
    {HumanBone::LeftLowerLeg, 0.60f, 0.72f},  {HumanBone::LeftFoot, 0.61f, 0.89f},      {HumanBone::LeftToes, 0.64f, 0.96f},
    {HumanBone::RightUpperLeg, 0.42f, 0.54f}, {HumanBone::RightLowerLeg, 0.40f, 0.72f}, {HumanBone::RightFoot, 0.39f, 0.89f},
    {HumanBone::RightToes, 0.36f, 0.96f},
};
// The lines of the figure (pairs of humanoid bones).
const HumanBone kLinks[][2] = {
    {HumanBone::Head, HumanBone::Neck},           {HumanBone::Neck, HumanBone::UpperChest},       {HumanBone::UpperChest, HumanBone::Chest},
    {HumanBone::Chest, HumanBone::Spine},         {HumanBone::Spine, HumanBone::Hips},            {HumanBone::Neck, HumanBone::LeftShoulder},
    {HumanBone::LeftShoulder, HumanBone::LeftUpperArm}, {HumanBone::LeftUpperArm, HumanBone::LeftLowerArm}, {HumanBone::LeftLowerArm, HumanBone::LeftHand},
    {HumanBone::Neck, HumanBone::RightShoulder},  {HumanBone::RightShoulder, HumanBone::RightUpperArm}, {HumanBone::RightUpperArm, HumanBone::RightLowerArm},
    {HumanBone::RightLowerArm, HumanBone::RightHand}, {HumanBone::Hips, HumanBone::LeftUpperLeg}, {HumanBone::LeftUpperLeg, HumanBone::LeftLowerLeg},
    {HumanBone::LeftLowerLeg, HumanBone::LeftFoot}, {HumanBone::LeftFoot, HumanBone::LeftToes},   {HumanBone::Hips, HumanBone::RightUpperLeg},
    {HumanBone::RightUpperLeg, HumanBone::RightLowerLeg}, {HumanBone::RightLowerLeg, HumanBone::RightFoot}, {HumanBone::RightFoot, HumanBone::RightToes},
};

bool containsInsensitive(const std::string& text, const std::string& part) {
    if (part.empty()) return true;
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    return lower(text).find(lower(part)) != std::string::npos;
}
}  // namespace

std::vector<uint64_t> StudioWindow::skinnedModels() const {
    std::vector<std::pair<std::string, uint64_t>> list;
    for (const AssetInfo* info : context_.assets().list(AssetType::Model))
        if (auto s = AnimationAssets::instance().skeleton(info->id); s && !s->bones.empty()) list.emplace_back(info->relative, info->id);
    std::sort(list.begin(), list.end());
    std::vector<uint64_t> out;
    for (const auto& [name, id] : list) out.push_back(id);
    return out;
}

// ============================================================================ toolbar

void StudioWindow::drawToolbar() {
    if (!ui::beginToolbar("##studioToolbar")) return;
    AssetDatabase& assets = context_.assets();
    // the model
    ui::toolbarNextItem();
    ImGui::SetNextItemWidth(180);
    const std::string modelName = model_ ? assets.displayName(model_) : std::string(tr("(choose a model)"));
    if (ImGui::BeginCombo("##model", modelName.c_str())) {
        for (uint64_t id : skinnedModels())
            if (ImGui::Selectable((assets.displayName(id) + "##" + AssetDatabase::idToString(id)).c_str(), id == model_)) showModel(id);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("The skinned model to pose"));
    // the clip
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170);
    const std::string clipName = hasClip_ ? clip_.name : std::string(tr("(no clip)"));
    if (ImGui::BeginCombo("##clip", clipName.c_str())) {
        for (const AssetInfo* info : assets.list(AssetType::Animation))
            if (info->path.extension() == ".clip" && ImGui::Selectable(info->relative.c_str(), info->path == clipPath_)) openClip(info->path);
        ImGui::Separator();
        if (model_ && ImGui::Selectable(tr("New clip for this model"))) newClip();
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("The clip poses are keyed into"));
    ui::toolbarSeparator();
    if (ui::toolbarToggle("##select", ui::Icon::Entity, tr("Select"), tool_ == Tool::Select, tr("Select joints (Q)"))) tool_ = Tool::Select;
    if (ui::toolbarToggle("##move", ui::Icon::Move, tr("Move"), tool_ == Tool::Move, tr("Drag joints with IK (W)"))) tool_ = Tool::Move;
    if (ui::toolbarToggle("##rotate", ui::Icon::Rotate, tr("Rotate"), tool_ == Tool::Rotate, tr("Turn joints (E)"))) tool_ = Tool::Rotate;
    if (ui::toolbarToggle("##capsules", ui::Icon::Material, tr("Capsules"), tool_ == Tool::Capsules, tr("Hit capsules: what shots and blades hit of each bone (R)")))
        tool_ = Tool::Capsules;
    ui::toolbarSeparator();
    if (ui::toolbarToggle("##sym", ui::Icon::Link, tr("Symmetry"), symmetry_, tr("Mirror edits onto the other side (X)"))) symmetry_ = !symmetry_;
    if (ui::toolbarToggle("##limits", ui::Icon::Lock, tr("Limits"), limits_, tr("Keep joints within their limits (hold Shift to ignore them while dragging)")))
        limits_ = !limits_;
    if (ui::toolbarToggle("##autokey", ui::Icon::Check, tr("Auto key"), autoKey_, tr("Every pose change becomes keys at the cursor"))) autoKey_ = !autoKey_;
    if (ui::toolbarButton("##key", ui::Icon::Plus, tr("Key"), tr("Key the selected bones and every unkeyed change (K)"))) keyAll();
    ui::toolbarSeparator();
    if (ui::toolbarToggle("##blocking", ui::Icon::Grid, tr("Blocking"), blocking_, tr("Show every key held until the next (the clip itself does not change)"))) {
        blocking_ = !blocking_;
        recompile();
        unkeyed_.clear();
        samplePose();
    }
    if (blocking_ && ui::toolbarButton("##spline", ui::Icon::Animation, tr("To spline"), tr("Turn the keys of the selected bones (none selected: all) into smooth splines")))
        toSpline();
    ui::toolbarSeparator();
    drawViewOptions();
    if (!unkeyed_.empty()) {
        ImGui::SameLine();
        ui::badge(tr("unkeyed"), ui::color(ui::Role::Warn));
    }
    if (!status_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color(ui::Role::Bad)), "%s", status_.c_str());
        ImGui::SetItemTooltip("%s", tr("Click to dismiss"));
        if (ImGui::IsItemClicked()) status_.clear();
    }
    ui::endToolbar();
}

// ============================================================================ picker, outliner

void StudioWindow::drawPicker(float height) {
    const Humanoid h = humanoidOf(skeleton_);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::InvisibleButton("##picker", ImVec2(width, height));
    const bool clicked = ImGui::IsItemClicked();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Card));
    const float boxW = std::min(width, height * 0.7f), left = origin.x + (width - boxW) * 0.5f;
    auto at = [&](HumanBone b, ImVec2& out) {
        for (const PickerSpot& s : kSpots)
            if (s.bone == b) {
                out = ImVec2(left + s.x * boxW, origin.y + 6 + s.y * (height - 12));
                return !h[b].empty() && skeleton_.find(h[b]) >= 0;
            }
        return false;
    };
    for (const auto& link : kLinks) {
        ImVec2 a, b;
        if (at(link[0], a) && at(link[1], b)) dl->AddLine(a, b, ui::color(ui::Role::Grid), 2.0f);
    }
    int hovered = -1;
    for (const PickerSpot& s : kSpots) {
        ImVec2 p;
        if (!at(s.bone, p)) continue;
        const int bone = skeleton_.find(h[s.bone]);
        const bool sel = bone == selectedBone_;
        const bool hot = std::fabs(mouse.x - p.x) < 7 && std::fabs(mouse.y - p.y) < 7 && ImGui::IsItemHovered();
        if (hot) hovered = bone;
        const ImU32 side = s.x > 0.52f ? ui::hueColor(ui::Hue::Sky) : s.x < 0.48f ? ui::hueColor(ui::Hue::Coral) : ui::hueColor(ui::Hue::Yellow);
        dl->AddCircleFilled(p, sel ? 7.0f : 5.5f, sel ? ui::accentColor() : side);
        if (hot) dl->AddCircle(p, 9.0f, ui::color(ui::Role::Highlight), 16, 1.5f);
        if (std::find_if(pins_.begin(), pins_.end(), [&](const PosePin& pin) { return pin.bone == bone; }) != pins_.end())
            dl->AddTriangleFilled(ImVec2(p.x + 6, p.y + 2), ImVec2(p.x + 2, p.y + 10), ImVec2(p.x + 10, p.y + 10), ui::hueColor(ui::Hue::Magenta));
    }
    if (hovered >= 0) ImGui::SetTooltip("%s", skeleton_.bones[static_cast<size_t>(hovered)].name.c_str());
    if (clicked && hovered >= 0) selectedBone_ = hovered, selectedSet_ = -1;
    if (clicked && hovered >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) togglePin(hovered);
}

void StudioWindow::drawOutliner() {
    // selection sets as chips
    if (hasRig_ && !rig_.sets.empty()) {
        for (size_t i = 0; i < rig_.sets.size(); ++i) {
            if (i > 0) ImGui::SameLine();
            if (i > 0 && ImGui::CalcTextSize(rig_.sets[i].name.c_str()).x + 20 > ImGui::GetContentRegionAvail().x) ImGui::NewLine();
            const bool active = selectedSet_ == static_cast<int>(i);
            if (ui::smallButton((rig_.sets[i].name + "##set" + std::to_string(i)).c_str(), tr("Select the set (K keys all its bones)")))
                selectedSet_ = active ? -1 : static_cast<int>(i);
        }
        ImGui::Separator();
    }
    ImGui::SetNextItemWidth(-1);
    char buffer[128];
    std::snprintf(buffer, sizeof buffer, "%s", search_.c_str());
    {
        UndoService::Ignore view;  // a filter, not an edit
        if (ImGui::InputTextWithHint("##search", tr("Search bones"), buffer, sizeof buffer)) search_ = buffer;
    }
    ImGui::BeginChild("##bones", ImVec2(0, 0));
    const size_t n = skeleton_.bones.size();
    if (!search_.empty()) {
        for (size_t b = 0; b < n; ++b)
            if (containsInsensitive(skeleton_.bones[b].name, search_) && ImGui::Selectable(skeleton_.bones[b].name.c_str(), selectedBone_ == static_cast<int>(b)))
                selectedBone_ = static_cast<int>(b), selectedSet_ = -1;
    } else {
        // the tree: children follow their parents (bones are stored parents first)
        std::vector<int> depth(n, 0);
        for (size_t b = 0; b < n; ++b) depth[b] = skeleton_.bones[b].parent >= 0 ? depth[static_cast<size_t>(skeleton_.bones[b].parent)] + 1 : 0;
        for (size_t b = 0; b < n; ++b) {
            const int bone = static_cast<int>(b);
            ImGui::Indent(static_cast<float>(depth[b]) * 10.0f + 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(boneColor(bone) | 0xff000000));
            ImGui::Bullet();
            ImGui::PopStyleColor();
            ImGui::SameLine();
            std::string label = skeleton_.bones[b].name;
            if (skeleton_.limit(bone)) label += "  \xE2\x97\x86";  // a diamond: has a joint limit
            if (ImGui::Selectable((label + "##b" + std::to_string(b)).c_str(), selectedBone_ == bone)) selectedBone_ = bone, selectedSet_ = -1;
            ImGui::Unindent(static_cast<float>(depth[b]) * 10.0f + 1.0f);
        }
    }
    ImGui::EndChild();
}

// ============================================================================ inspector

void StudioWindow::drawInspector() {
    if (skeleton_.bones.empty()) {
        ui::hint(tr("Choose a skinned model to see its bones, joint limits and rig here."));
        return;
    }
    if (selectedBone_ >= 0 && static_cast<size_t>(selectedBone_) < skeleton_.bones.size()) {
        const int b = selectedBone_;
        const Bone& bone = skeleton_.bones[static_cast<size_t>(b)];
        if (ui::sectionHeader(bone.name.c_str(), ui::Icon::Animation, tr("bone"), true, 0, false).open && pose_.size() == skeleton_.bones.size()) {
            BoneTransform& t = pose_[static_cast<size_t>(b)];
            Vec3 euler = quatToEuler(t.rotation);
            bool edited = false, committed = false;
            if (ui::beginProperties("##bone")) {
                ui::propertyRow(tr("Rotation"), tr("Euler degrees: x pitch, y yaw, z roll"));
                float e[3] = {euler.x, euler.y, euler.z};
                if (ImGui::DragFloat3("##rot", e, 0.5f, -720.0f, 720.0f, "%.1f")) {
                    t.rotation = eulerToQuat({e[0], e[1], e[2]});
                    if (limits_) applyJointLimit(skeleton_, pose_, b);
                    edited = true;
                }
                committed |= ImGui::IsItemDeactivatedAfterEdit();
                ui::propertyRow(tr("Position"));
                float p[3] = {t.translation.x, t.translation.y, t.translation.z};
                if (ImGui::DragFloat3("##pos", p, 0.002f, -100.0f, 100.0f, "%.3f")) {
                    t.translation = {p[0], p[1], p[2]};
                    if (limits_) applyJointLimit(skeleton_, pose_, b);
                    edited = true;
                }
                committed |= ImGui::IsItemDeactivatedAfterEdit();
                ui::endProperties();
            }
            // an edit of a field becomes keys when the field is let go (one undo step per drag)
            if (edited) {
                if (std::find(unkeyed_.begin(), unkeyed_.end(), b) == unkeyed_.end()) unkeyed_.push_back(b);
            }
            if (committed && autoKey_ && hasClip_) keyBones({b});
            const bool pinned = std::find_if(pins_.begin(), pins_.end(), [&](const PosePin& pin) { return pin.bone == b; }) != pins_.end();
            if (ui::button(pinned ? tr("Unpin") : tr("Pin"), ui::Icon::Lock, tr("A pinned bone stays where it is while you pose others (P)"), pinned)) togglePin(b);
            ImGui::SameLine();
            if (ui::button(tr("Rest pose"), ui::Icon::Refresh, tr("Put this bone back in its rest pose"))) {
                t = bone.rest;
                poseEdited({b});
            }
            drawRotationMode(b);
        }
        drawControlsPanel(b);
        if (hasRig_) drawLimitEditor(b);
        if (hasRig_ && b < static_cast<int>(skeleton_.bones.size())) drawCapsulePanel(b);
        else if (tool_ == Tool::Capsules) ui::hint(tr("Hit capsules are part of a rig: create one below to change them."));
    } else {
        ui::hint(tr("Select a joint in the viewport, the picker or the list."));
    }
    drawShapesPanel();
    drawClipPanel();
    drawFollowsPanel();
    drawPropsPanel();
    drawRigPanel();
}

void StudioWindow::drawLimitEditor(int bone) {
    if (!ui::sectionHeader(tr("Joint limit"), ui::Icon::Lock, nullptr, true, 0, false).open) return;
    const std::string& name = skeleton_.bones[static_cast<size_t>(bone)].name;
    auto it = std::find_if(rig_.joints.begin(), rig_.joints.end(), [&](const RigJoint& j) { return j.bone == name; });
    JointLimit limit = it != rig_.joints.end() ? it->limit : JointLimit{};
    bool edited = false;
    if (ui::beginProperties("##limit")) {
        ui::propertyRow(tr("Type"), tr("Free: no limit. Hinge: turns about one axis (elbow, knee). Ball: a cone and a twist (shoulder, hip)."));
        int type = static_cast<int>(limit.type);
        const char* types[] = {tr("Free"), tr("Hinge"), tr("Ball")};
        if (ImGui::Combo("##type", &type, types, 3)) {
            limit.type = static_cast<JointType>(type);
            if (limit.type == JointType::Hinge && limit.maxAngle <= limit.minAngle) limit.minAngle = -5 * kDeg, limit.maxAngle = 140 * kDeg;
            if (limit.type == JointType::Ball && limit.swing[0] <= 0) limit.swing[0] = limit.swing[1] = 60 * kDeg, limit.twistMin = -30 * kDeg, limit.twistMax = 30 * kDeg;
            edited = true;
        }
        if (limit.type != JointType::Free) {
            ui::propertyRow(tr("Axis"), limit.type == JointType::Hinge ? tr("The axis it turns about, in the bone's frame")
                                                                       : tr("The bone's direction (its twist axis), in the bone's frame"));
            float a[3] = {limit.axis.x, limit.axis.y, limit.axis.z};
            if (ImGui::DragFloat3("##axis", a, 0.01f, -1.0f, 1.0f, "%.2f")) {
                const Vec3 v{a[0], a[1], a[2]};
                if (lengthSq(v) > 1e-6f) limit.axis = v * (1.0f / std::sqrt(lengthSq(v)));
                edited = true;
            }
        }
        if (limit.type == JointType::Hinge) {
            ui::propertyRow(tr("Range"), tr("Degrees from the rest pose"));
            float range[2] = {limit.minAngle / kDeg, limit.maxAngle / kDeg};
            if (ImGui::DragFloat2("##range", range, 0.5f, -180.0f, 180.0f, "%.0f\xC2\xB0")) {
                limit.minAngle = std::min(range[0], range[1]) * kDeg, limit.maxAngle = std::max(range[0], range[1]) * kDeg;
                edited = true;
            }
        }
        if (limit.type == JointType::Ball) {
            ui::propertyRow(tr("Swing"), tr("Half-angles of the cone: towards its first direction, and across"));
            float swing[2] = {limit.swing[0] / kDeg, limit.swing[1] / kDeg};
            if (ImGui::DragFloat2("##swing", swing, 0.5f, 0.0f, 180.0f, "%.0f\xC2\xB0")) {
                limit.swing[0] = swing[0] * kDeg, limit.swing[1] = swing[1] * kDeg;
                edited = true;
            }
            ui::propertyRow(tr("Twist"), tr("Turn about the bone's own axis"));
            float twist[2] = {limit.twistMin / kDeg, limit.twistMax / kDeg};
            if (ImGui::DragFloat2("##twist", twist, 0.5f, -180.0f, 180.0f, "%.0f\xC2\xB0")) {
                limit.twistMin = std::min(twist[0], twist[1]) * kDeg, limit.twistMax = std::max(twist[0], twist[1]) * kDeg;
                edited = true;
            }
        }
        ui::propertyRow(tr("Lock rotation"), tr("No turn about the bone's local x / y / z"));
        edited |= ImGui::Checkbox("X##lr", &limit.lockRotation[0]);
        ImGui::SameLine();
        edited |= ImGui::Checkbox("Y##lr", &limit.lockRotation[1]);
        ImGui::SameLine();
        edited |= ImGui::Checkbox("Z##lr", &limit.lockRotation[2]);
        ui::propertyRow(tr("Lock position"), tr("The local position keeps its rest value on these axes"));
        edited |= ImGui::Checkbox("X##lt", &limit.lockTranslation[0]);
        ImGui::SameLine();
        edited |= ImGui::Checkbox("Y##lt", &limit.lockTranslation[1]);
        ImGui::SameLine();
        edited |= ImGui::Checkbox("Z##lt", &limit.lockTranslation[2]);
        ui::propertyRow(tr("Stiffness"), tr("How much the bone takes part when the whole body follows a drag (Ctrl)"));
        edited |= ImGui::SliderFloat("##stiff", &limit.stiffness, 0.0f, 1.0f, "%.2f");
        ui::endProperties();
    }
    if (pose_.size() == skeleton_.bones.size()) {
        const JointLimit* l = skeleton_.limit(bone);
        if (l && atLimit(*l, skeleton_.bones[static_cast<size_t>(bone)].rest.rotation, pose_[static_cast<size_t>(bone)].rotation))
            ui::badge(tr("at its limit"), ui::color(ui::Role::Warn));
    }
    if (!edited) return;
    if (it != rig_.joints.end()) it->limit = limit;
    else rig_.joints.push_back({name, limit});
    if (!limit.any()) rig_.joints.erase(std::remove_if(rig_.joints.begin(), rig_.joints.end(), [&](const RigJoint& j) { return j.bone == name; }), rig_.joints.end());
    applyRigToSkeleton();
    doc_.changed("Joint limit");
}

void StudioWindow::drawRigPanel() {
    if (!ui::sectionHeader(tr("Rig"), ui::Icon::Gear, hasRig_ ? pathToUtf8(rigPath_.filename()).c_str() : tr("none"), !hasRig_, 0, false).open) return;
    const AssetInfo* model = context_.assets().find(model_);
    if (!hasRig_) {
        ui::hint(tr("A rig gives the skeleton joint limits, IK chains, controls and selection sets. Make one from a template:"));
        const char* templates[] = {tr("Empty"), tr("Humanoid"), tr("Chains (tails, tentacles)"), tr("Quadruped")};
        ImGui::SetNextItemWidth(-1);
        ImGui::Combo("##template", &templateChoice_, templates, 4);
        if (ui::button(tr("Create rig"), ui::Icon::Plus, tr("Writes '<Model> Rig.rig' next to the model and assigns it")) && model) {
            std::string error;
            const fs::path file = createRigForModel(context_.assets(), *model, static_cast<RigTemplate>(templateChoice_), &error);
            if (file.empty()) status_ = error;
            else openRig(file);
        }
        return;
    }
    ImGui::Text("%s: %zu   %s: %zu   %s: %zu", tr("Joints"), rig_.joints.size(), tr("Chains"), rig_.chains.size(), tr("Controls"), rig_.controls.size());
    if (model && modelRig(*model) != rigId_) {
        ui::helpBox(tr("The model does not use this rig yet: posing shows its limits, games do not."), 1);
        if (ui::button(tr("Assign to model"), ui::Icon::Link, tr("The model's .meta names this rig; its skeleton gets the limits now"))) {
            std::string error;
            if (!saveFiles(&error) || !assignRig(context_.assets(), *model, rigId_, &error)) status_ = error;
        }
    }
    if (ImGui::TreeNode(tr("Chains"))) {
        for (RigChain& c : rig_.chains) {
            ImGui::BulletText("%s: %s \xE2\x86\x92 %s (%s)", c.name.c_str(), c.start.c_str(), c.end.c_str(), rigSolverName(c.solver));
        }
        ImGui::TreePop();
    }
    if (ImGui::Checkbox(tr("Automatic hit capsules"), &rig_.autoHitCapsules)) {
        applyRigToSkeleton();
        doc_.changed("Hit capsules");
    }
    ImGui::SetItemTooltip("%s", tr("Bones without a hit capsule set here get one made from the model. Off: they have none."));
    if (ui::smallButton(tr("Rebuild from template"), tr("Replaces the rig with a fresh one from its template, hit capsules stay (one undo step)"))) {
        RigTemplate kind = RigTemplate::Humanoid;
        rigTemplateFrom(rig_.templateName, kind);
        Rig fresh;
        std::string error;
        if (imported_ && makeRig(*imported_, kind, fresh, &error)) {
            fresh.skeleton = rig_.skeleton;
            fresh.hitCapsules = std::move(rig_.hitCapsules);  // no template makes these
            fresh.autoHitCapsules = rig_.autoHitCapsules;
            rig_ = std::move(fresh);
            applyRigToSkeleton();
            doc_.changed("Rebuild rig");
        } else {
            status_ = error;
        }
    }
}

// ============================================================================ timeline

void StudioWindow::drawTimeline(float height) {
    ImGui::BeginChild("##timeline", ImVec2(0, height), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
    const float length = hasClip_ ? std::max(clip_.length, 1e-3f) : 1.0f;
    const float fps = hasClip_ ? std::max(clip_.sampleRate, 1.0f) : 30.0f;
    // transport
    if (ui::iconButton("##play", playing_ ? ui::Icon::Pause : ui::Icon::Play, playing_ ? tr("Pause (Space)") : tr("Play (Space)"))) {
        playing_ = !playing_;
        if (playing_ && sequenceView_) startSequencePlayback();
    }
    ImGui::SameLine();
    if (ui::iconButton("##prev", ui::Icon::Step, tr("Previous frame (,)"))) time_ = std::max(0.0f, time_ - 1.0f / fps), unkeyed_.clear(), samplePose();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    float t = time_;
    {
        UndoService::Ignore view;  // the cursor, not an edit
        if (ImGui::DragFloat("##time", &t, 0.01f, 0.0f, length, "%.2f s")) time_ = std::clamp(t, 0.0f, length), unkeyed_.clear(), samplePose();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("/ %.2f s   %s %d", length, tr("frame"), static_cast<int>(std::lround(time_ * fps)));
    if (hasClip_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80);
        float len = clip_.length;
        if (ImGui::DragFloat("##length", &len, 0.01f, 0.05f, 600.0f, "%.2f s")) clip_.length = std::max(0.05f, len), changed("Clip length");
        ImGui::SetItemTooltip("%s", tr("Clip length"));
        ImGui::SameLine();
        if (ImGui::Checkbox(tr("Loop"), &clip_.loop)) changed("Loop");
    }
    if (hasClip_) {
        ImGui::SameLine();
        if (ui::smallButton(sequenceView_ ? tr("Clip") : tr("Sequence"),
                            tr("Switch the timeline between this clip and the sequence it is in (the clips it follows and the clips that follow it)"))) {
            sequenceView_ = !sequenceView_;
            sequenceDirty_ = true;
            playing_ = false;
            if (!sequenceView_) unkeyed_.clear(), samplePose();
        }
    }
    if (hasClip_ && sequenceView_) {
        ImGui::SameLine();
        drawSequenceControls();
    } else if (hasClip_) {
        ImGui::SameLine();
        if (ui::smallButton(curvesView_ ? tr("Keys") : tr("Curves"), tr("Switch the timeline between key rows and the curves of the selected bone")))
            curvesView_ = !curvesView_;
        ImGui::SameLine();
        if (ui::smallButton(tr("Ease"), tr("Ease presets for the selected keys (or the keys at the cursor) of the selected bones")))
            ImGui::OpenPopup("##easeMenu");
        if (ImGui::BeginPopup("##easeMenu")) {
            drawEaseMenu();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110);
        float pct = breakdown_ * 100.0f;
        if (ImGui::SliderFloat("##breakdown", &pct, -50.0f, 150.0f, tr("tween %.0f%%"))) breakdown_ = pct / 100.0f;
        ImGui::SetItemTooltip("%s", tr("Breakdown: how far between the previous and the next pose (over 100%: overshoot)"));
        ImGui::SameLine();
        if (ui::smallButton(tr("Insert"), tr("Key a breakdown at the cursor on the selected bones"))) insertBreakdownAtCursor();
        ImGui::SameLine();
        if (ui::smallButton(tr("Exit pose"), tr("Mark (or unmark) the cursor as a place where the next clip of a sequence can take over")))
            toggleExitPoseAtCursor();
    }
    if (!unkeyed_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color(ui::Role::Warn)), "%s", tr("Unkeyed changes: K keys them, moving the time drops them"));
    }

    if (leadFollow_ >= 0 && static_cast<size_t>(leadFollow_) < clip_.follows.size()) {
        ImGui::SameLine();
        const std::string name = context_.assets().displayName(clip_.follows[static_cast<size_t>(leadFollow_)].clip);
        if (leadLeft_ > 0.0f) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color(ui::Role::TextDim)), tr("Lead-in: %s (%.2f s)"), name.c_str(), leadLeft_);
        else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color(ui::Role::TextDim)), tr("After %s"), name.c_str());
    }

    // the ruler and the key rows: the clip (every key), then each bone of the selection
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    const float nameWidth = 150.0f, rulerHeight = 20.0f;
    const float x0 = origin.x + nameWidth, width = std::max(10.0f, avail.x - nameWidth - 8.0f);
    if (hasClip_ && sequenceView_) {
        drawSequenceView(dl, origin, avail, x0, width);
        ImGui::EndChild();
        return;
    }
    // the time axis: the whole clip until Ctrl + wheel zooms in, and again when it is zoomed out to that
    const ImVec2 axisMin(x0, origin.y), axisMax(x0 + width, origin.y + avail.y);
    const float wholeZoom = width / length;
    if (wholeClip_) {
        axis_.place(axisMin, axisMax, 0.0, length);
        const ImGuiIO& io = ImGui::GetIO();
        wholeClip_ = !(io.KeyCtrl && io.MouseWheel > 0.0f && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) &&
                       ImGui::IsMouseHoveringRect(axisMin, axisMax));
    }
    if (!wholeClip_) {
        axis_.begin(axisMin, axisMax, length);
        if (axis_.pxPerSecond <= wholeZoom) wholeClip_ = true, axis_.place(axisMin, axisMax, 0.0, length);
    }
    if (!wholeClip_) {
        ImGui::SetCursorScreenPos(ImVec2(x0, origin.y + avail.y - ImGui::GetStyle().ScrollbarSize * 0.8f));
        if (axis_.scrollbar("##scroll", width, length)) avail.y -= ImGui::GetStyle().ScrollbarSize * 0.8f + 2.0f;
        ImGui::SetCursorScreenPos(origin);
    }
    const auto timeToX = [&](float time) { return axis_.x(time); };
    // over the key rows too: a drag there must not move the window. The curve editor has an item of its own.
    ImGui::InvisibleButton("##ruler", ImVec2(avail.x, curvesView_ && hasClip_ ? rulerHeight : std::max(rulerHeight, avail.y)));
    const bool active = ImGui::IsItemActive();
    if (ImGui::IsItemActivated()) scrubbing_ = ImGui::GetIO().MousePos.y <= origin.y + rulerHeight;
    dl->AddRectFilled(ImVec2(x0, origin.y), ImVec2(x0 + width, origin.y + rulerHeight), ui::color(ui::Role::Canvas));
    const int frames = static_cast<int>(std::ceil(length * fps));
    const int step = std::max(1, static_cast<int>(std::ceil(40.0f * fps / axis_.pxPerSecond)));
    dl->PushClipRect(ImVec2(x0 - 6, origin.y), ImVec2(x0 + width + 8, origin.y + avail.y), true);
    for (int f = std::max(0, static_cast<int>(axis_.origin * fps) / step * step); f <= frames; f += step) {
        const float x = timeToX(static_cast<float>(f) / fps);
        dl->AddLine(ImVec2(x, origin.y + rulerHeight - 6), ImVec2(x, origin.y + rulerHeight), ui::color(ui::Role::GridMajor));
        char label[16];
        std::snprintf(label, sizeof label, "%d", f);
        if (x > x0 + width) break;
        dl->AddText(ImVec2(x + 2, origin.y + 2), ui::color(ui::Role::TextDim), label);
    }
    dl->PopClipRect();
    if (hasClip_) {
        if (curvesView_) drawCurveEditor(ImVec2(origin.x, origin.y + rulerHeight + 2), ImVec2(x0 + width, origin.y + avail.y), x0);
        else drawKeyRows(dl, origin, avail, x0, width, length);
    }
    if (!hasClip_) dl->AddText(ImVec2(x0 + 8, origin.y + rulerHeight + 6), ui::color(ui::Role::TextDim), tr("Open or create a clip in the toolbar to key poses."));
    // scrubbing (snapped to frames)
    if (active && scrubbing_ && ImGui::GetIO().MousePos.x >= x0 - 4) {
        const float clicked = std::clamp(static_cast<float>(axis_.time(ImGui::GetIO().MousePos.x)), 0.0f, length);
        const float snapped = std::round(clicked * fps) / fps;
        if (std::fabs(snapped - time_) > 1e-5f) {
            time_ = snapped;
            unkeyed_.clear();
            samplePose();
        }
    }
    dl->PushClipRect(ImVec2(x0 - 6, origin.y), ImVec2(x0 + width + 6, origin.y + avail.y), true);  // over the curves
    drawExitPoses(dl, origin.y, avail.y);
    const float px = timeToX(time_);
    dl->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + avail.y), ui::color(ui::Role::Playhead), 2.0f);
    dl->PopClipRect();
    ImGui::EndChild();
}

// ============================================================================ shortcuts

void StudioWindow::handleShortcuts() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
    const float fps = hasClip_ ? std::max(clip_.sampleRate, 1.0f) : 30.0f;
    const bool ctrl = ImGui::GetIO().KeyCtrl;
    if (ctrl) return;  // Ctrl+S / Ctrl+Z: the document
    if (ImGui::IsKeyPressed(ImGuiKey_Q, false)) tool_ = Tool::Select;
    if (ImGui::IsKeyPressed(ImGuiKey_W, false)) tool_ = Tool::Move;
    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) tool_ = Tool::Rotate;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) tool_ = Tool::Capsules;
    if (ImGui::IsKeyPressed(ImGuiKey_X, false)) symmetry_ = !symmetry_;
    if (ImGui::IsKeyPressed(ImGuiKey_K, false)) keyAll();
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) fitTimeline();
    if (ImGui::IsKeyPressed(ImGuiKey_P, false) && selectedBone_ >= 0) togglePin(selectedBone_);
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
        if (tool_ == Tool::Capsules) removeCapsule();
        else if (curvesView_ && !sequenceView_ && !curveKeys_.empty()) deleteCurveKeys();
        else if (const int t = shapeTrack(selectedShape_); t >= 0 && selectedSet().empty() && !clip_.base.valid() && !clip_.tracks[static_cast<size_t>(t)].locked) {
            Curve& curve = clip_.tracks[static_cast<size_t>(t)].curves[0];
            if (std::erase_if(curve.keys, [&](const CurveKey& k) { return std::fabs(k.time - time_) <= 0.5f / fps; }) > 0) {
                curve.updateTangents();
                if (curve.empty()) clip_.tracks.erase(clip_.tracks.begin() + t);
                changed("Delete keys");
            }
        } else deleteKeysAt(selectedSet());
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        playing_ = !playing_;
        if (playing_ && sequenceView_) startSequencePlayback();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Comma)) time_ = std::max(0.0f, time_ - 1.0f / fps), unkeyed_.clear(), samplePose();
    if (ImGui::IsKeyPressed(ImGuiKey_Period)) time_ = std::min(hasClip_ ? clip_.length : 1.0f, time_ + 1.0f / fps), unkeyed_.clear(), samplePose();
}

}  // namespace me::editor
