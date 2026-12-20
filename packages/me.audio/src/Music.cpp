#include "me/audio/Music.h"

#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

#include "me/core/Json.h"

namespace me::audio {

using json = nlohmann::json;

namespace {
const char* const kQuantize[] = {"now", "beat", "bar", "sectionEnd", "marker"};
const char* const kKinds[] = {"cut", "crossfade", "ring"};
template <size_t N>
int indexOf(const char* const (&names)[N], std::string_view name, int fallback) {
    for (size_t i = 0; i < N; ++i)
        if (name == names[i]) return static_cast<int>(i);
    return fallback;
}
constexpr double kEpsilon = 1e-6;
}  // namespace

const char* quantizeName(Quantize q) { return kQuantize[static_cast<int>(q)]; }
Quantize quantizeFrom(std::string_view name) { return static_cast<Quantize>(indexOf(kQuantize, name, 2)); }
const char* transitionKindName(TransitionKind k) { return kKinds[static_cast<int>(k)]; }
TransitionKind transitionKindFrom(std::string_view name) { return static_cast<TransitionKind>(indexOf(kKinds, name, 1)); }

json AudioTransition::toJson() const {
    json j{{"id", id}, {"from", from}, {"to", to}, {"quantize", quantizeName(quantize)}, {"kind", transitionKindName(kind)}, {"fade", fade}};
    if (!parameter.empty()) {
        j["parameter"] = parameter;
        if (!label.empty()) j["label"] = label;
        else j["min"] = min, j["max"] = max;
    }
    return j;
}

AudioTransition AudioTransition::fromJson(const json& j) {
    AudioTransition t;
    if (!j.is_object()) return t;
    jsonRead(j, "id", t.id);
    jsonRead(j, "from", t.from);
    jsonRead(j, "to", t.to);
    std::string s;
    jsonRead(j, "quantize", s);
    t.quantize = quantizeFrom(s);
    s.clear();
    jsonRead(j, "kind", s);
    t.kind = transitionKindFrom(s);
    jsonRead(j, "fade", t.fade);
    t.fade = std::clamp(t.fade, 0.0f, 30.0f);
    jsonRead(j, "parameter", t.parameter);
    jsonRead(j, "min", t.min);
    jsonRead(j, "max", t.max);
    jsonRead(j, "label", t.label);
    if (t.max < t.min) std::swap(t.min, t.max);
    return t;
}

TempoMap::TempoMap(float tempo, int meterBeats, int meterNote, const std::vector<AudioMarker>& markers) {
    if (tempo <= 0.0f) return;
    Segment first{0.0, tempo, std::max(1, meterBeats), std::max(1, meterNote), 0.0, 0.0};
    segments_.push_back(first);
    std::vector<AudioMarker> changes;
    for (const AudioMarker& m : markers)
        if (m.time > 0.0f && (m.tempo > 0.0f || m.meterBeats > 0)) changes.push_back(m);
    std::sort(changes.begin(), changes.end(), [](const AudioMarker& a, const AudioMarker& b) { return a.time < b.time; });
    for (const AudioMarker& m : changes) {
        const Segment& prev = segments_.back();
        Segment s = prev;
        s.time = m.time;
        const double beats = (s.time - prev.time) * prev.tempo / 60.0;
        s.beat0 = prev.beat0 + beats;
        double bars = beats / prev.beats;
        if (m.meterBeats > 0) {  // a new meter starts a new bar: the bar in progress counts as whole
            s.beats = m.meterBeats;
            s.note = std::max(1, m.meterNote > 0 ? m.meterNote : prev.note);
            bars = std::ceil(bars - kEpsilon);
        }
        s.bar0 = prev.bar0 + bars;
        if (m.tempo > 0.0f) s.tempo = m.tempo;
        if (s.time <= prev.time + kEpsilon) segments_.back() = s;  // at the same place: the later one wins
        else segments_.push_back(s);
    }
}

const TempoMap::Segment& TempoMap::at(double seconds) const {
    size_t i = 0;
    while (i + 1 < segments_.size() && segments_[i + 1].time <= seconds + kEpsilon) ++i;
    return segments_[i];
}

double TempoMap::beatAt(double seconds) const {
    if (segments_.empty()) return 0.0;
    const Segment& s = at(seconds);
    return s.beat0 + (seconds - s.time) * s.tempo / 60.0;
}

double TempoMap::timeOfBeat(double beat) const {
    if (segments_.empty()) return 0.0;
    size_t i = 0;
    while (i + 1 < segments_.size() && segments_[i + 1].beat0 <= beat + kEpsilon) ++i;
    const Segment& s = segments_[i];
    return s.time + (beat - s.beat0) * 60.0 / s.tempo;
}

double TempoMap::barAt(double seconds) const {
    if (segments_.empty()) return 0.0;
    const Segment& s = at(seconds);
    return s.bar0 + (seconds - s.time) * s.tempo / 60.0 / s.beats;
}

double TempoMap::timeOfBar(double bar) const {
    if (segments_.empty()) return 0.0;
    size_t i = 0;
    while (i + 1 < segments_.size() && segments_[i + 1].bar0 <= bar + kEpsilon) ++i;
    const Segment& s = segments_[i];
    return s.time + (bar - s.bar0) * s.beats * 60.0 / s.tempo;
}

double TempoMap::tempoAt(double seconds) const { return segments_.empty() ? 0.0 : at(seconds).tempo; }

void TempoMap::meterAt(double seconds, int& beats, int& note) const {
    if (segments_.empty()) {
        beats = 4, note = 4;
        return;
    }
    const Segment& s = at(seconds);
    beats = s.beats, note = s.note;
}

double TempoMap::nextBeat(double seconds) const {
    if (segments_.empty()) return seconds;
    return timeOfBeat(std::ceil(beatAt(seconds) - kEpsilon));
}

double TempoMap::nextBar(double seconds) const {
    if (segments_.empty()) return seconds;
    return timeOfBar(std::ceil(barAt(seconds) - kEpsilon));
}

}  // namespace me::audio
