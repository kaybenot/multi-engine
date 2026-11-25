// The audio engine on miniaudio: one ma_engine (device + node graph), a sound group per bus (with a
// low-pass filter for snapshots), and per playing event (instance) a sound group its instruments
// play into. 3D instances go through a node of ours that hands their mix to a SpatialVoice
// (Spatializer.h):
//
//   instrument sounds -> instance group -> VoiceNode (SpatialVoice: stereo -> stereo) -> bus group -> bus LPF -> Master -> endpoint
//   instrument sounds -> instance group (2D) ------------------------------------------> bus group -> ...
//
// The timeline: every update the engine looks a little ahead (kLookahead) and starts the
// instruments the playhead will reach, at the exact sample (ma_sound_set_start_time_in_pcm_frames).
// A loop region makes passes: pass 0 plays the timeline up to loopEnd, every further pass plays
// [loopStart, loopEnd) again, until the instance is released (the last pass then continues past
// loopEnd) or stopped.
#include "me/audio/AudioEngine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <tuple>
#include <unordered_map>

#include <miniaudio.h>
#include <nlohmann/json.hpp>

#include "me/audio/Spatializer.h"
#include "me/core/Log.h"

namespace me::audio {
namespace fs = std::filesystem;

namespace {

constexpr double kLookahead = 0.1;  // seconds of timeline scheduled ahead of the playhead
constexpr float kMaxCutoff = 20000.0f;

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// A voice's parameters, written by the main thread and read by the audio thread. The audio thread
// never waits: if the main thread is writing, it keeps the previous block's values.
struct VoiceState {
    std::unique_ptr<SpatialVoice> voice;
    std::atomic_flag lock = ATOMIC_FLAG_INIT;
    SpatialParams shared;  // guarded by lock
    SpatialParams audio;   // audio thread only
    void write(const SpatialParams& p) {
        while (lock.test_and_set(std::memory_order_acquire)) {
        }
        shared = p;
        lock.clear(std::memory_order_release);
    }
};

// A miniaudio node around a SpatialVoice. ma_node_base must be the first member (miniaudio passes
// the node as ma_node*).
struct VoiceNode {
    ma_node_base base;
    VoiceState* state;
};

void voiceNodeProcess(ma_node* node, const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    VoiceState* s = reinterpret_cast<VoiceNode*>(node)->state;
    if (!s->lock.test_and_set(std::memory_order_acquire)) {
        s->audio = s->shared;
        s->lock.clear(std::memory_order_release);
    }
    const ma_uint32 frames = std::min(*frameCountIn, *frameCountOut);
    s->voice->process(s->audio, framesIn[0], framesOut[0], frames);
    *frameCountIn = frames;
    *frameCountOut = frames;
}

ma_node_vtable g_voiceNodeVtable = {voiceNodeProcess, nullptr, 1, 1, 0};

struct Bus {
    std::string name;
    std::unique_ptr<ma_sound_group> group;
    std::unique_ptr<ma_lpf_node> lpf;
    float designGain = 1.0f;  // Mixer.json
    float userGain = 1.0f;    // setBusVolume
    float snapshotDb = 0.0f;  // active snapshots
    float cutoff = kMaxCutoff;
    float appliedGain = -1.0f, appliedCutoff = -1.0f;
};

struct Param {
    float current = 0.0f;
    float target = 0.0f;
    float min = 0.0f, max = 1.0f;
    float seekSpeed = 0.0f;
    void step(float dt) {
        if (seekSpeed <= 0.0f) {
            current = target;
            return;
        }
        if (dt <= 0.0f) return;  // no time passed (two updates within one mixing block)
        const float d = target - current, maxStep = seekSpeed * dt;
        current = std::fabs(d) <= maxStep ? target : current + (d > 0 ? maxStep : -maxStep);
    }
};

// One instrument playing.
struct Voice {
    std::unique_ptr<ma_sound> sound;
    int track = 0;
    float gain = 1.0f;   // the instrument's volume (randomized once)
    float pitch = 1.0f;  // the instrument's pitch (randomized once)
    ma_uint64 startFrame = 0;
    int pass = 0;
    bool loopCut = false;            // scheduled to stop at the end of its loop pass
    ma_uint64 lengthStop = 0;        // stop of its own length (0 = none)
    ma_uint64 pendingStop = 0;       // a stop with fade-out still to schedule (after the fade-in)
    ma_uint64 pendingFadeFrames = 0;
    ma_uint64 fadeInEnd = 0;
};

struct Instance {
    InstanceId id = 0;
    AssetId event = 0;
    Owner owner = nullptr;
    std::shared_ptr<const AudioEventDesc> desc;
    std::unique_ptr<ma_sound_group> group;
    std::unique_ptr<VoiceNode> node;
    std::unique_ptr<VoiceState> voice;
    std::vector<std::unique_ptr<Voice>> voices;
    std::vector<std::vector<int>> triggeredPass;  // [track][instrument]: the last pass it was reached in
    std::unordered_map<std::string, Param> params;
    bool positioned = false;
    Vec3 position, forward{0, 0, -1};
    float baseGain = 1.0f, basePitch = 1.0f;  // the event's (randomized once)
    float userGain = 1.0f, userPitch = 1.0f;
    ma_uint64 baseFrame = 0;  // engine frame of timeline 0
    int releasedPass = INT_MAX;
    double startedAt = 0.0;
    bool stopping = false;
    double stopAt = 0.0;  // wall time the fade-out ends
    bool muted = false;   // not the focused owner
    float appliedGain = -1.0f, appliedPitch = -1.0f;
};

struct CachedEvent {
    std::shared_ptr<const AudioEventDesc> desc;
    fs::file_time_type stamp{};
    double checkedAt = -1e9;
};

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

}  // namespace

struct AudioEngine::Impl {
    bool running = false;
    // setMuted: the engine's output volume is 0. A process started for an AI assistant in the background (ME_BACKGROUND=1:
    // the editor with --background and the games it starts) begins silent.
    bool muted = [] {
        const char* background = std::getenv("ME_BACKGROUND");
        return background && background[0] == '1';
    }();
    bool noDevice = false;
    ma_engine engine{};
    ma_uint32 rate = 48000;
    AudioProjectSettings settings;
    MixerDesc mixer;
    fs::path audioDir;
    std::vector<std::unique_ptr<Bus>> buses;  // [0] = Master
    std::unordered_map<InstanceId, std::unique_ptr<Instance>> instances;
    InstanceId nextId = 1;
    std::unordered_map<AssetId, CachedEvent> events;
    std::map<std::tuple<AssetId, Owner, int, int>, PlaylistState> playlists;
    std::map<std::pair<AssetId, Owner>, double> lastPlayed;
    std::unordered_map<Owner, Listener> listeners;
    std::set<Owner> worlds;
    // acoustic geometry per world (AudioSystem), the spatializer gets the one of the world heard
    struct Geometry {
        uint64_t hash = 0;
        std::vector<AcousticBox> boxes;
    };
    std::unordered_map<Owner, Geometry> geometry;
    Owner appliedGeometryOwner = nullptr;
    uint64_t appliedGeometryHash = ~0ull;
    std::unordered_map<std::string, Param> globals;
    std::map<std::string, ActiveSnapshot> snapshots;
    std::set<AssetId> warnedMissing;
    std::unordered_map<AssetId, std::pair<fs::file_time_type, float>> soundLengths;
    Owner focus = nullptr;
    Spatializer* startedSpatializer = nullptr;  // the one start() succeeded with
    std::mt19937 rng{std::random_device{}()};
    std::string device;
    double lastUpdate = 0.0;

