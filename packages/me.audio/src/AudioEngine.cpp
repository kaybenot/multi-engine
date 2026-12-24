// The audio engine on miniaudio: one ma_engine (device + node graph), the mixer's buses, and per real
// instance one EventNode (EventNode.h) that renders the instance: its voices read decoded sound data, its 3D
// voice (SpatialVoice of Spatializer.h, or the built-in panner) turns the mix into stereo:
//
//   EventNode (voices -> tracks -> event gain / fade -> [SpatialVoice]) -> bus group -> ...
//   streamed sounds: ma_sound -> the EventNode's input bus of their track
//
// A bus: its group (the fader), then a node of ours running its BusStrip (effects, snapshot low-pass, meter),
// then its parent's group; a bus with sends or one that keys another bus's compressor goes through a splitter:
//
//   bus group -> StripNode -> [splitter] -> parent group        (Master: -> endpoint)
//                                       \-> send target group / sidechain input of another StripNode
//
// Instances and voices. An Instance is the logic of a playing event; its Voices are instruments its timeline
// started, each with the engine frame its first sample belongs to. A voice is real when it has a slot in its
// instance's EventNode (or, streamed, a ma_sound): then it is mixed. Making a voice real at any later time seeks into the sound by
// the time that passed, so virtual instances, paused ones, sounds whose file arrives late and seek() are one
// mechanism (realizeVoice).
//
// The timeline: every tick the engine looks a little ahead (kLookahead) and starts the instruments the
// playhead will reach, at the exact sample (EventNode::start with the voice's engine frame). A loop region makes
// passes: pass 0 plays the timeline up to loopEnd, every further pass plays [loopStart, loopEnd) again, until
// the instance is released (the last pass then continues past loopEnd) or stopped.
//
// Threads: the engine's state is guarded by one recursive lock. The control thread ticks every kTick seconds
// (it only tries the lock: a caller that holds it for long delays a tick, never blocks the thread); the audio
// thread (miniaudio's device callback) never takes it. The engine's clock is the frames mixed so far.
//
// The web build has neither thread: feedWeb() ticks and mixes ahead for the page's output (WebOutput.h), from the
// game's frames and from a timer between them.
#include "me/assets/AssetManager.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/ChainGraph.h"
#include "me/audio/SoundGraph.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>

#include <miniaudio.h>
#include <nlohmann/json.hpp>

