// Animation Studio: the viewport. The model in its own preview world, the skeleton drawn over it (joints colored
// by side, the selected bone, joints at their limits, pins, rig controls, the selected joint's limit), and posing:
// a click selects a joint, a drag moves it with IK (Move) or turns it (Rotate).
#include <algorithm>
#include <cmath>

#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipConstraints.h"
#include "me/animation/IkSolvers.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor {
using namespace me::anim;

namespace {
constexpr float kPickRadius = 9.0f;
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 v) {
    const float l = std::sqrt(dot3(v, v));
    return l > 1e-9f ? v * (1.0f / l) : Vec3{0, 1, 0};
}
bool rayPlane(Vec3 origin, Vec3 dir, Vec3 point, Vec3 normal, Vec3& hit) {
    const float d = dot3(dir, normal);
    if (std::fabs(d) < 1e-6f) return false;
    const float t = dot3(point - origin, normal) / d;
    if (t < 0) return false;
    hit = origin + dir * t;
    return true;
}
}  // namespace

ImU32 StudioWindow::boneColor(int bone) const {
    // left blue, right red, middle yellow (the character's own left: +X when it faces +Z)
    const int partner = static_cast<size_t>(bone) < mirror_.size() ? mirror_[static_cast<size_t>(bone)] : bone;
    if (partner == bone || static_cast<size_t>(bone) >= modelPose_.size()) return ui::overlayColor(ui::Hue::Yellow);
    return modelPose_[static_cast<size_t>(bone)].translation().x >= modelPose_[static_cast<size_t>(partner)].translation().x ? ui::overlayColor(ui::Hue::Sky)
                                                                                                                         : ui::overlayColor(ui::Hue::Coral);
}

int StudioWindow::pickBone(ImVec2 mouse) const {
    int best = -1;
    float bestDistance = kPickRadius * kPickRadius;
    for (size_t b = 0; b < modelPose_.size(); ++b) {
        ImVec2 p;
        if (!preview_.project(modelPose_[b].translation(), p)) continue;
        const float dx = p.x - mouse.x, dy = p.y - mouse.y, d = dx * dx + dy * dy;
        if (d < bestDistance) bestDistance = d, best = static_cast<int>(b);
    }
    return best;
}

void StudioWindow::togglePin(int bone) {
    if (bone < 0 || static_cast<size_t>(bone) >= modelPose_.size()) return;
    const auto it = std::find_if(pins_.begin(), pins_.end(), [&](const PosePin& p) { return p.bone == bone; });
    if (it != pins_.end()) pins_.erase(it);
    else pins_.push_back({bone, modelPose_[static_cast<size_t>(bone)].translation()});
}

void StudioWindow::drawViewport(ImVec2 size) {
    if (!model_ || !imported_ || skeleton_.bones.empty()) {
        ImGui::Dummy(ImVec2(1, size.y * 0.3f));
        ui::emptyState(tr("Choose a skinned model"), tr("Pick a model with a skeleton in the toolbar (or open a .rig / .clip) to pose it here."),
                       ui::Icon::Animation);
        return;
    }
    if (!preview_.ready()) {
        ui::emptyState(tr("No preview"), tr("The preview renderer could not start."), ui::Icon::Warning);
        return;
    }
    localToModel(skeleton_, pose_, modelPose_);
    preview_.figures.clear();
    preview_.figures.push_back({model_, imported_, pose_, travelOffset(), false});
    if (sequenceView_) {
        const AnimationClip* shown = nullptr;
        std::vector<BoneTransform> unused;
        if (sequenceStep_ >= 0 && static_cast<size_t>(sequenceStep_) < sequence_.size()) {
            const float local = sequenceTime_ - sequence_[static_cast<size_t>(sequenceStep_)].start;
            if (sequencePose(sequenceStep_, local, unused, &shown) && shown) clipShapes(*shown, local, false, preview_.figures.back().shapes);
        }
    } else if (compiledOk_) {
        clipShapes(compiled_, time_, false, preview_.figures.back().shapes);
    }
    addGhosts();
    addProps();
    if (!framed_) {
        Vec3 min, max;
        if (preview_.modelBounds(model_, min, max)) {
            const Vec3 center = (min + max) * 0.5f;
            preview_.frame(center, std::max(0.5f, std::sqrt(lengthSq(max - min)) * 0.5f));
            framed_ = true;
        }
    }
    preview_.draw(size);
    drawOverlay();

    if (tool_ == Tool::Capsules && !dragging_) {
        capsuleTool();
        return;
    }
    capsuleDrag_ = -1;
    // posing
    const ImGuiIO& io = ImGui::GetIO();
    if (dragging_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) updateDrag();
        else endDrag();
    } else if (preview_.hovered() && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && trailKeyAt(io.MousePos) >= 0) {
        // a key on the motion trail: go to it, and drag the bone there
        time_ = trailKeyTimes_[static_cast<size_t>(trailKeyAt(io.MousePos))];
        unkeyed_.clear();
        samplePose();
        localToModel(skeleton_, pose_, modelPose_);
        if (tool_ != Tool::Select && canPose()) beginDrag(selectedBone_);
    } else if (preview_.hovered() && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const int bone = pickBone(io.MousePos);
        selectedBone_ = bone;
        selectedSet_ = -1;
        selectedCapsule_ = 0;
        if (bone >= 0 && tool_ != Tool::Select && canPose()) beginDrag(bone);
    }
    if (preview_.hovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && selectedBone_ >= 0) togglePin(selectedBone_);
}

