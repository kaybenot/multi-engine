// The C functions the package's C# assembly (MultiEngine.Audio) calls with [DllImport("me.audio")].
// host: the WorldHost of the calling world (a client's when isServer == 0): the server plays
// nothing, so its calls do nothing (the AudioEmitter component replicates instead).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "me/audio/AudioEngine.h"
#include "me/audio/AudioSystem.h"
#include "me/core/Export.h"
#include "me/runtime/WorldHost.h"

using namespace me;
using namespace me::audio;

namespace {
AudioSystem* systemOf(void* host, int32_t isServer) {
    if (!host || isServer) return nullptr;
    return worldHostOf(host)->findHostSystem<AudioSystem>();
}
}  // namespace

// Plays an audio event. position3: where (null = at the listener, 2D); attach: an entity the sound
// follows (0 = none); names / values: start values of local parameters (count of them); startTime: seconds
// of the event's timeline to start from. Returns the sound's id (0: nothing plays).
extern "C" ME_EXPORT uint64_t meAudioPlay(void* host, int32_t isServer, uint64_t event, const float* position3, uint32_t attach, float volume,
                                          float pitch, const char* const* names, const float* values, int32_t count, float startTime) {
    AudioSystem* system = systemOf(host, isServer);
    if (!system) return 0;
    PlayParams p;
    p.volume = volume;
    p.pitch = pitch;
    p.startTime = startTime;
    for (int32_t i = 0; names && values && i < count; ++i)
        if (names[i]) p.parameters.emplace_back(names[i], values[i]);
    if (position3) {
        p.positioned = true;
        p.position = {position3[0], position3[1], position3[2]};
    }
    return system->play(event, p, attach);
}

extern "C" ME_EXPORT void meAudioStop(uint64_t id, int32_t immediate) { AudioEngine::instance().stop(id, immediate != 0); }

// Music (stage 5 of the audio workstation): transitions, the clock, stingers, the music player, labels.
extern "C" ME_EXPORT int32_t meAudioTransitionTo(uint64_t id, const char* target, int32_t quantize) {
    return target && AudioEngine::instance().transitionTo(id, target, quantize) ? 1 : 0;
}
// out: timeline, tempo, bar, beat, beatsPerBar, beatNote, barPhase, sectionTime (8 values); section: its name
// (UTF-8, up to size - 1 bytes). 0 when it does not play.
extern "C" ME_EXPORT int32_t meAudioMusicPosition(uint64_t id, double* out8, char* section, int32_t size) {
    MusicPosition p;
    if (!AudioEngine::instance().musicPosition(id, p)) return 0;
    if (out8) {
        out8[0] = p.timeline;
        out8[1] = p.tempo;
        out8[2] = p.bar;
        out8[3] = p.beat;
        out8[4] = p.beatsPerBar;
        out8[5] = p.beatNote;
        out8[6] = p.barPhase;
        out8[7] = p.sectionTime;
    }
    if (section && size > 0) std::snprintf(section, static_cast<size_t>(size), "%s", p.section.c_str());
    return 1;
}
extern "C" ME_EXPORT uint64_t meAudioPlayStinger(void* host, int32_t isServer, uint64_t music, uint64_t event, int32_t quantize, float volume) {
    AudioSystem* system = systemOf(host, isServer);
    if (!system) return 0;
    PlayParams p;
    p.owner = system->owner();
    p.volume = volume;
    return AudioEngine::instance().playStinger(music, event, static_cast<Quantize>(std::clamp(quantize, 0, 4)), p);
}
extern "C" ME_EXPORT int32_t meAudioSetParameterLabel(uint64_t id, const char* name, const char* label, int32_t immediate) {
    return name && label && AudioEngine::instance().setParameterLabel(id, name, label, immediate != 0) ? 1 : 0;
}
extern "C" ME_EXPORT double meAudioTime() { return AudioEngine::instance().audioTime(); }
extern "C" ME_EXPORT double meAudioOutputLatency() { return AudioEngine::instance().outputLatency(); }
extern "C" ME_EXPORT uint64_t meAudioMusicPlay(void* host, int32_t isServer, const char* channel, uint64_t event, float crossfade, int32_t quantize) {
    AudioSystem* system = systemOf(host, isServer);
    return system ? system->playMusic(channel ? channel : "Music", event, crossfade, quantize) : 0;
}
extern "C" ME_EXPORT void meAudioMusicStop(void* host, int32_t isServer, const char* channel, float fade) {
    if (AudioSystem* system = systemOf(host, isServer)) system->stopMusic(channel ? channel : "Music", fade);
}
extern "C" ME_EXPORT uint64_t meAudioMusicCurrent(void* host, int32_t isServer, const char* channel) {
    AudioSystem* system = systemOf(host, isServer);
    return system ? system->music(channel ? channel : "Music") : 0;
}
extern "C" ME_EXPORT void meAudioRelease(uint64_t id) { AudioEngine::instance().release(id); }
extern "C" ME_EXPORT int32_t meAudioIsPlaying(uint64_t id) { return AudioEngine::instance().playing(id) ? 1 : 0; }
extern "C" ME_EXPORT void meAudioSetVolume(uint64_t id, float volume) { AudioEngine::instance().setVolume(id, volume); }
extern "C" ME_EXPORT void meAudioSetPitch(uint64_t id, float pitch) { AudioEngine::instance().setPitch(id, pitch); }
extern "C" ME_EXPORT void meAudioSetPosition(uint64_t id, const float* position3) {
    if (position3) AudioEngine::instance().setPosition(id, {position3[0], position3[1], position3[2]}, {0, 0, -1});
}

