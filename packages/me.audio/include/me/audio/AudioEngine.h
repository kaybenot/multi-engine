#pragma once
// The audio engine of a process: one output device, the mixer (the bus tree of Mixer.json with effects, sends,
// snapshots and meters) and every event that plays.
//
// A playing event (an instance) is logic: it runs its timeline (starts the instruments its playhead reaches,
// sample-accurately, a little ahead of time; jumps back in its loop region), its parameters with their
// automation and trigger conditions. What is mixed are its voices, and only while the instance is real: the
// engine ranks instances by how loud they are heard (volume x distance attenuation, weighted by the event's
// priority) and keeps at most `maxVoices` voices of the most audible ones. The others are virtual: their time
// goes on, nothing is decoded or mixed, and they come back, at the right place, when they are heard again.
//
// Sound files are decoded once into a cache with a memory budget (SoundCache), on a loader thread: playing
// never reads or decodes a file on the caller's thread. Events marked "preload" are decoded when the engine
// starts (or with preload()), the others at their first play.
//
// Time does not depend on the game's frames: a control thread ticks every few milliseconds (timelines,
// parameters, automation, voices, snapshots), so a long frame of the game (loading a map) delays nothing.
// The calls below are safe from any thread (one lock; the control thread holds it for a tick at a time);
// update() once a frame only refreshes what follows the game: 3D positions for the spatializer and its
// acoustics. Without a device (StartOptions::noDevice: tests, offline mixing) there is no control thread:
// update() ticks, and readFrames() is the clock.
//
// Worlds share the engine: each client world (AudioSystem) and the editor's previews play through it, and each
// has its own listener. It starts on the first sound (a process that never plays one - the dedicated server,
// tests - never opens a device) and reads the project's Audio/ folder through the active AssetDatabase. When
// no device can be opened, or the device goes away, the engine keeps running silently and tries again.
#include <array>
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
    WorldPosition position;
    Vec3 forward{0, 0, -1};
    Vec3 up{0, 1, 0};
};

struct PlayParams {
    Owner owner = nullptr;
    bool positioned = false;  // false: at the listener (heard as 2D, whatever the event says)
    WorldPosition position;
    Vec3 forward{0, 0, -1};
    float volume = 1.0f;  // multiplies the event's volume
    float pitch = 1.0f;   // multiplies the event's pitch
    float startTime = 0.0f;  // seconds of the event's timeline to start from
    int64_t atFrame = -1;    // the engine frame its timeline starts at (a stinger on another's bar); -1: now
    float startDelay = 0.0f; // seconds from now its timeline starts (a count-in)
    float fadeIn = -1.0f;    // seconds of fade-in instead of the event's (< 0: the event's); music crossfades
    bool paused = false;     // starts paused (pause(id, false) lets it go)
    std::vector<std::pair<std::string, float>> parameters;  // start values of local parameters
};

// When sound files are decoded: on the loader thread (Async), inside the call that needs them (Sync), or
// Auto: Async with a device, Sync without one (tests mix deterministically).
enum class Loading : uint8_t { Auto, Sync, Async };

struct StartOptions {
    bool noDevice = false;  // tests: mix into readFrames() instead of a device
    std::filesystem::path audioDir;  // empty: <active AssetDatabase>/Audio
    Loading loading = Loading::Auto;
    std::string device;  // the output device by name; empty: the project's (audio.project.json), else the default
    // With noDevice: run the control thread anyway (the caller only mixes with readFrames(), like a device
    // would; update() does not tick). Tests of the engine's timing.
    bool controlThread = false;
    // Seed of the engine's random numbers (playlists, randomized volume and pitch); 0 = a new one every start.
    // Tests and offline renders that must sound the same every time pass one.
    uint32_t seed = 0;
};