#include "AudioFiles.h"
#include "BusStrip.h"
#include "EffectChain.h"
#include "EventNode.h"
#include "Stretch.h"
#include "SoundCache.h"
#ifdef __EMSCRIPTEN__
#include "WebOutput.h"
#endif
#include "me/audio/Plugin.h"
#include "me/audio/SoundBanks.h"
#include "me/audio/Spatializer.h"
#include "me/core/JobSystem.h"  // kThreads
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me::audio {
namespace fs = std::filesystem;

void setPluginRemovedHook(void (*hook)(const char* id));  // PluginRegistry.cpp

namespace {

using Frame = int64_t;  // engine frames; negative: before the engine's time 0 (a seek far into a timeline)

constexpr double kLookahead = 0.1;  // seconds of timeline scheduled ahead of the playhead
constexpr double kTick = 0.005;     // seconds between ticks of the control thread
constexpr float kMaxCutoff = 20000.0f;
constexpr float kRealBonus = 1.25f;  // what plays keeps its voice against a slightly louder newcomer

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ---- what the audio thread tells the engine
std::atomic<float> g_mixMs{0.0f};
std::atomic<float> g_mixPeakMs{0.0f};
std::atomic<uint64_t> g_lateBlocks{0};
std::atomic<double> g_costsAsked{0.0};  // when costs() was last called (now())
std::atomic<bool> g_deviceStopped{false};
std::atomic<bool> g_expectStop{false};

// Mixes a block for the speakers and measures it.
void mixBlock(ma_engine* engine, float* output, ma_uint32 frameCount, ma_uint32 sampleRate) {
    static float windowPeak = 0.0f;  // audio thread only
    static uint32_t windowFrames = 0;
    const auto t0 = std::chrono::steady_clock::now();
    readEngine(engine, output, frameCount, nullptr);
    const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
    g_mixMs.store(ms, std::memory_order_relaxed);
    if (ms * static_cast<float>(sampleRate) > 1000.0f * static_cast<float>(frameCount)) g_lateBlocks.fetch_add(1, std::memory_order_relaxed);
    windowPeak = std::max(windowPeak, ms);
    windowFrames += frameCount;
    if (windowFrames >= sampleRate) {  // the worst block of the last second
        g_mixPeakMs.store(windowPeak, std::memory_order_relaxed);
        windowPeak = 0.0f;
        windowFrames = 0;
    }
}

#ifndef __EMSCRIPTEN__
void deviceData(ma_device* device, void* output, const void* /*input*/, ma_uint32 frameCount) {
    mixBlock(static_cast<ma_engine*>(device->pUserData), static_cast<float*>(output), frameCount, device->sampleRate);
}

void deviceNotification(const ma_device_notification* n) {
    if (n->type == ma_device_notification_type_stopped && !g_expectStop.load()) g_deviceStopped.store(true);
}
#endif

// A miniaudio node around a BusStrip: input 0 is the bus, the others are its compressors' sidechains.
struct StripNode {
    ma_node_base base;
    BusStrip* strip;
    ma_uint32 inputs;
};

void stripNodeProcess(ma_node* node, const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    StripNode* n = reinterpret_cast<StripNode*>(node);
    const ma_uint32 frames = frameCountIn ? std::min(*frameCountIn, *frameCountOut) : *frameCountOut;
    if (framesIn && framesIn[0]) std::memcpy(framesOut[0], framesIn[0], sizeof(float) * 2 * frames);
    else std::memset(framesOut[0], 0, sizeof(float) * 2 * frames);
    const float* side[BusStrip::kMaxEffects] = {};
    for (ma_uint32 i = 1; i < n->inputs && i <= BusStrip::kMaxEffects; ++i) side[i - 1] = framesIn ? framesIn[i] : nullptr;
    n->strip->process(framesOut[0], side, frames);
    if (frameCountIn) *frameCountIn = frames;
    *frameCountOut = frames;
}

// always processed: reverb tails ring out and meters fall back when nothing plays into the bus
ma_node_vtable g_stripNodeVtable = {stripNodeProcess, nullptr, MA_NODE_BUS_COUNT_UNKNOWN, 1, MA_NODE_FLAG_CONTINUOUS_PROCESSING};

// The spatializer's shared reverb as a source of the node graph (no inputs: voices feed the spatializer directly).
struct ReverbNode {
    ma_node_base base;
    Spatializer* spatializer;
};

void reverbNodeProcess(ma_node* node, const float** /*framesIn*/, ma_uint32* /*frameCountIn*/, float** framesOut, ma_uint32* frameCountOut) {
    ReverbNode* n = reinterpret_cast<ReverbNode*>(node);
    if (!n->spatializer->processReverb(framesOut[0], *frameCountOut)) std::memset(framesOut[0], 0, sizeof(float) * 2 * *frameCountOut);
}

ma_node_vtable g_reverbNodeVtable = {reverbNodeProcess, nullptr, 0, 1, 0};

// What the game set on a bus: kept by name across reloads of the mixer.
struct BusUser {
    float gain = 1.0f;
    bool mute = false;
    bool solo = false;
    bool paused = false;
};

struct Bus {
    std::string name;
    std::string parent;  // "" for Master and for buses directly under it
    std::unique_ptr<ma_sound_group> group;
    std::unique_ptr<BusStrip> strip;
    std::unique_ptr<StripNode> node;
    std::unique_ptr<ma_splitter_node> splitter;
    std::vector<std::pair<std::string, int>> sendOutputs;  // send target -> the splitter's output
    float designGain = 1.0f;  // Mixer.json
    bool designMute = false;
    float snapshotDb = 0.0f;  // active snapshots
    float cutoff = kMaxCutoff;
    float appliedGain = -1.0f, appliedCutoff = -1.0f;
    bool audible = true;
};

struct Param {
    float current = 0.0f;
    float target = 0.0f;
    float min = 0.0f, max = 1.0f;
    float seekSpeed = 0.0f;
    bool whole = false;  // a discrete or labeled parameter: whole numbers, no seeking between them
    const std::vector<std::string>* labels = nullptr;  // labeled: in the event's (or project's) description
    void set(const AudioParameterDesc& d) {
        min = d.min;
        max = d.max;
        seekSpeed = d.seekSpeed;
        whole = d.kind != ParameterKind::Continuous;
        labels = d.kind == ParameterKind::Labeled ? &d.labels : nullptr;
    }
    float constrain(float v) const {
        v = std::clamp(v, min, max);
        return whole ? std::round(v) : v;
    }
    void step(float dt) {
        if (seekSpeed <= 0.0f || whole) {
            current = target;
            return;
        }
        if (dt <= 0.0f) return;  // no time passed (two ticks within one mixing block)
        const float d = target - current, maxStep = seekSpeed * dt;
        current = std::fabs(d) <= maxStep ? target : current + (d > 0 ? maxStep : -maxStep);
    }
};

// One clip playing: logic always, a slot of its instance's EventNode (streamed: a ma_sound) while it is real.
struct Voice {
    int track = 0;
    int strip = 0;  // what it plays into in its instance's node: its track, or its clip's lane (AudioEventDesc::lanes)
    int instrument = 0;
    int pass = 0;
    AssetId source = 0;
    const fs::path* file = nullptr;  // in its instance's `files`
    float gain = 1.0f;   // the instrument's volume (randomized once)
    float pitch = 1.0f;  // the instrument's pitch (randomized once)
    Frame startFrame = 0;    // the engine frame of its first sample
    Frame lengthStop = 0;    // stop of its own length (0 = none)
    Frame stopFrame = 0;     // where it stops: its length or the end of its loop pass (0 = when the sound ends)
    Frame fadeInFrames = 0;
    Frame fadeOutFrames = 0;
    bool loopCut = false;  // stopFrame is the end of its loop pass
    Frame entryFade = 0;   // it starts at a crossfading jump: it fades in over this many frames
    float stretch = 1.0f;  // its sound stretched in time (cached under `key`)
    AssetId key = 0;       // the sound's key in the cache: `source`, or its stretched version
    bool loop = false;
    bool stream = false;
    bool reverse = false;
    double offset = 0.0;  // source frames into the sound at startFrame (the clip's offset)
    FadeCurve fadeInCurve = FadeCurve::Linear, fadeOutCurve = FadeCurve::Linear;
    // ---- real
    std::shared_ptr<const SoundData> data;
    int slot = -1;                    // in its instance's EventNode
    std::unique_ptr<ma_sound> sound;  // streamed
    float sentGain = -1.0f;           // what the node was last told
    double sentRate = -1.0;
    bool real() const { return slot >= 0 || sound != nullptr; }
    bool waiting = false;        // its file is being decoded
    Frame fadeInEnd = 0;
    Frame pendingStop = 0;       // a stop with fade-out still to schedule (after the fade-in)
    Frame pendingFadeFrames = 0;
};

// The loop of an instance's timeline: the loop region, or the looping section the playhead is in or will reach.
struct LoopRange {
    bool on = false;
    double start = 0.0, end = 0.0;
};

struct Instance {
    InstanceId id = 0;
    AssetId event = 0;
    Owner owner = nullptr;
    std::shared_ptr<const AudioEventDesc> desc;
    std::unordered_map<AssetId, fs::path> files;  // the event's sounds (resolved when it started)
    std::vector<std::unique_ptr<Voice>> voices;
    std::vector<std::vector<int>> triggeredPass;  // [track][instrument]: the last pass it was reached in
    std::unordered_map<std::string, Param> params;
    bool positioned = false;
    WorldPosition position;
    Vec3 forward{0, 0, -1};
    float baseGain = 1.0f, basePitch = 1.0f;  // the event's (randomized once)
    float userGain = 1.0f, userPitch = 1.0f;
    Frame baseFrame = 0;  // engine frame of timeline 0
    int releasedPass = INT_MAX;
    double startedAt = 0.0;
    bool stopping = false;
    Frame stopAt = 0;    // the frame the fade-out ends
    bool muted = false;  // not a focused owner
    bool echo = false;   // the same sound is heard through another world of this screen
    bool nested = false;  // a child of another instance: it follows that one
    bool silent() const { return muted || echo; }
    bool pending = true;  // the timeline has more to start
    // pause
    bool userPaused = false;
    bool paused = false;  // effective: its own, its owner's or its bus's
    Frame pausedAt = 0;
    // audibility (last tick)
    float distance = 0.0f;
    float audibility = 1.0f;
    float key = 1.0f;  // audibility weighted by priority
    // ---- real: mixed now
    bool real = false;
    bool spatialized = false;  // through the spatializer's voice (else the panner's)
    bool wantSpatial = false;
    std::unique_ptr<EventNode> node;
    uint32_t trackLatency = 0;  // frames its tracks are delayed by (the latest of their chains)
    std::vector<uint32_t> directDelays;  // per track: frames its own sounds wait for its lanes
    std::vector<std::array<int, 3>> keys;  // held on the editor's keyboard (strip, key, velocity): pressed again when the node is made again
    std::vector<float> sentTrackGain;  // instrument tracks and lanes: the gain the node was told (volume, mute, layer)
    float appliedGain = -1.0f, appliedPitch = -1.0f;
    bool faded = false;  // the event's fade-in was applied
    bool metering = false;  // per-track meters (setTrackMetering)
    // modulation: what the node was told of the timeline and the release; built-in parameters
    Frame sentBase = INT64_MIN;
    int sentPass = -2;
    bool released = false;     // AudioEngine::release
    bool sentRelease = false;
    float builtin[5] = {0, 0, 0, 0, 0};  // Distance, Direction, Elevation, Speed, Occlusion
    WorldPosition lastPosition;
    bool hasLastPosition = false;
    // music: the loop of its timeline, a quantized jump waiting for its frame, the clock, layers
    LoopRange loop;
    struct Jump {
        bool pending = false;
        Frame frame = 0;
        double to = 0.0;  // timeline seconds it lands at
        TransitionKind kind = TransitionKind::Crossfade;
        float fade = 0.5f;
        std::string target;
    } jump;
    struct Segment {  // the timeline before the last jump, for the clock until the jump's frame
        bool on = false;
        Frame until = 0, baseFrame = 0;
        LoopRange loop;
        int releasedPass = INT_MAX;
    } previous;
    Frame entryFadeAt = -1, entryFadeFrames = 0;  // voices starting at a crossfading jump fade in
    Frame clockFrame = INT64_MIN;  // the music clock has reported everything before this frame
    std::string clockSection;
    // the last clock event of each kind (timeline seconds, frame): a point on the edge of two pieces of the timeline
    // (a jump lands a fraction of a frame off) is told once
    double clockLastTime[4] = {-1e9, -1e9, -1e9, -1e9};
    Frame clockLastFrame[4] = {INT64_MIN, INT64_MIN, INT64_MIN, INT64_MIN};
    bool music = false;            // it has a tempo, markers or sections
    std::vector<float> layerGain;  // per track: 1 playing .. 0 silent (layer conditions)
    std::vector<uint8_t> layerOn;
    int layerBar = INT_MIN;
    bool metronome = false;
    Frame metronomeFrame = INT64_MIN;  // clicks are sent up to here
    Frame noteFrame = INT64_MIN;       // the notes of instrument tracks are sent up to here
    float fadeIn = -1.0f;              // PlayParams::fadeIn
    Frame stopFrame = 0;               // stopAt(): the stop's fade begins at this frame
    Frame stopFade = 0;
    // nested events (AudioClip::event): the instance whose clip started this one, and the ones this one started
    InstanceId parent = 0;
    int depth = 0;
    struct Child {
        InstanceId id = 0;
        int track = 0;
        float gain = 1.0f;   // the clip's volume (randomized once)
        float pitch = 1.0f;  // the clip's pitch (randomized once)
    };
    std::vector<Child> children;
    bool childrenStopped = false;  // its stop was passed on to them
};

// The parameters the engine sets for positioned instances, in the order of Instance::builtin.
const char* const kBuiltinParams[] = {"Distance", "Direction", "Elevation", "Speed", "Occlusion"};

// Events are assets of the AssetManager (me/assets/AssetManager.h): read at first use, read again when the
// file changes (a file that broke keeps its last good version).
AssetLoaderSet& eventLoaders() {
    static AssetLoaderSet set(
        [](AssetManager& manager) {
            AssetLoaderOptions options;
            options.kind = AssetType::AudioEvent;
            options.label = "audio";
            manager.registerLoader<AudioEventDesc>(
                [](const fs::path& file, std::string* error) -> std::shared_ptr<AudioEventDesc> {
                    auto desc = std::make_shared<AudioEventDesc>();
                    return readAudioEvent(file, *desc, error) ? desc : nullptr;
                },
                nullptr, options);
        },
        [](AssetManager& manager) { manager.unregisterLoader<AudioEventDesc>(); });
    return set;
}

struct PlaylistState {
    std::vector<int> order;  // shuffle: the remaining sounds
    int next = 0;            // sequential
    int last = -1;
};

struct ActiveSnapshot {
    float current = 0.0f;
    float target = 0.0f;
};

std::string toUtf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

float gainToDb(float gain) { return gain <= 1e-6f ? -120.0f : 20.0f * std::log10(gain); }

std::string mixerSignature(const MixerDesc& m) {
    std::string s = m.limiter ? "L|" : "-|";
    auto effects = [&](const std::vector<EffectElement>& list) {
        s += EffectChain::signature(list);
        s += ';';
    };
    effects(m.masterChain);
    for (const BusDesc& b : m.buses) {
        s += b.name + '>' + b.parent + '{';
        effects(b.chain);
        for (const SendDesc& send : b.sends) s += send.bus + ',';
        s += '}';
    }
    return s;
}

}  // namespace

struct AudioEngine::Impl {
    std::recursive_mutex mutex;
    std::thread control;
    std::atomic<bool> controlQuit{false};
    float controlPauseMs = 0.0f;  // AudioStats::controlPauseMs

    bool running = false;
    // setMuted: the engine's output volume is 0. A process started for an AI assistant in the background (ME_BACKGROUND=1:
    // the editor with --background and the games it starts) begins silent.
    bool muted = [] {
        const char* background = std::getenv("ME_BACKGROUND");
        return background && background[0] == '1';
    }();
    bool offline = false;   // createOffline(): no device ever, no spatializer
    bool noDevice = false;  // StartOptions: the caller mixes with readFrames()
    bool threaded = false;  // the control thread ticks (else update() does)
    bool silent = false;    // no device could be opened: the control thread mixes into nothing
    bool enginePaused = false;
    bool hotReload = false;
    ma_engine engine{};
    ma_context context{};
    bool haveContext = false;
    ma_uint32 rate = 48000;
    AudioProjectSettings settings;
    StartOptions options;
    MixerDesc mixer;                 // Mixer.json
    std::unique_ptr<MixerDesc> mixerOverride;  // the editor's
    std::string builtSignature;
    fs::path audioDir;
    std::vector<std::unique_ptr<Bus>> buses;  // [0] = Master
    std::unique_ptr<ReverbNode> reverbNode;   // the spatializer's shared reverb (into "Reverb" or Master)
    std::unordered_map<std::string, BusUser> busUsers;
    std::unordered_map<InstanceId, std::unique_ptr<Instance>> instances;
    InstanceId nextId = 1;
    int realVoices = 0;
    std::map<std::tuple<AssetId, Owner, int, int>, PlaylistState> playlists;
    std::map<std::pair<AssetId, Owner>, double> lastPlayed;
    std::unordered_map<Owner, Listener> listeners;
    std::vector<Owner> worlds;  // in the order they came
    bool playsNested = false;   // the next play() is for a parent (startNested)
    std::set<Owner> pausedOwners;
    // acoustic geometry per world (AudioSystem), the spatializer gets the one of the world heard
    struct Geometry {
        uint64_t hash = 0;
        std::vector<AcousticBox> boxes;
        std::vector<AcousticMesh> meshes;
    };
    std::unordered_map<Owner, Geometry> geometry;
    Owner appliedGeometryOwner = nullptr;
    uint64_t appliedGeometryHash = ~0ull;
    // baked probes per world (AudioSystem: AcousticProbes), the spatializer gets the ones of the world heard
    std::unordered_map<Owner, std::vector<std::shared_ptr<const std::vector<uint8_t>>>> probes;
    Owner appliedProbesOwner = nullptr;
    std::vector<const void*> appliedProbes{nullptr};  // (never a real list: the first update applies)
    std::unordered_map<std::string, Param> globals;
    std::map<std::string, ActiveSnapshot> snapshots;
    bool snapshotParams = false;  // a snapshot that moves effect parameters was active at the last tick
    std::set<AssetId> warnedMissing;
    std::set<std::string> warnedFaulty;
    std::vector<MusicEvent> musicEvents;  // the music clock's events since takeMusicEvents()
    std::unordered_map<AssetId, std::pair<FileStamp, float>> soundLengths;
    std::unordered_map<AssetId, FileStamp> soundStamps;  // hot reload
    std::unordered_map<AssetId, std::vector<AssetId>> preloaded;  // event -> the sounds it pinned
    // sound banks (Audio/Banks.json of a game build, me/audio/SoundBanks.h): read at the first loadBank()
    std::optional<SoundBanks> banks;
    std::map<std::string, int, std::less<>> bankRefs;  // loaded banks, counted
    std::unordered_map<AssetId, int> bankEvents;        // events the loaded banks preloaded, counted
    const SoundBanks& soundBanks() {
        if (!banks) {
            banks.emplace();
            nlohmann::json j;
            vfs::IStream in(audioDir / kSoundBanksFile);
            if (in) {
                j = nlohmann::json::parse(in, nullptr, false);
                if (!j.is_discarded()) *banks = SoundBanks::fromJson(j);
            }
        }
        return *banks;
    }
    std::vector<Owner> focus;  // empty: every world is heard
    Spatializer* startedSpatializer = nullptr;  // the one start() succeeded with
    std::mt19937 rng{std::random_device{}()};
    std::string device;
    SoundCache cache;
    double lastDecode = 0.0;  // decodeSome()
#ifdef __EMSCRIPTEN__
    WebOutput web;
#endif
    double lastTick = 0.0;
    double lastSpatial = -1.0;
    double pumpFrom = 0.0;      // silent: wall time the pumping started at
    uint64_t pumped = 0;        //         frames mixed into nothing since then
    double lastDeviceTry = 0.0;
    std::vector<float> scratch;
    int tickCount = 0;
    AudioEngine* self = nullptr;
    // nested events whose clips the playhead reached: started after the instances' loop (playing one adds an
    // instance, which the loop over them must not see)
    struct NestedStart {
        InstanceId parent = 0;
        int track = 0, clip = 0;
        Frame frame = 0;
    };
    std::vector<NestedStart> nestedStarts;

    float random01() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng); }
    Frame frames(double seconds) const { return static_cast<Frame>(std::llround(seconds * rate)); }
    Frame engineTime() { return static_cast<Frame>(ma_engine_get_time_in_pcm_frames(&engine)); }
    // Seconds for fades, cooldowns and parameter seeking: the frames mixed so far, so nothing depends on how the
    // caller's frames fall (and results of offline mixing do not depend on how fast it runs).
    double clock() { return rate ? static_cast<double>(engineTime()) / rate : 0.0; }
    static ma_uint64 clampFrame(Frame f) { return f < 0 ? 0 : static_cast<ma_uint64>(f); }

    const MixerDesc& activeMixer() const { return mixerOverride ? *mixerOverride : mixer; }

    Bus* findBus(std::string_view name) {
        if (buses.empty()) return nullptr;
        if (name.empty() || name == "Master") return buses[0].get();
        for (auto& b : buses)
            if (b->name == name) return b.get();
        return nullptr;
    }

    // ------------------------------------------------------------------ the device
    bool initEngine(bool wantDevice, const std::string& deviceName, std::string* error) {
        ma_engine_config config = ma_engine_config_init();
        config.channels = 2;
        config.sampleRate = settings.sampleRate;
        config.periodSizeInFrames = settings.frameSize;
        config.listenerCount = 1;
        config.noDevice = wantDevice ? MA_FALSE : MA_TRUE;
        config.pResourceManagerVFS = contentVfs();  // streamed sounds: loose, or in a game build's content package
        ma_device_id deviceId{};
        if (wantDevice) {
            if (!haveContext) haveContext = ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS;
            if (haveContext) {
                config.pContext = &context;
                if (!deviceName.empty()) {
                    ma_device_info* infos = nullptr;
                    ma_uint32 count = 0;
                    bool found = false;
                    if (ma_context_get_devices(&context, &infos, &count, nullptr, nullptr) == MA_SUCCESS)
                        for (ma_uint32 i = 0; i < count && !found; ++i)
                            if (deviceName == infos[i].name) {
                                deviceId = infos[i].id;
                                config.pPlaybackDeviceID = &deviceId;
                                found = true;
                            }
                    if (!found) logWarn("audio: no output device '{}': using the default one", deviceName);
                }
            }
#ifndef __EMSCRIPTEN__
            config.dataCallback = deviceData;
            config.notificationCallback = deviceNotification;
#endif
        }
        g_expectStop.store(false);
        const ma_result r = ma_engine_init(&config, &engine);
        if (r != MA_SUCCESS) {
            if (error) *error = std::string("cannot open the audio device (") + ma_result_description(r) + ")";
            return false;
        }
        g_deviceStopped.store(false);
        rate = ma_engine_get_sample_rate(&engine);
        device = "-";
        if (wantDevice)
            if (ma_device* d = ma_engine_get_device(&engine)) device = d->playback.name;
        if (muted) ma_engine_set_volume(&engine, 0.0f);
        return true;
    }

    // Opens the device (or, without one, a silent engine the control thread drives).
    bool openOutput(std::string* error) {
        silent = false;
        if (noDevice) return initEngine(false, {}, error);
#ifdef __EMSCRIPTEN__
        const float maxAhead = 0.001f * static_cast<float>(settings.webMaxAheadMs);
        const uint32_t webRate = web.open(settings.sampleRate, settings.frameSize, maxAhead, [](void* impl) { static_cast<Impl*>(impl)->webTimer(); }, this);
        if (webRate) settings.sampleRate = webRate;
        silent = !webRate;
        pumpFrom = now();
        pumped = 0;
        if (!initEngine(false, {}, error)) {
            web.close();
            return false;
        }
        device = silent ? "-" : "Web Audio";
        return true;
#else
        const std::string name = !options.device.empty() ? options.device : settings.device;
        std::string why;
        if (initEngine(true, name, &why)) return true;
        logWarn("audio: {}: sounds play into nothing until a device appears", why);
        if (!initEngine(false, {}, error)) return false;
        silent = true;
        pumpFrom = now();
        pumped = 0;
        lastDeviceTry = pumpFrom;
        return true;
#endif
    }

    void closeOutput() {
#ifdef __EMSCRIPTEN__
        web.close();
#endif
        g_expectStop.store(true);
        ma_engine_uninit(&engine);
    }

    // Another device (or the same after it was lost) under everything that plays: instances keep their places.
    bool reopenOutput() {
        const Frame before = engineTime();
        for (auto& [id, inst] : instances) unrealize(*inst);
        destroyBuses();
        closeOutput();
        std::string error;
        if (!openOutput(&error)) {
            logError("audio: {}", error);
            running = false;
            destroyAll();
            return false;
        }
        const Frame shift = engineTime() - before;
        for (auto& [id, inst] : instances) shiftInstance(*inst, shift);
        for (auto& [k, t] : lastPlayed) t += static_cast<double>(shift) / rate;
        lastTick = clock();
        buildMixer();
        if (!silent) logInfo("audio: output on '{}'", device);
        return true;
    }

    // ------------------------------------------------------------------ mixer
    void destroyBuses() {
        if (reverbNode) ma_node_uninit(&reverbNode->base, nullptr);
        reverbNode.reset();
        for (auto& b : buses) {
            if (b->splitter) ma_splitter_node_uninit(b->splitter.get(), nullptr);
            if (b->node) ma_node_uninit(&b->node->base, nullptr);
            if (b->group) ma_sound_group_uninit(b->group.get());
        }
        buses.clear();
        builtSignature.clear();
    }

    std::unique_ptr<Bus> createBus(const std::string& name, const std::string& parent, const std::vector<EffectElement>& effects, float limiterCeilingDb) {
        auto b = std::make_unique<Bus>();
        b->name = name;
        b->parent = parent;
        b->group = std::make_unique<ma_sound_group>();
        ma_sound_group_config gc = ma_sound_group_config_init_2(&engine);
        gc.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT | MA_SOUND_FLAG_NO_PITCH;
        if (ma_sound_group_init_ex(&engine, &gc, b->group.get()) != MA_SUCCESS) {
            b->group.reset();
            return nullptr;
        }
        b->strip = std::make_unique<BusStrip>(effects, rate, limiterCeilingDb, 512);
        b->node = std::make_unique<StripNode>();
        b->node->strip = b->strip.get();
        b->node->inputs = 1 + static_cast<ma_uint32>(b->strip->sidechainCount());
        std::vector<ma_uint32> inChannels(b->node->inputs, 2);
        const ma_uint32 outChannels = 2;
        ma_node_config nc = ma_node_config_init();
        nc.vtable = &g_stripNodeVtable;
        nc.inputBusCount = b->node->inputs;
        nc.pInputChannels = inChannels.data();
        nc.pOutputChannels = &outChannels;
        if (ma_node_init(ma_engine_get_node_graph(&engine), &nc, nullptr, &b->node->base) != MA_SUCCESS) {
            ma_sound_group_uninit(b->group.get());
            return nullptr;
        }
        ma_node_attach_output_bus(b->group.get(), 0, &b->node->base, 0);
        return b;
    }

    // The node graph of the active mixer. Nothing may be attached to the old buses: instances are unrealized
    // first (the next tick makes them real again, where they would be by then).
    void buildMixer() {
        const MixerDesc& m = activeMixer();
        const std::string signature = mixerSignature(m) + (startedSpatializer ? "|spatializer" : "");
        if (!buses.empty() && signature == builtSignature) {
            applyDesign();
            return;
        }
        for (auto& [id, inst] : instances) unrealize(*inst);
        destroyBuses();
        auto master = createBus("Master", "", m.masterChain, m.limiter ? m.limiterCeilingDb : 1.0f);
        if (!master) {
            logWarn("audio: cannot create the Master bus");
            return;
        }
        buses.push_back(std::move(master));
        for (const BusDesc& d : m.buses) {
            auto b = createBus(d.name, d.parent, d.chain, 1.0f);
            if (!b) {
                logWarn("audio: cannot create bus {}", d.name);
                continue;
            }
            buses.push_back(std::move(b));
        }
        // where each bus's output goes: its parent, its sends, the compressors it keys
        struct Output {
            ma_node* node;
            ma_uint32 input;
            std::string send;  // the send it is (its level is set by applyDesign)
        };
        std::unordered_map<std::string, std::vector<Output>> outputs;
        for (size_t i = 1; i < buses.size(); ++i) {
            Bus& b = *buses[i];
            Bus* parent = findBus(b.parent);
            outputs[b.name].push_back({reinterpret_cast<ma_node*>(parent ? parent->group.get() : buses[0]->group.get()), 0, {}});
        }
        for (const BusDesc& d : m.buses) {
            if (!findBus(d.name) || findBus(d.name) == buses[0].get()) continue;
            for (const SendDesc& send : d.sends)
                if (Bus* target = findBus(send.bus); target && target != buses[0].get())
                    outputs[d.name].push_back({reinterpret_cast<ma_node*>(target->group.get()), 0, send.bus});
            int sidechain = 0;
            for (size_t e = 0; e < d.chain.size() && sidechain < BusStrip::kMaxEffects; ++e) {
                if (d.chain[e].sidechain.empty()) continue;
                Bus* keyed = findBus(d.name);
                Bus* source = findBus(d.chain[e].sidechain);
                ++sidechain;
                if (source && source != buses[0].get() && static_cast<ma_uint32>(sidechain) < keyed->node->inputs)
                    outputs[source->name].push_back({&keyed->node->base, static_cast<ma_uint32>(sidechain), {}});
            }
        }
        ma_node_attach_output_bus(&buses[0]->node->base, 0, ma_engine_get_endpoint(&engine), 0);
        for (size_t i = 1; i < buses.size(); ++i) {
            Bus& b = *buses[i];
            const std::vector<Output>& out = outputs[b.name];
            if (out.size() == 1) {
                ma_node_attach_output_bus(&b.node->base, 0, out[0].node, out[0].input);
                continue;
            }
            b.splitter = std::make_unique<ma_splitter_node>();
            ma_splitter_node_config sc = ma_splitter_node_config_init(2);
            sc.outputBusCount = static_cast<ma_uint32>(out.size());
            if (ma_splitter_node_init(ma_engine_get_node_graph(&engine), &sc, nullptr, b.splitter.get()) != MA_SUCCESS) {
                b.splitter.reset();
                ma_node_attach_output_bus(&b.node->base, 0, out[0].node, out[0].input);
                continue;
            }
            ma_node_attach_output_bus(&b.node->base, 0, b.splitter.get(), 0);
            for (size_t k = 0; k < out.size(); ++k) {
                ma_node_attach_output_bus(b.splitter.get(), static_cast<ma_uint32>(k), out[k].node, out[k].input);
                if (!out[k].send.empty()) b.sendOutputs.emplace_back(out[k].send, static_cast<int>(k));
            }
        }
        // the spatializer's shared reverb: a bus named "Reverb" takes it (so its level and color are the mixer's)
        if (startedSpatializer) {
            reverbNode = std::make_unique<ReverbNode>();
            reverbNode->spatializer = startedSpatializer;
            const ma_uint32 outChannels = 2;
            ma_node_config nc = ma_node_config_init();
            nc.vtable = &g_reverbNodeVtable;
            nc.pOutputChannels = &outChannels;
            if (ma_node_init(ma_engine_get_node_graph(&engine), &nc, nullptr, &reverbNode->base) == MA_SUCCESS) {
                Bus* target = findBus("Reverb");
                if (!target) target = buses[0].get();
                ma_node_attach_output_bus(&reverbNode->base, 0, target->group.get(), 0);
            } else {
                reverbNode.reset();
            }
        }
        builtSignature = signature;
        applyDesign();
    }

    // The values of the active mixer on the graph that is built: faders, mutes, effect parameters, send levels.
    void applyDesign() {
        const MixerDesc& m = activeMixer();
        if (buses.empty()) return;
        buses[0]->designGain = dbToGain(m.masterVolumeDb);
        buses[0]->designMute = false;
        buses[0]->strip->setEffects(effectiveChain("Master", m.masterChain), m.limiter ? m.limiterCeilingDb : 1.0f);
        for (const BusDesc& d : m.buses) {
            Bus* b = findBus(d.name);
            if (!b || b == buses[0].get()) continue;
            b->designGain = dbToGain(d.volumeDb);
            b->designMute = d.mute;
            b->strip->setEffects(effectiveChain(d.name, d.chain), 1.0f);
            if (b->splitter)
                for (const auto& [target, output] : b->sendOutputs)
                    for (const SendDesc& send : d.sends)
                        if (send.bus == target) ma_node_set_output_bus_volume(b->splitter.get(), static_cast<ma_uint32>(output), dbToGain(send.levelDb));
        }
        applyMixer();
    }

    void loadMixer() {
        mixer = MixerDesc::defaults();
        nlohmann::json j;
        std::string error;
        if (vfs::isFile(audioDir / "Mixer.json")) {
            if (readJsonFile(audioDir / "Mixer.json", j, &error)) mixer = MixerDesc::fromJson(j);
            else logWarn("audio: {}", error);
        }
        buildMixer();
    }

    bool busPaused(std::string_view name) {
        if (busUsers.empty()) return false;
        const MixerDesc& m = activeMixer();
        const std::string bus = name.empty() ? std::string("Master") : std::string(name);
        for (const auto& [paused, user] : busUsers)
            if (user.paused && (paused == bus || paused == "Master" || m.isUnder(bus, paused))) return true;
        return false;
    }

    // A bus's chain with the parameters of active snapshots blended in by their intensity.
    std::vector<EffectElement> effectiveChain(const std::string& bus, const std::vector<EffectElement>& design) const {
        std::vector<EffectElement> chain = design;
        const MixerDesc& m = activeMixer();
        for (const auto& [name, active] : snapshots) {
            const SnapshotDesc* s = m.findSnapshot(name);
            if (!s || active.current <= 0.0f) continue;
            for (const SnapshotBus& sb : s->buses) {
                if (sb.bus != bus && !(bus == "Master" && sb.bus.empty())) continue;
                for (const auto& [key, value] : sb.params) {
                    const size_t dot = key.find('.');
                    if (dot == std::string::npos) continue;
                    const std::string elementId = key.substr(0, dot), paramId = key.substr(dot + 1);
                    for (EffectElement& e : chain) {
                        if (e.id != elementId) continue;
                        float base = e.param(paramId, NAN);
                        if (std::isnan(base))
                            if (const PluginFactory* f = findPlugin(e.plugin))
                                if (const int i = paramIndex(*f->info, paramId); i >= 0) base = f->info->params[i].defaultValue;
                        if (std::isnan(base)) continue;
                        e.setParam(paramId, base + (value - base) * active.current);
                    }
                }
            }
        }
        return chain;
    }

    // Bus volumes and filters from the design, the game's volumes, mute / solo and the active snapshots.
    void applyMixer() {
        const MixerDesc& m = activeMixer();
        for (auto& b : buses) {
            b->snapshotDb = 0.0f;
            b->cutoff = kMaxCutoff;
        }
        for (const auto& [name, active] : snapshots) {
            const SnapshotDesc* s = m.findSnapshot(name);
            if (!s || active.current <= 0.0f) continue;
            for (const SnapshotBus& sb : s->buses) {
                Bus* b = findBus(sb.bus);
                if (!b) continue;
                b->snapshotDb += sb.volumeDb * active.current;
                if (sb.lowpassHz > 0.0f) {  // log-space blend: 20 kHz .. lowpassHz
                    const float hz = std::exp(std::log(kMaxCutoff) + (std::log(std::max(20.0f, sb.lowpassHz)) - std::log(kMaxCutoff)) * active.current);
                    b->cutoff = std::min(b->cutoff, hz);
                }
            }
        }
        bool anySolo = false;
        for (const auto& [name, user] : busUsers) anySolo = anySolo || (user.solo && findBus(name));
        auto user = [&](const Bus& b) -> BusUser {
            const auto it = busUsers.find(b.name);
            return it != busUsers.end() ? it->second : BusUser{};
        };
        for (auto& b : buses) {
            if (!b->group) continue;
            const BusUser u = user(*b);
            b->audible = !(b->designMute || u.mute);
            if (b->audible && anySolo && b.get() != buses[0].get()) {
                // heard while soloed itself, under a soloed bus, or on the way from a soloed bus to Master
                bool passes = u.solo;
                for (const auto& [name, other] : busUsers) {
                    if (passes) break;
                    if (!other.solo || !findBus(name)) continue;
                    passes = m.isUnder(b->name, name) && name != "Master" ? true : m.isUnder(name, b->name);
                }
                b->audible = passes;
            }
            const float gain = b->audible ? b->designGain * u.gain * dbToGain(b->snapshotDb) : 0.0f;
            if (std::fabs(gain - b->appliedGain) > 1e-5f) {
                ma_sound_group_set_volume(b->group.get(), gain);
                b->appliedGain = gain;
            }
            const float cutoff = std::min(b->cutoff, rate * 0.45f);
            if (std::fabs(cutoff - b->appliedCutoff) > b->appliedCutoff * 0.01f) {
                b->strip->setLowpass(b->cutoff >= kMaxCutoff ? kMaxCutoff : cutoff);
                b->appliedCutoff = cutoff;
            }
        }
    }

    void loadGlobals() {
        for (const AudioParameterDesc& p : settings.globalParameters) {
            auto [it, added] = globals.try_emplace(p.name);
            Param& g = it->second;
            g.set(p);
            if (added) g.current = g.target = p.defaultValue;
            g.current = std::clamp(g.current, p.min, p.max);
            g.target = std::clamp(g.target, p.min, p.max);
        }
    }

    // ------------------------------------------------------------------ spatializer
    void startSpatializer() {
        Spatializer* s = spatializer();
        if (!running || !s || startedSpatializer == s || offline) return;
        SpatializerSetup setup;
        setup.sampleRate = rate;
        setup.frameSize = settings.frameSize;
        setup.settings = &settings.spatializer;
        setup.audioDir = toUtf8(audioDir);
        std::string error;
        if (s->start(setup, &error)) {
            startedSpatializer = s;
            appliedGeometryHash = ~0ull;  // hand it the geometry and the probes again
            appliedProbes = {nullptr};
            logInfo("audio: 3D sound by {}", s->name());
        } else {
            logWarn("audio: {} does not work ({}): 3D sounds use the built-in panner", s->name(), error);
        }
    }

    void stopSpatializer() {
        if (startedSpatializer) startedSpatializer->stop();
        startedSpatializer = nullptr;
    }

    // ------------------------------------------------------------------ voices: real and not
    void unrealizeVoice(Instance& inst, Voice& v) {
        if (v.sound) {
            ma_sound_uninit(v.sound.get());
            --realVoices;
        }
        v.sound.reset();
        if (v.slot >= 0) {
            if (inst.node) {
                inst.node->release(v.slot);
                inst.node->keep(v.data);  // the audio thread may read it until it has seen the release
            }
            v.slot = -1;
            --realVoices;
        }
        v.sentGain = -1.0f;
        v.sentRate = -1.0;
        v.data.reset();
        v.waiting = false;
        v.pendingStop = 0;
        v.fadeInEnd = 0;
    }

    // Drops what is mixed of an instance; its logic goes on.
    void unrealize(Instance& inst) {
        for (auto& v : inst.voices) unrealizeVoice(inst, *v);  // streamed sounds detached first
        inst.node.reset();  // detaches the node (waits until the audio thread is not in it), then frees it
        inst.real = false;
        inst.spatialized = false;
        inst.appliedGain = inst.appliedPitch = -1.0f;
    }

    void destroy(Instance& inst) {
        unrealize(inst);
        inst.voices.clear();
    }

    void destroyAll() {
        for (auto& [id, inst] : instances) destroy(*inst);
        instances.clear();
        realVoices = 0;
    }

    // Moves an instance in the engine's time: it was paused for `shift` frames, or the engine's time starts again.
    void shiftInstance(Instance& inst, Frame shift) {
        auto move = [shift](Frame& f) {
            if (f != INT64_MIN) f += shift;  // INT64_MIN: not set yet
        };
        inst.baseFrame += shift;
        // music: a jump keeps its place on the beat, and the clock does not tell what was heard before again
        if (inst.jump.pending) inst.jump.frame += shift;
        if (inst.previous.on) {
            inst.previous.until += shift;
            inst.previous.baseFrame += shift;
        }
        move(inst.clockFrame);
        for (Frame& f : inst.clockLastFrame) move(f);
        move(inst.metronomeFrame);
        if (inst.stopFrame) inst.stopFrame += shift;
        if (inst.stopping) inst.stopAt += shift;
        if (inst.paused) inst.pausedAt += shift;
        for (auto& v : inst.voices) {
            v->startFrame += shift;
            if (v->pendingStop) v->pendingStop += shift;
            if (v->lengthStop) v->lengthStop += shift;
            if (v->stopFrame) v->stopFrame += shift;
        }
    }

    float trackPitch(const Instance& inst, const Voice& v) const {
        const AudioTrack& track = inst.desc->tracks[static_cast<size_t>(v.track)];
        float semitones = 0.0f;
        for (const AutomationCurve& c : track.automation)
            if (c.target == AutomationTarget::Pitch) semitones += c.curve.evaluate(paramValue(inst, c.parameter));
        return semitonesToPitch(semitones) * v.pitch;
    }

    // Source frames a voice has played per engine frame: its pitch now.
    double playRate(const Instance& inst, const Voice& v) const { return static_cast<double>(trackPitch(inst, v)) * inst.basePitch * inst.userPitch; }

    // The weakest real instance other than `keep` that is less audible than `key` gives up its voices.
    bool makeRoom(const Instance* keep, float key) {
        while (realVoices >= settings.maxVoices) {
            Instance* weakest = nullptr;
            for (auto& [id, other] : instances) {
                if (other.get() == keep || !other->real) continue;
                bool any = false;
                for (auto& v : other->voices) any = any || v->real();
                if (!any) continue;
                if (!weakest || other->key < weakest->key) weakest = other.get();
            }
            if (!weakest || weakest->key * kRealBonus >= key) return false;
            unrealize(*weakest);
        }
        return true;
    }

    enum class Realized { Yes, Waiting, Over, NoRoom };

    // Gives a voice its slot in the instance's EventNode (streamed: its ma_sound), at the place it would be by
    // `nowFrame`.
    Realized realizeVoice(Instance& inst, Voice& v, Frame nowFrame) {
        if (v.real()) return Realized::Yes;
        if (!inst.node) return Realized::NoRoom;
        v.strip = inst.desc->stripOf(v.track, v.instrument);
        if (v.stopFrame && v.stopFrame <= nowFrame) return Realized::Over;
        const Frame elapsed = std::max<Frame>(0, nowFrame - v.startFrame);
        const double played = static_cast<double>(elapsed) * playRate(inst, v);  // source frames at the engine's rate
        if (!v.stream) return realizeSlot(inst, v, nowFrame, elapsed, played);
        auto sound = std::make_unique<ma_sound>();
        const ma_uint32 flags = static_cast<ma_uint32>(MA_SOUND_FLAG_NO_SPATIALIZATION) | (v.loop ? static_cast<ma_uint32>(MA_SOUND_FLAG_LOOPING) : 0u);
        {
            if (realVoices >= settings.maxVoices && !makeRoom(&inst, inst.key)) return Realized::NoRoom;
            ma_sound_config sc = ma_sound_config_init_2(&engine);
#ifdef _WIN32
            sc.pFilePathW = v.file->c_str();
#else
            const std::u8string file = v.file->u8string();  // UTF-8, as contentVfs() reads it
            sc.pFilePath = reinterpret_cast<const char*>(file.c_str());
#endif
            // the file opens on miniaudio's job thread unless the engine loads synchronously (tests)
            sc.flags = flags | static_cast<ma_uint32>(MA_SOUND_FLAG_STREAM) | (cache.async() ? static_cast<ma_uint32>(MA_SOUND_FLAG_ASYNC) : 0u);
            sc.pInitialAttachment = inst.node->node();
            sc.initialAttachmentInputBusIndex = static_cast<ma_uint32>(v.strip);
            const ma_result r = ma_sound_init_ex(&engine, &sc, sound.get());
            if (r != MA_SUCCESS) {
                if (warnedMissing.insert(v.source).second) logWarn("audio: cannot play {}: {}", toUtf8(*v.file), ma_result_description(r));
                return Realized::Over;
            }
            if (played + v.offset >= 1.0) {
                double seconds = (played + v.offset) / rate;
                float length = 0.0f;
                if (ma_sound_get_length_in_seconds(sound.get(), &length) == MA_SUCCESS && length > 0.0f) {
                    if (v.loop) seconds = std::fmod(seconds, static_cast<double>(length));
                    else if (seconds >= length) {
                        ma_sound_uninit(sound.get());
                        return Realized::Over;
                    }
                }
                ma_sound_seek_to_second(sound.get(), static_cast<float>(seconds));
            }
        }
        v.waiting = false;
        v.sound = std::move(sound);
        ++realVoices;
        const Frame startAt = std::max(v.startFrame, nowFrame);
        if (v.startFrame > nowFrame) ma_sound_set_start_time_in_pcm_frames(v.sound.get(), clampFrame(v.startFrame));
        v.fadeInEnd = 0;
        if (v.fadeInFrames > 0 && elapsed < v.fadeInFrames) {
            const float from = static_cast<float>(elapsed) / static_cast<float>(v.fadeInFrames);
            ma_sound_set_fade_start_in_pcm_frames(v.sound.get(), from, 1.0f, clampFrame(v.fadeInFrames - elapsed), clampFrame(startAt));
            v.fadeInEnd = startAt + (v.fadeInFrames - elapsed);
        } else if (elapsed > 0) {  // it starts inside the sound: a few milliseconds of fade, no click
            const Frame fade = frames(0.008);
            ma_sound_set_fade_start_in_pcm_frames(v.sound.get(), 0.0f, 1.0f, clampFrame(fade), clampFrame(startAt));
            v.fadeInEnd = startAt + fade;
        }
        if (v.stopFrame) {
            const Frame fade = v.loopCut ? frames(0.005) : std::min(v.fadeOutFrames, v.stopFrame - std::min(v.stopFrame, startAt));
            if (v.fadeInEnd > nowFrame) {  // one fade at a time in miniaudio: the fade-out is scheduled when the fade-in is over
                v.pendingStop = v.stopFrame;
                v.pendingFadeFrames = fade;
            } else {
                ma_sound_set_stop_time_with_fade_in_pcm_frames(v.sound.get(), clampFrame(v.stopFrame), clampFrame(fade));
            }
        }
        applyVoice(inst, v);
        ma_sound_start(v.sound.get());
        return Realized::Yes;
    }

    // The volume (track volume, automation, the clip's volume; 0 when the track is muted) and the playback rate
    // (track pitch automation, the clip's and the instance's pitch) of a voice now.
    void voiceLevels(const Instance& inst, const Voice& v, float& gain, double& speed) const {
        const AudioTrack& track = inst.desc->tracks[static_cast<size_t>(v.track)];
        float db = track.volumeDb, semitones = 0.0f;
        for (const AutomationCurve& c : track.automation) {
            const float y = c.curve.evaluate(paramValue(inst, c.parameter));
            if (c.target == AutomationTarget::Volume) db += y;
            else semitones += y;
        }
        if (v.strip != v.track) {  // a lane: the track's volume comes after its effects (stripGains)
            gain = v.gain;
        } else {
            gain = track.mute ? 0.0f : dbToGain(db) * v.gain;
            if (static_cast<size_t>(v.track) < inst.layerGain.size()) gain *= inst.layerGain[static_cast<size_t>(v.track)];
        }
        speed = static_cast<double>(semitonesToPitch(semitones) * v.pitch * inst.basePitch * inst.userPitch);
    }

    // A decoded sound in a slot of the instance's EventNode.
    Realized realizeSlot(Instance& inst, Voice& v, Frame nowFrame, Frame elapsed, double played) {
        std::shared_ptr<const SoundData> data = cache.get(v.key, *v.file, v.stretch);
        if (!data) {
            if (cache.failed(v.key)) {
                if (warnedMissing.insert(v.source).second) logWarn("audio: cannot read {}", toUtf8(*v.file));
                return Realized::Over;
            }
            v.waiting = true;
            return Realized::Waiting;
        }
        // it comes late (its file was being decoded): a one-shot that asked not to be played late is dropped
        if (v.waiting && !v.loop && inst.desc->late == LatePolicy::Skip && elapsed > frames(0.05)) return Realized::Over;
        if (!v.loop && v.offset + played >= static_cast<double>(data->frames)) return Realized::Over;
        if (realVoices >= settings.maxVoices && !makeRoom(&inst, inst.key)) return Realized::NoRoom;
        const int slot = inst.node->acquire();
        if (slot < 0) return Realized::NoRoom;  // every slot of the node is in use: the next tick tries again
        EventNode::VoiceStart s;
        s.slot = slot;
        s.track = v.strip;
        s.source.samples = data->samples.data();
        s.source.frames = data->frames;
        s.source.channels = data->channels;
        s.startFrame = v.startFrame;
        s.position = v.offset - 1.0;  // at startFrame (one frame behind, see EventNode::render); the node moves it on
        s.loop = v.loop;
        s.reverse = v.reverse;
        s.fadeInCurve = v.fadeInCurve;
        s.fadeOutCurve = v.fadeOutCurve;
        float gain = 1.0f;
        double speed = 1.0;
        voiceLevels(inst, v, gain, speed);
        s.gain = gain;
        s.rate = speed;
        const Frame startAt = std::max(v.startFrame, nowFrame);
        if (v.entryFade > 0) {  // it starts at a crossfading jump
            s.fadeInStart = startAt;
            s.fadeInFrames = v.entryFade;
            s.fadeInFrom = 0.0f;
            s.fadeInCurve = FadeCurve::EqualPower;
        } else if (v.fadeInFrames > 0 && elapsed < v.fadeInFrames) {
            s.fadeInStart = startAt;
            s.fadeInFrom = static_cast<float>(elapsed) / static_cast<float>(v.fadeInFrames);
            s.fadeInFrames = v.fadeInFrames - elapsed;
        } else if (elapsed > 0) {  // it starts inside the sound: a few milliseconds of fade, no click
            s.fadeInStart = startAt;
            s.fadeInFrames = frames(0.008);
            s.fadeInCurve = FadeCurve::Linear;
        }
        if (v.stopFrame) {
            s.stopFrame = v.stopFrame;
            s.fadeOutFrames = v.loopCut ? frames(0.005) : std::min(v.fadeOutFrames, v.stopFrame - std::min(v.stopFrame, startAt));
        }
        inst.node->start(s);
        v.waiting = false;
        v.slot = slot;
        v.data = std::move(data);
        v.sentGain = gain;
        v.sentRate = speed;
        ++realVoices;
        return Realized::Yes;
    }

    // The spatializer plugin of a 3D instance: the spatializer's (Steam Audio) while the budget of spatial voices
    // has room for it, else the built-in panner.
    std::string spatialPlugin(const Instance& inst) const {
        if (offline || !inst.wantSpatial || !startedSpatializer) return "me.panner";
        return defaultSpatialPlugin();
    }
    // The plugin of a 3D event's implicit spatializer: the spatializer package's own plugin, or its voices through
    // the generic one, or (no spatializer) the panner.
    std::string defaultSpatialPlugin() const {
        if (!startedSpatializer || offline) return "me.panner";
        const char* id = startedSpatializer->pluginId();
        return id && findPlugin(id) ? id : "me.spatializer";
    }

    // The event's chain: its effects, the fader and (3D) the spatializer. Null for a 2D event without effects.
    // The instance's modulations against the chains it runs (null: none).
    std::unique_ptr<ModProgram> makeMods(const Instance& inst, EffectChain* event, const std::vector<EffectChain*>& tracks, const ModProgram* previous) const {
        if (inst.desc->modulations.empty()) return nullptr;
        struct View {
            EffectChain* event;
            const std::vector<EffectChain*>* tracks;
        } view{event, &tracks};
        auto index = [](int track, const std::string& element, const void* user) {
            const View& v = *static_cast<const View*>(user);
            EffectChain* c = track < 0 ? v.event : (track < static_cast<int>(v.tracks->size()) ? (*v.tracks)[static_cast<size_t>(track)] : nullptr);
            return c ? c->find(element) : -1;
        };
        auto p = ModProgram::build(*inst.desc, static_cast<uint32_t>(inst.id * 2654435761u), index, &view, previous);
        if (p && p->empty()) p.reset();
        if (p)  // curves against parameters, evaluated here every tick
            for (auto& t : p->targets()) t.control.store(modControl(inst, t), std::memory_order_relaxed);
        return p;
    }

    // The sum of a target's curves against parameters (control thread).
    float modControl(const Instance& inst, const ModProgram::Target& t) const {
        float sum = 0.0f;
        const auto& mods = inst.desc->modulations;
        for (int i : t.curves)
            if (i >= 0 && i < static_cast<int>(mods.size())) sum += mods[static_cast<size_t>(i)].curve.evaluate(paramValue(inst, mods[static_cast<size_t>(i)].parameter));
        return sum;
    }

    // Every tick for a real instance: built-in parameters, the timeline and release for the node's modulations,
    // and its curves against parameters.
    void updateMods(Instance& inst, Frame nowFrame, float dt) {
        if (inst.positioned) {
            const Listener l = listenerOf(inst.owner);
            SpatialParams sp;
            sp.source = inst.position;
            sp.listener = l.position;
            sp.listenerForward = l.forward;
            sp.listenerUp = l.up;
            const Vec3 dir = directionInListenerSpace(sp);
            inst.builtin[0] = std::sqrt(distanceSq(inst.position, l.position));
            inst.builtin[1] = std::atan2(dir.x, -dir.z) * 57.29578f;                        // degrees, + to the right
            inst.builtin[2] = std::asin(std::clamp(dir.y, -1.0f, 1.0f)) * 57.29578f;          // degrees, + above
            if (inst.hasLastPosition && dt > 0.0f) {
                const float speed = std::sqrt(distanceSq(inst.position, inst.lastPosition)) / dt;
                inst.builtin[3] += (speed - inst.builtin[3]) * std::min(1.0f, dt / 0.1f);  // smoothed over 0.1 s
            }
            inst.lastPosition = inst.position;
            inst.hasLastPosition = true;
            AudioEffect* spatial = inst.node ? inst.node->spatialEffect() : nullptr;
            inst.builtin[4] = spatial ? std::clamp(spatial->readout(0), 0.0f, 1.0f) : 0.0f;
        }
        if (!inst.node || !inst.node->mods()) return;
        if (inst.baseFrame != inst.sentBase || inst.releasedPass != inst.sentPass) {
            inst.node->setClock(inst.baseFrame, inst.loop.on, inst.loop.start, inst.loop.end, inst.releasedPass);
            inst.sentBase = inst.baseFrame;
            inst.sentPass = inst.releasedPass;
        }
        if ((inst.released || inst.stopping) && !inst.sentRelease) {
            inst.node->setRelease(nowFrame);
            inst.sentRelease = true;
        }
        for (auto& t : inst.node->mods()->targets()) t.control.store(modControl(inst, t), std::memory_order_relaxed);
    }

    // The event's chain as an instance runs it: a 2D play of a 3D event (at the listener) leaves its spatializer out.
    static std::vector<EffectElement> eventElements(const Instance& inst) {
        std::vector<EffectElement> chain = inst.desc->chain;
        if (inst.positioned) return chain;
        std::vector<std::string> spatial;
        for (const EffectElement& e : chain)
            if (const PluginFactory* f = findPlugin(e.plugin); f && (f->info->flags & kPluginSpatial)) spatial.push_back(e.id);
        for (const std::string& id : spatial) removeFromChain(chain, id);
        return chain;
    }

    std::unique_ptr<EffectChain> makeEventChain(const Instance& inst, uint32_t channels) const {
        const AudioEventDesc& d = *inst.desc;
        if (d.chain.empty() && !inst.positioned) return nullptr;
        EffectChain::Setup cs;
        cs.sampleRate = rate;
        cs.maxFrames = 512;
        cs.channels = channels;
        cs.fader = true;
        const std::string plugin = spatialPlugin(inst);
        if (inst.positioned) cs.spatialPlugin = defaultSpatialPlugin();
        cs.spatialOverride = plugin;
        cs.trackOf = &trackIndexOf;
        cs.trackUser = &d;
        return std::make_unique<EffectChain>(eventElements(inst), cs);
    }

    // The index of the track with this id in an event (a sidechain of a chain of the event), or -1.
    static int trackIndexOf(const std::string& id, const void* user) {
        const AudioEventDesc& d = *static_cast<const AudioEventDesc*>(user);
        for (size_t t = 0; t < d.tracks.size(); ++t)
            if (d.tracks[t].id == id || d.tracks[t].name == id) return static_cast<int>(t);
        return -1;
    }

    // The chain of a strip: a track's instrument and effects, a lane's (AudioEventDesc::lanes). Null when it has none.
    std::unique_ptr<EffectChain> makeStripChain(const AudioEventDesc& d, int strip, uint32_t channels) const {
        const std::vector<EffectElement> elements = d.stripElements(strip);
        if (elements.empty()) return nullptr;
        EffectChain::Setup cs;
        cs.sampleRate = rate;
        cs.maxFrames = 512;
        cs.channels = channels;
        cs.trackOf = &trackIndexOf;
        cs.trackUser = &d;
        cs.outChannels = channels;
        // a track's chain hands the mix on in the mix's channels (a stereo-only effect on a mono 3D event's track
        // is fed the mono signal twice and mixed down after)
        return std::make_unique<EffectChain>(elements, cs);
    }

    // Whether a 3D instance can go through a mono graph: every sound of its voices is known and mono.
    // False with `wait`: a sound's format is not known yet (its file is being decoded).
    bool monoGraph(Instance& inst, bool& wait) {
        wait = false;
        if (!inst.positioned || inst.voices.empty()) return false;
        bool mono = true;
        for (auto& v : inst.voices) {
            if (v->stream) return false;
            uint64_t length = 0;
            uint32_t channels = 0;
            if (cache.info(v->key, length, channels)) {
                mono = mono && channels == 1;
            } else if (!cache.failed(v->key)) {
                cache.request(v->key, *v->file, v->stretch);
                if (!cache.info(v->key, length, channels) && !cache.failed(v->key)) wait = true;
                else mono = mono && channels == 1;
            }
        }
        return mono && !wait;
    }

    // Makes an instance real: its group, its spatial voice, and its voices where they are by now. False: not
    // yet (a file is still being decoded).
    bool realize(Instance& inst, Frame nowFrame) {
        if (inst.real) return true;
        bool wait = false;
        const bool mono = monoGraph(inst, wait);
        if (wait) return false;
        const AudioEventDesc& d = *inst.desc;
        Bus* bus = findBus(d.bus);
        if (!bus) bus = findBus("");
        ma_node* busNode = bus && bus->group ? reinterpret_cast<ma_node*>(bus->group.get()) : ma_engine_get_endpoint(&engine);
        const ma_uint32 channels = mono ? 1u : 2u;

        // the instance's node: its voices, tracks with their chains and sends, gain and fades, the event's chain
        EventNode::Setup setup;
        setup.graph = ma_engine_get_node_graph(&engine);
        setup.channels = inst.positioned ? channels : 2u;
        setup.tracks = static_cast<uint32_t>(std::max<size_t>(1, d.tracks.size()));
        const std::vector<std::pair<int, int>> lanes = d.lanes();
        for (const auto& [track, clip] : lanes) setup.lanes.push_back(track);
        const size_t strips = setup.tracks + lanes.size();
        setup.streamInputs = d.stream ? static_cast<uint32_t>(strips) : 0u;
        setup.sampleRate = rate;
        setup.maxFrames = 512;
        size_t clips = 0;
        for (const AudioTrack& t : d.tracks) clips += t.clips.size();
        setup.maxVoices = static_cast<uint32_t>(std::max<size_t>(clips * 2 + 4, 8));
        setup.chain = makeEventChain(inst, setup.channels);
        inst.spatialized = inst.positioned && setup.chain && spatialPlugin(inst) != std::string("me.panner");
        setup.trackChains.resize(strips);
        if (!d.tracks.empty())
            for (size_t t = 0; t < strips; ++t) setup.trackChains[t] = makeStripChain(d, static_cast<int>(t), setup.channels);
        // tracks line up for the latency of their chains (look-ahead limiters, pitch shifters, convolution)
        uint32_t latest = 0;
        // (lanes line up among themselves first, and the sounds that play straight into the track with them; a frozen or baked track's render is late by the latency it was rendered with)
        std::vector<uint32_t> latency(setup.tracks, 0u);
        setup.trackDelays.assign(strips, 0);
        setup.directDelays.assign(setup.tracks, 0);
        auto chainLatency = [&](size_t strip) { return setup.trackChains[strip] ? setup.trackChains[strip]->latencyFrames() : 0u; };
        for (size_t l = 0; l < lanes.size(); ++l) {
            uint32_t& direct = setup.directDelays[static_cast<size_t>(lanes[l].first)];
            direct = std::max(direct, chainLatency(setup.tracks + l));
        }
        for (size_t l = 0; l < lanes.size(); ++l)
            setup.trackDelays[setup.tracks + l] = setup.directDelays[static_cast<size_t>(lanes[l].first)] - chainLatency(setup.tracks + l);
        inst.directDelays = setup.directDelays;
        for (size_t t = 0; t < latency.size(); ++t) {
            latency[t] = setup.directDelays[t] + chainLatency(t);
            if (t < d.tracks.size() && d.tracks[t].latency > 0.0f) latency[t] += static_cast<uint32_t>(std::lround(d.tracks[t].latency * static_cast<float>(setup.sampleRate)));
            latest = std::max(latest, latency[t]);
        }
        for (size_t t = 0; t < latency.size(); ++t) setup.trackDelays[t] = latest - latency[t];
        inst.trackLatency = latest;
        // sends: one output per bus a track sends to
        std::vector<Bus*> sendBuses;
        setup.sends.resize(setup.tracks);
        for (size_t t = 0; t < d.tracks.size(); ++t)
            for (const SendDesc& s : d.tracks[t].sends) {
                Bus* target = findBus(s.bus);
                if (!target || !target->group) continue;
                auto it = std::find(sendBuses.begin(), sendBuses.end(), target);
                if (it == sendBuses.end()) {
                    sendBuses.push_back(target);
                    it = sendBuses.end() - 1;
                }
                setup.sends[t].emplace_back(static_cast<int>(it - sendBuses.begin()) + 1, dbToGain(s.levelDb));
            }
        setup.outputs = 1 + static_cast<uint32_t>(sendBuses.size());
        {
            std::vector<EffectChain*> tracks;
            for (auto& c : setup.trackChains) tracks.push_back(c.get());
            setup.mods = makeMods(inst, setup.chain.get(), tracks, nullptr);
        }
        inst.node = std::make_unique<EventNode>(std::move(setup));
        inst.sentTrackGain.clear();
        inst.noteFrame = INT64_MIN;
        inst.sentBase = INT64_MIN;
        inst.sentPass = -2;
        inst.sentRelease = false;
        if (inst.node->valid() && inst.node->mods()) {  // the first block already knows where the timeline is
            inst.node->setClock(inst.baseFrame, inst.loop.on, inst.loop.start, inst.loop.end, inst.releasedPass);
            inst.sentBase = inst.baseFrame;
            inst.sentPass = inst.releasedPass;
        }
        if (!inst.node->valid()) {
            inst.node.reset();
            inst.spatialized = false;
            return false;
        }
        pushParams(inst, true);  // the first block already has the right position
        inst.node->setMetering(inst.metering);
        ma_node_attach_output_bus(inst.node->node(), 0, busNode, 0);
        for (size_t k = 0; k < sendBuses.size(); ++k)
            ma_node_attach_output_bus(inst.node->node(), static_cast<ma_uint32>(k + 1), reinterpret_cast<ma_node*>(sendBuses[k]->group.get()), 0);
        stripGains(inst);
        for (const auto& k : inst.keys) sendNote(inst, k[0], nowFrame, k[1], k[2]);
        inst.real = true;
        inst.appliedGain = inst.appliedPitch = -1.0f;
        applyInstance(inst);
        // the event's fade-in where the instance is in it; coming back later: a short fade, no click
        const Frame since = std::max<Frame>(0, nowFrame - inst.baseFrame);
        const Frame fadeIn = frames(inst.fadeIn >= 0.0f ? inst.fadeIn : d.fadeIn);
        if (inst.stopping) {
            const Frame left = std::max<Frame>(1, inst.stopAt - nowFrame);
            inst.node->fade(1.0f, 0.0f, left);
        } else if (!inst.faded && fadeIn > 0 && since < fadeIn) {  // (from its timeline 0 when that is still to come)
            inst.node->fade(static_cast<float>(since) / static_cast<float>(fadeIn), 1.0f, fadeIn - since, std::max(nowFrame, inst.baseFrame));
        } else if (inst.faded) {
            inst.node->fade(0.0f, 1.0f, frames(0.01));
        }
        inst.faded = true;
        for (auto& v : inst.voices)
            if (realizeVoice(inst, *v, nowFrame) == Realized::Over) v->instrument = -1;  // over
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return v->instrument < 0; });
        return true;
    }

    // ------------------------------------------------------------------ events and sounds
    std::shared_ptr<const AudioEventDesc> event(AssetId id) {
        if (!id) return nullptr;
        eventLoaders().ensure();
        return AssetManager::instance().get<AudioEventDesc>(id);
    }

    // The files of an event's sounds (the caller's thread: the asset database is not the control thread's).
    void resolveFiles(AssetId eventId, const AudioEventDesc& d, std::unordered_map<AssetId, fs::path>& out) {
        AssetDatabase* assets = activeAssets();
        for (const auto& [sound, file] : d.files) out.emplace(sound, file);  // renders of frozen tracks
        for (AssetId sound : d.allSounds()) {
            if (out.count(sound)) continue;
            const AssetInfo* source = assets ? assets->find(sound) : nullptr;
            if (!source || source->type != AssetType::Audio) {
                if (warnedMissing.insert(sound).second)
                    logWarn("audio: event {}: sound {} is missing", assets ? assets->displayName(eventId) : std::string("?"), AssetDatabase::idToString(sound));
                continue;
            }
            out.emplace(sound, source->path);
            if (source->path.extension() == kSoundGraphExtension) shareSoundPaths(*assets);  // for its sample nodes
            if (hotReload) {  // the editor: a sound file that changed is decoded again
                const FileStamp stamp = AssetManager::instance().fileStamp(source->path);
                auto [it, added] = soundStamps.try_emplace(sound, stamp);
                if (!added && it->second != stamp) {
                    it->second = stamp;
                    cache.invalidate(sound);
                }
            }
        }
    }

    // Which sound of an instrument plays this time (-1: none).
    int pickSound(AssetId eventId, Owner owner, int track, int instrument, const AudioClip& in) {
        const int n = static_cast<int>(in.sounds.size());
        if (n == 0) return -1;
        if (n == 1) return 0;
        PlaylistState& p = playlists[{eventId, owner, track, instrument}];
        int pick = 0;
        switch (in.playlist) {
            case Playlist::Sequential: pick = p.next % n; p.next = (pick + 1) % n; break;
            case Playlist::Shuffle: {
                std::erase_if(p.order, [n](int i) { return i >= n; });  // the event was edited: it has fewer sounds now
                if (p.order.empty()) {
                    for (int i = 0; i < n; ++i) p.order.push_back(i);
                    std::shuffle(p.order.begin(), p.order.end(), rng);
                    if (p.order.back() == p.last && n > 1) std::swap(p.order.front(), p.order.back());  // no repeat across rounds
                }
                pick = p.order.back();
                p.order.pop_back();
                break;
            }
            case Playlist::Random:
            default: {
                float total = 0.0f;
                for (const AudioEventSound& s : in.sounds) total += s.weight;
                if (total <= 0.0f) return static_cast<int>(rng() % static_cast<unsigned>(n));
                for (int tries = 0; tries < 3; ++tries) {  // avoid playing the same sound twice in a row
                    float r = random01() * total;
                    pick = n - 1;
                    for (int i = 0; i < n; ++i) {
                        r -= in.sounds[static_cast<size_t>(i)].weight;
                        if (r <= 0.0f) {
                            pick = i;
                            break;
                        }
                    }
                    if (pick != p.last) break;
                }
                break;
            }
        }
        p.last = pick;
        return pick;
    }

    float paramValue(const Instance& inst, const std::string& name) const {
        if (auto it = inst.params.find(name); it != inst.params.end()) return it->second.current;
        if (inst.positioned && !name.empty() && name[0] >= 'A' && name[0] <= 'Z')
            for (int i = 0; i < 5; ++i)
                if (name == kBuiltinParams[i]) return inst.builtin[i];
        if (auto it = globals.find(name); it != globals.end()) return it->second.current;
        return 0.0f;
    }

    // ------------------------------------------------------------------ the timeline
    // Seconds since timeline 0 at which timeline time `t` of pass `k` plays.
    static double linearTime(const LoopRange& l, double t, int k) {
        if (!l.on || k == 0) return t;
        const double r = l.end - l.start;
        return l.end + (k - 1) * r + (t - l.start);
    }
    // The pass and timeline time of `tau` seconds since timeline 0.
    static std::pair<int, double> timelineAt(const LoopRange& l, double tau, int releasedPass) {
        if (!l.on || tau < l.end || releasedPass == 0) return {0, tau};
        const double r = l.end - l.start;
        int k = 1 + static_cast<int>(std::floor((tau - l.end) / r));
        k = std::min(k, releasedPass);
        return {k, l.start + (tau - linearTime(l, l.start, k))};
    }
    static bool eligible(const LoopRange& l, const AudioClip& in, int k, int releasedPass) {
        if (!l.on) return k == 0;
        if (k > releasedPass) return false;
        const bool last = k == releasedPass;
        if (k == 0) return in.start < l.end || last;
        return in.start >= l.start && (in.start < l.end || last);
    }
    // Where an instance's time is: now, or where it was paused.
    Frame instanceNow(const Instance& inst, Frame nowFrame) const { return inst.paused ? inst.pausedAt : nowFrame; }
    double tauOf(const Instance& inst, Frame nowFrame) const {
        const Frame at = instanceNow(inst, nowFrame);
        return at >= inst.baseFrame ? static_cast<double>(at - inst.baseFrame) / rate : 0.0;
    }

    // The playhead reached an instrument: a voice, real at once when its instance is.
    void startVoice(Instance& inst, int t, int i, int pass, Frame frame, Frame nowFrame) {
        const AudioEventDesc& d = *inst.desc;
        const AudioClip& in = d.tracks[static_cast<size_t>(t)].clips[static_cast<size_t>(i)];
        const int pick = pickSound(inst.event, inst.owner, t, i, in);
        if (pick < 0) return;
        const AssetId sourceId = in.sounds[static_cast<size_t>(pick)].source;
        const auto file = inst.files.find(sourceId);
        if (file == inst.files.end()) return;  // missing (warned when the event started)
        auto v = std::make_unique<Voice>();
        v->track = t;
        v->instrument = i;
        v->pass = pass;
        v->source = sourceId;
        v->stretch = d.clipStretch(in);
        v->key = stretchedKey(sourceId, v->stretch);
        v->file = &file->second;
        v->loop = in.loop;
        v->stream = d.stream && file->second.extension() != kSoundGraphExtension;  // (a graph is rendered whole)
        v->gain = dbToGain(in.volumeDb - random01() * in.volumeRandomDb);
        v->pitch = semitonesToPitch(in.pitchSemitones + (random01() * 2.0f - 1.0f) * in.pitchRandomSemitones);
        v->startFrame = frame;
        v->reverse = in.reverse && !v->stream;
        v->offset = static_cast<double>(in.offset) * rate * v->stretch;  // the offset counts in the sound as recorded
        v->fadeInCurve = in.fadeInCurve;
        v->fadeOutCurve = in.fadeOutCurve;
        float fadeIn = in.fadeIn, fadeOut = in.fadeOut;
        // clips overlapping on a track that crossfades: the earlier fades out over the overlap, the later in
        const AudioTrack& track = d.tracks[static_cast<size_t>(t)];
        if (track.crossfade && in.length > 0.0f) {
            for (size_t j = 0; j < track.clips.size(); ++j) {
                const AudioClip& o = track.clips[j];
                if (static_cast<int>(j) == i || o.length <= 0.0f) continue;
                if (o.start < in.start && o.end() > in.start && in.end() - in.start > 0.0f) {
                    const float overlap = std::min(o.end(), in.end()) - in.start;
                    if (overlap > fadeIn) {
                        fadeIn = overlap;
                        v->fadeInCurve = track.crossfadeCurve;
                    }
                }
                if (o.start > in.start && o.start < in.end() && o.end() > in.end()) {
                    const float overlap = in.end() - o.start;
                    if (overlap > fadeOut) {
                        fadeOut = overlap;
                        v->fadeOutCurve = track.crossfadeCurve;
                    }
                }
            }
        }
        v->fadeInFrames = frames(fadeIn);
        v->fadeOutFrames = frames(fadeOut);
        // where it ends: its length, and the end of the loop pass when the playhead will jump back
        if (in.length > 0.0f) {
            v->lengthStop = frame + frames(in.length);
            v->stopFrame = v->lengthStop;
        }
        if (inst.loop.on && pass < inst.releasedPass && in.start < inst.loop.end && (in.length <= 0.0f || in.end() > inst.loop.end)) {
            const Frame cut = inst.baseFrame + frames(linearTime(inst.loop, inst.loop.end, pass));
            if (!v->stopFrame || cut < v->stopFrame) {
                v->stopFrame = cut;
                v->loopCut = true;
            }
        }
        if (inst.entryFadeFrames > 0 && frame <= inst.entryFadeAt) v->entryFade = inst.entryFadeFrames;
        if (v->stopFrame && v->stopFrame <= nowFrame) return;  // already over (a seek past it)
        if (inst.real && realizeVoice(inst, *v, nowFrame) == Realized::Over) return;
        inst.voices.push_back(std::move(v));
    }

    void applyVoice(const Instance& inst, Voice& v) {
        if (v.slot >= 0 && inst.node) {
            float gain = 1.0f;
            double speed = 1.0;
            voiceLevels(inst, v, gain, speed);
            if (gain != v.sentGain) {
                inst.node->setVoiceGain(v.slot, gain);
                v.sentGain = gain;
            }
            if (speed != v.sentRate) {
                inst.node->setVoiceRate(v.slot, speed);
                v.sentRate = speed;
            }
            return;
        }
        if (!v.sound) return;
        const AudioTrack& track = inst.desc->tracks[static_cast<size_t>(v.track)];
        float db = track.volumeDb, semitones = 0.0f;
        for (const AutomationCurve& c : track.automation) {
            const float y = c.curve.evaluate(paramValue(inst, c.parameter));
            if (c.target == AutomationTarget::Volume) db += y;
            else semitones += y;
        }
        ma_sound_set_volume(v.sound.get(), v.strip != v.track ? v.gain : track.mute ? 0.0f : dbToGain(db) * v.gain);
        // the instance's pitch is applied here, on each voice: groups do not resample (a group's resampler would
        // keep the last sample of what played into it and let it out, as a click, when the next sound starts)
        ma_sound_set_pitch(v.sound.get(), semitonesToPitch(semitones) * v.pitch * inst.basePitch * inst.userPitch);
    }

    // Starts what the playhead reaches soon (and, after a seek, what it is already inside of); returns true
    // while anything is still to come.
    bool schedule(Instance& inst, Frame nowFrame, Frame limit = INT64_MAX) {
        const AudioEventDesc& d = *inst.desc;
        const Frame horizon = std::min(nowFrame + frames(kLookahead), limit - 1);
        const double tau = nowFrame >= inst.baseFrame ? static_cast<double>(nowFrame - inst.baseFrame) / rate : 0.0;
        const int current = timelineAt(inst.loop, tau, inst.releasedPass).first;
        const int lastPass = !inst.loop.on ? 0 : std::min(current + 1, inst.releasedPass);
        bool pending = inst.loop.on && inst.releasedPass == INT_MAX;  // looping: always more to come
        for (int k = current; k <= lastPass; ++k) {
            for (size_t t = 0; t < d.tracks.size(); ++t) {
                const AudioTrack& track = d.tracks[t];
                for (size_t i = 0; i < track.clips.size(); ++i) {
                    const AudioClip& in = track.clips[i];
                    int& done = inst.triggeredPass[t][i];
                    if (done >= k || !eligible(inst.loop, in, k, inst.releasedPass)) continue;
                    const Frame frame = inst.baseFrame + frames(linearTime(inst.loop, in.start, k));
                    if (frame > horizon) {
                        pending = true;
                        continue;
                    }
                    if (frame >= limit) continue;
                    done = k;
                    if (track.mute || (in.sounds.empty() && !in.event)) continue;
                    if (!in.conditionParameter.empty()) {
                        const float v = paramValue(inst, in.conditionParameter);
                        if (v < in.conditionMin || v > in.conditionMax) continue;
                    }
                    if (in.probability < 1.0f && random01() >= in.probability) continue;
                    if (in.event) {  // a nested event: an instance of its own, started after this pass
                        nestedStarts.push_back({inst.id, static_cast<int>(t), static_cast<int>(i), frame});
                        pending = true;  // it lives on until it has its child
                        continue;
                    }
                    startVoice(inst, static_cast<int>(t), static_cast<int>(i), k, frame, nowFrame);
                }
            }
        }
        return pending;
    }

    Listener listenerOf(Owner owner) const {
        const auto it = listeners.find(owner);
        return it != listeners.end() ? it->second : Listener{};
    }

    void pushParams(Instance& inst, bool updateVoice) {
        if (!inst.node || !inst.node->spatialEffect()) return;
        const Listener l = listenerOf(inst.owner);
        const AudioEventDesc& d = *inst.desc;
        SpatialParams p;
        p.source = inst.position;
        p.sourceForward = inst.forward;
        p.listener = l.position;
        p.listenerForward = l.forward;
        p.listenerUp = l.up;
        p.distanceGain = d.gainAt(std::sqrt(distanceSq(inst.position, l.position)));
        p.spatialBlend = d.spatialBlend;
        p.hrtf = d.hrtf;
        p.airAbsorption = d.airAbsorption;
        p.occlusion = d.occlusion;
        p.reverb = d.reverb;
        p.reflections = d.reflections;
        p.volume = inst.silent() ? 0.0f : inst.baseGain * inst.userGain;
        // an explicit spatializer element's settings win over the event's 3D fields
        for (const EffectElement& e : d.chain) {
            const PluginFactory* f = findPlugin(e.plugin);
            if (!f || !(f->info->flags & kPluginSpatial)) continue;
            p.spatialBlend = e.param("blend", p.spatialBlend);
            p.hrtf = e.param("hrtf", p.hrtf ? 1.0f : 0.0f) > 0.5f;
            p.airAbsorption = e.param("airAbsorption", p.airAbsorption ? 1.0f : 0.0f) > 0.5f;
            p.occlusion = e.param("occlusion", p.occlusion ? 1.0f : 0.0f) > 0.5f;
            p.reverb = e.param("reverb", p.reverb ? 1.0f : 0.0f) > 0.5f;
            p.reflections = e.param("reflections", p.reflections);
        }
        if (updateVoice) inst.node->spatialEffect()->spatialUpdate(p);
        inst.node->setSpatial(p);
    }

    void applyInstance(Instance& inst) {
        if (!inst.node) return;
        const float gain = inst.silent() ? 0.0f : inst.baseGain * inst.userGain;
        if (gain != inst.appliedGain) {
            inst.node->setGain(gain);
            inst.appliedGain = gain;
        }
        const float pitch = inst.basePitch * inst.userPitch;
        if (pitch != inst.appliedPitch) {
            inst.appliedPitch = pitch;
            for (auto& v : inst.voices) applyVoice(inst, *v);
        }
    }

    // How loud an instance is heard (linear), and its rank against the others.
    void rate_(Instance& inst) {
        inst.audibility = loudness(inst);
        if (inst.silent()) inst.audibility = 0.0f;
        inst.key = inst.audibility * std::pow(10.0f, static_cast<float>(inst.desc->priority - 50) / 25.0f);
    }

    // The same, whether it is silent or not.
    float loudness(Instance& inst) const {
        const AudioEventDesc& d = *inst.desc;
        float a = inst.baseGain * inst.userGain;
        inst.distance = 0.0f;
        if (inst.positioned) {
            const Listener l = listenerOf(inst.owner);
            inst.distance = std::sqrt(distanceSq(inst.position, l.position));
            // what is not spatialized of it (spatialBlend < 1) is heard at any distance
            a *= d.spatialBlend * d.gainAt(inst.distance) + (1.0f - d.spatialBlend);
        }
        return a;
    }

    // ---- several worlds heard at once: the people on one screen (AudioEngine::setFocus)
    bool hears(Owner world) const { return focus.empty() || std::find(focus.begin(), focus.end(), world) != focus.end(); }
    // Muted by the focus (only worlds are: previews are always heard).
    bool outOfFocus(Owner owner) const { return !hears(owner) && isWorld(owner); }
    bool isWorld(Owner owner) const { return std::find(worlds.begin(), worlds.end(), owner) != worlds.end(); }
    // The world whose surroundings the spatializer simulates.
    Owner leadWorld() const { return !focus.empty() ? focus.front() : worlds.empty() ? nullptr : worlds.front(); }
    // A sound of another heard world: the spatializer has one listener, the lead's, so the panner places it.
    bool forSpatializer(const Instance& inst) const { return inst.positioned && (inst.owner == leadWorld() || !isWorld(inst.owner)); }
    bool sharesScreen() const { return worlds.size() > 1 && focus.size() != 1; }

    // Two worlds' copies of one sound: clients of the same map instance each play what happens there.
    bool sameSound(const Instance& a, const Instance& b) const {
        constexpr float kPlace = 1.0f;     // m: clients interpolate at slightly different times
        constexpr double kTogether = 0.25;  // s between the starts of a one-shot
        if (a.event != b.event || a.owner == b.owner || a.positioned != b.positioned) return false;
        if (a.positioned && distanceSq(a.position, b.position) > kPlace * kPlace) return false;
        return a.desc->loops() || std::fabs(a.startedAt - b.startedAt) < kTogether;
    }
    bool mayEcho(const Instance& inst) const { return !inst.muted && !inst.nested && !inst.stopping && !inst.paused && isWorld(inst.owner); }

    void setEcho(Instance& inst, bool echo) {
        if (inst.echo == echo) return;
        inst.echo = echo;
        applyInstance(inst);
    }

    // Of every sound several heard worlds play, the copy heard best stays. The one heard now keeps its place unless
    // another is clearly louder, so a sound halfway between two players does not jump from one to the other.
    void findEchoes() {
        if (!sharesScreen()) {
            for (auto& [id, inst] : instances) setEcho(*inst, false);
            return;
        }
        constexpr float kClearly = 1.25f;
        std::unordered_map<AssetId, std::vector<Instance*>> byEvent;
        for (auto& [id, inst] : instances) {
            if (mayEcho(*inst)) byEvent[inst->event].push_back(inst.get());
            else if (!inst->stopping) setEcho(*inst, false);  // (a sound that fades out stays as it is)
        }
        for (auto& [event, all] : byEvent) {
            auto rank = [&](Instance* i) { return loudness(*i) * (i->echo ? 1.0f : kClearly); };
            std::vector<std::pair<float, Instance*>> order;
            for (Instance* i : all) order.emplace_back(rank(i), i);
            std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second->id < b.second->id; });
            std::vector<Instance*> heard;
            for (auto& [r, i] : order) {
                const bool echo = std::any_of(heard.begin(), heard.end(), [&](Instance* h) { return sameSound(*h, *i); });
                if (!echo) heard.push_back(i);
                setEcho(*i, echo);
            }
        }
    }

    float threshold() const { return dbToGain(settings.virtualBelowDb); }

    // A virtual voice that would have ended by now.
    bool virtualVoiceOver(Instance& inst, Voice& v, Frame at) {
        if (v.stopFrame && at >= v.stopFrame) return true;
        if (v.loop) return false;
        uint64_t length = 0;
        uint32_t channels = 0;
        if (v.stream) return false;  // its length is not known without opening it: it ends when it is heard again
        if (!cache.info(v.key, length, channels)) {
            if (cache.failed(v.key)) return true;
            cache.request(v.key, *v.file, v.stretch);  // to learn its length
            return false;
        }
        return v.offset + static_cast<double>(std::max<Frame>(0, at - v.startFrame)) * playRate(inst, v) >= static_cast<double>(length);
    }

    // One instance, every tick. False when it is over.
    // ------------------------------------------------------------------ music
    // The loop of an event's timeline from timeline time `t` on: its loop region, or (with sections) the looping
    // section `t` is in or reaches first.
    static LoopRange loopFor(const AudioEventDesc& d, double t) {
        LoopRange l;
        if (d.sections.empty()) {
            l.on = d.loopRegion && d.loopEnd > d.loopStart;
            l.start = d.loopStart;
            l.end = d.loopEnd;
            return l;
        }
        const AudioSection* best = nullptr;
        for (const AudioSection& s : d.sections)
            if (s.loop && s.end > t + 1e-6 && (!best || s.start < best->start)) best = &s;
        if (best) l.on = true, l.start = best->start, l.end = best->end;
        return l;
    }

    // The timeline time and pass at an engine frame (before the last jump's frame: the timeline it left).
    std::pair<int, double> timelineAtFrame(const Instance& inst, Frame f) const {
        if (inst.previous.on && f < inst.previous.until) {
            const double tau = f >= inst.previous.baseFrame ? static_cast<double>(f - inst.previous.baseFrame) / rate : 0.0;
            return timelineAt(inst.previous.loop, tau, inst.previous.releasedPass);
        }
        const double tau = f >= inst.baseFrame ? static_cast<double>(f - inst.baseFrame) / rate : 0.0;
        return timelineAt(inst.loop, tau, inst.releasedPass);
    }

    // The first frame at or after `earliest` that is on the quantization grid; `timeline` gets the timeline time it
    // is at. Beats and bars without a tempo, and a missing section or marker, fall back to `earliest`.
    Frame quantizedFrame(const Instance& inst, Quantize q, Frame earliest, double* timeline = nullptr) const {
        const AudioEventDesc& d = *inst.desc;
        const double tau = earliest >= inst.baseFrame ? static_cast<double>(earliest - inst.baseFrame) / rate : 0.0;
        const auto [k, t] = timelineAt(inst.loop, tau, inst.releasedPass);
        const bool looping = inst.loop.on && k < inst.releasedPass;
        double target = t;
        if (q == Quantize::Beat || q == Quantize::Bar) {
            const TempoMap map = d.tempoMap();
            if (!map.empty()) target = q == Quantize::Beat ? map.nextBeat(t) : map.nextBar(t);
        } else if (q == Quantize::SectionEnd) {
            if (const AudioSection* s = d.sectionAt(static_cast<float>(t))) target = s->end;
            else if (looping) target = inst.loop.end;
        } else if (q == Quantize::Marker) {
            double best = -1.0;
            for (const AudioMarker& m : d.markers)
                if (m.time >= t - 1e-6 && (best < 0.0 || m.time < best)) best = m.time;
            if (best >= 0.0) target = best;
            else if (looping) target = inst.loop.end;
        }
        if (looping && target > inst.loop.end) target = inst.loop.end;  // the playhead turns back there first
        if (timeline) *timeline = target;
        if (q == Quantize::Now) return earliest;
        return std::max(earliest, inst.baseFrame + frames(linearTime(inst.loop, target, k)));
    }

    // Asks for a jump to timeline time `to` at the quantization point after the next block and tick.
    void requestJump(Instance& inst, Frame nowFrame, double to, const std::string& target, Quantize q, TransitionKind kind, float fade) {
        const Frame earliest = instanceNow(inst, nowFrame) + frames(0.02);  // a block and a tick from now
        inst.jump.pending = true;
        inst.jump.frame = quantizedFrame(inst, q, earliest);
        inst.jump.to = to;
        inst.jump.kind = kind;
        inst.jump.fade = fade;
        inst.jump.target = target;
    }

    // The jump's frame is within the scheduling horizon: what plays stops (as the transition says), the timeline
    // starts again at the target at exactly that frame.
    void performJump(Instance& inst) {
        const Frame at = inst.jump.frame;
        schedule(inst, at - frames(kLookahead), at);  // what the old timeline starts before the jump still plays
        const TransitionKind kind = inst.jump.kind;
        const Frame fade = kind == TransitionKind::Cut ? frames(0.01) : frames(std::max(0.005f, inst.jump.fade));
        if (kind != TransitionKind::Ring)
            for (auto& v : inst.voices) {
                if (v->startFrame >= at) {
                    unrealizeVoice(inst, *v);
                    v->instrument = -1;
                    continue;
                }
                const Frame stop = kind == TransitionKind::Cut ? at : at + fade;
                if (v->stopFrame && v->stopFrame <= stop) continue;
                v->stopFrame = v->lengthStop = stop;
                v->fadeOutFrames = fade;
                v->fadeOutCurve = kind == TransitionKind::Cut ? FadeCurve::Linear : FadeCurve::EqualPower;
                v->loopCut = false;
                v->pendingStop = 0;
                if (v->slot >= 0 && inst.node) inst.node->setStop(v->slot, stop, fade, v->fadeOutCurve);
                if (v->sound) ma_sound_set_stop_time_with_fade_in_pcm_frames(v->sound.get(), clampFrame(stop), clampFrame(fade));
            }
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return v->instrument < 0; });
        if (kind != TransitionKind::Ring && inst.node)  // notes the jump cuts get their note-off there
            for (size_t t = 0; t < inst.desc->tracks.size(); ++t)
                if (inst.desc->tracks[t].isInstrument()) notesOff(inst, static_cast<int>(t), kind == TransitionKind::Cut ? at : at + fade);
        inst.previous = {true, at, inst.baseFrame, inst.loop, inst.releasedPass};
        const AudioEventDesc& d = *inst.desc;
        inst.baseFrame = at - frames(inst.jump.to);
        inst.loop = loopFor(d, inst.jump.to);
        inst.releasedPass = INT_MAX;
        for (auto& passes : inst.triggeredPass)
            for (int& p : passes) p = -1;
        inst.entryFadeAt = at;
        inst.entryFadeFrames = kind == TransitionKind::Crossfade ? fade : 0;
        inst.jump.pending = false;
        inst.pending = schedule(inst, at);  // what the target is inside of starts at the jump, from the right place
        inst.entryFadeFrames = 0;
    }

    // A transition's condition holds (its parameter in range, or at its label).
    bool conditionHolds(const Instance& inst, const AudioTransition& t) const {
        if (t.parameter.empty()) return false;
        const float v = paramValue(inst, t.parameter);
        if (!t.label.empty()) {
            const AudioParameterDesc* p = inst.desc->findParameter(t.parameter);
            if (!p)
                for (const AudioParameterDesc& g : settings.globalParameters)
                    if (g.name == t.parameter) p = &g;
            const int index = p ? p->labelIndex(t.label) : -1;
            return index >= 0 && std::lround(v) == index;
        }
        return v >= t.min && v <= t.max;
    }

    // Every tick: transitions whose condition holds, layers at bar lines, the jump when its frame comes near, the
    // music clock.
    void tickMusic(Instance& inst, Frame nowFrame, float dt) {
        const AudioEventDesc& d = *inst.desc;
        const Frame now = instanceNow(inst, nowFrame);
        const double t = timelineAtFrame(inst, now).second;
        const AudioSection* here = d.sectionAt(static_cast<float>(t));
        // transitions that happen by themselves
        if (!inst.jump.pending)
            for (const AudioTransition& tr : d.transitions) {
                if (!tr.from.empty() && (!here || here->name != tr.from)) continue;
                if (here && here->name == tr.to) continue;  // already there
                if (!conditionHolds(inst, tr)) continue;
                double to = -1.0;
                if (const AudioSection* s = d.findSection(tr.to)) to = s->start;
                else if (const AudioMarker* m = d.findMarker(tr.to)) to = m->time;
                if (to < 0.0) continue;
                requestJump(inst, nowFrame, to, tr.to, tr.quantize, tr.kind, tr.fade);
                break;
            }
        if (inst.jump.pending && inst.jump.frame <= now + frames(kLookahead)) performJump(inst);
        // layers: checked at bar lines (every tick without a tempo); their gain moves over their fade
        bool anyLayer = false;
        for (const AudioTrack& tr : d.tracks) anyLayer = anyLayer || tr.layer.active();
        if (anyLayer) {
            if (inst.layerGain.size() != d.tracks.size()) {
                inst.layerGain.assign(d.tracks.size(), 1.0f);
                inst.layerOn.assign(d.tracks.size(), 1);
                inst.layerBar = INT_MIN;
            }
            const TempoMap map = d.tempoMap();
            const int bar = map.empty() ? inst.layerBar + 1 : static_cast<int>(std::floor(map.barAt(t) + 1e-6));
            const bool first = inst.layerBar == INT_MIN;
            if (bar != inst.layerBar) {
                inst.layerBar = bar;
                for (size_t k = 0; k < d.tracks.size(); ++k) {
                    const LayerCondition& c = d.tracks[k].layer;
                    bool on = true;
                    if (c.active()) {
                        AudioTransition probe;
                        probe.parameter = c.parameter, probe.min = c.min, probe.max = c.max, probe.label = c.label;
                        on = conditionHolds(inst, probe);
                    }
                    inst.layerOn[k] = on ? 1 : 0;
                    if (first) inst.layerGain[k] = on ? 1.0f : 0.0f;
                }
            }
            for (size_t k = 0; k < d.tracks.size(); ++k) {
                const float target = inst.layerOn[k] ? 1.0f : 0.0f, fade = d.tracks[k].layer.fade;
                const float step = fade <= 0.0f ? 1.0f : dt / fade;
                float& g = inst.layerGain[k];
                g = g < target ? std::min(target, g + step) : std::max(target, g - step);
            }
        }
        if (inst.music) clockEvents(inst, now);
        if (inst.metronome) metronomeClicks(inst, now);
    }

    // Metronome clicks of the next lookahead: on the beats of the timeline, and before it starts (a count-in).
    void metronomeClicks(Instance& inst, Frame nowFrame) {
        if (!inst.node) return;
        const TempoMap map = inst.desc->tempoMap();
        if (map.empty()) return;
        const Frame upTo = nowFrame + frames(kLookahead);
        if (inst.metronomeFrame == INT64_MIN) inst.metronomeFrame = nowFrame;
        if (upTo <= inst.metronomeFrame) return;
        const Frame from = inst.metronomeFrame;
        // the count-in: whole beats before timeline 0, at the first beat's tempo
        if (from < inst.baseFrame) {
            const double beat = 60.0 / map.tempoAt(0.0);
            int beats = 4, note = 4;
            map.meterAt(0.0, beats, note);
            for (int n = 1; n <= 64; ++n) {
                const Frame f = inst.baseFrame - frames(beat * n);
                if (f < from) break;
                if (f < upTo) inst.node->click(f, n % beats == 0);
            }
        }
        walkTimeline(inst, std::max(from, inst.baseFrame), upTo, [&](double a, double b, Frame f0) {
            for (double beat = std::ceil(map.beatAt(a) - 1e-6);; beat += 1.0) {
                const double bt = map.timeOfBeat(beat);
                if (bt >= b - 1e-9) break;
                if (bt < a - 1e-9) continue;
                const double bar = map.barAt(bt);
                inst.node->click(f0 + frames(bt - a), std::fabs(bar - std::round(bar)) < 1e-6);
            }
        });
        inst.metronomeFrame = upTo;
    }

    // Where the last note clip ends (timeline seconds).
    static double notesEnd(const AudioEventDesc& d) {
        const TempoMap map = d.noteMap();
        double end = 0.0;
        for (const AudioTrack& t : d.tracks) {
            if (!t.isInstrument()) continue;
            for (const AudioClip& c : t.clips) {
                const AudioPattern* p = c.pattern.empty() ? nullptr : d.findPattern(c.pattern);
                if (!p) continue;
                end = std::max(end, c.length > 0.0f ? static_cast<double>(c.end()) : map.timeOfBeat(map.beatAt(c.start) + p->length));
            }
        }
        return end;
    }

    // A note for a strip's instrument (velocity 0: its end; key 255: the end of all). A track's own instrument waits for
    // the track's lanes, as its sounds do.
    void sendNote(Instance& inst, int strip, Frame frame, int key, int velocity) {
        if (static_cast<size_t>(strip) < inst.directDelays.size()) frame += inst.directDelays[static_cast<size_t>(strip)];
        inst.node->note(strip, frame, key, velocity);
    }
    void notesOff(Instance& inst, int track, Frame frame) {
        sendNote(inst, track, frame, 255, 0);
        const auto lanes = inst.desc->lanes();
        for (size_t l = 0; l < lanes.size(); ++l)
            if (lanes[l].first == track) sendNote(inst, static_cast<int>(inst.desc->tracks.size() + l), frame, 255, 0);
    }

    // Instrument tracks and lanes: the track's volume, volume automation, mute and layer gain, as clip voices get them (voiceLevels).
    void stripGains(Instance& inst) {
        if (!inst.node) return;
        const AudioEventDesc& d = *inst.desc;
        const std::vector<std::pair<int, int>> lanes = d.lanes();
        const size_t strips = d.tracks.size() + lanes.size();
        if (inst.sentTrackGain.size() != strips) inst.sentTrackGain.assign(strips, -1.0f);
        for (size_t s = 0; s < strips; ++s) {
            const size_t t = s < d.tracks.size() ? s : static_cast<size_t>(lanes[s - d.tracks.size()].first);
            const AudioTrack& track = d.tracks[t];
            if (s == t && !track.isInstrument()) continue;
            float db = track.volumeDb;
            for (const AutomationCurve& c : track.automation)
                if (c.target == AutomationTarget::Volume) db += c.curve.evaluate(paramValue(inst, c.parameter));
            float gain = track.mute ? 0.0f : dbToGain(db);
            if (t < inst.layerGain.size()) gain *= inst.layerGain[t];
            if (gain != inst.sentTrackGain[s]) {
                inst.node->setTrackGain(static_cast<int>(s), gain);
                inst.sentTrackGain[s] = gain;
            }
        }
    }

    // The notes of instrument tracks for the next lookahead: walks the timeline as the clock does, and sends each
    // note that starts in it with its frame and the frame of its end (clipped to its clip).
    void scheduleNotes(Instance& inst, Frame nowFrame) {
        const AudioEventDesc& d = *inst.desc;
        const Frame upTo = nowFrame + frames(kLookahead);
        if (inst.noteFrame == INT64_MIN || !inst.node) inst.noteFrame = nowFrame;
        if (upTo <= inst.noteFrame || !inst.node) {
            inst.noteFrame = std::max(inst.noteFrame, upTo);
            return;
        }
        const TempoMap map = d.noteMap();
        walkTimeline(inst, inst.noteFrame, upTo, [&](double a, double b, Frame f0) {
            for (size_t t = 0; t < d.tracks.size(); ++t) {
                const AudioTrack& track = d.tracks[t];
                if (!track.isInstrument() || track.mute) continue;
                for (size_t c = 0; c < track.clips.size(); ++c) {
                    const AudioClip& clip = track.clips[c];
                    const AudioPattern* pattern = clip.pattern.empty() ? nullptr : d.findPattern(clip.pattern);
                    if (!pattern || pattern->notes.empty()) continue;
                    const double clipEnd = clip.length > 0.0f ? clip.end() : clip.start + map.timeOfBeat(map.beatAt(clip.start) + pattern->length) - clip.start;
                    if (clip.start >= b || clipEnd <= a) continue;
                    const int strip = d.stripOf(static_cast<int>(t), static_cast<int>(c));
                    const double beat0 = map.beatAt(clip.start);
                    const double len = std::max(0.25f, pattern->length);
                    // the pattern's passes that reach into [a, b)
                    const int firstPass = std::max(0, static_cast<int>(std::floor((map.beatAt(std::max(a, static_cast<double>(clip.start))) - beat0) / len)) - 1);
                    for (int pass = firstPass;; ++pass) {
                        const double passBeat = beat0 + pass * len;
                        if (map.timeOfBeat(passBeat) >= std::min(b, clipEnd)) break;
                        for (const PatternNote& n : pattern->notes) {
                            if (n.start >= len) continue;
                            const double at = map.timeOfBeat(passBeat + n.start);
                            if (at < a - 1e-9 || at >= b - 1e-9 || at < clip.start - 1e-9 || at >= clipEnd - 1e-9) continue;
                            const double end = std::min(map.timeOfBeat(passBeat + n.start + n.length), clipEnd);
                            const Frame on = f0 + frames(at - a);
                            sendNote(inst, strip, on, n.key, n.velocity);
                            sendNote(inst, strip, on + std::max<Frame>(1, frames(end - at)), n.key, 0);
                        }
                    }
                }
            }
        });
        inst.noteFrame = upTo;
    }

    // The timeline the frames [from, to) play, in linear pieces: `piece(a, b, f0)` gets timeline [a, b) played from
    // frame f0 (loop passes and the last jump split it).
    template <class Piece>
    void walkTimeline(const Instance& inst, Frame from, Frame to, Piece&& piece) const {
        auto span = [&](Frame s0, Frame s1, Frame base, const LoopRange& loop, int released) {
            if (s1 <= s0 || s1 <= base) return;
            const Frame start = std::max(s0, base);
            const double tau0 = static_cast<double>(start - base) / rate, tau1 = static_cast<double>(s1 - base) / rate;
            const auto [k0, t0] = timelineAt(loop, tau0, released);
            const auto [k1, t1] = timelineAt(loop, tau1, released);
            if (k0 == k1) {
                piece(t0, t1, start);
                return;
            }
            piece(t0, loop.end, start);
            for (int k = k0 + 1; k <= k1 && k - k0 < 64; ++k) piece(loop.start, k == k1 ? t1 : loop.end, base + frames(linearTime(loop, loop.start, k)));
        };
        if (inst.previous.on && from < inst.previous.until) {
            span(from, std::min(to, inst.previous.until), inst.previous.baseFrame, inst.previous.loop, inst.previous.releasedPass);
            if (to > inst.previous.until) span(inst.previous.until, to, inst.baseFrame, inst.loop, inst.releasedPass);
        } else {
            span(from, to, inst.baseFrame, inst.loop, inst.releasedPass);
        }
    }

    // The music clock: beats, bar lines, markers and section changes the playhead passed since the last tick.
    void clockEvents(Instance& inst, Frame upTo) {
        if (inst.clockFrame == INT64_MIN) inst.clockFrame = std::min(upTo, inst.baseFrame);
        if (upTo <= inst.clockFrame) return;
        const AudioEventDesc& d = *inst.desc;
        const TempoMap map = d.tempoMap();
        auto emit = [&](MusicEvent::Kind kind, double timeline, Frame frame, const std::string& name) {
            const int k = static_cast<int>(kind);
            if (std::fabs(timeline - inst.clockLastTime[k]) < 2.0 / rate && std::llabs(frame - inst.clockLastFrame[k]) <= 2) return;
            inst.clockLastTime[k] = timeline;
            inst.clockLastFrame[k] = frame;
            MusicEvent e;
            e.instance = inst.id;
            e.owner = inst.owner;
            e.kind = kind;
            e.name = name;
            e.audioTime = static_cast<double>(frame) / rate;
            if (!map.empty()) {
                const double bar = map.barAt(timeline) + 1e-6;
                int beats = 4, note = 4;
                map.meterAt(timeline, beats, note);
                e.bar = static_cast<int>(std::floor(bar));
                e.beat = std::clamp(static_cast<int>(std::floor((bar - std::floor(bar)) * beats)), 0, beats - 1);
            }
            if (musicEvents.size() >= 4096) musicEvents.erase(musicEvents.begin());
            musicEvents.push_back(std::move(e));
        };
        // a linear piece of the timeline: [a, b) played from frame f0 on
        // (a piece's start can be a fraction of a frame past the point it stands for: a jump's landing is rounded to frames)
        const double eps = 1.5 / static_cast<double>(rate);
        auto piece = [&](double a, double b, Frame f0) {
            if (b <= a) return;
            auto frameOf = [&](double x) { return f0 + frames(std::max(0.0, x - a)); };
            for (const AudioSection& s : d.sections)
                if (s.start >= a - eps && s.start < b && s.name != inst.clockSection) {
                    inst.clockSection = s.name;
                    emit(MusicEvent::Kind::SectionChanged, s.start, frameOf(s.start), s.name);
                }
            if (a <= 1e-9 && inst.clockSection.empty())
                if (const AudioSection* s = d.sectionAt(static_cast<float>(a))) {
                    inst.clockSection = s->name;
                    emit(MusicEvent::Kind::SectionChanged, a, f0, s->name);
                }
            for (const AudioMarker& m : d.markers)
                if (m.time >= a - eps && m.time < b) emit(MusicEvent::Kind::Marker, m.time, frameOf(m.time), m.name);
            if (map.empty()) return;
            for (double beat = std::ceil(map.beatAt(std::max(0.0, a - eps)) - 1e-6);; beat += 1.0) {
                const double bt = map.timeOfBeat(beat);
                if (bt >= b - 1e-9) break;
                if (bt < a - eps) continue;
                const double bar = map.barAt(bt);
                if (std::fabs(bar - std::round(bar)) < 1e-6) emit(MusicEvent::Kind::Bar, bt, frameOf(bt), std::string());
                emit(MusicEvent::Kind::Beat, bt, frameOf(bt), std::string());
            }
        };
        walkTimeline(inst, inst.clockFrame, upTo, piece);
        inst.clockFrame = upTo;
    }

    bool tickInstance(Instance& inst, Frame nowFrame, float dt) {
        // pause: its own, its owner's, its bus's
        const bool wantPaused = inst.userPaused || pausedOwners.count(inst.owner) || busPaused(inst.desc->bus);
        if (wantPaused && !inst.paused) {
            unrealize(inst);
            inst.paused = true;
            inst.pausedAt = nowFrame;
        } else if (!wantPaused && inst.paused) {
            const Frame shift = nowFrame - inst.pausedAt;
            inst.paused = false;
            shiftInstance(inst, shift);
        }
        if (inst.paused) return true;
        if (inst.node) inst.node->collect();
        if (inst.stopFrame && !inst.stopping && inst.stopFrame <= nowFrame + frames(kLookahead)) {  // stopAt(): its fade begins
            inst.stopping = true;
            inst.stopAt = inst.stopFrame + inst.stopFade + frames(0.02);
            if (inst.node) inst.node->fade(-1.0f, 0.0f, std::max<Frame>(1, inst.stopFade), inst.stopFrame);
            if (!inst.real) inst.stopAt = nowFrame;  // nothing of it is heard
        }
        if (inst.real) updateMods(inst, nowFrame, dt);
        const bool ringing = inst.node && inst.node->ringing();  // a tail of its effects, a room's reverb
        if (inst.node)
            if (const std::string fault = inst.node->takeFault(); !fault.empty() && warnedFaulty.insert(fault).second)
                logError("audio: the effect {} put out NaN or infinity: it is taken out of the chain (the sound goes past it)", fault);
        if (!inst.children.empty()) followChildren(inst, nowFrame);
        if (inst.stopping) return (inst.real && (nowFrame < inst.stopAt || ringing)) || !inst.children.empty();
        for (auto& [name, p] : inst.params) p.step(dt);
        if (inst.music || inst.metronome || !inst.desc->transitions.empty()) tickMusic(inst, nowFrame, dt);
        inst.pending = schedule(inst, nowFrame);
        if (inst.real) stripGains(inst);  // (before the notes: the node takes the first gain at once)
        if (inst.real && !inst.desc->patterns.empty()) {
            scheduleNotes(inst, instanceNow(inst, nowFrame));
            // an event of notes plays on while its timeline has notes to come (or loops)
            if (!inst.pending) inst.pending = inst.loop.on ? inst.releasedPass == INT_MAX : timelineAtFrame(inst, instanceNow(inst, nowFrame)).second < notesEnd(*inst.desc);
        }
        for (auto& v : inst.voices) {
            bool over = false;
            if (v->slot >= 0) {
                if (nowFrame >= v->startFrame && inst.node->ended(v->slot)) over = true;
                else applyVoice(inst, *v);
            } else if (v->sound) {
                if (v->pendingStop && nowFrame >= v->fadeInEnd) {
                    ma_sound_set_stop_time_with_fade_in_pcm_frames(v->sound.get(), clampFrame(v->pendingStop), clampFrame(v->pendingFadeFrames));
                    v->pendingStop = 0;
                }
                if (!ma_sound_is_playing(v->sound.get()) && nowFrame >= v->startFrame) over = true;
                else applyVoice(inst, *v);
            } else if (inst.real) {
                over = realizeVoice(inst, *v, nowFrame) == Realized::Over;  // waiting for its file, or for room
            } else {
                over = virtualVoiceOver(inst, *v, nowFrame);
            }
            if (over) {
                unrealizeVoice(inst, *v);
                v->instrument = -1;
            }
        }
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return v->instrument < 0; });
        applyInstance(inst);
        return !inst.voices.empty() || inst.pending || ringing || !inst.children.empty();
    }

    // ------------------------------------------------------------------ nested events
    // The gain of a parent's track for what it nests: its volume, automation and layer (0 when muted).
    float trackGain(const Instance& inst, int t) const {
        const AudioTrack& track = inst.desc->tracks[static_cast<size_t>(t)];
        if (track.mute) return 0.0f;
        float db = track.volumeDb;
        for (const AutomationCurve& c : track.automation)
            if (c.target == AutomationTarget::Volume) db += c.curve.evaluate(paramValue(inst, c.parameter));
        float gain = dbToGain(db);
        if (static_cast<size_t>(t) < inst.layerGain.size()) gain *= inst.layerGain[static_cast<size_t>(t)];
        return gain;
    }

    // Children of an instance follow it: its position, its parameters of the same names, its volume and pitch, and
    // its stop. Gone ones are forgotten.
    void followChildren(Instance& inst, Frame nowFrame) {
        std::erase_if(inst.children, [&](const Instance::Child& c) { return !instances.count(c.id); });
        for (const Instance::Child& c : inst.children) {
            Instance& child = *instances[c.id];
            if (inst.positioned && child.positioned) {
                child.position = inst.position;
                child.forward = inst.forward;
            }
            for (auto& [name, p] : child.params)
                if (auto it = inst.params.find(name); it != inst.params.end()) p.target = p.constrain(it->second.current);
            child.userGain = (inst.silent() ? 0.0f : inst.baseGain * inst.userGain) * trackGain(inst, c.track) * c.gain;
            child.userPitch = std::max(0.01f, inst.basePitch * inst.userPitch * c.pitch);
            if (inst.released && !child.released) self->release(c.id);
            if (inst.stopping && !inst.childrenStopped && !child.stopping && !child.stopFrame) {  // with its parent's fade
                child.stopFrame = std::max(nowFrame + 1, inst.stopFrame ? inst.stopFrame : nowFrame);
                child.stopFade = inst.stopFrame ? inst.stopFade : frames(inst.desc->fadeOut);
            }
        }
        if (inst.stopping) inst.childrenStopped = true;
    }

    // Starts the nested events the playhead reached (each a clip of a track of its parent).
    void startNested() {
        while (!nestedStarts.empty()) {
            std::vector<NestedStart> starts;
            starts.swap(nestedStarts);
            for (const NestedStart& s : starts) startNested(s);
        }
    }

    void startNested(const NestedStart& s) {
        const auto pit = instances.find(s.parent);
        if (pit == instances.end() || pit->second->stopping) return;
        Instance& parent = *pit->second;
        const AudioClip& clip = parent.desc->tracks[static_cast<size_t>(s.track)].clips[static_cast<size_t>(s.clip)];
        // a loop of events nesting each other plays nothing more (any other depth is fine)
        bool cycle = clip.event == parent.event;
        for (InstanceId up = parent.parent; up && !cycle;) {
            const auto it = instances.find(up);
            if (it == instances.end()) break;
            cycle = it->second->event == clip.event;
            up = it->second->parent;
        }
        if (cycle) {
            if (warnedMissing.insert(clip.event).second)
                logWarn("audio: event {} nests itself: the nested event does not play", AssetDatabase::idToString(clip.event));
            return;
        }
        std::shared_ptr<const AudioEventDesc> desc = event(clip.event);
        if (!desc) {
            if (warnedMissing.insert(clip.event).second)
                logWarn("audio: event {} nests event {}, which is missing", AssetDatabase::idToString(parent.event), AssetDatabase::idToString(clip.event));
            return;
        }
        if (desc->bus.empty() && !parent.desc->bus.empty()) {  // into the parent's bus unless it has its own
            auto copy = std::make_shared<AudioEventDesc>(*desc);
            copy->bus = parent.desc->bus;
            desc = std::move(copy);
        }
        Instance::Child child;
        child.track = s.track;
        child.gain = dbToGain(clip.volumeDb - random01() * clip.volumeRandomDb);
        child.pitch = semitonesToPitch(clip.pitchSemitones + (random01() * 2.0f - 1.0f) * clip.pitchRandomSemitones);
        const Frame now = engineTime();
        PlayParams p;
        p.owner = parent.owner;
        p.positioned = parent.positioned;
        p.position = parent.position;
        p.forward = parent.forward;
        p.volume = (parent.silent() ? 0.0f : parent.baseGain * parent.userGain) * trackGain(parent, s.track) * child.gain;
        p.pitch = parent.basePitch * parent.userPitch * child.pitch;
        p.startTime = clip.offset + static_cast<float>(std::max<Frame>(0, now - s.frame)) / static_cast<float>(rate);
        if (s.frame > now) p.atFrame = s.frame;
        if (clip.fadeIn > 0.0f) p.fadeIn = clip.fadeIn;
        for (const auto& [name, value] : parent.params) p.parameters.emplace_back(name, value.current);
        playsNested = true;
        const InstanceId id = self->play(clip.event, std::move(desc), p);
        playsNested = false;
        const auto cit = instances.find(id);
        if (!id || cit == instances.end()) return;
        Instance& c = *cit->second;
        c.parent = parent.id;
        c.depth = parent.depth + 1;
        child.id = id;
        // the clip's length ends it (with the clip's fade-out)
        if (clip.length > 0.0f) {
            const Frame fade = frames(std::min(clip.fadeOut, clip.length));
            c.stopFrame = std::max(now + 1, s.frame + frames(clip.length) - fade);
            c.stopFade = fade;
        }
        parent.children.push_back(child);  // (instances are held by pointer: adding one moved nothing)
    }

    // Voices an instance takes of the budget: its clips playing (at least one), none for an event that only nests
    // others now (they count for themselves).
    static int voiceCost(const Instance& inst) {
        if (inst.voices.empty() && !inst.children.empty()) return 0;
        return std::max(1, static_cast<int>(inst.voices.size()));
    }

    // Who is mixed: the most audible instances within the voice budget; of the 3D ones, the most audible go
    // through the spatializer.
    void selectVoices(Frame nowFrame) {
        struct Rank {
            Instance* inst;
            float key;
            int cost;
        };
        std::vector<Rank> ranks;
        ranks.reserve(instances.size());
        const float limit = threshold();
        for (auto& [id, inst] : instances) {
            rate_(*inst);
            if (inst->paused) continue;
            if (inst->stopping) {  // fading out: it keeps what it has
                if (inst->real) ranks.push_back({inst.get(), 1e30f, voiceCost(*inst)});
                continue;
            }
            if (inst->audibility < limit) {
                if (inst->real) unrealize(*inst);
                continue;
            }
            ranks.push_back({inst.get(), inst->key * (inst->real ? kRealBonus : 1.0f), voiceCost(*inst)});
        }
        std::sort(ranks.begin(), ranks.end(), [](const Rank& a, const Rank& b) { return a.key != b.key ? a.key > b.key : a.inst->id < b.inst->id; });
        int used = 0;
        size_t firstOut = ranks.size();
        for (size_t i = 0; i < ranks.size(); ++i) {
            if (used + ranks[i].cost > settings.maxVoices) {
                firstOut = i;
                break;
            }
            used += ranks[i].cost;
        }
        for (size_t i = firstOut; i < ranks.size(); ++i)
            if (ranks[i].inst->real) unrealize(*ranks[i].inst);
        // the spatializer's voices: the most audible 3D events that ask for them
        int spatial = 0;
        for (size_t i = 0; i < firstOut; ++i) {
            Instance& inst = *ranks[i].inst;
            const bool wants = startedSpatializer && forSpatializer(inst) && spatial < settings.maxSpatialVoices;
            if (wants) ++spatial;
            if (inst.real && inst.positioned && inst.wantSpatial != wants && !inst.stopping) {
                inst.wantSpatial = wants;
                unrealize(inst);  // another kind of voice: made again below
            }
            inst.wantSpatial = wants;
        }
        for (size_t i = 0; i < firstOut; ++i)
            if (!ranks[i].inst->real) realize(*ranks[i].inst, nowFrame);
    }

    // Frames to mix into nothing now, so that the engine's time passes when nobody hears it.
    uint64_t silentFramesDue(double t) {
        const uint64_t due = static_cast<uint64_t>(std::max(0.0, t - pumpFrom) * rate);
        const uint64_t todo = due > pumped ? due - pumped : 0;
        if (todo <= rate) return todo;
        pumpFrom = t;  // a long stall: do not mix a second at once
        pumped = 0;
        return settings.frameSize;
    }

    // Without threads sounds are decoded here, a few milliseconds at a time (however often a frame it is called).
    void decodeSome() {
        if (kThreads || now() - lastDecode < 0.002) return;
        cache.work(0.004);
        lastDecode = now();
    }