void StudioWindow::drawOverlay() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(preview_.imageMin(), preview_.imageMax(), true);
    drawRootPath(dl);
    if (lengthSq(travelOffset()) > 0.0f) {  // the figure has moved along its path: the joints are not where it is
        dl->PopClipRect();
        return;
    }
    const size_t n = modelPose_.size();
    std::vector<ImVec2> screen(n);
    std::vector<char> visible(n, 0);
    for (size_t b = 0; b < n; ++b) visible[b] = preview_.project(modelPose_[b].translation(), screen[b]) ? 1 : 0;
    // the Capsules tool: only small joints, the capsules are what matters
    const bool capsules = tool_ == Tool::Capsules;
    // bones as lines from their parents
    for (size_t b = 0; b < n && !capsules; ++b) {
        const int p = skeleton_.bones[b].parent;
        if (p < 0 || !visible[b] || !visible[static_cast<size_t>(p)]) continue;
        const bool hot = static_cast<int>(b) == selectedBone_ || p == selectedBone_;
        dl->AddLine(screen[static_cast<size_t>(p)], screen[b], hot ? ui::color(ui::Role::PictureMark) : boneColor(static_cast<int>(b)) & 0xb0ffffff, hot ? 3.0f : 2.0f);
    }
    // rig controls: IK handles (a square at a chain's end), FK controls (a ring)
    if (hasRig_ && !capsules)
        for (const RigControl& c : rig_.controls) {
            int bone = -1;
            if (!c.chain.empty()) {
                for (const RigChain& chain : rig_.chains)
                    if (chain.name == c.chain) bone = skeleton_.find(chain.end);
            } else {
                bone = skeleton_.find(c.bone);
            }
            if (bone < 0 || !visible[static_cast<size_t>(bone)]) continue;
            // the control's own colour from the rig (user data, not a theme colour)
            const ImU32 color = ImGui::ColorConvertFloat4ToU32(ImVec4(static_cast<float>((c.color >> 16) & 0xff) / 255.0f,
                                                                      static_cast<float>((c.color >> 8) & 0xff) / 255.0f,
                                                                      static_cast<float>(c.color & 0xff) / 255.0f, 0.88f));
            const ImVec2 at = screen[static_cast<size_t>(bone)];
            if (!c.chain.empty()) dl->AddRect(ImVec2(at.x - 8, at.y - 8), ImVec2(at.x + 8, at.y + 8), color, ui::rounding(ui::Shape::Frame), 2.0f);
            else dl->AddCircle(at, 11.0f, color, 24, 2.0f);
        }
    // joints: filled by side, orange ring at a limit, white for the selection
    for (size_t b = 0; b < n; ++b) {
        if (!visible[b]) continue;
        const int bone = static_cast<int>(b);
        const bool selected = bone == selectedBone_;
        if (capsules) {
            dl->AddCircleFilled(screen[b], 2.5f, selected ? ui::color(ui::Role::PictureMark) : ui::color(ui::Role::PictureTextDim));
            continue;
        }
        dl->AddCircleFilled(screen[b], selected ? 6.0f : 4.0f, selected ? ui::color(ui::Role::PictureMark) : boneColor(bone));
        if (const JointLimit* l = skeleton_.limit(bone); l && atLimit(*l, skeleton_.bones[b].rest.rotation, pose_[b].rotation))
            dl->AddCircle(screen[b], 8.0f, ui::overlayColor(ui::Hue::Orange), 16, 2.0f);
    }
    // pins
    for (const PosePin& pin : pins_) {
        ImVec2 at;
        if (!preview_.project(pin.position, at)) continue;
        dl->AddTriangleFilled(ImVec2(at.x, at.y + 2), ImVec2(at.x - 6, at.y + 12), ImVec2(at.x + 6, at.y + 12), ui::overlayColor(ui::Hue::Magenta));
    }
    // the selected joint's limit: a hinge's arc, a ball's cone (the directions the bone may point)
    if (!capsules && selectedBone_ >= 0 && static_cast<size_t>(selectedBone_) < n)
        if (const JointLimit* l = skeleton_.limit(selectedBone_); l && l->type != JointType::Free) {
            const Bone& bone = skeleton_.bones[static_cast<size_t>(selectedBone_)];
            const int parent = bone.parent;
            // the bone's frame at rest relative to its parent's current pose (where the limit is measured from)
            const Quat parentRotation = parent >= 0 ? rotationOf(modelPose_[static_cast<size_t>(parent)]) : Quat{};
            const Quat frame = normalize(parentRotation * bone.rest.rotation);
            const Vec3 origin = modelPose_[static_cast<size_t>(selectedBone_)].translation();
            int child = -1;
            for (size_t c = static_cast<size_t>(selectedBone_) + 1; c < n && child < 0; ++c)
                if (skeleton_.bones[c].parent == selectedBone_) child = static_cast<int>(c);
            const float length = child >= 0 ? std::max(0.05f, std::sqrt(lengthSq(skeleton_.bones[static_cast<size_t>(child)].rest.translation))) : 0.15f;
            const Vec3 along = child >= 0 ? unit(skeleton_.bones[static_cast<size_t>(child)].rest.translation) : Vec3{0, 1, 0};
            const ImU32 color = ui::overlayColor(ui::Hue::Orange, 0.85f);
            std::vector<ImVec2> points;
            auto addPoint = [&](Vec3 localDir) {
                ImVec2 p;
                if (preview_.project(origin + rotate(frame, localDir) * length, p)) points.push_back(p);
            };
            if (l->type == JointType::Hinge) {
                for (int i = 0; i <= 24; ++i) {
                    const float a = l->minAngle + (l->maxAngle - l->minAngle) * static_cast<float>(i) / 24.0f;
                    addPoint(rotate(axisAngle(unit(l->axis), a), along));
                }
                ImVec2 o;
                if (preview_.project(origin, o) && points.size() > 1) {
                    dl->AddLine(o, points.front(), color, 1.5f);
                    dl->AddLine(o, points.back(), color, 1.5f);
                }
                if (points.size() > 1) dl->AddPolyline(points.data(), static_cast<int>(points.size()), color, 2.0f);
            } else {
                const Vec3 axis = unit(l->axis), u = swingAxisOf(*l), v = cross3(axis, u);
                for (int i = 0; i <= 32; ++i) {
                    const float phi = 6.2831853f * static_cast<float>(i) / 32.0f;
                    const float c = l->swing[1] * std::cos(phi), s = l->swing[0] * std::sin(phi);
                    const float r = (l->swing[0] > 0 && l->swing[1] > 0) ? l->swing[0] * l->swing[1] / std::sqrt(c * c + s * s) : 0.0f;
                    const Vec3 heading = u * std::cos(phi) + v * std::sin(phi);
                    addPoint(rotate(axisAngle(unit(cross3(axis, heading)), r), axis));
                }
                if (points.size() > 1) dl->AddPolyline(points.data(), static_cast<int>(points.size()), color, 2.0f, ImDrawFlags_Closed);
                ImVec2 o, tip;
                if (preview_.project(origin, o) && preview_.project(origin + rotate(frame, axis) * length, tip)) dl->AddLine(o, tip, color, 1.0f);
            }
        }
    drawCapsules(dl);
    drawTrail(dl);
    // what a drag does, in the corner
    const char* help = tool_ == Tool::Move ? tr("Drag a joint: IK   Shift: ignore limits   Ctrl: full body   Double-click: pin")
                       : tool_ == Tool::Rotate ? tr("Drag a joint: turn it   Shift: ignore limits   Double-click: pin")
                       : tool_ == Tool::Capsules ? tr("Click a capsule, drag its ends, middle or side   Delete: remove it")
                                               : tr("Click a joint to select it");
    const ImVec2 corner(preview_.imageMin().x + 8, preview_.imageMax().y - ImGui::GetTextLineHeight() - 8);
    dl->AddText(corner, ui::color(ui::Role::PictureTextDim), help);
    if (!hasClip_) dl->AddText(ImVec2(corner.x, preview_.imageMin().y + 8), ui::color(ui::Role::PictureText), tr("No clip open: poses are not kept"));
    else if (clip_.base.valid())
        dl->AddText(ImVec2(corner.x, preview_.imageMin().y + 8), ui::color(ui::Role::PictureText),
                    tr("A correction layer: edit it in the Animation window"));
    dl->PopClipRect();
}