struct AudioStats {
    bool running = false;
    bool silent = false;      // no output device could be opened: sounds play into nothing until one appears
    std::string device;
    std::string spatializer;  // "Steam Audio", or "built-in panner"
    uint32_t sampleRate = 0;
    uint32_t frameSize = 0;
    int instances = 0;         // events playing, real and virtual
    int virtualInstances = 0;  // of those, not mixed now
    int voices = 0;            // instruments being mixed (never more than maxVoices)
    int maxVoices = 0;
    int voices3d = 0;          // real 3D instances
    int spatialVoices = 0;     // of those, through the spatializer (never more than maxSpatialVoices)
    int waiting = 0;           // voices waiting for their file to be decoded
    // the cache of decoded sounds
    size_t cacheBytes = 0;
    size_t cacheBudget = 0;
    int cachedSounds = 0;
    int loadingSounds = 0;
    uint64_t decoded = 0;          // files decoded since the engine started
    uint64_t decodedByCaller = 0;  // of those, on a thread that called the engine (0 with asynchronous loading)
    // the mixing callback: milliseconds of the last block, the worst one of the last second, and of the block's length
    float mixMs = 0.0f;
    float mixPeakMs = 0.0f;
    float blockMs = 0.0f;
    uint64_t lateBlocks = 0;  // blocks that took longer to mix than they last (the sound broke up), since the start
    std::vector<std::pair<std::string, float>> snapshots;  // active snapshots and their intensity
    std::string acoustics;  // the spatializer's acoustics now (Spatializer::status())
    // the longest time between two ticks of the control thread since it started: above 100 ms (how far ahead the timeline
    // is scheduled) sounds began late, because the machine was too busy to run the thread
    float controlPauseMs = 0.0f;
};

// The music clock of a playing event with a tempo, markers or sections, for game code: a beat, a bar line, a marker
// or the section changing. `audioTime`: engine seconds (audioTime()) when it is mixed; it is heard
// `outputLatency()` later.
struct MusicEvent {
    enum class Kind : uint8_t { Beat, Bar, Marker, SectionChanged };
    InstanceId instance = 0;
    Owner owner = nullptr;  // the instance's owner (the client world that plays it)
    Kind kind = Kind::Beat;
    int bar = 0;   // 0-based
    int beat = 0;  // 0-based within the bar
    std::string name;  // Marker, SectionChanged
    double audioTime = 0.0;
};

// Where a playing event is in its music.
struct MusicPosition {
    double timeline = 0.0;   // seconds
    double tempo = 0.0;      // beats per minute (0: no tempo)
    int beatsPerBar = 4, beatNote = 4;
    int bar = 0, beat = 0;   // 0-based
    double barPhase = 0.0;   // 0..1 through the bar
    std::string section;     // "" outside every section
    double sectionTime = 0.0;  // seconds since the section's start
    std::string pendingTransition;  // where a quantized transition will go ("" = none)
    double audioTime = 0.0;  // engine seconds this position is of (timeline 0 was at audioTime - timeline, before loops)
};

// One playing event, for tools (the profiler's Audio module, the scene overlay).
struct InstanceInfo {
    InstanceId id = 0;
    AssetId event = 0;
    Owner owner = nullptr;
    bool positioned = false;
    WorldPosition position;
    float distance = 0.0f;    // to its owner's listener
    float audibility = 0.0f;  // linear loudness it is heard with (volume x distance attenuation)
    float minDistance = 0.0f, maxDistance = 0.0f, cullDistance = 0.0f;
    int priority = 50;
    bool virtualized = false;
    bool paused = false;
    bool stopping = false;
    bool spatialized = false;  // through the spatializer (not the panner)
    int voices = 0;
    float timeline = 0.0f;  // seconds
    std::string bus;
};

// What a playing event costs the audio thread (AudioEngine::costs): milliseconds per block on average since the
// previous call, for the event, each of its tracks (instrument and effects) and each effect.
struct CostInfo {
    struct Element {
        std::string id;      // the element's id in its chain ("inst" for an instrument)
        std::string plugin;  // "me.synth"
        float ms = 0.0f;
    };
    struct Track {
        std::string name;
        float ms = 0.0f;
        int voices = -1;  // an instrument's voices playing (its readout 0); -1: not an instrument track
        std::vector<Element> elements;
    };
    InstanceId id = 0;
    AssetId event = 0;
    float ms = 0.0f;  // the whole event (voices, tracks, its chain)
    std::vector<Track> tracks;
    std::vector<Element> chain;
};

// A bus as the engine runs it.
struct BusInfo {
    std::string name;
    std::string parent;  // "" for Master
    float volume = 1.0f;  // setBusVolume
    bool mute = false;    // setBusMute or Mixer.json
    bool solo = false;
    bool paused = false;
    bool audible = true;  // not muted, and not silenced by another bus's solo
    float peak[2] = {0, 0};  // linear, 1 = full scale
    float rms[2] = {0, 0};
    bool clipped = false;    // went over full scale since the last busInfos()
    float gainReductionDb = 0.0f;  // of its compressors / limiter now
};