#ifdef __EMSCRIPTEN__
    // Mixes what the page's output wants, in blocks with a tick before each (so timelines run as on the desktop, where
    // the control thread ticks). `frame`: from the game's frame, which ticks even if there is nothing to mix.
    void feedWeb(bool frame) {
        if (!running) return;
        decodeSome();
        const double t = now();
        uint64_t todo = 0;
        const WebOutput::State state = enginePaused ? WebOutput::State::Stopped : web.state();
        if (state == WebOutput::State::Playing) todo = web.wanted(t);
        else if (state == WebOutput::State::Locked) todo = silentFramesDue(t);
        if (state != WebOutput::State::Locked) {
            pumpFrom = t;
            pumped = 0;
        }
        const uint32_t block = settings.frameSize;
        if (frame || todo >= block) tick();
        scratch.resize(static_cast<size_t>(block) * 2);
        for (bool first = true; todo >= block; todo -= block, first = false) {
            if (!first) tick();
            mixBlock(&engine, scratch.data(), block, rate);
            if (state == WebOutput::State::Playing) web.write(scratch.data(), block);
            else pumped += block;
        }
    }

    void webTimer() {
        const std::unique_lock lock(mutex, std::try_to_lock);  // (busy: the next call is 10 ms away; WebOutput::close() waits for this one)
        if (lock.owns_lock()) feedWeb(false);
    }
