#include "me/core/Curve.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/core/Hash.h"

namespace me {

using nlohmann::json;

namespace {

const char* const kInterpolations[] = {"constant", "linear", "cubic"};
const char* const kTangents[] = {"clamped", "auto", "free", "broken"};
const char* const kWraps[] = {"hold", "loop", "pingPong", "extend"};
constexpr float kThird = 1.0f / 3.0f;

template <size_t N>
int indexOf(const json& j, const char* key, const char* const (&names)[N], int fallback) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return fallback;
    const std::string& s = it->get_ref<const std::string&>();
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<int>(i);
    return fallback;
}

float number(const json& j, const char* key, float fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    if (it->is_boolean()) return it->get<bool>() ? 1.0f : 0.0f;
    return it->is_number() ? it->get<float>() : fallback;
}

bool byHand(CurveTangent t) { return t == CurveTangent::Free || t == CurveTangent::Broken; }
bool weighted(float w) { return std::fabs(w - kThird) > 1e-4f; }

// The Bézier parameter u at the share s (0..1) of the segment: the time axis is a Bézier too (0, w0, 1 - w1, 1).
float parameterAt(float w0, float w1, float s) {
    if (!weighted(w0) && !weighted(w1)) return s;
    const float x1 = w0, x2 = 1.0f - w1;
    float u = s, lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 8; ++i) {  // Newton, kept inside a shrinking bracket
        const float m = 1.0f - u;
        const float fx = 3 * m * m * u * x1 + 3 * m * u * u * x2 + u * u * u - s;
        if (std::fabs(fx) < 1e-6f) break;
        if (fx > 0) hi = u;
        else lo = u;
        const float d = 3 * m * m * x1 + 6 * m * u * (x2 - x1) + 3 * u * u * (1.0f - x2);
        float next = d > 1e-6f ? u - fx / d : (lo + hi) * 0.5f;
        if (next <= lo || next >= hi) next = (lo + hi) * 0.5f;
        u = next;
    }
    return u;
}

// The cubic Bézier between two keys at the share s (0..1) of the segment.
float cubicSegment(const CurveKey& k0, const CurveKey& k1, float s) {
    const float dt = k1.time - k0.time;
    const float w0 = std::clamp(k0.outWeight, 0.0f, 1.0f), w1 = std::clamp(k1.inWeight, 0.0f, 1.0f);
    const float y0 = k0.value, y1 = k0.value + k0.outTangent * w0 * dt, y2 = k1.value - k1.inTangent * w1 * dt, y3 = k1.value;
    const float u = parameterAt(w0, w1, s), m = 1.0f - u;
    return m * m * m * y0 + 3 * m * m * u * y1 + 3 * m * u * u * y2 + u * u * u * y3;
}

float cubicSlope(const CurveKey& k0, const CurveKey& k1, float s) {
    const float dt = k1.time - k0.time;
    const float w0 = std::clamp(k0.outWeight, 0.0f, 1.0f), w1 = std::clamp(k1.inWeight, 0.0f, 1.0f);
    const float y0 = k0.value, y1 = k0.value + k0.outTangent * w0 * dt, y2 = k1.value - k1.inTangent * w1 * dt, y3 = k1.value;
    const float u = parameterAt(w0, w1, s), m = 1.0f - u;
    const float dy = 3 * m * m * (y1 - y0) + 6 * m * u * (y2 - y1) + 3 * u * u * (y3 - y2);
    const float dx = 3 * m * m * w0 + 6 * m * u * (1.0f - w1 - w0) + 3 * u * u * w1;
    return dx > 1e-6f ? dy / (dx * dt) : 0.0f;
}

// The segment a time lies in (between the first and the last key): the index of its first key.
size_t segmentAt(const std::vector<CurveKey>& keys, float time) {
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const CurveKey& k) { return t < k.time; });
    return static_cast<size_t>(it - keys.begin()) - 1;
}