class AudioEngine {
public:
    static AudioEngine& instance();
    // An engine of its own for rendering without a device (me/audio/OfflineRender.h): start() it with
    // StartOptions::noDevice, mix with readFrames(). It never opens a device, is never muted, and pans 3D sounds
    // with the built-in panner (the spatializer belongs to the process's engine).
    static std::unique_ptr<AudioEngine> createOffline();
    ~AudioEngine();  // the engine of instance() is never destroyed (shutdown() closes its device)

    // Opens the output device with the project's settings (Audio/audio.project.json). play() starts
    // the engine by itself; call this to choose options (tests) or to restart with new settings.
    // Every sound stops. False: no engine at all (`error` says why); without a usable device the engine
    // still starts, silent (stats().silent).
    bool start(const StartOptions& options = {}, std::string* error = nullptr);
    void shutdown();  // stops every sound and closes the device
    bool running() const;

    // ---- devices
    // Names of the output devices of this machine.
    std::vector<std::string> devices() const;
    // Moves the output to another device ("" = the system's default) without stopping what plays.
    bool setDevice(std::string_view name);

    // ---- sounds in memory
    // Decodes the event's sound files in the background and keeps them until unload(): the first play does
    // not wait. Events marked "load": "preload" are preloaded when the engine starts.
    void preload(AssetId event);
    void unload(AssetId event);
    // True when every sound of the event is decoded (a streaming event: always).
    bool loaded(AssetId event);
    // Sound banks of a game build (me/audio/SoundBanks.h: a map's events and sounds, Audio/Banks.json): preloads every
    // event of the bank. Counted: as many unloadBank() let go of it. False when there is no such bank (the editor
    // has none: it decodes at the first play). AudioSystem loads the bank of the map a client is in.
    bool loadBank(std::string_view name);
    void unloadBank(std::string_view name);
    bool bankLoaded(std::string_view name);  // loaded, and every sound of it decoded
    std::vector<std::string> loadedBanks() const;

    // Plays an audio event. 0 when it cannot (no such event, the cooldown, a one-shot nobody would hear:
    // out of range or less audible than everything that fills the voice budget).
    InstanceId play(AssetId event, const PlayParams& params);
    // Plays an event description that is not (yet) a file, e.g. the editor's preview of what it edits.
    // `key` stands for the event in voice limits and playlists.
    InstanceId play(AssetId key, std::shared_ptr<const AudioEventDesc> desc, const PlayParams& params);
    // Plays a sound file as it is (2D, Master): the editor's preview of Audio/Sources.
    InstanceId playSound(AssetId sound, const PlayParams& params);
    void stop(InstanceId id, bool immediate = false);  // with the event's fade-out unless immediate
    // Stops it with a fade of `fade` seconds that begins at engine frame `atFrame` (-1: now): music switching on a bar.
    void stopAt(InstanceId id, float fade, int64_t atFrame = -1);
    void stopOwner(Owner owner, bool immediate = false);
    void stopAll(bool immediate = true);
    bool playing(InstanceId id) const;
    void setPosition(InstanceId id, const WorldPosition& position, Vec3 forward);
    void setVolume(InstanceId id, float volume);
    void setPitch(InstanceId id, float pitch);
    // A key of an instrument pressed (velocity 1..127) or let go (0) now, heard with the next block: the editor's
    // keyboard. `strip`: a track, or a note clip with effects of its own (AudioEventDesc::stripOf). Key 255 with
    // velocity 0 lets every key go.
    void note(InstanceId id, int strip, int key, int velocity);
    // Lets an event play to its end: its loop region stops looping, looping instruments end after
    // their current round.
    void release(InstanceId id);

    // ---- pause and seek
    // A paused instance keeps its place: its timeline, parameters and sounds stand still.
    void pause(InstanceId id, bool paused);
    bool paused(InstanceId id) const;
    // Every instance that plays into the bus (or a bus under it), now and later, until resumed.
    void setBusPaused(std::string_view bus, bool paused);
    // Every instance of an owner (a world: the game's pause; the editor's paused play mode).
    void setOwnerPaused(Owner owner, bool paused);
    // The whole engine: nothing is mixed, time stands still.
    void setPaused(bool paused);
    bool paused() const;
    // Moves the instance's playhead to `seconds` of the event's timeline: what would sound there sounds, from
    // the right place.
    void seek(InstanceId id, float seconds);

