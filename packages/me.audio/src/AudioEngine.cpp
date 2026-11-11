// The audio engine on miniaudio: one ma_engine (device + node graph), a sound group per bus, and per
// playing event an ma_sound (decoded or streamed by miniaudio's resource manager). 3D sounds go
// through a node of ours that hands their samples to a SpatialVoice (Spatializer.h):
//
//   ma_sound (source channels) -> VoiceNode (SpatialVoice: 1-2 ch -> stereo) -> bus group -> endpoint
//   ma_sound (2D: engine channels) ---------------------------------------> bus group -> endpoint
#include "me/audio/AudioEngine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <unordered_map>

#include <miniaudio.h>
#include <nlohmann/json.hpp>

#include "me/audio/Spatializer.h"
#include "me/core/Log.h"

namespace me::audio {
namespace fs = std::filesystem;

namespace {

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
    float designGain = 1.0f;  // Mixer.json
    float userGain = 1.0f;    // setBusVolume
};

struct Instance {
    InstanceId id = 0;
    AssetId event = 0;
    Owner owner = nullptr;
    std::shared_ptr<const AudioEventDesc> desc;
    std::unique_ptr<ma_sound> sound;
    std::unique_ptr<VoiceNode> node;
    std::unique_ptr<VoiceState> voice;
    bool positioned = false;
    Vec3 position, forward{0, 0, -1};
    float baseGain = 1.0f, basePitch = 1.0f;  // the event's (randomized once)
    float userGain = 1.0f, userPitch = 1.0f;
    double startedAt = 0.0;
    bool stopping = false;
    bool muted = false;  // not the focused owner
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

std::string toUtf8(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

}  // namespace

struct AudioEngine::Impl {
    bool running = false;
    bool noDevice = false;
    ma_engine engine{};
    AudioProjectSettings settings;
    fs::path audioDir;
    std::vector<Bus> buses;  // [0] = Master (no group: the engine's volume)
    std::unordered_map<InstanceId, std::unique_ptr<Instance>> instances;
    InstanceId nextId = 1;
    std::unordered_map<AssetId, CachedEvent> events;
    std::map<std::pair<AssetId, Owner>, PlaylistState> playlists;
    std::map<std::pair<AssetId, Owner>, double> lastPlayed;
    std::unordered_map<Owner, Listener> listeners;
    Owner focus = nullptr;
    Spatializer* startedSpatializer = nullptr;  // the one start() succeeded with
    bool spatializerFailed = false;
    std::mt19937 rng{std::random_device{}()};
    std::string device;

    float random01() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng); }

    Bus* findBus(std::string_view name) {
        if (name.empty() || name == "Master") return buses.empty() ? nullptr : &buses[0];
        for (Bus& b : buses)
            if (b.name == name) return &b;
        return nullptr;
    }

    void applyMaster() {
        if (running && !buses.empty()) ma_engine_set_volume(&engine, buses[0].designGain * buses[0].userGain);
    }

    void loadMixer() {
        MixerDesc mixer = MixerDesc::defaults();
        nlohmann::json j;
        std::string error;
        std::error_code ec;
        if (fs::exists(audioDir / "Mixer.json", ec)) {
            if (readJsonFile(audioDir / "Mixer.json", j, &error)) mixer = MixerDesc::fromJson(j);
            else logWarn("audio: {}", error);
        }
        if (buses.empty()) buses.push_back(Bus{"Master", nullptr, 1.0f, 1.0f});
        buses[0].designGain = dbToGain(mixer.masterVolumeDb);
        for (const BusDesc& d : mixer.buses) {
            Bus* bus = findBus(d.name);
            if (!bus) {
                Bus b;
                b.name = d.name;
                b.group = std::make_unique<ma_sound_group>();
                if (ma_sound_group_init(&engine, 0, nullptr, b.group.get()) != MA_SUCCESS) {
                    logWarn("audio: cannot create bus {}", d.name);
                    continue;
                }
                buses.push_back(std::move(b));
                bus = &buses.back();
            }
            bus->designGain = dbToGain(d.volumeDb);
            if (bus->group) ma_sound_group_set_volume(bus->group.get(), bus->designGain * bus->userGain);
        }
        applyMaster();
    }

