#include "me/audio/AudioEvent.h"

#include <algorithm>
#include <fstream>

#include "me/core/Hash.h"
#include "me/core/Json.h"

namespace me::audio {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const char* playlistName(Playlist p) { return p == Playlist::Shuffle ? "shuffle" : p == Playlist::Sequential ? "sequential" : "random"; }
Playlist playlistFrom(const std::string& s) { return s == "shuffle" ? Playlist::Shuffle : s == "sequential" ? Playlist::Sequential : Playlist::Random; }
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

json instrumentToJson(const AudioInstrument& in) {
    json j{{"start", in.start}, {"length", in.length}, {"sounds", soundsToJson(in.sounds)}, {"playlist", playlistName(in.playlist)}, {"loop", in.loop}};
    if (!in.name.empty()) j["name"] = in.name;
    if (in.volumeDb != 0.0f) j["volumeDb"] = in.volumeDb;
    if (in.volumeRandomDb != 0.0f) j["volumeRandomDb"] = in.volumeRandomDb;
    if (in.pitchSemitones != 0.0f) j["pitchSemitones"] = in.pitchSemitones;
    if (in.pitchRandomSemitones != 0.0f) j["pitchRandomSemitones"] = in.pitchRandomSemitones;
    if (in.fadeIn != 0.0f) j["fadeIn"] = in.fadeIn;
    if (in.fadeOut != 0.0f) j["fadeOut"] = in.fadeOut;
    if (in.probability != 1.0f) j["probability"] = in.probability;
    if (!in.conditionParameter.empty())
        j["condition"] = {{"parameter", in.conditionParameter}, {"min", in.conditionMin}, {"max", in.conditionMax}};
    return j;
}

AudioInstrument instrumentFromJson(const json& j) {
    AudioInstrument in;
    jsonRead(j, "name", in.name);
    jsonRead(j, "start", in.start);
    jsonRead(j, "length", in.length);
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
    in.volumeRandomDb = std::clamp(in.volumeRandomDb, 0.0f, 48.0f);
    in.pitchRandomSemitones = std::clamp(in.pitchRandomSemitones, 0.0f, 24.0f);
    in.fadeIn = std::max(0.0f, in.fadeIn);
    in.fadeOut = std::max(0.0f, in.fadeOut);
    in.probability = std::clamp(in.probability, 0.0f, 1.0f);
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

// ------------------------------------------------------------------------------------ parameters

json AudioParameterDesc::toJson() const {
    json j{{"name", name}, {"min", min}, {"max", max}, {"default", defaultValue}};
    if (seekSpeed > 0.0f) j["seekSpeed"] = seekSpeed;
    return j;
}

AudioParameterDesc AudioParameterDesc::fromJson(const json& j) {
    AudioParameterDesc p;
    jsonRead(j, "name", p.name);
    jsonRead(j, "min", p.min);
    jsonRead(j, "max", p.max);
    jsonRead(j, "default", p.defaultValue);
    jsonRead(j, "seekSpeed", p.seekSpeed);
    if (p.max < p.min) std::swap(p.min, p.max);
    p.defaultValue = std::clamp(p.defaultValue, p.min, p.max);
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
    if (loopRegion || !parameters.empty() || tracks.size() > 1) return false;
    if (tracks.empty()) return true;
    const AudioTrack& t = tracks.front();
    if (!t.automation.empty() || t.instruments.size() > 1 || t.mute || t.volumeDb != 0.0f) return false;
    if (t.instruments.empty()) return true;
    const AudioInstrument& in = t.instruments.front();
    return in.start == 0.0f && in.length == 0.0f && in.conditionParameter.empty() && in.probability >= 1.0f && in.volumeDb == 0.0f &&
           in.pitchSemitones == 0.0f && in.volumeRandomDb == 0.0f && in.pitchRandomSemitones == 0.0f && in.fadeIn == 0.0f && in.fadeOut == 0.0f;
}

AudioInstrument& AudioEventDesc::simpleInstrument() {
    if (tracks.empty()) tracks.push_back(AudioTrack{});
    if (tracks.front().instruments.empty()) tracks.front().instruments.push_back(AudioInstrument{});
    return tracks.front().instruments.front();
}

bool AudioEventDesc::loops() const {
    if (loopRegion) return true;
    for (const AudioTrack& t : tracks)
        for (const AudioInstrument& in : t.instruments)
            if (in.loop && in.length <= 0.0f) return true;
    return false;
}

float AudioEventDesc::timelineLength(float soundLength) const {
    float end = loopRegion ? loopEnd : 0.0f;
    for (const AudioTrack& t : tracks)
        for (const AudioInstrument& in : t.instruments) end = std::max(end, in.start + (in.length > 0.0f ? in.length : soundLength));
    return end;
}

const AudioParameterDesc* AudioEventDesc::findParameter(const std::string& name) const {
    for (const AudioParameterDesc& p : parameters)
        if (p.name == name) return &p;
    return nullptr;
}

std::vector<AssetId> AudioEventDesc::allSounds() const {
    std::vector<AssetId> out;
    for (const AudioTrack& t : tracks)
        for (const AudioInstrument& in : t.instruments)
            for (const AudioEventSound& s : in.sounds)
                if (s.source && std::find(out.begin(), out.end(), s.source) == out.end()) out.push_back(s.source);
    return out;
}

json AudioEventDesc::toJson() const {
    json tracksJson = json::array();
    for (const AudioTrack& t : tracks) {
        json instruments = json::array();
        for (const AudioInstrument& in : t.instruments) instruments.push_back(instrumentToJson(in));
        json tj{{"name", t.name}, {"instruments", instruments}};
        if (t.volumeDb != 0.0f) tj["volumeDb"] = t.volumeDb;
        if (t.mute) tj["mute"] = true;
        if (!t.automation.empty()) {
            json curves = json::array();
            for (const AutomationCurve& c : t.automation) curves.push_back(curveToJson(c));
            tj["automation"] = curves;
        }
        tracksJson.push_back(std::move(tj));
    }
    json j{
        {"version", 2},
        {"tracks", tracksJson},
        {"parameters", parametersToJson(parameters)},
        {"volumeDb", volumeDb},
        {"volumeRandomDb", volumeRandomDb},
        {"pitchSemitones", pitchSemitones},
        {"pitchRandomSemitones", pitchRandomSemitones},
        {"stream", stream},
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
        {"maxInstances", maxInstances},
        {"stealing", stealing == Stealing::None ? "none" : "oldest"},
        {"cooldown", cooldown},
        {"fadeIn", fadeIn},
        {"fadeOut", fadeOut},
    };
    if (loopRegion) j["loopRegion"] = {{"start", loopStart}, {"end", loopEnd}};
    return j;
}

AudioEventDesc AudioEventDesc::fromJson(const json& j) {
    AudioEventDesc d;
    if (!j.is_object()) return d;
    for (const json& tj : arrayOf(j, "tracks")) {
        AudioTrack t;
        jsonRead(tj, "name", t.name);
        jsonRead(tj, "volumeDb", t.volumeDb);
        jsonRead(tj, "mute", t.mute);
        for (const json& ij : arrayOf(tj, "instruments")) t.instruments.push_back(instrumentFromJson(ij));
        for (const json& cj : arrayOf(tj, "automation")) t.automation.push_back(curveFromJson(cj));
        d.tracks.push_back(std::move(t));
    }
    // stage 1 files: {"sounds": [...], "playlist", "loop"} = one track, one instrument at 0 s
    if (!j.contains("tracks") && j.contains("sounds")) {
        AudioInstrument& in = d.simpleInstrument();
        in.sounds = soundsFromJson(arrayOf(j, "sounds"));
        in.playlist = playlistFrom(readValue<std::string>(j, "playlist", "random"));
        jsonRead(j, "loop", in.loop);
    }
    d.parameters = parametersFromJson(arrayOf(j, "parameters"));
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
    d.cooldown = std::max(0.0f, d.cooldown);
    d.fadeIn = std::max(0.0f, d.fadeIn);
    d.fadeOut = std::max(0.0f, d.fadeOut);
    return d;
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

const SnapshotDesc* MixerDesc::findSnapshot(const std::string& name) const {
    for (const SnapshotDesc& s : snapshots)
        if (s.name == name) return &s;
    return nullptr;
}

json MixerDesc::toJson() const {
    json busesJson = json::array();
    for (const BusDesc& b : buses) busesJson.push_back({{"name", b.name}, {"volumeDb", b.volumeDb}});
    json snapshotsJson = json::array();
    for (const SnapshotDesc& s : snapshots) {
        json sb = json::array();
        for (const SnapshotBus& b : s.buses) {
            json bj{{"bus", b.bus}, {"volumeDb", b.volumeDb}};
            if (b.lowpassHz > 0.0f) bj["lowpassHz"] = b.lowpassHz;
            sb.push_back(std::move(bj));
        }
        snapshotsJson.push_back({{"name", s.name}, {"fadeIn", s.fadeIn}, {"fadeOut", s.fadeOut}, {"buses", sb}});
    }
    return json{{"version", 2}, {"masterVolumeDb", masterVolumeDb}, {"buses", busesJson}, {"snapshots", snapshotsJson}};
}

MixerDesc MixerDesc::fromJson(const json& j) {
    MixerDesc m;
    jsonRead(j, "masterVolumeDb", m.masterVolumeDb);
    for (const json& bj : arrayOf(j, "buses")) {
        BusDesc b;
        jsonRead(bj, "name", b.name);
        jsonRead(bj, "volumeDb", b.volumeDb);
        if (b.name.empty() || b.name == "Master") continue;
        if (std::any_of(m.buses.begin(), m.buses.end(), [&](const BusDesc& o) { return o.name == b.name; })) continue;
        m.buses.push_back(std::move(b));
    }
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
    m.buses = {{"Music", 0.0f}, {"SFX", 0.0f}, {"Ambience", 0.0f}, {"UI", 0.0f}};
    return m;
}

// ------------------------------------------------------------------------------------ project

json AudioProjectSettings::toJson() const {
    json j{{"version", 2}, {"sampleRate", sampleRate}, {"frameSize", frameSize}, {"maxVoices", maxVoices}};
    j["parameters"] = parametersToJson(globalParameters);
    j["spatializer"] = spatializer.is_object() ? spatializer : json::object();
    return j;
}

AudioProjectSettings AudioProjectSettings::fromJson(const json& j) {
    AudioProjectSettings s;
    jsonRead(j, "sampleRate", s.sampleRate);
    jsonRead(j, "frameSize", s.frameSize);
    jsonRead(j, "maxVoices", s.maxVoices);
    s.globalParameters = parametersFromJson(arrayOf(j, "parameters"));
    if (j.is_object())
        if (auto it = j.find("spatializer"); it != j.end() && it->is_object()) s.spatializer = *it;
    if (!s.spatializer.is_object()) s.spatializer = json::object();
    s.sampleRate = std::clamp<uint32_t>(s.sampleRate, 8000, 192000);
    s.frameSize = std::clamp<uint32_t>(s.frameSize, 64, 4096);
    s.maxVoices = std::clamp(s.maxVoices, 1, 4096);
    return s;
}

bool readJsonFile(const fs::path& file, json& out, std::string* error) {
    std::ifstream in(file, std::ios::binary);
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
