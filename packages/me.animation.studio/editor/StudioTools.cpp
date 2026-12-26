// Animation Studio: view aids and constraint tools (docs/design/animation-studio.md, stage 6). Onion skin (ghosts of
// the poses at the keys around the cursor) and a ghost of the clip this one follows; the selected bone's motion
// trail (its keys as dots: click one to go there and drag it); foot roll and look-at on rig controls; props with
// keyed parent switches; IK channels (a chain animated by its end's position, baked to rotation keys on save).
#include <algorithm>
#include <cmath>

#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipConstraints.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/rendering/BlendShapes.h"

namespace me::editor {

using namespace me::anim;

namespace {
constexpr int kTrailSamples = 400;
constexpr float kTrailKeyRadius = 5.0f;
}  // namespace

void StudioWindow::poseAt(float time, std::vector<BoneTransform>& out) const {
    out.resize(skeleton_.bones.size());
    if (compiledOk_) sampleClip(compiled_, trackMap_, skeleton_, time, false, out);
    else
        for (size_t i = 0; i < out.size(); ++i) out[i] = skeleton_.bones[i].rest;
    if (hasRig_ && hasClip_ && !clip_.ik.empty()) applyIkChannels(clip_.ik, skeleton_, rig_, time, out, limits_);
}

// ---------------------------------------------------------------------------------------------- ghosts and props

void StudioWindow::addGhosts() {
    if (!hasClip_ || !compiledOk_ || skeleton_.bones.empty()) return;
    auto ghost = [&](const std::vector<BoneTransform>& pose, Vec3 color, float opacity, float time = -1.0f) {
        PosePreview::Figure f;
        f.model = model_;
        f.skeleton = imported_;
        f.pose = pose;
        f.ghost = opacity;
        f.ghostColor = color;
        if (time >= 0.0f) clipShapes(compiled_, time, false, f.shapes);
        preview_.figures.push_back(std::move(f));
    };
    // the clip before this one, where it hands over (near the clip's start, or while the lead-in plays)
    if (!clip_.follows.empty() && (time_ < 0.25f || leadFollow_ >= 0)) {
        std::vector<BoneTransform> before;
        const int follow = leadFollow_ >= 0 ? leadFollow_ : 0;
        if (followPose(clip_.follows[static_cast<size_t>(follow)], 0.0f, before)) ghost(before, {1.0f, 0.62f, 0.25f}, 0.3f);
    }
    if (!onion_ || playing_) return;
    // the times around the cursor: keys (of any track) or every few frames
    std::vector<float> before, after;
    const float fps = std::max(clip_.sampleRate, 1.0f), eps = 0.25f / fps;
    if (onionKeys_) {
        std::vector<float> keys;
        for (const SourceTrack& t : clip_.tracks)
            if (t.isBone() || t.component == kBlendShapesName)
                for (float k : keyTimes(t)) keys.push_back(k);
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end(), [&](float a, float b) { return std::fabs(a - b) < eps; }), keys.end());
        for (auto it = keys.rbegin(); it != keys.rend() && static_cast<int>(before.size()) < onionBefore_; ++it)
            if (*it < time_ - eps) before.push_back(*it);
        for (float k : keys)
            if (k > time_ + eps && static_cast<int>(after.size()) < onionAfter_) after.push_back(k);
    } else {
        const float step = static_cast<float>(std::max(onionFrames_, 1)) / fps;
        for (int i = 1; i <= onionBefore_ && time_ - step * i >= -eps; ++i) before.push_back(std::max(0.0f, time_ - step * static_cast<float>(i)));
        for (int i = 1; i <= onionAfter_ && time_ + step * i <= clip_.length + eps; ++i) after.push_back(std::min(clip_.length, time_ + step * static_cast<float>(i)));
    }
    std::vector<BoneTransform> pose;
    for (size_t i = 0; i < before.size(); ++i) {
        poseAt(before[i], pose);
        ghost(pose, {0.4f, 0.62f, 1.0f}, 0.32f * std::pow(0.7f, static_cast<float>(i)), before[i]);
    }
    for (size_t i = 0; i < after.size(); ++i) {
        poseAt(after[i], pose);
        ghost(pose, {0.45f, 1.0f, 0.55f}, 0.32f * std::pow(0.7f, static_cast<float>(i)), after[i]);
    }
}

void StudioWindow::addProps() {
    preview_.props.clear();
    if (!hasClip_ || modelPose_.size() != skeleton_.bones.size()) return;
    for (const ClipProp& p : clip_.props) {
        if (!p.model) continue;
        PosePreview::Prop prop;
        prop.model = p.model;
        prop.transform = propTransform(p, time_, skeleton_, modelPose_);
        preview_.props.push_back(prop);
    }
}

