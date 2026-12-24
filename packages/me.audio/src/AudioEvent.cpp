#include "me/audio/AudioEvent.h"

#include <algorithm>
#include <fstream>

#include "me/core/Hash.h"
#include "me/core/Json.h"
#include "me/core/VirtualFiles.h"

namespace me::audio {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const char* playlistName(Playlist p) { return p == Playlist::Shuffle ? "shuffle" : p == Playlist::Sequential ? "sequential" : "random"; }
Playlist playlistFrom(const std::string& s) { return s == "shuffle" ? Playlist::Shuffle : s == "sequential" ? Playlist::Sequential : Playlist::Random; }
constexpr int kEventVersion = 3;

const char* rolloffName(Rolloff r) { return r == Rolloff::Linear ? "linear" : r == Rolloff::None ? "none" : "inverse"; }
Rolloff rolloffFrom(const std::string& s) { return s == "linear" ? Rolloff::Linear : s == "none" ? Rolloff::None : Rolloff::Inverse; }

template <class T>
T readValue(const json& j, const char* key, T fallback) {
    jsonRead(j, key, fallback);
    return fallback;
}

const json& arrayOf(const json& j, const char* key) {
    static const json kEmpty = json::array();
    if (!j.is_object()) return kEmpty;
    auto it = j.find(key);
    return it != j.end() && it->is_array() ? *it : kEmpty;
}

json soundsToJson(const std::vector<AudioEventSound>& sounds) {
    json out = json::array();
    for (const AudioEventSound& s : sounds) {
        json sj{{"source", AssetDatabase::idToString(s.source)}};
        if (s.weight != 1.0f) sj["weight"] = s.weight;
        out.push_back(std::move(sj));
    }
    return out;
}

std::vector<AudioEventSound> soundsFromJson(const json& arr) {
    std::vector<AudioEventSound> out;
    for (const json& sj : arr) {
        AudioEventSound s;
        if (sj.is_string()) {
            s.source = AssetDatabase::idFromString(sj.get<std::string>());
        } else if (sj.is_object()) {
            s.source = AssetDatabase::idFromString(readValue<std::string>(sj, "source", ""));
            s.weight = std::max(0.0f, readValue(sj, "weight", 1.0f));
        }
        out.push_back(s);
    }
    return out;
}

json instrumentToJson(const AudioClip& in) {
    json j{{"start", in.start}, {"length", in.length}, {"sounds", soundsToJson(in.sounds)}, {"playlist", playlistName(in.playlist)}, {"loop", in.loop}};
    if (!in.id.empty()) j["id"] = in.id;
    if (!in.name.empty()) j["name"] = in.name;
    if (in.offset != 0.0f) j["offset"] = in.offset;
    if (in.reverse) j["reverse"] = true;
    if (in.fadeInCurve != FadeCurve::Linear) j["fadeInCurve"] = fadeCurveName(in.fadeInCurve);
    if (in.fadeOutCurve != FadeCurve::Linear) j["fadeOutCurve"] = fadeCurveName(in.fadeOutCurve);
    if (in.volumeDb != 0.0f) j["volumeDb"] = in.volumeDb;
    if (in.volumeRandomDb != 0.0f) j["volumeRandomDb"] = in.volumeRandomDb;
    if (in.pitchSemitones != 0.0f) j["pitchSemitones"] = in.pitchSemitones;
    if (in.pitchRandomSemitones != 0.0f) j["pitchRandomSemitones"] = in.pitchRandomSemitones;
    if (in.fadeIn != 0.0f) j["fadeIn"] = in.fadeIn;
    if (in.fadeOut != 0.0f) j["fadeOut"] = in.fadeOut;
    if (in.probability != 1.0f) j["probability"] = in.probability;
    if (in.stretch != 1.0f) j["stretch"] = in.stretch;
    if (in.sourceTempo > 0.0f) j["sourceTempo"] = in.sourceTempo;
    if (!in.pattern.empty()) j["pattern"] = in.pattern;
    if (in.event) j["event"] = AssetDatabase::idToString(in.event);
    if (!in.conditionParameter.empty())
        j["condition"] = {{"parameter", in.conditionParameter}, {"min", in.conditionMin}, {"max", in.conditionMax}};
    return j;
}

AudioClip instrumentFromJson(const json& j) {
    AudioClip in;
    jsonRead(j, "id", in.id);
    jsonRead(j, "name", in.name);
    jsonRead(j, "start", in.start);
    jsonRead(j, "length", in.length);
    jsonRead(j, "offset", in.offset);
    jsonRead(j, "reverse", in.reverse);
    in.fadeInCurve = fadeCurveFrom(readValue<std::string>(j, "fadeInCurve", "linear"));
    in.fadeOutCurve = fadeCurveFrom(readValue<std::string>(j, "fadeOutCurve", "linear"));
    in.sounds = soundsFromJson(arrayOf(j, "sounds"));
    in.playlist = playlistFrom(readValue<std::string>(j, "playlist", "random"));
    jsonRead(j, "loop", in.loop);
    jsonRead(j, "volumeDb", in.volumeDb);
    jsonRead(j, "volumeRandomDb", in.volumeRandomDb);
    jsonRead(j, "pitchSemitones", in.pitchSemitones);
    jsonRead(j, "pitchRandomSemitones", in.pitchRandomSemitones);
    jsonRead(j, "fadeIn", in.fadeIn);
    jsonRead(j, "fadeOut", in.fadeOut);
    jsonRead(j, "probability", in.probability);
    if (j.is_object())
        if (auto c = j.find("condition"); c != j.end() && c->is_object()) {
            jsonRead(*c, "parameter", in.conditionParameter);
            jsonRead(*c, "min", in.conditionMin);
            jsonRead(*c, "max", in.conditionMax);
        }
    in.start = std::max(0.0f, in.start);
    in.length = std::max(0.0f, in.length);
    in.offset = std::max(0.0f, in.offset);
    in.volumeRandomDb = std::clamp(in.volumeRandomDb, 0.0f, 48.0f);
    in.pitchRandomSemitones = std::clamp(in.pitchRandomSemitones, 0.0f, 24.0f);
    in.fadeIn = std::max(0.0f, in.fadeIn);
    in.fadeOut = std::max(0.0f, in.fadeOut);
    in.probability = std::clamp(in.probability, 0.0f, 1.0f);
    jsonRead(j, "stretch", in.stretch);
    jsonRead(j, "pattern", in.pattern);
    in.event = AssetDatabase::idFromString(readValue<std::string>(j, "event", ""));
    jsonRead(j, "sourceTempo", in.sourceTempo);
    in.stretch = std::clamp(in.stretch, 0.25f, 4.0f);
    in.sourceTempo = in.sourceTempo > 0.0f ? std::clamp(in.sourceTempo, 10.0f, 999.0f) : 0.0f;
    if (in.conditionMax < in.conditionMin) std::swap(in.conditionMin, in.conditionMax);
    return in;
}

json curveToJson(const AutomationCurve& c) {
    json points = json::array();
    for (const auto& [x, y] : c.points) points.push_back({x, y});
    return json{{"target", c.target == AutomationTarget::Pitch ? "pitch" : "volume"}, {"parameter", c.parameter}, {"points", points}};
}

AutomationCurve curveFromJson(const json& j) {
    AutomationCurve c;
    c.target = readValue<std::string>(j, "target", "volume") == "pitch" ? AutomationTarget::Pitch : AutomationTarget::Volume;
    jsonRead(j, "parameter", c.parameter);
    for (const json& p : arrayOf(j, "points"))
        if (p.is_array() && p.size() == 2 && p[0].is_number() && p[1].is_number()) c.points.emplace_back(p[0].get<float>(), p[1].get<float>());
    c.sort();
    return c;
}

json parametersToJson(const std::vector<AudioParameterDesc>& params) {
    json out = json::array();
    for (const AudioParameterDesc& p : params) out.push_back(p.toJson());
    return out;
}

std::vector<AudioParameterDesc> parametersFromJson(const json& arr) {
    std::vector<AudioParameterDesc> out;
    for (const json& pj : arr) {
        AudioParameterDesc p = AudioParameterDesc::fromJson(pj);
        if (p.name.empty() || std::any_of(out.begin(), out.end(), [&](const AudioParameterDesc& o) { return o.name == p.name; })) continue;
        out.push_back(std::move(p));
    }
    return out;
}

}  // namespace

