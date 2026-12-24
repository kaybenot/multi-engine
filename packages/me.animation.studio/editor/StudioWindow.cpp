#include "StudioWindow.h"
#include "me/animation/ClipConstraints.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "StudioRigFiles.h"
#include "me/animation/AnimationSystem.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/PoseTools.h"
#include "me/animation/Retarget.h"
#include "me/assets/Scene.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/editor/Platform.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {
using namespace me::anim;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
bool sameRotation(Quat a, Quat b) { return std::fabs(std::fabs(dot(a, b)) - 1.0f) < 1e-6f; }
bool sameVector(Vec3 a, Vec3 b) { return lengthSq(a - b) < 1e-10f; }
fs::path metaOf(const fs::path& file) { return fs::path(file).concat(".meta"); }
}  // namespace

StudioWindow::StudioWindow(EditorContext& context) : context_(context) { bindDocument(); }

StudioWindow::~StudioWindow() { preview_.shutdown(); }

// ============================================================================ the document

void StudioWindow::bindDocument() {
    doc_.bind({
        .snapshot = [this] { return snapshot(); },
        .restore = [this](const json& j) { restore(j); },
        .save = [this](std::string* error) { return saveFiles(error); },
    });
    doc_.recoverable("AnimationStudio", [this] { return hasClip_ ? clipPath_ : hasRig_ ? rigPath_ : fs::path(); },
                     [this](const fs::path& file, const json& state) {  // the model, rig and clip that were open together
                         context_.windowOpen("AnimationStudio") = true;
                         AssetDatabase& assets = context_.assets();
                         if (const AssetInfo* model = assets.find(state.value("model", uint64_t{0}))) showModel(model->id);
                         if (const AssetInfo* rig = assets.find(state.value("rigFile", uint64_t{0}))) openRig(rig->path);
                         if (file.extension() == ".clip") openClip(file);
                     });
}

json StudioWindow::snapshot() const {
    return json{{"clip", hasClip_ ? clip_.toJson() : json()}, {"rig", hasRig_ ? rig_.toJson() : json()}, {"model", model_}, {"rigFile", hasRig_ ? rigId_ : 0}};
}

void StudioWindow::restore(const json& state) {
    if (hasClip_ && state.contains("clip") && state["clip"].is_object()) ClipSource::fromJson(state["clip"], clip_);
    if (hasRig_ && state.contains("rig") && state["rig"].is_object()) Rig::fromJson(state["rig"], rig_);
    curveKeys_.clear();  // their places may be others now
    applyRigToSkeleton();
    unkeyed_.clear();
    recompile();
    samplePose();
}

bool StudioWindow::saveFiles(std::string* error) {
    if (hasClip_ && hasRig_ && !clip_.ik.empty() && !skeleton_.bones.empty()) {  // IK channels become rotation keys of their chains
        bakeIkChannels(clip_, skeleton_, rig_, limits_);
        recompile();
    }
    if (hasClip_ && !skeleton_.bones.empty()) updateRegion(clip_, &skeleton_);  // the region follows the keyed bones unless locked
    if (hasClip_ && !writeClipSource(clipPath_, clip_, error)) return false;
    if (hasRig_) {
        if (!writeRig(rigPath_, rig_, error)) return false;
        const int models = rebakeModelsUsing(context_.assets(), rigId_);
        if (models > 0) logInfo("Animation Studio: the rig's joint limits and hit capsules are in {} model skeleton(s)", models);
    }
    rememberFiles();
    context_.refreshAssets();  // compiles the clip: previews and playing worlds pick it up
    return true;
}

void StudioWindow::changed(const char* step) {
    curveKeys_.clear();  // keys may have come or gone before them
    doc_.changed(step);
    recompile();
}

// ============================================================================ model, rig, clip

