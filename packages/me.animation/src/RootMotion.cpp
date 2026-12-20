#include "me/animation/RootMotion.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/ClipTools.h"

namespace me::anim {

namespace {

// The clip's frames in model space (every bone, every frame at its sample rate, the last one at its length).
struct Frames {
    std::vector<float> times;
    std::vector<std::vector<Mat34>> model;
};

bool sampleFrames(const ClipSource& clip, const Skeleton& s, Frames& out) {
    if (s.bones.empty() || clip.length <= 0.0f || clip.base.valid()) return false;
    AnimationClip compiled;
    if (!compileClip(clip, compiled)) return false;
    const std::vector<int> map = mapTracks(compiled, s);
    const float rate = std::max(clip.sampleRate, 1.0f);
    const int frames = std::max(1, static_cast<int>(std::lround(clip.length * rate)));
    std::vector<BoneTransform> pose(s.bones.size());
    out.times.clear();
    out.model.assign(static_cast<size_t>(frames) + 1, {});
    for (int f = 0; f <= frames; ++f) {
        const float t = std::min(static_cast<float>(f) / rate, clip.length);
        out.times.push_back(t);
        sampleClip(compiled, map, s, t, false, pose);
        localToModel(s, pose, out.model[static_cast<size_t>(f)]);
    }
    return true;
}

Vec3 ground(Vec3 v) { return {v.x, 0.0f, v.z}; }

// The motion bone's keys rewritten so that its model-space position at each frame is `position(frame)`: dense keys,
// then thinned out (reduceKeys).
template <typename Position>
void rewriteMotionBone(ClipSource& clip, const Skeleton& s, int bone, const Frames& frames, Position position) {
    const std::string& name = s.bones[static_cast<size_t>(bone)].name;
    const int track = clip.findBone(name, BoneChannel::Position);
    if (track < 0) return;
    SourceTrack& t = clip.tracks[static_cast<size_t>(track)];
    t.curves.resize(3);
    for (Curve& c : t.curves) c.keys.clear();
    const int parent = s.bones[static_cast<size_t>(bone)].parent;
    const float snap = 0.25f / std::max(clip.sampleRate, 1.0f);
    for (size_t f = 0; f < frames.times.size(); ++f) {
        const std::vector<Mat34>& model = frames.model[f];
        const Vec3 p = position(f, model[static_cast<size_t>(bone)].translation());
        const Vec3 local = parent >= 0 ? inverse(model[static_cast<size_t>(parent)]).point(p) : p;
        t.curves[0].setKey(frames.times[f], local.x, snap);
        t.curves[1].setKey(frames.times[f], local.y, snap);
        t.curves[2].setKey(frames.times[f], local.z, snap);
    }
    // tighter than the default: the feet sit at the end of the hips' chain, so an error here shows as sliding
    ReduceSettings settings;
    settings.positionTolerance = 0.0005f;
    reduceKeys(clip, settings, {track});
}

}  // namespace

int motionBone(const Skeleton& s, const ClipSource& clip) {
    const int hips = s.human(HumanBone::Hips);
    if (hips >= 0 && clip.findBone(s.bones[static_cast<size_t>(hips)].name, BoneChannel::Position) >= 0) return hips;
    int best = -1, bestDepth = 0;
    for (const SourceTrack& t : clip.tracks) {
        if (t.bone.empty() || t.channel != BoneChannel::Position || t.muted) continue;
        const int b = s.find(t.bone);
        if (b < 0) continue;
        int depth = 0;
        for (int p = s.bones[static_cast<size_t>(b)].parent; p >= 0; p = s.bones[static_cast<size_t>(p)].parent) ++depth;
        if (best < 0 || depth < bestDepth) best = b, bestDepth = depth;
    }
    return best;
}

RootMotionInfo measureRootMotion(const ClipSource& clip, const Skeleton& s) {
    RootMotionInfo info;
    info.bone = motionBone(s, clip);
    Frames frames;
    if (info.bone < 0 || !sampleFrames(clip, s, frames)) return info;
    const size_t b = static_cast<size_t>(info.bone);
    info.travel = ground(frames.model.back()[b].translation() - frames.model.front()[b].translation());
    info.velocity = info.travel * (1.0f / clip.length);
    info.speed = std::sqrt(lengthSq(info.velocity));
    return info;
}

RootMotionInfo makeInPlace(ClipSource& clip, const Skeleton& s) {
    RootMotionInfo info = measureRootMotion(clip, s);
    if (info.bone < 0) return info;
    Frames frames;
    if (!sampleFrames(clip, s, frames)) return RootMotionInfo{};
    const Vec3 v = info.velocity;
    rewriteMotionBone(clip, s, info.bone, frames, [&](size_t f, Vec3 p) { return p - v * frames.times[f]; });
    clip.rootVelocity = clip.rootVelocity + v;
    return info;
}

bool addRootMotion(ClipSource& clip, const Skeleton& s) {
    const Vec3 v = ground(clip.rootVelocity);
    if (lengthSq(v) < 1e-12f) return false;
    const int bone = motionBone(s, clip);
    Frames frames;
    if (bone < 0 || !sampleFrames(clip, s, frames)) return false;
    rewriteMotionBone(clip, s, bone, frames, [&](size_t f, Vec3 p) { return p + v * frames.times[f]; });
    clip.rootVelocity = {0.0f, clip.rootVelocity.y, 0.0f};
    return true;
}

Vec3 rootVelocityFromFeet(const ClipSource& clip, const Skeleton& s, std::vector<int> feet) {
    // the skeleton's height at rest (what "near the ground" is measured against)
    std::vector<BoneTransform> rest(s.bones.size());
    for (size_t i = 0; i < rest.size(); ++i) rest[i] = s.bones[i].rest;
    std::vector<Mat34> restModel;
    localToModel(s, rest, restModel);
    float low = 0.0f, high = 0.0f;
    for (size_t i = 0; i < restModel.size(); ++i) {
        const float y = restModel[i].translation().y;
        low = i == 0 ? y : std::min(low, y);
        high = i == 0 ? y : std::max(high, y);
    }
    const float height = std::max(high - low, 1e-3f);
    if (feet.empty()) {
        for (HumanBone h : {HumanBone::LeftFoot, HumanBone::RightFoot})
            if (s.human(h) >= 0) feet.push_back(s.human(h));
    }
    if (feet.empty()) {  // the bones at the bottom (paws, feet of an unnamed skeleton)
        for (size_t i = 0; i < restModel.size(); ++i)
            if (restModel[i].translation().y < low + 0.05f * height) feet.push_back(static_cast<int>(i));
    }
    Frames frames;
    if (feet.empty() || !sampleFrames(clip, s, frames) || frames.times.size() < 3) return {};
    float floor = 1e30f;
    for (const std::vector<Mat34>& m : frames.model)
        for (int foot : feet) floor = std::min(floor, m[static_cast<size_t>(foot)].translation().y);
    const float contact = floor + 0.03f * height;
    // per frame the lowest foot, when it is on the ground
    auto planted = [&](size_t f) {
        int lowest = -1;
        float y = 1e30f;
        for (int foot : feet) {
            const float fy = frames.model[f][static_cast<size_t>(foot)].translation().y;
            if (fy < y) y = fy, lowest = foot;
        }
        return y <= contact ? lowest : -1;
    };
    Vec3 sum;
    int count = 0;
    for (size_t f = 0; f + 1 < frames.times.size(); ++f) {
        const int foot = planted(f);
        if (foot < 0 || planted(f + 1) != foot) continue;
        const float dt = frames.times[f + 1] - frames.times[f];
        if (dt <= 1e-6f) continue;
        const Vec3 a = frames.model[f][static_cast<size_t>(foot)].translation(), b = frames.model[f + 1][static_cast<size_t>(foot)].translation();
        sum = sum + ground(b - a) * (1.0f / dt);
        ++count;
    }
    if (count < 2) return {};
    return sum * (-1.0f / static_cast<float>(count));
}

}  // namespace me::anim