// ------------------------------------------------------------------------------------ effect elements

float EffectElement::param(std::string_view name, float fallback) const {
    for (const auto& [k, v] : params)
        if (k == name) return v;
    return fallback;
}

void EffectElement::setParam(std::string_view name, float value) {
    for (auto& [k, v] : params)
        if (k == name) {
            v = value;
            return;
        }
    params.emplace_back(std::string(name), value);
}

json EffectElement::toJson() const {
    json p = json::object();
    for (const auto& [k, v] : params) p[k] = v;
    json j{{"id", id}, {"plugin", plugin}, {"params", p}};
    if (bypass) j["bypass"] = true;
    if (!state.is_null()) j["state"] = state;
    if (!sidechain.empty()) j["sidechain"] = sidechain;
    if (wired) {
        json in = json::array();
        for (const EffectLink& l : inputs) {
            if (l.gainDb == 0.0f) in.push_back(l.from);
            else in.push_back({{"from", l.from}, {"gainDb", l.gainDb}});
        }
        j["in"] = in;
    }
    if (x != 0.0f || y != 0.0f) j["pos"] = {x, y};
    if (plugin == "me.in" || plugin == "me.out") j.erase("params");
    return j;
}

EffectElement EffectElement::fromJson(const json& j) {
    EffectElement e;
    if (!j.is_object()) return e;
    jsonRead(j, "id", e.id);
    jsonRead(j, "plugin", e.plugin);
    jsonRead(j, "bypass", e.bypass);
    jsonRead(j, "sidechain", e.sidechain);
    if (auto it = j.find("params"); it != j.end() && it->is_object())
        for (auto p = it->begin(); p != it->end(); ++p)
            if (p->is_number()) e.params.emplace_back(p.key(), p->get<float>());
    if (auto it = j.find("state"); it != j.end()) e.state = *it;
    if (auto it = j.find("in"); it != j.end() && (it->is_array() || it->is_string())) {
        e.wired = true;
        for (const json& lj : it->is_array() ? *it : json::array({*it})) {
            EffectLink l;
            if (lj.is_string()) l.from = lj.get<std::string>();
            else if (lj.is_object()) {
                jsonRead(lj, "from", l.from);
                jsonRead(lj, "gainDb", l.gainDb);
            }
            if (l.from.empty() || std::any_of(e.inputs.begin(), e.inputs.end(), [&](const EffectLink& o) { return o.from == l.from; })) continue;
            e.inputs.push_back(std::move(l));
        }
    } else if (e.plugin == "me.in" || e.plugin == "me.out") {
        e.wired = true;
    }
    if (auto it = j.find("pos"); it != j.end() && it->is_array() && it->size() == 2 && (*it)[0].is_number() && (*it)[1].is_number()) {
        e.x = (*it)[0].get<float>();
        e.y = (*it)[1].get<float>();
    }
    return e;
}

namespace {

json chainToJson(const std::vector<EffectElement>& chain) {
    json out = json::array();
    for (const EffectElement& e : chain) out.push_back(e.toJson());
    return out;
}

// Elements without an id (hand-written files) get "fx<n>"; ids already taken are made unique.
std::vector<EffectElement> chainFromJson(const json& arr) {
    std::vector<EffectElement> out;
    for (const json& ej : arr) {
        EffectElement e = EffectElement::fromJson(ej);
        if (e.plugin.empty()) continue;
        out.push_back(std::move(e));
    }
    std::vector<std::string> used;
    for (EffectElement& e : out) {
        if (e.id.empty() || std::find(used.begin(), used.end(), e.id) != used.end()) {
            for (int n = 1;; ++n) {
                const std::string candidate = "fx" + std::to_string(n);
                bool taken = std::find(used.begin(), used.end(), candidate) != used.end();
                for (const EffectElement& o : out) taken = taken || (&o != &e && o.id == candidate);
                if (!taken) {
                    e.id = candidate;
                    break;
                }
            }
        }
        used.push_back(e.id);
    }
    return out;
}

json sendsToJson(const std::vector<SendDesc>& sends) {
    json out = json::array();
    for (const SendDesc& s : sends) out.push_back({{"bus", s.bus}, {"levelDb", s.levelDb}});
    return out;
}

std::vector<SendDesc> sendsFromJson(const json& arr) {
    std::vector<SendDesc> out;
    for (const json& sj : arr) {
        SendDesc s;
        jsonRead(sj, "bus", s.bus);
        jsonRead(sj, "levelDb", s.levelDb);
        if (!s.bus.empty()) out.push_back(s);
    }
    return out;
}

}  // namespace

// ------------------------------------------------------------------------------------ parameters

json AudioParameterDesc::toJson() const {
    json j{{"name", name}, {"min", min}, {"max", max}, {"default", defaultValue}};
    if (seekSpeed > 0.0f) j["seekSpeed"] = seekSpeed;
    if (kind == ParameterKind::Discrete) j["kind"] = "discrete";
    if (kind == ParameterKind::Labeled) {
        j["kind"] = "labeled";
        j["labels"] = labels;
    }
    return j;
}

float AudioParameterDesc::constrain(float value) const {
    if (!std::isfinite(value)) value = defaultValue;
    value = std::clamp(value, min, max);
    if (kind != ParameterKind::Continuous) value = std::clamp(std::round(value), std::ceil(min), std::floor(max));
    return value;
}

int AudioParameterDesc::labelIndex(std::string_view label) const {
    for (size_t i = 0; i < labels.size(); ++i)
        if (labels[i] == label) return static_cast<int>(i);
    return -1;
}

AudioParameterDesc AudioParameterDesc::fromJson(const json& j) {
    AudioParameterDesc p;
    jsonRead(j, "name", p.name);
    jsonRead(j, "min", p.min);
    jsonRead(j, "max", p.max);
    jsonRead(j, "default", p.defaultValue);
    jsonRead(j, "seekSpeed", p.seekSpeed);
    const std::string kind = readValue<std::string>(j, "kind", "continuous");
    p.kind = kind == "discrete" ? ParameterKind::Discrete : kind == "labeled" ? ParameterKind::Labeled : ParameterKind::Continuous;
    jsonRead(j, "labels", p.labels);
    if (p.kind == ParameterKind::Labeled) {
        if (p.labels.empty()) p.labels.push_back("Default");
        p.min = 0.0f;
        p.max = static_cast<float>(p.labels.size() - 1);
    }
    if (p.max < p.min) std::swap(p.min, p.max);
    p.defaultValue = p.constrain(p.defaultValue);
    p.seekSpeed = std::max(0.0f, p.seekSpeed);
    return p;
}