void StudioWindow::showModel(uint64_t model) {
    if (model == model_ && imported_) return;
    doc_.guard([this, model] {
        model_ = model;
        imported_ = AnimationAssets::instance().skeleton(model);
        selectedBone_ = -1;
        selectedSet_ = -1;
        pins_.clear();
        unkeyed_.clear();
        framed_ = false;
        hasRig_ = false;
        rigPath_.clear();
        rigId_ = 0;
        loadModelRig();
        applyRigToSkeleton();
        recompile();
        samplePose();
        doc_.opened();
        rememberFiles();
    });
}

void StudioWindow::loadModelRig() {
    const AssetInfo* info = context_.assets().find(model_);
    if (!info) return;
    const uint64_t id = modelRig(*info);
    const AssetInfo* rigInfo = id ? context_.assets().find(id) : nullptr;
    if (!rigInfo) return;
    std::string error;
    if (!readRig(rigInfo->path, rig_, &error)) {
        status_ = error;
        return;
    }
    hasRig_ = true;
    rigPath_ = rigInfo->path;
    rigId_ = id;
}

void StudioWindow::openRig(const fs::path& file) {
    doc_.guard([this, file] {
        Rig rig;
        std::string error;
        if (!readRig(file, rig, &error)) {
            status_ = error;
            return;
        }
        if (rig.skeleton && rig.skeleton != model_ && AnimationAssets::instance().skeleton(rig.skeleton)) {
            model_ = rig.skeleton;
            imported_ = AnimationAssets::instance().skeleton(model_);
            selectedBone_ = -1;
            pins_.clear();
            framed_ = false;
        }
        rig_ = std::move(rig);
        hasRig_ = true;
        rigPath_ = file;
        rigId_ = context_.assets().ensure(file);
        applyRigToSkeleton();
        recompile();
        samplePose();
        doc_.opened();
        rememberFiles();
    });
}

void StudioWindow::openClip(const fs::path& file) {
    doc_.guard([this, file] {
        ClipSource clip;
        std::string error;
        if (!readClipSource(file, clip, &error)) {
            status_ = error;
            return;
        }
        clip_ = std::move(clip);
        hasClip_ = true;
        clipPath_ = file;
        time_ = 0.0f;
        curveKeys_.clear();
        fitTimeline();
        unkeyed_.clear();
        recompile();
        samplePose();
        doc_.opened();
        rememberFiles();
    });
}

void StudioWindow::rememberFiles() {
    std::error_code ec;
    if (hasClip_) clipTime_ = fs::last_write_time(clipPath_, ec);
    if (hasRig_) rigTime_ = fs::last_write_time(rigPath_, ec);
}

void StudioWindow::reloadChanged() {
    if (doc_.dirty() || !unkeyed_.empty()) return;
    std::error_code clipError, rigError;
    const auto clipTime = hasClip_ ? fs::last_write_time(clipPath_, clipError) : clipTime_;
    const auto rigTime = hasRig_ ? fs::last_write_time(rigPath_, rigError) : rigTime_;
    const bool readClip = hasClip_ && !clipError && clipTime != clipTime_, readRigFile = hasRig_ && !rigError && rigTime != rigTime_;
    if (!readClip && !readRigFile) return;
    ClipSource clip;
    Rig rig;
    if (readClip && !readClipSource(clipPath_, clip)) return;  // being written: the next look reads it
    if (readRigFile && !readRig(rigPath_, rig)) return;
    if (readClip) {
        clip_ = std::move(clip);
        clipTime_ = clipTime;
        time_ = std::min(time_, std::max(clip_.length, 0.0f));
        curveKeys_.clear();
        sequenceDirty_ = true;
    }
    if (readRigFile) {
        rig_ = std::move(rig);
        rigTime_ = rigTime;
        applyRigToSkeleton();
    }
    recompile();
    samplePose();
    doc_.opened();
}