#endif

    void tick() {
        if (!running) return;
        if (threaded && !noDevice && !enginePaused) {
            if (silent) {  // no device: mix into nothing in real time, and look for a device now and then
                const double t = now();
                uint64_t todo = silentFramesDue(t);
                scratch.resize(static_cast<size_t>(settings.frameSize) * 2);
                while (todo >= settings.frameSize) {
                    readEngine(&engine, scratch.data(), settings.frameSize, nullptr);
                    todo -= settings.frameSize;
                    pumped += settings.frameSize;
                }
                if (t - lastDeviceTry > 3.0) {
                    lastDeviceTry = t;
                    ma_engine probe{};
                    ma_engine_config pc = ma_engine_config_init();
                    pc.noAutoStart = MA_TRUE;
                    if (ma_engine_init(&pc, &probe) == MA_SUCCESS) {  // a device is there again
                        ma_engine_uninit(&probe);
                        if (!reopenOutput()) return;
                    }
                }
            } else if (g_deviceStopped.exchange(false)) {
                logWarn("audio: the output device '{}' stopped: opening another one", device);
                options.device.clear();
                if (!reopenOutput()) return;
            }
        }
        const double t = clock();
        const float dt = static_cast<float>(std::clamp(t - lastTick, 0.0, 0.25));
        lastTick = t;
        ++tickCount;
        decodeSome();
        cache.ready();
        for (auto& [name, g] : globals) g.step(dt);
        // snapshots fade in / out
        bool mixerChanged = false;
        const MixerDesc& m = activeMixer();
        for (auto it = snapshots.begin(); it != snapshots.end();) {
            ActiveSnapshot& s = it->second;
            const SnapshotDesc* desc = m.findSnapshot(it->first);
            if (s.current != s.target) {
                const float fade = desc ? (s.target > s.current ? desc->fadeIn : desc->fadeOut) : 0.0f;
                const float step = fade > 0.0f ? dt / fade : 1.0f;
                s.current = s.target > s.current ? std::min(s.target, s.current + step) : std::max(s.target, s.current - step);
                mixerChanged = true;
            }
            if (s.current <= 0.0f && s.target <= 0.0f) it = snapshots.erase(it);
            else ++it;
        }
        if (mixerChanged) {
            applyMixer();
            // snapshots that move effect parameters: the chains get their blended values
            const MixerDesc& md = activeMixer();
            bool params = false;
            for (const auto& [name, active] : snapshots)
                if (const SnapshotDesc* s = md.findSnapshot(name))
                    for (const SnapshotBus& sb : s->buses) params = params || !sb.params.empty();
            if (params || snapshotParams) applyDesign();
            snapshotParams = params;
        }
        // instances: the timeline, finished ones go
        const Frame nowFrame = engineTime();
        std::vector<InstanceId> done;
        for (auto& [id, inst] : instances)
            if (!tickInstance(*inst, nowFrame, dt)) done.push_back(id);
        for (InstanceId id : done) {
            auto it = instances.find(id);
            destroy(*it->second);
            instances.erase(it);
        }
        startNested();
        findEchoes();
        selectVoices(nowFrame);
        for (auto& b : buses)
            if (b->strip)
                if (const std::string fault = b->strip->takeFault(); !fault.empty() && warnedFaulty.insert(b->name + fault).second)
                    logError("audio: the effect {} of bus {} put out NaN or infinity: it is taken out of the chain", fault, b->name);
        if (tickCount % 64 == 0) cache.trim();
    }

    // What follows the game's frames: positions for the spatializer's voices, its geometry and listener.
    void spatial() {
        for (auto& [id, inst] : instances)
            if (inst->real && inst->positioned && !inst->stopping) pushParams(*inst, true);
        if (Spatializer* sp = startedSpatializer) {
            const Owner heard = leadWorld();
            const auto g = geometry.find(heard);
            const uint64_t hash = g != geometry.end() ? g->second.hash : 0;
            if (heard != appliedGeometryOwner || hash != appliedGeometryHash) {
                static const std::vector<AcousticBox> noBoxes;
                static const std::vector<AcousticMesh> noMeshes;
                sp->setGeometry(g != geometry.end() ? g->second.boxes : noBoxes, g != geometry.end() ? g->second.meshes : noMeshes);
                appliedGeometryOwner = heard;
                appliedGeometryHash = hash;
            }
            const auto pr = probes.find(heard);
            std::vector<const void*> ids;
            if (pr != probes.end())
                for (const auto& data : pr->second) ids.push_back(data.get());
            if (heard != appliedProbesOwner || ids != appliedProbes) {
                static const std::vector<std::shared_ptr<const std::vector<uint8_t>>> none;
                sp->setProbes(pr != probes.end() ? pr->second : none);
                appliedProbesOwner = heard;
                appliedProbes = std::move(ids);
            }
            const Listener listener = listenerOf(heard);
            sp->update(AcousticListener{listener.position, listener.forward, listener.up});
        }
    }

    void startControl() {
        if (!threaded || control.joinable()) return;
        controlQuit.store(false);
        controlPauseMs = 0.0f;
        control = std::thread([this] {
            using clock = std::chrono::steady_clock;
            auto last = clock::now();
            while (!controlQuit.load()) {
                if (mutex.try_lock()) {
                    const auto now = clock::now();
                    controlPauseMs = std::max(controlPauseMs, std::chrono::duration<float, std::milli>(now - last).count());
                    last = now;
                    tick();
                    mutex.unlock();
                }
                std::this_thread::sleep_for(std::chrono::duration<double>(kTick));
            }
        });
    }

    // Joins the control thread. Safe while holding the lock: the thread only tries it.
    void stopControl() {
        if (!control.joinable()) return;
        controlQuit.store(true);
        if (control.get_id() != std::this_thread::get_id()) control.join();
        else control.detach();
    }

    void unpinEvent(AssetId eventId) {
        const auto it = preloaded.find(eventId);
        if (it == preloaded.end()) return;
        for (AssetId sound : it->second) cache.unpin(sound);
        preloaded.erase(it);
    }

    // An event and the events it nests, and those they nest (each once).
    std::vector<AssetId> eventTree(AssetId root) {
        std::vector<AssetId> out{root};
        for (size_t i = 0; i < out.size() && out.size() < 256; ++i)
            if (const auto d = event(out[i]))
                for (AssetId nested : d->nestedEvents())
                    if (std::find(out.begin(), out.end(), nested) == out.end()) out.push_back(nested);
        return out;
    }

    void preloadEvent(AssetId eventId, const AudioEventDesc& d) {
        if (d.stream || preloaded.count(eventId)) return;
        std::unordered_map<AssetId, fs::path> files;
        resolveFiles(eventId, d, files);
        std::vector<AssetId>& pinned = preloaded[eventId];
        for (const auto& [sound, file] : files) {
            cache.pin(sound);
            cache.request(sound, file);
            pinned.push_back(sound);
        }
    }
};