float AutomationCurve::evaluate(float x) const {
    if (points.empty()) return 0.0f;
    if (x <= points.front().first) return points.front().second;
    if (x >= points.back().first) return points.back().second;
    for (size_t i = 1; i < points.size(); ++i) {
        const auto& [x1, y1] = points[i];
        if (x > x1) continue;
        const auto& [x0, y0] = points[i - 1];
        const float span = x1 - x0;
        return span <= 1e-9f ? y1 : y0 + (y1 - y0) * (x - x0) / span;
    }
    return points.back().second;
}

void AutomationCurve::sort() {
    std::stable_sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
}

// ------------------------------------------------------------------------------------ events

bool AudioEventDesc::isSimple() const {
    if (loopRegion || !parameters.empty() || tracks.size() > 1 || !modulations.empty() || tempo > 0.0f || !markers.empty() || !sections.empty() ||
        !patterns.empty())
        return false;
    if (tracks.empty()) return true;
    const AudioTrack& t = tracks.front();
    if (!t.automation.empty() || t.clips.size() > 1 || t.mute || t.volumeDb != 0.0f || t.isInstrument()) return false;
    if (t.clips.empty()) return true;
    const AudioClip& in = t.clips.front();
    return in.chain.empty() && in.start == 0.0f && in.length == 0.0f && in.conditionParameter.empty() && in.probability >= 1.0f && in.stretch == 1.0f && in.sourceTempo == 0.0f && in.volumeDb == 0.0f &&
           in.pitchSemitones == 0.0f && in.volumeRandomDb == 0.0f && in.pitchRandomSemitones == 0.0f && in.fadeIn == 0.0f && in.fadeOut == 0.0f;
}

AudioClip& AudioEventDesc::simpleInstrument() {
    if (tracks.empty()) tracks.push_back(AudioTrack{});
    if (tracks.front().clips.empty()) tracks.front().clips.push_back(AudioClip{});
    return tracks.front().clips.front();
}

std::vector<std::pair<int, int>> AudioEventDesc::lanes() const {
    std::vector<std::pair<int, int>> out;
    for (size_t t = 0; t < tracks.size(); ++t)
        for (size_t c = 0; c < tracks[t].clips.size(); ++c)
            if (const AudioClip& clip = tracks[t].clips[c]; !clip.chain.empty() && !clip.event) out.emplace_back(static_cast<int>(t), static_cast<int>(c));
    return out;
}

int AudioEventDesc::stripOf(int track, int clip) const {
    if (track < 0 || track >= static_cast<int>(tracks.size())) return track;
    const auto& clips = tracks[static_cast<size_t>(track)].clips;
    if (clip < 0 || clip >= static_cast<int>(clips.size()) || clips[static_cast<size_t>(clip)].chain.empty() || clips[static_cast<size_t>(clip)].event) return track;
    int strip = static_cast<int>(tracks.size());
    for (int t = 0; t <= track; ++t)
        for (int c = 0; c < static_cast<int>(tracks[static_cast<size_t>(t)].clips.size()); ++c) {
            if (t == track && c == clip) return strip;
            const AudioClip& o = tracks[static_cast<size_t>(t)].clips[static_cast<size_t>(c)];
            if (!o.chain.empty() && !o.event) ++strip;
        }
    return track;
}

std::vector<EffectElement> AudioEventDesc::laneElements(int track, int clip) const {
    const AudioTrack& t = tracks[static_cast<size_t>(track)];
    const AudioClip& c = t.clips[static_cast<size_t>(clip)];
    std::vector<EffectElement> out;
    if (!c.pattern.empty() && t.isInstrument()) out.push_back(t.instrument);
    out.insert(out.end(), c.chain.begin(), c.chain.end());
    return out;
}

std::vector<EffectElement> AudioEventDesc::stripElements(int strip) const {
    if (strip < 0) return chain;
    if (strip < static_cast<int>(tracks.size())) return tracks[static_cast<size_t>(strip)].elements();
    const auto l = lanes();
    const size_t n = static_cast<size_t>(strip) - tracks.size();
    return n < l.size() ? laneElements(l[n].first, l[n].second) : std::vector<EffectElement>{};
}

bool AudioEventDesc::loops() const {
    if (sections.empty() ? loopRegion : std::any_of(sections.begin(), sections.end(), [](const AudioSection& s) { return s.loop; })) return true;
    for (const AudioTrack& t : tracks)
        for (const AudioClip& in : t.clips)
            if (in.loop && in.length <= 0.0f) return true;
    return false;
}

float AudioEventDesc::timelineLength(float soundLength) const {
    float end = loopRegion && sections.empty() ? loopEnd : 0.0f;
    for (const AudioSection& s : sections) end = std::max(end, s.end);
    for (const AudioMarker& m : markers) end = std::max(end, m.time);
    for (const AudioTrack& t : tracks)
        for (const AudioClip& in : t.clips) end = std::max(end, in.start + (in.length > 0.0f ? in.length : soundLength));
    return end;
}

const AudioParameterDesc* AudioEventDesc::findParameter(const std::string& name) const {
    for (const AudioParameterDesc& p : parameters)
        if (p.name == name) return &p;
    return nullptr;
}

float AudioEventDesc::effectiveCullDistance() const {
    if (!spatial || rolloff == Rolloff::None) return 0.0f;
    if (cullDistance > 0.0f) return std::max(cullDistance, minDistance);
    return rolloff == Rolloff::Linear ? maxDistance : maxDistance * 1.5f;
}

float AudioEventDesc::gainAt(float distance) const {
    const float g = distanceGain(rolloff, distance, minDistance, maxDistance);
    const float cull = effectiveCullDistance();
    if (cull <= 0.0f) return g;
    if (distance >= cull) return 0.0f;
    if (rolloff == Rolloff::Linear && cull >= maxDistance) return g;  // already silent at maxDistance
    const float fadeFrom = std::min(maxDistance, cull * 0.8f);  // the last stretch fades to silence
    if (distance <= fadeFrom) return g;
    return g * (cull - distance) / std::max(1e-4f, cull - fadeFrom);
}

std::vector<AssetId> AudioEventDesc::allSounds() const {
    std::vector<AssetId> out;
    for (const AudioTrack& t : tracks)
        for (const AudioClip& in : t.clips)
            for (const AudioEventSound& s : in.sounds)
                if (s.source && std::find(out.begin(), out.end(), s.source) == out.end()) out.push_back(s.source);
    return out;
}

std::vector<AssetId> AudioEventDesc::nestedEvents() const {
    std::vector<AssetId> out;
    for (const AudioTrack& t : tracks)
        for (const AudioClip& in : t.clips)
            if (in.event && std::find(out.begin(), out.end(), in.event) == out.end()) out.push_back(in.event);
    return out;
}