// The slope a segment has at its first (end = false) or last key.
float endSlope(const CurveKey& k0, const CurveKey& k1, bool end) {
    const float dt = k1.time - k0.time;
    if (dt <= 0.0f || k0.interpolation == CurveInterpolation::Constant) return 0.0f;
    if (k0.interpolation == CurveInterpolation::Linear) return (k1.value - k0.value) / dt;
    return end ? k1.inTangent : k0.outTangent;
}

// A time outside the keys taken into them. False: the value there is `value` with `slope` (Hold, Extend).
bool wrapTime(const Curve& c, float& time, bool& backwards, float& value, float& slope) {
    const CurveKey &first = c.keys.front(), &last = c.keys.back();
    const bool isBefore = time <= first.time;
    if (!isBefore && time < last.time) return true;  // (not a number: as after the last key)
    const CurveKey& end = isBefore ? first : last;
    const CurveWrap wrap = isBefore ? c.before : c.after;
    const float span = last.time - first.time;
    value = end.value;
    slope = 0.0f;
    if (!(span > 0.0f) || !std::isfinite(time) || (wrap == CurveWrap::Hold && time != end.time)) return false;
    if (wrap == CurveWrap::Extend || time == end.time) {
        const size_t n = c.keys.size();
        slope = isBefore ? endSlope(c.keys[0], c.keys[1], false) : endSlope(c.keys[n - 2], c.keys[n - 1], true);
        value += slope * (time - end.time);
        return false;
    }
    float along = std::fmod(time - first.time, wrap == CurveWrap::PingPong ? 2.0f * span : span);
    if (along < 0.0f) along += wrap == CurveWrap::PingPong ? 2.0f * span : span;
    if (along > span) {
        along = 2.0f * span - along;
        backwards = true;
    }
    time = std::clamp(first.time + along, first.time, last.time);
    if (time >= last.time) {  // (rounding)
        value = last.value;
        return false;
    }
    return true;
}

}  // namespace

const char* curveInterpolationName(CurveInterpolation i) { return kInterpolations[static_cast<size_t>(i)]; }
const char* curveTangentName(CurveTangent t) { return kTangents[static_cast<size_t>(t)]; }
const char* curveWrapName(CurveWrap w) { return kWraps[static_cast<size_t>(w)]; }

float Curve::evaluate(float time) const {
    size_t segment = keys.size();
    return evaluate(time, segment);
}

float Curve::evaluate(float time, size_t& segment) const {
    if (keys.empty()) return 0.0f;
    bool backwards = false;
    float value, slope;
    if (!wrapTime(*this, time, backwards, value, slope)) return value;
    if (segment + 1 >= keys.size() || time < keys[segment].time || time >= keys[segment + 1].time) segment = segmentAt(keys, time);
    const CurveKey &k0 = keys[segment], &k1 = keys[segment + 1];
    const float dt = k1.time - k0.time;
    if (dt <= 0.0f) return k1.value;
    const float s = (time - k0.time) / dt;
    switch (k0.interpolation) {
        case CurveInterpolation::Constant: return k0.value;
        case CurveInterpolation::Linear: return k0.value + (k1.value - k0.value) * s;
        case CurveInterpolation::Cubic:
        default: return cubicSegment(k0, k1, s);
    }
}

float Curve::slope(float time) const {
    if (keys.size() < 2) return 0.0f;
    bool backwards = false;
    float value, slope;
    if (!wrapTime(*this, time, backwards, value, slope)) return slope;
    const size_t i = segmentAt(keys, time);
    const CurveKey &k0 = keys[i], &k1 = keys[i + 1];
    const float dt = k1.time - k0.time;
    if (dt <= 0.0f || k0.interpolation == CurveInterpolation::Constant) return 0.0f;
    const float there = k0.interpolation == CurveInterpolation::Linear ? (k1.value - k0.value) / dt : cubicSlope(k0, k1, (time - k0.time) / dt);
    return backwards ? -there : there;
}