    float random01() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng); }
    ma_uint64 frames(double seconds) const { return static_cast<ma_uint64>(std::max(0.0, seconds) * rate + 0.5); }
    ma_uint64 engineTime() { return ma_engine_get_time_in_pcm_frames(&engine); }
    // Seconds for fades, cooldowns and parameter seeking: the wall clock, or without a device (tests,
    // offline mixing) the frames mixed so far, so results do not depend on how fast the mixing runs.
    double clock() { return noDevice && rate ? static_cast<double>(engineTime()) / rate : now(); }

    Bus* findBus(std::string_view name) {
        if (buses.empty()) return nullptr;
        if (name.empty() || name == "Master") return buses[0].get();
        for (auto& b : buses)
            if (b->name == name) return b.get();
        return nullptr;
    }

    // ---- mixer
    bool createBus(Bus& b, ma_node* output) {
        b.group = std::make_unique<ma_sound_group>();
        ma_sound_group_config gc = ma_sound_group_config_init_2(&engine);
        gc.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT;
        if (ma_sound_group_init_ex(&engine, &gc, b.group.get()) != MA_SUCCESS) {
            b.group.reset();
            return false;
        }
        b.lpf = std::make_unique<ma_lpf_node>();
        const ma_lpf_node_config lc = ma_lpf_node_config_init(2, rate, std::min(kMaxCutoff, rate * 0.45f), 2);
        if (ma_lpf_node_init(ma_engine_get_node_graph(&engine), &lc, nullptr, b.lpf.get()) != MA_SUCCESS) {
            b.lpf.reset();
            ma_node_attach_output_bus(b.group.get(), 0, output, 0);
            return true;
        }
        ma_node_attach_output_bus(b.lpf.get(), 0, output, 0);
        ma_node_attach_output_bus(b.group.get(), 0, b.lpf.get(), 0);
        return true;
    }

    void destroyBus(Bus& b) {
        if (b.group) ma_sound_group_uninit(b.group.get());
        if (b.lpf) ma_lpf_node_uninit(b.lpf.get(), nullptr);
        b.group.reset();
        b.lpf.reset();
    }

    void loadMixer() {
        mixer = MixerDesc::defaults();
        nlohmann::json j;
        std::string error;
        std::error_code ec;
        if (fs::exists(audioDir / "Mixer.json", ec)) {
            if (readJsonFile(audioDir / "Mixer.json", j, &error)) mixer = MixerDesc::fromJson(j);
            else logWarn("audio: {}", error);
        }
        if (buses.empty()) {
            auto master = std::make_unique<Bus>();
            master->name = "Master";
            if (!createBus(*master, ma_engine_get_endpoint(&engine))) logWarn("audio: cannot create the Master bus");
            buses.push_back(std::move(master));
        }
        buses[0]->designGain = dbToGain(mixer.masterVolumeDb);
        for (const BusDesc& d : mixer.buses) {
            Bus* bus = findBus(d.name);
            if (!bus) {
                auto b = std::make_unique<Bus>();
                b->name = d.name;
                if (!buses[0]->group || !createBus(*b, reinterpret_cast<ma_node*>(buses[0]->group.get()))) {
                    logWarn("audio: cannot create bus {}", d.name);
                    continue;
                }
                buses.push_back(std::move(b));
                bus = buses.back().get();
            }
            bus->designGain = dbToGain(d.volumeDb);
        }
        applyMixer();
    }

    // Bus volumes and filters from the design, the game's volumes and the active snapshots.
    void applyMixer() {
        for (auto& b : buses) {
            b->snapshotDb = 0.0f;
            b->cutoff = kMaxCutoff;
        }
        for (const auto& [name, active] : snapshots) {
            const SnapshotDesc* s = mixer.findSnapshot(name);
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
        for (auto& b : buses) {
            if (!b->group) continue;
            const float gain = b->designGain * b->userGain * dbToGain(b->snapshotDb);
            if (std::fabs(gain - b->appliedGain) > 1e-5f) {
                ma_sound_group_set_volume(b->group.get(), gain);
                b->appliedGain = gain;
            }
            const float cutoff = std::min(b->cutoff, rate * 0.45f);
            if (b->lpf && std::fabs(cutoff - b->appliedCutoff) > b->appliedCutoff * 0.01f) {
                const ma_lpf_config lc = ma_lpf_config_init(ma_format_f32, 2, rate, cutoff, 2);
                ma_lpf_node_reinit(&lc, b->lpf.get());
                b->appliedCutoff = cutoff;
            }
        }
    }

    void loadGlobals() {
        for (const AudioParameterDesc& p : settings.globalParameters) {
            auto [it, added] = globals.try_emplace(p.name);
            Param& g = it->second;
            g.min = p.min;
            g.max = p.max;
            g.seekSpeed = p.seekSpeed;
            if (added) g.current = g.target = p.defaultValue;
            g.current = std::clamp(g.current, p.min, p.max);
            g.target = std::clamp(g.target, p.min, p.max);
        }
    }

    // ---- spatializer
    void startSpatializer() {
        Spatializer* s = spatializer();
        if (!running || !s || startedSpatializer == s) return;
        SpatializerSetup setup;
        setup.sampleRate = rate;
        setup.frameSize = settings.frameSize;
        setup.settings = &settings.spatializer;
        setup.audioDir = toUtf8(audioDir);
        std::string error;
        if (s->start(setup, &error)) {
            startedSpatializer = s;
            appliedGeometryHash = ~0ull;  // hand it the geometry again
            logInfo("audio: 3D sound by {}", s->name());
        } else {
            logWarn("audio: {} does not work ({}): 3D sounds use the built-in panner", s->name(), error);
        }
    }

    void stopSpatializer() {
        if (startedSpatializer) startedSpatializer->stop();
        startedSpatializer = nullptr;
    }

    // ---- instances
    void destroyVoice(Voice& v) {
        if (v.sound) ma_sound_uninit(v.sound.get());
        v.sound.reset();
    }

    void destroy(Instance& inst) {
        for (auto& v : inst.voices) destroyVoice(*v);  // detached first: the audio thread no longer reads them
        inst.voices.clear();
        if (inst.group) ma_sound_group_uninit(inst.group.get());
        if (inst.node) ma_node_uninit(&inst.node->base, nullptr);
        inst.group.reset();
        inst.node.reset();
        inst.voice.reset();
    }

    void destroyAll() {
        for (auto& [id, inst] : instances) destroy(*inst);
        instances.clear();
    }

    std::shared_ptr<const AudioEventDesc> event(AssetId id) {
        AssetDatabase* assets = activeAssets();
        const AssetInfo* info = assets ? assets->find(id) : nullptr;
        if (!info || info->type != AssetType::AudioEvent) return nullptr;
        CachedEvent& c = events[id];
        const double t = now();
        if (c.desc && t - c.checkedAt < 0.5) return c.desc;
        c.checkedAt = t;
        std::error_code ec;
        const auto stamp = fs::last_write_time(info->path, ec);
        if (c.desc && stamp == c.stamp) return c.desc;
        auto desc = std::make_shared<AudioEventDesc>();
        std::string error;
        if (!readAudioEvent(info->path, *desc, &error)) {
            logWarn("audio: {}", error);
            return c.desc;  // keep the last good one
        }
        c.desc = std::move(desc);
        c.stamp = stamp;
        return c.desc;
    }

    // Which sound of an instrument plays this time (-1: none).
    int pickSound(AssetId eventId, Owner owner, int track, int instrument, const AudioInstrument& in) {
        const int n = static_cast<int>(in.sounds.size());
        if (n == 0) return -1;
        if (n == 1) return 0;
        PlaylistState& p = playlists[{eventId, owner, track, instrument}];
        int pick = 0;
        switch (in.playlist) {
            case Playlist::Sequential: pick = p.next % n; p.next = (pick + 1) % n; break;
            case Playlist::Shuffle: {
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
        if (auto it = globals.find(name); it != globals.end()) return it->second.current;
        return 0.0f;
    }

    // ---- the timeline
    // Seconds since timeline 0 at which timeline time `t` of pass `k` plays.
    static double linearTime(const AudioEventDesc& d, double t, int k) {
        if (!d.loopRegion || k == 0) return t;
        const double r = d.loopEnd - d.loopStart;
        return d.loopEnd + (k - 1) * r + (t - d.loopStart);
    }
    // The pass and timeline time of `tau` seconds since timeline 0.
    static std::pair<int, double> timelineAt(const AudioEventDesc& d, double tau, int releasedPass) {
        if (!d.loopRegion || tau < d.loopEnd || releasedPass == 0) return {0, tau};
        const double r = d.loopEnd - d.loopStart;
        int k = 1 + static_cast<int>(std::floor((tau - d.loopEnd) / r));
        k = std::min(k, releasedPass);
        return {k, d.loopStart + (tau - linearTime(d, d.loopStart, k))};
    }
    static bool eligible(const AudioEventDesc& d, const AudioInstrument& in, int k, int releasedPass) {
        if (!d.loopRegion) return k == 0;
        if (k > releasedPass) return false;
        const bool last = k == releasedPass;
        if (k == 0) return in.start < d.loopEnd || last;
        return in.start >= d.loopStart && (in.start < d.loopEnd || last);
    }

    void startVoice(Instance& inst, int t, int i, int pass, ma_uint64 frame, ma_uint64 nowFrame) {
        const AudioEventDesc& d = *inst.desc;
        const AudioInstrument& in = d.tracks[static_cast<size_t>(t)].instruments[static_cast<size_t>(i)];
        const int pick = pickSound(inst.event, inst.owner, t, i, in);
        if (pick < 0) return;
        AssetDatabase* assets = activeAssets();
        const AssetId sourceId = in.sounds[static_cast<size_t>(pick)].source;
        const AssetInfo* source = assets ? assets->find(sourceId) : nullptr;
        if (!source || source->type != AssetType::Audio) {
            if (warnedMissing.insert(sourceId).second)
                logWarn("audio: event {}: sound {} is missing", assets ? assets->displayName(inst.event) : std::string("?"), AssetDatabase::idToString(sourceId));
            return;
        }
        auto v = std::make_unique<Voice>();
        v->sound = std::make_unique<ma_sound>();
        ma_sound_config sc = ma_sound_config_init_2(&engine);
#ifdef _WIN32
        sc.pFilePathW = source->path.c_str();
#else
        const std::string file = source->path.string();
        sc.pFilePath = file.c_str();
#endif
        sc.flags = static_cast<ma_uint32>(MA_SOUND_FLAG_NO_SPATIALIZATION) | static_cast<ma_uint32>(d.stream ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE) |
                   (in.loop ? static_cast<ma_uint32>(MA_SOUND_FLAG_LOOPING) : 0u);
        sc.pInitialAttachment = reinterpret_cast<ma_node*>(inst.group.get());
        const ma_result r = ma_sound_init_ex(&engine, &sc, v->sound.get());
        if (r != MA_SUCCESS) {
            if (warnedMissing.insert(sourceId).second) logWarn("audio: cannot play {}: {}", source->relative, ma_result_description(r));
            return;
        }
        v->track = t;
        v->pass = pass;
        v->gain = dbToGain(in.volumeDb - random01() * in.volumeRandomDb);
        v->pitch = semitonesToPitch(in.pitchSemitones + (random01() * 2.0f - 1.0f) * in.pitchRandomSemitones);
        v->startFrame = std::max(frame, nowFrame);
        ma_sound_set_start_time_in_pcm_frames(v->sound.get(), v->startFrame);
        if (in.fadeIn > 0.0f) {
            ma_sound_set_fade_start_in_pcm_frames(v->sound.get(), 0.0f, 1.0f, frames(in.fadeIn), v->startFrame);
            v->fadeInEnd = v->startFrame + frames(in.fadeIn);
        }
        // where it ends: its length, and the end of the loop pass when the playhead will jump back
        ma_uint64 stop = 0;
        if (in.length > 0.0f) {
            v->lengthStop = frame + frames(in.length);
            stop = v->lengthStop;
        }
        if (d.loopRegion && pass < inst.releasedPass && in.start < d.loopEnd && (in.length <= 0.0f || in.end() > d.loopEnd)) {
            const ma_uint64 cut = inst.baseFrame + frames(linearTime(d, d.loopEnd, pass));
            if (!stop || cut < stop) {
                stop = cut;
                v->loopCut = true;
            }
        }
        if (stop) {
            const ma_uint64 fade = v->loopCut ? frames(0.005) : std::min(frames(in.fadeOut), stop - std::min(stop, v->startFrame));
            if (v->fadeInEnd > nowFrame) {  // one fade at a time in miniaudio: the fade-out is scheduled when the fade-in is over
                v->pendingStop = stop;
                v->pendingFadeFrames = fade;
            } else {
                ma_sound_set_stop_time_with_fade_in_pcm_frames(v->sound.get(), stop, fade);
            }
        }
        applyVoice(inst, *v);
        ma_sound_start(v->sound.get());
        inst.voices.push_back(std::move(v));
    }

    void applyVoice(const Instance& inst, Voice& v) {
        const AudioTrack& track = inst.desc->tracks[static_cast<size_t>(v.track)];
        float db = track.volumeDb, semitones = 0.0f;
        for (const AutomationCurve& c : track.automation) {
            const float y = c.evaluate(paramValue(inst, c.parameter));
            if (c.target == AutomationTarget::Volume) db += y;
            else semitones += y;
        }
        ma_sound_set_volume(v.sound.get(), track.mute ? 0.0f : dbToGain(db) * v.gain);
        ma_sound_set_pitch(v.sound.get(), semitonesToPitch(semitones) * v.pitch);
    }

    // Starts what the playhead reaches soon; returns true while anything is still to come.
    bool schedule(Instance& inst, ma_uint64 nowFrame) {
        const AudioEventDesc& d = *inst.desc;
        const ma_uint64 horizon = nowFrame + frames(kLookahead);
        const double tau = nowFrame >= inst.baseFrame ? static_cast<double>(nowFrame - inst.baseFrame) / rate : 0.0;
        const int current = timelineAt(d, tau, inst.releasedPass).first;
        const int lastPass = !d.loopRegion ? 0 : std::min(current + 1, inst.releasedPass);
        bool pending = d.loopRegion && inst.releasedPass == INT_MAX;  // looping: always more to come
        for (int k = current; k <= lastPass; ++k) {
            for (size_t t = 0; t < d.tracks.size(); ++t) {
                const AudioTrack& track = d.tracks[t];
                for (size_t i = 0; i < track.instruments.size(); ++i) {
                    const AudioInstrument& in = track.instruments[i];
                    int& done = inst.triggeredPass[t][i];
                    if (done >= k || !eligible(d, in, k, inst.releasedPass)) continue;
                    const ma_uint64 frame = inst.baseFrame + frames(linearTime(d, in.start, k));
                    if (frame > horizon) {
                        pending = true;
                        continue;
                    }
                    done = k;
                    if (track.mute || in.sounds.empty()) continue;
                    if (!in.conditionParameter.empty()) {
                        const float v = paramValue(inst, in.conditionParameter);
                        if (v < in.conditionMin || v > in.conditionMax) continue;
                    }
                    if (in.probability < 1.0f && random01() >= in.probability) continue;
                    startVoice(inst, static_cast<int>(t), static_cast<int>(i), k, frame, nowFrame);
                }
            }
        }
        return pending;
    }

    void pushParams(Instance& inst) {
        if (!inst.voice) return;
        const auto it = listeners.find(inst.owner);
        const Listener l = it != listeners.end() ? it->second : Listener{};
        const AudioEventDesc& d = *inst.desc;
        SpatialParams p;
        p.source = inst.position;
        p.sourceForward = inst.forward;
        p.listener = l.position;
        p.listenerForward = l.forward;
        p.listenerUp = l.up;
        p.distanceGain = distanceGain(d.rolloff, std::sqrt(distanceSq(inst.position, l.position)), d.minDistance, d.maxDistance);
        p.spatialBlend = d.spatialBlend;
        p.hrtf = d.hrtf;
        p.airAbsorption = d.airAbsorption;
        p.occlusion = d.occlusion;
        p.reverb = d.reverb;
        if (inst.voice->voice) inst.voice->voice->update(p);
        inst.voice->write(p);
    }

    void applyInstance(Instance& inst) {
        if (!inst.group) return;
        const float gain = inst.muted ? 0.0f : inst.baseGain * inst.userGain;
        if (gain != inst.appliedGain) {
            ma_sound_group_set_volume(inst.group.get(), gain);
            inst.appliedGain = gain;
        }
        const float pitch = inst.basePitch * inst.userPitch;
        if (pitch != inst.appliedPitch) {
            ma_sound_group_set_pitch(inst.group.get(), pitch);
            inst.appliedPitch = pitch;
        }
    }

    // One instance, every frame. False when it is over.
    bool updateInstance(Instance& inst, ma_uint64 nowFrame, float dt, double wall) {
        const bool ringing = inst.voice && inst.voice->voice && inst.voice->voice->ringing();  // a reverb tail
        if (inst.stopping) return wall < inst.stopAt || ringing;
        for (auto& [name, p] : inst.params) p.step(dt);
        const bool pending = schedule(inst, nowFrame);
        bool alive = false;
        for (auto& v : inst.voices) {
            if (!v->sound) continue;
            if (v->pendingStop && nowFrame >= v->fadeInEnd) {
                ma_sound_set_stop_time_with_fade_in_pcm_frames(v->sound.get(), v->pendingStop, v->pendingFadeFrames);
                v->pendingStop = 0;
            }
            if (!ma_sound_is_playing(v->sound.get()) && nowFrame >= v->startFrame) {
                destroyVoice(*v);
                continue;
            }
            applyVoice(inst, *v);
            alive = true;
        }
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return !v->sound; });
        if (inst.positioned) pushParams(inst);
        applyInstance(inst);
        return alive || pending || ringing;
    }
};

