// Animation Studio: keys and curves on the timeline (selecting and moving key columns, ease presets,
// breakdowns, blocking), the curve editor, rotation modes and the pose library panel.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

#include "ClipCurves.h"
#include "StudioRigFiles.h"
#include "StudioWindow.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/AnimatorController.h"
#include "me/animation/ClipConversion.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/rendering/BlendShapes.h"

namespace me::editor {

using namespace me::anim;
namespace fs = std::filesystem;

namespace {

const char* presetLabel(EasePreset p) {
    switch (p) {
        case EasePreset::Smooth: return tr("Smooth");
        case EasePreset::Linear: return tr("Linear");
        case EasePreset::EaseIn: return tr("Ease in");
        case EasePreset::EaseOut: return tr("Ease out");
        case EasePreset::EaseInOut: return tr("Ease in and out");
        case EasePreset::Stepped: return tr("Stepped");
        case EasePreset::Overshoot: return tr("Overshoot");
        case EasePreset::Settle: return tr("Settle");
        case EasePreset::MatchPrevious: return tr("Match previous key");
        case EasePreset::MatchNext: return tr("Match next key");
    }
    return "";
}

bool sameRotation(Quat a, Quat b) { return std::fabs(std::fabs(dot(a, b)) - 1.0f) < 1e-7f; }

bool containsTime(const std::vector<float>& times, float t, float tolerance) {
    return std::any_of(times.begin(), times.end(), [&](float s) { return std::fabs(s - t) < tolerance; });
}

}  // namespace

// ============================================================================ what edits apply to

std::vector<int> StudioWindow::editTracks() const {
    std::vector<int> out;
    if (!hasClip_) return out;
    const std::vector<int> bones = selectedSet();
    for (size_t t = 0; t < clip_.tracks.size(); ++t) {
        const SourceTrack& track = clip_.tracks[t];
        if (track.locked || track.hidden) continue;
        bool take = bones.empty() && (selectedShape_.empty() || static_cast<int>(t) == shapeTrack(selectedShape_));
        for (int b : bones) take = take || track.bone == skeleton_.bones[static_cast<size_t>(b)].name;
        if (take) out.push_back(static_cast<int>(t));
    }
    return out;
}

std::vector<float> StudioWindow::editTimes() const { return selectedTimes_.empty() ? std::vector<float>{time_} : selectedTimes_; }

void StudioWindow::afterKeyEdit(const char* step) {
    unkeyed_.clear();
    changed(step);
    samplePose();
}

void StudioWindow::applyPreset(EasePreset preset) {
    if (!hasClip_) return;
    if (curvesView_ && !curveKeys_.empty()) {  // only the keys selected in the curve editor
        std::vector<ui::CurveKeyRef> keys = curveKeys_;
        // the last ones first: Settle adds keys after its own
        std::sort(keys.begin(), keys.end(), [](const ui::CurveKeyRef& a, const ui::CurveKeyRef& b) { return a.key > b.key; });
        for (const ui::CurveKeyRef& k : keys) {
            SourceTrack& track = clip_.tracks[static_cast<size_t>(k.track)];
            if (!track.locked) applyEase(track.curves[static_cast<size_t>(k.curve)], k.key, preset);
        }
        afterKeyEdit("Ease");
        return;
    }
    const float snap = 0.5f / std::max(clip_.sampleRate, 1.0f);
    const std::vector<float> times = editTimes();
    for (int t : editTracks())
        for (float time : times) applyEase(clip_.tracks[static_cast<size_t>(t)], time, preset, snap);
    afterKeyEdit("Ease");
}

void StudioWindow::insertBreakdownAtCursor() {
    if (!hasClip_) return;
    const int keyed = insertBreakdown(clip_, editTracks(), time_, breakdown_);
    if (keyed == 0) {
        status_ = tr("A breakdown needs keys before and after the cursor");
        return;
    }
    afterKeyEdit("Breakdown");
}

void StudioWindow::toSpline() {
    if (!hasClip_) return;
    setBlocking(clip_, false, editTracks());
    blocking_ = false;
    afterKeyEdit("Convert to spline");
}

void StudioWindow::drawEaseMenu() {
    for (int i = 0; i < kEasePresetCount; ++i) {
        const auto p = static_cast<EasePreset>(i);
        if (p == EasePreset::MatchPrevious) ImGui::Separator();
        if (ImGui::MenuItem(presetLabel(p))) applyPreset(p);
    }
}

// ============================================================================ key rows

void StudioWindow::drawKeyRows(ImDrawList* dl, ImVec2 origin, ImVec2 avail, float x0, float width, float length) {
    const float fps = std::max(clip_.sampleRate, 1.0f);
    const float rulerHeight = 20.0f, rowHeight = 18.0f;
    auto timeToX = [&](float time) { return axis_.x(time); };
    auto xToTime = [&](float x) { return std::clamp(static_cast<float>(axis_.time(x)), 0.0f, length); };
    const float tolerance = 0.5f / fps;

    // rows: every key, then each bone of the selection (a row's tracks)
    struct Row {
        std::string name;
        std::vector<int> tracks;
    };
    std::vector<Row> rows;
    {
        Row all{tr("All keys"), {}};
        for (size_t t = 0; t < clip_.tracks.size(); ++t)
            if (!clip_.tracks[t].hidden) all.tracks.push_back(static_cast<int>(t));
        rows.push_back(std::move(all));
        for (int b : selectedSet()) {
            Row row{skeleton_.bones[static_cast<size_t>(b)].name, {}};
            for (size_t t = 0; t < clip_.tracks.size(); ++t)
                if (clip_.tracks[t].bone == row.name) row.tracks.push_back(static_cast<int>(t));
            rows.push_back(std::move(row));
        }
        if (const int t = shapeTrack(selectedShape_); t >= 0 && selectedSet().empty()) rows.push_back({selectedShape_, {t}});
    }
    const ImGuiIO& io = ImGui::GetIO();
    // a click makes the timeline's own item under the keys active first: it is still a click on the keys
    const bool hoveredArea = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                             io.MousePos.y > origin.y + rulerHeight && io.MousePos.y < origin.y + avail.y;
    const bool overKeys = hoveredArea && io.MousePos.x >= x0 - 6 && io.MousePos.x <= x0 + width + 6;  // keys scrolled out of the lanes are not there
    bool clickedKey = false;
    float y = origin.y + rulerHeight + 2;
    for (size_t r = 0; r < rows.size() && y + rowHeight < origin.y + avail.y; ++r) {
        dl->AddRectFilled(ImVec2(origin.x, y), ImVec2(x0 + width, y + rowHeight), ui::color(r % 2 ? ui::Role::LaneAlt : ui::Role::Lane));
        dl->AddText(ImVec2(origin.x + 4, y + 1), ui::color(r == 0 ? ui::Role::TextDim : ui::Role::Text), rows[r].name.c_str());
        std::vector<float> keys;
        for (int t : rows[r].tracks) {
            const std::vector<float> times = keyTimes(clip_.tracks[static_cast<size_t>(t)], tolerance * 0.5f);
            keys.insert(keys.end(), times.begin(), times.end());
        }
        std::sort(keys.begin(), keys.end());
        keys.erase(std::unique(keys.begin(), keys.end(), [&](float a, float b) { return std::fabs(a - b) < tolerance * 0.5f; }), keys.end());
        const float cy = y + rowHeight * 0.5f, s = 4.5f;
        dl->PushClipRect(ImVec2(x0 - 6, y), ImVec2(x0 + width + 6, y + rowHeight), true);
        for (float k : keys) {
            const bool sel = containsTime(selectedTimes_, k, tolerance);
            const float shown = sel && keyDragging_ ? k + keyDragOffset_ : k;
            const float x = timeToX(shown);
            const bool atCursor = std::fabs(k - time_) < tolerance;
            const ImU32 fill = sel ? ui::color(ui::Role::Accent) : atCursor ? ui::color(ui::Role::Highlight) : ui::color(ui::Role::Handle);
            const float reach = sel ? s + 2 : s;
            dl->AddQuadFilled(ImVec2(x, cy - reach), ImVec2(x + reach, cy), ImVec2(x, cy + reach), ImVec2(x - reach, cy), fill);
            // click: select the column (Shift adds), then a drag moves the selected columns of this row's tracks
            if (overKeys && !keyDragging_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && std::fabs(io.MousePos.x - x) <= s + 2 &&
                std::fabs(io.MousePos.y - cy) <= s + 2) {
                clickedKey = true;
                if (io.KeyShift) {
                    if (sel)
                        selectedTimes_.erase(std::remove_if(selectedTimes_.begin(), selectedTimes_.end(), [&](float t) { return std::fabs(t - k) < tolerance; }),
                                             selectedTimes_.end());
                    else
                        selectedTimes_.push_back(k);
                } else if (!sel) {
                    selectedTimes_ = {k};
                }
                keyDragging_ = true;
                keyDragStart_ = xToTime(io.MousePos.x);
                keyDragOffset_ = 0.0f;
                keyDragTracks_ = rows[r].tracks;
            }
            if (overKeys && std::fabs(io.MousePos.x - x) <= s + 2 && std::fabs(io.MousePos.y - cy) <= s + 2 &&
                ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                if (!sel) selectedTimes_ = {k};
                ImGui::OpenPopup("##keyMenu");
            }
        }
        dl->PopClipRect();
        y += rowHeight;
    }
    // dragging key columns: snapped to frames, applied on release
    if (keyDragging_) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            keyDragOffset_ = std::round((xToTime(io.MousePos.x) - keyDragStart_) * fps) / fps;
            if (std::fabs(keyDragOffset_) > 1e-5f) ImGui::SetTooltip("%+d %s", static_cast<int>(std::lround(keyDragOffset_ * fps)), tr("frames"));
        } else {
            keyDragging_ = false;
            if (std::fabs(keyDragOffset_) > 1e-5f && !selectedTimes_.empty()) {
                // later columns first when moving right (and earlier first when moving left): no column lands on one still to move
                std::vector<float> times = selectedTimes_;
                std::sort(times.begin(), times.end());
                if (keyDragOffset_ > 0) std::reverse(times.begin(), times.end());
                for (float t : times) moveKeys(clip_, keyDragTracks_, t - tolerance, t + tolerance, keyDragOffset_);
                for (float& t : selectedTimes_) t = std::max(0.0f, t + keyDragOffset_);
                afterKeyEdit("Move keys");
            }
            keyDragOffset_ = 0.0f;
        }
    }
    // a click on empty lane space clears the selection (the ruler scrubs)
    if (hoveredArea && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !clickedKey && io.MousePos.x >= x0) selectedTimes_.clear();
    if (ImGui::BeginPopup("##keyMenu")) {
        drawEaseMenu();
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Delete keys"))) {
            const float tol = tolerance;
            for (int t : editTracks())
                for (Curve& c : clip_.tracks[static_cast<size_t>(t)].curves) {
                    c.keys.erase(std::remove_if(c.keys.begin(), c.keys.end(), [&](const CurveKey& k) { return containsTime(selectedTimes_, k.time, tol); }),
                                 c.keys.end());
                    c.updateTangents();
                }
            selectedTimes_.clear();
            afterKeyEdit("Delete keys");
        }
        ImGui::EndPopup();
    }
}

