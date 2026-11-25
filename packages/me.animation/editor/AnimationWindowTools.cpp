// The Animation window's tools for clips from imports and motion capture (ClipTools.h): key
// reduction with a preview of what it saves, smoothing, loop repair, trimming and retiming the loop
// range, foot contacts, and baking a correction layer into a clip of its own. Each is one undo step.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "AnimationWindow.h"
#include "ClipTool.h"
#include "me/animation/ClipTools.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;

namespace {
fs::path uniqueClipFile(const fs::path& folder, const std::string& stem) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + ".clip");
    for (int i = 2; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + ".clip");
    return p;
}
}  // namespace

std::vector<int> AnimationWindow::toolTracks() const {
    std::vector<int> tracks = selectedTracks_;
    for (const KeyRef& k : selection_)
        if (std::find(tracks.begin(), tracks.end(), k.track) == tracks.end()) tracks.push_back(k.track);
    return tracks;  // empty: every track
}

void AnimationWindow::drawTools() {
    if (!ImGui::BeginPopup("##tools")) return;
    const std::vector<int> tracks = toolTracks();
    ImGui::TextDisabled("%s", tracks.empty() ? tr("On every track") : trf("On {} selected tracks", tracks.size()).c_str());
    const float rangeEnd = loopEnd_ > 0.0f ? std::min(loopEnd_, clip_.length) : clip_.length;
    {
        UndoService::Ignore ignore;  // the tools' settings are not the clip
        ImGui::SeparatorText(tr("Reduce keys"));
        ImGui::SetNextItemWidth(160);
        ImGui::DragFloat(tr("Position (cm)"), &tool_.positionCm, 0.01f, 0.0f, 10.0f, "%.2f");
        ImGui::SetNextItemWidth(160);
        ImGui::DragFloat(tr("Angle (deg)"), &tool_.angle, 0.01f, 0.0f, 10.0f, "%.2f");
        ImGui::SetNextItemWidth(160);
        ImGui::DragFloat(tr("Other values"), &tool_.value, 0.0005f, 0.0f, 1.0f, "%.4f");
    }
    ReduceSettings rs;
    rs.positionTolerance = tool_.positionCm * 0.01f;
    rs.angleTolerance = tool_.angle;
    rs.valueTolerance = tool_.value;
    if (ImGui::Button(tr("Preview"))) {
        ClipSource copy = clip_;
        tool_.preview = reduceKeys(copy, rs, tracks);
        tool_.previewed = true;
    }
    if (tool_.previewed)
        ImGui::TextDisabled("%s", trf("{} -> {} keys, worst {:.2f} cm, {:.2f} deg", tool_.preview.keysBefore, tool_.preview.keysAfter,
                                      tool_.preview.maxPositionError * 100.0f, tool_.preview.maxAngleError).c_str());
    ImGui::SameLine();
    if (ImGui::Button(tr("Reduce"))) {
        tool_.preview = reduceKeys(clip_, rs, tracks);
        tool_.previewed = true;
        selection_.clear();
        changed("Reduce Keys");
    }

    ImGui::SeparatorText(tr("Smooth"));
    {
        UndoService::Ignore ignore;
        ImGui::SetNextItemWidth(160);
        ImGui::SliderFloat(tr("Strength"), &tool_.strength, 0.0f, 1.0f, "%.2f");
        ImGui::SetNextItemWidth(160);
        ImGui::SliderInt(tr("Keys around"), &tool_.radius, 1, 8);
    }
    if (ImGui::Button(tr("Smooth the loop range"))) {
        smoothKeys(clip_, tracks, tool_.strength, tool_.radius, loopStart_, rangeEnd);
        changed("Smooth");
    }

    ImGui::SeparatorText(tr("Loop"));
    {
        UndoService::Ignore ignore;
        ImGui::SetNextItemWidth(160);
        ImGui::SliderInt(tr("Frames to spread over"), &tool_.loopFrames, 1, 30);
    }
    if (ImGui::Button(tr("Fix the loop"))) {
        fixLoop(clip_, tool_.loopFrames);
        changed("Fix Loop");
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The end meets the start (value and speed); the difference is spread over the last frames."));

    ImGui::SeparatorText(tr("Time"));
    ImGui::TextDisabled("%s", trf("Loop range: {:.2f} - {:.2f} s", loopStart_, rangeEnd).c_str());
    if (ImGui::Button(tr("Trim to the loop range"))) {
        trimClip(clip_, loopStart_, rangeEnd);
        loopStart_ = 0.0f;
        loopEnd_ = -1.0f;
        time_ = std::min(time_, clip_.length);
        changed("Trim");
    }
    {
        UndoService::Ignore ignore;
        ImGui::SetNextItemWidth(120);
        ImGui::DragFloat("##factor", &tool_.factor, 0.01f, 0.1f, 10.0f, "x%.2f");
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("Retime the loop range"))) {
        retimeRange(clip_, loopStart_, rangeEnd, tool_.factor);
        loopEnd_ = -1.0f;
        changed("Retime");
    }

    ImGui::SeparatorText(tr("Foot contacts"));
    const Skeleton* skeleton = preview_.skeleton();
    ImGui::BeginDisabled(!skeleton);
    {
        UndoService::Ignore ignore;
        ImGui::SetNextItemWidth(160);
        ImGui::DragFloat(tr("Height (cm)"), &tool_.footHeightCm, 0.1f, 0.0f, 30.0f, "%.1f");
        ImGui::SetNextItemWidth(160);
        ImGui::DragFloat(tr("Speed (m/s)"), &tool_.footSpeed, 0.01f, 0.0f, 5.0f, "%.2f");
        char name[32];
        std::strncpy(name, tool_.stepEvent.c_str(), sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        ImGui::SetNextItemWidth(160);
        if (ImGui::InputTextWithHint(tr("Event"), tr("(markers only)"), name, sizeof(name))) tool_.stepEvent = name;
    }
    if (ImGui::Button(tr("Find foot contacts")) && skeleton) {
        AnimationClip compiled;
        std::string error;
        if (compileLayered(clip_, projectBaseResolver(), compiled, &error)) {
            FootSettings fs_;
            fs_.heightTolerance = tool_.footHeightCm * 0.01f;
            fs_.speedThreshold = tool_.footSpeed;
            fs_.eventName = tool_.stepEvent;
            const FootResult r = detectFootContacts(clip_, compiled, *skeleton, fs_);
            tool_.footReport = trf("{}: {}, {}: {}", r.leftBone.empty() ? std::string("?") : r.leftBone, r.left, r.rightBone.empty() ? std::string("?") : r.rightBone, r.right);
            changed("Foot Contacts");
        } else {
            tool_.footReport = error;
        }
    }
    ImGui::EndDisabled();
    if (!skeleton) ImGui::TextDisabled("%s", tr("Select an entity with a skinned model."));
    if (!tool_.footReport.empty()) ImGui::TextDisabled("%s", tool_.footReport.c_str());

    ImGui::SeparatorText(tr("Clip of its own"));
    if (ImGui::Button(tr("Save as new clip"))) {
        saveBaked();
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Everything this clip plays (a correction layer: its base and the corrections) baked into a new .clip, keys reduced."));
    ImGui::EndPopup();
}

void AnimationWindow::saveBaked() {
    AnimationClip compiled;
    std::string error;
    if (!compileLayered(clip_, projectBaseResolver(), compiled, &error)) {
        logError("animation: {}", error);
        return;
    }
    ClipSource baked = sourceFromClip(compiled);
    baked.name = clip_.name + " (baked)";
    ReduceSettings rs;
    rs.positionTolerance = tool_.positionCm * 0.01f;
    rs.angleTolerance = tool_.angle;
    rs.valueTolerance = tool_.value;
    const ReduceResult r = reduceKeys(baked, rs);
    const fs::path file = uniqueClipFile(path_.parent_path(), baked.name);
    baked.name = pathToUtf8(file.stem());
    if (!writeClipSource(file, baked, &error)) {
        logError("animation: {}", error);
        return;
    }
    logInfo("animation: {} ({} keys of {})", pathToUtf8(file.filename()), r.keysAfter, r.keysBefore);
    context_.refreshAssets();
    doc_.guard([this, file] { load(file); });
}

void AnimationWindow::drawTrackSettings(int index) {
    SourceTrack& t = clip_.tracks[static_cast<size_t>(index)];
    ImGui::SeparatorText(tr("Correction track"));
    ImGui::TextDisabled("%s", t.displayName().c_str());
    bool edited = false;
    int mode = t.mode == LayerMode::Additive ? 0 : 1;
    const char* modes[] = {tr("additive"), tr("override")};
    if (ImGui::Combo(tr("Mode"), &mode, modes, 2)) t.mode = mode == 0 ? LayerMode::Additive : LayerMode::Override, edited = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", tr("Additive: the keys are added to the imported clip (0 changes nothing). Override: the keys replace it, mixed by the weight."));
    edited |= ImGui::SliderFloat(tr("Weight"), &t.weight, 0.0f, 1.0f, "%.2f");
    edited |= ImGui::DragFloat(tr("From (s)"), &t.from, 0.01f, 0.0f, clip_.length, "%.2f");
    float to = t.to < 0.0f ? clip_.length : t.to;
    if (ImGui::DragFloat(tr("To (s)"), &to, 0.01f, 0.0f, clip_.length, "%.2f")) t.to = to >= clip_.length - 1e-4f ? -1.0f : to, edited = true;
    edited |= ImGui::DragFloat(tr("Blend (s)"), &t.blend, 0.01f, 0.0f, 5.0f, "%.2f");
    if (edited) {
        doc_.changed();
        preview_.setClip(clip_);
    }
}

// The base of a correction layer at a time: what the layer's bone tracks are relative to.
bool AnimationWindow::baseBone(const std::string& bone, float time, BoneTransform& out) const {
    if (!clip_.base.valid()) return false;
    const AnimationClip* base = projectBaseResolver()(clip_.base.model, clip_.base.clip);
    const Skeleton* s = preview_.skeleton();
    if (!base || !s) return false;
    const int b = s->find(bone);
    if (b < 0) return false;
    std::vector<BoneTransform> pose;
    sampleClip(*base, mapTracks(*base, *s), *s, time, base->loops(), pose);
    out = pose[static_cast<size_t>(b)];
    return true;
}

}  // namespace me::editor