AudioEngine& AudioEngine::instance() {
    // Never destroyed: a device thread must not be joined while the process unloads libraries.
    static AudioEngine* engine = new AudioEngine();
    return *engine;
}

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() = default;

bool AudioEngine::running() const { return impl_->running; }

bool AudioEngine::start(const StartOptions& options, std::string* error) {
    shutdown();
    Impl& m = *impl_;
    m.audioDir = options.audioDir;
    if (m.audioDir.empty())
        if (AssetDatabase* assets = activeAssets()) m.audioDir = assets->audioDir();
    m.settings = AudioProjectSettings{};
    nlohmann::json j;
    std::error_code ec;
    if (!m.audioDir.empty() && fs::exists(m.audioDir / "audio.project.json", ec)) {
        std::string readError;
        if (readJsonFile(m.audioDir / "audio.project.json", j, &readError)) m.settings = AudioProjectSettings::fromJson(j);
        else logWarn("audio: {}", readError);
    }

    ma_engine_config config = ma_engine_config_init();
    config.channels = 2;
    config.sampleRate = m.settings.sampleRate;
    config.periodSizeInFrames = m.settings.frameSize;
    config.listenerCount = 1;
    config.noDevice = options.noDevice ? MA_TRUE : MA_FALSE;
    const ma_result r = ma_engine_init(&config, &m.engine);
    if (r != MA_SUCCESS) {
        const std::string why = std::string("cannot open the audio device (") + ma_result_description(r) + ")";
        if (error) *error = why;
        logWarn("audio: {}: the game stays silent", why);
        return false;
    }
    m.running = true;
    m.noDevice = options.noDevice;
    if (m.muted) ma_engine_set_volume(&m.engine, 0.0f);
    m.rate = ma_engine_get_sample_rate(&m.engine);
    m.device = "-";
    if (!options.noDevice)
        if (ma_device* d = ma_engine_get_device(&m.engine)) m.device = d->playback.name;
    m.lastUpdate = m.clock();
    m.loadMixer();
    m.loadGlobals();
    m.startSpatializer();
    logInfo("audio: {} Hz, blocks of {} samples, device '{}'", m.rate, m.settings.frameSize, m.device);
    return true;
}

