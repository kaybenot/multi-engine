// The Animation window's posing tools: IK (a bone dragged with its chain following), pins (bones that
// stay where they are while others move), mirroring a pose or the whole clip (left <-> right), copying
// and pasting poses, inserting poses of a pose library, onion skin (the skeleton a few frames before
// and after) and the trajectory of a bone (a click on it moves the time). Every change of the clip is
// one undo step of the window; the view settings are not part of the clip (no undo).
#include <algorithm>
#include <cmath>
#include <cstring>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "AnimationWindow.h"
#include "RetargetWindow.h"
#include "me/animation/AnimMath.h"
#include "me/animation/IkSolvers.h"
#include "me/assets/AssetDatabase.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/rendering/RenderComponents.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;

namespace {
void curveValues(const SourceTrack& t, float time, float* out) {
    for (size_t c = 0; c < t.curves.size() && c < 4; ++c) out[c] = t.curves[c].empty() ? (t.isBone() && t.channel == BoneChannel::Scale ? 1.0f : 0.0f) : t.curves[c].evaluate(time);
}
bool sameRotation(Quat a, Quat b) { return 1.0f - std::abs(dot(a, b)) < 1e-7f; }
bool sameVector(Vec3 a, Vec3 b) { return distanceSq(a, b) < 1e-10f; }
}  // namespace

bool AnimationWindow::canPose() const {
    return loaded_ && !playMode_ && preview_.active() && preview_.skeleton() != nullptr && preview_.pose().size() == preview_.skeleton()->bones.size();
}

uint64_t AnimationWindow::poseModel() const {
    if (root_ == kInvalidEntity) return 0;
    const World& world = context_.editWorld();
    const ComponentId id = world.registry().idOf(kModelName);
    const auto* model = id != kInvalidComponent ? static_cast<const Model*>(world.get(id, root_)) : nullptr;
    return model ? model->mesh : 0;
}

std::vector<int> AnimationWindow::selectedBranch() const {
    std::vector<int> out;
    const Skeleton* s = preview_.skeleton();
    if (!s || selectedBone_ < 0 || static_cast<size_t>(selectedBone_) >= s->bones.size()) return out;
    out.push_back(selectedBone_);
    for (size_t b = static_cast<size_t>(selectedBone_) + 1; b < s->bones.size(); ++b)  // parents come before their children
        if (std::find(out.begin(), out.end(), s->bones[b].parent) != out.end()) out.push_back(static_cast<int>(b));
    return out;
}

// ============================================================================ keys from a pose