json AudioEventDesc::toJson() const {
    json tracksJson = json::array();
    for (const AudioTrack& t : tracks) {
        json instruments = json::array();
        for (const AudioClip& in : t.clips) {
            instruments.push_back(instrumentToJson(in));
            if (!in.chain.empty()) instruments.back()["chain"] = chainToJson(in.chain);
        }
        json tj{{"name", t.name}, {"clips", instruments}};
        if (!t.id.empty()) tj["id"] = t.id;
        if (t.volumeDb != 0.0f) tj["volumeDb"] = t.volumeDb;
        if (t.mute) tj["mute"] = true;
        tj["crossfade"] = t.crossfade;
        if (t.crossfadeCurve != FadeCurve::EqualPower) tj["crossfadeCurve"] = fadeCurveName(t.crossfadeCurve);
        if (t.frozen) tj["frozen"] = true;
        if (t.latency > 0.0f) tj["latency"] = t.latency;
        if (!t.chain.empty()) tj["chain"] = chainToJson(t.chain);
        if (t.isInstrument()) tj["instrument"] = t.instrument.toJson();
        if (t.layer.active()) {
            json lj{{"parameter", t.layer.parameter}, {"fade", t.layer.fade}};
            if (!t.layer.label.empty()) lj["label"] = t.layer.label;
            else lj["min"] = t.layer.min, lj["max"] = t.layer.max;
            tj["layer"] = lj;
        }
        if (!t.sends.empty()) tj["sends"] = sendsToJson(t.sends);
        if (!t.automation.empty()) {
            json curves = json::array();
            for (const AutomationCurve& c : t.automation) curves.push_back(curveToJson(c));
            tj["automation"] = curves;
        }
        tracksJson.push_back(std::move(tj));
    }
    json j{
        {"version", kEventVersion},
        {"tracks", tracksJson},
        {"parameters", parametersToJson(parameters)},
        {"volumeDb", volumeDb},
        {"volumeRandomDb", volumeRandomDb},
        {"pitchSemitones", pitchSemitones},
        {"pitchRandomSemitones", pitchRandomSemitones},
        {"stream", stream},
        {"load", load == LoadPolicy::Preload ? "preload" : "onDemand"},
        {"late", late == LatePolicy::Skip ? "skip" : "offset"},
        {"lossless", lossless},
        {"priority", priority},
        {"cullDistance", cullDistance},
        {"bus", bus},
        {"spatial", spatial},
        {"spatialBlend", spatialBlend},
        {"minDistance", minDistance},
        {"maxDistance", maxDistance},
        {"rolloff", rolloffName(rolloff)},
        {"hrtf", hrtf},
        {"airAbsorption", airAbsorption},
        {"occlusion", occlusion},
        {"reverb", reverb},
        {"reflections", reflections},
        {"maxInstances", maxInstances},
        {"stealing", stealing == Stealing::None ? "none" : "oldest"},
        {"cooldown", cooldown},
        {"fadeIn", fadeIn},
        {"fadeOut", fadeOut},
    };
    if (bake != BakeMode::Auto) j["bake"] = bake == BakeMode::Always ? "always" : "never";
    if (loopRegion) j["loopRegion"] = {{"start", loopStart}, {"end", loopEnd}};
    if (!chain.empty()) j["chain"] = chainToJson(chain);
    if (!modulations.empty()) {
        json mods = json::array();
        for (const Modulation& m : modulations) mods.push_back(m.toJson());
        j["modulations"] = mods;
    }
    if (tempo > 0.0f) {
        j["tempo"] = tempo;
        j["meter"] = json::array({meterBeats, meterNote});
    }
    if (!markers.empty()) {
        json a = json::array();
        for (const AudioMarker& m : markers) {
            json mj{{"name", m.name}, {"time", m.time}};
            if (m.tempo > 0.0f) mj["tempo"] = m.tempo;
            if (m.meterBeats > 0) mj["meter"] = json::array({m.meterBeats, m.meterNote});
            a.push_back(mj);
        }
        j["markers"] = a;
    }
    if (!sections.empty()) {
        json a = json::array();
        for (const AudioSection& s : sections) a.push_back({{"name", s.name}, {"start", s.start}, {"end", s.end}, {"loop", s.loop}});
        j["sections"] = a;
    }
    if (!transitions.empty()) {
        json a = json::array();
        for (const AudioTransition& t : transitions) a.push_back(t.toJson());
        j["transitions"] = a;
    }
    if (!patterns.empty()) {
        json a = json::array();
        for (const AudioPattern& p : patterns) {
            json notes = json::array();
            for (const PatternNote& n : p.notes) notes.push_back(json::array({n.key, n.start, n.length, n.velocity}));
            json pj{{"id", p.id}, {"length", p.length}, {"notes", notes}};
            if (!p.name.empty()) pj["name"] = p.name;
            a.push_back(pj);
        }
        j["patterns"] = a;
    }
    return j;
}

std::vector<EffectElement> AudioTrack::elements() const {
    if (!isInstrument()) return chain;
    std::vector<EffectElement> out;
    out.reserve(chain.size() + 1);
    out.push_back(instrument);
    out.insert(out.end(), chain.begin(), chain.end());
    return out;
}

const AudioPattern* AudioEventDesc::findPattern(std::string_view id) const {
    for (const AudioPattern& p : patterns)
        if (p.id == id) return &p;
    return nullptr;
}

const AudioSection* AudioEventDesc::findSection(std::string_view name) const {
    for (const AudioSection& s : sections)
        if (s.name == name) return &s;
    return nullptr;
}

const AudioMarker* AudioEventDesc::findMarker(std::string_view name) const {
    for (const AudioMarker& m : markers)
        if (m.name == name) return &m;
    return nullptr;
}

float AudioEventDesc::clipStretch(const AudioClip& clip) const {
    if (stream) return 1.0f;
    float s = clip.sourceTempo > 0.0f && tempo > 0.0f ? clip.sourceTempo / tempo : clip.stretch;
    s = std::clamp(s, 0.25f, 4.0f);
    return std::fabs(s - 1.0f) < 1e-4f ? 1.0f : s;
}

const AudioSection* AudioEventDesc::sectionAt(float time) const {
    const AudioSection* found = nullptr;
    for (const AudioSection& s : sections)
        if (s.start <= time + 1e-6f && time < s.end - 1e-6f && (!found || s.start >= found->start)) found = &s;
    return found;
}