void AudioEngine::setMuted(bool muted) {
    Impl& m = *impl_;
    if (m.muted == muted) return;
    m.muted = muted;
    if (m.running) ma_engine_set_volume(&m.engine, muted ? 0.0f : 1.0f);
}

bool AudioEngine::muted() const { return impl_->muted; }

void AudioEngine::shutdown() {
    Impl& m = *impl_;
    if (!m.running) return;
    m.destroyAll();
    m.stopSpatializer();
    for (auto it = m.buses.rbegin(); it != m.buses.rend(); ++it) m.destroyBus(**it);  // children before Master
    m.buses.clear();
    ma_engine_uninit(&m.engine);
    m.running = false;
    m.events.clear();
    m.playlists.clear();
    m.lastPlayed.clear();
    m.warnedMissing.clear();
    m.snapshots.clear();
}

void AudioEngine::spatializerChanged() {
    Impl& m = *impl_;
    if (!m.running) return;
    m.destroyAll();  // their voices belong to the old spatializer
    m.stopSpatializer();
    m.startSpatializer();
}

namespace {
// A missing device is not retried every frame.
bool ensureRunning(AudioEngine& engine) {
    if (engine.running()) return true;
    static double lastTry = -1e9;
    if (now() - lastTry < 5.0) return false;
    lastTry = now();
    return engine.start();
}
}  // namespace