// Mixer: bus volumes (linear). bus: a name of Mixer.json, "" / "Master" = master.
extern "C" ME_EXPORT void meAudioSetBusVolume(void* host, int32_t isServer, const char* bus, float volume) {
    if (isServer) return;
    (void)host;
    AudioEngine::instance().setBusVolume(bus ? std::string_view(bus) : std::string_view(), volume);
}
extern "C" ME_EXPORT float meAudioGetBusVolume(const char* bus) {
    return AudioEngine::instance().busVolume(bus ? std::string_view(bus) : std::string_view());
}

// A bus's meters now: peak and RMS of its louder channel (linear), its effects' gain reduction (dB). 0 when there is no
// such bus.
extern "C" ME_EXPORT int32_t meAudioBusLevel(const char* bus, float* peak, float* rms, float* gainReduction) {
    const std::string name = bus && *bus ? bus : "Master";
    for (const BusInfo& b : AudioEngine::instance().busInfos())
        if (b.name == name) {
            if (peak) *peak = std::max(b.peak[0], b.peak[1]);
            if (rms) *rms = std::max(b.rms[0], b.rms[1]);
            if (gainReduction) *gainReduction = b.gainReductionDb;
            return 1;
        }
    return 0;
}
extern "C" ME_EXPORT int32_t meAudioSetBusEffectParameter(void* host, int32_t isServer, const char* bus, const char* element, const char* param, float value) {
    (void)host;
    if (isServer || !element || !param) return 0;
    return AudioEngine::instance().setBusEffectParameter(bus ? std::string_view(bus) : std::string_view(), element, param, value) ? 1 : 0;
}

// 1 if the event exists (an .audioevent under Audio/), with whether it loops and is 3D.
extern "C" ME_EXPORT int32_t meAudioEventInfo(uint64_t event, int32_t* loop, int32_t* spatial) {
    auto desc = AudioEngine::instance().event(event);
    if (!desc) return 0;
    if (loop) *loop = desc->loops() ? 1 : 0;
    if (spatial) *spatial = desc->spatial ? 1 : 0;
    return 1;
}

// Parameters: an instance's own (falls back to the global one of that name) and global ones.
extern "C" ME_EXPORT void meAudioSetParameter(uint64_t id, const char* name, float value, int32_t immediate) {
    if (name) AudioEngine::instance().setParameter(id, name, value, immediate != 0);
}
extern "C" ME_EXPORT float meAudioGetParameter(uint64_t id, const char* name) { return name ? AudioEngine::instance().parameter(id, name) : 0.0f; }
extern "C" ME_EXPORT void meAudioSetGlobalParameter(void* host, int32_t isServer, const char* name, float value, int32_t immediate) {
    (void)host;
    if (!isServer && name) AudioEngine::instance().setGlobalParameter(name, value, immediate != 0);
}
extern "C" ME_EXPORT float meAudioGetGlobalParameter(const char* name) { return name ? AudioEngine::instance().globalParameter(name) : 0.0f; }
extern "C" ME_EXPORT float meAudioTimelinePosition(uint64_t id) { return AudioEngine::instance().timelinePosition(id); }

