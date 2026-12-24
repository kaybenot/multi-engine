#include "me/assets/AssetManager.h"
#include "me/animation/ClipSource.h"
#include "me/animation/CurveTools.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/assets/Scene.h"
#include "me/animation/ClipConversion.h"
#include "me/animation/ClipTools.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me::anim {

using nlohmann::json;

namespace {
// 64-bit hashes as 16 hex digits (JSON numbers lose precision past 2^53)
std::string idHex(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}
uint64_t hexId(const std::string& s) {
    uint64_t v = 0;
    for (char c : s) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint64_t>(c - 'A' + 10);
        else return 0;
    }
    return v;
}
const char* const kInterpolations[] = {"constant", "linear", "cubic"};
const char* const kTangents[] = {"clamped", "auto", "free", "broken"};
const char* const kChannels[] = {"position", "rotation", "scale"};
constexpr float kThird = 1.0f / 3.0f;
constexpr float kDegToRad = 0.01745329252f;

template <size_t N>
int indexOf(const std::string& s, const char* const (&names)[N], int fallback) {
    for (size_t i = 0; i < N; ++i)
        if (s == names[i]) return static_cast<int>(i);
    return fallback;
}

// The cubic Bézier between two keys at the share s (0..1) of the segment.
float cubicSegment(const CurveKey& k0, const CurveKey& k1, float s) {
    const float dt = k1.time - k0.time;
    const float w0 = std::clamp(k0.outWeight, 0.0f, 1.0f), w1 = std::clamp(k1.inWeight, 0.0f, 1.0f);
    const float y0 = k0.value, y1 = k0.value + k0.outTangent * w0 * dt, y2 = k1.value - k1.inTangent * w1 * dt, y3 = k1.value;
    float u = s;
    if (std::fabs(w0 - kThird) > 1e-4f || std::fabs(w1 - kThird) > 1e-4f) {
        // weighted: the time axis is a Bézier too (x0 0, x1 w0, x2 1 - w1, x3 1): find u with x(u) = s
        const float x1 = w0, x2 = 1.0f - w1;
        auto x = [&](float v) {
            const float m = 1.0f - v;
            return 3 * m * m * v * x1 + 3 * m * v * v * x2 + v * v * v;
        };
        float lo = 0.0f, hi = 1.0f;
        for (int i = 0; i < 8; ++i) {  // Newton, kept inside a shrinking bracket
            const float m = 1.0f - u;
            const float fx = x(u) - s;
            if (std::fabs(fx) < 1e-6f) break;
            if (fx > 0) hi = u;
            else lo = u;
            const float d = 3 * m * m * x1 + 6 * m * u * (x2 - x1) + 3 * u * u * (1.0f - x2);
            float next = d > 1e-6f ? u - fx / d : (lo + hi) * 0.5f;
            if (next <= lo || next >= hi) next = (lo + hi) * 0.5f;
            u = next;
        }
    }
    const float m = 1.0f - u;
    return m * m * m * y0 + 3 * m * m * u * y1 + 3 * m * u * u * y2 + u * u * u * y3;
}

json keyToJson(const CurveKey& k, bool asset) {
    json j{{"t", k.time}};
    if (asset) j["v"] = AssetDatabase::idToString(k.asset);
    else j["v"] = k.value;
    if (k.interpolation != Interpolation::Cubic) j["interp"] = kInterpolations[static_cast<size_t>(k.interpolation)];
    if (k.tangent != TangentMode::Clamped) j["tangent"] = kTangents[static_cast<size_t>(k.tangent)];
    if (k.tangent == TangentMode::Free || k.tangent == TangentMode::Broken) {
        j["in"] = k.inTangent;
        j["out"] = k.outTangent;
    }
    if (std::fabs(k.inWeight - kThird) > 1e-4f) j["inWeight"] = k.inWeight;
    if (std::fabs(k.outWeight - kThird) > 1e-4f) j["outWeight"] = k.outWeight;
    return j;
}

CurveKey keyFromJson(const json& j, bool asset) {
    CurveKey k;
    k.time = j.value("t", 0.0f);
    if (asset) k.asset = AssetDatabase::idFromString(j.value("v", std::string()));
    else k.value = j.contains("v") && j["v"].is_number() ? j["v"].get<float>() : j.contains("v") && j["v"].is_boolean() ? (j["v"].get<bool>() ? 1.0f : 0.0f) : 0.0f;
    k.interpolation = static_cast<Interpolation>(indexOf(j.value("interp", std::string("cubic")), kInterpolations, 2));
    k.tangent = static_cast<TangentMode>(indexOf(j.value("tangent", std::string("clamped")), kTangents, 0));
    k.inTangent = j.value("in", 0.0f);
    k.outTangent = j.value("out", 0.0f);
    k.inWeight = j.value("inWeight", kThird);
    k.outWeight = j.value("outWeight", kThird);
    return k;
}