InstanceId AudioEngine::play(AssetId eventId, const PlayParams& params) {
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
    if (!desc || !ensureRunning(*this)) return 0;
    const AudioEventDesc& d = *desc;
    if (d.allSounds().empty()) return 0;
    const double t = m.clock();
    // cooldown and voice limits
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
    if (static_cast<int>(m.instances.size()) >= m.settings.maxVoices) return 0;

    auto inst = std::make_unique<Instance>();
    inst->id = m.nextId++;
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
    inst->muted = m.focus && params.owner != m.focus && m.worlds.count(params.owner);
    for (const AudioTrack& track : d.tracks) inst->triggeredPass.emplace_back(track.instruments.size(), -1);
    for (const AudioParameterDesc& p : d.parameters) {
        Param& v = inst->params[p.name];
        v.min = p.min;
        v.max = p.max;
        v.seekSpeed = p.seekSpeed;
        v.current = v.target = p.defaultValue;
    }
    for (const auto& [name, value] : params.parameters)
        if (auto it = inst->params.find(name); it != inst->params.end()) it->second.current = it->second.target = std::clamp(value, it->second.min, it->second.max);

    Bus* bus = m.findBus(d.bus);
    if (!bus) {
        logWarn("audio: bus '{}' is not in Mixer.json: the event plays on Master", d.bus);
        bus = m.findBus("");
    }
    ma_node* busNode = bus && bus->group ? reinterpret_cast<ma_node*>(bus->group.get()) : ma_engine_get_endpoint(&m.engine);

    // the instance's group: what its instruments play into
    inst->group = std::make_unique<ma_sound_group>();
    ma_sound_group_config gc = ma_sound_group_config_init_2(&m.engine);
    gc.flags = MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT;
    if (ma_sound_group_init_ex(&m.engine, &gc, inst->group.get()) != MA_SUCCESS) return 0;
    if (inst->positioned) {
        inst->voice = std::make_unique<VoiceState>();
        if (m.startedSpatializer) inst->voice->voice = m.startedSpatializer->createVoice(2);
        if (!inst->voice->voice) inst->voice->voice = createPannerVoice(2);
        inst->node = std::make_unique<VoiceNode>();
        inst->node->state = inst->voice.get();
        ma_node_config nc = ma_node_config_init();
        const ma_uint32 inChannels = 2, outChannels = 2;
        nc.vtable = &g_voiceNodeVtable;
        nc.pInputChannels = &inChannels;
        nc.pOutputChannels = &outChannels;
        if (ma_node_init(ma_engine_get_node_graph(&m.engine), &nc, nullptr, &inst->node->base) != MA_SUCCESS) {
            inst->node.reset();
            m.destroy(*inst);
            return 0;
        }
        m.pushParams(*inst);
        inst->voice->audio = inst->voice->shared;  // the first block already has the right position
        ma_node_attach_output_bus(&inst->node->base, 0, busNode, 0);
        ma_node_attach_output_bus(inst->group.get(), 0, &inst->node->base, 0);
    } else {
        ma_node_attach_output_bus(inst->group.get(), 0, busNode, 0);
    }
    m.applyInstance(*inst);
    if (d.fadeIn > 0.0f) ma_sound_group_set_fade_in_milliseconds(inst->group.get(), 0.0f, 1.0f, static_cast<ma_uint64>(d.fadeIn * 1000.0f));
    const ma_uint64 nowFrame = m.engineTime();
    inst->baseFrame = nowFrame;
    m.schedule(*inst, nowFrame);  // what starts at 0 s starts now
    const InstanceId id = inst->id;
    m.instances.emplace(id, std::move(inst));
    return id;
}

