// Animation Studio: sequences, exit poses and root motion (docs/design/animation-studio.md, 2.6 and 5 P2).
//
// The Sequence view of the timeline lays out the chain of clips the follows links make (a combo: Attack1 -> Attack2 ->
// Attack3) and plays it with the transitions a game shows: each clip's entry variant for the clip before it, else an
// inertialized transition. Clips hand over at the time their follows link names, else at the clip before's first
// "exitPose" marker, else at its end. The Clip panel's Root motion part makes a clip in place (or puts the travel back
// into the hips' keys), measures the speed the feet need, and shows the travel in the viewport.
#include <algorithm>
#include <cmath>

#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipSequence.h"
#include "me/animation/RootMotion.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor {

using namespace me::anim;
namespace fs = std::filesystem;

namespace {
constexpr float kSequenceBlend = 0.2f;  // the inertialized transition without an entry (AnimationPlayer's fade)
}

// ============================================================================ exit poses

void StudioWindow::toggleExitPoseAtCursor() {
    if (!hasClip_ || clip_.base.valid()) return;
    const float fps = std::max(clip_.sampleRate, 1.0f);
    const bool added = toggleExitPose(clip_, time_, 0.5f / fps);
    changed(added ? "Add exit pose" : "Remove exit pose");
    sequenceDirty_ = true;
}

void StudioWindow::drawExitPoses(ImDrawList* dl, float x0, float width, float length, float top, float height) {
    if (!hasClip_) return;
    for (float t : exitPoses(clip_)) {
        const float x = x0 + t / length * width;
        dl->AddTriangleFilled(ImVec2(x - 5, top), ImVec2(x + 5, top), ImVec2(x, top + 8), ui::color(ui::Role::Warn));
        dl->AddLine(ImVec2(x, top + 8), ImVec2(x, top + height), ui::color(ui::Role::Warn, 0.5f), 1.0f);
    }
}

// ============================================================================ the sequence

uint64_t StudioWindow::openClipId() const {
    if (!hasClip_) return 0;
    const AssetInfo* info = context_.assets().findByPath(clipPath_);
    return info ? info->id : 0;
}

void StudioWindow::rebuildSequence() {
    sequenceDirty_ = false;
    sequence_.clear();
    const uint64_t self = openClipId();
    if (!self) return;
    // every .clip of the project (the open one as edited now)
    std::vector<ClipSource> sources;
    std::vector<uint64_t> ids;
    for (const AssetInfo* info : context_.assets().list(AssetType::Animation)) {
        if (info->path.extension() != ".clip") continue;
        if (info->id == self) {
            sources.push_back(clip_);
        } else {
            ClipSource s;
            if (!readClipSource(info->path, s)) continue;
            sources.push_back(std::move(s));
        }
        ids.push_back(info->id);
    }
    std::vector<std::pair<uint64_t, const ClipSource*>> clips;
    for (size_t i = 0; i < ids.size(); ++i) clips.emplace_back(ids[i], &sources[i]);
    sequence_ = buildSequence(self, clips);
    for (SequenceStep& s : sequence_)
        if (s.name.empty()) s.name = context_.assets().displayName(s.clip);
    sequenceTime_ = std::min(sequenceTime_, sequenceLength(sequence_));
    sequenceStep_ = -1;
}

bool StudioWindow::sequencePose(int step, float local, std::vector<BoneTransform>& out, const AnimationClip** clipOut) const {
    if (step < 0 || static_cast<size_t>(step) >= sequence_.size() || skeleton_.bones.empty()) return false;
    out.resize(skeleton_.bones.size());
    const SequenceStep& s = sequence_[static_cast<size_t>(step)];
    if (s.clip == openClipId()) {
        if (!compiledOk_) return false;
        poseAt(std::min(local, clip_.length), out);
        if (clipOut) *clipOut = &compiled_;
        return true;
    }
    auto set = AnimationAssets::instance().clips(s.clip, ClipLoad::All);
    if (!set || set->clips.empty()) return false;
    const AnimationClip& c = set->clips[0];
    sampleClip(c, mapTracks(c, skeleton_), skeleton_, std::min(local, c.duration), false, out);
    if (clipOut) {
        sequenceKeep_ = set;  // keeps the clip alive for the caller
        *clipOut = &sequenceKeep_->clips[0];
    }
    return true;
}