void StudioWindow::beginDrag(int bone) {
    Vec3 origin, dir;
    if (!preview_.ray(ImGui::GetIO().MousePos, origin, dir)) return;
    dragging_ = true;
    dragBone_ = bone;
    dragStartPose_ = pose_;
    dragChanged_.clear();
    dragPlanePoint_ = modelPose_[static_cast<size_t>(bone)].translation();
    dragPlaneNormal_ = unit(preview_.cameraPosition() - dragPlanePoint_);
    Vec3 hit;
    dragOffset_ = rayPlane(origin, dir, dragPlanePoint_, dragPlaneNormal_, hit) ? hit - dragPlanePoint_ : Vec3{};
    dragLastMouse_ = ImGui::GetIO().MousePos;
    // a look-at control (a head): the drag turns it towards a point in front of it (Ctrl: IK as for any joint)
    lookDrag_ = tool_ == Tool::Move && lookAtControl(bone) && !ImGui::GetIO().KeyCtrl;
    if (lookDrag_) {
        lookAim_ = aimAxis(skeleton_, bone, characterForward(skeleton_));
        lookOrigin_ = dragPlanePoint_;
        lookForward_ = unit(rotate(rotationOf(modelPose_[static_cast<size_t>(bone)]), lookAim_));
    }
}