// ============================================================================ blend shapes

int StudioWindow::shapeTrack(const std::string& shape) const {
    return hasClip_ && !shape.empty() ? clip_.findField(0, kBlendShapesName, shape) : -1;
}

void StudioWindow::drawShapesPanel() {
    const std::shared_ptr<const BlendShapeSet> shapes = blendShapesOf(model_);
    if (!shapes) return;
    if (selectedBone_ >= 0 || selectedSet_ >= 0) selectedShape_.clear();
    const int count = static_cast<int>(shapes->names.size());
    if (!ui::sectionHeader(tr("Blend shapes"), ui::Icon::Animation, std::to_string(count).c_str(), selectedBone_ < 0, 0, false).open) return;
    const bool editable = hasClip_ && !clip_.base.valid() && !playing_ && !sequenceView_;
    if (!editable) ui::hint(tr("Open a clip and stop playing to key blend shapes."));
    if (count > 12) {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##shapeFilter", tr("Search shapes"), shapeFilter_, sizeof(shapeFilter_));
    }
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string filter = count > 12 ? lower(shapeFilter_) : std::string();
    const float frame = 1.0f / std::max(clip_.sampleRate, 1.0f);
    int select = -1;
    if (ui::beginProperties("##shapes")) {
        for (int i = 0; i < count; ++i) {
            const std::string& name = shapes->names[static_cast<size_t>(i)];
            if (!filter.empty() && lower(name).find(filter) == std::string::npos) continue;
            int track = shapeTrack(name);
            const float still = shapes->defaults[static_cast<size_t>(i)];
            const bool keyed = track >= 0 && !clip_.tracks[static_cast<size_t>(track)].curves[0].empty();
            float weight = keyed ? clip_.tracks[static_cast<size_t>(track)].curves[0].evaluate(time_) : still;
            ImGui::PushID(i);
            ui::propertyRow((keyed ? "\xE2\x97\x86 " + name : name).c_str(), tr("0: the plain model, 1: the whole shape. A change is a key at the cursor; the timeline shows its keys and curve."));
            ImGui::BeginDisabled(!editable || (track >= 0 && clip_.tracks[static_cast<size_t>(track)].locked));
            const bool edited = ImGui::SliderFloat("##weight", &weight, std::min(0.0f, weight), std::max(1.0f, weight), "%.2f");
            ImGui::EndDisabled();
            if (ImGui::IsItemActivated()) select = i;
            if (edited) {
                if (track < 0) {
                    SourceTrack t;
                    t.component = kBlendShapesName;
                    t.field = name;
                    t.type = PropertyType::Float;
                    t.curves.resize(t.curveCount());
                    if (time_ > frame * 0.5f) t.curves[0].setKey(0.0f, still);  // still until now
                    clip_.tracks.push_back(std::move(t));
                    track = static_cast<int>(clip_.tracks.size()) - 1;
                }
                clip_.tracks[static_cast<size_t>(track)].curves[0].setKey(time_, weight, frame * 0.25f);
                clip_.tracks[static_cast<size_t>(track)].curves[0].updateTangents();
                recompile();
                shapeDrag_ = true;
            }
            ImGui::PopID();
        }
        ui::endProperties();
    }
    if (select >= 0) {
        selectedShape_ = shapes->names[static_cast<size_t>(select)];
        selectedBone_ = selectedSet_ = -1;
    }
    if (shapeDrag_ && !ImGui::IsAnyItemActive()) {
        shapeDrag_ = false;
        changed("Key blend shape");
    }
}