void StudioWindow::newClip() {
    if (doc_.unsaved()) {  // asked about before the file is made
        doc_.guard([this] { newClip(); });
        return;
    }
    const AssetInfo* info = context_.assets().find(model_);
    if (!info) return;
    const fs::path file = uniqueFile(info->path.parent_path(), pathToUtf8(info->path.stem()) + " Clip", ".clip");
    ClipSource clip;
    clip.name = pathToUtf8(file.stem());
    clip.length = 1.0f;
    std::string error;
    if (!writeClipSource(file, clip, &error)) {
        status_ = error;
        return;
    }
    context_.assets().ensure(file);
    context_.refreshAssets();
    openClip(file);
}

void StudioWindow::applyRigToSkeleton() {
    if (!imported_) {
        skeleton_ = Skeleton{};
        mirror_.clear();
        return;
    }
    skeleton_ = *imported_;
    if (hasRig_) applyRig(rig_, skeleton_);  // the limits as edited, before the rig is saved and baked
    mirror_ = mirrorMap(skeleton_, nullptr);
    if (pose_.size() != skeleton_.bones.size()) {
        pose_.resize(skeleton_.bones.size());
        for (size_t i = 0; i < pose_.size(); ++i) pose_[i] = skeleton_.bones[i].rest;
    }
}

void StudioWindow::recompile() {
    compiledOk_ = false;
    if (!hasClip_ || clip_.base.valid()) return;  // correction layers are edited in the Animation window
    std::string error;
    if (!compileClip(blocking_ ? steppedView(clip_) : clip_, compiled_, &error)) {  // blocking: every key held
        status_ = error;
        return;
    }
    trackMap_ = mapTracks(compiled_, skeleton_);
    compiledOk_ = true;
}

void StudioWindow::samplePose() {
    if (skeleton_.bones.empty()) {
        pose_.clear();
        return;
    }
    if (!unkeyed_.empty()) return;  // an edit waits to be keyed: keep showing it
    poseAt(time_, pose_);  // the clip's keys and its IK channels
}

bool StudioWindow::canPose() const {
    return !skeleton_.bones.empty() && pose_.size() == skeleton_.bones.size() && !playing_ && !sequenceView_;
}

std::vector<int> StudioWindow::selectedSet() const {
    std::vector<int> bones;
    if (hasRig_ && selectedSet_ >= 0 && static_cast<size_t>(selectedSet_) < rig_.sets.size()) {
        for (const std::string& name : rig_.sets[static_cast<size_t>(selectedSet_)].bones)
            if (const int b = skeleton_.find(name); b >= 0) bones.push_back(b);
        return bones;
    }
    if (selectedBone_ >= 0) bones.push_back(selectedBone_);
    return bones;
}

void StudioWindow::poseEdited(const std::vector<int>& changed) {
    if (changed.empty()) return;
    if (autoKey_ && hasClip_ && !clip_.base.valid()) {
        keyBones(changed);
        return;
    }
    for (int b : changed)
        if (std::find(unkeyed_.begin(), unkeyed_.end(), b) == unkeyed_.end()) unkeyed_.push_back(b);
}

// ============================================================================ keys