void AudioEngine::stop(InstanceId id, bool immediate) {
    Impl& m = *impl_;
    auto it = m.instances.find(id);
    if (it == m.instances.end()) return;
    Instance& inst = *it->second;
    const float fade = inst.desc ? inst.desc->fadeOut : 0.0f;
    if (immediate || fade <= 0.0f || !inst.group) {
        m.destroy(inst);
        m.instances.erase(it);
        return;
    }
    if (!inst.stopping) {
        inst.stopping = true;
        inst.stopAt = m.clock() + fade + 0.02;
        ma_sound_group_set_fade_in_milliseconds(inst.group.get(), -1.0f, 0.0f, static_cast<ma_uint64>(fade * 1000.0f));
    }
}

void AudioEngine::stopOwner(Owner owner, bool immediate) {
    std::vector<InstanceId> ids;
    for (auto& [id, inst] : impl_->instances)
        if (inst->owner == owner) ids.push_back(id);
    for (InstanceId id : ids) stop(id, immediate);
    if (immediate) impl_->listeners.erase(owner);
}

void AudioEngine::stopAll(bool immediate) {
    std::vector<InstanceId> ids;
    for (auto& [id, inst] : impl_->instances) ids.push_back(id);
    for (InstanceId id : ids) stop(id, immediate);
}

bool AudioEngine::playing(InstanceId id) const {
    auto it = impl_->instances.find(id);
    return it != impl_->instances.end() && !it->second->stopping;
}

void AudioEngine::setPosition(InstanceId id, Vec3 position, Vec3 forward) {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->position = position;
    it->second->forward = forward;
}

void AudioEngine::setVolume(InstanceId id, float volume) {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->userGain = std::max(0.0f, volume);
    impl_->applyInstance(*it->second);
}