// ---------------------------------------------------------------------------------------------- motion trail

void StudioWindow::drawTrail(ImDrawList* dl) {
    trailKeyTimes_.clear();
    trailKeyScreen_.clear();
    if (!trail_ || !hasClip_ || !compiledOk_ || selectedBone_ < 0 || static_cast<size_t>(selectedBone_) >= skeleton_.bones.size()) return;
    const float fps = std::max(clip_.sampleRate, 1.0f);
    const int samples = std::clamp(static_cast<int>(std::ceil(clip_.length * fps)) + 1, 2, kTrailSamples);
    std::vector<BoneTransform> pose;
    std::vector<Mat34> model;
    std::vector<ImVec2> points;
    auto screenAt = [&](float t, ImVec2& out) {
        poseAt(t, pose);
        localToModel(skeleton_, pose, model);
        return preview_.project(model[static_cast<size_t>(selectedBone_)].translation(), out);
    };
    for (int i = 0; i < samples; ++i) {
        ImVec2 p;
        if (screenAt(clip_.length * static_cast<float>(i) / static_cast<float>(samples - 1), p)) points.push_back(p);
    }
    const ImU32 line = ui::overlayColor(ui::Hue::Amber, 0.8f);
    if (points.size() > 1) dl->AddPolyline(points.data(), static_cast<int>(points.size()), line, 1.5f);
    // keys of the bone (or of the whole clip when the bone has none) as dots; the cursor as a ring
    std::vector<float> keys;
    const std::string& name = skeleton_.bones[static_cast<size_t>(selectedBone_)].name;
    for (BoneChannel channel : {BoneChannel::Rotation, BoneChannel::Position})
        if (const int t = clip_.findBone(name, channel); t >= 0)
            for (float k : keyTimes(clip_.tracks[static_cast<size_t>(t)])) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end(), [&](float a, float b) { return std::fabs(a - b) < 0.25f / fps; }), keys.end());
    for (float k : keys) {
        ImVec2 p;
        if (!screenAt(k, p)) continue;
        trailKeyTimes_.push_back(k);
        trailKeyScreen_.push_back(p);
        dl->AddCircleFilled(p, kTrailKeyRadius - 1.0f, ui::overlayColor(ui::Hue::Amber));
    }
    ImVec2 now;
    if (screenAt(time_, now)) dl->AddCircle(now, kTrailKeyRadius + 2.0f, ui::color(ui::Role::PictureMark), 16, 2.0f);
}