// Forbidden: what plays animations, network markers and identities (one list).
const char* const kForbiddenComponents[] = {
    "MultiEngine.AnimationPlayer", "MultiEngine.Animator", "MultiEngine.AnimationParameters", "MultiEngine.AnimationTarget",
    "MultiEngine.ServerOnly",      "MultiEngine.ClientOnly", "MultiEngine.Static",            "MultiEngine.Relevance", "MultiEngine.CrowdMember",
    "MultiEngine.AlwaysRelevant",  "MultiEngine.CharacterController",
};
}  // namespace

const char* interpolationName(Interpolation i) { return kInterpolations[static_cast<size_t>(i)]; }
const char* tangentModeName(TangentMode m) { return kTangents[static_cast<size_t>(m)]; }
const char* boneChannelName(BoneChannel c) { return kChannels[static_cast<size_t>(c)]; }

// ------------------------------------------------------------------ curves

float Curve::evaluate(float time) const {
    if (keys.empty()) return 0.0f;
    if (time <= keys.front().time) return keys.front().value;
    if (time >= keys.back().time) return keys.back().value;
    // the segment: binary search (curves of mocap may have thousands of keys)
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const CurveKey& k) { return t < k.time; });
    const CurveKey& k1 = *it;
    const CurveKey& k0 = *(it - 1);
    const float dt = k1.time - k0.time;
    if (dt <= 0.0f) return k1.value;
    const float s = (time - k0.time) / dt;
    switch (k0.interpolation) {
        case Interpolation::Constant: return k0.value;
        case Interpolation::Linear: return k0.value + (k1.value - k0.value) * s;
        case Interpolation::Cubic:
        default: return cubicSegment(k0, k1, s);
    }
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
        if (k.tangent == TangentMode::Free || k.tangent == TangentMode::Broken) continue;
        k.inWeight = k.outWeight = kThird;
        float slope = 0.0f;
        if (n >= 2) {
            const bool first = i == 0, last = i + 1 == n;
            auto secant = [&](size_t a, size_t b) {
                const float dt = keys[b].time - keys[a].time;
                return dt > 1e-6f ? (keys[b].value - keys[a].value) / dt : 0.0f;
            };
            if (first || last) {
                slope = k.tangent == TangentMode::Auto ? (first ? secant(0, 1) : secant(n - 2, n - 1)) : 0.0f;
            } else {
                const float prev = secant(i - 1, i), next = secant(i, i + 1), across = secant(i - 1, i + 1);
                if (k.tangent == TangentMode::Auto) {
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
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const CurveKey& key) { return t < key.time; });
    // a key between two linear / constant keys keeps their interpolation
    if (it != keys.begin()) k.interpolation = (it - 1)->interpolation;
    const int index = static_cast<int>(it - keys.begin());
    keys.insert(it, k);
    updateTangents();
    return index;
}

void Curve::sort() {
    std::stable_sort(keys.begin(), keys.end(), [](const CurveKey& a, const CurveKey& b) { return a.time < b.time; });
}

// ------------------------------------------------------------------ tracks

uint32_t SourceTrack::curveCount() const {
    if (isBone()) return channel == BoneChannel::Rotation && rotation == RotationMode::Quaternion ? 4 : 3;
    if (type == PropertyType::Quat) return rotation == RotationMode::Quaternion ? 4 : 3;
    return type == PropertyType::Vec3 ? 3 : 1;
}

std::string SourceTrack::displayName() const {
    if (isBone()) return bone + "." + boneChannelName(channel);
    std::string c = component;
    if (const size_t dot = c.find_last_of('.'); dot != std::string::npos) c = c.substr(dot + 1);
    std::string s = (target ? (label.empty() ? targetToString(target) : label) + "/" : std::string()) + c + "." + field;
    if (axis >= 0 && axis < 3) s += std::string(".") + "xyz"[axis];
    return s;
}

int ClipSource::findBone(std::string_view b, BoneChannel channel) const {
    for (size_t i = 0; i < tracks.size(); ++i)
        if (tracks[i].isBone() && tracks[i].bone == b && tracks[i].channel == channel) return static_cast<int>(i);
    return -1;
}

int ClipSource::findField(uint64_t target, std::string_view component, std::string_view field, int axis) const {
    for (size_t i = 0; i < tracks.size(); ++i) {
        const SourceTrack& t = tracks[i];
        if (!t.isBone() && t.target == target && t.component == component && t.field == field && t.axis == axis) return static_cast<int>(i);
    }
    return -1;
}

float ClipSource::lastKeyTime() const {
    float last = 0.0f;
    for (const SourceTrack& t : tracks)
        for (const Curve& c : t.curves)
            if (!c.keys.empty()) last = std::max(last, c.keys.back().time);
    for (const ClipEvent& e : events) last = std::max(last, e.time);
    return last;
}

// ------------------------------------------------------------------ JSON