void AudioEngine::setPitch(InstanceId id, float pitch) {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    it->second->userPitch = std::max(0.01f, pitch);
    impl_->applyInstance(*it->second);
}

void AudioEngine::release(InstanceId id) {
    Impl& m = *impl_;
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return;
    Instance& inst = *it->second;
    const AudioEventDesc& d = *inst.desc;
    const ma_uint64 nowFrame = m.engineTime();
    if (d.loopRegion && inst.releasedPass == INT_MAX) {
        const double tau = nowFrame >= inst.baseFrame ? static_cast<double>(nowFrame - inst.baseFrame) / m.rate : 0.0;
        inst.releasedPass = Impl::timelineAt(d, tau, INT_MAX).first;
        // what was scheduled for the next pass will not play; what this pass cut at loopEnd plays on
        for (auto& v : inst.voices) {
            if (!v->sound) continue;
            if (v->pass > inst.releasedPass && v->startFrame > nowFrame) {
                m.destroyVoice(*v);
                continue;
            }
            if (v->loopCut) {
                ma_sound_reset_stop_time_and_fade(v->sound.get());
                if (v->lengthStop) ma_sound_set_stop_time_in_pcm_frames(v->sound.get(), v->lengthStop);
                v->loopCut = false;
            }
        }
        std::erase_if(inst.voices, [](const std::unique_ptr<Voice>& v) { return !v->sound; });
        for (auto& passes : inst.triggeredPass)
            for (int& p : passes) p = std::min(p, inst.releasedPass);
    }
    for (auto& v : inst.voices)
        if (v->sound) ma_sound_set_looping(v->sound.get(), MA_FALSE);
}

void AudioEngine::setParameter(InstanceId id, std::string_view name, float value, bool immediate) {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return;
    auto p = it->second->params.find(std::string(name));
    if (p == it->second->params.end()) {  // not the event's own: a global one
        setGlobalParameter(name, value, immediate);
        return;
    }
    p->second.target = std::clamp(value, p->second.min, p->second.max);
    if (immediate) p->second.current = p->second.target;
}

float AudioEngine::parameter(InstanceId id, std::string_view name) const {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end()) return globalParameter(name);
    return impl_->paramValue(*it->second, std::string(name));
}

void AudioEngine::setGlobalParameter(std::string_view name, float value, bool immediate) {
    auto [it, added] = impl_->globals.try_emplace(std::string(name));
    Param& p = it->second;
    if (added) {  // not declared in audio.project.json: no range
        p.min = -1e9f;
        p.max = 1e9f;
    }
    p.target = std::clamp(value, p.min, p.max);
    if (immediate || added) p.current = p.target;
}

float AudioEngine::globalParameter(std::string_view name) const {
    auto it = impl_->globals.find(std::string(name));
    return it != impl_->globals.end() ? it->second.current : 0.0f;
}

float AudioEngine::timelinePosition(InstanceId id) const {
    Impl& m = *impl_;
    auto it = m.instances.find(id);
    if (it == m.instances.end() || !m.running) return -1.0f;
    const Instance& inst = *it->second;
    const ma_uint64 nowFrame = m.engineTime();
    const double tau = nowFrame >= inst.baseFrame ? static_cast<double>(nowFrame - inst.baseFrame) / m.rate : 0.0;
    return static_cast<float>(Impl::timelineAt(*inst.desc, tau, inst.releasedPass).second);
}

void AudioEngine::startSnapshot(std::string_view name, float intensity) {
    Impl& m = *impl_;
    if (!m.running) start();
    if (!m.mixer.findSnapshot(std::string(name))) {
        logWarn("audio: no snapshot '{}' in Mixer.json", std::string(name));
        return;
    }
    m.snapshots[std::string(name)].target = std::clamp(intensity, 0.0f, 1.0f);
}

void AudioEngine::stopSnapshot(std::string_view name) {
    auto it = impl_->snapshots.find(std::string(name));
    if (it != impl_->snapshots.end()) it->second.target = 0.0f;
}

float AudioEngine::snapshotIntensity(std::string_view name) const {
    auto it = impl_->snapshots.find(std::string(name));
    return it != impl_->snapshots.end() ? it->second.current : 0.0f;
}

void AudioEngine::setListener(Owner owner, const Listener& listener) { impl_->listeners[owner] = listener; }

void AudioEngine::setFocus(Owner owner) {
    Impl& m = *impl_;
    if (m.focus == owner) return;
    m.focus = owner;
    for (auto& [id, inst] : m.instances) {
        inst->muted = m.focus && inst->owner != m.focus && m.worlds.count(inst->owner);
        m.applyInstance(*inst);
    }
}

void AudioEngine::addWorld(Owner owner) { impl_->worlds.insert(owner); }
void AudioEngine::removeWorld(Owner owner) {
    impl_->worlds.erase(owner);
    impl_->geometry.erase(owner);
}

Owner AudioEngine::focus() const { return impl_->focus; }

void AudioEngine::setBusVolume(std::string_view name, float volume) {
    Impl& m = *impl_;
    if (!m.running) start();
    Bus* bus = m.findBus(name);
    if (!bus) {
        logWarn("audio: no bus '{}' in Mixer.json", std::string(name));
        return;
    }
    bus->userGain = std::max(0.0f, volume);
    m.applyMixer();
}

float AudioEngine::busVolume(std::string_view name) const {
    Bus* bus = impl_->findBus(name);
    return bus ? bus->userGain : 1.0f;
}

std::vector<std::string> AudioEngine::buses() const {
    std::vector<std::string> out;
    for (const auto& b : impl_->buses) out.push_back(b->name);
    return out;
}