namespace {
void onPluginRemoved(const char* id) { AudioEngine::instance().pluginRemoved(id); }
}  // namespace

// A sound an effect's state names (a convolution reverb's impulse response), decoded at `sampleRate` through the
// active asset database. Control thread (EffectChain builds chains there).
std::shared_ptr<SoundData> loadPluginSound(AssetId id, uint32_t sampleRate) {
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets && id ? assets->find(id) : nullptr;
    if (!info || info->type != AssetType::Audio) return nullptr;
    return decodeSoundFile(info->path, sampleRate);
}

void AudioEngine::pluginRemoved(const char* id) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running) return;
    (void)id;
    // the chains are made again (the plugin is missing then: its elements pass the sound through); playing
    // instances become real again at the next tick, where they would be
    for (auto& [iid, inst] : m.instances) m.unrealize(*inst);
    m.destroyBuses();
    m.buildMixer();
}

AudioEngine& AudioEngine::instance() {
    // Never destroyed: a device thread must not be joined while the process unloads libraries.
    static AudioEngine* engine = new AudioEngine();
    return *engine;
}

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) { impl_->self = this; }
AudioEngine::~AudioEngine() {
    if (impl_) shutdown();
}

std::unique_ptr<AudioEngine> AudioEngine::createOffline() {
    std::unique_ptr<AudioEngine> engine(new AudioEngine());
    engine->impl_->offline = true;
    engine->impl_->muted = false;
    return engine;
}