void StudioWindow::showSequenceAt(float time, float dt, bool transitions) {
    const SequenceTime at = locateInSequence(sequence_, time);
    if (at.step < 0) return;
    std::vector<BoneTransform> pose;
    const AnimationClip* clip = nullptr;
    if (!sequencePose(at.step, at.local, pose, &clip)) return;
    if (!transitions || sequenceStep_ < 0 || at.step < sequenceStep_) {
        sequenceEntry_.stop();
        sequenceInertial_.stop();
    } else if (at.step != sequenceStep_) {
        // the hand-over: the entry of this clip for the clip before it, else an inertialized transition
        const ClipEntry* entry = nullptr;
        const uint64_t before = sequence_[static_cast<size_t>(at.step - 1)].clip;
        for (const ClipEntry& e : clip->entries)
            if (e.from == before) {
                entry = &e;
                break;
            }
        sequenceInertial_.stop();
        sequenceEntry_.stop();
        if (entry) {
            sequenceEntry_.start(*entry, skeleton_);
            sequenceEntry_.apply(pose, 0.0f);
        } else if (!sequenceShown_.empty()) {
            sequenceInertial_.start(sequenceShown_, sequenceShownBefore_, sequenceDt_, pose, kSequenceBlend);
            sequenceInertial_.apply(pose, 0.0f);
        }
    } else {
        if (sequenceEntry_.active()) sequenceEntry_.apply(pose, dt);
        if (sequenceInertial_.active()) sequenceInertial_.apply(pose, dt);
    }
    sequenceStep_ = at.step;
    sequenceShownBefore_.swap(sequenceShown_);
    sequenceShown_ = pose;
    sequenceDt_ = dt;
    pose_ = std::move(pose);
    unkeyed_.clear();
    if (sequence_[static_cast<size_t>(at.step)].clip == openClipId()) time_ = std::min(at.local, clip_.length);
}

void StudioWindow::updateSequence(float dt) {
    if (sequenceDirty_) rebuildSequence();
    const float total = sequenceLength(sequence_);
    if (total <= 0.0f) {
        playing_ = false;
        return;
    }
    sequenceTime_ += dt;
    if (sequenceTime_ >= total) {  // once through
        sequenceTime_ = total;
        playing_ = false;
    }
    showSequenceAt(sequenceTime_, dt, true);
}

void StudioWindow::startSequencePlayback() {
    if (sequenceDirty_) rebuildSequence();
    if (sequenceTime_ >= sequenceLength(sequence_) - 1e-4f) sequenceTime_ = 0.0f;
    sequenceStep_ = -1;
    sequenceShown_.clear();
    sequenceShownBefore_.clear();
    sequenceEntry_.stop();
    sequenceInertial_.stop();
}

void StudioWindow::appendToSequence(uint64_t clip) {
    if (sequenceDirty_) rebuildSequence();
    if (sequence_.empty() || !clip) return;
    const uint64_t last = sequence_.back().clip;
    if (clip == last) return;
    const ClipFollow link{last, std::string(), -1.0f};
    if (clip == openClipId()) {
        clip_.follows.insert(clip_.follows.begin(), link);  // the first link is the one the sequence takes
        changed("Add to sequence");
    } else {
        const AssetInfo* info = context_.assets().find(clip);
        ClipSource source;
        std::string error;
        if (!info || !readClipSource(info->path, source, &error)) {
            status_ = error.empty() ? std::string(tr("The clip could not be read")) : error;
            return;
        }
        source.follows.insert(source.follows.begin(), link);
        if (!writeClipSource(info->path, source, &error)) {
            status_ = error;
            return;
        }
        context_.refreshAssets();
    }
    sequenceDirty_ = true;
}