json ClipSource::toJson() const {
    json tracksJson = json::array();
    for (const SourceTrack& t : tracks) {
        json tj = json::object();
        if (t.isBone()) {
            tj["bone"] = t.bone;
            tj["property"] = boneChannelName(t.channel);
        } else {
            tj["target"] = targetToString(t.target);
            if (!t.label.empty()) tj["label"] = t.label;
            tj["component"] = t.component;
            tj["field"] = t.field;
            if (t.axis >= 0) tj["axis"] = t.axis;
            tj["type"] = propertyTypeName(t.type);
            if (t.side != TrackSide::Auto) tj["side"] = trackSideName(t.side);
        }
        if (t.isRotation()) tj["rotation"] = t.rotation == RotationMode::Euler ? "euler" : "quaternion";
        if (t.isRotation() && t.rotation == RotationMode::Quaternion && t.interp == QuatInterp::Slerp) tj["interp"] = "slerp";
        if (base.valid()) {  // a correction layer's track
            tj["mode"] = t.mode == LayerMode::Additive ? "additive" : "override";
            if (t.weight != 1.0f) tj["weight"] = t.weight;
            if (t.from != 0.0f) tj["from"] = t.from;
            if (t.to >= 0.0f) tj["to"] = t.to;
            if (t.blend != 0.2f) tj["blend"] = t.blend;
        }
        if (t.muted) tj["muted"] = true;
        if (t.locked) tj["locked"] = true;
        if (t.hidden) tj["hidden"] = true;
        json curves = json::array();
        const bool asset = !t.isBone() && t.type == PropertyType::Asset;
        for (const Curve& c : t.curves) {
            json keys = json::array();
            for (const CurveKey& k : c.keys) keys.push_back(keyToJson(k, asset));
            curves.push_back(json{{"keys", std::move(keys)}});
        }
        tj["curves"] = std::move(curves);
        tracksJson.push_back(std::move(tj));
    }
    json eventsJson = json::array();
    for (const ClipEvent& e : events) {
        json ej{{"t", e.time}, {"name", e.name}, {"server", e.server}};
        if (e.value != 0.0f) ej["value"] = e.value;
        if (!e.text.empty()) ej["text"] = e.text;
        eventsJson.push_back(std::move(ej));
    }
    json markersJson = json::array();
    for (const ClipMarker& m : markers) markersJson.push_back({{"t", m.time}, {"name", m.name}});
    json j{{"version", 1},
           {"name", name},
           {"base", base.valid() ? json{{"model", AssetDatabase::idToString(base.model)}, {"clip", base.clip}} : json(nullptr)},
           {"length", length},
           {"sampleRate", sampleRate},
           {"loop", loop},
           {"additive", additive},
           {"afterEnd", restoreAfter ? "restore" : "keep"},
           {"eventWeight", eventWeight},
           {"tracks", std::move(tracksJson)},
           {"events", std::move(eventsJson)},
           {"markers", std::move(markersJson)}};
    if (additive && additiveReference.valid())
        j["additiveReference"] = {{"model", AssetDatabase::idToString(additiveReference.model)}, {"clip", additiveReference.clip}, {"time", additiveTime}};
    if (!base.valid()) j.erase("base");
    if (source.valid()) {
        json sj{{"model", AssetDatabase::idToString(source.model)}, {"take", source.take}, {"takeHash", idHex(source.takeHash)},
                {"clipHash", idHex(source.clipHash)}};
        if (source.pendingTakeHash) sj["pendingTakeHash"] = idHex(source.pendingTakeHash);
        j["source"] = std::move(sj);
    }
    if (!region.empty() || region.locked) {
        json rj = json::object();
        if (!region.preset.empty()) rj["preset"] = region.preset;
        if (!region.bones.empty()) rj["bones"] = region.bones;
        if (!region.exclude.empty()) rj["exclude"] = region.exclude;
        if (region.locked) rj["locked"] = true;
        j["region"] = std::move(rj);
    }
    if (!follows.empty()) {
        json fj = json::array();
        for (const ClipFollow& f : follows) {
            json one{{"clip", AssetDatabase::idToString(f.clip)}};
            if (!f.name.empty()) one["name"] = f.name;
            if (f.at < 0.0f) one["at"] = "end";
            else one["at"] = f.at;
            fj.push_back(std::move(one));
        }
        j["follows"] = std::move(fj);
    }
    if (!entries.empty()) {
        json ej = json::array();
        for (const ClipEntry& e : entries) {
            json bones = json::array();
            for (const ClipEntry::Bone& b : e.bones)
                bones.push_back({{"bone", b.name},
                                 {"position", {b.translation.x, b.translation.y, b.translation.z}},
                                 {"rotation", {b.rotation.x, b.rotation.y, b.rotation.z, b.rotation.w}}});
            json one{{"from", AssetDatabase::idToString(e.from)}, {"duration", e.duration}, {"bones", std::move(bones)}};
            if (!e.fromName.empty()) one["name"] = e.fromName;
            ej.push_back(std::move(one));
        }
        j["entries"] = std::move(ej);
    }
    auto curveJson = [](const Curve& c) {
        json keys = json::array();
        for (const CurveKey& k : c.keys) keys.push_back(keyToJson(k, false));
        return json{{"keys", std::move(keys)}};
    };
    if (!props.empty()) {
        json pj = json::array();
        for (const ClipProp& p : props) {
            json parents = json::array();
            for (const PropParent& pp : p.parents)
                parents.push_back({{"time", pp.time},
                                   {"bone", pp.bone},
                                   {"position", {pp.position.x, pp.position.y, pp.position.z}},
                                   {"rotation", {pp.rotation.x, pp.rotation.y, pp.rotation.z, pp.rotation.w}}});
            pj.push_back({{"model", AssetDatabase::idToString(p.model)}, {"name", p.name}, {"parents", std::move(parents)}});
        }
        j["props"] = std::move(pj);
    }
    if (!ik.empty()) {
        json ij = json::array();
        for (const IkChannel& c : ik)
            ij.push_back({{"chain", c.chain}, {"target", {curveJson(c.target[0]), curveJson(c.target[1]), curveJson(c.target[2])}}, {"blend", curveJson(c.blend)}});
        j["ik"] = std::move(ij);
    }
    if (rootVelocity.x != 0.0f || rootVelocity.y != 0.0f || rootVelocity.z != 0.0f)
        j["rootVelocity"] = {rootVelocity.x, rootVelocity.y, rootVelocity.z};
    return j;
}