// Snapshots of Mixer.json (client).
extern "C" ME_EXPORT void meAudioStartSnapshot(void* host, int32_t isServer, const char* name, float intensity) {
    (void)host;
    if (!isServer && name) AudioEngine::instance().startSnapshot(name, intensity);
}
extern "C" ME_EXPORT void meAudioStopSnapshot(void* host, int32_t isServer, const char* name) {
    (void)host;
    if (!isServer && name) AudioEngine::instance().stopSnapshot(name);
}
extern "C" ME_EXPORT float meAudioSnapshotIntensity(const char* name) { return name ? AudioEngine::instance().snapshotIntensity(name) : 0.0f; }

// ---- sounds in memory, pause, seek, the output device (client)
extern "C" ME_EXPORT void meAudioPreload(uint64_t event) { AudioEngine::instance().preload(event); }
extern "C" ME_EXPORT void meAudioUnload(uint64_t event) { AudioEngine::instance().unload(event); }
extern "C" ME_EXPORT int32_t meAudioIsLoaded(uint64_t event) { return AudioEngine::instance().loaded(event) ? 1 : 0; }
// Sound banks (me/audio/SoundBanks.h): a map's events, preloaded (C#: Audio.LoadBank).
extern "C" ME_EXPORT int32_t meAudioLoadBank(const char* name) { return name && AudioEngine::instance().loadBank(name) ? 1 : 0; }
extern "C" ME_EXPORT void meAudioUnloadBank(const char* name) {
    if (name) AudioEngine::instance().unloadBank(name);
}
extern "C" ME_EXPORT int32_t meAudioIsBankLoaded(const char* name) { return name && AudioEngine::instance().bankLoaded(name) ? 1 : 0; }
extern "C" ME_EXPORT void meAudioPause(uint64_t id, int32_t paused) { AudioEngine::instance().pause(id, paused != 0); }
extern "C" ME_EXPORT int32_t meAudioIsPaused(uint64_t id) { return AudioEngine::instance().paused(id) ? 1 : 0; }
extern "C" ME_EXPORT void meAudioSeek(uint64_t id, float seconds) { AudioEngine::instance().seek(id, seconds); }
extern "C" ME_EXPORT void meAudioSetBusPaused(void* host, int32_t isServer, const char* bus, int32_t paused) {
    (void)host;
    if (!isServer) AudioEngine::instance().setBusPaused(bus ? std::string_view(bus) : std::string_view(), paused != 0);
}
extern "C" ME_EXPORT void meAudioSetBusMute(void* host, int32_t isServer, const char* bus, int32_t mute) {
    (void)host;
    if (!isServer) AudioEngine::instance().setBusMute(bus ? std::string_view(bus) : std::string_view(), mute != 0);
}
// The names of the output devices, separated by '\n', into `buffer` (cut to `capacity`); returns the length needed.
extern "C" ME_EXPORT uint32_t meAudioDevices(char* buffer, uint32_t capacity) {
    std::string all;
    for (const std::string& name : AudioEngine::instance().devices()) {
        if (!all.empty()) all += '\n';
        all += name;
    }
    if (buffer && capacity) {
        const uint32_t n = std::min<uint32_t>(capacity - 1, static_cast<uint32_t>(all.size()));
        std::memcpy(buffer, all.data(), n);
        buffer[n] = 0;
    }
    return static_cast<uint32_t>(all.size());
}
extern "C" ME_EXPORT int32_t meAudioSetDevice(const char* name) { return AudioEngine::instance().setDevice(name ? std::string_view(name) : std::string_view()) ? 1 : 0; }
// The device sounds play on now ("" while there is none).
extern "C" ME_EXPORT uint32_t meAudioDevice(char* buffer, uint32_t capacity) {
    const AudioStats st = AudioEngine::instance().stats();
    const std::string name = st.running && !st.silent && st.device != "-" ? st.device : std::string();
    if (buffer && capacity) {
        const uint32_t n = std::min<uint32_t>(capacity - 1, static_cast<uint32_t>(name.size()));
        std::memcpy(buffer, name.data(), n);
        buffer[n] = 0;
    }
    return static_cast<uint32_t>(name.size());
}
