#include "me/animation/CurveTools.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimMath.h"

namespace me::anim {

namespace {

constexpr float kEaseWeight = 0.55f;  // handles of an eased key reach further than a plain Hermite's third
const char* const kPresetNames[kEasePresetCount] = {"smooth",    "linear",    "easeIn", "easeOut",       "easeInOut",
                                                     "stepped",   "overshoot", "settle", "matchPrevious", "matchNext"};

float secant(const Curve& c, size_t a, size_t b) {
    const float dt = c.keys[b].time - c.keys[a].time;
    return dt > 1e-6f ? (c.keys[b].value - c.keys[a].value) / dt : 0.0f;
}

int keyNear(const Curve& c, float time, float snap) {
    for (size_t i = 0; i < c.keys.size(); ++i)
        if (std::fabs(c.keys[i].time - time) <= snap) return static_cast<int>(i);
    return -1;
}

bool steppedTrack(const SourceTrack& t) { return !t.isBone() && steppedType(t.type); }
bool slerpTrack(const SourceTrack& t) { return t.isRotation() && t.rotation == RotationMode::Quaternion && t.interp == QuatInterp::Slerp; }

// Quaternion log / exp (unit quaternions, pure quaternions) for squad.
Quat quatLog(const Quat& q) {
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (len < 1e-7f) return {0, 0, 0, 0};
    const float angle = std::atan2(len, q.w) / len;
    return {q.x * angle, q.y * angle, q.z * angle, 0.0f};
}
Quat quatExp(const Quat& v) {
    const float angle = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (angle < 1e-7f) return {v.x, v.y, v.z, 1.0f};
    const float s = std::sin(angle) / angle;
    return normalize(Quat{v.x * s, v.y * s, v.z * s, std::cos(angle)});
}
// The squad control point of q (between its neighbours a and b).
Quat squadControl(const Quat& a, const Quat& q, const Quat& b) {
    const Quat inv = conjugate(q);
    const Quat la = quatLog(inv * a), lb = quatLog(inv * b);
    return normalize(q * quatExp({-(la.x + lb.x) * 0.25f, -(la.y + lb.y) * 0.25f, -(la.z + lb.z) * 0.25f, 0.0f}));
}
// slerp without the shorter-arc flip (squad's inner interpolations must follow the control points as given)
Quat slerpRaw(const Quat& a, const Quat& b, float t) {
    const float c = std::clamp(dot(a, b), -1.0f, 1.0f);
    if (std::fabs(c) > 0.9995f) return normalize(Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
    const float angle = std::acos(c), s = std::sin(angle);
    const float wa = std::sin((1.0f - t) * angle) / s, wb = std::sin(t * angle) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

Quat curvesQuat(const SourceTrack& t, float time) {
    Quat q{t.curves[0].empty() ? 0.0f : t.curves[0].evaluate(time), t.curves[1].empty() ? 0.0f : t.curves[1].evaluate(time),
           t.curves[2].empty() ? 0.0f : t.curves[2].evaluate(time), t.curves[3].empty() ? 1.0f : t.curves[3].evaluate(time)};
    return dot(q, q) > 1e-12f ? normalize(q) : Quat{};
}

Vec3 eulerAt(const SourceTrack& t, float time) { return {t.curves[0].evaluate(time), t.curves[1].evaluate(time), t.curves[2].evaluate(time)}; }

// Writes a rotation as a key of the track at a time (Euler: the angles closest to `near`).
void setRotationKey(SourceTrack& t, float time, Quat q, Vec3 near, Interpolation interpolation) {
    if (t.rotation == RotationMode::Euler) {
        const Vec3 e = quatToEuler(q, near);
        const float v[3] = {e.x, e.y, e.z};
        for (int c = 0; c < 3; ++c) {
            const int k = t.curves[static_cast<size_t>(c)].setKey(time, v[c]);
            t.curves[static_cast<size_t>(c)].keys[static_cast<size_t>(k)].interpolation = interpolation;
        }
    } else {
        const float v[4] = {q.x, q.y, q.z, q.w};
        for (int c = 0; c < 4; ++c) {
            const int k = t.curves[static_cast<size_t>(c)].setKey(time, v[c]);
            t.curves[static_cast<size_t>(c)].keys[static_cast<size_t>(k)].interpolation = interpolation;
        }
    }
}

}  // namespace

const char* easePresetName(EasePreset preset) {
    const int i = static_cast<int>(preset);
    return i >= 0 && i < kEasePresetCount ? kPresetNames[i] : "smooth";
}

bool easePresetFrom(std::string_view name, EasePreset& out) {
    for (int i = 0; i < kEasePresetCount; ++i)
        if (name == kPresetNames[i]) {
            out = static_cast<EasePreset>(i);
            return true;
        }
    return false;
}

int applyEase(Curve& curve, int index, EasePreset preset) {
    const size_t n = curve.keys.size();
    if (index < 0 || static_cast<size_t>(index) >= n) return 0;
    const size_t i = static_cast<size_t>(index);
    curve.updateTangents();  // current tangents: what one-sided presets keep on the other side
    CurveKey& k = curve.keys[i];
    CurveKey* prev = i > 0 ? &curve.keys[i - 1] : nullptr;
    const CurveKey* next = i + 1 < n ? &curve.keys[i + 1] : nullptr;
    const float in = prev ? secant(curve, i - 1, i) : 0.0f, out = next ? secant(curve, i, i + 1) : 0.0f;
    int added = 0;
    switch (preset) {
        case EasePreset::Smooth:
            if (prev) prev->interpolation = Interpolation::Cubic;
            k.interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Clamped;
            break;
        case EasePreset::Linear:
            if (prev) prev->interpolation = Interpolation::Linear;
            k.interpolation = Interpolation::Linear;
            k.tangent = TangentMode::Broken;  // tangents along the segments, for a later switch back to cubic
            k.inTangent = in;
            k.outTangent = out;
            k.inWeight = k.outWeight = 1.0f / 3.0f;
            break;
        case EasePreset::EaseIn:
            if (prev) prev->interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Broken;
            k.inTangent = 0.0f;
            k.inWeight = kEaseWeight;
            break;
        case EasePreset::EaseOut:
            k.interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Broken;
            k.outTangent = 0.0f;
            k.outWeight = kEaseWeight;
            break;
        case EasePreset::EaseInOut:
            if (prev) prev->interpolation = Interpolation::Cubic;
            k.interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Free;
            k.inTangent = k.outTangent = 0.0f;
            k.inWeight = k.outWeight = kEaseWeight;
            break;
        case EasePreset::Stepped: k.interpolation = Interpolation::Constant; break;
        case EasePreset::Overshoot:
            // arriving against the motion: the segment runs past the value and turns back into it
            if (prev) prev->interpolation = Interpolation::Cubic;
            k.interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Broken;
            k.inTangent = -0.8f * in;
            k.outTangent = 0.0f;
            k.inWeight = k.outWeight = 1.0f / 3.0f;
            break;
        case EasePreset::Settle: {
            if (!prev || std::fabs(k.value - prev->value) < 1e-6f) break;
            const float amplitude = k.value - prev->value;
            const float gap = next ? next->time - k.time : 0.5f;
            const float d1 = std::min(0.12f, gap * 0.3f), d2 = std::min(0.25f, gap * 0.6f);
            if (d1 < 1e-3f) break;
            prev->interpolation = Interpolation::Cubic;
            k.interpolation = Interpolation::Cubic;
            k.tangent = TangentMode::Broken;  // arrives at speed and keeps going into the wobble
            k.inTangent = k.outTangent = 0.8f * in;
            k.inWeight = k.outWeight = 1.0f / 3.0f;
            const float t = k.time, v = k.value;  // `k` moves when keys are inserted
            curve.setKey(t + d1, v + 0.12f * amplitude);
            curve.setKey(t + d2, v - 0.03f * amplitude);
            added = 2;
            break;
        }
        case EasePreset::MatchPrevious:
        case EasePreset::MatchNext: {
            const CurveKey* src = preset == EasePreset::MatchPrevious ? prev : next;
            if (!src) break;
            k.interpolation = src->interpolation;
            k.tangent = src->tangent;
            k.inWeight = src->inWeight;
            k.outWeight = src->outWeight;
            if (src->tangent == TangentMode::Free || src->tangent == TangentMode::Broken) {
                // the same shape: tangents as the same share of the key's own segments
                const size_t s = preset == EasePreset::MatchPrevious ? i - 1 : i + 1;
                const float srcIn = s > 0 ? secant(curve, s - 1, s) : 0.0f, srcOut = s + 1 < n ? secant(curve, s, s + 1) : 0.0f;
                k.inTangent = std::fabs(srcIn) > 1e-6f ? src->inTangent / srcIn * in : src->inTangent;
                k.outTangent = std::fabs(srcOut) > 1e-6f ? src->outTangent / srcOut * out : src->outTangent;
            }
            break;
        }
    }
    curve.updateTangents();
    return added;
}

void applyEase(SourceTrack& track, float time, EasePreset preset, float snap) {
    if (track.locked) return;
    if (slerpTrack(track)) {
        const Interpolation interp = preset == EasePreset::Stepped  ? Interpolation::Constant
                                     : preset == EasePreset::Linear ? Interpolation::Linear
                                                                    : Interpolation::Cubic;
        for (Curve& c : track.curves)
            if (const int k = keyNear(c, time, snap); k >= 0) c.keys[static_cast<size_t>(k)].interpolation = interp;
        return;
    }
    for (Curve& c : track.curves)
        if (const int k = keyNear(c, time, snap); k >= 0) applyEase(c, k, preset);
}

void setBlocking(ClipSource& clip, bool stepped, const std::vector<int>& tracks) {
    for (size_t ti = 0; ti < clip.tracks.size(); ++ti) {
        if (!tracks.empty() && std::find(tracks.begin(), tracks.end(), static_cast<int>(ti)) == tracks.end()) continue;
        SourceTrack& t = clip.tracks[ti];
        if (t.locked || steppedTrack(t)) continue;
        for (Curve& c : t.curves) {
            for (CurveKey& k : c.keys) {
                k.interpolation = stepped ? Interpolation::Constant : Interpolation::Cubic;
                if (!stepped && !slerpTrack(t)) k.tangent = TangentMode::Clamped;
            }
            c.updateTangents();
        }
    }
}

ClipSource steppedView(const ClipSource& clip) {
    ClipSource out = clip;
    for (SourceTrack& t : out.tracks)
        if (!steppedTrack(t))
            for (Curve& c : t.curves)
                for (CurveKey& k : c.keys) k.interpolation = Interpolation::Constant;
    return out;
}

int insertBreakdown(ClipSource& clip, const std::vector<int>& tracks, float time, float fraction) {
    int keyed = 0;
    for (const int ti : tracks) {
        if (ti < 0 || static_cast<size_t>(ti) >= clip.tracks.size()) continue;
        SourceTrack& t = clip.tracks[static_cast<size_t>(ti)];
        if (t.locked || steppedTrack(t)) continue;
        const std::vector<float> times = keyTimes(t);
        float before = -1.0f, after = -1.0f;
        for (const float k : times) {
            if (k < time - 1e-4f) before = k;
            if (k > time + 1e-4f && after < 0.0f) after = k;
        }
        if (before < 0.0f || after < 0.0f) continue;
        if (t.isRotation()) {
            const Quat a = sampleRotation(t, before), b = sampleRotation(t, after);
            Quat q = slerp(a, b, fraction);
            if (dot(q, a) < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
            const Vec3 near = t.rotation == RotationMode::Euler ? eulerAt(t, before) : Vec3{};
            setRotationKey(t, time, q, near, Interpolation::Cubic);
        } else {
            for (Curve& c : t.curves) {
                if (c.empty()) continue;
                const float a = c.evaluate(before), b = c.evaluate(after);
                c.setKey(time, a + (b - a) * fraction);
            }
        }
        ++keyed;
    }
    return keyed;
}

int eulerFilter(SourceTrack& track) {
    if (!track.isRotation() || track.rotation != RotationMode::Euler || track.curves.size() < 3 || track.locked) return 0;
    int changed = 0;
    bool havePrev = false;
    Vec3 prev;
    for (CurveKey& kx : track.curves[0].keys) {
        const int iy = keyNear(track.curves[1], kx.time, 1e-4f), iz = keyNear(track.curves[2], kx.time, 1e-4f);
        if (iy < 0 || iz < 0) continue;
        CurveKey& ky = track.curves[1].keys[static_cast<size_t>(iy)];
        CurveKey& kz = track.curves[2].keys[static_cast<size_t>(iz)];
        const Vec3 e{kx.value, ky.value, kz.value};
        if (havePrev) {
            const Vec3 f = quatToEuler(eulerToQuat(e), prev);
            if (std::fabs(f.x - e.x) > 1e-3f || std::fabs(f.y - e.y) > 1e-3f || std::fabs(f.z - e.z) > 1e-3f) {
                kx.value = f.x;
                ky.value = f.y;
                kz.value = f.z;
                ++changed;
            }
            prev = f;
        } else {
            prev = e;
            havePrev = true;
        }
    }
    for (Curve& c : track.curves) c.updateTangents();
    return changed;
}

void setRotationMode(SourceTrack& track, RotationMode mode) {
    if (!track.isRotation()) return;
    if (track.rotation == mode) {
        if (mode == RotationMode::Quaternion) track.interp = QuatInterp::Slerp;
        return;
    }
    const std::vector<float> times = keyTimes(track);
    std::vector<Quat> rotations;
    std::vector<Interpolation> interps;
    for (const float t : times) {
        rotations.push_back(sampleRotation(track, t));
        const int k = track.curves.empty() ? -1 : keyNear(track.curves[0], t, 1e-4f);
        interps.push_back(k >= 0 ? track.curves[0].keys[static_cast<size_t>(k)].interpolation : Interpolation::Cubic);
    }
    track.rotation = mode;
    track.interp = mode == RotationMode::Quaternion ? QuatInterp::Slerp : QuatInterp::Curves;
    track.curves.assign(track.curveCount(), Curve{});
    Vec3 near;
    for (size_t i = 0; i < times.size(); ++i) {
        Quat q = rotations[i];
        if (i > 0 && dot(q, rotations[i - 1]) < 0.0f) q = rotations[i] = {-q.x, -q.y, -q.z, -q.w};
        setRotationKey(track, times[i], q, near, interps[i]);
        if (mode == RotationMode::Euler) near = eulerAt(track, times[i]);
    }
}

Quat sampleRotation(const SourceTrack& t, float time) {
    if (t.rotation == RotationMode::Euler) {
        if (t.curves.size() < 3) return {};
        return eulerToQuat(eulerAt(t, time));
    }
    if (t.curves.size() < 4) return {};
    if (t.interp != QuatInterp::Slerp) return curvesQuat(t, time);
    const std::vector<float> times = keyTimes(t);
    if (times.empty()) return {};
    if (time <= times.front()) return curvesQuat(t, times.front());
    if (time >= times.back()) return curvesQuat(t, times.back());
    size_t i = 0;
    while (i + 2 < times.size() && times[i + 1] <= time) ++i;
    // the rotations around the segment, signs continuous
    auto at = [&](size_t k) { return curvesQuat(t, times[std::min(k, times.size() - 1)]); };
    const Quat q1 = at(i);
    Quat q2 = at(i + 1);
    if (dot(q1, q2) < 0.0f) q2 = {-q2.x, -q2.y, -q2.z, -q2.w};
    const float s = std::clamp((time - times[i]) / std::max(times[i + 1] - times[i], 1e-6f), 0.0f, 1.0f);
    const int k = keyNear(t.curves[0], times[i], 1e-4f);
    const Interpolation interp = k >= 0 ? t.curves[0].keys[static_cast<size_t>(k)].interpolation : Interpolation::Cubic;
    if (interp == Interpolation::Constant) return q1;
    if (interp == Interpolation::Linear) return slerp(q1, q2, s);
    Quat q0 = i > 0 ? at(i - 1) : q1, q3 = at(i + 2);
    if (dot(q0, q1) < 0.0f) q0 = {-q0.x, -q0.y, -q0.z, -q0.w};
    if (dot(q3, q2) < 0.0f) q3 = {-q3.x, -q3.y, -q3.z, -q3.w};
    const Quat c1 = squadControl(q0, q1, q2), c2 = squadControl(q1, q2, q3);
    return normalize(slerpRaw(slerpRaw(q1, q2, s), slerpRaw(c1, c2, s), 2.0f * s * (1.0f - s)));
}

std::vector<float> keyTimes(const SourceTrack& track, float snap) {
    std::vector<float> times;
    for (const Curve& c : track.curves)
        for (const CurveKey& k : c.keys) times.push_back(k.time);
    std::sort(times.begin(), times.end());
    std::vector<float> out;
    for (const float t : times)
        if (out.empty() || t - out.back() > snap) out.push_back(t);
    return out;
}

int moveKeys(ClipSource& clip, const std::vector<int>& tracks, float t0, float t1, float offset) {
    int moved = 0;
    if (offset == 0.0f) return 0;
    for (const int ti : tracks) {
        if (ti < 0 || static_cast<size_t>(ti) >= clip.tracks.size()) continue;
        SourceTrack& t = clip.tracks[static_cast<size_t>(ti)];
        if (t.locked) continue;
        for (Curve& c : t.curves) {
            std::vector<CurveKey> stay, go;
            for (const CurveKey& k : c.keys) (k.time >= t0 - 1e-4f && k.time <= t1 + 1e-4f ? go : stay).push_back(k);
            if (go.empty()) continue;
            for (CurveKey& k : go) {
                k.time = std::max(0.0f, k.time + offset);
                stay.erase(std::remove_if(stay.begin(), stay.end(), [&](const CurveKey& s) { return std::fabs(s.time - k.time) < 1e-4f; }), stay.end());
            }
            moved += static_cast<int>(go.size());
            stay.insert(stay.end(), go.begin(), go.end());
            c.keys = std::move(stay);
            c.sort();
            c.updateTangents();
        }
    }
    return moved;
}

bool characterClip(const ClipSource& clip) {
    if (clip.base.valid() || clip.tracks.empty()) return false;
    return std::all_of(clip.tracks.begin(), clip.tracks.end(), [](const SourceTrack& t) { return t.isBone(); });
}

bool updateRegion(ClipSource& clip, const Skeleton* skeleton) {
    if (clip.region.locked) return false;
    std::vector<std::string> keyed;
    for (const SourceTrack& t : clip.tracks) {
        if (!t.isBone() || t.muted) continue;
        const bool any = std::any_of(t.curves.begin(), t.curves.end(), [](const Curve& c) { return !c.empty(); });
        if (any && std::find(keyed.begin(), keyed.end(), t.bone) == keyed.end()) keyed.push_back(t.bone);
    }
    std::vector<std::string> bones;
    bool whole = keyed.empty();
    if (skeleton && !whole) {
        auto isKeyed = [&](int b) { return std::find(keyed.begin(), keyed.end(), skeleton->bones[static_cast<size_t>(b)].name) != keyed.end(); };
        for (size_t b = 0; b < skeleton->bones.size() && !whole; ++b) {
            if (!isKeyed(static_cast<int>(b))) continue;
            int p = skeleton->bones[b].parent;
            if (p < 0) {
                whole = true;  // the root moves everything
                break;
            }
            bool parentKeyed = false;
            for (; p >= 0 && !parentKeyed; p = skeleton->bones[static_cast<size_t>(p)].parent) parentKeyed = isKeyed(p);
            if (!parentKeyed) bones.push_back(skeleton->bones[b].name);
        }
        // keyed bones the skeleton does not have stay listed (another skeleton's names)
        for (const std::string& k : keyed)
            if (skeleton->find(k) < 0) bones.push_back(k);
    } else if (!whole) {
        bones = keyed;
    }
    if (whole) bones.clear();
    std::sort(bones.begin(), bones.end());
    const bool changed = bones != clip.region.bones || !clip.region.preset.empty() || !clip.region.exclude.empty();
    clip.region.bones = std::move(bones);
    clip.region.preset.clear();
    clip.region.exclude.clear();
    return changed;
}

}  // namespace me::anim