bool ClipSource::fromJson(const json& j, ClipSource& out, std::string* error) {
    if (!j.is_object()) {
        if (error) *error = "not a clip";
        return false;
    }
    out = ClipSource{};
    out.name = j.value("name", std::string());
    out.length = j.value("length", 1.0f);
    out.sampleRate = j.value("sampleRate", 30.0f);
    out.loop = j.value("loop", true);
    out.additive = j.value("additive", false);
    if (const auto ref = j.find("additiveReference"); ref != j.end() && ref->is_object()) {
        out.additiveReference.model = AssetDatabase::idFromString(ref->value("model", std::string()));
        out.additiveReference.clip = ref->value("clip", std::string());
        out.additiveTime = std::max(0.0f, ref->value("time", 0.0f));
    }
    out.restoreAfter = j.value("afterEnd", std::string("keep")) == "restore";
    out.eventWeight = j.value("eventWeight", 0.5f);
    if (const auto rv = j.find("rootVelocity"); rv != j.end() && rv->is_array() && rv->size() == 3 && (*rv)[0].is_number() &&
                                                (*rv)[1].is_number() && (*rv)[2].is_number())
        out.rootVelocity = {(*rv)[0].get<float>(), (*rv)[1].get<float>(), (*rv)[2].get<float>()};
    if (const auto b = j.find("base"); b != j.end() && b->is_object()) {
        out.base.model = AssetDatabase::idFromString(b->value("model", std::string()));
        out.base.clip = b->value("clip", std::string());
    }
    if (const auto sj = j.find("source"); sj != j.end() && sj->is_object()) {
        out.source.model = AssetDatabase::idFromString(sj->value("model", std::string()));
        out.source.take = sj->value("take", std::string());
        out.source.takeHash = hexId(sj->value("takeHash", std::string()));
        out.source.clipHash = hexId(sj->value("clipHash", std::string()));
        out.source.pendingTakeHash = hexId(sj->value("pendingTakeHash", std::string()));
    }
    if (const auto rj = j.find("region"); rj != j.end() && rj->is_object()) {
        out.region.preset = rj->value("preset", std::string());
        out.region.bones = rj->value("bones", std::vector<std::string>());
        out.region.exclude = rj->value("exclude", std::vector<std::string>());
        out.region.locked = rj->value("locked", false);
    }
    auto floats = [](const json& a, float* v, size_t n) {
        if (!a.is_array() || a.size() != n) return false;
        for (size_t i = 0; i < n; ++i) {
            if (!a[i].is_number()) return false;
            v[i] = a[i].get<float>();
        }
        return true;
    };
    for (const json& fj : j.value("follows", json::array())) {
        if (!fj.is_object()) continue;
        ClipFollow f;
        f.clip = AssetDatabase::idFromString(fj.value("clip", std::string()));
        f.name = fj.value("name", std::string());
        if (const auto at = fj.find("at"); at != fj.end() && at->is_number()) f.at = std::max(0.0f, at->get<float>());
        if (f.clip) out.follows.push_back(std::move(f));
    }
    for (const json& ej : j.value("entries", json::array())) {
        if (!ej.is_object()) continue;
        ClipEntry e;
        e.from = AssetDatabase::idFromString(ej.value("from", std::string()));
        e.fromName = ej.value("name", std::string());
        e.fromClip = e.fromName.empty() ? 0 : nameHash(e.fromName);
        e.duration = std::max(0.0f, ej.value("duration", 0.25f));
        for (const json& bj : ej.value("bones", json::array())) {
            if (!bj.is_object()) continue;
            ClipEntry::Bone b;
            b.name = bj.value("bone", std::string());
            b.hash = nameHash(b.name);
            float t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1};
            if (const auto p = bj.find("position"); p != bj.end()) floats(*p, t, 3);
            if (const auto r = bj.find("rotation"); r != bj.end()) floats(*r, q, 4);
            b.translation = {t[0], t[1], t[2]};
            b.rotation = normalize(Quat{q[0], q[1], q[2], q[3]});
            if (!b.name.empty()) e.bones.push_back(std::move(b));
        }
        if (e.from) out.entries.push_back(std::move(e));
    }
    auto curveFrom = [](const json& cj) {
        Curve c;
        if (cj.is_object())
            for (const json& kj : cj.value("keys", json::array()))
                if (kj.is_object()) c.keys.push_back(keyFromJson(kj, false));
        c.sort();
        c.updateTangents();
        return c;
    };
    for (const json& pj : j.value("props", json::array())) {
        if (!pj.is_object()) continue;
        ClipProp p;
        p.model = AssetDatabase::idFromString(pj.value("model", std::string()));
        p.name = pj.value("name", std::string());
        for (const json& ppj : pj.value("parents", json::array())) {
            if (!ppj.is_object()) continue;
            PropParent pp;
            pp.time = std::max(0.0f, ppj.value("time", 0.0f));
            pp.bone = ppj.value("bone", std::string());
            float t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1};
            if (const auto it = ppj.find("position"); it != ppj.end()) floats(*it, t, 3);
            if (const auto it = ppj.find("rotation"); it != ppj.end()) floats(*it, q, 4);
            pp.position = {t[0], t[1], t[2]};
            pp.rotation = normalize(Quat{q[0], q[1], q[2], q[3]});
            p.parents.push_back(std::move(pp));
        }
        std::sort(p.parents.begin(), p.parents.end(), [](const PropParent& a, const PropParent& b) { return a.time < b.time; });
        if (p.model) out.props.push_back(std::move(p));
    }
    for (const json& cj : j.value("ik", json::array())) {
        if (!cj.is_object()) continue;
        IkChannel c;
        c.chain = cj.value("chain", std::string());
        if (const auto t = cj.find("target"); t != cj.end() && t->is_array())
            for (size_t i = 0; i < 3 && i < t->size(); ++i) c.target[i] = curveFrom((*t)[i]);
        if (const auto b = cj.find("blend"); b != cj.end()) c.blend = curveFrom(*b);
        if (!c.chain.empty()) out.ik.push_back(std::move(c));
    }
    for (const json& tj : j.value("tracks", json::array())) {
        if (!tj.is_object()) continue;
        SourceTrack t;
        t.bone = tj.value("bone", std::string());
        if (t.isBone()) {
            t.channel = static_cast<BoneChannel>(indexOf(tj.value("property", std::string("rotation")), kChannels, 1));
        } else {
            t.target = targetFromString(tj.value("target", std::string("self")));
            t.label = tj.value("label", std::string());
            t.component = tj.value("component", std::string());
            t.field = tj.value("field", std::string());
            t.axis = static_cast<int8_t>(std::clamp(tj.value("axis", -1), -1, 2));
            if (!propertyTypeFrom(tj.value("type", std::string("float")), t.type)) {
                if (error) *error = "track " + t.component + "." + t.field + ": unknown type '" + tj.value("type", std::string()) + "'";
                return false;
            }
            t.side = trackSideFrom(tj.value("side", std::string("auto")));
        }
        t.rotation = tj.value("rotation", std::string("euler")) == "quaternion" ? RotationMode::Quaternion : RotationMode::Euler;
        t.interp = tj.value("interp", std::string()) == "slerp" ? QuatInterp::Slerp : QuatInterp::Curves;
        t.mode = tj.value("mode", std::string("additive")) == "override" ? LayerMode::Override : LayerMode::Additive;
        t.weight = std::clamp(tj.value("weight", 1.0f), 0.0f, 1.0f);
        t.from = tj.value("from", 0.0f);
        t.to = tj.value("to", -1.0f);
        t.blend = std::max(0.0f, tj.value("blend", 0.2f));
        t.muted = tj.value("muted", false);
        t.locked = tj.value("locked", false);
        t.hidden = tj.value("hidden", false);
        const bool asset = !t.isBone() && t.type == PropertyType::Asset;
        for (const json& cj : tj.value("curves", json::array())) {
            Curve c;
            if (cj.is_object())
                for (const json& kj : cj.value("keys", json::array()))
                    if (kj.is_object()) c.keys.push_back(keyFromJson(kj, asset));
            c.sort();
            c.updateTangents();
            t.curves.push_back(std::move(c));
        }
        t.curves.resize(t.curveCount());
        out.tracks.push_back(std::move(t));
    }
    for (const json& ej : j.value("events", json::array())) {
        if (!ej.is_object()) continue;
        ClipEvent e;
        e.time = ej.value("t", 0.0f);
        e.name = ej.value("name", std::string());
        e.nameHash = nameHash(e.name);
        e.server = ej.value("server", true);
        e.value = ej.value("value", 0.0f);
        e.text = ej.value("text", std::string());
        out.events.push_back(std::move(e));
    }
    std::stable_sort(out.events.begin(), out.events.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.time < b.time; });
    for (const json& mj : j.value("markers", json::array())) {
        if (!mj.is_object()) continue;
        ClipMarker m;
        m.time = mj.value("t", 0.0f);
        m.name = mj.value("name", std::string());
        m.nameHash = nameHash(m.name);
        out.markers.push_back(std::move(m));
    }
    std::stable_sort(out.markers.begin(), out.markers.end(), [](const ClipMarker& a, const ClipMarker& b) { return a.time < b.time; });
    return true;
}

