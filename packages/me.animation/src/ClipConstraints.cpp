#include "me/animation/ClipConstraints.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationClip.h"
#include "me/animation/ClipTools.h"
#include "me/animation/CurveTools.h"
#include "me/animation/IkSolvers.h"
#include "me/animation/PoseTools.h"
#include "me/animation/RigPosing.h"

namespace me::anim {

namespace {

Mat34 fromParts(Vec3 position, Quat rotation) {
    BoneTransform t;
    t.translation = position;
    t.rotation = normalize(rotation);
    return toMatrix(t);
}

Mat34 parentFrame(const std::string& bone, const Skeleton& s, const std::vector<Mat34>& model) {
    if (bone.empty()) return Mat34{};
    const int b = s.find(bone);
    return b >= 0 && static_cast<size_t>(b) < model.size() ? model[static_cast<size_t>(b)] : Mat34{};
}

}  // namespace

const PropParent* propParentAt(const ClipProp& prop, float time) {
    const PropParent* in = prop.parents.empty() ? nullptr : &prop.parents.front();
    for (const PropParent& p : prop.parents)
        if (p.time <= time + 1e-5f) in = &p;
    return in;
}

Mat34 propTransform(const ClipProp& prop, float time, const Skeleton& s, const std::vector<Mat34>& model) {
    const PropParent* p = propParentAt(prop, time);
    if (!p) return Mat34{};
    return parentFrame(p->bone, s, model) * fromParts(p->position, p->rotation);
}

int setPropParent(ClipProp& prop, float time, const std::string& bone, const Skeleton& s, const std::vector<Mat34>& model) {
    const Mat34 now = propTransform(prop, time, s, model);
    const Mat34 offset = inverse(parentFrame(bone, s, model)) * now;
    PropParent p;
    p.time = time;
    p.bone = bone;
    p.position = offset.translation();
    p.rotation = rotationOf(offset);
    for (size_t i = 0; i < prop.parents.size(); ++i)
        if (std::fabs(prop.parents[i].time - time) < 1e-4f) {
            prop.parents[i] = p;
            return static_cast<int>(i);
        }
    const auto at = std::upper_bound(prop.parents.begin(), prop.parents.end(), time, [](float t, const PropParent& q) { return t < q.time; });
    const auto index = at - prop.parents.begin();
    prop.parents.insert(at, p);
    return static_cast<int>(index);
}

void movePropAt(ClipProp& prop, float time, const Mat34& transform, const Skeleton& s, const std::vector<Mat34>& model) {
    if (prop.parents.empty()) prop.parents.push_back(PropParent{});
    PropParent* p = const_cast<PropParent*>(propParentAt(prop, time));
    const Mat34 offset = inverse(parentFrame(p->bone, s, model)) * transform;
    p->position = offset.translation();
    p->rotation = rotationOf(offset);
}

IkChannel* findIkChannel(ClipSource& clip, const std::string& chain) {
    for (IkChannel& c : clip.ik)
        if (c.chain == chain) return &c;
    return nullptr;
}

void applyIkChannels(const std::vector<IkChannel>& channels, const Skeleton& s, const Rig& rig, float time, std::vector<BoneTransform>& pose, bool limits) {
    if (pose.size() != s.bones.size()) return;
    for (const IkChannel& c : channels) {
        const float blend = std::clamp(c.blend.empty() ? 1.0f : c.blend.evaluate(time), 0.0f, 1.0f);
        if (blend <= 1e-4f || c.target[0].empty()) continue;
        const RigChain* chain = nullptr;
        for (const RigChain& rc : rig.chains)
            if (rc.name == c.chain) chain = &rc;
        if (!chain) continue;
        const int end = s.find(chain->end);
        if (end < 0) continue;
        const Vec3 fk = bonePosition(s, pose, end);
        const Vec3 target{c.target[0].evaluate(time), c.target[1].evaluate(time), c.target[2].evaluate(time)};
        PoseEditOptions options;
        options.limits = limits;
        dragBone(s, &rig, pose, end, fk + (target - fk) * blend, {}, options);
    }
}

void keyRotation(SourceTrack& track, float time, Quat q, float snap) {
    if (track.curves.size() < track.curveCount()) track.curves.resize(track.curveCount());
    if (track.rotation == RotationMode::Quaternion) {
        float near[4];
        for (int c = 0; c < 4; ++c) near[c] = track.curves[static_cast<size_t>(c)].evaluate(time);
        if (q.x * near[0] + q.y * near[1] + q.z * near[2] + q.w * near[3] < 0) q = Quat{-q.x, -q.y, -q.z, -q.w};
        const float v[4] = {q.x, q.y, q.z, q.w};
        for (int c = 0; c < 4; ++c) track.curves[static_cast<size_t>(c)].setKey(time, v[c], snap);
    } else {
        const Vec3 near{track.curves[0].evaluate(time), track.curves[1].evaluate(time), track.curves[2].evaluate(time)};
        const Vec3 e = quatToEuler(q, near);
        track.curves[0].setKey(time, e.x, snap);
        track.curves[1].setKey(time, e.y, snap);
        track.curves[2].setKey(time, e.z, snap);
    }
}

int bakeIkChannels(ClipSource& clip, const Skeleton& s, const Rig& rig, bool limits) {
    if (clip.ik.empty() || s.bones.empty()) return 0;
    AnimationClip compiled;
    ClipSource fk = clip;
    fk.ik.clear();
    if (!compileClip(fk, compiled)) return 0;
    const std::vector<int> map = mapTracks(compiled, s);
    const float rate = std::max(clip.sampleRate, 1.0f);
    const int frames = std::max(1, static_cast<int>(std::lround(clip.length * rate)));
    int written = 0;
    std::vector<int> touched;
    for (const IkChannel& c : clip.ik) {
        const RigChain* chain = nullptr;
        for (const RigChain& rc : rig.chains)
            if (rc.name == c.chain) chain = &rc;
        if (!chain) continue;
        std::vector<int> bones = boneChain(s, s.find(chain->start), s.find(chain->end));
        if (bones.size() < 2) continue;
        bones.pop_back();  // the end keeps its own rotation (the solver moves the bones above it)
        auto active = [&](int f) {
            if (f < 0 || f > frames || c.target[0].empty()) return false;
            return (c.blend.empty() ? 1.0f : c.blend.evaluate(static_cast<float>(f) / rate)) > 1e-4f;
        };
        std::vector<BoneTransform> pose(s.bones.size());
        for (int f = 0; f <= frames; ++f) {
            if (!active(f) && !active(f - 1) && !active(f + 1)) continue;
            const float t = std::min(static_cast<float>(f) / rate, clip.length);
            sampleClip(compiled, map, s, t, false, pose);
            applyIkChannels(clip.ik, s, rig, t, pose, limits);
            for (int b : bones) {
                const std::string& name = s.bones[static_cast<size_t>(b)].name;
                int track = clip.findBone(name, BoneChannel::Rotation);
                if (track < 0) {
                    SourceTrack nt;
                    nt.bone = name;
                    nt.channel = BoneChannel::Rotation;
                    nt.curves.resize(nt.curveCount());
                    clip.tracks.push_back(std::move(nt));
                    track = static_cast<int>(clip.tracks.size()) - 1;
                }
                SourceTrack& st = clip.tracks[static_cast<size_t>(track)];
                if (st.locked) continue;
                keyRotation(st, t, pose[static_cast<size_t>(b)].rotation, 0.25f / rate);
                ++written;
                if (std::find(touched.begin(), touched.end(), track) == touched.end()) touched.push_back(track);
            }
        }
    }
    if (!touched.empty()) reduceKeys(clip, ReduceSettings{}, touched);
    return written;
}

}  // namespace me::anim