void AnimationWindow::keyBones(const std::vector<BoneTransform>& pose, const std::vector<int>& bones) {
    const Skeleton* s = preview_.skeleton();
    if (!s) return;
    const std::vector<BoneTransform> shown = preview_.pose();  // addBoneTrack reads the preview: a copy
    for (int b : bones) {
        if (b < 0 || static_cast<size_t>(b) >= s->bones.size() || static_cast<size_t>(b) >= pose.size()) continue;
        const Bone& bone = s->bones[static_cast<size_t>(b)];
        BoneTransform local = pose[static_cast<size_t>(b)];
        const BoneTransform& now = shown[static_cast<size_t>(b)];
        const bool turn = !sameRotation(local.rotation, now.rotation), move = !sameVector(local.translation, now.translation),
                   grow = !sameVector(local.scale, now.scale);
        BoneTransform base;
        if (baseBone(bone.name, time_, base)) {  // a correction layer: keys are offsets from the base
            local.rotation = normalize(conjugate(base.rotation) * local.rotation);
            local.translation = local.translation - base.translation;
            local.scale = {base.scale.x != 0 ? local.scale.x / base.scale.x : 1.0f, base.scale.y != 0 ? local.scale.y / base.scale.y : 1.0f,
                           base.scale.z != 0 ? local.scale.z / base.scale.z : 1.0f};
        }
        if (turn || clip_.findBone(bone.name, BoneChannel::Rotation) >= 0) {
            const int t = addBoneTrack(bone.name, BoneChannel::Rotation);
            SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
            if (!track.locked) {
                if (track.rotation == RotationMode::Quaternion) {
                    float near[4];
                    curveValues(track, time_, near);
                    Quat q = local.rotation;
                    if (q.x * near[0] + q.y * near[1] + q.z * near[2] + q.w * near[3] < 0) q = Quat{-q.x, -q.y, -q.z, -q.w};  // no flip between keys
                    const float v[4] = {q.x, q.y, q.z, q.w};
                    setKeyAtTime(t, v, 4);
                } else {
                    float near[3];
                    curveValues(track, time_, near);
                    const Vec3 e = quatToEuler(local.rotation, {near[0], near[1], near[2]});
                    const float v[3] = {e.x, e.y, e.z};
                    setKeyAtTime(t, v, 3);
                }
            }
        }
        if (move || clip_.findBone(bone.name, BoneChannel::Position) >= 0) {
            const int t = addBoneTrack(bone.name, BoneChannel::Position);
            if (!clip_.tracks[static_cast<size_t>(t)].locked) {
                const float v[3] = {local.translation.x, local.translation.y, local.translation.z};
                setKeyAtTime(t, v, 3);
            }
        }
        if (grow || clip_.findBone(bone.name, BoneChannel::Scale) >= 0) {
            const int t = addBoneTrack(bone.name, BoneChannel::Scale);
            if (!clip_.tracks[static_cast<size_t>(t)].locked) {
                const float v[3] = {local.scale.x, local.scale.y, local.scale.z};
                setKeyAtTime(t, v, 3);
            }
        }
    }
}

void AnimationWindow::posed(const char* step) {
    doc_.changed(tr(step));
    rowsDirty_ = true;
    preview_.setClip(clip_);
    preview_.show(time_);
}

// ============================================================================ IK and pins

std::vector<int> AnimationWindow::ikChain(int bone, int length) const {
    std::vector<int> chain;
    const Skeleton* s = preview_.skeleton();
    if (!s || bone < 0) return chain;
    int b = s->bones[static_cast<size_t>(bone)].parent;
    for (int i = 0; i < length && b >= 0; ++i, b = s->bones[static_cast<size_t>(b)].parent) chain.insert(chain.begin(), b);
    return chain;
}

bool AnimationWindow::poseByIk(int bone, Vec3 target) {
    const Skeleton* s = preview_.skeleton();
    const std::vector<int> turned = ikChain(bone, ikLength_);
    if (!s || turned.empty()) return false;
    std::vector<BoneTransform> pose = preview_.pose();
    if (turned.size() == 2) {
        // two bones: the middle joint bends the way it bends now (the pole: away from the line between the ends)
        std::vector<Mat34> model;
        localToModel(*s, pose, model);
        const Vec3 a = model[static_cast<size_t>(turned[0])].translation(), m = model[static_cast<size_t>(turned[1])].translation(),
                   e = model[static_cast<size_t>(bone)].translation();
        Vec3 bend = m - (a + e) * 0.5f;
        if (lengthSq(bend) < 1e-8f) bend = model[static_cast<size_t>(turned[1])].vector({0, 0, 1});
        solveTwoBone(*s, pose, turned[0], turned[1], bone, target, m + bend * 4.0f);
    } else {
        std::vector<int> chain = turned;
        chain.push_back(bone);
        solveFabrik(*s, pose, chain, target);
    }
    keyBones(pose, turned);
    return true;
}