std::vector<std::string> ClipSource::validate() const {
    std::vector<std::string> problems;
    if (!(length > 0.0f)) problems.push_back("the length must be above 0");
    if (sampleRate != 30.0f && sampleRate != 60.0f) problems.push_back("the sample rate is 30 or 60");
    for (size_t i = 0; i < tracks.size(); ++i) {
        const SourceTrack& t = tracks[i];
        const std::string what = "track " + t.displayName();
        if (t.curves.size() != t.curveCount()) problems.push_back(what + ": " + std::to_string(t.curveCount()) + " curves expected");
        if (!t.isBone()) {
            if (t.component.empty() || t.field.empty()) problems.push_back("a track without a component or field");
            else if (!animatableComponent(t.component)) problems.push_back(what + ": " + t.component + " cannot be animated");
            if (t.component == "MultiEngine.Attachment" && (t.field == "parent" || t.field == "bone")) problems.push_back(what + ": cannot be animated");
            if (t.type == PropertyType::Axis && (t.axis < 0 || t.axis > 2)) problems.push_back(what + ": an axis track needs axis 0, 1 or 2");
            if (steppedType(t.type) && !t.curves.empty() && t.curves[0].keys.empty()) problems.push_back(what + ": no keys");
        }
        for (const Curve& c : t.curves)
            for (size_t k = 1; k < c.keys.size(); ++k)
                if (c.keys[k].time < c.keys[k - 1].time) {
                    problems.push_back(what + ": keys out of order");
                    break;
                }
        for (size_t j = 0; j < i; ++j) {
            const SourceTrack& o = tracks[j];
            const bool same = t.isBone() ? (o.isBone() && o.bone == t.bone && o.channel == t.channel)
                                         : (!o.isBone() && o.target == t.target && o.component == t.component && o.field == t.field && o.axis == t.axis);
            if (same) problems.push_back(what + ": twice");
        }
    }
    for (const ClipEvent& e : events) {
        if (e.name.empty()) problems.push_back("an event without a name");
        if (e.time < 0.0f || e.time > length + 1e-4f) problems.push_back("event '" + e.name + "' is outside the clip");
    }
    return problems;
}

