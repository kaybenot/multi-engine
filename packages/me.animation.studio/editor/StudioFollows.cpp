// Animation Studio: chaining clips (docs/design/animation-studio.md, 2.6). A clip lists the clips it continues
// ("follows"): playback can start with the end of one of them (the lead-in) and show the hand-over as a game would
// play it (the entry variant, else an inertialized transition); "Match start" keys the clip's first frame to the
// other clip's pose (exact continuity) and "Make entry" stores a correction from that pose instead (the clip keeps
// its own start and still fits several clips before it).
#include <algorithm>
#include <cmath>
#include <numeric>

#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/ClipSequence.h"
#include "me/animation/Inertialization.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"

namespace me::editor {

using namespace me::anim;

namespace {

constexpr float kLeadIn = 0.6f;          // seconds of the clip before shown by the lead-in
constexpr float kDefaultBlend = 0.2f;    // the inertialized transition shown without an entry (AnimationPlayer's fade)

}  // namespace

const AnimationClip* StudioWindow::followClip(const ClipFollow& f, std::shared_ptr<const AnimationClipSet>& keep) const {
    keep = AnimationAssets::instance().clips(f.clip, ClipLoad::All);
    if (!keep || keep->clips.empty()) return nullptr;
    return f.name.empty() ? &keep->clips[0] : keep->find(f.name);
}

bool StudioWindow::followPose(const ClipFollow& f, float before, std::vector<BoneTransform>& out) const {
    if (skeleton_.bones.empty()) return false;
    std::shared_ptr<const AnimationClipSet> keep;
    const AnimationClip* c = followClip(f, keep);
    if (!c) return false;
    const float at = handOverTime(*c, f.at);
    out.resize(skeleton_.bones.size());
    sampleClip(*c, mapTracks(*c, skeleton_), skeleton_, std::max(0.0f, at - before), false, out);
    return true;
}

const ClipEntry* StudioWindow::entryFor(const ClipFollow& f) const {
    for (const ClipEntry& e : clip_.entries)
        if (e.from == f.clip && e.fromName == f.name) return &e;
    return nullptr;
}

void StudioWindow::matchStart(const ClipFollow& f) {
    std::vector<BoneTransform> from;
    if (!followPose(f, 0.0f, from)) {
        status_ = tr("The clip before it could not be loaded");
        return;
    }
    time_ = 0.0f;
    unkeyed_.clear();
    pose_ = from;
    std::vector<int> all(skeleton_.bones.size());
    std::iota(all.begin(), all.end(), 0);
    keyBones(all);  // bones that differ from the clip's first frame get a key there
    afterKeyEdit("Match start");
}

void StudioWindow::makeEntryFrom(const ClipFollow& f) {
    std::vector<BoneTransform> from;
    if (!compiledOk_ || !followPose(f, 0.0f, from)) {
        status_ = tr("The clip before it could not be loaded");
        return;
    }
    std::vector<BoneTransform> start(skeleton_.bones.size());
    sampleClip(compiled_, trackMap_, skeleton_, 0.0f, false, start);
    const ClipEntry* old = entryFor(f);
    ClipEntry e = makeEntry(skeleton_, from, start, f.clip, f.name, old ? old->duration : 0.25f);
    if (old) clip_.entries[static_cast<size_t>(old - clip_.entries.data())] = std::move(e);
    else clip_.entries.push_back(std::move(e));
    changed("Make entry");
}

void StudioWindow::playLeadIn(int follow) {
    if (follow < 0 || static_cast<size_t>(follow) >= clip_.follows.size()) return;
    leadFollow_ = follow;
    leadLeft_ = kLeadIn;
    leadEntry_.stop();
    leadInertial_.stop();
    leadShown_.clear();
    leadShownBefore_.clear();
    unkeyed_.clear();
    playing_ = true;
}

// Playback with the lead-in: the clip before up to its hand-over, then this clip from its start with the entry
// variant (or the default inertialized transition) on top, once.
void StudioWindow::updateLeadIn(float dt) {
    if (leadFollow_ < 0 || static_cast<size_t>(leadFollow_) >= clip_.follows.size()) {
        leadFollow_ = -1;
        return;
    }
    const ClipFollow& f = clip_.follows[static_cast<size_t>(leadFollow_)];
    unkeyed_.clear();
    if (leadLeft_ > 0.0f) {
        leadLeft_ -= dt;
        if (leadLeft_ > 0.0f) {
            if (!followPose(f, leadLeft_, pose_)) leadLeft_ = 0.0f;
            leadShownBefore_.swap(leadShown_);
            leadShown_ = pose_;
            leadDt_ = dt;
            return;
        }
        // the hand-over
        time_ = 0.0f;
        samplePose();
        if (const ClipEntry* e = entryFor(f)) {
            leadEntry_.start(*e, skeleton_);
            leadEntry_.apply(pose_, 0.0f);
        } else {
            leadInertial_.start(leadShown_, leadShownBefore_, leadDt_, pose_, kDefaultBlend);
            leadInertial_.apply(pose_, 0.0f);
        }
        return;
    }
    time_ += dt;
    if (time_ >= clip_.length) {  // once through: stop at the end
        time_ = clip_.length;
        playing_ = false;
        leadFollow_ = -1;
    }
    samplePose();
    leadEntry_.apply(pose_, dt);
    leadInertial_.apply(pose_, dt);
}

void StudioWindow::drawFollowsPanel() {
    if (!hasClip_ || clip_.base.valid()) return;
    const std::string count = std::to_string(clip_.follows.size());
    if (!ui::sectionHeader(tr("Follows"), ui::Icon::Link, clip_.follows.empty() ? nullptr : count.c_str(), false, 0, false).open) return;
    AssetDatabase& assets = context_.assets();
    if (clip_.follows.empty())
        ImGui::TextWrapped("%s", tr("Clips this one continues (combo steps, sit -> stand): preview the hand-over, match the first frame "
                                    "to their pose, or make an entry variant for each of them."));
    int remove = -1;
    for (size_t i = 0; i < clip_.follows.size(); ++i) {
        ClipFollow& f = clip_.follows[i];
        ImGui::PushID(static_cast<int>(i));
        std::string name = assets.displayName(f.clip);
        if (!f.name.empty()) name += " / " + f.name;
        ImGui::TextUnformatted(name.c_str());
        ImGui::SameLine();
        if (ui::iconButton("##leadIn", ui::Icon::Play, tr("Play the end of that clip, then this one, with the transition a game shows")))
            playLeadIn(static_cast<int>(i));
        ImGui::SameLine();
        if (ui::iconButton("##remove", ui::Icon::Close, tr("Remove (its entry variant stays until you remove it)"))) remove = static_cast<int>(i);
        bool atEnd = f.at < 0.0f;
        if (ImGui::Checkbox(tr("From its exit pose"), &atEnd)) f.at = atEnd ? -1.0f : 0.0f, changed("Follows");
        if (!atEnd) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(80);
            ImGui::DragFloat("##at", &f.at, 0.01f, 0.0f, 600.0f, "%.2f s");
            if (ImGui::IsItemDeactivatedAfterEdit()) changed("Follows");
            ImGui::SetItemTooltip("%s", tr("Where that clip hands over to this one"));
        } else {
            ImGui::SetItemTooltip("%s", tr("That clip's first exit pose marker, else its end"));
        }
        if (ui::smallButton(tr("Match start"), tr("Key this clip's first frame to that clip's pose (exact continuity from that clip only)")))
            matchStart(f);
        ImGui::SameLine();
        const ClipEntry* entry = entryFor(f);
        if (ui::smallButton(entry ? tr("Update entry") : tr("Make entry"),
                            tr("Store a correction from that clip's pose that fades out: the clip keeps its own start and plays "
                               "smoothly after that clip (and after others with their own entries)")))
            makeEntryFrom(f);
        if (entry) {
            ClipEntry& e = clip_.entries[static_cast<size_t>(entry - clip_.entries.data())];
            ImGui::TextDisabled(tr("Entry: %d bones over"), static_cast<int>(e.bones.size()));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70);
            ImGui::DragFloat("##entryTime", &e.duration, 0.01f, 0.02f, 2.0f, "%.2f s");
            if (ImGui::IsItemDeactivatedAfterEdit()) changed("Entry length");
            ImGui::SameLine();
            if (ui::smallButton(tr("Remove entry"))) {
                clip_.entries.erase(clip_.entries.begin() + (entry - clip_.entries.data()));
                changed("Remove entry");
            }
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (remove >= 0) {
        clip_.follows.erase(clip_.follows.begin() + remove);
        changed("Follows");
    }
    // entries whose clip is not in the list any more
    for (size_t i = 0; i < clip_.entries.size(); ++i) {
        const ClipEntry& e = clip_.entries[i];
        const bool listed = std::any_of(clip_.follows.begin(), clip_.follows.end(), [&](const ClipFollow& f) { return f.clip == e.from && f.name == e.fromName; });
        if (listed) continue;
        ImGui::PushID(1000 + static_cast<int>(i));
        ImGui::TextDisabled("%s %s", tr("Entry from"), assets.displayName(e.from).c_str());
        ImGui::SameLine();
        if (ui::smallButton(tr("Remove entry"))) {
            clip_.entries.erase(clip_.entries.begin() + static_cast<std::ptrdiff_t>(i));
            changed("Remove entry");
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##addFollow", tr("+ Follows clip..."))) {
        for (const AssetInfo* info : assets.list(AssetType::Animation)) {
            if (info->path.extension() != ".clip" || info->path == clipPath_) continue;
            if (ImGui::Selectable(info->relative.c_str())) {
                clip_.follows.push_back({info->id, std::string(), -1.0f});
                changed("Follows");
            }
        }
        ImGui::EndCombo();
    }
}

}  // namespace me::editor