// ============================================================================ curve editor

void StudioWindow::fitTimeline() { wholeClip_ = wholeCurves_ = true; }

void StudioWindow::deleteCurveKeys() {
    if (deleteClipKeys(clip_, curveKeys_)) afterKeyEdit("Delete keys");
}

void StudioWindow::drawCurveEditor(ImVec2 min, ImVec2 max, float x0) {
    const float fps = std::max(clip_.sampleRate, 1.0f);
    // the curves of the selected bone: rotation (Euler), position, scale
    std::vector<ui::CurveView::Curve> shown;
    std::vector<std::string> names;
    const char* axes[3] = {"X", "Y", "Z"};
    bool quaternion = false;
    if (selectedBone_ >= 0) {
        const std::string& name = skeleton_.bones[static_cast<size_t>(selectedBone_)].name;
        for (size_t t = 0; t < clip_.tracks.size(); ++t) {
            const SourceTrack& track = clip_.tracks[t];
            if (track.bone != name || track.hidden) continue;
            const bool rotation = track.channel == BoneChannel::Rotation;
            if (rotation && track.rotation == RotationMode::Quaternion) {
                quaternion = true;
                continue;
            }
            for (int c = 0; c < 3 && c < static_cast<int>(track.curves.size()); ++c) {
                if (track.curves[static_cast<size_t>(c)].empty()) continue;
                shown.push_back(clipCurve(track, static_cast<int>(t), c, blocking_));  // as the clip plays: held keys in the blocking view
                shown.back().color = clipCurveColor(c, rotation ? 1.0f : 0.6f);
                names.push_back(std::string(rotation ? tr("rotation") : track.channel == BoneChannel::Position ? tr("position") : tr("scale")) + " " + axes[c]);
            }
        }
    }
    if (const int t = selectedBone_ < 0 ? shapeTrack(selectedShape_) : -1; t >= 0) {
        const SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
        if (!track.hidden && !track.curves[0].empty()) {
            shown.push_back(clipCurve(track, t, 0, blocking_));
            names.push_back(selectedShape_);
        }
    }
    if (curvesBone_ != selectedBone_ || curvesShape_ != selectedShape_) {
        curvesBone_ = selectedBone_;
        curvesShape_ = selectedShape_;
        curveKeys_.clear();
        wholeCurves_ = true;
    }
    pruneClipKeys(clip_, curveKeys_);
    std::erase_if(curveKeys_, [&](const ui::CurveKeyRef& k) {  // hidden by now, or another rotation mode
        return std::none_of(shown.begin(), shown.end(), [&](const ui::CurveView::Curve& c) { return c.track == k.track && c.curve == k.curve; });
    });
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (shown.empty()) {
        curvesActive_ = false;
        dl->AddRectFilled(ImVec2(x0 - 6, min.y), ImVec2(max.x + 6, max.y), ui::color(ui::Role::Canvas));
        const char* text = selectedBone_ < 0 ? selectedShape_.empty() ? tr("Select a bone or a blend shape to see its curves.") : tr("This blend shape has no keys yet.")
                           : quaternion       ? tr("Quaternion rotation: switch the bone to Euler in the inspector to edit its curves.")
                                              : tr("This bone has no keys yet.");
        dl->AddText(ImVec2(x0 + 8, min.y + 6), ui::color(ui::Role::TextDim), text);
        return;
    }
    float ly = min.y + 4;
    for (size_t i = 0; i < shown.size(); ++i, ly += ImGui::GetTextLineHeight()) dl->AddText(ImVec2(min.x + 4, ly), shown[i].color, names[i].c_str());

    ui::CurveView::Edit edit = clipCurveEdit(clip_, [fps](float time) { return std::round(time * fps) / fps; });
    edit.move = [this, move = std::move(edit.move)](const ui::CurveKeyRef& k, float time, float value) {
        // Ctrl: whole degrees, or tenths of a blend shape
        const float step = clip_.tracks[static_cast<size_t>(k.track)].isBone() ? 1.0f : 0.1f;
        move(k, time, ImGui::GetIO().KeyCtrl ? std::round(value / step) * step : value);
    };
    if (wholeCurves_ && !curvesActive_) curves_.fit();
    curves_.high = clip_.length;  // keys stay in the clip; those that are after its end already may stay there
    for (const ui::CurveView::Curve& c : shown) curves_.high = std::max(curves_.high, c.key(c.keyCount - 1).x);
    const ui::CurveView::Result r = curves_.draw("##curveCanvas", axis_, clip_.length, shown, curveKeys_, edit,
                                                    ImVec2(x0 - 6, min.y), ImVec2(max.x + 12 - x0, max.y - min.y));  // room for keys at the ends
    curvesActive_ = ImGui::IsItemActive();
    const ImGuiIO& io = ImGui::GetIO();
    const bool zoomed = (io.MouseWheel != 0.0f && !io.KeyCtrl && !io.KeyShift) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0);
    if (zoomed && ImGui::IsItemHovered()) wholeCurves_ = false;
    if (r.moved || r.turned) {
        unkeyed_.clear();
        recompile();
        samplePose();
    }
    if (r.finished) {
        const std::vector<ui::CurveKeyRef> keys = curveKeys_;  // the same keys, elsewhere
        afterKeyEdit("Edit curve");
        curveKeys_ = keys;
    }
    if (const ui::CurveKeyRef key = curves_.hovered(); ImGui::IsItemClicked(ImGuiMouseButton_Right) && key.key >= 0 &&
                                                       std::find(curveKeys_.begin(), curveKeys_.end(), key) == curveKeys_.end())
        curveKeys_ = {key};  // the menu is about the key it is opened on
    if (ImGui::BeginPopupContextItem("##curveMenu")) {
        ImGui::BeginDisabled(curveKeys_.empty());
        if (ImGui::BeginMenu(tr("Ease"))) {
            drawEaseMenu();
            ImGui::EndMenu();
        }
        ImGui::EndDisabled();
        if (const char* step = clipCurveMenu(clip_, curveKeys_)) {
            const std::vector<ui::CurveKeyRef> keys = curveKeys_;
            afterKeyEdit(step);
            curveKeys_ = keys;
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Fit the view"), "F")) fitTimeline();
        if (ImGui::MenuItem(tr("Normalize"), nullptr, curves_.normalized)) curves_.normalized = !curves_.normalized, wholeCurves_ = true;
        if (ImGui::MenuItem(tr("Delete keys"), "Del", false, !curveKeys_.empty())) deleteCurveKeys();
        ImGui::EndPopup();
    }
}