bool readClipSource(const std::filesystem::path& path, ClipSource& out, std::string* error) {
    json j;
    if (!scene::readJson(path, j, error)) return false;
    try {
        if (!ClipSource::fromJson(j, out, error)) return false;
    } catch (const std::exception& e) {
        if (error) *error = path.string() + ": " + e.what();
        return false;
    }
    if (out.name.empty()) out.name = path.stem().string();
    return true;
}

bool writeClipSource(const std::filesystem::path& path, const ClipSource& clip, std::string* error) {
    return scene::writeJson(path, clip.toJson(), error);
}

// ------------------------------------------------------------------ compile

Quat eulerToQuat(Vec3 d) { return quatFromYawPitchRoll(d.y * kDegToRad, d.x * kDegToRad, d.z * kDegToRad); }

Vec3 quatToEuler(Quat q, Vec3 near) {
    float yaw = 0, pitch = 0, roll = 0;
    toYawPitchRoll(normalize(q), yaw, pitch, roll);
    const Vec3 a{pitch / kDegToRad, yaw / kDegToRad, roll / kDegToRad};
    const Vec3 b{180.0f - a.x, a.y + 180.0f, a.z + 180.0f};  // the same rotation, the other way round
    auto unwrap = [&](Vec3 v) {
        auto one = [](float x, float n) { return x + 360.0f * std::round((n - x) / 360.0f); };
        return Vec3{one(v.x, near.x), one(v.y, near.y), one(v.z, near.z)};
    };
    const Vec3 ua = unwrap(a), ub = unwrap(b);
    return distanceSq(ua, near) <= distanceSq(ub, near) ? ua : ub;
}

bool animatableComponent(std::string_view component) {
    for (const char* f : kForbiddenComponents)
        if (component == f) return false;
    return !component.empty();
}

bool animatableField(std::string_view component, const FieldDesc& f, PropertyType& type) {
    if (!animatableComponent(component)) return false;
    if (component == "MultiEngine.Attachment" && (f.name == "parent" || f.name == "bone")) return false;
    switch (f.kind) {
        case FieldKind::Float: type = PropertyType::Float; return f.size == 4 || f.size == 8;
        case FieldKind::Vec3: type = PropertyType::Vec3; return f.size == 12;
        case FieldKind::Quat: type = PropertyType::Quat; return f.size == 16;
        case FieldKind::Bool: type = PropertyType::Bool; return true;
        case FieldKind::Int: type = PropertyType::Int; return f.size == 1 || f.size == 2 || f.size == 4 || f.size == 8;
        case FieldKind::UInt: type = PropertyType::UInt; return f.size == 1 || f.size == 2 || f.size == 4 || f.size == 8;
        case FieldKind::Asset: type = PropertyType::Asset; return f.size == 8;
        default: return false;  // Raw, String
    }
}

std::string targetToString(uint64_t target) { return target ? AssetDatabase::idToString(target) : "self"; }
uint64_t targetFromString(std::string_view text) { return text == "self" || text.empty() ? 0 : AssetDatabase::idFromString(text); }