void AnimationWindow::applyPins(const std::vector<int>& moved) {
    const Skeleton* s = preview_.skeleton();
    if (!s || pins_.empty()) return;
    const Mat34 toModel = inverse(preview_.rootMatrix());
    for (const Pin& pin : pins_) {
        if (pin.bone < 0 || static_cast<size_t>(pin.bone) >= s->bones.size()) continue;
        const std::vector<int> chain = ikChain(pin.bone, ikLength_);
        // a pin whose own chain was what the user moved gives way (the user's change wins)
        bool skip = std::find(moved.begin(), moved.end(), pin.bone) != moved.end();
        for (int b : chain) skip |= std::find(moved.begin(), moved.end(), b) != moved.end();
        if (skip || chain.empty()) continue;
        std::vector<BoneTransform> pose = preview_.pose();
        const Vec3 target = toModel.point(pin.world);
        if (chain.size() == 2) {
            std::vector<Mat34> model;
            localToModel(*s, pose, model);
            const Vec3 a = model[static_cast<size_t>(chain[0])].translation(), m = model[static_cast<size_t>(chain[1])].translation(),
                       e = model[static_cast<size_t>(pin.bone)].translation();
            Vec3 bend = m - (a + e) * 0.5f;
            if (lengthSq(bend) < 1e-8f) bend = model[static_cast<size_t>(chain[1])].vector({0, 0, 1});
            solveTwoBone(*s, pose, chain[0], chain[1], pin.bone, target, m + bend * 4.0f);
        } else {
            std::vector<int> full = chain;
            full.push_back(pin.bone);
            solveFabrik(*s, pose, full, target);
        }
        keyBones(pose, chain);
        preview_.setClip(clip_);
        preview_.show(time_);
    }
}

// ============================================================================ mirror

const std::vector<int>& AnimationWindow::mirrorBones() {
    const Skeleton* s = preview_.skeleton();
    const uint64_t model = poseModel();
    if (s && (model != mirrorModel_ || mirrorMap_.size() != s->bones.size())) {
        mirrorModel_ = model;
        Humanoid humanoid;
        if (const AssetInfo* info = context_.assets().find(model)) humanoid = readModelRig(info->path).humanoid;
        if (!humanoid.mapped()) humanoid = detectHumanoid(*s);
        mirrorMap_ = mirrorMap(*s, &humanoid);
    }
    return mirrorMap_;
}

void AnimationWindow::mirrorShownPose() {
    const Skeleton* s = preview_.skeleton();
    std::vector<BoneTransform> out;
    mirrorPose(*s, mirrorBones(), preview_.pose(), out);
    std::vector<int> all(s->bones.size());
    for (size_t b = 0; b < all.size(); ++b) all[b] = static_cast<int>(b);
    keyBones(out, all);
    posed("Mirror Pose");
}