void StudioWindow::drawSequenceView(ImDrawList* dl, ImVec2 origin, ImVec2 avail, float x0, float width) {
    if (sequenceDirty_) rebuildSequence();
    const float rulerHeight = 20.0f, rowHeight = 30.0f;
    float total = 0.0f;
    for (const SequenceStep& s : sequence_) total = std::max(total, s.start + s.length);
    total = std::max(total, 1e-3f);
    auto timeToX = [&](float t) { return x0 + t / total * width; };
    ImGui::InvisibleButton("##sequence", ImVec2(avail.x, std::max(rulerHeight + rowHeight, avail.y)));
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    // the ruler, in seconds
    dl->AddRectFilled(ImVec2(x0, origin.y), ImVec2(x0 + width, origin.y + rulerHeight), ui::color(ui::Role::Canvas));
    const float step = total > 8.0f ? 1.0f : total > 2.0f ? 0.5f : 0.1f;
    for (float t = 0.0f; t <= total + 1e-4f; t += step) {
        const float x = timeToX(t);
        dl->AddLine(ImVec2(x, origin.y + rulerHeight - 6), ImVec2(x, origin.y + rulerHeight), ui::color(ui::Role::GridMajor));
        char label[16];
        std::snprintf(label, sizeof label, "%.1f", t);
        dl->AddText(ImVec2(x + 2, origin.y + 2), ui::color(ui::Role::TextDim), label);
    }
    dl->AddText(ImVec2(origin.x + 4, origin.y + 2), ui::color(ui::Role::TextDim), tr("Sequence"));
    if (sequence_.empty()) {
        dl->AddText(ImVec2(x0 + 8, origin.y + rulerHeight + 6), ui::color(ui::Role::TextDim), tr("Save the clip first: a sequence is made of .clip files."));
        return;
    }
    // the clips end to end: the part after the hand-over is shaded (it does not play in the sequence)
    const uint64_t self = openClipId();
    const float top = origin.y + rulerHeight + 4;
    int hoveredStep = -1;
    for (size_t i = 0; i < sequence_.size(); ++i) {
        const SequenceStep& s = sequence_[i];
        const float a = timeToX(s.start), h = timeToX(s.start + s.handOver), e = timeToX(s.start + s.length);
        const ImVec2 min(a, top), max(h, top + rowHeight);
        const ImU32 fill = ui::seriesColor(static_cast<int>(i), s.clip == self ? 0.85f : 0.5f);
        dl->AddRectFilled(min, max, fill, ui::rounding(ui::Shape::Frame));
        if (e > h + 1.0f) dl->AddRectFilled(ImVec2(h, top + 6), ImVec2(e, top + rowHeight - 6), ui::color(ui::Role::Shade), ui::rounding(ui::Shape::Frame));
        if (s.clip == self) dl->AddRect(min, max, ui::color(ui::Role::Selection), ui::rounding(ui::Shape::Frame), 2.0f);
        dl->PushClipRect(min, max, true);
        dl->AddText(ImVec2(a + 6, top + (rowHeight - ImGui::GetTextLineHeight()) * 0.5f), ui::color(ui::Role::OnFill), s.name.c_str());
        dl->PopClipRect();
        // where the next one starts
        if (i + 1 < sequence_.size()) dl->AddLine(ImVec2(h, top - 2), ImVec2(h, top + rowHeight + 2), ui::color(ui::Role::Warn), 2.0f);
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (hovered && mouse.x >= a && mouse.x < h && mouse.y >= top && mouse.y <= top + rowHeight) hoveredStep = static_cast<int>(i);
    }
    if (hoveredStep >= 0) {
        const SequenceStep& s = sequence_[static_cast<size_t>(hoveredStep)];
        ImGui::SetTooltip(tr("%s: %.2f s, hands over at %.2f s (double-click: open it)"), s.name.c_str(), s.length, s.handOver);
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && s.clip != self)
            if (const AssetInfo* info = context_.assets().find(s.clip)) openClip(info->path);
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 4, top + rowHeight + 8));
    ImGui::TextDisabled("%s", tr("A clip hands over where the clip after it follows from: its exit pose marker, else its end."));
    // scrubbing: the pose at that time, without transitions
    if (active && ImGui::GetIO().MousePos.x >= x0 - 4) {
        playing_ = false;
        sequenceTime_ = std::clamp((ImGui::GetIO().MousePos.x - x0) / width * total, 0.0f, sequenceLength(sequence_));
        showSequenceAt(sequenceTime_, 0.0f, false);
    }
    const float px = timeToX(sequenceTime_);
    dl->AddLine(ImVec2(px, origin.y), ImVec2(px, origin.y + avail.y), ui::color(ui::Role::Playhead), 2.0f);
}