namespace {
// Rotations of a track at every frame (sign kept continuous so blending never takes the long way).
void sampleRotations(const SourceTrack& t, uint32_t frames, float rate, std::vector<Quat>& out) {
    out.resize(frames);
    for (uint32_t f = 0; f < frames; ++f) {
        const float time = static_cast<float>(f) / rate;
        Quat q = sampleRotation(t, time);  // CurveTools.cpp: Euler, quaternion curves, slerp / squad
        if (f > 0 && dot(q, out[f - 1]) < 0.0f) q = {-q.x, -q.y, -q.z, -q.w};
        out[f] = q;
    }
}

template <class T, class Same>
void collapse(std::vector<T>& v, Same same) {
    if (v.size() < 2) return;
    for (size_t i = 1; i < v.size(); ++i)
        if (!same(v[i], v[0])) return;
    v.resize(1);
}
}  // namespace

bool compileClip(const ClipSource& source, AnimationClip& out, std::string* error) {
    if (source.base.valid()) {
        if (error) *error = "a correction layer: its base clip is needed (compileLayered)";
        return false;
    }
    if (const auto problems = source.validate(); !problems.empty()) {
        if (error) *error = problems.front();
        return false;
    }
    out = AnimationClip{};
    out.name = source.name;
    out.nameHash = nameHash(out.name);
    out.duration = source.length;
    const float wanted = source.sampleRate >= 60.0f ? 60.0f : 30.0f;
    out.frameCount = std::max<uint32_t>(2, static_cast<uint32_t>(std::ceil(source.length * wanted - 1e-3f)) + 1);
    out.sampleRate = static_cast<float>(out.frameCount - 1) / source.length;
    // additive: compileLayered turns the bones into changes and sets kClipAdditive (it can resolve another reference clip)
    out.flags = (source.loop ? kClipLoop : 0u) | (source.restoreAfter ? kClipRestoreAfter : 0u);
    out.eventWeight = std::clamp(source.eventWeight, 0.0f, 1.0f);
    out.rootVelocity = source.rootVelocity;
    out.regionPreset = source.region.preset;
    out.regionBones = source.region.bones;
    out.regionExclude = source.region.exclude;
    out.entries = source.additive ? std::vector<ClipEntry>{} : source.entries;  // an additive clip adds; it has no start pose to enter
    out.events = source.events;
    for (ClipEvent& e : out.events) e.nameHash = nameHash(e.name), e.time = std::clamp(e.time, 0.0f, source.length);
    out.markers = source.markers;
    for (ClipMarker& m : out.markers) m.nameHash = nameHash(m.name);
    const uint32_t frames = out.frameCount;
    const float rate = out.sampleRate;

    // bones: the channels of one bone become one track (in the order bones first appear)
    std::unordered_map<std::string, size_t> boneTrack;
    for (const SourceTrack& t : source.tracks) {
        if (!t.isBone() || t.muted) continue;
        auto [it, added] = boneTrack.emplace(t.bone, out.tracks.size());
        if (added) {
            AnimationTrack track;
            track.bone = t.bone;
            track.boneHash = nameHash(t.bone);
            out.tracks.push_back(std::move(track));
        }
        AnimationTrack& track = out.tracks[it->second];
        if (t.channel == BoneChannel::Rotation) {
            sampleRotations(t, frames, rate, track.rotations);
            collapse(track.rotations, [](const Quat& a, const Quat& b) { return std::fabs(dot(a, b)) > 0.9999999f; });
            continue;
        }
        std::vector<Vec3>& keys = t.channel == BoneChannel::Position ? track.translations : track.scales;
        const float none = t.channel == BoneChannel::Scale ? 1.0f : 0.0f;
        keys.resize(frames);
        for (uint32_t f = 0; f < frames; ++f) {
            const float time = static_cast<float>(f) / rate;
            float v[3];
            for (int c = 0; c < 3; ++c) v[c] = t.curves[static_cast<size_t>(c)].empty() ? none : t.curves[static_cast<size_t>(c)].evaluate(time);
            keys[f] = {v[0], v[1], v[2]};
        }
        collapse(keys, [](Vec3 a, Vec3 b) { return distanceSq(a, b) < 1e-12f; });
    }

    // fields
    for (const SourceTrack& t : source.tracks) {
        if (t.isBone() || t.muted) continue;
        PropertyTrack p;
        p.target = t.target;
        p.label = t.label;
        p.component = t.component;
        p.field = t.field;
        p.axis = t.axis;
        p.side = t.side;
        p.type = t.type;
        if (steppedType(t.type)) {
            for (const CurveKey& k : t.curves[0].keys) {
                uint64_t v = 0;
                switch (t.type) {
                    case PropertyType::Bool: v = k.value != 0.0f ? 1 : 0; break;
                    case PropertyType::Int: v = static_cast<uint64_t>(static_cast<int64_t>(std::llround(k.value))); break;
                    case PropertyType::UInt: v = static_cast<uint64_t>(std::llround(std::max(0.0f, k.value))); break;
                    default: v = k.asset; break;
                }
                p.stepTimes.push_back(std::clamp(k.time, 0.0f, source.length));
                p.stepValues.push_back(v);
            }
        } else if (t.type == PropertyType::Quat) {
            std::vector<Quat> q;
            sampleRotations(t, frames, rate, q);
            collapse(q, [](const Quat& a, const Quat& b) { return std::fabs(dot(a, b)) > 0.9999999f; });
            for (const Quat& r : q) p.samples.insert(p.samples.end(), {r.x, r.y, r.z, r.w});
        } else {
            const uint32_t n = floatsOf(t.type);
            p.samples.resize(size_t{n} * frames);
            bool constant = true;
            for (uint32_t f = 0; f < frames; ++f) {
                const float time = static_cast<float>(f) / rate;
                for (uint32_t c = 0; c < n; ++c) {
                    const Curve& curve = t.curves[c];
                    const float v = curve.empty() ? 0.0f : curve.evaluate(time);
                    p.samples[size_t{f} * n + c] = v;
                    if (f > 0 && std::fabs(v - p.samples[c]) > 1e-7f) constant = false;
                }
            }
            if (constant) p.samples.resize(n);
        }
        out.properties.push_back(std::move(p));
    }
    return true;
}