// ============================================================================ inspector: rotation mode

void StudioWindow::drawRotationMode(int bone) {
    if (!hasClip_ || bone < 0) return;
    const int t = clip_.findBone(skeleton_.bones[static_cast<size_t>(bone)].name, BoneChannel::Rotation);
    if (t < 0) return;
    SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
    int mode = track.rotation == RotationMode::Euler ? 0 : 1;
    const char* modes[2] = {tr("Euler curves"), tr("Quaternion (slerp)")};
    ImGui::SetNextItemWidth(-1);
    if (ImGui::Combo("##rotationMode", &mode, modes, 2) && !track.locked) {
        setRotationMode(track, mode == 0 ? RotationMode::Euler : RotationMode::Quaternion);
        afterKeyEdit("Rotation interpolation");
    }
    ImGui::SetItemTooltip("%s", tr("Euler: three editable curves. Quaternion: the shortest turn between keys, no gimbal flips."));
    if (track.rotation == RotationMode::Euler && ui::smallButton(tr("Euler filter"), tr("Remove 360 degree jumps between keys"))) {
        const int fixed = eulerFilter(track);
        if (fixed > 0) afterKeyEdit("Euler filter");
        status_ = fixed > 0 ? std::string(tr("Euler filter: keys fixed: ")) + std::to_string(fixed) : std::string(tr("Euler filter: nothing to fix"));
    }
}