    // ---- parameters: local ones of an instance (the event's own) and global ones (audio.project.json)
    void setParameter(InstanceId id, std::string_view name, float value, bool immediate = false);
    float parameter(InstanceId id, std::string_view name) const;  // the value it is at now (seeking)
    void setGlobalParameter(std::string_view name, float value, bool immediate = false);
    // A labeled parameter (the instance's own, else a global one) by its label ("State" = "Combat"); false when
    // the parameter has no such label.
    bool setParameterLabel(InstanceId id, std::string_view name, std::string_view label, bool immediate = false);
    float globalParameter(std::string_view name) const;
    // Where the instance's playhead is on the event's timeline (seconds; -1: not playing).
    float timelinePosition(InstanceId id) const;

    // ---- music (Music.h)
    // Goes to a section or marker of the event: by the event's transition to it from where the playhead is (its
    // quantization, kind and fade), or, when it has none, on the next bar with a short crossfade. `quantize`
    // >= 0 overrides the quantization (a Quantize). False when the event has no such section or marker.
    bool transitionTo(InstanceId id, std::string_view target, int quantize = -1);
    // Plays `stinger` (an event) starting on the next beat or bar of `music`'s clock (another playing instance);
    // 0 when it cannot.
    InstanceId playStinger(InstanceId music, AssetId stinger, Quantize quantize, const PlayParams& params);
    InstanceId playStinger(InstanceId music, AssetId key, std::shared_ptr<const AudioEventDesc> stinger, Quantize quantize, const PlayParams& params);
    bool musicPosition(InstanceId id, MusicPosition& out) const;
    // Clicks on the beats of a playing event with a tempo (the editor's preview), and before its timeline starts
    // (a count-in when it was started with a startDelay).
    void setMetronome(InstanceId id, bool on);
    // The music clock's events since the last call (beats, bars, markers, sections), oldest first: of instances
    // that `owner` plays (null: of all).
    std::vector<MusicEvent> takeMusicEvents(Owner owner = nullptr);
    // The frame a quantization point of a playing instance falls on (the next beat, bar, ...), at least `lead`
    // seconds from now; -1 when it does not play.
    int64_t quantizedFrame(InstanceId id, Quantize quantize, float lead = 0.02f) const;
    // Engine seconds now (what MusicEvent::audioTime counts in), and how long the device takes until a mixed sample
    // is heard (its buffer; 0 without a device).
    double audioTime() const;
    double outputLatency() const;

    // The event of a playing instance changed (the editor's preview of what it edits): values of effects, track
    // volumes and sends change in place, a chain of another shape crossfades, clips added or moved play where
    // they are; a change of tracks, sends, bus or 3D makes the instance's node again (a short fade).
    void updateEvent(InstanceId id, std::shared_ptr<const AudioEventDesc> desc);
    // A number an effect of a bus shows (its gain reduction, ...): AudioEffect::readout.
    float busReadout(std::string_view bus, const std::string& elementId, int index);
    // A parameter of an effect of a bus, from game code (an options menu's "dialogue clarity", a muffle while
    // stunned): until the mixer is loaded again. An active snapshot that moves the same parameter wins. False when
    // the bus, the element or the parameter is not there.
    bool setBusEffectParameter(std::string_view bus, const std::string& elementId, const std::string& paramId, float value);
    // The same for an effect of a playing instance: of a track's chain (track >= 0; a clip's own effects by its strip,
    // AudioEventDesc::stripOf) or of the event's (-1).
    float readout(InstanceId id, int track, const std::string& elementId, int index);
    // A plugin is unregistered: every chain that has it is made again without it (PluginRegistry calls it).
    void pluginRemoved(const char* id);

    // ---- meters of an instance's tracks (the editor's preview; off by default, they cost a little in the mix)
    void setTrackMetering(InstanceId id, bool on);
    // The highest sample of each track's two channels since the last call (linear, 1 = full scale), after the
    // track's volume and before the event's; then of each clip with effects of its own (AudioEventDesc::lanes). Empty
    // while the instance is not mixed.
    std::vector<std::array<float, 2>> takeTrackPeaks(InstanceId id);

    // ---- snapshots of Mixer.json: blend in / out with their fades
    void startSnapshot(std::string_view name, float intensity = 1.0f);
    void stopSnapshot(std::string_view name);
    float snapshotIntensity(std::string_view name) const;  // 0 = off

