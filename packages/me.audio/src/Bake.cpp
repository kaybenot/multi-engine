#include "me/audio/Bake.h"

#include <algorithm>
#include <filesystem>
#include <set>

#include "me/assets/AssetDatabase.h"
#include "me/audio/Plugin.h"
#include "me/core/Hash.h"

namespace me::audio {

namespace {

bool contains(const std::vector<int>& list, size_t i) { return std::find(list.begin(), list.end(), static_cast<int>(i)) != list.end(); }

bool targetsTrack(const Modulation& m, const std::string& trackId) { return m.target.size() > trackId.size() && m.target.compare(0, trackId.size() + 1, trackId + ".") == 0; }

// The track ids that something of the event listens to: sidechain keys of every chain, followers.
std::set<std::string> listenedTo(const AudioEventDesc& d) {
    std::set<std::string> out;
    auto chain = [&](const std::vector<EffectElement>& c) {
        for (const EffectElement& e : c)
            if (!e.sidechain.empty()) out.insert(e.sidechain);
    };
    chain(d.chain);
    for (const AudioTrack& t : d.tracks) chain(t.chain);
    for (const Modulation& m : d.modulations)
        if (m.enabled && m.source == ModSource::Follower && !m.follow.empty()) out.insert(m.follow);
    return out;
}

}  // namespace

std::string eventLiveReason(const AudioEventDesc& d) {
    if (d.pitchRandomSemitones > 0.0f) return "its pitch is random";
    for (const Modulation& m : d.modulations)
        if (m.enabled && m.target == "event.pitch") return "its pitch is modulated";
    return {};
}

std::string trackLiveReason(const AudioEventDesc& d, size_t track) {
    if (track >= d.tracks.size()) return "no such track";
    const AudioTrack& t = d.tracks[track];
    if (t.mute) return "muted";
    if (t.clips.empty()) return "nothing to play";
    if (t.layer.active()) return "a layer that follows " + t.layer.parameter;
    if (!t.sends.empty()) return "sends to " + t.sends.front().bus;
    for (const AutomationCurve& a : t.automation)
        if (!a.points.empty()) return "its volume or pitch follows " + a.parameter;
    if (t.isInstrument() && !findPlugin(t.instrument.plugin)) return "its instrument " + t.instrument.plugin + " is missing";
    for (const EffectElement& e : t.chain) {
        if (e.bypass) continue;
        if (!findPlugin(e.plugin)) return "its effect " + e.plugin + " is missing";
        if (!e.sidechain.empty()) return "a sidechain keyed by " + e.sidechain;
    }
    if (listenedTo(d).count(t.id)) return "another part listens to it (sidechain, follower)";
    for (const AudioClip& c : t.clips) {
        if (c.event) return "it nests another event";  // an instance of its own, not a sound of this track
        if (c.probability < 1.0f) return "a clip that plays by chance";
        if (!c.conditionParameter.empty()) return "a clip that follows " + c.conditionParameter;
        if (c.volumeRandomDb > 0.0f || c.pitchRandomSemitones > 0.0f) return "a clip with random volume or pitch";
        if (c.sounds.size() > 1) return "a clip that picks one of several sounds";
        if (c.loop && c.length <= 0.0f) return "a clip that loops until the event stops";
        if (!c.pattern.empty() && !d.findPattern(c.pattern)) return "a clip whose pattern is missing";
    }
    for (const Modulation& m : d.modulations) {
        if (!m.enabled || !targetsTrack(m, t.id)) continue;
        switch (m.source) {
            case ModSource::Parameter: return "modulated by " + m.parameter;
            case ModSource::Random: return "modulated by a random value";
            case ModSource::Envelope: return "modulated by an envelope (it follows the event's release)";
            case ModSource::Follower: return "modulated by a follower";
            case ModSource::Lfo:
                if (m.randomPhase) return "modulated by an LFO with a random phase";
                break;
            case ModSource::Time: break;
        }
    }
    // a track of sounds without effects costs a voice per clip either way: baking it saves nothing
    const bool effects = std::any_of(t.chain.begin(), t.chain.end(), [](const EffectElement& e) { return !e.bypass; });
    if (!t.isInstrument() && !effects) return "nothing to save: it plays its sounds as they are";
    return {};
}

std::vector<int> tracksToBake(const AudioEventDesc& d) {
    std::vector<int> out;
    if (d.bake == BakeMode::Never) return out;
    if (d.bake == BakeMode::Auto && !eventLiveReason(d).empty()) return out;
    for (size_t t = 0; t < d.tracks.size(); ++t) {
        const AudioTrack& track = d.tracks[t];
        if (d.bake == BakeMode::Always) {
            // everything that sounds, at the parameters' defaults; layers stay live (they are what adapts), and so
            // do tracks that nest events (instances of their own)
            if (track.mute || track.clips.empty() || track.layer.active()) continue;
            if (std::any_of(track.clips.begin(), track.clips.end(), [](const AudioClip& c) { return c.event != 0; })) continue;
            if (track.isInstrument() && !findPlugin(track.instrument.plugin)) continue;
            out.push_back(static_cast<int>(t));
        } else if (trackLiveReason(d, t).empty()) {
            out.push_back(static_cast<int>(t));
        }
    }
    return out;
}

AudioEventDesc stemEvent(const AudioEventDesc& d, const std::vector<int>& tracks) {
    AudioEventDesc s = d;
    s.tracks.clear();
    std::set<std::string> kept;
    for (size_t t = 0; t < d.tracks.size(); ++t) {
        if (!contains(tracks, t)) continue;
        AudioTrack track = d.tracks[t];
        track.mute = false;
        track.frozen = false;
        track.sends.clear();
        track.layer = LayerCondition{};
        track.name.clear();
        track.latency = 0.0f;  // (a frozen track is rendered from what it was made of)
        kept.insert(track.id);
        s.tracks.push_back(std::move(track));
    }
    // what stays live around the render
    s.chain.clear();
    s.volumeDb = 0.0f;
    s.volumeRandomDb = 0.0f;
    s.fadeIn = 0.0f;
    s.spatial = false;
    s.bus.clear();
    s.stream = false;
    s.cooldown = 0.0f;
    s.maxInstances = 0;
    s.bake = BakeMode::Never;
    s.files.clear();
    // the timeline straight through
    s.loopRegion = false;
    for (AudioSection& sec : s.sections) sec.loop = false;
    s.transitions.clear();
    // modulations of the rendered tracks and of the pitch (the render keeps the event's pitch)
    s.modulations.erase(std::remove_if(s.modulations.begin(), s.modulations.end(),
                                       [&](const Modulation& m) {
                                           if (m.target == "event.pitch") return false;
                                           for (const std::string& id : kept)
                                               if (targetsTrack(m, id)) return false;
                                           return true;
                                       }),
                        s.modulations.end());
    // patterns no rendered clip plays
    std::set<std::string> used;
    for (const AudioTrack& t : s.tracks)
        for (const AudioClip& c : t.clips)
            if (!c.pattern.empty()) used.insert(c.pattern);
    s.patterns.erase(std::remove_if(s.patterns.begin(), s.patterns.end(), [&](const AudioPattern& p) { return !used.count(p.id); }), s.patterns.end());
    return s;
}

uint64_t stemHash(const AudioEventDesc& d, const std::vector<int>& tracks, const std::vector<std::pair<std::string, float>>& parameters) {
    const AudioEventDesc s = stemEvent(d, tracks);
    uint64_t h = fnv1a64(s.toJson().dump());
    for (const auto& [name, value] : parameters) {
        h = fnv1a64(name, h);
        h = hashCombine(h, static_cast<uint64_t>(static_cast<int64_t>(value * 10000.0f)));
    }
    // the sound files as they are now (a sound replaced on disk makes a new render)
    if (AssetDatabase* assets = activeAssets())
        for (AssetId sound : s.allSounds())
            if (const AssetInfo* info = assets->find(sound)) {
                std::error_code ec;
                const auto size = std::filesystem::file_size(info->path, ec);
                const auto time = std::filesystem::last_write_time(info->path, ec);
                h = hashCombine(h, ec ? 0 : static_cast<uint64_t>(size));
                h = hashCombine(h, ec ? 0 : static_cast<uint64_t>(time.time_since_epoch().count()));
            }
    return h;
}

void freezeTrack(AudioEventDesc& d, size_t track, AssetId sound, float seconds, float latency) {
    if (track >= d.tracks.size()) return;
    AudioTrack& t = d.tracks[track];
    AudioClip clip;
    clip.id = "frozen";
    clip.start = 0.0f;
    clip.length = seconds;
    clip.sounds = {AudioEventSound{sound}};
    clip.pitchSemitones = -d.pitchSemitones;  // the render has the event's pitch in it already
    t.clips = {clip};
    t.instrument = EffectElement{};
    t.chain.clear();
    t.automation.clear();
    t.volumeDb = 0.0f;
    t.latency = latency;
    const std::string id = t.id;
    d.modulations.erase(std::remove_if(d.modulations.begin(), d.modulations.end(), [&](const Modulation& m) { return targetsTrack(m, id); }), d.modulations.end());
}

void replaceWithBaked(AudioEventDesc& d, const std::vector<int>& tracks, AssetId sound, float seconds, float latency) {
    std::set<std::string> removed;
    for (int t = static_cast<int>(d.tracks.size()) - 1; t >= 0; --t)
        if (contains(tracks, static_cast<size_t>(t))) {
            removed.insert(d.tracks[static_cast<size_t>(t)].id);
            d.tracks.erase(d.tracks.begin() + t);
        }
    d.modulations.erase(std::remove_if(d.modulations.begin(), d.modulations.end(),
                                       [&](const Modulation& m) {
                                           for (const std::string& id : removed)
                                               if (targetsTrack(m, id)) return true;
                                           return false;
                                       }),
                        d.modulations.end());
    AudioTrack baked;
    baked.id = "baked";
    baked.name = "Baked";
    baked.latency = latency;
    AudioClip clip;
    clip.id = "baked";
    clip.length = seconds;
    clip.sounds = {AudioEventSound{sound}};
    clip.pitchSemitones = -d.pitchSemitones;
    baked.clips = {clip};
    d.tracks.push_back(baked);
    std::set<std::string> used;
    for (const AudioTrack& t : d.tracks)
        for (const AudioClip& c : t.clips)
            if (!c.pattern.empty()) used.insert(c.pattern);
    d.patterns.erase(std::remove_if(d.patterns.begin(), d.patterns.end(), [&](const AudioPattern& p) { return !used.count(p.id); }), d.patterns.end());
    d.assignIds();
}

}  // namespace me::audio