void StudioWindow::drawSequenceControls() {
    ImGui::SetNextItemWidth(160);
    if (ImGui::BeginCombo("##then", tr("+ Then clip..."))) {
        const uint64_t last = sequence_.empty() ? 0 : sequence_.back().clip;
        for (const AssetInfo* info : context_.assets().list(AssetType::Animation)) {
            if (info->path.extension() != ".clip" || info->id == last) continue;
            if (std::any_of(sequence_.begin(), sequence_.end(), [&](const SequenceStep& s) { return s.clip == info->id; })) continue;
            if (ImGui::Selectable(info->relative.c_str())) appendToSequence(info->id);
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("Add a clip after the last one (it gets a follows link to it)"));
    ImGui::SameLine();
    if (ui::smallButton(tr("Refresh"), tr("Read the clips' follows links again"))) sequenceDirty_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled(tr("%d clips, %.2f s"), static_cast<int>(sequence_.size()), sequenceLength(sequence_));
}

// ============================================================================ root motion

Vec3 StudioWindow::travelOffset() const {
    if (!showTravel_ || !playing_ || sequenceView_ || leadFollow_ >= 0 || !hasClip_) return {};
    return rootOffsetAt(clip_, time_);
}

void StudioWindow::drawRootPath(ImDrawList* dl) {
    if (!showTravel_ || !hasClip_) return;
    const Vec3 v{clip_.rootVelocity.x, 0.0f, clip_.rootVelocity.z};
    if (lengthSq(v) < 1e-8f) return;
    // the path on the floor over the clip, a tick every quarter second, a dot where the character is
    ImVec2 a, b;
    if (!preview_.project({}, a) || !preview_.project(v * clip_.length, b)) return;
    dl->AddLine(a, b, ui::color(ui::Role::Info, 0.8f), 2.0f);
    for (float t = 0.25f; t < clip_.length; t += 0.25f) {
        ImVec2 p;
        if (preview_.project(v * t, p)) dl->AddCircleFilled(p, 2.5f, ui::color(ui::Role::Info, 0.8f));
    }
    ImVec2 now;
    if (preview_.project(v * time_, now)) dl->AddCircleFilled(now, 5.0f, ui::color(ui::Role::PictureMark));
}

void StudioWindow::drawRootMotionPanel() {
    if (!hasClip_ || clip_.base.valid()) return;
    ImGui::SeparatorText(tr("Root motion"));
    const float speed = std::sqrt(clip_.rootVelocity.x * clip_.rootVelocity.x + clip_.rootVelocity.z * clip_.rootVelocity.z);
    if (speed > 1e-4f) ImGui::TextDisabled(tr("In place: the character travels %.2f m/s"), speed);
    else ImGui::TextDisabled("%s", tr("No root velocity: any travel is in the keys"));
    float v[3] = {clip_.rootVelocity.x, clip_.rootVelocity.y, clip_.rootVelocity.z};
    ImGui::SetNextItemWidth(-1);
    if (ImGui::DragFloat3("##rootVelocity", v, 0.01f, -50.0f, 50.0f, "%.2f")) clip_.rootVelocity = {v[0], v[1], v[2]};
    if (ImGui::IsItemDeactivatedAfterEdit()) changed("Root velocity");
    ImGui::SetItemTooltip("%s", tr("Root velocity (m/s, model space): how fast game code should move the character while the clip plays "
                                   "(Animation.ClipVelocity; blend tree thresholds)"));
    const bool can = !skeleton_.bones.empty() && compiledOk_;
    ImGui::BeginDisabled(!can);
    if (ui::smallButton(tr("Make in place"), tr("Take the travel out of the hips' keys (sway and bobbing stay) and add it to the root velocity"))) {
        const RootMotionInfo info = makeInPlace(clip_, skeleton_);
        if (info.bone < 0) status_ = tr("No bone of this clip moves: nothing to take out");
        else {
            status_ = std::string(tr("In place: took out ")) + std::to_string(info.speed).substr(0, 4) + " m/s";
            afterKeyEdit("Make in place");
        }
    }
    ImGui::SameLine();
    if (ui::smallButton(tr("Put motion back"), tr("Move the root velocity back into the hips' keys (the clip then travels by itself)"))) {
        if (addRootMotion(clip_, skeleton_)) afterKeyEdit("Put motion back");
        else status_ = tr("No root velocity or no bone to carry it");
    }
    ImGui::SameLine();
    if (ui::smallButton(tr("From feet"), tr("Set the root velocity to the speed at which the planted feet do not slide"))) {
        const Vec3 feet = rootVelocityFromFeet(clip_, skeleton_);
        if (lengthSq(feet) < 1e-8f) status_ = tr("No foot stays planted long enough to measure");
        else {
            clip_.rootVelocity = {feet.x, clip_.rootVelocity.y, feet.z};
            changed("Root velocity from feet");
        }
    }
    ImGui::EndDisabled();
    ImGui::Checkbox(tr("Show travel"), &showTravel_);
    ImGui::SetItemTooltip("%s", tr("Draw the path in the viewport, and move the character along it while the clip plays"));
}

}  // namespace me::editor
