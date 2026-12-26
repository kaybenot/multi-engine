#include "ClipPreview.h"

#include <algorithm>
#include <cstring>

#include "me/animation/ClipTools.h"
#include "me/editor/EditorContext.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"

namespace me::editor {
using namespace me::anim;

namespace {
constexpr const char* kPreviewKey = "me.animation";
}

ClipPreview::ClipPreview(EditorContext& context) : context_(context) {}

ClipPreview::~ClipPreview() { end(); }

void ClipPreview::begin(EntityId root) {
    if (root == root_) return;
    end();
    World& world = context_.editWorld();
    if (!world.alive(root)) return;
    root_ = root;
    props_ = EntityProperties{};
    props_.setRestoreAll(true);  // a field a track no longer drives goes back to its own value
    written_.clear();
    edits_.clear();
    time_ = -1.0f;
    dirty_ = true;
    hidden_ = false;
    mesh_ = 0;
    skeleton_.reset();
    context_.setScenePreview(kPreviewKey, [this] { hideFromScene(); }, [this] { showInScene(); });
}

void ClipPreview::end() {
    if (root_ == kInvalidEntity) return;
    World& world = context_.editWorld();
    if (!hidden_) props_.restoreAll(world);
    PoseOverrides::instance().remove(world, root_);
    context_.removeScenePreview(kPreviewKey);
    root_ = kInvalidEntity;
    props_ = EntityProperties{};
    written_.clear();
    edits_.clear();
    skeleton_.reset();
    hidden_ = false;
}

void ClipPreview::setClip(const ClipSource& given) {
    // an additive clip is edited as the poses its keys hold (its change from the reference matters only in a layer)
    ClipSource source = given;
    source.additive = false;
    auto set = std::make_shared<AnimationClipSet>();
    set->clips.emplace_back();
    std::string error;
    if (!compileLayered(source, projectBaseResolver(), set->clips.back(), &error)) {
        // a clip that does not compile yet (no keys, a bad track): show what compiles of it
        ClipSource lenient = source;
        lenient.tracks.erase(std::remove_if(lenient.tracks.begin(), lenient.tracks.end(),
                                            [](const SourceTrack& t) { return t.curves.size() != t.curveCount() || (!t.isBone() && steppedType(t.type) && t.curves[0].empty()); }),
                             lenient.tracks.end());
        if (!(lenient.length > 0.0f)) lenient.length = 1.0f;
        set->clips.back() = AnimationClip{};
        if (!compileLayered(lenient, projectBaseResolver(), set->clips.back(), &error)) set->clips.clear();
    }
    clip_ = std::move(set);
    boneMap_.clear();
    dirty_ = true;
}

void ClipPreview::show(float time) {
    if (root_ == kInvalidEntity) return;
    World& world = context_.editWorld();
    if (!world.alive(root_)) {
        end();
        return;
    }
    ++frame_;
    // the root's model: its skeleton (bones are posed only when it has one)
    const ComponentId modelId = world.registry().idOf(kModelName);
    const auto* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, root_)) : nullptr;
    const uint64_t mesh = model ? model->mesh : 0;
    const uint64_t generation = AnimationAssets::instance().generation();
    if (mesh != mesh_ || generation != generation_) {  // another model, or its file imported again
        mesh_ = mesh;
        generation_ = generation;
        skeleton_ = mesh ? AnimationAssets::instance().skeleton(mesh) : nullptr;
        if (skeleton_ && skeleton_->bones.empty()) skeleton_.reset();
        boneMap_.clear();
        dirty_ = true;
    }
    detectEdits();
    // scene undo / redo made the world again: its pose went with the old one
    Mat34 posed;
    if (skeleton_ && !PoseOverrides::instance().boneMatrix(world, root_, 0, posed)) dirty_ = true;
    if (time == time_ && !dirty_) return;
    time_ = time;
    dirty_ = false;
    writeFields();
}

void ClipPreview::writeFields() {
    World& world = context_.editWorld();
    const AnimationClip* clip = clip_ && !clip_->clips.empty() ? &clip_->clips.front() : nullptr;
    props_.begin();
    if (clip) props_.add(*clip, props_.slotsOf(clip_, *clip), time_, false, 1.0f);
    PropertySide side;
    side.local = true;  // the edit world: everything is computed here
    tree_.invalidate();
    props_.apply(world, root_, side, tree_, frame_, nullptr);
    written_.resize(props_.slots().size());
    for (size_t i = 0; i < props_.slots().size(); ++i)
        if (const uint8_t* p = props_.fieldMemory(world, i)) std::memcpy(written_[i].data(), p, props_.slots()[i].size);
    // bones
    if (skeleton_ && clip) {
        if (boneMap_.size() != clip->tracks.size()) boneMap_ = mapTracks(*clip, *skeleton_);
        sampleClip(*clip, boneMap_, *skeleton_, time_, false, pose_);
        PoseOverrides::instance().set(world, root_, skeleton_, pose_);
    } else if (skeleton_) {
        pose_.resize(skeleton_->bones.size());
        for (size_t b = 0; b < pose_.size(); ++b) pose_[b] = skeleton_->bones[b].rest;
        PoseOverrides::instance().set(world, root_, skeleton_, pose_);
    } else {
        PoseOverrides::instance().remove(world, root_);
        pose_.clear();
    }
}