int Curve::keyAt(float time) const {
    int k = -1;
    for (size_t i = 0; i < keys.size() && keys[i].time <= time + 1e-6f; ++i) k = static_cast<int>(i);
    return keys.empty() ? -1 : std::max(k, 0);
}

void Curve::updateTangents() {
    const size_t n = keys.size();
    for (size_t i = 0; i < n; ++i) {
        CurveKey& k = keys[i];
        if (byHand(k.tangent)) continue;
        k.inWeight = k.outWeight = kThird;
        float slope = 0.0f;
        if (n >= 2) {
            const bool first = i == 0, last = i + 1 == n;
            auto secant = [&](size_t a, size_t b) {
                const float dt = keys[b].time - keys[a].time;
                return dt > 1e-6f ? (keys[b].value - keys[a].value) / dt : 0.0f;
            };
            if (first || last) {
                slope = k.tangent == CurveTangent::Auto ? (first ? secant(0, 1) : secant(n - 2, n - 1)) : 0.0f;
            } else {
                const float prev = secant(i - 1, i), next = secant(i, i + 1), across = secant(i - 1, i + 1);
                if (k.tangent == CurveTangent::Auto) {
                    slope = across;
                } else if (prev * next > 0.0f) {  // clamped: monotone through the key, never past its neighbours
                    slope = std::copysign(std::min(std::fabs(across), 3.0f * std::min(std::fabs(prev), std::fabs(next))), across);
                }
            }
        }
        k.inTangent = k.outTangent = slope;
    }
}

int Curve::setKey(float time, float value, float snap) {
    for (size_t i = 0; i < keys.size(); ++i)
        if (std::fabs(keys[i].time - time) <= snap) {
            keys[i].value = value;
            updateTangents();
            return static_cast<int>(i);
        }
    CurveKey k;
    k.time = time;
    k.value = value;
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const CurveKey& o) { return t < o.time; });
    const int index = static_cast<int>(it - keys.begin());
    // a new key inside a held or straight segment keeps it so
    if (index > 0) k.interpolation = keys[static_cast<size_t>(index - 1)].interpolation;
    keys.insert(it, k);
    updateTangents();
    return index;
}

void Curve::sort() {
    std::stable_sort(keys.begin(), keys.end(), [](const CurveKey& a, const CurveKey& b) { return a.time < b.time; });
}

int Curve::insertKey(float time) {
    for (size_t i = 0; i < keys.size(); ++i)
        if (std::fabs(keys[i].time - time) <= 1e-4f) return static_cast<int>(i);
    if (keys.size() < 2 || time < keys.front().time || time > keys.back().time) return setKey(time, evaluate(time));
    const size_t i = segmentAt(keys, time);
    CurveKey &k0 = keys[i], &k1 = keys[i + 1];
    CurveKey k;
    k.time = time;
    k.value = evaluate(time);
    k.interpolation = k0.interpolation;
    if (k0.interpolation == CurveInterpolation::Cubic) {  // the Bézier cut in two at u (de Casteljau), both axes
        const float dt = k1.time - k0.time, w0 = std::clamp(k0.outWeight, 0.0f, 1.0f), w1 = std::clamp(k1.inWeight, 0.0f, 1.0f);
        const float u = parameterAt(w0, w1, (time - k0.time) / dt);
        k.inTangent = k.outTangent = slope(time);
        k.tangent = CurveTangent::Free;
        const auto mix = [u](float a, float b) { return a + (b - a) * u; };
        const float a = mix(0, w0), b = mix(w0, 1 - w1), c = mix(1 - w1, 1), ab = mix(a, b), bc = mix(b, c), at = mix(ab, bc);
        k.inWeight = at > 1e-6f ? (at - ab) / at : kThird;
        k.outWeight = at < 1.0f - 1e-6f ? (bc - at) / (1 - at) : kThird;
        k0.outWeight = at > 1e-6f ? a / at : kThird;
        k1.inWeight = at < 1.0f - 1e-6f ? (1 - c) / (1 - at) : kThird;
    }
    // the neighbours keep the tangents they have where a cubic segment uses them: they no longer follow from the keys around them
    const auto used = [this](size_t key) {
        return keys[key].interpolation == CurveInterpolation::Cubic || (key > 0 && keys[key - 1].interpolation == CurveInterpolation::Cubic);
    };
    for (const size_t n : {i, i + 1})
        if (used(n) && !byHand(keys[n].tangent)) keys[n].tangent = CurveTangent::Free;
    keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(i) + 1, k);
    updateTangents();
    return static_cast<int>(i) + 1;
}