bool AudioEngine::running() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->running;
}

bool AudioEngine::start(const StartOptions& options, std::string* error) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    shutdown();
    m.options = options;
    if (options.seed) m.rng.seed(options.seed);
    m.audioDir = options.audioDir;
    if (m.audioDir.empty())
        if (AssetDatabase* assets = activeAssets()) m.audioDir = assets->audioDir();
    m.settings = AudioProjectSettings{};
    nlohmann::json j;
    if (!m.audioDir.empty() && vfs::isFile(m.audioDir / "audio.project.json")) {
        std::string readError;
        if (readJsonFile(m.audioDir / "audio.project.json", j, &readError)) m.settings = AudioProjectSettings::fromJson(j);
        else logWarn("audio: {}", readError);
    }
    m.noDevice = options.noDevice || m.offline;
    // in a browser feedWeb() ticks, or update() for an engine without a device and without threads
#ifdef __EMSCRIPTEN__
    m.threaded = kThreads && m.noDevice && options.controlThread;
#else
    m.threaded = kThreads && (!m.noDevice || options.controlThread);
#endif
    m.enginePaused = false;
    std::string why;
    if (!m.openOutput(&why)) {
        if (error) *error = why;
        logWarn("audio: {}: the game stays silent", why);
        return false;
    }
    m.running = true;
    m.realVoices = 0;
    m.lastTick = m.clock();
    const bool async = options.loading == Loading::Async || (options.loading == Loading::Auto && !options.noDevice);
    m.cache.start(m.rate, static_cast<size_t>(m.settings.cacheMb) * 1024u * 1024u, async);
    m.startSpatializer();  // before the mixer: its shared reverb is part of the graph
    m.loadMixer();
    m.loadGlobals();
    logInfo("audio: {} Hz, blocks of {} samples, device '{}'", m.rate, m.settings.frameSize, m.silent ? "none" : m.device);
    // events that ask for it are decoded now, in the background
    if (AssetDatabase* assets = activeAssets())
        for (const AssetInfo* info : assets->all()) {
            if (info->type != AssetType::AudioEvent) continue;
            const auto desc = m.event(info->id);
            if (desc && desc->load == LoadPolicy::Preload) m.preloadEvent(info->id, *desc);
        }
    m.startControl();
    if (!m.offline) setPluginRemovedHook(&onPluginRemoved);
    return true;
}

void AudioEngine::setMuted(bool muted) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (m.muted == muted) return;
    m.muted = muted;
    if (m.running) ma_engine_set_volume(&m.engine, muted ? 0.0f : 1.0f);
}

bool AudioEngine::muted() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->muted;
}

void AudioEngine::shutdown() {
    Impl& m = *impl_;
    m.stopControl();
    std::lock_guard lock(m.mutex);
    if (!m.running) return;
    m.destroyAll();
    m.destroyBuses();
    m.stopSpatializer();
    m.closeOutput();
    if (m.haveContext) {
        ma_context_uninit(&m.context);
        m.haveContext = false;
    }
    m.cache.stop();
    m.running = false;
    m.silent = false;
    m.playlists.clear();
    m.lastPlayed.clear();
    m.warnedMissing.clear();
    m.snapshots.clear();
    m.preloaded.clear();
    m.soundStamps.clear();
    m.pausedOwners.clear();
    for (auto& [name, user] : m.busUsers) user.paused = false;
}

void AudioEngine::spatializerChanged() {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running) return;
    m.destroyAll();  // their voices belong to the old spatializer
    m.destroyBuses();  // and so does the shared reverb in the graph
    m.stopSpatializer();
    m.startSpatializer();
    m.buildMixer();
}

namespace {
// An engine that cannot start at all is not retried every frame.
bool ensureRunning(AudioEngine& engine) {
    if (engine.running()) return true;
    static double lastTry = -1e9;
    if (now() - lastTry < 5.0) return false;
    lastTry = now();
    return engine.start();
}
}  // namespace

std::vector<std::string> AudioEngine::devices() const {
    std::vector<std::string> out;
    if constexpr (!kThreads) return out;  // a page plays on the browser's default device
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return out;
    ma_device_info* infos = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&context, &infos, &count, nullptr, nullptr) == MA_SUCCESS)
        for (ma_uint32 i = 0; i < count; ++i) out.emplace_back(infos[i].name);
    ma_context_uninit(&context);
    return out;
}

bool AudioEngine::setDevice(std::string_view name) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    m.options.device = std::string(name);
    m.settings.device = std::string(name);
    if (!m.running || m.noDevice || !kThreads) return m.running;  // (a page plays on the browser's default device)
    return m.reopenOutput() && !m.silent;
}

void AudioEngine::preload(AssetId eventId) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!ensureRunning(*this)) return;
    for (AssetId id : m.eventTree(eventId))  // with the events it nests
        if (const auto desc = m.event(id)) m.preloadEvent(id, *desc);
}

bool AudioEngine::loadBank(std::string_view name) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!ensureRunning(*this)) return false;
    const SoundBank* bank = m.soundBanks().find(name);
    if (!bank) return false;
    if (m.bankRefs[std::string(name)]++ > 0) return true;
    for (AssetId id : bank->events) {
        if (m.bankEvents[id]++ > 0) continue;
        if (const auto desc = m.event(id)) m.preloadEvent(id, *desc);
    }
    logInfo("audio: sound bank {} loaded ({} events, {} sounds)", name, bank->events.size(), bank->sounds.size());
    return true;
}

void AudioEngine::unloadBank(std::string_view name) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    const auto ref = m.bankRefs.find(name);
    if (ref == m.bankRefs.end() || --ref->second > 0) return;
    m.bankRefs.erase(ref);
    if (const SoundBank* bank = m.banks ? m.banks->find(name) : nullptr) {
        for (AssetId id : bank->events)
            if (auto e = m.bankEvents.find(id); e != m.bankEvents.end() && --e->second <= 0) {
                m.bankEvents.erase(e);
                m.unpinEvent(id);
            }
    }
    m.cache.trim();
}

bool AudioEngine::bankLoaded(std::string_view name) {
    Impl& m = *impl_;
    std::vector<AssetId> events;
    {
        std::lock_guard lock(m.mutex);
        const SoundBank* bank = m.bankRefs.count(name) && m.banks ? m.banks->find(name) : nullptr;
        if (!bank) return false;
        events = bank->events;
    }
    for (AssetId id : events)
        if (!loaded(id)) return false;
    return true;
}

std::vector<std::string> AudioEngine::loadedBanks() const {
    std::lock_guard lock(impl_->mutex);
    std::vector<std::string> out;
    for (const auto& [name, count] : impl_->bankRefs) out.push_back(name);
    return out;
}

void AudioEngine::unload(AssetId eventId) {
    std::lock_guard lock(impl_->mutex);
    for (AssetId id : impl_->eventTree(eventId)) impl_->unpinEvent(id);
    impl_->cache.trim();
}

bool AudioEngine::loaded(AssetId eventId) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running || !m.event(eventId)) return false;
    m.cache.ready();
    for (AssetId id : m.eventTree(eventId)) {  // with the events it nests
        const auto desc = m.event(id);
        if (!desc || desc->stream) continue;
        for (AssetId sound : desc->allSounds())
            if (!m.cache.loaded(sound) && !m.cache.failed(sound)) return false;
    }
    return true;
}

InstanceId AudioEngine::play(AssetId eventId, const PlayParams& params) {
    std::lock_guard lock(impl_->mutex);
    if (!ensureRunning(*this)) return 0;
    std::shared_ptr<const AudioEventDesc> desc = impl_->event(eventId);
    if (!desc) {
        logWarn("audio: no audio event {} (it must be an .audioevent under Audio/)", AssetDatabase::idToString(eventId));
        return 0;
    }
    return play(eventId, std::move(desc), params);
}

InstanceId AudioEngine::playSound(AssetId sound, const PlayParams& params) {
    auto desc = std::make_shared<AudioEventDesc>();
    desc->simpleInstrument().sounds = {{sound, 1.0f}};
    desc->spatial = false;
    PlayParams p = params;
    p.positioned = false;
    return play(sound, std::move(desc), p);
}

