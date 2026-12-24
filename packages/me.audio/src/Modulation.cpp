#include "me/audio/Modulation.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "me/audio/AudioEvent.h"
#include "me/core/Json.h"

namespace me::audio {

using json = nlohmann::json;

namespace {

constexpr double kPi = 3.14159265358979323846;

const char* const kSourceNames[] = {"parameter", "time", "lfo", "envelope", "random", "follower"};
const char* const kShapeNames[] = {"linear", "smooth", "step"};
const char* const kLfoNames[] = {"sine", "triangle", "square", "sawUp", "sawDown", "sampleAndHold"};

const char* const kSyncNames[] = {"Off", "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/4 dotted", "1/8 dotted", "1/4 triplet", "1/8 triplet"};
const double kSyncBeats[] = {0.0, 16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25, 1.5, 0.75, 2.0 / 3.0, 1.0 / 3.0};

template <size_t N>
int indexOf(const char* const (&names)[N], std::string_view name, int fallback) {
    for (size_t i = 0; i < N; ++i)
        if (name == names[i]) return static_cast<int>(i);
    return fallback;
}

}  // namespace

const double* lfoSyncBeats() { return kSyncBeats; }
const char* const* lfoSyncNames() { return kSyncNames; }
int lfoSyncCount() { return static_cast<int>(std::size(kSyncBeats)); }

const char* modSourceName(ModSource s) { return kSourceNames[static_cast<int>(s)]; }
ModSource modSourceFrom(std::string_view name) { return static_cast<ModSource>(indexOf(kSourceNames, name, 0)); }

json Modulation::toJson() const {
    json j{{"id", id}, {"target", target}, {"source", modSourceName(source)}};
    if (!enabled) j["enabled"] = false;
    switch (source) {
        case ModSource::Parameter:
        case ModSource::Time: {
            if (source == ModSource::Parameter) j["parameter"] = parameter;
            json pts = json::array();
            for (const ModPoint& p : points) pts.push_back(json::array({p.x, p.y}));
            j["points"] = pts;
            if (shape != CurveShape::Linear) j["shape"] = kShapeNames[static_cast<int>(shape)];
            break;
        }
        case ModSource::Lfo:
            j["depth"] = depth;
            j["lfoShape"] = kLfoNames[static_cast<int>(lfoShape)];
            j["rate"] = rate;
            if (sync) j["sync"] = kSyncNames[sync];
            if (phase != 0.0f) j["phase"] = phase;
            if (!bipolar) j["bipolar"] = false;
            if (randomPhase) j["randomPhase"] = true;
            break;
        case ModSource::Envelope:
            j["depth"] = depth;
            j["attack"] = attack;
            j["hold"] = hold;
            j["decay"] = decay;
            j["sustain"] = sustain;
            j["release"] = release;
            break;
        case ModSource::Random:
            j["depth"] = depth;
            if (!bipolar) j["bipolar"] = false;
            break;
        case ModSource::Follower:
            j["depth"] = depth;
            j["follow"] = follow;
            j["attack"] = attack;
            j["release"] = release;
            j["floorDb"] = floorDb;
            break;
    }
    if (x != 0.0f || y != 0.0f) j["pos"] = {x, y};
    return j;
}

Modulation Modulation::fromJson(const json& j) {
    Modulation m;
    if (!j.is_object()) return m;
    jsonRead(j, "id", m.id);
    jsonRead(j, "target", m.target);
    std::string s;
    jsonRead(j, "source", s);
    m.source = modSourceFrom(s);
    jsonRead(j, "enabled", m.enabled);
    jsonRead(j, "depth", m.depth);
    jsonRead(j, "parameter", m.parameter);
    if (auto it = j.find("points"); it != j.end() && it->is_array())
        for (const json& p : *it)
            if (p.is_array() && p.size() >= 2 && p[0].is_number() && p[1].is_number()) m.points.push_back({p[0].get<float>(), p[1].get<float>()});
    std::sort(m.points.begin(), m.points.end(), [](const ModPoint& a, const ModPoint& b) { return a.x < b.x; });
    s.clear();
    jsonRead(j, "shape", s);
    m.shape = static_cast<CurveShape>(indexOf(kShapeNames, s, 0));
    s.clear();
    jsonRead(j, "lfoShape", s);
    m.lfoShape = static_cast<LfoShape>(indexOf(kLfoNames, s, 0));
    jsonRead(j, "rate", m.rate);
    m.rate = std::clamp(m.rate, 0.001f, 100.0f);
    s.clear();
    jsonRead(j, "sync", s);
    m.sync = s.empty() ? 0 : indexOf(kSyncNames, s, 0);
    jsonRead(j, "phase", m.phase);
    jsonRead(j, "bipolar", m.bipolar);
    jsonRead(j, "randomPhase", m.randomPhase);
    jsonRead(j, "attack", m.attack);
    jsonRead(j, "hold", m.hold);
    jsonRead(j, "decay", m.decay);
    jsonRead(j, "sustain", m.sustain);
    jsonRead(j, "release", m.release);
    m.attack = std::max(0.0f, m.attack);
    m.hold = std::max(0.0f, m.hold);
    m.decay = std::max(0.0f, m.decay);
    m.release = std::max(0.0f, m.release);
    m.sustain = std::clamp(m.sustain, 0.0f, 1.0f);
    jsonRead(j, "follow", m.follow);
    jsonRead(j, "floorDb", m.floorDb);
    m.floorDb = std::clamp(m.floorDb, -120.0f, -1.0f);
    if (const auto it = j.find("pos"); it != j.end() && it->is_array() && it->size() == 2 && (*it)[0].is_number() && (*it)[1].is_number()) m.x = (*it)[0].get<float>(), m.y = (*it)[1].get<float>();
    return m;
}

float Modulation::evaluate(float x) const {
    if (points.empty()) return 0.0f;
    if (x <= points.front().x) return points.front().y;
    if (x >= points.back().x) return points.back().y;
    const auto it = std::upper_bound(points.begin(), points.end(), x, [](float v, const ModPoint& p) { return v < p.x; });
    const ModPoint& b = *it;
    const ModPoint& a = *(it - 1);
    if (shape == CurveShape::Step) return a.y;
    float t = b.x > a.x ? (x - a.x) / (b.x - a.x) : 1.0f;
    if (shape == CurveShape::Smooth) t = t * t * (3.0f - 2.0f * t);
    return a.y + (b.y - a.y) * t;
}

float lfoValue(LfoShape shape, double phase, float held) {
    phase -= std::floor(phase);
    switch (shape) {
        case LfoShape::Sine: return static_cast<float>(std::sin(2.0 * kPi * phase));
        case LfoShape::Triangle: return static_cast<float>(phase < 0.25 ? 4.0 * phase : phase < 0.75 ? 2.0 - 4.0 * phase : 4.0 * phase - 4.0);
        case LfoShape::Square: return phase < 0.5 ? 1.0f : -1.0f;
        case LfoShape::SawUp: return static_cast<float>(2.0 * phase - 1.0);
        case LfoShape::SawDown: return static_cast<float>(1.0 - 2.0 * phase);
        case LfoShape::SampleAndHold: return held;
    }
    return 0.0f;
}

float envelopeValue(const Modulation& m, double t, double released, float releaseFrom) {
    if (released >= 0.0) {
        if (m.release <= 0.0f || released >= m.release) return 0.0f;
        return releaseFrom * static_cast<float>(1.0 - released / m.release);
    }
    if (t < m.attack) return static_cast<float>(t / m.attack);
    t -= m.attack;
    if (t < m.hold) return 1.0f;
    t -= m.hold;
    if (t < m.decay) return 1.0f - (1.0f - m.sustain) * static_cast<float>(t / m.decay);
    return m.sustain;
}

ModUnit modUnitOf(const ParamInfo& p) {
    if (p.scale == ParamScale::Decibel) return ModUnit::Decibels;
    if (p.scale == ParamScale::Log && p.min > 0.0f) return ModUnit::Octaves;
    if (p.unit && std::strcmp(p.unit, "st") == 0) return ModUnit::Semitones;
    return ModUnit::Range;
}

float applyMod(float value, float offset, ModUnit unit, float min, float max) {
    float v = value;
    switch (unit) {
        case ModUnit::Decibels:
        case ModUnit::Semitones: v = value + offset; break;
        case ModUnit::Octaves: v = value * std::exp2(offset); break;
        case ModUnit::Range: v = value + offset * (max - min); break;
    }
    return std::clamp(v, min, max);
}

const char* modUnitName(ModUnit unit) {
    switch (unit) {
        case ModUnit::Decibels: return "dB";
        case ModUnit::Semitones: return "st";
        case ModUnit::Octaves: return "oct";
        case ModUnit::Range: return "%";
    }
    return "";
}

ModTarget resolveModTarget(const AudioEventDesc& event, std::string_view address) {
    ModTarget t;
    const size_t dot = address.find('.');
    if (dot == std::string_view::npos) return t;
    const std::string_view head = address.substr(0, dot), rest = address.substr(dot + 1);
    if (head == "event") {
        if (rest == "volume") t.kind = ModTargetKind::EventVolume, t.unit = ModUnit::Decibels, t.min = -80.0f, t.max = 24.0f;
        else if (rest == "pitch") t.kind = ModTargetKind::EventPitch, t.unit = ModUnit::Semitones, t.min = -48.0f, t.max = 48.0f;
        return t;
    }
    // an effect parameter of a chain: `rest` (after the element id) is the parameter id, which may hold dots
    auto param = [&](const std::vector<EffectElement>& chain, std::string_view elementAndParam, int track) {
        const size_t d = elementAndParam.find('.');
        if (d == std::string_view::npos) return;
        const std::string_view element = elementAndParam.substr(0, d), id = elementAndParam.substr(d + 1);
        for (const EffectElement& e : chain) {
            if (e.id != element) continue;
            const PluginFactory* f = findPlugin(e.plugin);
            if (!f) return;
            const int i = paramIndex(*f->info, std::string(id));
            if (i < 0) return;
            const ParamInfo& p = f->info->params[i];
            t.kind = ModTargetKind::Param;
            t.track = track;
            t.element = std::string(element);
            t.param = std::string(id);
            t.unit = modUnitOf(p);
            t.min = p.min;
            t.max = p.max;
            return;
        }
    };
    for (size_t k = 0; k < event.tracks.size(); ++k) {
        const AudioTrack& track = event.tracks[k];
        if (track.id != head) continue;
        if (rest == "volume") t.kind = ModTargetKind::TrackVolume, t.track = static_cast<int>(k), t.unit = ModUnit::Decibels, t.min = -80.0f, t.max = 24.0f;
        else if (rest == "pitch") t.kind = ModTargetKind::TrackPitch, t.track = static_cast<int>(k), t.unit = ModUnit::Semitones, t.min = -48.0f, t.max = 48.0f;
        else param(track.elements(), rest, static_cast<int>(k));
        return t;
    }
    // a clip's own effects: "c1.fx1.<parameter>"
    for (size_t k = 0; k < event.tracks.size(); ++k)
        for (size_t c = 0; c < event.tracks[k].clips.size(); ++c) {
            const AudioClip& clip = event.tracks[k].clips[c];
            if (clip.id != head || clip.chain.empty() || clip.event) continue;
            param(clip.chain, rest, event.stripOf(static_cast<int>(k), static_cast<int>(c)));
            return t;
        }
    param(event.chain, address, -1);
    return t;
}

}  // namespace me::audio