Curve Curve::lines(const std::vector<std::pair<float, float>>& points) {
    Curve c;
    for (const auto& [x, y] : points) {
        CurveKey k;
        k.time = x;
        k.value = y;
        k.interpolation = CurveInterpolation::Linear;
        c.keys.push_back(k);
    }
    tidyCurve(c);
    return c;
}

Curve Curve::eased(const std::vector<std::pair<float, float>>& points) {
    Curve c = lines(points);
    for (CurveKey& k : c.keys) {
        k.interpolation = CurveInterpolation::Cubic;
        k.tangent = CurveTangent::Free;
        k.inTangent = k.outTangent = 0.0f;
    }
    return c;
}

void tidyCurve(Curve& curve) {
    const auto finite = [](float& v, float fallback) {
        if (!std::isfinite(v)) v = fallback;
        if (v == 0.0f) v = 0.0f;  // -0 and 0 are one curve
    };
    for (CurveKey& k : curve.keys) {
        finite(k.time, 0.0f), finite(k.value, 0.0f), finite(k.inTangent, 0.0f), finite(k.outTangent, 0.0f);
        finite(k.inWeight, kThird), finite(k.outWeight, kThird);
        k.inWeight = std::clamp(k.inWeight, 0.0f, 1.0f);
        k.outWeight = std::clamp(k.outWeight, 0.0f, 1.0f);
        if (k.interpolation > CurveInterpolation::Cubic) k.interpolation = CurveInterpolation::Cubic;
        if (k.tangent > CurveTangent::Broken) k.tangent = CurveTangent::Clamped;
    }
    if (curve.before > CurveWrap::Extend) curve.before = CurveWrap::Hold;
    if (curve.after > CurveWrap::Extend) curve.after = CurveWrap::Hold;
    curve.sort();
    curve.updateTangents();
}

// ------------------------------------------------------------------ JSON

json curveKeyToJson(const CurveKey& k) {
    json j{{"t", k.time}, {"v", k.value}};
    if (k.interpolation != CurveInterpolation::Cubic) j["interp"] = curveInterpolationName(k.interpolation);
    if (k.tangent != CurveTangent::Clamped) j["tangent"] = curveTangentName(k.tangent);
    if (byHand(k.tangent)) {
        j["in"] = k.inTangent;
        j["out"] = k.outTangent;
    }
    if (weighted(k.inWeight)) j["inWeight"] = k.inWeight;
    if (weighted(k.outWeight)) j["outWeight"] = k.outWeight;
    return j;
}

CurveKey curveKeyFromJson(const json& j) {
    CurveKey k;
    if (j.is_array()) {  // [x, y]
        k.interpolation = CurveInterpolation::Linear;
        if (j.size() > 0 && j[0].is_number()) k.time = j[0].get<float>();
        if (j.size() > 1 && j[1].is_number()) k.value = j[1].get<float>();
        return k;
    }
    if (!j.is_object()) return k;
    k.time = number(j, "t", 0.0f);
    k.value = number(j, "v", 0.0f);
    k.interpolation = static_cast<CurveInterpolation>(indexOf(j, "interp", kInterpolations, 2));
    k.tangent = static_cast<CurveTangent>(indexOf(j, "tangent", kTangents, 0));
    k.inTangent = number(j, "in", 0.0f);
    k.outTangent = number(j, "out", 0.0f);
    k.inWeight = number(j, "inWeight", kThird);
    k.outWeight = number(j, "outWeight", kThird);
    return k;
}