int StudioWindow::trailKeyAt(ImVec2 mouse) const {
    for (size_t i = 0; i < trailKeyScreen_.size(); ++i) {
        const float dx = trailKeyScreen_[i].x - mouse.x, dy = trailKeyScreen_[i].y - mouse.y;
        if (dx * dx + dy * dy <= (kTrailKeyRadius + 2.0f) * (kTrailKeyRadius + 2.0f)) return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------------------------------------- toolbar

void StudioWindow::drawViewOptions() {
    if (ui::toolbarToggle("##onion", ui::Icon::Eye, tr("Onion skin"), onion_, tr("Ghosts of the poses before (blue) and after (green) the cursor; right-click for settings")))
        onion_ = !onion_;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) ImGui::OpenPopup("##onionSettings");
    if (ImGui::BeginPopup("##onionSettings")) {
        ImGui::SetNextItemWidth(120);
        ImGui::SliderInt(tr("Before"), &onionBefore_, 0, 5);
        ImGui::SetNextItemWidth(120);
        ImGui::SliderInt(tr("After"), &onionAfter_, 0, 5);
        ImGui::Checkbox(tr("At keys"), &onionKeys_);
        if (!onionKeys_) {
            ImGui::SetNextItemWidth(120);
            ImGui::SliderInt(tr("Every N frames"), &onionFrames_, 1, 30);
        }
        ImGui::EndPopup();
    }
    if (ui::toolbarToggle("##trail", ui::Icon::Animation, tr("Trail"), trail_, tr("The selected bone's path over the clip; click a key on it to go there and drag it")))
        trail_ = !trail_;
}

// ---------------------------------------------------------------------------------------------- controls

const RigControl* StudioWindow::lookAtControl(int bone) const {
    if (!hasRig_ || bone < 0) return nullptr;
    for (const RigControl& c : rig_.controls)
        if (c.lookAt && skeleton_.find(c.bone) == bone) return &c;
    return nullptr;
}

const RigChain* StudioWindow::chainEndingAt(int bone) const {
    if (!hasRig_ || bone < 0) return nullptr;
    for (const RigChain& c : rig_.chains)
        if (skeleton_.find(c.end) == bone) return &c;
    return nullptr;
}

void StudioWindow::drawControlsPanel(int bone) {
    if (!hasRig_ || pose_.size() != skeleton_.bones.size()) return;
    const RigControl* roll = nullptr;
    for (const RigControl& c : rig_.controls)
        if (!c.rollHeel.empty() && !c.rollBall.empty()) {
            const RigChain* chain = nullptr;
            for (const RigChain& rc : rig_.chains)
                if (rc.name == c.chain) chain = &rc;
            if (skeleton_.find(c.rollHeel) == bone || skeleton_.find(c.rollBall) == bone || (chain && skeleton_.find(chain->end) == bone)) roll = &c;
        }
    const RigChain* chain = chainEndingAt(bone);
    const RigControl* look = lookAtControl(bone);
    if (!roll && !chain && !look) return;
    if (!ui::sectionHeader(tr("Controls"), ui::Icon::Tool, nullptr, true, 0, false).open) return;
    if (roll) {
        ImGui::SetNextItemWidth(-1);
        const bool was = !rollStart_.empty();
        if (ImGui::SliderFloat("##roll", &roll_, -60.0f, 60.0f, tr("Foot roll %.0f deg"))) {
            if (!was) rollStart_ = pose_;
            PoseEditOptions options;
            options.limits = limits_;
            options.symmetry = symmetry_;
            options.mirror = &mirror_;
            pose_ = rollStart_;
            rollChanged_ = rollFoot(skeleton_, &rig_, pose_, *roll, roll_ * 3.14159265f / 180.0f, pins_, options);
        }
        ImGui::SetItemTooltip("%s", tr("Drag right to lift the heel (the foot turns about the ball), left to lift the toes (about the heel)"));
        if (ImGui::IsItemDeactivated()) {
            roll_ = 0.0f;
            rollStart_.clear();
            std::vector<int> changed;
            changed.swap(rollChanged_);
            if (!changed.empty()) poseEdited(changed);
        }
    }
    if (look) ImGui::TextDisabled("%s", tr("Look-at: drag this joint (Move) to turn the head towards a point; Ctrl+drag moves it with IK"));
    if (chain && hasClip_ && !clip_.base.valid()) {
        IkChannel* channel = findIkChannel(clip_, chain->name);
        bool ik = channel != nullptr;
        if (ImGui::Checkbox(tr("Animate in IK"), &ik)) {
            if (ik) {
                IkChannel c;
                c.chain = chain->name;
                const Vec3 at = bonePosition(skeleton_, pose_, bone);
                c.target[0].setKey(time_, at.x);
                c.target[1].setKey(time_, at.y);
                c.target[2].setKey(time_, at.z);
                c.blend.setKey(time_, 1.0f);
                clip_.ik.push_back(std::move(c));
                changed("IK channel");
            } else {
                clip_.ik.erase(std::remove_if(clip_.ik.begin(), clip_.ik.end(), [&](const IkChannel& c) { return c.chain == chain->name; }), clip_.ik.end());
                changed("Remove IK channel");
            }
            samplePose();
        }
        ImGui::SetItemTooltip("%s", tr("Key where the chain's end is (it stays put while the body moves) instead of its bones' rotations; "
                                       "saving bakes it into rotation keys"));
        if ((channel = findIkChannel(clip_, chain->name)) != nullptr) {
            float blend = std::clamp(channel->blend.empty() ? 1.0f : channel->blend.evaluate(time_), 0.0f, 1.0f);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::SliderFloat("##ikBlend", &blend, 0.0f, 1.0f, tr("FK %.2f IK"))) {
                channel->blend.setKey(time_, blend, 0.25f / std::max(clip_.sampleRate, 1.0f));
                recompile();
                unkeyed_.clear();
                samplePose();
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) changed("IK blend");
            ImGui::SetItemTooltip("%s", tr("Keyed at the cursor: 0 plays the bones' own keys, 1 holds the chain's end at its keyed position"));
            ImGui::TextDisabled(tr("%d target keys"), static_cast<int>(channel->target[0].keys.size()));
        }
    }
}

// ---------------------------------------------------------------------------------------------- props

