#include "me/audio/AudioEvent.h"

#include <algorithm>
#include <fstream>

#include <nlohmann/json.hpp>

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

}  // namespace

// ------------------------------------------------------------------------------------ events

json AudioEventDesc::toJson() const {
    json soundsJson = json::array();
    for (const AudioEventSound& s : sounds) {
        json sj{{"source", AssetDatabase::idToString(s.source)}};
        if (s.weight != 1.0f) sj["weight"] = s.weight;
        soundsJson.push_back(std::move(sj));
    }
    return json{
        {"version", 1},
        {"sounds", soundsJson},
        {"playlist", playlistName(playlist)},
        {"volumeDb", volumeDb},
        {"volumeRandomDb", volumeRandomDb},
        {"pitchSemitones", pitchSemitones},
        {"pitchRandomSemitones", pitchRandomSemitones},
        {"loop", loop},
        {"stream", stream},
        {"bus", bus},
        {"spatial", spatial},
        {"spatialBlend", spatialBlend},
        {"minDistance", minDistance},
        {"maxDistance", maxDistance},
        {"rolloff", rolloffName(rolloff)},
        {"hrtf", hrtf},
        {"airAbsorption", airAbsorption},
        {"maxInstances", maxInstances},
        {"stealing", stealing == Stealing::None ? "none" : "oldest"},
        {"cooldown", cooldown},
        {"fadeIn", fadeIn},
        {"fadeOut", fadeOut},
    };
}

AudioEventDesc AudioEventDesc::fromJson(const json& j) {
    AudioEventDesc d;
    if (!j.is_object()) return d;
    if (auto it = j.find("sounds"); it != j.end() && it->is_array()) {
        for (const json& sj : *it) {
            AudioEventSound s;
            if (sj.is_string()) {
                s.source = AssetDatabase::idFromString(sj.get<std::string>());
            } else if (sj.is_object()) {
                s.source = AssetDatabase::idFromString(readValue<std::string>(sj, "source", ""));
                s.weight = std::max(0.0f, readValue(sj, "weight", 1.0f));
            }
            d.sounds.push_back(s);
        }
    }
    d.playlist = playlistFrom(readValue<std::string>(j, "playlist", "random"));
    jsonRead(j, "volumeDb", d.volumeDb);
    jsonRead(j, "volumeRandomDb", d.volumeRandomDb);
    jsonRead(j, "pitchSemitones", d.pitchSemitones);
    jsonRead(j, "pitchRandomSemitones", d.pitchRandomSemitones);
    jsonRead(j, "loop", d.loop);
    jsonRead(j, "stream", d.stream);
    jsonRead(j, "bus", d.bus);
    jsonRead(j, "spatial", d.spatial);
    jsonRead(j, "spatialBlend", d.spatialBlend);
    jsonRead(j, "minDistance", d.minDistance);
    jsonRead(j, "maxDistance", d.maxDistance);
    d.rolloff = rolloffFrom(readValue<std::string>(j, "rolloff", "inverse"));
    jsonRead(j, "hrtf", d.hrtf);
    jsonRead(j, "airAbsorption", d.airAbsorption);
    jsonRead(j, "maxInstances", d.maxInstances);
    d.stealing = readValue<std::string>(j, "stealing", "oldest") == "none" ? Stealing::None : Stealing::Oldest;
    jsonRead(j, "cooldown", d.cooldown);
    jsonRead(j, "fadeIn", d.fadeIn);
    jsonRead(j, "fadeOut", d.fadeOut);
    // keep hand-edited values sane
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

// ------------------------------------------------------------------------------------ mixer

json MixerDesc::toJson() const {
    json busesJson = json::array();
    for (const BusDesc& b : buses) busesJson.push_back({{"name", b.name}, {"volumeDb", b.volumeDb}});
    return json{{"version", 1}, {"masterVolumeDb", masterVolumeDb}, {"buses", busesJson}};
}

MixerDesc MixerDesc::fromJson(const json& j) {
    MixerDesc m;
    jsonRead(j, "masterVolumeDb", m.masterVolumeDb);
    const auto it = j.is_object() ? j.find("buses") : j.end();
    if (j.is_object() && it != j.end() && it->is_array()) {
        for (const json& bj : *it) {
            BusDesc b;
            jsonRead(bj, "name", b.name);
            jsonRead(bj, "volumeDb", b.volumeDb);
            if (b.name.empty() || b.name == "Master") continue;
            if (std::any_of(m.buses.begin(), m.buses.end(), [&](const BusDesc& o) { return o.name == b.name; })) continue;
            m.buses.push_back(std::move(b));
        }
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
    json j{{"version", 1}, {"sampleRate", sampleRate}, {"frameSize", frameSize}, {"maxVoices", maxVoices}};
    j["spatializer"] = spatializer.is_object() ? spatializer : json::object();
    return j;
}

AudioProjectSettings AudioProjectSettings::fromJson(const json& j) {
    AudioProjectSettings s;
    jsonRead(j, "sampleRate", s.sampleRate);
    jsonRead(j, "frameSize", s.frameSize);
    jsonRead(j, "maxVoices", s.maxVoices);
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