void AnimationWindow::mirrorClip() {
    // every frame sampled, mirrored and keyed again (keys thinned as Reduce keys does); fields stay as they are
    const Skeleton* s = preview_.skeleton();
    const std::vector<int>& map = mirrorBones();
    const float rate = clip_.sampleRate > 0.0f ? clip_.sampleRate : 30.0f;
    const int frames = std::max(1, static_cast<int>(std::lround(clip_.length * rate)));
    const size_t n = s->bones.size();
    // the channels that get keys: those the clip has, and their partners'
    std::vector<uint8_t> channels(n, 0);  // bit 0 position, 1 rotation, 2 scale
    for (const SourceTrack& t : clip_.tracks) {
        if (!t.isBone() || t.muted) continue;
        const int b = s->find(t.bone);
        if (b < 0) continue;
        const uint8_t bit = static_cast<uint8_t>(1u << static_cast<int>(t.channel));
        channels[static_cast<size_t>(b)] |= bit;
        channels[static_cast<size_t>(map[static_cast<size_t>(b)])] |= bit;
    }
    std::vector<std::vector<BoneTransform>> poses(static_cast<size_t>(frames) + 1);
    std::vector<BoneTransform> pose;
    for (int f = 0; f <= frames; ++f) {
        preview_.poseAt(std::min(static_cast<float>(f) / rate, clip_.length), pose);
        mirrorPose(*s, map, pose, poses[static_cast<size_t>(f)]);
    }
    const float step = 1.0f / rate;
    for (size_t b = 0; b < n; ++b) {
        for (int c = 0; c < 3; ++c) {
            if (!(channels[b] & (1u << c))) continue;
            const BoneChannel channel = static_cast<BoneChannel>(c);
            const int t = addBoneTrack(s->bones[b].name, channel);
            SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
            if (track.locked) continue;
            for (Curve& curve : track.curves) curve.keys.clear();
            Vec3 lastEuler{};
            Quat lastQ{};
            for (int f = 0; f <= frames; ++f) {
                const BoneTransform& l = poses[static_cast<size_t>(f)][b];
                const float time = std::min(static_cast<float>(f) * step, clip_.length);
                float v[4] = {};
                if (channel == BoneChannel::Rotation && track.rotation == RotationMode::Quaternion) {
                    Quat q = l.rotation;
                    if (f > 0 && dot(q, lastQ) < 0) q = Quat{-q.x, -q.y, -q.z, -q.w};
                    lastQ = q;
                    v[0] = q.x, v[1] = q.y, v[2] = q.z, v[3] = q.w;
                } else if (channel == BoneChannel::Rotation) {
                    lastEuler = f == 0 ? quatToEuler(l.rotation) : quatToEuler(l.rotation, lastEuler);
                    v[0] = lastEuler.x, v[1] = lastEuler.y, v[2] = lastEuler.z;
                } else {
                    const Vec3 p = channel == BoneChannel::Position ? l.translation : l.scale;
                    v[0] = p.x, v[1] = p.y, v[2] = p.z;
                }
                for (size_t k = 0; k < track.curves.size(); ++k) {
                    CurveKey key;
                    key.time = time;
                    key.value = v[k];
                    key.tangent = TangentMode::Auto;
                    track.curves[k].keys.push_back(key);
                }
            }
            const float tolerance = channel == BoneChannel::Rotation ? (track.rotation == RotationMode::Quaternion ? 1e-4f : 0.05f) : 2e-4f;
            for (Curve& curve : track.curves) {
                curve.updateTangents();
                reduceCurve(curve, tolerance, step * 0.5f);
            }
        }
    }
    // foot markers and events named Left / Right change sides too
    auto swapSide = [](std::string& name) {
        static const std::pair<const char*, const char*> kSides[] = {{"Left", "Right"}, {"left", "right"}, {"FootL", "FootR"}, {"_l", "_r"}, {"_L", "_R"}};
        for (const auto& [a, b] : kSides) {
            const size_t ia = name.find(a), ib = name.find(b);
            if (ia != std::string::npos) return void(name.replace(ia, std::strlen(a), b));
            if (ib != std::string::npos) return void(name.replace(ib, std::strlen(b), a));
        }
    };
    for (ClipMarker& m : clip_.markers) swapSide(m.name), m.nameHash = nameHash(m.name);
    for (ClipEvent& e : clip_.events) swapSide(e.name), e.nameHash = nameHash(e.name);
    selection_.clear();
    posed("Mirror Clip");
}

// ============================================================================ library poses

void AnimationWindow::insertPose(const LibraryPose& libraryPose, float weight, bool mirrored) {
    if (!canPose()) return;
    const Skeleton* s = preview_.skeleton();
    std::vector<BoneTransform> pose = preview_.pose();
    std::vector<int> bones;
    if (mirrored) {
        // the library pose on this skeleton (the rest where it has nothing), mirrored, then only its bones' partners
        std::vector<BoneTransform> full = pose, flipped;
        blendPose(*s, libraryPose, 1.0f, full);
        mirrorPose(*s, mirrorBones(), full, flipped);
        LibraryPose other;
        for (const auto& [name, t] : libraryPose.bones) {
            const int b = s->find(name);
            if (b < 0) continue;
            const int p = mirrorBones()[static_cast<size_t>(b)];
            other.bones.emplace_back(s->bones[static_cast<size_t>(p)].name, flipped[static_cast<size_t>(p)]);
        }
        blendPose(*s, other, weight, pose);
        for (const auto& [name, t] : other.bones) bones.push_back(s->find(name));
    } else {
        blendPose(*s, libraryPose, weight, pose);
        for (const auto& [name, t] : libraryPose.bones)
            if (const int b = s->find(name); b >= 0) bones.push_back(b);
    }
    keyBones(pose, bones);
    posed("Insert Pose");
}