// ============================================================================ pose library

void StudioWindow::applyPoseEdit(const std::vector<BoneTransform>& pose) {
    if (pose.size() != pose_.size()) return;
    std::vector<int> changed;
    for (size_t b = 0; b < pose.size(); ++b)
        if (!sameRotation(pose[b].rotation, pose_[b].rotation) || lengthSq(pose[b].translation - pose_[b].translation) > 1e-10f)
            changed.push_back(static_cast<int>(b));
    pose_ = pose;
    poseEdited(changed);
    if (autoKey_) samplePose();
}

void StudioWindow::drawPoseLibrary() {
    AssetDatabase& assets = context_.assets();
    // the library file
    const std::string name = poseLibraryPath_.empty() ? std::string(tr("(choose a pose library)")) : pathToUtf8(poseLibraryPath_.stem());
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##poselib", name.c_str())) {
        for (const AssetInfo* info : assets.list(AssetType::Animation))
            if (info->path.extension() == ".poselib" && ImGui::Selectable(info->relative.c_str(), info->path == poseLibraryPath_)) {
                std::string error;
                PoseLibrary lib;
                if (readPoseLibrary(info->path, lib, &error)) poseLibraryPath_ = info->path, poseLibrary_ = std::move(lib);
                else status_ = error;
            }
        ImGui::Separator();
        if (ImGui::Selectable(tr("New pose library"))) {
            const AssetInfo* model = model_ ? assets.find(model_) : nullptr;
            const fs::path folder = model ? model->path.parent_path() : assets.root() / "Assets";
            const fs::path file = uniqueFile(folder, model ? pathToUtf8(model->path.stem()) + " Poses" : std::string("Poses"), ".poselib");
            PoseLibrary lib;
            lib.skeleton = model_;
            std::string error;
            if (writePoseLibrary(file, lib, &error)) {
                assets.ensure(file);
                poseLibraryPath_ = file;
                poseLibrary_ = std::move(lib);
            } else {
                status_ = error;
            }
        }
        ImGui::EndCombo();
    }
    if (ui::smallButton(tr("Mirror pose"), tr("Swap left and right of the whole pose")) && canPose() && !mirror_.empty()) {
        std::vector<BoneTransform> mirrored;
        mirrorPose(skeleton_, mirror_, pose_, mirrored);
        applyPoseEdit(mirrored);
    }
    if (poseLibraryPath_.empty()) return;
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##poseWeight", &poseWeight_, 0.0f, 1.0f, tr("weight %.2f"));
    ImGui::SetItemTooltip("%s", tr("How far a pose moves the bones when applied"));
    // capture
    char buffer[96];
    std::snprintf(buffer, sizeof buffer, "%s", newPoseName_.c_str());
    ImGui::SetNextItemWidth(-70);
    if (ImGui::InputTextWithHint("##poseName", tr("pose name"), buffer, sizeof buffer)) newPoseName_ = buffer;
    ImGui::SameLine();
    if (ui::smallButton(tr("Capture"), tr("Save the selected bones (none selected: the whole pose) as a pose")) && canPose()) {
        const std::string poseName = newPoseName_.empty() ? std::string("Pose ") + std::to_string(poseLibrary_.poses.size() + 1) : newPoseName_;
        LibraryPose pose = capturePose(poseName, skeleton_, pose_, selectedSet());
        auto same = std::find_if(poseLibrary_.poses.begin(), poseLibrary_.poses.end(), [&](const LibraryPose& p) { return p.name == poseName; });
        if (same != poseLibrary_.poses.end()) *same = std::move(pose);
        else poseLibrary_.poses.push_back(std::move(pose));
        std::string error;
        if (!writePoseLibrary(poseLibraryPath_, poseLibrary_, &error)) status_ = error;
        newPoseName_.clear();
    }
    // the poses
    int remove = -1;
    for (size_t i = 0; i < poseLibrary_.poses.size(); ++i) {
        const LibraryPose& pose = poseLibrary_.poses[i];
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::Selectable(pose.name.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) && canPose()) {
            std::vector<BoneTransform> blended = pose_;
            blendPose(skeleton_, pose, poseWeight_, blended);
            applyPoseEdit(blended);
        }
        ImGui::SetItemTooltip("%s (%d %s)", tr("Click to apply"), static_cast<int>(pose.bones.size()), tr("bones"));
        if (ImGui::BeginPopupContextItem("##poseMenu")) {
            if (ImGui::MenuItem(tr("Apply mirrored")) && canPose() && !mirror_.empty()) {
                std::vector<BoneTransform> mirrored, blended;
                mirrorPose(skeleton_, mirror_, pose_, mirrored);
                blendPose(skeleton_, pose, poseWeight_, mirrored);
                mirrorPose(skeleton_, mirror_, mirrored, blended);
                applyPoseEdit(blended);
            }
            if (ImGui::MenuItem(tr("Delete pose"))) remove = static_cast<int>(i);
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (remove >= 0) {
        poseLibrary_.poses.erase(poseLibrary_.poses.begin() + remove);
        std::string error;
        if (!writePoseLibrary(poseLibraryPath_, poseLibrary_, &error)) status_ = error;
    }
    if (poseLibrary_.poses.empty()) ImGui::TextDisabled("%s", tr("No poses yet: pose the model and Capture."));
}

