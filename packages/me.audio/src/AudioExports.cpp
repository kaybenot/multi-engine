// The C functions the package's C# assembly (MultiEngine.Audio) calls with [DllImport("me.audio")].
// host: the ClientHost* of the calling world (isServer == 0) or the MapInstance*: the server plays
// nothing, so its calls do nothing (the AudioEmitter component replicates instead).
#include <string_view>

#include "me/audio/AudioEngine.h"
#include "me/audio/AudioSystem.h"
#include "me/core/Export.h"
#include "me/replication/ClientHost.h"

using namespace me;
using namespace me::audio;

namespace {
AudioSystem* systemOf(void* host, int32_t isServer) {
    if (!host || isServer) return nullptr;
    return static_cast<ClientHost*>(host)->findSystem<AudioSystem>();
}
}  // namespace

// Plays an audio event. position3: where (null = at the listener, 2D); attach: an entity the sound
// follows (0 = none); names / values: start values of local parameters (count of them). Returns the
// sound's id (0: nothing plays).
extern "C" ME_EXPORT uint64_t meAudioPlay(void* host, int32_t isServer, uint64_t event, const float* position3, uint32_t attach, float volume,
                                          float pitch, const char* const* names, const float* values, int32_t count) {
    AudioSystem* system = systemOf(host, isServer);
    if (!system) return 0;
    PlayParams p;
    p.volume = volume;
    p.pitch = pitch;
    for (int32_t i = 0; names && values && i < count; ++i)
        if (names[i]) p.parameters.emplace_back(names[i], values[i]);
    if (position3) {
        p.positioned = true;
        p.position = {position3[0], position3[1], position3[2]};
    }
    return system->play(event, p, attach);
}

extern "C" ME_EXPORT void meAudioStop(uint64_t id, int32_t immediate) { AudioEngine::instance().stop(id, immediate != 0); }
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