// ============================================================================ the panel

void AnimationWindow::drawPoseSettings() {
    const Skeleton* s = preview_.skeleton();
    const std::string boneName = selectedBone_ >= 0 && static_cast<size_t>(selectedBone_) < s->bones.size() ? s->bones[static_cast<size_t>(selectedBone_)].name : std::string();
    ImGui::TextDisabled("%s: %s", tr("Bone"), boneName.empty() ? tr("(click a joint in the Scene view)") : boneName.c_str());
    {
        UndoService::Ignore ignore;  // how posing works, not the clip
        ImGui::Checkbox(tr("IK"), &ik_);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Moving a bone (move gizmo) turns the bones above it so it gets there: a hand pulls the arm, a foot the leg."));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        ImGui::SliderInt(tr("Chain"), &ikLength_, 2, 6);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How many bones above the moved one turn: 2 bends a limb at its middle joint, more spreads the turn along a spine or a tail."));
    }
    // pins
    if (selectedBone_ >= 0) {
        auto pinned = std::find_if(pins_.begin(), pins_.end(), [&](const Pin& p) { return p.bone == selectedBone_; });
        if (pinned == pins_.end()) {
            if (ui::button(tr("Pin"))) {
                Mat34 world;
                if (preview_.boneWorld(selectedBone_, world)) pins_.push_back({selectedBone_, world.translation()});
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("The bone stays where it is now while you pose others: its chain (IK) follows. A foot on the ground, a hand on a rail."));
        } else if (ui::button(tr("Unpin"))) {
            pins_.erase(pinned);
        }
        ImGui::SameLine();
    }
    if (!pins_.empty()) {
        if (ui::smallButton(trf("Remove pins ({})", pins_.size()).c_str())) pins_.clear();
    } else if (selectedBone_ >= 0) {
        ImGui::NewLine();
    }
}

void AnimationWindow::drawBoneToolOptions() {
    if (!canPose()) return;
    struct Operation {
        const char* label;
        ui::Icon icon;
    };
    static const Operation kOperations[] = {{TR_NOOP("Move"), ui::Icon::Move}, {TR_NOOP("Rotate"), ui::Icon::Rotate}, {TR_NOOP("Scale"), ui::Icon::Scale}};
    static const char* const kKeys[] = {"W", "E", "R"};
    for (int i = 0; i < 3; ++i) {
        if (i > 0) ImGui::SameLine();
        ImGui::PushID(i);
        if (ui::iconButton("##operation", kOperations[i].icon, (std::string(tr(kOperations[i].label)) + "  (" + kKeys[i] + ")").c_str(), boneOperation_ == i))
            boneOperation_ = i;
        ImGui::PopID();
    }
    drawPoseSettings();
}

void AnimationWindow::drawPosePanel() {
    if (!canPose()) return;
    const Skeleton* s = preview_.skeleton();
    if (!ImGui::CollapsingHeader(tr("Pose"), ImGuiTreeNodeFlags_DefaultOpen)) return;
    const bool layered = clip_.base.valid();
    drawPoseSettings();
    // copy / paste / mirror
    if (ui::button(tr("Copy Pose"))) poseClipboard_ = capturePose("Clipboard", *s, preview_.pose());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Every bone as shown at the cursor (by bone name: it pastes into other clips and models with the same names)."));
    ImGui::SameLine();
    ImGui::BeginDisabled(selectedBone_ < 0);
    if (ui::button(tr("Copy Bones"))) poseClipboard_ = capturePose("Clipboard", *s, preview_.pose(), selectedBranch());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tr("The selected bone and the bones below it."));
    ImGui::EndDisabled();
    ImGui::BeginDisabled(poseClipboard_.bones.empty());
    if (ui::button(tr("Paste Pose"))) insertPose(poseClipboard_, 1.0f, false);
    ImGui::SameLine();
    if (ui::button(tr("Paste Mirrored"))) insertPose(poseClipboard_, 1.0f, true);
    ImGui::EndDisabled();
    if (ui::button(tr("Mirror Pose"))) mirrorShownPose();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Keys at the cursor: left and right swapped (bones paired by the model's humanoid description or by their names)."));
    ImGui::SameLine();
    ImGui::BeginDisabled(layered);
    if (ui::button(tr("Mirror Clip"))) mirrorClip();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Every bone's motion mirrored over the whole clip (a left step becomes a right one). Fields of components stay as they are."));
    if (layered) ui::hint(tr("A correction layer: poses are keyed as offsets from the imported clip."));
    // what is drawn in the Scene view
    UndoService::Ignore ignore;
    ImGui::Checkbox(tr("Onion skin"), &onion_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The skeleton a few frames before (red) and after (green) the cursor."));
    if (onion_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(70);
        ImGui::SliderInt("##onionCount", &onionCount_, 1, 5);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80);
        ImGui::DragInt(tr("frames apart"), &onionStep_, 0.2f, 1, 60);
    }
    ImGui::Checkbox(tr("Trajectory"), &trajectory_);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("The path of the selected bone (or of the root) over the clip; dots mark keys. Click the path to move the time there."));
}