InstanceId AudioEngine::play(AssetId eventId, std::shared_ptr<const AudioEventDesc> desc, const PlayParams& params) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!desc || !ensureRunning(*this)) return 0;
    const AudioEventDesc& d = *desc;
    if (d.allSounds().empty() && d.nestedEvents().empty() && std::none_of(d.tracks.begin(), d.tracks.end(), [](const AudioTrack& t) { return t.isInstrument(); }))
        return 0;
    const double t = m.clock();
    // cooldown and instance limits
    if (d.cooldown > 0.0f) {
        auto [last, first] = m.lastPlayed.try_emplace({eventId, params.owner}, t);
        if (!first && t - last->second < d.cooldown) return 0;
        last->second = t;
    }
    if (d.maxInstances > 0) {
        std::vector<Instance*> same;
        for (auto& [id, inst] : m.instances)
            if (inst->event == eventId && inst->owner == params.owner && !inst->stopping) same.push_back(inst.get());
        if (static_cast<int>(same.size()) >= d.maxInstances) {
            if (d.stealing == Stealing::None) return 0;
            Instance* oldest = *std::min_element(same.begin(), same.end(), [](Instance* a, Instance* b) { return a->startedAt < b->startedAt; });
            stop(oldest->id);
        }
    }

    auto inst = std::make_unique<Instance>();
    inst->event = eventId;
    inst->owner = params.owner;
    inst->desc = desc;
    inst->positioned = params.positioned && d.spatial;
    inst->position = params.position;
    inst->forward = params.forward;
    inst->userGain = std::max(0.0f, params.volume);
    inst->userPitch = std::max(0.01f, params.pitch);
    inst->baseGain = dbToGain(d.volumeDb - m.random01() * d.volumeRandomDb);
    inst->basePitch = semitonesToPitch(d.pitchSemitones + (m.random01() * 2.0f - 1.0f) * d.pitchRandomSemitones);
    inst->startedAt = t;
    inst->muted = m.outOfFocus(params.owner);
    inst->nested = std::exchange(m.playsNested, false);
    // on a screen several people share: the copy another world plays already is the one heard (the next tick compares them)
    if (m.sharesScreen() && m.mayEcho(*inst))
        inst->echo = std::any_of(m.instances.begin(), m.instances.end(),
                                 [&](const auto& other) { return !other.second->echo && m.mayEcho(*other.second) && m.sameSound(*other.second, *inst); });
    inst->userPaused = params.paused;
    m.rate_(*inst);
    const bool wantPaused = inst->userPaused || m.pausedOwners.count(inst->owner) || m.busPaused(d.bus);
    const bool loops = d.loops();
    // a one-shot nobody would hear does not start: out of range, or less audible than everything that plays
    // when the voice budget is full
    if (!loops && !wantPaused && !inst->silent()) {
        if (inst->audibility < m.threshold()) return 0;
        if (m.realVoices >= m.settings.maxVoices && !m.makeRoom(nullptr, inst->key)) return 0;
    }
    inst->id = m.nextId++;
    for (const AudioTrack& track : d.tracks) inst->triggeredPass.emplace_back(track.clips.size(), -1);
    for (const AudioParameterDesc& p : d.parameters) {
        Param& v = inst->params[p.name];
        v.set(p);
        v.current = v.target = p.defaultValue;
    }
    for (const auto& [name, value] : params.parameters)
        if (auto it = inst->params.find(name); it != inst->params.end()) it->second.current = it->second.target = it->second.constrain(value);
    if (!m.findBus(d.bus)) logWarn("audio: bus '{}' is not in Mixer.json: the event plays on Master", d.bus);
    m.resolveFiles(eventId, d, inst->files);
    // decoded in the background from now, unless nobody hears it yet (a loop out of range decodes nothing)
    if (!d.stream && !wantPaused && inst->audibility >= m.threshold())
        for (const auto& [sound, file] : inst->files) m.cache.request(sound, file);

    const Frame nowFrame = m.engineTime();
    const double startTime = std::max(0.0f, params.startTime);
    double tau = startTime;
    inst->loop = Impl::loopFor(d, startTime);
    inst->music = d.tempo > 0.0f || !d.markers.empty() || !d.sections.empty();
    if (inst->loop.on && startTime >= inst->loop.end) {  // inside the loop: its second pass
        const double r = inst->loop.end - inst->loop.start;
        tau = Impl::linearTime(inst->loop, inst->loop.start + std::fmod(startTime - inst->loop.start, r), 1);
    }
    inst->baseFrame = nowFrame - m.frames(tau);
    if (params.atFrame > nowFrame) inst->baseFrame = params.atFrame - m.frames(tau);  // later: a stinger on a bar line
    else if (params.startDelay > 0.0f) inst->baseFrame = nowFrame + m.frames(params.startDelay) - m.frames(tau);
    inst->fadeIn = params.fadeIn;
    if (tau > 0.0) inst->faded = true;  // no event fade-in in the middle of it
    if (wantPaused) {
        inst->paused = true;
        inst->pausedAt = nowFrame;
    } else {
        // real at once when it is heard and there is room; else the next tick decides
        inst->wantSpatial = m.startedSpatializer && m.forSpatializer(*inst);
        if (inst->wantSpatial) {
            int spatial = 0;
            for (auto& [id, other] : m.instances) spatial += other->real && other->spatialized ? 1 : 0;
            inst->wantSpatial = spatial < m.settings.maxSpatialVoices;
        }
        inst->pending = m.schedule(*inst, nowFrame);  // what starts at 0 s starts now
        if (inst->audibility >= m.threshold() && (m.realVoices < m.settings.maxVoices || m.makeRoom(inst.get(), inst->key))) m.realize(*inst, nowFrame);
    }
    const InstanceId id = inst->id;
    m.instances.emplace(id, std::move(inst));
    m.startNested();  // nested events at its start
    return id;
}

void AudioEngine::stop(InstanceId id, bool immediate) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end()) return;
    Instance& inst = *it->second;
    const float fade = inst.desc ? inst.desc->fadeOut : 0.0f;
    if (immediate || fade <= 0.0f || !inst.real || inst.paused) {  // nothing of it is heard: no fade to wait for
        std::vector<InstanceId> children;
        for (const Instance::Child& c : inst.children) children.push_back(c.id);
        m.destroy(inst);
        m.instances.erase(it);
        for (InstanceId child : children) stop(child, immediate);  // nested events go with it
        return;
    }
    if (!inst.stopping) {
        inst.stopping = true;
        inst.stopAt = m.engineTime() + m.frames(fade + 0.02);
        const ma_uint64 ms = static_cast<ma_uint64>(fade * 1000.0f);
        inst.node->fade(-1.0f, 0.0f, static_cast<Frame>(ms * m.rate / 1000));
    }
}

void AudioEngine::stopAt(InstanceId id, float fade, int64_t atFrame) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || it->second->stopping) return;
    Instance& inst = *it->second;
    const Frame now = m.engineTime();
    inst.stopFrame = std::max<Frame>(atFrame, now + 1);
    inst.stopFade = m.frames(std::max(0.0f, fade));
    if (!inst.real || inst.paused) {  // nothing of it is heard: it goes when its time comes
        if (inst.stopFrame <= now + m.frames(0.02)) {
            m.destroy(inst);
            m.instances.erase(it);
        }
    }
}

int64_t AudioEngine::quantizedFrame(InstanceId id, Quantize quantize, float lead) const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return -1;
    const Instance& inst = *it->second;
    return m.quantizedFrame(inst, quantize, m.instanceNow(inst, m.engineTime()) + m.frames(std::max(0.0f, lead)));
}

void AudioEngine::stopOwner(Owner owner, bool immediate) {
    std::lock_guard lock(impl_->mutex);
    std::vector<InstanceId> ids;
    for (auto& [id, inst] : impl_->instances)
        if (inst->owner == owner) ids.push_back(id);
    for (InstanceId id : ids) stop(id, immediate);
    if (immediate) impl_->listeners.erase(owner);
}

void AudioEngine::stopAll(bool immediate) {
    std::lock_guard lock(impl_->mutex);
    std::vector<InstanceId> ids;
    for (auto& [id, inst] : impl_->instances) ids.push_back(id);
    for (InstanceId id : ids) stop(id, immediate);
}

bool AudioEngine::playing(InstanceId id) const {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    return it != impl_->instances.end() && !it->second->stopping;
}

void AudioEngine::setPosition(InstanceId id, const WorldPosition& position, Vec3 forward) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->position = position;
    it->second->forward = forward;
}

void AudioEngine::setVolume(InstanceId id, float volume) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->userGain = std::max(0.0f, volume);
    impl_->applyInstance(*it->second);
}

void AudioEngine::setPitch(InstanceId id, float pitch) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->userPitch = std::max(0.01f, pitch);
    impl_->applyInstance(*it->second);
}

void AudioEngine::release(InstanceId id) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return;
    Instance& inst = *it->second;
    const Frame nowFrame = m.instanceNow(inst, m.engineTime());
    inst.released = true;  // envelopes of its modulations go to their release
    if (inst.loop.on && inst.releasedPass == INT_MAX) {
        inst.releasedPass = Impl::timelineAt(inst.loop, m.tauOf(inst, nowFrame), INT_MAX).first;
        // what was scheduled for the next pass will not play; what this pass cut at loopEnd plays on
        for (auto& v : inst.voices) {
            if (v->pass > inst.releasedPass && v->startFrame > nowFrame) {
                m.unrealizeVoice(inst, *v);
                v->instrument = -1;
                continue;
            }
            if (v->loopCut) {
                v->loopCut = false;
                v->stopFrame = v->lengthStop;
                v->pendingStop = 0;
                if (v->slot >= 0 && inst.node) inst.node->setStop(v->slot, v->lengthStop, 0, FadeCurve::Linear);
                if (v->sound) {
                    ma_sound_reset_stop_time_and_fade(v->sound.get());
                    if (v->lengthStop) ma_sound_set_stop_time_in_pcm_frames(v->sound.get(), Impl::clampFrame(v->lengthStop));
                }
            }
        }
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return v->instrument < 0; });
        for (auto& passes : inst.triggeredPass)
            for (int& p : passes) p = std::min(p, inst.releasedPass);
    }
    // looping instruments end after their current round
    for (auto& v : inst.voices) {
        if (!v->loop) continue;
        v->loop = false;
        if (v->slot >= 0 && inst.node) {
            inst.node->setLoop(v->slot, false);
            continue;
        }
        if (v->sound) {
            ma_sound_set_looping(v->sound.get(), MA_FALSE);
            continue;
        }
        // not mixed now: as if it had started at the beginning of the round it is in
        uint64_t length = 0;
        uint32_t channels = 0;
        const double speed = m.playRate(inst, *v);
        if (!v->stream && m.cache.info(v->key, length, channels) && length > 0 && speed > 0.0 && nowFrame > v->startFrame) {
            const double played = static_cast<double>(nowFrame - v->startFrame) * speed;
            const double rounds = std::floor(played / static_cast<double>(length));
            v->startFrame += static_cast<Frame>(rounds * static_cast<double>(length) / speed);
        }
    }
}

void AudioEngine::pause(InstanceId id, bool paused) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->userPaused = paused;
    const std::vector<Instance::Child> children = it->second->children;
    for (const Instance::Child& c : children) pause(c.id, paused);  // nested events with it
}

bool AudioEngine::paused(InstanceId id) const {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    return it != impl_->instances.end() && (it->second->paused || it->second->userPaused);
}

void AudioEngine::setBusPaused(std::string_view bus, bool paused) {
    std::lock_guard lock(impl_->mutex);
    impl_->busUsers[bus.empty() ? std::string("Master") : std::string(bus)].paused = paused;
}

void AudioEngine::setOwnerPaused(Owner owner, bool paused) {
    std::lock_guard lock(impl_->mutex);
    if (paused) impl_->pausedOwners.insert(owner);
    else impl_->pausedOwners.erase(owner);
}

void AudioEngine::setPaused(bool paused) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (m.enginePaused == paused) return;
    m.enginePaused = paused;
    if (!m.running) return;
#ifdef __EMSCRIPTEN__
    m.web.pause(paused);
#else
    if (!m.noDevice && !m.silent) {
        if (paused) {
            g_expectStop.store(true);
            ma_engine_stop(&m.engine);
        } else {
            ma_engine_start(&m.engine);
            g_expectStop.store(false);
            g_deviceStopped.store(false);
        }
        return;
    }
#endif
    if (!paused) {
        m.pumpFrom = now();
        m.pumped = 0;
    }
}

bool AudioEngine::paused() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->enginePaused;
}

void AudioEngine::seek(InstanceId id, float seconds) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return;
    Instance& inst = *it->second;
    const Frame nowFrame = m.instanceNow(inst, m.engineTime());
    for (auto& v : inst.voices) m.unrealizeVoice(inst, *v);
    inst.voices.clear();
    double tau = std::max(0.0f, seconds);
    if (!inst.desc->sections.empty()) inst.loop = Impl::loopFor(*inst.desc, tau);  // the looping section it lands in or reaches next
    inst.previous.on = false;
    if (inst.node && !inst.desc->patterns.empty()) {  // the notes that sound, and those sent ahead, belong to the place it leaves
        inst.node->dropNotes(nowFrame);
        for (size_t t = 0; t < inst.desc->tracks.size(); ++t)
            if (inst.desc->tracks[t].isInstrument()) m.notesOff(inst, static_cast<int>(t), nowFrame);
    }
    inst.noteFrame = INT64_MIN;
    if (inst.loop.on && tau >= inst.loop.end && inst.releasedPass == INT_MAX) {
        const double r = inst.loop.end - inst.loop.start;
        tau = Impl::linearTime(inst.loop, inst.loop.start + std::fmod(tau - inst.loop.start, r), 1);
    }
    inst.baseFrame = nowFrame - m.frames(tau);
    inst.faded = true;
    for (auto& passes : inst.triggeredPass)
        for (int& p : passes) p = -1;
    inst.pending = true;
    if (!inst.paused) inst.pending = m.schedule(inst, nowFrame);  // what the playhead is inside of starts, from the right place
    m.startNested();
}

void AudioEngine::note(InstanceId id, int strip, int key, int velocity) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    const auto it = m.instances.find(id);
    if (it == m.instances.end() || strip < 0) return;
    Instance& inst = *it->second;
    std::erase_if(inst.keys, [&](const std::array<int, 3>& k) { return k[0] == strip && (k[1] == key || (key == 255 && velocity == 0)); });
    if (velocity > 0) inst.keys.push_back({strip, key, velocity});
    if (inst.node) m.sendNote(inst, strip, m.engineTime(), key, velocity);
}

void AudioEngine::setParameter(InstanceId id, std::string_view name, float value, bool immediate) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    auto p = it->second->params.find(std::string(name));
    if (p == it->second->params.end()) {  // not the event's own: a global one
        setGlobalParameter(name, value, immediate);
        return;
    }
    p->second.target = p->second.constrain(value);
    if (immediate) p->second.current = p->second.target;
}

bool AudioEngine::setParameterLabel(InstanceId id, std::string_view name, std::string_view label, bool immediate) {
    std::lock_guard lock(impl_->mutex);
    const Param* p = nullptr;
    if (auto it = impl_->instances.find(id); it != impl_->instances.end())
        if (auto pi = it->second->params.find(std::string(name)); pi != it->second->params.end()) p = &pi->second;
    if (!p)
        if (auto g = impl_->globals.find(std::string(name)); g != impl_->globals.end()) p = &g->second;
    if (!p || !p->labels) return false;
    const auto& labels = *p->labels;
    const auto at = std::find(labels.begin(), labels.end(), label);
    if (at == labels.end()) return false;
    const float value = static_cast<float>(at - labels.begin());
    if (auto it = impl_->instances.find(id); it != impl_->instances.end())
        if (auto pi = it->second->params.find(std::string(name)); pi != it->second->params.end()) {
            pi->second.target = value;
            if (immediate) pi->second.current = value;
            return true;
        }
    Param& g = impl_->globals[std::string(name)];
    g.target = value;
    if (immediate) g.current = value;
    return true;
}

float AudioEngine::parameter(InstanceId id, std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return globalParameter(name);
    return impl_->paramValue(*it->second, std::string(name));
}

void AudioEngine::setGlobalParameter(std::string_view name, float value, bool immediate) {
    std::lock_guard lock(impl_->mutex);
    auto [it, added] = impl_->globals.try_emplace(std::string(name));
    Param& p = it->second;
    if (added) {  // not declared in audio.project.json: no range
        p.min = -1e9f;
        p.max = 1e9f;
    }
    p.target = p.constrain(value);
    if (immediate || added) p.current = p.target;
}

float AudioEngine::globalParameter(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->globals.find(std::string(name));
    return it != impl_->globals.end() ? it->second.current : 0.0f;
}

bool AudioEngine::transitionTo(InstanceId id, std::string_view target, int quantize) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return false;
    Instance& inst = *it->second;
    const AudioEventDesc& d = *inst.desc;
    double to = -1.0;
    if (const AudioSection* s = d.findSection(target)) to = s->start;
    else if (const AudioMarker* mk = d.findMarker(target)) to = mk->time;
    if (to < 0.0) return false;
    const Frame nowFrame = m.engineTime();
    const AudioSection* here = d.sectionAt(static_cast<float>(m.timelineAtFrame(inst, m.instanceNow(inst, nowFrame)).second));
    // the event's own rule to there: from this section first, else from anywhere
    const AudioTransition* rule = nullptr;
    for (const AudioTransition& t : d.transitions)
        if (t.to == target && here && t.from == here->name) rule = &t;
    if (!rule)
        for (const AudioTransition& t : d.transitions)
            if (t.to == target && t.from.empty()) rule = &t;
    Quantize q = rule ? rule->quantize : Quantize::Bar;
    if (quantize >= 0 && quantize <= static_cast<int>(Quantize::Marker)) q = static_cast<Quantize>(quantize);
    m.requestJump(inst, nowFrame, to, std::string(target), q, rule ? rule->kind : TransitionKind::Crossfade, rule ? rule->fade : 0.1f);
    return true;
}

InstanceId AudioEngine::playStinger(InstanceId music, AssetId key, std::shared_ptr<const AudioEventDesc> stinger, Quantize quantize, const PlayParams& params) {
    PlayParams p = params;
    {
        Impl& m = *impl_;
        std::lock_guard lock(m.mutex);
        auto it = m.instances.find(music);
        if (it == m.instances.end() || !m.running) return 0;
        const Instance& inst = *it->second;
        p.atFrame = m.quantizedFrame(inst, quantize, m.instanceNow(inst, m.engineTime()) + m.frames(0.02));
    }
    return stinger ? play(key, std::move(stinger), p) : play(key, p);
}

InstanceId AudioEngine::playStinger(InstanceId music, AssetId stinger, Quantize quantize, const PlayParams& params) {
    return playStinger(music, stinger, nullptr, quantize, params);
}

bool AudioEngine::musicPosition(InstanceId id, MusicPosition& out) const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return false;
    const Instance& inst = *it->second;
    const AudioEventDesc& d = *inst.desc;
    out = MusicPosition{};
    const Frame now = m.instanceNow(inst, m.engineTime());
    out.audioTime = static_cast<double>(now) / m.rate;
    out.timeline = m.timelineAtFrame(inst, now).second;
    const TempoMap map = d.tempoMap();
    if (!map.empty()) {
        out.tempo = map.tempoAt(out.timeline);
        map.meterAt(out.timeline, out.beatsPerBar, out.beatNote);
        const double bar = map.barAt(out.timeline) + 1e-9;
        out.bar = static_cast<int>(std::floor(bar));
        out.barPhase = bar - std::floor(bar);
        out.beat = std::clamp(static_cast<int>(std::floor(out.barPhase * out.beatsPerBar)), 0, out.beatsPerBar - 1);
    }
    if (const AudioSection* s = d.sectionAt(static_cast<float>(out.timeline))) {
        out.section = s->name;
        out.sectionTime = out.timeline - s->start;
    }
    if (inst.jump.pending) out.pendingTransition = inst.jump.target;
    return true;
}

void AudioEngine::setMetronome(InstanceId id, bool on) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->metronome = on;
    it->second->metronomeFrame = INT64_MIN;
}

std::vector<MusicEvent> AudioEngine::takeMusicEvents(Owner owner) {
    std::lock_guard lock(impl_->mutex);
    std::vector<MusicEvent> out;
    if (!owner) {
        out.swap(impl_->musicEvents);
        return out;
    }
    auto& all = impl_->musicEvents;
    for (MusicEvent& e : all)
        if (e.owner == owner) out.push_back(std::move(e));
    std::erase_if(all, [&](const MusicEvent& e) { return e.owner == owner || e.instance == 0; });
    return out;
}

double AudioEngine::audioTime() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->running ? static_cast<double>(impl_->engineTime()) / impl_->rate : 0.0;
}

double AudioEngine::outputLatency() const {
    std::lock_guard lock(impl_->mutex);
    Impl& m = *impl_;
    if (!m.running) return 0.0;
#ifdef __EMSCRIPTEN__
    if (m.web.isOpen()) return m.web.latency();
#endif
    if (ma_device* d = ma_engine_get_device(&m.engine))
        return static_cast<double>(d->playback.internalPeriodSizeInFrames) * std::max<ma_uint32>(1, d->playback.internalPeriods) / std::max<ma_uint32>(1, d->playback.internalSampleRate);
    return 0.0;
}

float AudioEngine::timelinePosition(InstanceId id) const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return -1.0f;
    const Instance& inst = *it->second;
    return static_cast<float>(Impl::timelineAt(inst.loop, m.tauOf(inst, m.engineTime()), inst.releasedPass).second);
}