AudioEventDesc AudioEventDesc::fromJson(const json& j) {
    AudioEventDesc d;
    if (!j.is_object()) return d;
    const int version = readValue(j, "version", 1);
    for (const json& tj : arrayOf(j, "tracks")) {
        AudioTrack t;
        jsonRead(tj, "id", t.id);
        jsonRead(tj, "name", t.name);
        jsonRead(tj, "volumeDb", t.volumeDb);
        jsonRead(tj, "mute", t.mute);
        t.crossfade = version >= 3;  // version 2 overlapped clips without crossfading: they sound as they did
        jsonRead(tj, "crossfade", t.crossfade);
        t.crossfadeCurve = fadeCurveFrom(readValue<std::string>(tj, "crossfadeCurve", "equalPower"));
        t.frozen = readValue<bool>(tj, "frozen", false);
        t.latency = std::max(0.0f, readValue<float>(tj, "latency", 0.0f));
        for (const json& ij : arrayOf(tj, "clips")) {
            t.clips.push_back(instrumentFromJson(ij));
            t.clips.back().chain = chainFromJson(arrayOf(ij, "chain"));
        }
        for (const json& ij : arrayOf(tj, "instruments")) t.clips.push_back(instrumentFromJson(ij));  // version 2
        t.chain = chainFromJson(arrayOf(tj, "chain"));
        t.sends = sendsFromJson(arrayOf(tj, "sends"));
        if (auto it = tj.find("instrument"); it != tj.end() && it->is_object()) {
            t.instrument = EffectElement::fromJson(*it);
            if (t.instrument.id.empty()) t.instrument.id = "inst";
        }
        if (auto it = tj.find("layer"); it != tj.end() && it->is_object()) {
            jsonRead(*it, "parameter", t.layer.parameter);
            jsonRead(*it, "min", t.layer.min);
            jsonRead(*it, "max", t.layer.max);
            jsonRead(*it, "label", t.layer.label);
            jsonRead(*it, "fade", t.layer.fade);
            t.layer.fade = std::clamp(t.layer.fade, 0.0f, 10.0f);
        }
        for (const json& cj : arrayOf(tj, "automation")) t.automation.push_back(curveFromJson(cj));
        d.tracks.push_back(std::move(t));
    }
    // stage 1 files: {"sounds": [...], "playlist", "loop"} = one track, one instrument at 0 s
    if (!j.contains("tracks") && j.contains("sounds")) {
        AudioClip& in = d.simpleInstrument();
        in.sounds = soundsFromJson(arrayOf(j, "sounds"));
        in.playlist = playlistFrom(readValue<std::string>(j, "playlist", "random"));
        jsonRead(j, "loop", in.loop);
    }
    d.parameters = parametersFromJson(arrayOf(j, "parameters"));
    d.chain = chainFromJson(arrayOf(j, "chain"));
    for (const json& mj : arrayOf(j, "modulations")) d.modulations.push_back(Modulation::fromJson(mj));
    jsonRead(j, "tempo", d.tempo);
    d.tempo = d.tempo > 0.0f ? std::clamp(d.tempo, 10.0f, 999.0f) : 0.0f;
    if (auto it = j.find("meter"); it != j.end() && it->is_array() && it->size() == 2 && (*it)[0].is_number_integer() && (*it)[1].is_number_integer()) {
        d.meterBeats = std::clamp((*it)[0].get<int>(), 1, 32);
        d.meterNote = std::clamp((*it)[1].get<int>(), 1, 32);
    }
    for (const json& mj : arrayOf(j, "markers")) {
        AudioMarker m;
        jsonRead(mj, "name", m.name);
        jsonRead(mj, "time", m.time);
        jsonRead(mj, "tempo", m.tempo);
        m.time = std::max(0.0f, m.time);
        m.tempo = m.tempo > 0.0f ? std::clamp(m.tempo, 10.0f, 999.0f) : 0.0f;
        if (auto it = mj.find("meter"); it != mj.end() && it->is_array() && it->size() == 2 && (*it)[0].is_number_integer() && (*it)[1].is_number_integer()) {
            m.meterBeats = std::clamp((*it)[0].get<int>(), 1, 32);
            m.meterNote = std::clamp((*it)[1].get<int>(), 1, 32);
        }
        d.markers.push_back(m);
    }
    for (const json& sj : arrayOf(j, "sections")) {
        AudioSection s;
        jsonRead(sj, "name", s.name);
        jsonRead(sj, "start", s.start);
        jsonRead(sj, "end", s.end);
        jsonRead(sj, "loop", s.loop);
        s.start = std::max(0.0f, s.start);
        s.end = std::max(s.end, s.start + 0.01f);
        d.sections.push_back(s);
    }
    for (const json& tj : arrayOf(j, "transitions")) d.transitions.push_back(AudioTransition::fromJson(tj));
    for (const json& pj : arrayOf(j, "patterns")) {
        AudioPattern p;
        jsonRead(pj, "id", p.id);
        jsonRead(pj, "name", p.name);
        jsonRead(pj, "length", p.length);
        p.length = std::clamp(p.length, 0.25f, 4096.0f);
        for (const json& nj : arrayOf(pj, "notes")) {
            if (!nj.is_array() || nj.size() < 3) continue;
            PatternNote n;
            if (nj[0].is_number()) n.key = std::clamp(nj[0].get<int>(), 0, 127);
            if (nj[1].is_number()) n.start = std::max(0.0f, nj[1].get<float>());
            if (nj[2].is_number()) n.length = std::max(1.0f / 64.0f, nj[2].get<float>());
            if (nj.size() > 3 && nj[3].is_number()) n.velocity = std::clamp(nj[3].get<int>(), 1, 127);
            p.notes.push_back(n);
        }
        std::stable_sort(p.notes.begin(), p.notes.end(), [](const PatternNote& a, const PatternNote& b) { return a.start < b.start; });
        d.patterns.push_back(std::move(p));
    }
    if (auto it = j.find("loopRegion"); it != j.end() && it->is_object()) {
        d.loopRegion = true;
        jsonRead(*it, "start", d.loopStart);
        jsonRead(*it, "end", d.loopEnd);
    }
    jsonRead(j, "volumeDb", d.volumeDb);
    jsonRead(j, "volumeRandomDb", d.volumeRandomDb);
    jsonRead(j, "pitchSemitones", d.pitchSemitones);
    jsonRead(j, "pitchRandomSemitones", d.pitchRandomSemitones);
    jsonRead(j, "stream", d.stream);
    d.load = readValue<std::string>(j, "load", "onDemand") == "preload" ? LoadPolicy::Preload : LoadPolicy::OnDemand;
    d.late = readValue<std::string>(j, "late", "offset") == "skip" ? LatePolicy::Skip : LatePolicy::Offset;
    jsonRead(j, "lossless", d.lossless);
    {
        const std::string bake = readValue<std::string>(j, "bake", "auto");
        d.bake = bake == "always" ? BakeMode::Always : bake == "never" ? BakeMode::Never : BakeMode::Auto;
    }
    jsonRead(j, "priority", d.priority);
    jsonRead(j, "cullDistance", d.cullDistance);
    jsonRead(j, "bus", d.bus);
    jsonRead(j, "spatial", d.spatial);
    jsonRead(j, "spatialBlend", d.spatialBlend);
    jsonRead(j, "minDistance", d.minDistance);
    jsonRead(j, "maxDistance", d.maxDistance);
    d.rolloff = rolloffFrom(readValue<std::string>(j, "rolloff", "inverse"));
    jsonRead(j, "hrtf", d.hrtf);
    jsonRead(j, "airAbsorption", d.airAbsorption);
    jsonRead(j, "occlusion", d.occlusion);
    jsonRead(j, "reverb", d.reverb);
    jsonRead(j, "reflections", d.reflections);
    d.reflections = std::isfinite(d.reflections) ? std::max(0.0f, d.reflections) : 0.0f;
    jsonRead(j, "maxInstances", d.maxInstances);
    d.stealing = readValue<std::string>(j, "stealing", "oldest") == "none" ? Stealing::None : Stealing::Oldest;
    jsonRead(j, "cooldown", d.cooldown);
    jsonRead(j, "fadeIn", d.fadeIn);
    jsonRead(j, "fadeOut", d.fadeOut);
    // keep hand-edited values sane
    d.loopStart = std::max(0.0f, d.loopStart);
    if (d.loopEnd < d.loopStart + 0.01f) d.loopEnd = d.loopStart + 0.01f;
    d.volumeRandomDb = std::clamp(d.volumeRandomDb, 0.0f, 48.0f);
    d.pitchSemitones = std::clamp(d.pitchSemitones, -48.0f, 48.0f);
    d.pitchRandomSemitones = std::clamp(d.pitchRandomSemitones, 0.0f, 24.0f);
    d.spatialBlend = std::clamp(d.spatialBlend, 0.0f, 1.0f);
    d.minDistance = std::max(0.01f, d.minDistance);
    d.maxDistance = std::max(d.minDistance, d.maxDistance);
    d.maxInstances = std::max(0, d.maxInstances);
    d.priority = std::clamp(d.priority, 0, 100);
    d.cullDistance = std::max(0.0f, d.cullDistance);
    d.cooldown = std::max(0.0f, d.cooldown);
    d.fadeIn = std::max(0.0f, d.fadeIn);
    d.fadeOut = std::max(0.0f, d.fadeOut);
    d.assignIds();
    return d;
}