    void startSpatializer() {
        Spatializer* s = spatializer();
        if (!running || !s || startedSpatializer == s) return;
        SpatializerSetup setup;
        setup.sampleRate = ma_engine_get_sample_rate(&engine);
        setup.frameSize = settings.frameSize;
        setup.settings = &settings.spatializer;
        setup.audioDir = toUtf8(audioDir);
        std::string error;
        if (s->start(setup, &error)) {
            startedSpatializer = s;
            spatializerFailed = false;
            logInfo("audio: 3D sound by {}", s->name());
        } else {
            spatializerFailed = true;
            logWarn("audio: {} does not work ({}): 3D sounds use the built-in panner", s->name(), error);
        }
    }

    void stopSpatializer() {
        if (startedSpatializer) startedSpatializer->stop();
        startedSpatializer = nullptr;
    }

    void destroy(Instance& inst) {
        if (inst.sound) ma_sound_uninit(inst.sound.get());  // detaches it: the audio thread no longer reads it
        if (inst.node) ma_node_uninit(&inst.node->base, nullptr);
        inst.sound.reset();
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

    // Which sound of the event plays this time (-1: none).
    int pickSound(AssetId eventId, Owner owner, const AudioEventDesc& d) {
        const int n = static_cast<int>(d.sounds.size());
        if (n == 0) return -1;
        if (n == 1) return 0;
        PlaylistState& p = playlists[{eventId, owner}];
        int pick = 0;
        switch (d.playlist) {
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
                for (const AudioEventSound& s : d.sounds) total += s.weight;
                if (total <= 0.0f) return static_cast<int>(rng() % static_cast<unsigned>(n));
                for (int tries = 0; tries < 3; ++tries) {  // avoid playing the same sound twice in a row
                    float r = random01() * total;
                    pick = n - 1;
                    for (int i = 0; i < n; ++i) {
                        r -= d.sounds[static_cast<size_t>(i)].weight;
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
        inst.voice->write(p);
    }

    void applyGain(Instance& inst) {
        if (inst.sound) ma_sound_set_volume(inst.sound.get(), inst.muted ? 0.0f : inst.baseGain * inst.userGain);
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
    m.device = "-";
    if (!options.noDevice)
        if (ma_device* d = ma_engine_get_device(&m.engine)) m.device = d->playback.name;
    m.loadMixer();
    m.startSpatializer();
    logInfo("audio: {} Hz, blocks of {} samples, device '{}'", ma_engine_get_sample_rate(&m.engine), m.settings.frameSize, m.device);
    return true;
}

void AudioEngine::shutdown() {
    Impl& m = *impl_;
    if (!m.running) return;
    m.destroyAll();
    m.stopSpatializer();
    for (Bus& b : m.buses)
        if (b.group) ma_sound_group_uninit(b.group.get());
    m.buses.clear();
    ma_engine_uninit(&m.engine);
    m.running = false;
    m.events.clear();
    m.playlists.clear();
    m.lastPlayed.clear();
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
    desc->sounds = {{sound, 1.0f}};
    desc->spatial = false;
    PlayParams p = params;
    p.positioned = false;
    return play(sound, std::move(desc), p);
}

InstanceId AudioEngine::play(AssetId eventId, std::shared_ptr<const AudioEventDesc> desc, const PlayParams& params) {
    Impl& m = *impl_;
    if (!desc || !ensureRunning(*this)) return 0;
    const AudioEventDesc& d = *desc;
    const double t = now();
    // cooldown and voice limits
    if (d.cooldown > 0.0f) {
        double& last = m.lastPlayed[{eventId, params.owner}];
        if (t - last < d.cooldown) return 0;
        last = t;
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

    const int pick = m.pickSound(eventId, params.owner, d);
    if (pick < 0) return 0;
    AssetDatabase* assets = activeAssets();
    const AssetInfo* source = assets ? assets->find(d.sounds[static_cast<size_t>(pick)].source) : nullptr;
    if (!source || source->type != AssetType::Audio) {
        logWarn("audio: event {}: sound {} is missing", assets ? assets->displayName(eventId) : std::string("?"),
                AssetDatabase::idToString(d.sounds[static_cast<size_t>(pick)].source));
        return 0;
    }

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
    inst->muted = m.focus && params.owner != m.focus;
    Bus* bus = m.findBus(d.bus);
    if (!bus) {
        logWarn("audio: bus '{}' is not in Mixer.json: the event plays on Master", d.bus);
        bus = m.findBus("");
    }
    ma_node* busNode = bus && bus->group ? reinterpret_cast<ma_node*>(bus->group.get()) : ma_engine_get_endpoint(&m.engine);

    // the sound
    auto initSound = [&](ma_uint32 channelsOut, ma_node* attachTo) -> bool {
        inst->sound = std::make_unique<ma_sound>();
        ma_sound_config sc = ma_sound_config_init_2(&m.engine);
#ifdef _WIN32
        sc.pFilePathW = source->path.c_str();
#else
        const std::string file = source->path.string();
        sc.pFilePath = file.c_str();
#endif
        sc.flags = static_cast<ma_uint32>(MA_SOUND_FLAG_NO_SPATIALIZATION) | static_cast<ma_uint32>(d.stream ? MA_SOUND_FLAG_STREAM : MA_SOUND_FLAG_DECODE) |
                   (d.loop ? static_cast<ma_uint32>(MA_SOUND_FLAG_LOOPING) : 0u);
        if (!attachTo) sc.flags |= MA_SOUND_FLAG_NO_DEFAULT_ATTACHMENT;
        sc.pInitialAttachment = attachTo;
        sc.channelsOut = channelsOut;
        const ma_result r = ma_sound_init_ex(&m.engine, &sc, inst->sound.get());
        if (r != MA_SUCCESS) {
            logWarn("audio: cannot play {}: {}", source->relative, ma_result_description(r));
            inst->sound.reset();
            return false;
        }
        return true;
    };
    if (!inst->positioned) {
        if (!initSound(0, busNode)) return 0;  // 2D: miniaudio mixes the file's channels to stereo
    } else {
        if (!initSound(MA_SOUND_SOURCE_CHANNEL_COUNT, nullptr)) return 0;
        ma_uint32 channels = 0;
        ma_sound_get_data_format(inst->sound.get(), nullptr, &channels, nullptr, nullptr, 0);
        if (channels > 2 || channels == 0) {  // surround files are mixed down to stereo first
            ma_sound_uninit(inst->sound.get());
            if (!initSound(2, nullptr)) return 0;
            channels = 2;
        }
        inst->voice = std::make_unique<VoiceState>();
        if (m.startedSpatializer) inst->voice->voice = m.startedSpatializer->createVoice(channels);
        if (!inst->voice->voice) inst->voice->voice = createPannerVoice(channels);
        inst->node = std::make_unique<VoiceNode>();
        inst->node->state = inst->voice.get();
        ma_node_config nc = ma_node_config_init();
        const ma_uint32 inChannels = channels, outChannels = 2;
        nc.vtable = &g_voiceNodeVtable;
        nc.pInputChannels = &inChannels;
        nc.pOutputChannels = &outChannels;
        if (ma_node_init(ma_engine_get_node_graph(&m.engine), &nc, nullptr, &inst->node->base) != MA_SUCCESS) {
            m.destroy(*inst);
            return 0;
        }
        m.pushParams(*inst);
        inst->voice->audio = inst->voice->shared;  // the first block already has the right position
        ma_node_attach_output_bus(&inst->node->base, 0, busNode, 0);
        ma_node_attach_output_bus(inst->sound.get(), 0, &inst->node->base, 0);
    }
    ma_sound_set_pitch(inst->sound.get(), inst->basePitch * inst->userPitch);
    m.applyGain(*inst);
    if (d.fadeIn > 0.0f) ma_sound_set_fade_in_milliseconds(inst->sound.get(), 0.0f, 1.0f, static_cast<ma_uint64>(d.fadeIn * 1000.0f));
    ma_sound_start(inst->sound.get());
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
    if (immediate || fade <= 0.0f || !inst.sound) {
        m.destroy(inst);
        m.instances.erase(it);
        return;
    }
    if (!inst.stopping) {
        inst.stopping = true;
        ma_sound_stop_with_fade_in_milliseconds(inst.sound.get(), static_cast<ma_uint64>(fade * 1000.0f));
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
    impl_->applyGain(*it->second);
}

void AudioEngine::setPitch(InstanceId id, float pitch) {
    auto it = impl_->instances.find(id);
    if (it == impl_->instances.end() || !it->second->sound) return;
    it->second->userPitch = std::max(0.01f, pitch);
    ma_sound_set_pitch(it->second->sound.get(), it->second->basePitch * it->second->userPitch);
}

void AudioEngine::release(InstanceId id) {
    auto it = impl_->instances.find(id);
    if (it != impl_->instances.end() && it->second->sound) ma_sound_set_looping(it->second->sound.get(), MA_FALSE);
}

void AudioEngine::setListener(Owner owner, const Listener& listener) { impl_->listeners[owner] = listener; }

void AudioEngine::setFocus(Owner owner) {
    Impl& m = *impl_;
    if (m.focus == owner) return;
    m.focus = owner;
    for (auto& [id, inst] : m.instances) {
        inst->muted = m.focus && inst->owner != m.focus;
        m.applyGain(*inst);
    }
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
    if (bus->group) ma_sound_group_set_volume(bus->group.get(), bus->designGain * bus->userGain);
    else m.applyMaster();
}

float AudioEngine::busVolume(std::string_view name) const {
    Bus* bus = impl_->findBus(name);
    return bus ? bus->userGain : 1.0f;
}

std::vector<std::string> AudioEngine::buses() const {
    std::vector<std::string> out;
    for (const Bus& b : impl_->buses) out.push_back(b.name);
    return out;
}

void AudioEngine::update() {
    Impl& m = *impl_;
    if (!m.running) return;
    std::vector<InstanceId> done;
    for (auto& [id, inst] : m.instances) {
        if (!inst->sound) {
            done.push_back(id);
            continue;
        }
        // finished: played to its end, or its fade-out is over
        if (!ma_sound_is_playing(inst->sound.get()) && (inst->stopping || ma_sound_at_end(inst->sound.get()))) {
            done.push_back(id);
            continue;
        }
        if (inst->positioned) m.pushParams(*inst);
    }
    for (InstanceId id : done) {
        auto it = m.instances.find(id);
        m.destroy(*it->second);
        m.instances.erase(it);
    }
}

std::shared_ptr<const AudioEventDesc> AudioEngine::event(AssetId id) { return impl_->event(id); }

void AudioEngine::reloadProject() {
    Impl& m = *impl_;
    m.events.clear();
    if (m.running) m.loadMixer();
}

AudioStats AudioEngine::stats() const {
    const Impl& m = *impl_;
    AudioStats s;
    s.running = m.running;
    s.device = m.device;
    s.spatializer = m.startedSpatializer ? m.startedSpatializer->name() : "built-in panner";
    if (m.running) s.sampleRate = ma_engine_get_sample_rate(&m.engine);
    s.frameSize = m.settings.frameSize;
    s.instances = static_cast<int>(m.instances.size());
    for (const auto& [id, inst] : m.instances) s.voices3d += inst->voice ? 1 : 0;
    return s;
}

uint32_t AudioEngine::readFrames(float* out, uint32_t frames) {
    Impl& m = *impl_;
    if (!m.running || !m.noDevice) {
        std::memset(out, 0, sizeof(float) * frames * 2);
        return 0;
    }
    ma_uint64 read = 0;
    ma_engine_read_pcm_frames(&m.engine, out, frames, &read);
    return static_cast<uint32_t>(read);
}

}  // namespace me::audio