void AudioEngine::updateEvent(InstanceId id, std::shared_ptr<const AudioEventDesc> desc) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !desc) return;
    Instance& inst = *it->second;
    const std::shared_ptr<const AudioEventDesc> old = inst.desc;
    inst.desc = desc;
    const AudioEventDesc& d = *desc;
    // clips added on a track: the ones the playhead is past do not start late
    const Frame nowFrame = m.instanceNow(inst, m.engineTime());
    inst.loop = Impl::loopFor(d, m.timelineAtFrame(inst, nowFrame).second);
    inst.music = d.tempo > 0.0f || !d.markers.empty() || !d.sections.empty();
    const int pass = Impl::timelineAt(inst.loop, m.tauOf(inst, nowFrame), inst.releasedPass).first;
    inst.triggeredPass.resize(d.tracks.size());
    for (size_t t = 0; t < d.tracks.size(); ++t) {
        auto& passes = inst.triggeredPass[t];
        const size_t before = passes.size();
        passes.resize(d.tracks[t].clips.size(), -1);
        for (size_t i = before; i < passes.size(); ++i)
            if (inst.baseFrame + m.frames(Impl::linearTime(inst.loop, d.tracks[t].clips[i].start, pass)) < nowFrame) passes[i] = pass;
    }
    for (auto& v : inst.voices)  // voices of clips that are gone end
        if (v->track >= static_cast<int>(d.tracks.size()) || v->instrument >= static_cast<int>(d.tracks[static_cast<size_t>(v->track)].clips.size())) {
            m.unrealizeVoice(inst, *v);
            v->instrument = -1;
        }
    std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return v->instrument < 0; });
    for (auto& [name, p] : inst.params)
        if (const AudioParameterDesc* pd = d.findParameter(name)) p.set(*pd);
    if (!inst.node) return;
    // the node: values change in place, a new shape of a chain crossfades, other changes make it again
    bool remake = d.tracks.size() != old->tracks.size() || d.stream != old->stream || d.bus != old->bus || d.spatial != old->spatial;
    const std::vector<std::pair<int, int>> lanes = d.lanes();
    if (lanes != old->lanes()) remake = true;
    for (size_t l = 0; l < lanes.size() && !remake; ++l) {  // the same clips, still with (or without) the track's instrument
        const auto [t, c] = lanes[l];
        const AudioClip& a = d.tracks[static_cast<size_t>(t)].clips[static_cast<size_t>(c)];
        const AudioClip& b = old->tracks[static_cast<size_t>(t)].clips[static_cast<size_t>(c)];
        remake = a.id != b.id || a.pattern.empty() != b.pattern.empty();
    }
    for (size_t t = 0; t < d.tracks.size() && !remake; ++t) {
        const auto& a = d.tracks[t].sends;
        const auto& b = old->tracks[t].sends;
        remake = a.size() != b.size();
        for (size_t s = 0; s < a.size() && !remake; ++s) remake = a[s].bus != b[s].bus;
        if ((d.tracks[t].elements().empty() != old->tracks[t].elements().empty())) remake = true;
    }
    if (d.chain.empty() != old->chain.empty() && !inst.positioned) remake = true;
    if (remake) {
        m.unrealize(inst);  // real again at the next tick, where it would be
        return;
    }
    const uint32_t channels = inst.node->channels();
    if (EffectChain* c = inst.node->chain()) {
        const std::vector<EffectElement> chain = Impl::eventElements(inst);
        if (c->sameShape(chain)) c->setValues(chain);
        else inst.node->swapChain(-1, m.makeEventChain(inst, channels));
    }
    const size_t strips = d.tracks.size() + lanes.size();
    for (size_t t = 0; t < strips; ++t) {
        if (EffectChain* c = inst.node->trackChain(static_cast<int>(t))) {
            if (const std::vector<EffectElement> elements = d.stripElements(static_cast<int>(t)); c->sameShape(elements)) {
                c->setValues(elements);
            } else {
                auto next = m.makeStripChain(d, static_cast<int>(t), channels);
                if (!next || next->latencyFrames() != c->latencyFrames()) {  // the tracks' alignment changes: the node is made again
                    m.unrealize(inst);
                    return;
                }
                inst.node->swapChain(static_cast<int>(t), std::move(next));
            }
        }
        if (t >= d.tracks.size()) continue;
        const AudioTrack& track = d.tracks[t];
        for (size_t s = 0; s < track.sends.size(); ++s)
            if (track.sends[s].levelDb != old->tracks[t].sends[s].levelDb) inst.node->setSendGain(static_cast<int>(t), static_cast<int>(s), dbToGain(track.sends[s].levelDb));
    }
    // modulations: made again against the chains as they are now (sources keep their state)
    {
        std::vector<EffectChain*> tracks;
        for (size_t t = 0; t < strips; ++t) tracks.push_back(inst.node->trackChain(static_cast<int>(t)));
        inst.node->swapMods(m.makeMods(inst, inst.node->chain(), tracks, inst.node->mods()));
        inst.sentBase = INT64_MIN;  // the new program learns the timeline at the next tick
        inst.sentPass = -2;
        inst.sentRelease = false;
    }
    for (auto& v : inst.voices) m.applyVoice(inst, *v);  // track volumes
}

float AudioEngine::readout(InstanceId id, int track, const std::string& elementId, int index) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !it->second->node) return 0.0f;
    EffectChain* c = track < 0 ? it->second->node->chain() : it->second->node->trackChain(track);
    return c ? c->readout(c->find(elementId), index) : 0.0f;
}

float AudioEngine::busReadout(std::string_view bus, const std::string& elementId, int index) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    Bus* b = m.findBus(bus);
    if (!b || !b->strip) return 0.0f;
    EffectChain& c = b->strip->chain();
    return c.readout(c.find(elementId), index);
}

bool AudioEngine::setBusEffectParameter(std::string_view bus, const std::string& elementId, const std::string& paramId, float value) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    Bus* b = m.findBus(bus);
    if (!b || !b->strip) return false;
    EffectChain& c = b->strip->chain();
    const int element = c.find(elementId);
    const PluginInfo* info = c.info(element);
    if (!info) return false;
    const int param = paramIndex(*info, paramId);
    if (param < 0) return false;
    c.setParam(element, param, value);
    return true;
}

void AudioEngine::setTrackMetering(InstanceId id, bool on) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->metering = on;
    if (it->second->node) it->second->node->setMetering(on);
}

std::vector<std::array<float, 2>> AudioEngine::takeTrackPeaks(InstanceId id) {
    std::lock_guard lock(impl_->mutex);
    std::vector<std::array<float, 2>> out;
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end() || !it->second->node) return out;
    const size_t tracks = std::max<size_t>(1, it->second->desc->tracks.size()) + it->second->desc->lanes().size();
    for (size_t t = 0; t < tracks; ++t)
        out.push_back({it->second->node->takeTrackPeak(static_cast<int>(t), 0), it->second->node->takeTrackPeak(static_cast<int>(t), 1)});
    return out;
}

void AudioEngine::startSnapshot(std::string_view name, float intensity) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running) start();
    if (!m.activeMixer().findSnapshot(std::string(name))) {
        logWarn("audio: no snapshot '{}' in Mixer.json", std::string(name));
        return;
    }
    m.snapshots[std::string(name)].target = std::clamp(intensity, 0.0f, 1.0f);
}

void AudioEngine::stopSnapshot(std::string_view name) {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->snapshots.find(std::string(name));
    if (it != impl_->snapshots.end()) it->second.target = 0.0f;
}

float AudioEngine::snapshotIntensity(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    auto it = impl_->snapshots.find(std::string(name));
    return it != impl_->snapshots.end() ? it->second.current : 0.0f;
}

void AudioEngine::setListener(Owner owner, const Listener& listener) {
    std::lock_guard lock(impl_->mutex);
    impl_->listeners[owner] = listener;
}

void AudioEngine::setFocus(Owner owner) { setFocus(owner ? std::vector<Owner>{owner} : std::vector<Owner>()); }

void AudioEngine::setFocus(std::vector<Owner> owners) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (m.focus == owners) return;
    m.focus = std::move(owners);
    for (auto& [id, inst] : m.instances) {
        inst->muted = m.outOfFocus(inst->owner);
        m.applyInstance(*inst);
    }
    m.findEchoes();
}

bool AudioEngine::echo(InstanceId id) const {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->instances.find(id);
    return it != impl_->instances.end() && it->second->echo;
}

void AudioEngine::addWorld(Owner owner) {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->isWorld(owner)) impl_->worlds.push_back(owner);
}

void AudioEngine::removeWorld(Owner owner) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    // everything the world had: a new world at the same address starts clean
    stopOwner(owner, true);
    std::erase(m.worlds, owner);
    m.geometry.erase(owner);
    m.probes.erase(owner);
    m.listeners.erase(owner);
    m.pausedOwners.erase(owner);
    std::erase_if(m.playlists, [&](const auto& entry) { return std::get<1>(entry.first) == owner; });
    std::erase_if(m.lastPlayed, [&](const auto& entry) { return entry.first.second == owner; });
    if (m.appliedGeometryOwner == owner) m.appliedGeometryHash = ~0ull;
    if (m.appliedProbesOwner == owner) m.appliedProbes = {nullptr};
}

Owner AudioEngine::focus() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->focus.empty() ? nullptr : impl_->focus.front();
}

void AudioEngine::setBusVolume(std::string_view name, float volume) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running) start();
    Bus* bus = m.findBus(name);
    if (!bus) {
        logWarn("audio: no bus '{}' in Mixer.json", std::string(name));
        return;
    }
    m.busUsers[bus->name].gain = std::max(0.0f, volume);
    m.applyMixer();
}

float AudioEngine::busVolume(std::string_view name) const {
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->busUsers.find(name.empty() ? std::string("Master") : std::string(name));
    return it != impl_->busUsers.end() ? it->second.gain : 1.0f;
}

void AudioEngine::setBusMute(std::string_view name, bool mute) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    m.busUsers[name.empty() ? std::string("Master") : std::string(name)].mute = mute;
    if (m.running) m.applyMixer();
}

void AudioEngine::setBusSolo(std::string_view name, bool solo) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    m.busUsers[name.empty() ? std::string("Master") : std::string(name)].solo = solo;
    if (m.running) m.applyMixer();
}

std::vector<std::string> AudioEngine::buses() const {
    std::lock_guard lock(impl_->mutex);
    std::vector<std::string> out;
    for (const auto& b : impl_->buses) out.push_back(b->name);
    return out;
}

std::vector<BusInfo> AudioEngine::busInfos() {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    std::vector<BusInfo> out;
    for (size_t i = 0; i < m.buses.size(); ++i) {
        Bus& b = *m.buses[i];
        BusInfo info;
        info.name = b.name;
        info.parent = i == 0 ? std::string() : (b.parent.empty() ? std::string("Master") : b.parent);
        if (const auto it = m.busUsers.find(b.name); it != m.busUsers.end()) {
            info.volume = it->second.gain;
            info.mute = it->second.mute;
            info.solo = it->second.solo;
            info.paused = it->second.paused;
        }
        info.mute = info.mute || b.designMute;
        info.audible = b.audible;
        const MeterLevels levels = b.strip->levels();
        for (int c = 0; c < 2; ++c) {
            info.peak[c] = levels.peak[c];
            info.rms[c] = levels.rms[c];
        }
        info.clipped = levels.clipped;
        info.gainReductionDb = b.strip->gainReductionDb();
        out.push_back(std::move(info));
    }
    return out;
}

void AudioEngine::setMixerOverride(const MixerDesc* mixer) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (mixer) {
        m.mixerOverride = std::make_unique<MixerDesc>(*mixer);
        m.mixerOverride->sanitize();
    } else {
        if (!m.mixerOverride) return;
        m.mixerOverride.reset();
    }
    if (m.running) m.buildMixer();
}

void AudioEngine::update() {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running) return;
    if (g_audioCosts.load(std::memory_order_relaxed) && now() - g_costsAsked.load(std::memory_order_relaxed) > 3.0) g_audioCosts.store(false, std::memory_order_relaxed);
#ifdef __EMSCRIPTEN__
    if (!m.noDevice) m.feedWeb(true);
    else m.tick();
#else
    if (!m.threaded) m.tick();
#endif
    // several callers a frame (every client world, the editor): the acoustics run once
    const double t = now();
    if (m.threaded && t - m.lastSpatial < 0.002) return;
    m.lastSpatial = t;
    m.spatial();
}

void AudioEngine::setGeometry(Owner world, const std::vector<AcousticBox>& boxes) { setGeometry(world, boxes, {}); }

void AudioEngine::setGeometry(Owner world, const std::vector<AcousticBox>& boxes, const std::vector<AcousticMesh>& meshes) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (boxes.empty() && meshes.empty()) {
        m.geometry.erase(world);
        return;
    }
    uint64_t hash = 1469598103934665603ull;  // FNV-1a over the boxes and the meshes' identities
    auto mix = [&](const void* data, size_t size) {
        for (size_t i = 0; i < size; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
    };
    for (const AcousticBox& b : boxes) {
        mix(&b.center, sizeof(Vec3));
        mix(b.axes, sizeof(b.axes));
        mix(&b.material, sizeof(b.material));
    }
    for (const AcousticMesh& mesh : meshes) {
        mix(&mesh.id, sizeof(mesh.id));
        mix(&mesh.revision, sizeof(mesh.revision));
        mix(&mesh.material, sizeof(mesh.material));
    }
    Impl::Geometry& g = m.geometry[world];
    if (g.hash == hash && g.boxes.size() == boxes.size() && g.meshes.size() == meshes.size()) return;
    g.hash = hash;
    g.boxes = boxes;
    g.meshes = meshes;
}

void AudioEngine::setProbes(Owner world, std::vector<std::shared_ptr<const std::vector<uint8_t>>> probes) {
    std::lock_guard lock(impl_->mutex);
    if (probes.empty()) impl_->probes.erase(world);
    else impl_->probes[world] = std::move(probes);
}

bool AudioEngine::bakeAcoustics(const AcousticBakeInput& input, AcousticBakeResult& out, const std::function<bool(float)>& progress, std::string* error) {
    Spatializer* sp = spatializer();  // (not under the engine's lock: a bake takes long)
    if (!sp) {
        if (error) *error = "no spatializer bakes acoustics (enable the package me.audio.steamaudio)";
        return false;
    }
    return sp->bake(input, out, progress, error);
}

std::shared_ptr<const AudioEventDesc> AudioEngine::event(AssetId id) {
    std::lock_guard lock(impl_->mutex);
    return impl_->event(id);
}

float AudioEngine::soundLength(AssetId sound) {
    std::lock_guard lock(impl_->mutex);
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(sound) : nullptr;
    if (!info || info->type != AssetType::Audio) return 0.0f;
    auto it = impl_->soundLengths.find(sound);
    if (it != impl_->soundLengths.end() && !impl_->hotReload) return it->second.second;
    const FileStamp stamp = AssetManager::instance().fileStamp(info->path);
    if (it != impl_->soundLengths.end() && it->second.first == stamp) return it->second.second;
    float seconds = 0.0f;
    if (info->path.extension() == kSoundGraphExtension) {  // made, not decoded
        SoundFileInfo made;
        if (readSoundFileInfo(info->path, made) && made.sampleRate) seconds = static_cast<float>(static_cast<double>(made.frames) / made.sampleRate);
        impl_->soundLengths[sound] = {stamp, seconds};
        return seconds;
    }
    ma_decoder decoder;
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 0, 0);
    const ma_result r = initDecoder(info->path, dc, decoder);
    if (r == MA_SUCCESS) {
        ma_uint64 length = 0;
        if (ma_decoder_get_length_in_pcm_frames(&decoder, &length) != MA_SUCCESS || length == 0) {  // ogg: count by decoding
            float buffer[4096];
            ma_uint64 read = 0;
            const ma_uint64 chunk = 4096 / std::max<ma_uint32>(1, decoder.outputChannels);
            while (ma_decoder_read_pcm_frames(&decoder, buffer, chunk, &read) == MA_SUCCESS && read > 0) length += read;
        }
        if (decoder.outputSampleRate > 0) seconds = static_cast<float>(static_cast<double>(length) / decoder.outputSampleRate);
        ma_decoder_uninit(&decoder);
    }
    impl_->soundLengths[sound] = {stamp, seconds};
    return seconds;
}

void AudioEngine::reloadProject() {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    AssetManager::instance().invalidateAll<AudioEventDesc>(true);  // what the editor saved is read at the next play
    m.warnedMissing.clear();
    m.banks.reset();  // Banks.json is read again
    if (!m.running) return;
    if (!m.hotReload) {
        // sound files may have changed: what plays keeps its samples, the next play decodes again. With hot
        // reload (the editor) every sound is checked by its file's time when it plays: nothing to throw away.
        const auto pinned = m.preloaded;
        for (const auto& [eventId, sounds] : pinned) m.unpinEvent(eventId);
        m.cache.clear();
        for (const auto& [eventId, sounds] : pinned)
            if (const auto desc = m.event(eventId)) m.preloadEvent(eventId, *desc);
    }
    m.loadMixer();
    nlohmann::json j;
    if (!m.audioDir.empty() && readJsonFile(m.audioDir / "audio.project.json", j)) {
        const AudioProjectSettings fresh = AudioProjectSettings::fromJson(j);
        m.settings.globalParameters = fresh.globalParameters;
        m.settings.maxVoices = fresh.maxVoices;
        m.settings.maxSpatialVoices = fresh.maxSpatialVoices;
        m.settings.virtualBelowDb = fresh.virtualBelowDb;
        m.loadGlobals();
    }
}

namespace {
std::atomic<bool> g_frameDriven{false};
}

void AudioEngine::setFrameDriven(bool on) { g_frameDriven.store(on, std::memory_order_relaxed); }
bool AudioEngine::frameDriven() const { return g_frameDriven.load(std::memory_order_relaxed); }

void AudioEngine::setHotReload(bool enabled) {
    std::lock_guard lock(impl_->mutex);
    impl_->hotReload = enabled;
}

AudioStats AudioEngine::stats() const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    AudioStats s;
    s.running = m.running;
    s.silent = m.silent;
    s.device = m.device;
    s.spatializer = m.startedSpatializer ? m.startedSpatializer->name() : "built-in panner";
    if (m.running) s.sampleRate = m.rate;
    s.frameSize = m.settings.frameSize;
    s.controlPauseMs = m.controlPauseMs;
    s.maxVoices = m.settings.maxVoices;
    s.instances = static_cast<int>(m.instances.size());
    for (const auto& [id, inst] : m.instances) {
        if (!inst->real) ++s.virtualInstances;
        s.voices3d += inst->real && inst->node && inst->node->spatialEffect() ? 1 : 0;
        s.spatialVoices += inst->real && inst->spatialized ? 1 : 0;
        for (const auto& v : inst->voices) {
            s.voices += v->real() ? 1 : 0;
            s.waiting += v->waiting ? 1 : 0;
        }
    }
    const SoundCache::Stats c = m.cache.stats();
    s.cacheBytes = c.bytes;
    s.cacheBudget = c.budget;
    s.cachedSounds = c.sounds;
    s.loadingSounds = c.loading;
    s.decoded = c.decoded;
    s.decodedByCaller = c.decodedByCaller;
    if (m.running && !m.noDevice && !m.silent) {
        s.mixMs = g_mixMs.load(std::memory_order_relaxed);
        s.lateBlocks = g_lateBlocks.load(std::memory_order_relaxed);
#ifdef __EMSCRIPTEN__
        s.lateBlocks = m.web.missedBlocks();
#endif
        s.mixPeakMs = g_mixPeakMs.load(std::memory_order_relaxed);
    }
    s.blockMs = m.rate ? 1000.0f * static_cast<float>(m.settings.frameSize) / static_cast<float>(m.rate) : 0.0f;
    for (const auto& [name, snap] : m.snapshots) s.snapshots.emplace_back(name, snap.current);
    if (m.startedSpatializer) s.acoustics = m.startedSpatializer->status();
    return s;
}

std::vector<CostInfo> AudioEngine::costs() {
    Impl& m = *impl_;
    g_costsAsked.store(now(), std::memory_order_relaxed);
    g_audioCosts.store(true, std::memory_order_relaxed);
    std::lock_guard lock(m.mutex);
    std::vector<CostInfo> out;
    if (!m.running) return out;
    auto elements = [](EffectChain* chain, uint32_t blocks, std::vector<CostInfo::Element>& to) {
        if (!chain) return;
        for (int e = 0; e < chain->count(); ++e) {
            const uint64_t ns = chain->takeCost(e);
            const PluginInfo* info = chain->info(e);
            if (!info) continue;  // the fader, a missing plugin
            to.push_back({chain->elementId(e), info->id, blocks ? static_cast<float>(static_cast<double>(ns) / 1e6 / blocks) : 0.0f});
        }
    };
    for (const auto& [id, inst] : m.instances) {
        if (!inst->real || !inst->node) continue;
        EventNode& node = *inst->node;
        uint32_t blocks = 0;
        const uint64_t ns = node.takeCost(blocks);
        CostInfo c;
        c.id = id;
        c.event = inst->event;
        c.ms = blocks ? static_cast<float>(static_cast<double>(ns) / 1e6 / blocks) : 0.0f;
        const AudioEventDesc& d = *inst->desc;
        for (size_t t = 0; t < d.tracks.size(); ++t) {
            CostInfo::Track track;
            track.name = d.tracks[t].name;
            const uint64_t tn = node.takeTrackCost(static_cast<int>(t));
            track.ms = blocks ? static_cast<float>(static_cast<double>(tn) / 1e6 / blocks) : 0.0f;
            EffectChain* chain = node.trackChain(static_cast<int>(t));
            if (d.tracks[t].isInstrument() && chain && chain->instrument()) track.voices = static_cast<int>(std::lround(chain->readout(0, 0)));
            elements(chain, blocks, track.elements);
            c.tracks.push_back(std::move(track));
        }
        const auto lanes = d.lanes();  // a clip's own effects count to its track
        for (size_t l = 0; l < lanes.size(); ++l) {
            const int strip = static_cast<int>(d.tracks.size() + l);
            CostInfo::Track& track = c.tracks[static_cast<size_t>(lanes[l].first)];
            track.ms += blocks ? static_cast<float>(static_cast<double>(node.takeTrackCost(strip)) / 1e6 / blocks) : 0.0f;
            EffectChain* chain = node.trackChain(strip);
            if (chain && chain->instrument()) track.voices = std::max(0, track.voices) + static_cast<int>(std::lround(chain->readout(0, 0)));
            const size_t first = track.elements.size();
            elements(chain, blocks, track.elements);
            const AudioClip& clip = d.tracks[static_cast<size_t>(lanes[l].first)].clips[static_cast<size_t>(lanes[l].second)];
            for (size_t e = first; e < track.elements.size(); ++e) track.elements[e].id = clip.id + "." + track.elements[e].id;
        }
        elements(node.chain(), blocks, c.chain);
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const CostInfo& a, const CostInfo& b) { return a.id < b.id; });
    return out;
}

uint32_t AudioEngine::trackLatency(InstanceId id) const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    const auto it = m.instances.find(id);
    return it != m.instances.end() && it->second->real ? it->second->trackLatency : 0u;
}

std::vector<InstanceInfo> AudioEngine::instanceInfos() const {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    std::vector<InstanceInfo> out;
    if (!m.running) return out;
    const Frame nowFrame = m.engineTime();
    out.reserve(m.instances.size());
    for (const auto& [id, inst] : m.instances) {
        const AudioEventDesc& d = *inst->desc;
        InstanceInfo info;
        info.id = id;
        info.event = inst->event;
        info.owner = inst->owner;
        info.positioned = inst->positioned;
        info.position = inst->position;
        info.distance = inst->distance;
        info.audibility = inst->audibility;
        info.minDistance = d.minDistance;
        info.maxDistance = d.maxDistance;
        info.cullDistance = d.effectiveCullDistance();
        info.priority = d.priority;
        info.virtualized = !inst->real;
        info.paused = inst->paused;
        info.stopping = inst->stopping;
        info.spatialized = inst->spatialized;
        for (const auto& v : inst->voices) info.voices += v->real() ? 1 : 0;
        info.timeline = static_cast<float>(Impl::timelineAt(inst->loop, m.tauOf(*inst, nowFrame), inst->releasedPass).second);
        info.bus = d.bus.empty() ? "Master" : d.bus;
        out.push_back(std::move(info));
    }
    std::sort(out.begin(), out.end(), [](const InstanceInfo& a, const InstanceInfo& b) { return a.id < b.id; });
    return out;
}

uint32_t AudioEngine::readFrames(float* out, uint32_t frameCount) {
    Impl& m = *impl_;
    std::lock_guard lock(m.mutex);
    if (!m.running || !m.noDevice || m.enginePaused) {
        std::memset(out, 0, sizeof(float) * frameCount * 2);
        return 0;
    }
    ma_uint64 read = 0;
    readEngine(&m.engine, out, frameCount, &read);
    return static_cast<uint32_t>(read);
}

}  // namespace me::audio