void AudioEventDesc::assignIds() {
    std::vector<std::string> used;
    auto take = [&](std::string& id, char prefix) {
        if (!id.empty() && std::find(used.begin(), used.end(), id) == used.end()) {
            used.push_back(id);
            return;
        }
        for (int n = 1;; ++n) {
            std::string candidate = std::string(1, prefix) + std::to_string(n);
            if (std::find(used.begin(), used.end(), candidate) != used.end()) continue;
            id = candidate;
            used.push_back(candidate);
            return;
        }
    };
    // ids already given keep their place before new ones are made
    for (AudioTrack& t : tracks) {
        if (!t.id.empty()) take(t.id, 't');
        for (AudioClip& c : t.clips)
            if (!c.id.empty()) take(c.id, 'c');
    }
    for (AudioTrack& t : tracks) {
        if (t.id.empty()) take(t.id, 't');
        for (AudioClip& c : t.clips)
            if (c.id.empty()) take(c.id, 'c');
    }
    for (Modulation& m : modulations)
        if (!m.id.empty()) take(m.id, 'm');
    for (Modulation& m : modulations)
        if (m.id.empty()) take(m.id, 'm');
    for (AudioTransition& t : transitions)
        if (!t.id.empty()) take(t.id, 'x');
    for (AudioTransition& t : transitions)
        if (t.id.empty()) take(t.id, 'x');
    for (AudioPattern& p : patterns)
        if (!p.id.empty()) take(p.id, 'p');
    for (AudioPattern& p : patterns)
        if (p.id.empty()) take(p.id, 'p');
}

float fadeGain(FadeCurve curve, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (curve) {
        case FadeCurve::EqualPower: return std::sin(t * 1.57079632679f);
        case FadeCurve::Exponential: return t * t * t;  // slow at first: about even in decibels over the useful range
        case FadeCurve::SCurve: return t * t * (3.0f - 2.0f * t);
        case FadeCurve::Linear:
        default: return t;
    }
}

const char* fadeCurveName(FadeCurve curve) {
    switch (curve) {
        case FadeCurve::EqualPower: return "equalPower";
        case FadeCurve::Exponential: return "exponential";
        case FadeCurve::SCurve: return "sCurve";
        case FadeCurve::Linear:
        default: return "linear";
    }
}

FadeCurve fadeCurveFrom(std::string_view name) {
    if (name == "equalPower") return FadeCurve::EqualPower;
    if (name == "exponential") return FadeCurve::Exponential;
    if (name == "sCurve") return FadeCurve::SCurve;
    return FadeCurve::Linear;
}

bool readAudioEvent(const fs::path& file, AudioEventDesc& out, std::string* error) {
    json j;
    if (!readJsonFile(file, j, error)) return false;
    out = AudioEventDesc::fromJson(j);
    return true;
}

bool writeAudioEvent(const fs::path& file, const AudioEventDesc& desc, std::string* error) { return writeJsonFile(file, desc.toJson(), error); }

float distanceGain(Rolloff rolloff, float distance, float minDistance, float maxDistance) {
    minDistance = std::max(minDistance, 0.01f);
    maxDistance = std::max(maxDistance, minDistance);
    switch (rolloff) {
        case Rolloff::None: return 1.0f;
        case Rolloff::Linear:
            if (distance <= minDistance) return 1.0f;
            if (distance >= maxDistance) return 0.0f;
            return 1.0f - (distance - minDistance) / (maxDistance - minDistance);
        case Rolloff::Inverse:
        default: return minDistance / std::clamp(distance, minDistance, maxDistance);
    }
}

uint32_t parameterHash(std::string_view name) { return fnv1a32(name); }

// ------------------------------------------------------------------------------------ mixer

namespace {
struct EffectName {
    EffectType type;
    const char* name;
};
constexpr EffectName kEffectNames[] = {
    {EffectType::Lowpass, "lowpass"},   {EffectType::Highpass, "highpass"},   {EffectType::Peak, "peak"},
    {EffectType::LowShelf, "lowShelf"}, {EffectType::HighShelf, "highShelf"}, {EffectType::Compressor, "compressor"},
    {EffectType::Limiter, "limiter"},   {EffectType::Reverb, "reverb"},       {EffectType::Delay, "delay"},
};

std::vector<EffectDesc> effectsFromJson(const json& arr) {
    std::vector<EffectDesc> out;
    for (const json& ej : arr)
        if (ej.is_object()) out.push_back(EffectDesc::fromJson(ej));
    return out;
}
}  // namespace

EffectElement effectToElement(const EffectDesc& e, int index) {
    EffectElement el;
    el.id = "fx" + std::to_string(index + 1);
    el.plugin = std::string("me.") + EffectDesc::typeName(e.type);
    el.bypass = e.bypass;
    switch (e.type) {
        case EffectType::Lowpass:
        case EffectType::Highpass:
            el.params = {{"frequency", e.frequency}, {"q", e.q}};
            break;
        case EffectType::Peak:
        case EffectType::LowShelf:
        case EffectType::HighShelf:
            el.params = {{"frequency", e.frequency}, {"q", e.q}, {"gain", e.gainDb}};
            break;
        case EffectType::Compressor:
            el.params = {{"threshold", e.thresholdDb}, {"ratio", e.ratio}, {"attack", e.attack}, {"release", e.release}, {"makeup", e.makeupDb}};
            el.sidechain = e.sidechain;
            break;
        case EffectType::Limiter:
            el.params = {{"threshold", e.thresholdDb}, {"release", e.release}};
            break;
        case EffectType::Reverb:
            el.params = {{"decay", e.decay}, {"damping", e.damping}, {"mix", e.mix}};
            break;
        case EffectType::Delay:
            el.params = {{"time", e.time}, {"feedback", e.feedback}, {"mix", e.mix}};
            break;
    }
    return el;
}

const char* EffectDesc::typeName(EffectType type) {
    for (const EffectName& n : kEffectNames)
        if (n.type == type) return n.name;
    return "lowpass";
}

EffectDesc EffectDesc::make(EffectType type) {
    EffectDesc e;
    e.type = type;
    switch (type) {
        case EffectType::Lowpass: e.frequency = 8000.0f; break;
        case EffectType::Highpass: e.frequency = 120.0f; break;
        case EffectType::LowShelf: e.frequency = 200.0f; break;
        case EffectType::HighShelf: e.frequency = 6000.0f; break;
        case EffectType::Limiter:
            e.thresholdDb = -0.3f;
            e.release = 0.1f;
            break;
        default: break;
    }
    return e;
}

