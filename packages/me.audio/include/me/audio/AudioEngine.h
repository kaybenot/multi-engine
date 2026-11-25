#pragma once
// The audio engine of a process: one output device, the mixer (Master + the buses of Mixer.json, with
// snapshots) and every event that plays. A playing event (an instance) runs its timeline: it starts
// the instruments its playhead reaches (sample-accurately, a little ahead of time), jumps back in its
// loop region, evaluates its parameters' automation and trigger conditions. Worlds share it: each client world (AudioSystem) and the editor's
// previews play through it, and each has its own listener. It starts on the first sound (a
// process that never plays one - the dedicated server, tests - never opens a device) and reads the
// project's Audio/ folder through the active AssetDatabase.
//
// Main thread only (the game loop, C# systems, the editor). Mixing runs on miniaudio's audio
// thread; 3D sounds go through a SpatialVoice (Spatializer.h) there.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Spatializer.h"
#include "me/core/Types.h"

namespace me::audio {

using InstanceId = uint64_t;  // 0 = none

// Who plays a sound: a client world, the editor's preview, ... Sounds of an owner hear its listener
// and stop with it (stopOwner).
using Owner = const void*;

struct Listener {
    Vec3 position;
    Vec3 forward{0, 0, -1};
    Vec3 up{0, 1, 0};
};

struct PlayParams {
    Owner owner = nullptr;
    bool positioned = false;  // false: at the listener (heard as 2D, whatever the event says)
    Vec3 position;
    Vec3 forward{0, 0, -1};
    float volume = 1.0f;  // multiplies the event's volume
    float pitch = 1.0f;   // multiplies the event's pitch
    std::vector<std::pair<std::string, float>> parameters;  // start values of local parameters
};

struct StartOptions {
    bool noDevice = false;  // tests: mix into readFrames() instead of a device
    std::filesystem::path audioDir;  // empty: <active AssetDatabase>/Audio
};

struct AudioStats {
    bool running = false;
    std::string device;
    std::string spatializer;  // "Steam Audio", or "built-in panner"
    uint32_t sampleRate = 0;
    uint32_t frameSize = 0;
    int instances = 0;
    int voices3d = 0;
    int sounds = 0;  // instruments playing (an instance can play several)
    std::vector<std::pair<std::string, float>> snapshots;  // active snapshots and their intensity
    std::string acoustics;  // the spatializer's acoustics now (Spatializer::status())
};

class AudioEngine {
public:
    static AudioEngine& instance();

    // Opens the output device with the project's settings (Audio/audio.project.json). play() starts
    // the engine by itself; call this to choose options (tests) or to restart with new settings.
    bool start(const StartOptions& options = {}, std::string* error = nullptr);
    void shutdown();  // stops every sound and closes the device
    bool running() const;

    // Plays an audio event. 0 when it cannot (no such event, a voice limit, the cooldown, no device).
    InstanceId play(AssetId event, const PlayParams& params);
    // Plays an event description that is not (yet) a file, e.g. the editor's preview of what it edits.
    // `key` stands for the event in voice limits and playlists.
    InstanceId play(AssetId key, std::shared_ptr<const AudioEventDesc> desc, const PlayParams& params);
    // Plays a sound file as it is (2D, Master): the editor's preview of Audio/Sources.
    InstanceId playSound(AssetId sound, const PlayParams& params);
    void stop(InstanceId id, bool immediate = false);  // with the event's fade-out unless immediate
    void stopOwner(Owner owner, bool immediate = false);
    void stopAll(bool immediate = true);
    bool playing(InstanceId id) const;
    void setPosition(InstanceId id, Vec3 position, Vec3 forward);
    void setVolume(InstanceId id, float volume);
    void setPitch(InstanceId id, float pitch);
    // Lets an event play to its end: its loop region stops looping, looping instruments end after
    // their current round.
    void release(InstanceId id);

    // ---- parameters: local ones of an instance (the event's own) and global ones (audio.project.json)
    void setParameter(InstanceId id, std::string_view name, float value, bool immediate = false);
    float parameter(InstanceId id, std::string_view name) const;  // the value it is at now (seeking)
    void setGlobalParameter(std::string_view name, float value, bool immediate = false);
    float globalParameter(std::string_view name) const;
    // Where the instance's playhead is on the event's timeline (seconds; -1: not playing).
    float timelinePosition(InstanceId id) const;

    // ---- snapshots of Mixer.json: blend in / out with their fades
    void startSnapshot(std::string_view name, float intensity = 1.0f);
    void stopSnapshot(std::string_view name);
    float snapshotIntensity(std::string_view name) const;  // 0 = off

    void setListener(Owner owner, const Listener& listener);
    // Owners that are game worlds (AudioSystem registers its client world): setFocus mutes the other
    // worlds, never editor previews.
    void addWorld(Owner owner);
    // The acoustic geometry of a world (AudioSystem: its AcousticGeometry boxes, every frame; only
    // changes are passed on). The spatializer simulates with the geometry of the world heard.
    void setGeometry(Owner world, const std::vector<AcousticBox>& boxes);
    void removeWorld(Owner owner);
    // Only this world's sounds are heard (the editor: the client in the Game view). Null: all.
    void setFocus(Owner owner);
    Owner focus() const;

    // Silences the whole output (the device keeps running, sounds keep their timing): the editor in the
    // background (docs/design/agent-mode.md). Kept across start() / shutdown().
    void setMuted(bool muted);
    bool muted() const;

    // Mixer: volumes of the buses of Mixer.json (linear, 1 = as designed). "" or "Master" = master.
    void setBusVolume(std::string_view bus, float volume);
    float busVolume(std::string_view bus) const;
    std::vector<std::string> buses() const;

    // Every frame (main thread): removes finished sounds, hands new positions to the audio thread.
    void update();

    // Seconds of a sound file (decoded once and cached; 0 when it cannot be read). Editors draw with it.
    float soundLength(AssetId sound);

    // The event's description (cached; reloaded when its file changes). Null if missing or broken.
    std::shared_ptr<const AudioEventDesc> event(AssetId id);
    // Reread Mixer.json / events after an edit (the editor calls it).
    void reloadProject();

    AudioStats stats() const;

    // setSpatializer() calls it: stops every sound and moves to the new spatializer.
    void spatializerChanged();

    // Tests (StartOptions::noDevice): mixes `frames` stereo frames into `out` (interleaved).
    uint32_t readFrames(float* out, uint32_t frames);

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

private:
    AudioEngine();
    ~AudioEngine();  // never: the engine lives until the process ends (shutdown() closes the device)
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me::audio
