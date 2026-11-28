#include "me/animation/ClipTools.h"

#include <algorithm>
#include <cmath>

#include "me/animation/AnimationSystem.h"

namespace me::anim {

namespace {

float smoothstep01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

// The frames of a clip with this length and wanted rate (the same formula as compileClip).
uint32_t frameCountFor(float length, float rate) { return std::max<uint32_t>(2, static_cast<uint32_t>(std::ceil(length * rate - 1e-3f)) + 1); }

template <class T>
T channelAt(const std::vector<T>& keys, const ClipFrame& f, T (*mix)(const T&, const T&, float)) {
    if (keys.size() == 1) return keys[0];
    return mix(keys[f.i0], keys[f.i1], f.a);
}
Vec3 mixVec(const Vec3& a, const Vec3& b, float t) { return lerp(a, b, t); }
Quat mixQuat(const Quat& a, const Quat& b, float t) { return nlerp(a, b, t); }

// A layer track's weight at a time: its weight, ramped in after `from` and out before `to`.
float layerWeight(const SourceTrack& t, float time, float length) {
    const float to = t.to < 0.0f ? length : t.to;
    if (time < t.from - 1e-5f || time > to + 1e-5f) return 0.0f;
    float w = t.weight;
    if (t.blend > 0.0f) {
        if (t.from > 0.0f) w *= smoothstep01((time - t.from) / t.blend);
        if (to < length) w *= smoothstep01((to - time) / t.blend);
    }
    return std::clamp(w, 0.0f, 1.0f);
}

void evaluateTrack(const SourceTrack& t, float time, float* v) {
    for (size_t c = 0; c < t.curves.size() && c < 4; ++c)
        v[c] = t.curves[c].empty() ? (t.isBone() && t.channel == BoneChannel::Scale ? 1.0f : (t.rotation == RotationMode::Quaternion && c == 3 ? 1.0f : 0.0f))
                                   : t.curves[c].evaluate(time);
}

Quat trackRotation(const SourceTrack& t, float time) {
    float v[4];
    evaluateTrack(t, time, v);
    if (t.rotation == RotationMode::Euler) return eulerToQuat({v[0], v[1], v[2]});
    const Quat q{v[0], v[1], v[2], v[3]};
    return dot(q, q) > 1e-12f ? normalize(q) : Quat{};
}

}  // namespace

BaseResolver projectBaseResolver() {
    return [](uint64_t model, const std::string& name) -> const AnimationClip* {
        auto set = AnimationAssets::instance().clips(model, ClipLoad::All);  // stays cached: the pointer lives as long as the file
        if (!set || set->clips.empty()) return nullptr;
        return name.empty() ? &set->clips.front() : set->find(name);
    };
}

void makeAdditive(AnimationClip& clip, const AnimationClip* reference, float time) {
    for (AnimationTrack& t : clip.tracks) {
        const AnimationTrack* r = nullptr;
        if (reference)
            for (const AnimationTrack& rt : reference->tracks)
                if (rt.boneHash == t.boneHash) r = &rt;
        const ClipFrame f = reference ? clipFrame(*reference, time, false) : ClipFrame{};
        auto ref = [&](const auto& own, const auto& theirs, auto mix) {
            return r && !theirs.empty() ? channelAt(theirs, f, mix) : own.front();
        };
        if (!t.rotations.empty()) {
            const Quat q0 = normalize(ref(t.rotations, r ? r->rotations : t.rotations, mixQuat));
            for (Quat& q : t.rotations) q = normalize(conjugate(q0) * q);
        }
        if (!t.translations.empty()) {
            const Vec3 p0 = ref(t.translations, r ? r->translations : t.translations, mixVec);
            for (Vec3& p : t.translations) p = p - p0;
        }
        if (!t.scales.empty()) {
            const Vec3 s0 = ref(t.scales, r ? r->scales : t.scales, mixVec);
            for (Vec3& s : t.scales) s = {s0.x != 0 ? s.x / s0.x : 1.0f, s0.y != 0 ? s.y / s0.y : 1.0f, s0.z != 0 ? s.z / s0.z : 1.0f};
        }
    }
    clip.flags |= kClipAdditive;
    clip.rootVelocity = {};  // a change does not move the character
}

namespace {
bool compileLayeredAbsolute(const ClipSource& source, const BaseResolver& resolve, AnimationClip& out, std::string* error);
}

bool compileLayered(const ClipSource& source, const BaseResolver& resolve, AnimationClip& out, std::string* error) {
    if (!compileLayeredAbsolute(source, resolve, out, error)) return false;
    if (!source.additive) return true;
    const AnimationClip* reference = nullptr;
    if (source.additiveReference.valid()) {
        reference = resolve ? resolve(source.additiveReference.model, source.additiveReference.clip) : nullptr;
        if (!reference) {
            if (error)
                *error = "the additive reference '" + source.additiveReference.clip + "' of " + AssetDatabase::idToString(source.additiveReference.model) +
                         " is not there (import it first)";
            return false;
        }
    }
    makeAdditive(out, reference, source.additiveTime);
    return true;
}

namespace {
bool compileLayeredAbsolute(const ClipSource& source, const BaseResolver& resolve, AnimationClip& out, std::string* error) {
    if (!source.base.valid()) return compileClip(source, out, error);
    const AnimationClip* base = resolve ? resolve(source.base.model, source.base.clip) : nullptr;
    if (!base) {
        if (error) *error = "the base clip '" + source.base.clip + "' of " + AssetDatabase::idToString(source.base.model) + " is not there (import the model)";
        return false;
    }
    // the layer's own fields, events and markers: compiled without its bone tracks, over the base's length
    ClipSource fields = source;
    fields.base = {};
    fields.length = base->duration;
    fields.tracks.erase(std::remove_if(fields.tracks.begin(), fields.tracks.end(), [](const SourceTrack& t) { return t.isBone(); }), fields.tracks.end());
    if (!compileClip(fields, out, error)) return false;
    const uint32_t frames = out.frameCount;
    const float rate = out.sampleRate;
    out.rootVelocity = base->rootVelocity;
    // the base, resampled at the layer's rate
    out.tracks.clear();
    for (const AnimationTrack& bt : base->tracks) {
        AnimationTrack t;
        t.bone = bt.bone;
        t.boneHash = bt.boneHash;
        auto resample = [&](const auto& keys, auto& dst, auto mix) {
            if (keys.size() <= 1) {
                dst = keys;
                return;
            }
            dst.resize(frames);
            for (uint32_t f = 0; f < frames; ++f) dst[f] = channelAt(keys, clipFrame(*base, static_cast<float>(f) / rate, false), mix);
        };
        resample(bt.translations, t.translations, mixVec);
        resample(bt.rotations, t.rotations, mixQuat);
        resample(bt.scales, t.scales, mixVec);
        out.tracks.push_back(std::move(t));
    }
    // the layer's bone tracks over it
    for (const SourceTrack& lt : source.tracks) {
        if (!lt.isBone() || lt.muted) continue;
        auto it = std::find_if(out.tracks.begin(), out.tracks.end(), [&](const AnimationTrack& t) { return t.bone == lt.bone; });
        if (it == out.tracks.end()) {  // a bone the base does not move: the layer sets it (its rest pose is not known here)
            AnimationTrack t;
            t.bone = lt.bone;
            t.boneHash = nameHash(lt.bone);
            out.tracks.push_back(std::move(t));
            it = out.tracks.end() - 1;
        }
        AnimationTrack& t = *it;
        const bool hasBase = lt.channel == BoneChannel::Rotation ? !t.rotations.empty() : lt.channel == BoneChannel::Position ? !t.translations.empty() : !t.scales.empty();
        const bool additive = lt.mode == LayerMode::Additive && hasBase;
        auto expand = [&](auto& keys, auto fill) {
            if (keys.empty()) keys.assign(frames, fill);
            else if (keys.size() == 1) keys.assign(frames, keys[0]);
        };
        for (uint32_t f = 0; f < frames; ++f) {
            const float time = static_cast<float>(f) / rate;
            const float w = layerWeight(lt, time, base->duration);
            if (lt.channel == BoneChannel::Rotation) {
                expand(t.rotations, Quat{});
                const Quat q = trackRotation(lt, time);
                t.rotations[f] = additive ? normalize(t.rotations[f] * slerp(Quat{}, q, w)) : nlerp(t.rotations[f], q, hasBase ? w : 1.0f);
            } else {
                std::vector<Vec3>& keys = lt.channel == BoneChannel::Position ? t.translations : t.scales;
                expand(keys, lt.channel == BoneChannel::Scale ? Vec3{1, 1, 1} : Vec3{});
                float v[3];
                evaluateTrack(lt, time, v);
                const Vec3 value{v[0], v[1], v[2]};
                if (!additive) keys[f] = lerp(keys[f], value, hasBase ? w : 1.0f);
                else if (lt.channel == BoneChannel::Position) keys[f] = keys[f] + value * w;
                else keys[f] = {keys[f].x * (1 + (value.x - 1) * w), keys[f].y * (1 + (value.y - 1) * w), keys[f].z * (1 + (value.z - 1) * w)};
            }
        }
        // sign continuity of rotations (nlerp in playback must not take the long way)
        for (uint32_t f = 1; f < t.rotations.size(); ++f)
            if (dot(t.rotations[f], t.rotations[f - 1]) < 0.0f) t.rotations[f] = {-t.rotations[f].x, -t.rotations[f].y, -t.rotations[f].z, -t.rotations[f].w};
    }
    return true;
}
}  // namespace

ClipSource sourceFromClip(const AnimationClip& clip) {
    ClipSource s;
    s.name = clip.name;
    s.length = clip.duration > 0.0f ? clip.duration : 1.0f;
    s.sampleRate = clip.sampleRate > 45.0f ? 60.0f : 30.0f;
    s.loop = clip.loops();
    s.additive = (clip.flags & kClipAdditive) != 0;
    s.restoreAfter = (clip.flags & kClipRestoreAfter) != 0;
    s.eventWeight = clip.eventWeight;
    s.rootVelocity = clip.rootVelocity;
    s.events = clip.events;
    s.markers = clip.markers;
    auto timeOf = [&](size_t f) { return std::min(static_cast<float>(f) / clip.sampleRate, s.length); };
    auto addVec = [&](const AnimationTrack& t, const std::vector<Vec3>& keys, BoneChannel channel) {
        if (keys.empty()) return;
        SourceTrack st;
        st.bone = t.bone;
        st.channel = channel;
        st.curves.resize(3);
        for (size_t f = 0; f < keys.size(); ++f) {
            const float v[3] = {keys[f].x, keys[f].y, keys[f].z};
            for (int c = 0; c < 3; ++c) {
                CurveKey k;
                k.time = keys.size() == 1 ? 0.0f : timeOf(f);
                k.value = v[c];
                k.tangent = TangentMode::Auto;
                st.curves[static_cast<size_t>(c)].keys.push_back(k);
            }
        }
        for (Curve& c : st.curves) c.updateTangents();
        s.tracks.push_back(std::move(st));
    };
    for (const AnimationTrack& t : clip.tracks) {
        addVec(t, t.translations, BoneChannel::Position);
        if (!t.rotations.empty()) {
            SourceTrack st;
            st.bone = t.bone;
            st.channel = BoneChannel::Rotation;
            st.curves.resize(3);
            Vec3 previous{};
            for (size_t f = 0; f < t.rotations.size(); ++f) {
                const Vec3 e = quatToEuler(t.rotations[f], previous);
                previous = e;
                const float v[3] = {e.x, e.y, e.z};
                for (int c = 0; c < 3; ++c) {
                    CurveKey k;
                    k.time = t.rotations.size() == 1 ? 0.0f : timeOf(f);
                    k.value = v[c];
                    k.tangent = TangentMode::Auto;
                    st.curves[static_cast<size_t>(c)].keys.push_back(k);
                }
            }
            for (Curve& c : st.curves) c.updateTangents();
            s.tracks.push_back(std::move(st));
        }
        addVec(t, t.scales, BoneChannel::Scale);
    }
    for (const PropertyTrack& p : clip.properties) {
        SourceTrack st;
        st.target = p.target;
        st.label = p.label;
        st.component = p.component;
        st.field = p.field;
        st.axis = p.axis;
        st.side = p.side;
        st.type = p.type;
        st.curves.resize(st.curveCount());
        if (steppedType(p.type)) {
            for (size_t k = 0; k < p.stepTimes.size(); ++k) {
                CurveKey key;
                key.time = p.stepTimes[k];
                key.interpolation = Interpolation::Constant;
                if (p.type == PropertyType::Asset) key.asset = p.stepValues[k];
                else if (p.type == PropertyType::Int) key.value = static_cast<float>(static_cast<int64_t>(p.stepValues[k]));
                else key.value = static_cast<float>(p.stepValues[k]);
                st.curves[0].keys.push_back(key);
            }
        } else {
            const uint32_t n = floatsOf(p.type);
            const size_t frames = p.samples.size() / n;
            Vec3 previous{};
            for (size_t f = 0; f < frames; ++f) {
                float v[4];
                for (uint32_t c = 0; c < n; ++c) v[c] = p.samples[f * n + c];
                if (p.type == PropertyType::Quat) {
                    const Vec3 e = quatToEuler(Quat{v[0], v[1], v[2], v[3]}, previous);
                    previous = e;
                    v[0] = e.x, v[1] = e.y, v[2] = e.z;
                }
                for (size_t c = 0; c < st.curves.size(); ++c) {
                    CurveKey k;
                    k.time = frames == 1 ? 0.0f : timeOf(f);
                    k.value = v[c];
                    k.tangent = TangentMode::Auto;
                    st.curves[c].keys.push_back(k);
                }
            }
            for (Curve& c : st.curves) c.updateTangents();
        }
        s.tracks.push_back(std::move(st));
    }
    return s;
}

// ------------------------------------------------------------------ key reduction

size_t reduceCurve(Curve& curve, float tolerance, float step, float* maxError) {
    if (maxError) *maxError = 0.0f;
    if (curve.keys.size() <= 2) return curve.keys.size();
    // the curve as it is, sampled: what the reduced one must stay close to
    const float t0 = curve.keys.front().time, t1 = curve.keys.back().time;
    std::vector<float> times, values;
    for (float t = t0; t < t1 + step * 0.5f; t += step) times.push_back(std::min(t, t1)), values.push_back(curve.evaluate(std::min(t, t1)));
    for (const CurveKey& k : curve.keys) times.push_back(k.time), values.push_back(k.value);
    const Curve original = curve;
    Curve reduced;
    auto add = [&](size_t index) {
        CurveKey k = original.keys[index];
        k.tangent = TangentMode::Auto;  // smooth through what is kept
        if (k.interpolation == Interpolation::Cubic || index + 1 == original.keys.size()) k.interpolation = Interpolation::Cubic;
        const auto at = std::upper_bound(reduced.keys.begin(), reduced.keys.end(), k.time, [](float t, const CurveKey& x) { return t < x.time; });
        reduced.keys.insert(at, k);
        reduced.updateTangents();
    };
    add(0);
    add(original.keys.size() - 1);
    // constant curve: the ends are enough
    float worst = 0.0f;
    for (int guard = 0; guard < 100000; ++guard) {
        worst = 0.0f;
        float worstTime = 0.0f;
        for (size_t i = 0; i < times.size(); ++i) {
            const float e = std::fabs(reduced.evaluate(times[i]) - values[i]);
            if (e > worst) worst = e, worstTime = times[i];
        }
        if (worst <= tolerance) break;
        // the original key nearest to the worst place that is not kept yet
        size_t best = SIZE_MAX;
        float bestD = 1e30f;
        for (size_t k = 0; k < original.keys.size(); ++k) {
            const float d = std::fabs(original.keys[k].time - worstTime);
            if (d >= bestD) continue;
            const bool kept = std::any_of(reduced.keys.begin(), reduced.keys.end(), [&](const CurveKey& x) { return std::fabs(x.time - original.keys[k].time) < 1e-6f; });
            if (!kept) bestD = d, best = k;
        }
        if (best == SIZE_MAX) break;  // every key kept: as close as it gets
        add(best);
    }
    if (maxError) *maxError = worst;
    if (reduced.keys.size() < curve.keys.size()) curve = std::move(reduced);
    return curve.keys.size();
}

ReduceResult reduceKeys(ClipSource& clip, const ReduceSettings& settings, const std::vector<int>& tracks) {
    ReduceResult r;
    const float step = 0.5f / std::max(clip.sampleRate, 1.0f);  // checked at half frames
    for (size_t i = 0; i < clip.tracks.size(); ++i) {
        if (!tracks.empty() && std::find(tracks.begin(), tracks.end(), static_cast<int>(i)) == tracks.end()) continue;
        SourceTrack& t = clip.tracks[i];
        if (t.locked || (!t.isBone() && steppedType(t.type))) continue;
        const bool angle = t.isRotation() && t.rotation == RotationMode::Euler;
        const bool position = (t.isBone() && t.channel == BoneChannel::Position) || (!t.isBone() && (t.type == PropertyType::Vec3 || t.type == PropertyType::Axis));
        const float tolerance = angle ? settings.angleTolerance : position ? settings.positionTolerance : settings.valueTolerance;
        for (Curve& c : t.curves) {
            r.keysBefore += c.keys.size();
            float error = 0.0f;
            r.keysAfter += reduceCurve(c, tolerance, step, &error);
            float& worst = angle ? r.maxAngleError : position ? r.maxPositionError : r.maxValueError;
            worst = std::max(worst, error);
        }
    }
    return r;
}

// ------------------------------------------------------------------ smoothing

void smoothKeys(ClipSource& clip, const std::vector<int>& tracks, float strength, int radius, float t0, float t1) {
    strength = std::clamp(strength, 0.0f, 1.0f);
    radius = std::max(radius, 1);
    for (size_t i = 0; i < clip.tracks.size(); ++i) {
        if (!tracks.empty() && std::find(tracks.begin(), tracks.end(), static_cast<int>(i)) == tracks.end()) continue;
        SourceTrack& t = clip.tracks[i];
        if (t.locked || (!t.isBone() && steppedType(t.type))) continue;
        for (Curve& c : t.curves) {
            const std::vector<CurveKey> before = c.keys;
            const int n = static_cast<int>(before.size());
            for (int k = 0; k < n; ++k) {
                if (before[static_cast<size_t>(k)].time < t0 || before[static_cast<size_t>(k)].time > t1) continue;
                float sum = 0.0f, weight = 0.0f;
                for (int j = std::max(0, k - radius); j <= std::min(n - 1, k + radius); ++j) {
                    const float w = 1.0f - static_cast<float>(std::abs(j - k)) / static_cast<float>(radius + 1);  // a tent
                    sum += before[static_cast<size_t>(j)].value * w;
                    weight += w;
                }
                c.keys[static_cast<size_t>(k)].value = before[static_cast<size_t>(k)].value * (1.0f - strength) + sum / weight * strength;
            }
            c.updateTangents();
        }
    }
}

// ------------------------------------------------------------------ loop repair

void fixLoop(ClipSource& clip, int frames) {
    const float L = clip.length;
    const float window = std::clamp(static_cast<float>(std::max(frames, 1)) / std::max(clip.sampleRate, 1.0f), 1e-3f, L * 0.5f);
    for (SourceTrack& t : clip.tracks) {
        if (t.locked || (!t.isBone() && steppedType(t.type))) continue;
        const bool angles = t.isRotation() && t.rotation == RotationMode::Euler;
        for (Curve& c : t.curves) {
            if (c.keys.size() < 2) continue;
            const float start = c.evaluate(0.0f), end = c.evaluate(L);
            float delta = end - start;
            if (angles) delta -= 360.0f * std::round(delta / 360.0f);  // a whole turn is already a loop
            // anchor the correction: a key where it begins and one at the end
            c.setKey(L - window, c.evaluate(L - window));
            c.setKey(L, end);
            for (CurveKey& k : c.keys)
                if (k.time > L - window + 1e-5f) k.value -= delta * smoothstep01((k.time - (L - window)) / window);
            // the same slope where the end meets the start: both ends get the mean of the two
            c.updateTangents();
            CurveKey& first = c.keys.front();
            CurveKey& last = c.keys.back();
            const float dt0 = c.keys.size() > 1 ? c.keys[1].time - first.time : 1.0f;
            const float dt1 = c.keys.size() > 1 ? last.time - c.keys[c.keys.size() - 2].time : 1.0f;
            const float s0 = dt0 > 1e-6f ? (c.keys[1].value - first.value) / dt0 : 0.0f;
            const float s1 = dt1 > 1e-6f ? (last.value - c.keys[c.keys.size() - 2].value) / dt1 : 0.0f;
            const float slope = 0.5f * (s0 + s1);
            first.tangent = last.tangent = TangentMode::Free;
            first.inTangent = first.outTangent = slope;
            last.inTangent = last.outTangent = slope;
        }
    }
    clip.loop = true;
}

// ------------------------------------------------------------------ time

void trimClip(ClipSource& clip, float t0, float t1) {
    t0 = std::clamp(t0, 0.0f, clip.length);
    t1 = std::clamp(t1, t0 + 1e-3f, std::max(clip.length, t0 + 1e-3f));
    for (SourceTrack& t : clip.tracks)
        for (Curve& c : t.curves) {
            if (c.keys.empty()) continue;
            const float v0 = c.evaluate(t0), v1 = c.evaluate(t1);
            const int k0 = c.keyAt(t0), k1 = c.keyAt(t1);
            const uint64_t a0 = k0 >= 0 ? c.keys[static_cast<size_t>(k0)].asset : 0, a1 = k1 >= 0 ? c.keys[static_cast<size_t>(k1)].asset : 0;
            c.setKey(t0, v0);
            c.setKey(t1, v1);
            c.keys[static_cast<size_t>(c.keyAt(t0))].asset = a0;
            c.keys[static_cast<size_t>(c.keyAt(t1))].asset = a1;
            c.keys.erase(std::remove_if(c.keys.begin(), c.keys.end(), [&](const CurveKey& k) { return k.time < t0 - 1e-5f || k.time > t1 + 1e-5f; }), c.keys.end());
            for (CurveKey& k : c.keys) k.time = std::max(0.0f, k.time - t0);
            c.updateTangents();
        }
    auto keep = [&](float time) { return time >= t0 - 1e-5f && time <= t1 + 1e-5f; };
    clip.events.erase(std::remove_if(clip.events.begin(), clip.events.end(), [&](const ClipEvent& e) { return !keep(e.time); }), clip.events.end());
    for (ClipEvent& e : clip.events) e.time = std::max(0.0f, e.time - t0);
    clip.markers.erase(std::remove_if(clip.markers.begin(), clip.markers.end(), [&](const ClipMarker& m) { return !keep(m.time); }), clip.markers.end());
    for (ClipMarker& m : clip.markers) m.time = std::max(0.0f, m.time - t0);
    clip.length = t1 - t0;
}

void retimeRange(ClipSource& clip, float t0, float t1, float factor) {
    factor = std::max(factor, 0.01f);
    t0 = std::clamp(t0, 0.0f, clip.length);
    t1 = std::clamp(t1, t0, clip.length);
    const float span = t1 - t0, newSpan = span / factor;
    auto remap = [&](float t) {
        if (t <= t0) return t;
        if (t >= t1) return t - span + newSpan;
        return t0 + (t - t0) / factor;
    };
    for (SourceTrack& t : clip.tracks)
        for (Curve& c : t.curves) {
            for (CurveKey& k : c.keys) {
                const bool inside = k.time > t0 && k.time < t1;
                k.time = remap(k.time);
                if (inside) k.inTangent *= factor, k.outTangent *= factor;
            }
            c.updateTangents();
        }
    for (ClipEvent& e : clip.events) e.time = remap(e.time);
    for (ClipMarker& m : clip.markers) m.time = remap(m.time);
    clip.length = clip.length - span + newSpan;
}

// ------------------------------------------------------------------ foot contacts

int findFootBone(const Skeleton& skeleton, bool left) {
    int best = -1, bestScore = 0;
    for (size_t i = 0; i < skeleton.bones.size(); ++i) {
        std::string n = skeleton.bones[i].name;
        for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const bool isLeft = n.find("left") != std::string::npos || n.ends_with("_l") || n.ends_with(".l") || n.ends_with(" l") || n.starts_with("l_") ||
                            n.find("_l_") != std::string::npos;
        const bool isRight = n.find("right") != std::string::npos || n.ends_with("_r") || n.ends_with(".r") || n.ends_with(" r") || n.starts_with("r_") ||
                             n.find("_r_") != std::string::npos;
        if ((left && !isLeft) || (!left && !isRight)) continue;
        int score = 0;
        if (n.find("foot") != std::string::npos) score = 3;
        else if (n.find("ankle") != std::string::npos) score = 2;
        else if (n.find("toe") != std::string::npos) score = 1;
        if (score > bestScore) bestScore = score, best = static_cast<int>(i);
    }
    return best;
}

FootResult detectFootContacts(ClipSource& clip, const AnimationClip& compiled, const Skeleton& skeleton, const FootSettings& settings) {
    FootResult r;
    const int left = settings.leftBone.empty() ? findFootBone(skeleton, true) : skeleton.find(settings.leftBone);
    const int right = settings.rightBone.empty() ? findFootBone(skeleton, false) : skeleton.find(settings.rightBone);
    if (left >= 0) r.leftBone = skeleton.bones[static_cast<size_t>(left)].name;
    if (right >= 0) r.rightBone = skeleton.bones[static_cast<size_t>(right)].name;
    const std::vector<int> map = mapTracks(compiled, skeleton);
    const uint32_t frames = compiled.frameCount;
    std::vector<Vec3> lp(frames), rp(frames);
    std::vector<BoneTransform> pose;
    std::vector<Mat34> model;
    for (uint32_t f = 0; f < frames; ++f) {
        sampleClip(compiled, map, skeleton, static_cast<float>(f) / compiled.sampleRate, false, pose);
        localToModel(skeleton, pose, model);
        if (left >= 0) lp[f] = model[static_cast<size_t>(left)].translation();
        if (right >= 0) rp[f] = model[static_cast<size_t>(right)].translation();
    }
    clip.markers.erase(std::remove_if(clip.markers.begin(), clip.markers.end(), [](const ClipMarker& m) { return m.name == "FootL" || m.name == "FootR"; }),
                       clip.markers.end());
    if (!settings.eventName.empty())
        clip.events.erase(std::remove_if(clip.events.begin(), clip.events.end(), [&](const ClipEvent& e) { return e.name == settings.eventName && !e.server; }),
                          clip.events.end());
    auto scan = [&](const std::vector<Vec3>& p, const char* marker, int& count) {
        float low = 1e30f;
        for (const Vec3& v : p) low = std::min(low, v.y);
        bool down = false;
        for (uint32_t f = 0; f < frames; ++f) {
            const uint32_t a = f > 0 ? f - 1 : f, b = std::min(f + 1, frames - 1);
            const float dt = static_cast<float>(b - a) / compiled.sampleRate;
            const float dx = p[b].x - p[a].x, dz = p[b].z - p[a].z;
            const float speed = dt > 0.0f ? std::sqrt(dx * dx + dz * dz) / dt : 0.0f;
            const bool now = p[f].y <= low + settings.heightTolerance && speed <= settings.speedThreshold;
            if (now && !down) {  // a contact begins
                const float t = static_cast<float>(f) / compiled.sampleRate;
                ClipMarker m;
                m.time = t;
                m.name = marker;
                m.nameHash = nameHash(m.name);
                clip.markers.push_back(m);
                if (!settings.eventName.empty()) {
                    ClipEvent e;
                    e.time = t;
                    e.name = settings.eventName;
                    e.nameHash = nameHash(e.name);
                    e.server = false;  // cosmetic: footsteps are for each client
                    e.text = marker;
                    clip.events.push_back(e);
                }
                ++count;
            }
            down = now;
        }
    };
    if (left >= 0) scan(lp, "FootL", r.left);
    if (right >= 0) scan(rp, "FootR", r.right);
    std::stable_sort(clip.markers.begin(), clip.markers.end(), [](const ClipMarker& a, const ClipMarker& b) { return a.time < b.time; });
    std::stable_sort(clip.events.begin(), clip.events.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.time < b.time; });
    return r;
}

}  // namespace me::anim