// ============================================================================ clip panel: source and region

void StudioWindow::replaceFromTake() {
    if (!hasClip_ || !clip_.source.valid()) return;
    AssetDatabase& assets = context_.assets();
    AnimationClipSet takes;
    std::string error;
    if (!readClips(assets.importedPath(clip_.source.model, ".source.anim"), takes, ClipLoad::All, &error)) {
        status_ = std::string(tr("The model's takes as imported are missing: reimport the model")) + " (" + error + ")";
        return;
    }
    const AnimationClip* take = takes.find(clip_.source.take);
    if (!take) {
        status_ = std::string(tr("The model has no such take any more: ")) + clip_.source.take;
        return;
    }
    ClipSource fresh = convertTake(*take, clip_.source.model);
    fresh.region = clip_.region.locked ? clip_.region : ClipRegion{};
    clip_ = std::move(fresh);
    selectedTimes_.clear();
    curveKeys_.clear();
    afterKeyEdit("Replace with the imported take");
}

void StudioWindow::drawClipPanel() {
    if (!hasClip_) return;
    if (!ui::sectionHeader(tr("Clip"), ui::Icon::Animation, clip_.name.c_str(), true, 0, false).open) return;
    AssetDatabase& assets = context_.assets();
    if (clip_.source.valid()) {
        ImGui::TextDisabled("%s %s / %s", tr("Converted from"), assets.displayName(clip_.source.model).c_str(), clip_.source.take.c_str());
        const bool edited = clipEdited(clip_);
        ImGui::TextDisabled("%s", edited ? tr("Edited: a new import of the model keeps your keys.") : tr("Not edited: a new import of the model updates it."));
        if (clip_.source.pendingTakeHash) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color(ui::Role::Warn)), "%s", tr("The model was imported again with a changed take."));
            if (ui::smallButton(tr("Replace"), tr("Make the clip again from the new take (your edits are lost; undo brings them back)"))) replaceFromTake();
            ImGui::SameLine();
            if (ui::smallButton(tr("Keep mine"), tr("Keep your keys and stop asking for this version of the take"))) {
                clip_.source.takeHash = clip_.source.pendingTakeHash;
                clip_.source.pendingTakeHash = 0;
                changed("Keep my edits");
            }
        } else if (edited && ui::smallButton(tr("Revert to the import"), tr("Make the clip again from the model's take (undo brings your edits back)"))) {
            replaceFromTake();
        }
    }
    // the region: the part of the body the clip is about
    ClipRegion& region = clip_.region;
    size_t presetCount = 0;
    const char* const* presets = boneMaskPresets(presetCount);
    std::string current = region.locked ? (region.preset.empty() ? std::string(tr("Bones (locked)")) : region.preset) : std::string(tr("Automatic"));
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##region", current.c_str())) {
        if (ImGui::Selectable(tr("Automatic"), !region.locked)) {
            region.locked = false;
            updateRegion(clip_, &skeleton_);
            changed("Clip region");
        }
        if (ImGui::Selectable(tr("Whole body"), region.locked && region.empty())) {
            region = ClipRegion{};
            region.locked = true;
            changed("Clip region");
        }
        for (size_t i = 0; i < presetCount; ++i)
            if (presets[i][0] && ImGui::Selectable(presets[i], region.locked && region.preset == presets[i])) {
                region = ClipRegion{};
                region.preset = presets[i];
                region.locked = true;
                changed("Clip region");
            }
        if (ImGui::Selectable(tr("Selected bones"), false) && !selectedSet().empty()) {
            region = ClipRegion{};
            for (int b : selectedSet()) region.bones.push_back(skeleton_.bones[static_cast<size_t>(b)].name);
            region.locked = true;
            changed("Clip region");
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s", tr("Region: the bones the clip drives when it plays on a layer without a mask (Automatic: the bones that have keys)"));
    ClipRegion shown = region;
    if (!region.locked && !skeleton_.bones.empty()) {  // as it will be saved
        ClipSource preview;
        preview.tracks = clip_.tracks;
        updateRegion(preview, &skeleton_);
        shown = preview.region;
    }
    if (shown.empty()) ImGui::TextDisabled("%s", tr("Whole body"));
    else {
        std::string list = shown.preset;
        for (const std::string& b : shown.bones) list += (list.empty() ? "" : ", ") + b;
        ImGui::TextWrapped("%s", list.c_str());
    }
    drawRootMotionPanel();
}

}  // namespace me::editor