json curveToJson(const Curve& curve) {
    const bool lines = std::all_of(curve.keys.begin(), curve.keys.end(), [](const CurveKey& k) {
        return k.interpolation == CurveInterpolation::Linear && k.tangent == CurveTangent::Clamped;
    });
    json keys = json::array();
    for (const CurveKey& k : curve.keys) keys.push_back(lines ? json::array({k.time, k.value}) : curveKeyToJson(k));
    if (curve.before == CurveWrap::Hold && curve.after == CurveWrap::Hold) return keys;
    json out = json::object();
    if (curve.before != CurveWrap::Hold) out["before"] = curveWrapName(curve.before);
    if (curve.after != CurveWrap::Hold) out["after"] = curveWrapName(curve.after);
    out["keys"] = std::move(keys);
    return out;
}

bool curveFromJson(const json& j, Curve& out) {
    Curve c;
    const json* keys = &j;
    if (j.is_object()) {
        const auto it = j.find("keys");
        if (it == j.end()) return false;
        keys = &*it;
        c.before = static_cast<CurveWrap>(indexOf(j, "before", kWraps, 0));
        c.after = static_cast<CurveWrap>(indexOf(j, "after", kWraps, 0));
    }
    if (!keys->is_array()) return false;
    for (const json& k : *keys) {
        const bool pair = k.is_array() && k.size() == 2 && k[0].is_number() && k[1].is_number();
        const bool object = k.is_object() && k.contains("t") && k["t"].is_number();
        if (!pair && !object) return false;
        c.keys.push_back(curveKeyFromJson(k));
    }
    tidyCurve(c);
    out = std::move(c);
    return true;
}

// ------------------------------------------------------------------ curves in components

namespace {

struct Table {
    std::shared_mutex mutex;
    std::unordered_map<CurveId, std::unique_ptr<const Curve>> curves;
};
Table& table() {
    static Table* t = new Table();  // never destroyed: components may outlive static objects
    return *t;
}

// Tangents that follow from the keys are left out: they may differ in the last bit between computers.
uint64_t hashOf(const Curve& c) {
    uint64_t h = hashCombine(static_cast<uint64_t>(c.before), static_cast<uint64_t>(c.after));
    const auto add = [&h](float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        h = hashCombine(h, bits);
    };
    for (const CurveKey& k : c.keys) {
        add(k.time), add(k.value);
        h = hashCombine(h, static_cast<uint64_t>(k.interpolation) | static_cast<uint64_t>(k.tangent) << 8);
        if (byHand(k.tangent)) add(k.inTangent), add(k.outTangent), add(k.inWeight), add(k.outWeight);
    }
    return h ? h : 1;
}

}  // namespace

CurveId internCurve(Curve curve) {
    if (curve.keys.empty()) return 0;
    for (CurveKey& k : curve.keys) k.asset = 0;
    tidyCurve(curve);
    CurveId id = hashOf(curve);
    Table& t = table();
    {
        std::shared_lock lock(t.mutex);
        for (auto it = t.curves.find(id); it != t.curves.end(); it = t.curves.find(id)) {
            if (*it->second == curve) return id;
            if (++id == 0) id = 1;  // two curves with one hash: the next free number
        }
    }
    std::unique_lock lock(t.mutex);
    for (auto it = t.curves.find(id); it != t.curves.end(); it = t.curves.find(id)) {
        if (*it->second == curve) return id;
        if (++id == 0) id = 1;
    }
    t.curves.emplace(id, std::make_unique<const Curve>(std::move(curve)));
    return id;
}

const Curve& curveOf(CurveId id) {
    static const Curve none;
    if (id == 0) return none;
    Table& t = table();
    std::shared_lock lock(t.mutex);
    const auto it = t.curves.find(id);
    return it == t.curves.end() ? none : *it->second;
}

}  // namespace me