    void setListener(Owner owner, const Listener& listener);
    // Owners that are game worlds (AudioSystem registers its client world): setFocus mutes the other
    // worlds, never editor previews.
    void addWorld(Owner owner);
    // The acoustic geometry of a world (AudioSystem: its AcousticGeometry boxes and the triangle meshes of
    // AcousticMesh entities; only changes are passed on). The spatializer simulates with the geometry of the
    // world heard.
    void setGeometry(Owner world, const std::vector<AcousticBox>& boxes);
    void setGeometry(Owner world, const std::vector<AcousticBox>& boxes, const std::vector<AcousticMesh>& meshes);
    // The baked probes of a world (AudioSystem: the files of its AcousticProbes; Spatializer::setProbes). Empty: none.
    void setProbes(Owner world, std::vector<std::shared_ptr<const std::vector<uint8_t>>> probes);
    // Bakes probes with the active spatializer (Spatializer::bake; the editor's Bake of AcousticProbes). Any thread,
    // long: it does not hold the engine.
    bool bakeAcoustics(const AcousticBakeInput& input, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* error = nullptr);
    // Forgets a world: its sounds stop at once, and its listener, geometry, playlists and cooldowns go.
    void removeWorld(Owner owner);
    // Only this world's sounds are heard (the editor: the client in the Game view). Null: all.
    //
    // Several worlds heard at once are the clients of the people on one screen (me/runtime/LocalPlayers.h): each hears
    // with the listener of their own world, and what is the same sound in several of them (one event, at one place, at
    // one time or a loop) is heard once, from the listener that hears it best. The spatializer works for the first of
    // the worlds; the sounds of the others go through the panner.
    void setFocus(Owner owner);
    void setFocus(std::vector<Owner> owners);  // these worlds (the people on one screen). Empty: all
    Owner focus() const;                       // the first of them
    // True when another heard world plays the same sound better (see setFocus): this one is silent for now.
    bool echo(InstanceId id) const;

    // Silences the whole output (the device keeps running, sounds keep their timing): the editor in the
    // background (docs/design/agent-mode.md). Kept across start() / shutdown().
    void setMuted(bool muted);
    bool muted() const;

    // ---- mixer: the buses of Mixer.json. "" or "Master" = master.
    void setBusVolume(std::string_view bus, float volume);  // linear, 1 = as designed
    float busVolume(std::string_view bus) const;
    void setBusMute(std::string_view bus, bool mute);
    void setBusSolo(std::string_view bus, bool solo);  // while any bus is soloed, only soloed buses (and what plays into them) are heard
    std::vector<std::string> buses() const;
    // Every bus with its state and meters (Master first).
    std::vector<BusInfo> busInfos();
    // A mixer that is not (yet) Mixer.json: the editor's Audio Mixer while it is edited. Null: back to the file.
    void setMixerOverride(const MixerDesc* mixer);

    // Once a frame (any thread, usually the game's): hands 3D positions to the spatializer and runs its
    // acoustics. Without a control thread (noDevice) it also ticks the engine.
    void update();
    // The process's frame calls update() once a frame (me/runtime/FrameHooks.h, the package's object): the audio
    // systems of the worlds and the editor then leave it alone. Off (tests, tools: nobody runs such a frame):
    // every AudioSystem calls it after its world.
    void setFrameDriven(bool on);
    bool frameDriven() const;

    // Seconds of a sound file (read once and remembered; 0 when it cannot be read). Editors draw with it.
    float soundLength(AssetId sound);

    // The event's description (cached). Null if missing or broken.
    std::shared_ptr<const AudioEventDesc> event(AssetId id);
    // Reread Mixer.json / events / sound files after an edit (the editor calls it).
    void reloadProject();
    // The editor: events and sounds are checked for changes on disk (twice a second) and reread. A built
    // game never looks at its files again.
    void setHotReload(bool enabled);

    AudioStats stats() const;
    // What every real instance costs, averaged since the previous call. The first call turns the measurement on
    // (a clock read around each part of a block); it goes off by itself 3 seconds after the last call.
    std::vector<CostInfo> costs();
    // Frames by which an instance's tracks are delayed to line up behind their chains' latency (look-ahead
    // limiters, pitch shifters): an offline render of tracks starts that late. 0 when it is not real.
    uint32_t trackLatency(InstanceId id) const;
    // Every playing event (tools: the Audio Profiler, the scene overlay).
    std::vector<InstanceInfo> instanceInfos() const;

    // setSpatializer() calls it: stops every sound and moves to the new spatializer.
    void spatializerChanged();

    // Tests (StartOptions::noDevice): mixes `frames` stereo frames into `out` (interleaved).
    uint32_t readFrames(float* out, uint32_t frames);

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

private:
    AudioEngine();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace me::audio