void StudioWindow::drawPropsPanel() {
    if (!hasClip_ || clip_.base.valid() || skeleton_.bones.empty()) return;
    const std::string count = std::to_string(clip_.props.size());
    if (!ui::sectionHeader(tr("Props"), ui::Icon::Model, clip_.props.empty() ? nullptr : count.c_str(), false, 0, false).open) return;
    AssetDatabase& assets = context_.assets();
    if (clip_.props.empty()) ImGui::TextWrapped("%s", tr("Models the character holds or puts down (a sword, a cup): each follows a bone from a time on."));
    if (modelPose_.size() != skeleton_.bones.size()) localToModel(skeleton_, pose_, modelPose_);
    int remove = -1;
    for (size_t i = 0; i < clip_.props.size(); ++i) {
        ClipProp& p = clip_.props[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::TextUnformatted((p.name.empty() ? assets.displayName(p.model) : p.name).c_str());
        ImGui::SameLine();
        if (ui::iconButton("##remove", ui::Icon::Close, tr("Remove the prop"))) remove = static_cast<int>(i);
        // the parent at the cursor: choosing another keys a switch that keeps the prop where it is
        const PropParent* now = propParentAt(p, time_);
        const std::string current = now && !now->bone.empty() ? now->bone : std::string(tr("Character (not held)"));
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##parent", current.c_str())) {
            if (ImGui::Selectable(tr("Character (not held)"), now && now->bone.empty())) {
                setPropParent(p, time_, "", skeleton_, modelPose_);
                changed("Prop parent");
            }
            for (const Bone& b : skeleton_.bones)
                if (ImGui::Selectable(b.name.c_str(), now && now->bone == b.name)) {
                    setPropParent(p, time_, b.name, skeleton_, modelPose_);
                    changed("Prop parent");
                }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("%s", tr("From the cursor on the prop follows this bone (it stays where it is at the switch)"));
        // its offset from the parent (the switch in effect)
        if (now) {
            PropParent& in = *const_cast<PropParent*>(now);
            float pos[3] = {in.position.x, in.position.y, in.position.z};
            const Vec3 e = quatToEuler(in.rotation);
            float rot[3] = {e.x, e.y, e.z};
            ImGui::SetNextItemWidth(-1);
            if (ImGui::DragFloat3("##offsetPos", pos, 0.002f, -10.0f, 10.0f, "%.3f")) in.position = {pos[0], pos[1], pos[2]};
            if (ImGui::IsItemDeactivatedAfterEdit()) changed("Prop offset");
            ImGui::SetItemTooltip("%s", tr("Position in the parent's frame (m)"));
            ImGui::SetNextItemWidth(-1);
            if (ImGui::DragFloat3("##offsetRot", rot, 0.5f, -720.0f, 720.0f, "%.1f")) in.rotation = eulerToQuat({rot[0], rot[1], rot[2]});
            if (ImGui::IsItemDeactivatedAfterEdit()) changed("Prop offset");
            ImGui::SetItemTooltip("%s", tr("Rotation in the parent's frame (Euler degrees)"));
        }
        // the switches
        int removeSwitch = -1;
        for (size_t k = 0; k < p.parents.size(); ++k) {
            ImGui::PushID(static_cast<int>(k));
            ImGui::TextDisabled("%.2f s  %s", p.parents[k].time, p.parents[k].bone.empty() ? tr("Character") : p.parents[k].bone.c_str());
            if (ImGui::IsItemClicked()) time_ = p.parents[k].time, unkeyed_.clear(), samplePose();
            if (p.parents.size() > 1) {
                ImGui::SameLine();
                if (ui::smallButton(tr("Remove"), tr("Remove this switch"))) removeSwitch = static_cast<int>(k);
            }
            ImGui::PopID();
        }
        if (removeSwitch >= 0) {
            p.parents.erase(p.parents.begin() + removeSwitch);
            changed("Prop parent");
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) {
        clip_.props.erase(clip_.props.begin() + remove);
        changed("Remove prop");
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##addProp", tr("+ Add prop..."))) {
        for (const AssetInfo* info : assets.list(AssetType::Model)) {
            if (info->id == model_) continue;
            if (ImGui::Selectable(info->relative.c_str())) {
                ClipProp p;
                p.model = info->id;
                p.name = assets.displayName(info->id);
                PropParent start;  // in the selected bone's hand from the start, else in front of the character
                if (selectedBone_ >= 0) start.bone = skeleton_.bones[static_cast<size_t>(selectedBone_)].name;
                else start.position = characterForward(skeleton_) * 0.5f;
                p.parents.push_back(start);
                clip_.props.push_back(std::move(p));
                changed("Add prop");
            }
        }
        ImGui::EndCombo();
    }
}

}  // namespace me::editor