// ============================================================================ the Scene view

void AnimationWindow::drawPoseOverlay(const SceneOverlay& view) {
    const Skeleton* s = preview_.skeleton();
    if (!s) return;
    const Mat34 root = preview_.rootMatrix();
    const float rate = clip_.sampleRate > 0.0f ? clip_.sampleRate : 30.0f;
    std::vector<BoneTransform> pose;
    std::vector<Mat34> model;
    // onion skin: thin skeletons around the cursor, fading with the distance
    if (onion_) {
        for (int i = -onionCount_; i <= onionCount_; ++i) {
            if (i == 0) continue;
            float t = time_ + static_cast<float>(i * onionStep_) / rate;
            if (clip_.loop) t = std::fmod(std::fmod(t, clip_.length) + clip_.length, clip_.length);
            else if (t < 0.0f || t > clip_.length) continue;
            if (!preview_.poseAt(t, pose)) break;
            localToModel(*s, pose, model);
            const float fade = 1.0f - (static_cast<float>(std::abs(i)) - 1.0f) / static_cast<float>(onionCount_ + 1);
            const ImU32 color = i < 0 ? ui::overlayColor(ui::Hue::Red, 0.67f * fade) : ui::overlayColor(ui::Hue::Green, 0.67f * fade);
            for (size_t b = 0; b < s->bones.size(); ++b)
                if (const int p = s->bones[b].parent; p >= 0) view.line((root * model[static_cast<size_t>(p)]).translation(), (root * model[b]).translation(), color, 1.5f);
        }
    }
    // the trajectory of the selected bone (or the first root)
    trajectoryPoints_.clear();
    trajectoryTimes_.clear();
    if (trajectory_) {
        const int bone = selectedBone_ >= 0 && static_cast<size_t>(selectedBone_) < s->bones.size() ? selectedBone_ : 0;
        const int frames = std::max(1, static_cast<int>(std::lround(clip_.length * rate)));
        for (int f = 0; f <= frames; ++f) {
            const float t = std::min(static_cast<float>(f) / rate, clip_.length);
            if (!preview_.poseAt(t, pose)) break;
            localToModel(*s, pose, model);
            trajectoryPoints_.push_back((root * model[static_cast<size_t>(bone)]).translation());
            trajectoryTimes_.push_back(t);
        }
        for (size_t i = 1; i < trajectoryPoints_.size(); ++i) {
            const bool past = trajectoryTimes_[i] <= time_;
            view.line(trajectoryPoints_[i - 1], trajectoryPoints_[i], past ? ui::overlayColor(ui::Hue::Amber, 0.86f) : ui::overlayColor(ui::Hue::Amber, 0.43f), 2.0f);
        }
        // the keys of the bone's tracks
        std::vector<float> keyTimes;
        for (const SourceTrack& t : clip_.tracks)
            if (t.isBone() && t.bone == s->bones[static_cast<size_t>(bone)].name)
                for (const Curve& c : t.curves)
                    for (const CurveKey& k : c.keys) keyTimes.push_back(k.time);
        std::sort(keyTimes.begin(), keyTimes.end());
        keyTimes.erase(std::unique(keyTimes.begin(), keyTimes.end(), [](float a, float b) { return std::abs(a - b) < 1e-4f; }), keyTimes.end());
        for (float kt : keyTimes) {
            const size_t i = std::min(trajectoryPoints_.size() - 1, static_cast<size_t>(std::lround(kt * rate)));
            ImVec2 sp;
            if (!trajectoryPoints_.empty() && view.project(trajectoryPoints_[i], sp)) view.draw->AddCircleFilled(sp, 3.5f, ui::color(ui::Role::PictureMark));
        }
    }
    // pins: a mark where each pinned bone has to be
    for (const Pin& pin : pins_) {
        ImVec2 sp;
        if (!view.project(pin.world, sp)) continue;
        view.draw->AddQuadFilled(ImVec2(sp.x, sp.y - 6), ImVec2(sp.x + 6, sp.y), ImVec2(sp.x, sp.y + 6), ImVec2(sp.x - 6, sp.y), ui::overlayColor(ui::Hue::Red, 0.9f));
        Mat34 world;
        if (preview_.boneWorld(pin.bone, world)) view.line(pin.world, world.translation(), ui::overlayColor(ui::Hue::Red, 0.63f), 1.0f);
    }
}