void StudioWindow::keyBones(const std::vector<int>& bones) {
    if (!hasClip_ || clip_.base.valid() || bones.empty()) return;
    // what the clip shows at the cursor without the edit: new tracks start from it at the clip's start
    std::vector<BoneTransform> before(skeleton_.bones.size());
    if (compiledOk_) sampleClip(compiled_, trackMap_, skeleton_, time_, false, before);
    else
        for (size_t i = 0; i < before.size(); ++i) before[i] = skeleton_.bones[i].rest;
    const float frame = 1.0f / std::max(clip_.sampleRate, 1.0f);
    auto trackOf = [&](const std::string& bone, BoneChannel channel, const float* startValues) {
        if (const int t = clip_.findBone(bone, channel); t >= 0) return t;
        SourceTrack track;
        track.bone = bone;
        track.channel = channel;
        track.curves.resize(track.curveCount());
        if (time_ > frame * 0.5f)  // the bone held where it was until now
            for (uint32_t c = 0; c < 3; ++c) track.curves[c].setKey(0.0f, startValues[c]);
        clip_.tracks.push_back(std::move(track));
        return static_cast<int>(clip_.tracks.size()) - 1;
    };
    for (int b : bones) {
        if (b < 0 || static_cast<size_t>(b) >= pose_.size()) continue;
        const Bone& bone = skeleton_.bones[static_cast<size_t>(b)];
        const BoneTransform& now = pose_[static_cast<size_t>(b)];
        const BoneTransform& was = before[static_cast<size_t>(b)];
        const int rotationTrack = clip_.findBone(bone.name, BoneChannel::Rotation);
        if (!sameRotation(now.rotation, was.rotation) || rotationTrack >= 0) {
            const Vec3 start = quatToEuler(was.rotation);
            const float startValues[3] = {start.x, start.y, start.z};
            const int t = trackOf(bone.name, BoneChannel::Rotation, startValues);
            SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
            if (!track.locked) {
                if (track.rotation == RotationMode::Quaternion) {
                    float near[4];
                    for (int c = 0; c < 4; ++c) near[c] = track.curves[static_cast<size_t>(c)].evaluate(time_);
                    Quat q = now.rotation;
                    if (q.x * near[0] + q.y * near[1] + q.z * near[2] + q.w * near[3] < 0) q = Quat{-q.x, -q.y, -q.z, -q.w};
                    const float v[4] = {q.x, q.y, q.z, q.w};
                    for (int c = 0; c < 4; ++c) track.curves[static_cast<size_t>(c)].setKey(time_, v[c], frame * 0.25f);
                } else {
                    const Vec3 near{track.curves[0].evaluate(time_), track.curves[1].evaluate(time_), track.curves[2].evaluate(time_)};
                    const Vec3 e = quatToEuler(now.rotation, near);
                    track.curves[0].setKey(time_, e.x, frame * 0.25f);
                    track.curves[1].setKey(time_, e.y, frame * 0.25f);
                    track.curves[2].setKey(time_, e.z, frame * 0.25f);
                }
            }
        }
        if (!sameVector(now.translation, was.translation) || clip_.findBone(bone.name, BoneChannel::Position) >= 0) {
            const float startValues[3] = {was.translation.x, was.translation.y, was.translation.z};
            SourceTrack& track = clip_.tracks[static_cast<size_t>(trackOf(bone.name, BoneChannel::Position, startValues))];
            if (!track.locked) {
                track.curves[0].setKey(time_, now.translation.x, frame * 0.25f);
                track.curves[1].setKey(time_, now.translation.y, frame * 0.25f);
                track.curves[2].setKey(time_, now.translation.z, frame * 0.25f);
            }
        }
    }
    if (time_ > clip_.length) clip_.length = time_;
    unkeyed_.erase(std::remove_if(unkeyed_.begin(), unkeyed_.end(), [&](int b) { return std::find(bones.begin(), bones.end(), b) != bones.end(); }),
                   unkeyed_.end());
    changed("Key pose");
}

void StudioWindow::keyAll() {
    if (!hasClip_) return;
    std::vector<int> bones = unkeyed_;
    for (int b : selectedSet())
        if (std::find(bones.begin(), bones.end(), b) == bones.end()) bones.push_back(b);
    keyBones(bones);
}