json EffectDesc::toJson() const {
    json j{{"type", typeName(type)}};
    if (bypass) j["bypass"] = true;
    switch (type) {
        case EffectType::Lowpass:
        case EffectType::Highpass:
            j["frequency"] = frequency;
            j["q"] = q;
            break;
        case EffectType::Peak:
        case EffectType::LowShelf:
        case EffectType::HighShelf:
            j["frequency"] = frequency;
            j["q"] = q;
            j["gainDb"] = gainDb;
            break;
        case EffectType::Compressor:
            j["thresholdDb"] = thresholdDb;
            j["ratio"] = ratio;
            j["attack"] = attack;
            j["release"] = release;
            j["makeupDb"] = makeupDb;
            if (!sidechain.empty()) j["sidechain"] = sidechain;
            break;
        case EffectType::Limiter:
            j["thresholdDb"] = thresholdDb;
            j["release"] = release;
            break;
        case EffectType::Reverb:
            j["decay"] = decay;
            j["damping"] = damping;
            j["mix"] = mix;
            break;
        case EffectType::Delay:
            j["time"] = time;
            j["feedback"] = feedback;
            j["mix"] = mix;
            break;
    }
    return j;
}

EffectDesc EffectDesc::fromJson(const json& j) {
    const std::string type = readValue<std::string>(j, "type", "lowpass");
    EffectType kind = EffectType::Lowpass;
    for (const EffectName& n : kEffectNames)
        if (type == n.name) kind = n.type;
    EffectDesc e = make(kind);
    jsonRead(j, "bypass", e.bypass);
    jsonRead(j, "frequency", e.frequency);
    jsonRead(j, "q", e.q);
    jsonRead(j, "gainDb", e.gainDb);
    jsonRead(j, "thresholdDb", e.thresholdDb);
    jsonRead(j, "ratio", e.ratio);
    jsonRead(j, "attack", e.attack);
    jsonRead(j, "release", e.release);
    jsonRead(j, "makeupDb", e.makeupDb);
    jsonRead(j, "sidechain", e.sidechain);
    jsonRead(j, "decay", e.decay);
    jsonRead(j, "damping", e.damping);
    jsonRead(j, "time", e.time);
    jsonRead(j, "feedback", e.feedback);
    jsonRead(j, "mix", e.mix);
    e.frequency = std::clamp(e.frequency, 10.0f, 22000.0f);
    e.q = std::clamp(e.q, 0.1f, 20.0f);
    e.gainDb = std::clamp(e.gainDb, -36.0f, 36.0f);
    e.thresholdDb = std::clamp(e.thresholdDb, -80.0f, 0.0f);
    e.ratio = std::clamp(e.ratio, 1.0f, 100.0f);
    e.attack = std::clamp(e.attack, 0.0f, 2.0f);
    e.release = std::clamp(e.release, 0.001f, 5.0f);
    e.makeupDb = std::clamp(e.makeupDb, -24.0f, 24.0f);
    e.decay = std::clamp(e.decay, 0.1f, 20.0f);
    e.damping = std::clamp(e.damping, 0.0f, 1.0f);
    e.time = std::clamp(e.time, 0.001f, 4.0f);
    e.feedback = std::clamp(e.feedback, 0.0f, 0.95f);
    e.mix = std::clamp(e.mix, 0.0f, 1.0f);
    return e;
}

const BusDesc* MixerDesc::findBus(const std::string& name) const {
    for (const BusDesc& b : buses)
        if (b.name == name) return &b;
    return nullptr;
}

bool MixerDesc::isUnder(const std::string& bus, const std::string& ancestor) const {
    if (ancestor.empty() || ancestor == "Master") return true;
    const BusDesc* b = findBus(bus);
    for (size_t guard = 0; b && guard <= buses.size(); ++guard) {
        if (b->parent == ancestor) return true;
        b = b->parent.empty() ? nullptr : findBus(b->parent);
    }
    return false;
}

void MixerDesc::sanitize() {
    for (EffectElement& e : masterChain) e.sidechain.clear();
    for (BusDesc& b : buses) {
        if (b.parent == "Master") b.parent.clear();
        if (!b.parent.empty() && (!findBus(b.parent) || b.parent == b.name)) b.parent.clear();
    }
    for (BusDesc& b : buses) {  // a parent chain that comes back to the bus: the bus goes to Master
        const BusDesc* p = b.parent.empty() ? nullptr : findBus(b.parent);
        for (size_t guard = 0; p; ++guard) {
            if (p == &b || guard > buses.size()) {
                b.parent.clear();
                break;
            }
            p = p->parent.empty() ? nullptr : findBus(p->parent);
        }
    }
    // signal edges: bus -> parent, bus -> send target, sidechain source -> bus. A send or a sidechain is kept only
    // if its target does not already reach its source.
    std::vector<std::pair<std::string, std::string>> edges;
    for (const BusDesc& b : buses) edges.emplace_back(b.name, b.parent.empty() ? "Master" : b.parent);
    auto reaches = [&](const std::string& from, const std::string& to) {
        std::vector<std::string> todo{from}, seen;
        while (!todo.empty()) {
            const std::string at = todo.back();
            todo.pop_back();
            if (at == to) return true;
            if (std::find(seen.begin(), seen.end(), at) != seen.end()) continue;
            seen.push_back(at);
            for (const auto& [a, b2] : edges)
                if (a == at) todo.push_back(b2);
        }
        return false;
    };
    for (BusDesc& b : buses) {
        std::erase_if(b.sends, [&](const SendDesc& s) {
            if (s.bus.empty() || s.bus == b.name || s.bus == "Master" || !findBus(s.bus)) return true;
            if (reaches(s.bus, b.name)) return true;
            edges.emplace_back(b.name, s.bus);
            return false;
        });
        for (EffectElement& e : b.chain) {
            if (e.sidechain.empty()) continue;
            if (e.sidechain == b.name || !findBus(e.sidechain) || reaches(b.name, e.sidechain)) {
                e.sidechain.clear();
                continue;
            }
            edges.emplace_back(e.sidechain, b.name);
        }
    }
}

const SnapshotDesc* MixerDesc::findSnapshot(const std::string& name) const {
    for (const SnapshotDesc& s : snapshots)
        if (s.name == name) return &s;
    return nullptr;
}

json MixerDesc::toJson() const {
    json busesJson = json::array();
    for (const BusDesc& b : buses) {
        json bj{{"name", b.name}, {"volumeDb", b.volumeDb}};
        if (!b.parent.empty()) bj["parent"] = b.parent;
        if (b.mute) bj["mute"] = true;
        if (!b.chain.empty()) bj["chain"] = chainToJson(b.chain);
        if (!b.sends.empty()) bj["sends"] = sendsToJson(b.sends);
        busesJson.push_back(std::move(bj));
    }
    json snapshotsJson = json::array();
    for (const SnapshotDesc& s : snapshots) {
        json sb = json::array();
        for (const SnapshotBus& b : s.buses) {
            json bj{{"bus", b.bus}, {"volumeDb", b.volumeDb}};
            if (b.lowpassHz > 0.0f) bj["lowpassHz"] = b.lowpassHz;
            if (!b.params.empty()) {
                json p = json::object();
                for (const auto& [k, v] : b.params) p[k] = v;
                bj["params"] = p;
            }
            sb.push_back(std::move(bj));
        }
        snapshotsJson.push_back({{"name", s.name}, {"fadeIn", s.fadeIn}, {"fadeOut", s.fadeOut}, {"buses", sb}});
    }
    json j{{"version", 4},        {"masterVolumeDb", masterVolumeDb}, {"limiter", limiter}, {"limiterCeilingDb", limiterCeilingDb},
           {"buses", busesJson}, {"snapshots", snapshotsJson}};
    if (!masterChain.empty()) j["masterChain"] = chainToJson(masterChain);
    return j;
}