bool AnimationWindow::pickOnTrajectory(SceneToolInput& view) {
    if (!trajectory_ || trajectoryPoints_.empty() || !view.hovered || view.flying || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return false;
    const ImGuiIO& io = ImGui::GetIO();
    int best = -1;
    float bestD = 6.0f * 6.0f;
    for (size_t i = 0; i < trajectoryPoints_.size(); ++i) {
        ImVec2 sp;
        if (!view.project(trajectoryPoints_[i], sp)) continue;
        const float dx = sp.x - io.MousePos.x, dy = sp.y - io.MousePos.y;
        if (dx * dx + dy * dy < bestD) bestD = dx * dx + dy * dy, best = static_cast<int>(i);
    }
    if (best < 0) return false;
    time_ = trajectoryTimes_[static_cast<size_t>(best)];
    playing_ = false;
    view.captureMouse = true;
    return true;
}

// ============================================================================ tools (animation_pose)

bool AnimationWindow::poseTool(EntityId entity, const std::filesystem::path& file, const nlohmann::json& args, nlohmann::json& out, std::string& error) {
    using nlohmann::json;
    json values;
    if (!previewNow(entity, file, args.value("time", 0.0f), values, &error)) return false;
    if (!canPose()) {
        error = "the entity's Model has no skeleton";
        return false;
    }
    const Skeleton* s = preview_.skeleton();
    auto boneArg = [&](const char* key) {
        const std::string name = args.value(key, std::string());
        const int b = s->find(name);
        if (b < 0) error = "no bone '" + name + "' in the skeleton";
        return b;
    };
    auto vecArg = [&](const char* key, Vec3& v) {
        const json a = args.value(key, json());
        if (!a.is_array() || a.size() != 3) return error = std::string(key) + " must be [x, y, z]", false;
        v = {a[0].get<float>(), a[1].get<float>(), a[2].get<float>()};
        return true;
    };
    ikLength_ = std::clamp(args.value("chain", 2), 2, 6);
    pins_.clear();
    for (const json& p : args.value("pins", json::array())) {
        const int b = p.is_string() ? s->find(p.get<std::string>()) : -1;
        Mat34 world;
        if (b < 0 || !preview_.boneWorld(b, world)) return error = "no bone " + p.dump() + " to pin", false;
        pins_.push_back({b, world.translation()});
    }
    const std::string op = args.value("op", std::string("bones"));
    bool edited = true;
    if (op == "bones") {
        edited = false;
    } else if (op == "mirrorPose") {
        mirrorShownPose();
    } else if (op == "mirrorClip") {
        if (clip_.base.valid()) return error = "a correction layer cannot be mirrored (bake it first)", false;
        mirrorClip();
    } else if (op == "ik") {
        const int b = boneArg("bone");
        Vec3 target;
        if (b < 0 || !vecArg("target", target)) return false;
        std::vector<int> moved = ikChain(b, ikLength_);
        if (!poseByIk(b, inverse(preview_.rootMatrix()).point(target))) return error = "the bone has no parent to turn", false;
        preview_.setClip(clip_);
        preview_.show(time_);
        moved.push_back(b);
        applyPins(moved);
        posed("IK");
    } else if (op == "move" || op == "rotate") {
        const int b = boneArg("bone");
        if (b < 0) return false;
        std::vector<BoneTransform> pose = preview_.pose();
        if (op == "move") {
            Vec3 offset;
            if (!vecArg("offset", offset)) return false;
            std::vector<Mat34> model;
            localToModel(*s, pose, model);
            const Mat34 root = preview_.rootMatrix();
            const int parent = s->bones[static_cast<size_t>(b)].parent;
            const Mat34 parentWorld = parent >= 0 ? root * model[static_cast<size_t>(parent)] : root;
            pose[static_cast<size_t>(b)].translation = inverse(parentWorld).point((root * model[static_cast<size_t>(b)]).translation() + offset);
        } else {
            Vec3 euler;
            if (!vecArg("euler", euler)) return false;
            pose[static_cast<size_t>(b)].rotation = eulerToQuat(euler);
        }
        keyBones(pose, {b});
        preview_.setClip(clip_);
        preview_.show(time_);
        applyPins({b});
        posed("Pose Bone");
    } else if (op == "insert" || op == "capture") {
        const fs::path library = context_.project().root / pathFromUtf8(args.value("library", std::string()));
        PoseLibrary lib;
        std::error_code ec;
        if (fs::exists(library, ec) && !readPoseLibrary(library, lib, &error)) return false;
        const std::string name = args.value("pose", std::string());
        auto found = std::find_if(lib.poses.begin(), lib.poses.end(), [&](const LibraryPose& p) { return p.name == name; });
        if (op == "insert") {
            if (found == lib.poses.end()) return error = "no pose '" + name + "' in the library", false;
            insertPose(*found, args.value("weight", 1.0f), args.value("mirrored", false));
        } else {
            std::vector<int> bones;
            if (args.contains("bone")) {
                const int b = boneArg("bone");
                if (b < 0) return false;
                const int keep = selectedBone_;
                selectedBone_ = b;
                bones = selectedBranch();
                selectedBone_ = keep;
            }
            LibraryPose p = capturePose(name.empty() ? "Pose " + std::to_string(lib.poses.size() + 1) : name, *s, preview_.pose(), bones);
            if (found != lib.poses.end()) *found = std::move(p);
            else lib.poses.push_back(std::move(p));
            if (!lib.skeleton) lib.skeleton = poseModel();
            if (!writePoseLibrary(library, lib, &error)) return false;
            context_.refreshAssets();
            edited = false;
        }
    } else {
        return error = "unknown op '" + op + "'", false;
    }
    pins_.clear();
    if (edited && args.value("save", true)) {
        doc_.undoStack().commit();
        if (!doc_.save()) return error = "could not save " + pathToUtf8(path_), false;
    }
    // where the bones are now (world space)
    json bones = json::object();
    const std::vector<int>& partners = mirrorBones();
    for (size_t b = 0; b < s->bones.size(); ++b) {
        Mat34 world;
        if (!preview_.boneWorld(static_cast<int>(b), world)) continue;
        const Vec3 p = world.translation();
        json j{{"world", {p.x, p.y, p.z}}};
        if (partners[b] != static_cast<int>(b)) j["mirror"] = s->bones[static_cast<size_t>(partners[b])].name;
        bones[s->bones[b].name] = std::move(j);
    }
    out = json{{"op", op}, {"time", time_}, {"tracks", clip_.tracks.size()}, {"bones", std::move(bones)}};
    return true;
}

}  // namespace me::editor