void StudioWindow::deleteKeysAt(const std::vector<int>& bones) {
    if (!hasClip_ || clip_.base.valid()) return;
    const float tolerance = 0.5f / std::max(clip_.sampleRate, 1.0f);
    bool any = false;
    for (int b : bones) {
        const std::string& name = skeleton_.bones[static_cast<size_t>(b)].name;
        for (SourceTrack& track : clip_.tracks) {
            if (track.bone != name || track.locked) continue;
            for (Curve& curve : track.curves) {
                const size_t n = curve.keys.size();
                curve.keys.erase(std::remove_if(curve.keys.begin(), curve.keys.end(), [&](const CurveKey& k) { return std::fabs(k.time - time_) <= tolerance; }),
                                 curve.keys.end());
                if (curve.keys.size() != n) {
                    curve.updateTangents();
                    any = true;
                }
            }
        }
    }
    if (!any) return;
    unkeyed_.clear();
    changed("Delete keys");
    samplePose();
}

// ============================================================================ the window

void StudioWindow::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) { preview_.renderOffscreen(cmd, frameIndex); }

void StudioWindow::drawWindow(bool& open) {
    if (!initTried_) {
        initTried_ = true;
        preview_.init(context_.renderer().device(), render::defaultAssetLoader(context_.assets()), "Animation Studio");
        preview_.leftDragOrbits = false;
    }
    // the model's skeleton was reimported (or its rig baked): show the new one
    if (model_) {
        auto now = AnimationAssets::instance().skeleton(model_);
        if (now != imported_) {
            imported_ = now;
            applyRigToSkeleton();
            recompile();
            samplePose();
        }
    }
    const double t = nowSeconds();
    if (t >= nextFileCheck_) {
        nextFileCheck_ = t + 1.0;
        reloadChanged();
    }
    // playback
    if (!playing_) leadFollow_ = -1;
    if (playing_ && hasClip_) {
        const float dt = lastFrame_ > 0 ? static_cast<float>(t - lastFrame_) : 0.0f;
        if (leadFollow_ >= 0) {
            updateLeadIn(dt);
        } else if (sequenceView_) {
            updateSequence(dt);
        } else {
            const float length = std::max(clip_.length, 1e-3f);
            time_ += dt;
            if (time_ > length) time_ = clip_.loop ? std::fmod(time_, length) : length;
            unkeyed_.clear();
            samplePose();
        }
    }
    lastFrame_ = t;

    ImGui::SetNextWindowSize(ImVec2(1280, 760), ImGuiCond_FirstUseEver);
    const bool shown = ImGui::Begin(doc_.title(tr("Animation Studio"), "AnimationStudio").c_str(), &open);
    if (shown) {
        // with no clip and no rig open there is no document: the window's widgets only choose what to show
        if (hasClip_ || hasRig_) doc_.handleShortcuts();
        else context_.undo().bindNone();
        handleShortcuts();
        drawToolbar();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float timelineHeight = std::clamp(avail.y * 0.24f, 120.0f, 220.0f);
        const float leftWidth = 240.0f, rightWidth = 300.0f;
        const float middleHeight = std::max(120.0f, avail.y - timelineHeight - ImGui::GetStyle().ItemSpacing.y);

        ImGui::BeginChild("##left", ImVec2(leftWidth, middleHeight), ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("##leftTabs")) {
            if (ImGui::BeginTabItem(tr("Bones"))) {
                if (skeleton_.hasHumanoid() || (hasRig_ && rig_.picker == "humanoid")) drawPicker(250.0f);
                drawOutliner();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(tr("Poses"))) {
                drawPoseLibrary();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
        ImGui::SameLine();
        const float viewWidth = std::max(120.0f, avail.x - leftWidth - rightWidth - ImGui::GetStyle().ItemSpacing.x * 2);
        ImGui::BeginChild("##view", ImVec2(viewWidth, middleHeight), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        drawViewport(ImGui::GetContentRegionAvail());
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##right", ImVec2(0, middleHeight), ImGuiChildFlags_Borders);
        drawInspector();
        ImGui::EndChild();
        drawTimeline(timelineHeight);
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first (the window stays meanwhile)
        open = true;
        doc_.guard([&open] { open = false; });
    }
    doc_.endFrame();
    doc_.drawGuard();
}

}  // namespace me::editor