void AudioEngine::update() {
    Impl& m = *impl_;
    if (!m.running) return;
    const double wall = m.clock();
    const float dt = static_cast<float>(std::clamp(wall - m.lastUpdate, 0.0, 0.25));
    m.lastUpdate = wall;
    for (auto& [name, g] : m.globals) g.step(dt);
    // snapshots fade in / out
    bool mixerChanged = false;
    for (auto it = m.snapshots.begin(); it != m.snapshots.end();) {
        ActiveSnapshot& s = it->second;
        const SnapshotDesc* desc = m.mixer.findSnapshot(it->first);
        if (s.current != s.target) {
            const float fade = desc ? (s.target > s.current ? desc->fadeIn : desc->fadeOut) : 0.0f;
            const float step = fade > 0.0f ? dt / fade : 1.0f;
            s.current = s.target > s.current ? std::min(s.target, s.current + step) : std::max(s.target, s.current - step);
            mixerChanged = true;
        }
        if (s.current <= 0.0f && s.target <= 0.0f) it = m.snapshots.erase(it);
        else ++it;
    }
    if (mixerChanged) m.applyMixer();
    // instances: the timeline, finished ones go (the spatializer's voices get their update() here)
    const ma_uint64 nowFrame = m.engineTime();
    std::vector<InstanceId> done;
    for (auto& [id, inst] : m.instances)
        if (!m.updateInstance(*inst, nowFrame, dt, wall)) done.push_back(id);
    for (InstanceId id : done) {
        auto it = m.instances.find(id);
        m.destroy(*it->second);
        m.instances.erase(it);
    }
    // acoustics: the geometry and the listener of the world heard (the focus, else the first world)
    if (Spatializer* sp = m.startedSpatializer) {
        const Owner heard = m.focus ? m.focus : (m.worlds.empty() ? nullptr : *m.worlds.begin());
        const auto g = m.geometry.find(heard);
        const uint64_t hash = g != m.geometry.end() ? g->second.hash : 0;
        if (heard != m.appliedGeometryOwner || hash != m.appliedGeometryHash) {
            sp->setGeometry(g != m.geometry.end() ? g->second.boxes : std::vector<AcousticBox>{});
            m.appliedGeometryOwner = heard;
            m.appliedGeometryHash = hash;
        }
        const auto l = m.listeners.find(heard);
        const Listener listener = l != m.listeners.end() ? l->second : Listener{};
        sp->update(AcousticListener{listener.position, listener.forward, listener.up});
    }
}

void AudioEngine::setGeometry(Owner world, const std::vector<AcousticBox>& boxes) {
    Impl& m = *impl_;
    if (boxes.empty()) {
        m.geometry.erase(world);
        return;
    }
    uint64_t hash = 1469598103934665603ull;  // FNV-1a over the boxes
    auto mix = [&](const void* data, size_t size) {
        for (size_t i = 0; i < size; ++i) hash = (hash ^ static_cast<const uint8_t*>(data)[i]) * 1099511628211ull;
    };
    for (const AcousticBox& b : boxes) {
        mix(&b.center, sizeof(Vec3));
        mix(b.axes, sizeof(b.axes));
        mix(&b.material, sizeof(b.material));
    }
    Impl::Geometry& g = m.geometry[world];
    if (g.hash == hash && g.boxes.size() == boxes.size()) return;
    g.hash = hash;
    g.boxes = boxes;
}

std::shared_ptr<const AudioEventDesc> AudioEngine::event(AssetId id) { return impl_->event(id); }

float AudioEngine::soundLength(AssetId sound) {
    AssetDatabase* assets = activeAssets();
    const AssetInfo* info = assets ? assets->find(sound) : nullptr;
    if (!info || info->type != AssetType::Audio) return 0.0f;
    std::error_code ec;
    const auto stamp = fs::last_write_time(info->path, ec);
    auto it = impl_->soundLengths.find(sound);
    if (it != impl_->soundLengths.end() && it->second.first == stamp) return it->second.second;
    float seconds = 0.0f;
    ma_decoder decoder;
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 0, 0);
#ifdef _WIN32
    const ma_result r = ma_decoder_init_file_w(info->path.c_str(), &dc, &decoder);
#else
    const ma_result r = ma_decoder_init_file(info->path.string().c_str(), &dc, &decoder);
#endif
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
    m.events.clear();
    if (!m.running) return;
    m.loadMixer();
    nlohmann::json j;
    if (!m.audioDir.empty() && readJsonFile(m.audioDir / "audio.project.json", j)) {
        m.settings.globalParameters = AudioProjectSettings::fromJson(j).globalParameters;
        m.loadGlobals();
    }
}

AudioStats AudioEngine::stats() const {
    const Impl& m = *impl_;
    AudioStats s;
    s.running = m.running;
    s.device = m.device;
    s.spatializer = m.startedSpatializer ? m.startedSpatializer->name() : "built-in panner";
    if (m.running) s.sampleRate = m.rate;
    s.frameSize = m.settings.frameSize;
    s.instances = static_cast<int>(m.instances.size());
    for (const auto& [id, inst] : m.instances) {
        s.voices3d += inst->voice ? 1 : 0;
        s.sounds += static_cast<int>(inst->voices.size());
    }
    for (const auto& [name, snap] : m.snapshots) s.snapshots.emplace_back(name, snap.current);
    if (m.startedSpatializer) s.acoustics = m.startedSpatializer->status();
    return s;
}

uint32_t AudioEngine::readFrames(float* out, uint32_t frameCount) {
    Impl& m = *impl_;
    if (!m.running || !m.noDevice) {
        std::memset(out, 0, sizeof(float) * frameCount * 2);
        return 0;
    }
    ma_uint64 read = 0;
    ma_engine_read_pcm_frames(&m.engine, out, frameCount, &read);
    return static_cast<uint32_t>(read);
}

}  // namespace me::audio