bool ClipPreview::poseAt(float time, std::vector<BoneTransform>& out) {
    const AnimationClip* clip = clip_ && !clip_->clips.empty() ? &clip_->clips.front() : nullptr;
    if (!skeleton_ || !clip) return false;
    if (boneMap_.size() != clip->tracks.size()) boneMap_ = mapTracks(*clip, *skeleton_);
    sampleClip(*clip, boneMap_, *skeleton_, time, false, out);
    return true;
}

float ClipPreview::clipLength() const { return clip_ && !clip_->clips.empty() ? clip_->clips.front().duration : 0.0f; }

void ClipPreview::detectEdits() {
    if (hidden_) return;
    World& world = context_.editWorld();
    const auto& slots = props_.slots();
    const auto& infos = props_.slotInfo();
    for (size_t i = 0; i < slots.size() && i < written_.size(); ++i) {
        const auto& s = slots[i];
        if (!s.active || !s.bound) continue;
        const uint8_t* p = props_.fieldMemory(world, i);
        if (!p || std::memcmp(p, written_[i].data(), s.size) == 0) continue;
        // the scene put its own value back (scene undo / redo reloads the world): not an edit, shown again
        if (std::memcmp(p, infos[i].original, s.size) == 0) {
            dirty_ = true;
            continue;
        }
        Edit e;
        e.target = infos[i].target;
        e.component = infos[i].component;
        e.field = infos[i].field;
        e.axis = infos[i].axis;
        e.type = s.type;
        if (steppedType(s.type)) {
            std::memcpy(&e.raw, p, s.size);
        } else if (s.type == PropertyType::Float && s.size == 8) {
            double d;
            std::memcpy(&d, p, 8);
            e.value[0] = static_cast<float>(d);
        } else {
            std::memcpy(e.value, p, size_t{floatsOf(s.type)} * 4);
        }
        if (recording_) edits_.push_back(e);
        else props_.setOriginal(i, p);  // the field's own value now
        std::memcpy(written_[i].data(), p, s.size);  // reported once
    }
}

std::vector<ClipPreview::Edit> ClipPreview::takeEdits() {
    std::vector<Edit> out;
    out.swap(edits_);
    return out;
}

void ClipPreview::setOriginalFor(uint64_t target, const std::string& component, const std::string& field, int axis, const uint8_t* bytes) {
    const auto& infos = props_.slotInfo();
    for (size_t i = 0; i < infos.size(); ++i)
        if (infos[i].target == target && infos[i].component == component && infos[i].field == field && infos[i].axis == axis) props_.setOriginal(i, bytes);
}

void ClipPreview::hideFromScene() {
    if (root_ == kInvalidEntity || hidden_) return;
    detectEdits();
    props_.writeOriginals(context_.editWorld());
    hidden_ = true;
}

void ClipPreview::showInScene() {
    if (root_ == kInvalidEntity || !hidden_) return;
    hidden_ = false;
    World& world = context_.editWorld();
    for (size_t i = 0; i < props_.slots().size() && i < written_.size(); ++i)
        if (props_.slots()[i].active)
            if (uint8_t* p = props_.fieldMemory(world, i)) std::memcpy(p, written_[i].data(), props_.slots()[i].size);
    props_.showShapes(world);
}

Mat34 ClipPreview::rootMatrix() const {
    const World& world = context_.editWorld();
    BoneTransform t;
    if (const auto* tr = static_cast<const Transform*>(world.get(world.registry().idOf(kTransformName), root_))) {
        t.translation = tr->position;
        t.rotation = tr->rotation;
        t.scale = tr->scale;
    }
    return toMatrix(t);
}

bool ClipPreview::boneWorld(int bone, Mat34& out) const {
    if (!skeleton_ || bone < 0 || static_cast<size_t>(bone) >= skeleton_->bones.size()) return false;
    std::vector<Mat34> model;
    localToModel(*skeleton_, pose_, model);
    out = rootMatrix() * model[static_cast<size_t>(bone)];
    return true;
}

}  // namespace me::editor