void StudioWindow::updateDrag() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.MousePos.x == dragLastMouse_.x && io.MousePos.y == dragLastMouse_.y) return;
    PoseEditOptions options;
    options.limits = limits_ && !io.KeyShift;
    options.fullBody = io.KeyCtrl;
    options.symmetry = symmetry_;
    options.mirror = &mirror_;
    std::vector<int> changed;
    if (tool_ == Tool::Move) {
        Vec3 origin, dir, hit;
        if (!preview_.ray(io.MousePos, origin, dir) || !rayPlane(origin, dir, dragPlanePoint_, dragPlaneNormal_, hit)) return;
        pose_ = dragStartPose_;  // every step from the pose the drag began with: no drift
        if (lookDrag_) {
            const Vec3 target = lookOrigin_ + lookForward_ * 0.6f + (hit - dragOffset_ - dragPlanePoint_);
            changed = lookAt(skeleton_, pose_, lookAtBones(skeleton_, *lookAtControl(dragBone_)), target, lookAim_, {0.4f, 0.6f}, options.limits);
            if (options.symmetry) mirrorChanged(skeleton_, mirror_, pose_, changed);
        } else {
            changed = dragBone(skeleton_, hasRig_ ? &rig_ : nullptr, pose_, dragBone_, hit - dragOffset_, pins_, options);
        }
    } else if (tool_ == Tool::Rotate) {
        // turning about the view axis, by the horizontal movement since the drag began
        const float angle = (io.MousePos.x - ImGui::GetIO().MouseClickedPos[ImGuiMouseButton_Left].x) * 0.01f;
        pose_ = dragStartPose_;
        changed = rotateBone(skeleton_, hasRig_ ? &rig_ : nullptr, pose_, dragBone_, axisAngle(dragPlaneNormal_ * -1.0f, angle), pins_, options);
    }
    for (int b : changed)
        if (std::find(dragChanged_.begin(), dragChanged_.end(), b) == dragChanged_.end()) dragChanged_.push_back(b);
    dragLastMouse_ = io.MousePos;
    localToModel(skeleton_, pose_, modelPose_);
}

void StudioWindow::endDrag() {
    dragging_ = false;
    lookDrag_ = false;
    std::vector<int> changed = dragChanged_;
    dragChanged_.clear();
    // the end of a chain animated in IK: its position is keyed on the channel (the bones' keys come from it on save)
    if (const RigChain* chain = chainEndingAt(dragBone_); chain && hasClip_ && !changed.empty())
        if (IkChannel* channel = findIkChannel(clip_, chain->name)) {
            const Vec3 at = bonePosition(skeleton_, pose_, dragBone_);
            const float snap = 0.25f / std::max(clip_.sampleRate, 1.0f);
            channel->target[0].setKey(time_, at.x, snap);
            channel->target[1].setKey(time_, at.y, snap);
            channel->target[2].setKey(time_, at.z, snap);
        }
    poseEdited(changed);
}

}  // namespace me::editor