MixerDesc MixerDesc::fromJson(const json& j) {
    MixerDesc m;
    jsonRead(j, "masterVolumeDb", m.masterVolumeDb);
    jsonRead(j, "limiter", m.limiter);
    jsonRead(j, "limiterCeilingDb", m.limiterCeilingDb);
    m.limiterCeilingDb = std::clamp(m.limiterCeilingDb, -24.0f, 0.0f);
    // version 4: chains; versions 2 / 3: effect lists, made into chains that sound the same
    auto chainOf = [](const json& obj, const char* chainKey, const char* effectsKey) {
        if (obj.contains(chainKey)) return chainFromJson(arrayOf(obj, chainKey));
        std::vector<EffectElement> chain;
        const std::vector<EffectDesc> effects = effectsFromJson(arrayOf(obj, effectsKey));
        for (size_t i = 0; i < effects.size(); ++i) chain.push_back(effectToElement(effects[i], static_cast<int>(i)));
        return chain;
    };
    m.masterChain = chainOf(j, "masterChain", "masterEffects");
    for (const json& bj : arrayOf(j, "buses")) {
        BusDesc b;
        jsonRead(bj, "name", b.name);
        jsonRead(bj, "volumeDb", b.volumeDb);
        jsonRead(bj, "parent", b.parent);
        jsonRead(bj, "mute", b.mute);
        b.chain = chainOf(bj, "chain", "effects");
        b.sends = sendsFromJson(arrayOf(bj, "sends"));
        if (b.name.empty() || b.name == "Master") continue;
        if (std::any_of(m.buses.begin(), m.buses.end(), [&](const BusDesc& o) { return o.name == b.name; })) continue;
        m.buses.push_back(std::move(b));
    }
    m.sanitize();
    for (const json& sj : arrayOf(j, "snapshots")) {
        SnapshotDesc s;
        jsonRead(sj, "name", s.name);
        jsonRead(sj, "fadeIn", s.fadeIn);
        jsonRead(sj, "fadeOut", s.fadeOut);
        s.fadeIn = std::max(0.0f, s.fadeIn);
        s.fadeOut = std::max(0.0f, s.fadeOut);
        for (const json& bj : arrayOf(sj, "buses")) {
            SnapshotBus b;
            jsonRead(bj, "bus", b.bus);
            jsonRead(bj, "volumeDb", b.volumeDb);
            jsonRead(bj, "lowpassHz", b.lowpassHz);
            if (auto it = bj.find("params"); it != bj.end() && it->is_object())
                for (auto p = it->begin(); p != it->end(); ++p)
                    if (p->is_number()) b.params.emplace_back(p.key(), p->get<float>());
            if (b.bus.empty()) b.bus = "Master";
            b.lowpassHz = std::max(0.0f, b.lowpassHz);
            s.buses.push_back(std::move(b));
        }
        if (s.name.empty() || m.findSnapshot(s.name)) continue;
        m.snapshots.push_back(std::move(s));
    }
    return m;
}

MixerDesc MixerDesc::defaults() {
    MixerDesc m;
    for (const char* name : {"Music", "SFX", "Ambience", "UI"}) {
        BusDesc b;
        b.name = name;
        m.buses.push_back(std::move(b));
    }
    return m;
}

// ------------------------------------------------------------------------------------ project

json AudioProjectSettings::toJson() const {
    json j{{"version", 3},
           {"sampleRate", sampleRate},
           {"frameSize", frameSize},
           {"maxVoices", maxVoices},
           {"maxSpatialVoices", maxSpatialVoices},
           {"virtualBelowDb", virtualBelowDb},
           {"cacheMb", cacheMb},
           {"device", device},
           {"webMaxAheadMs", webMaxAheadMs},
           {"compressInBuilds", compressInBuilds},
           {"bakeInBuilds", bakeInBuilds},
           {"bakeQuality", bakeQuality}};
    j["parameters"] = parametersToJson(globalParameters);
    j["spatializer"] = spatializer.is_object() ? spatializer : json::object();
    return j;
}

AudioProjectSettings AudioProjectSettings::fromJson(const json& j) {
    AudioProjectSettings s;
    jsonRead(j, "sampleRate", s.sampleRate);
    jsonRead(j, "frameSize", s.frameSize);
    jsonRead(j, "maxVoices", s.maxVoices);
    jsonRead(j, "maxSpatialVoices", s.maxSpatialVoices);
    jsonRead(j, "virtualBelowDb", s.virtualBelowDb);
    jsonRead(j, "cacheMb", s.cacheMb);
    jsonRead(j, "device", s.device);
    jsonRead(j, "webMaxAheadMs", s.webMaxAheadMs);
    s.webMaxAheadMs = std::max(s.webMaxAheadMs, 0);
    jsonRead(j, "compressInBuilds", s.compressInBuilds);
    jsonRead(j, "bakeInBuilds", s.bakeInBuilds);
    jsonRead(j, "bakeQuality", s.bakeQuality);
    s.bakeQuality = std::clamp(s.bakeQuality, -0.1f, 1.0f);
    s.maxSpatialVoices = std::max(s.maxSpatialVoices, 0);
    s.virtualBelowDb = std::clamp(s.virtualBelowDb, -120.0f, -20.0f);
    s.cacheMb = std::max(s.cacheMb, 8);
    s.globalParameters = parametersFromJson(arrayOf(j, "parameters"));
    if (j.is_object())
        if (auto it = j.find("spatializer"); it != j.end() && it->is_object()) s.spatializer = *it;
    if (!s.spatializer.is_object()) s.spatializer = json::object();
    s.sampleRate = std::clamp<uint32_t>(s.sampleRate, 8000, 384000);
    s.frameSize = std::clamp<uint32_t>(s.frameSize, 64, 4096);
    s.maxVoices = std::max(s.maxVoices, 1);
    return s;
}

bool readJsonFile(const fs::path& file, json& out, std::string* error) {
    vfs::IStream in(file);
    if (!in) {
        if (error) *error = "cannot read " + file.generic_string();
        return false;
    }
    try {
        out = json::parse(in);
    } catch (const std::exception& e) {
        if (error) *error = file.generic_string() + ": " + e.what();
        return false;
    }
    return true;
}

bool writeJsonFile(const fs::path& file, const json& value, std::string* error) {
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << value.dump(2) << "\n";
    if (!out) {
        if (error) *error = "cannot write " + file.generic_string();
        return false;
    }
    return true;
}

bool ensureAudioProject(const fs::path& audioDir) {
    std::error_code ec;
    bool created = !fs::is_directory(audioDir, ec);
    for (const char* sub : {"Sources", "Events"}) {
        if (!fs::is_directory(audioDir / sub, ec)) {
            fs::create_directories(audioDir / sub, ec);
            created = true;
        }
    }
    if (!fs::exists(audioDir / "Mixer.json", ec)) {
        writeJsonFile(audioDir / "Mixer.json", MixerDesc::defaults().toJson());
        created = true;
    }
    if (!fs::exists(audioDir / "audio.project.json", ec)) {
        writeJsonFile(audioDir / "audio.project.json", AudioProjectSettings{}.toJson());
        created = true;
    }
    return created;
}

}  // namespace me::audio