bool compileClipFile(const std::filesystem::path& source, const std::filesystem::path& anim, std::string* error) {
    ClipSource clip;
    if (!readClipSource(source, clip, error)) return false;
    AnimationClipSet set;
    set.clips.emplace_back();
    if (!compileLayered(clip, projectBaseResolver(), set.clips.back(), error)) {
        if (error) *error = source.filename().string() + ": " + *error;
        return false;
    }
    return writeClips(anim, set, error);
}

namespace {
// The imported files a .clip is compiled from besides itself: a correction layer's base and an additive clip's
// reference (0: none). Most clips have neither, and a clip's keys make its JSON large, so a file that names neither
// is not parsed, and what was found is kept until the file changes: importOutdatedClips asks for every clip of the
// project each time the assets are refreshed.
struct ClipInputs {
    uint64_t base = 0, reference = 0;
};

ClipInputs clipInputs(const std::filesystem::path& path) {
    struct Known {
        FileStamp stamp = 0;
        ClipInputs inputs;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, Known> known;
    const std::string key = path.generic_string();
    const FileStamp stamp = AssetManager::instance().fileStamp(path);
    {
        std::lock_guard lock(mutex);
        if (const auto it = known.find(key); it != known.end() && it->second.stamp == stamp) return it->second.inputs;
    }
    ClipInputs inputs;
    std::string text;
    if (!vfs::read(path, text)) return inputs;
    if (text.find("\"base\"") != std::string::npos || text.find("\"additiveReference\"") != std::string::npos) {
        ClipSource source;
        if (readClipSource(path, source)) {
            if (source.base.valid()) inputs.base = source.base.model;
            if (source.additive && source.additiveReference.valid()) inputs.reference = source.additiveReference.model;
        }
    }
    std::lock_guard lock(mutex);
    known[key] = {stamp, inputs};
    return inputs;
}
}  // namespace

std::vector<uint64_t> importOutdatedClips(AssetDatabase& assets, bool force) {
    std::vector<uint64_t> changed;
    for (const AssetInfo* info : assets.all()) {
        if (info->type != AssetType::Animation || info->path.extension() != ".clip") continue;
        const std::filesystem::path anim = assets.importedPath(info->id, ".anim");
        std::error_code ec;
        bool outdated = force || !std::filesystem::exists(anim, ec) || clipFileVersion(anim) < kClipFileVersion;
        if (!outdated) outdated = AssetManager::instance().fileStamp(info->path) > AssetManager::instance().fileStamp(anim);
        if (!outdated) {  // a correction layer's base or an additive clip's reference was imported again
            const ClipInputs inputs = clipInputs(info->path);
            for (const uint64_t from : {inputs.base, inputs.reference}) {
                if (!from || outdated) continue;
                const std::filesystem::path other = assets.importedPath(from, ".anim");
                outdated = AssetManager::instance().fileStamp(other) > AssetManager::instance().fileStamp(anim);  // (0: no such file)
            }
        }
        if (!outdated) continue;
        std::string error;
        if (compileClipFile(info->path, anim, &error)) {
            changed.push_back(info->id);
            // a clip converted from a take: the model plays it under the take's name (ClipConversion.h)
            ClipSource source;
            AnimationClipSet compiled;
            if (readClipSource(info->path, source) && source.source.valid() && readClips(anim, compiled, ClipLoad::All) && !compiled.clips.empty()) {
                const std::filesystem::path modelAnim = assets.importedPath(source.source.model, ".anim");
                std::string patchError;
                if (std::filesystem::exists(modelAnim, ec) && !patchModelClip(modelAnim, source.source.take, std::move(compiled.clips.front()), &patchError))
                    logWarn("animation: {}: {}", info->relative, patchError);
            }
        } else {
            logError("animation: {}: {}", info->relative, error);
            std::filesystem::remove(anim, ec);  // nothing stale plays
        }
    }
    return changed;
}

}  // namespace me::anim
