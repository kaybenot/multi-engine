#include "me/animation/Inertialization.h"

#include <algorithm>
#include <cmath>

namespace me::anim {

namespace {

float length3(Vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// A rotation as axis and angle (angle 0..pi, the shorter way).
void toAxisAngle(Quat q, Vec3& axis, float& angle) {
    if (q.w < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
    const float s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    angle = 2.0f * std::atan2(s, q.w);
    axis = s > 1e-7f ? Vec3{q.x / s, q.y / s, q.z / s} : Vec3{1, 0, 0};
}

}  // namespace

void InertialCurve::start(float x, float v, float t) {
    x0 = x;
    v0 = v;
    duration = t;
    if (duration <= 1e-5f || std::fabs(x0) < 1e-7f) {
        x0 = v0 = a0 = A = B = C = 0.0f;
        duration = 0.0f;
        return;
    }
    if (v0 * x0 > 0.0f) v0 = 0.0f;  // moving away from zero: would overshoot
    if (v0 != 0.0f) duration = std::min(duration, -5.0f * x0 / v0);  // approaching fast: reach zero no later than at that speed
    const float T = duration, T2 = T * T, T3 = T2 * T, T4 = T3 * T, T5 = T4 * T;
    a0 = (-8.0f * v0 * T - 20.0f * x0) / T2;
    if (a0 * x0 > 0.0f) a0 = 0.0f;
    A = -(a0 * T2 + 6.0f * v0 * T + 12.0f * x0) / (2.0f * T5);
    B = (3.0f * a0 * T2 + 16.0f * v0 * T + 30.0f * x0) / (2.0f * T4);
    C = -(3.0f * a0 * T2 + 12.0f * v0 * T + 20.0f * x0) / (2.0f * T3);
}

float InertialCurve::at(float t) const {
    if (duration <= 0.0f || t >= duration) return 0.0f;
    t = std::max(t, 0.0f);
    return (((((A * t + B) * t + C) * t + a0 * 0.5f) * t + v0) * t) + x0;
}

void Inertializer::start(const std::vector<BoneTransform>& shown, const std::vector<BoneTransform>& shownBefore, float shownDt,
                         const std::vector<BoneTransform>& target, float duration) {
    active_ = false;
    elapsed_ = 0.0f;
    duration_ = duration;
    if (duration <= 0.0f || shown.size() != target.size() || shown.empty()) return;
    const bool velocity = shownBefore.size() == shown.size() && shownDt > 1e-5f;
    bones_.resize(shown.size());
    for (size_t b = 0; b < shown.size(); ++b) {
        BoneOffset& o = bones_[b];
        // translation: the offset's length along its direction; the velocity projected onto it
        const Vec3 d = shown[b].translation - target[b].translation;
        const float len = length3(d);
        o.direction = len > 1e-7f ? d * (1.0f / len) : Vec3{1, 0, 0};
        float v = 0.0f;
        if (velocity) v = dot3((shown[b].translation - shownBefore[b].translation) * (1.0f / shownDt), o.direction);
        o.translation.start(len, v, duration);
        // rotation: shown = offset * target
        float angle = 0.0f;
        toAxisAngle(shown[b].rotation * conjugate(target[b].rotation), o.axis, angle);
        float w = 0.0f;
        if (velocity) {
            Vec3 axis;
            float step = 0.0f;
            toAxisAngle(shown[b].rotation * conjugate(shownBefore[b].rotation), axis, step);
            w = dot3(axis * (step / shownDt), o.axis);
        }
        o.rotation.start(angle, w, duration);
    }
    active_ = true;
}

void Inertializer::apply(std::vector<BoneTransform>& pose, float dt) {
    if (!active_) return;
    elapsed_ += std::max(dt, 0.0f);
    if (elapsed_ >= duration_ || pose.size() != bones_.size()) {
        active_ = false;
        return;
    }
    for (size_t b = 0; b < pose.size(); ++b) {
        const BoneOffset& o = bones_[b];
        const float x = o.translation.at(elapsed_);
        if (x != 0.0f) pose[b].translation = pose[b].translation + o.direction * x;
        const float a = o.rotation.at(elapsed_);
        if (a != 0.0f) pose[b].rotation = normalize(axisAngle(o.axis, a) * pose[b].rotation);
    }
}

void EntryCorrection::start(const ClipEntry& entry, const Skeleton& skeleton) {
    bones_.clear();
    elapsed_ = 0.0f;
    duration_ = entry.duration;
    for (const ClipEntry::Bone& b : entry.bones) {
        const int bone = skeleton.findHash(b.hash);
        if (bone >= 0) bones_.push_back({bone, b.translation, normalize(b.rotation)});
    }
    active_ = duration_ > 0.0f && !bones_.empty();
}

void EntryCorrection::apply(std::vector<BoneTransform>& pose, float dt) {
    if (!active_) return;
    elapsed_ += std::max(dt, 0.0f);
    if (elapsed_ >= duration_) {
        active_ = false;
        return;
    }
    const float u = elapsed_ / duration_;
    const float k = 1.0f - u * u * (3.0f - 2.0f * u);  // 1 -> 0, flat at both ends
    for (const BoneOffset& o : bones_) {
        if (static_cast<size_t>(o.bone) >= pose.size()) continue;
        BoneTransform& p = pose[static_cast<size_t>(o.bone)];
        p.translation = p.translation + o.translation * k;
        p.rotation = normalize(slerp(Quat{}, o.rotation, k) * p.rotation);
    }
}

const ClipEntry* findEntry(const AnimationClip& clip, uint64_t fromAsset, uint32_t fromClip) {
    const ClipEntry* any = nullptr;
    for (const ClipEntry& e : clip.entries) {
        if (e.from != fromAsset) continue;
        if (e.fromClip != 0 && e.fromClip == fromClip) return &e;
        if (e.fromClip == 0 && !any) any = &e;
    }
    return any;
}

ClipEntry makeEntry(const Skeleton& skeleton, const std::vector<BoneTransform>& from, const std::vector<BoneTransform>& start, uint64_t fromAsset,
                    std::string fromName, float duration) {
    ClipEntry e;
    e.from = fromAsset;
    e.fromName = std::move(fromName);
    e.fromClip = e.fromName.empty() ? 0 : nameHash(e.fromName);
    e.duration = duration;
    const size_t n = std::min({skeleton.bones.size(), from.size(), start.size()});
    for (size_t b = 0; b < n; ++b) {
        ClipEntry::Bone bone;
        bone.name = skeleton.bones[b].name;
        bone.hash = nameHash(bone.name);
        bone.translation = from[b].translation - start[b].translation;
        bone.rotation = normalize(from[b].rotation * conjugate(normalize(start[b].rotation)));
        if (bone.rotation.w < 0.0f) bone.rotation = {-bone.rotation.x, -bone.rotation.y, -bone.rotation.z, -bone.rotation.w};
        if (length3(bone.translation) < 1e-5f && bone.rotation.w > 1.0f - 1e-7f) continue;  // already matches
        e.bones.push_back(std::move(bone));
    }
    return e;
}

}  // namespace me::anim
