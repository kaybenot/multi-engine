#pragma once
// A chain of effects as it runs: the plugins of a clip's, a track's, an event's or a bus's chain
// (me/audio/Plugin.h), in order or wired as a graph (me/audio/ChainGraph.h: branches that split and mix, lined up for
// their latency), with their parameters ramped per block, bypass with a short crossfade, elements whose plugin is missing
// (they pass the sound through), protection from a plugin that outputs NaN or infinity (it is replaced by its input
// and reported once), and the two elements the engine places itself: the fader (the event's volume and fades, from
// a gain curve the owner computes) and the spatializer (a plugin with kPluginSpatial: 1 or 2 channels in, stereo
// out).
//
// Threads: made, prepared and changed on the control thread; process() on the audio thread. Values reach the
// audio thread through a buffer guarded by a flag the audio thread only tries (it keeps the previous block's
// values while a write is in progress), as BusStrip's parameters did. A change of the chain's shape (elements
// added, removed, moved, another plugin) makes a new EffectChain; its owner crossfades from the old one.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"

namespace me::audio {

// The audio thread measures what events, tracks and effects cost while this is on (AudioEngine::costs() turns it on
// and it goes off again when nobody asks for a while): a clock read around each part of a block.
inline std::atomic<bool> g_audioCosts{false};
inline uint64_t audioClockNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

class EffectChain {
public:
    struct Element;  // one effect as it runs

    struct Setup {
        uint32_t sampleRate = 48000;
        uint32_t maxFrames = 4096;
        uint32_t channels = 2;    // in
        uint32_t outChannels = 0; // out: 0 = what the last element gives (a track's chain hands the mix on in the mix's channels)
        bool fader = false;       // an implicit fader before the first element when the chain has none
        // the spatial plugin of an implicit spatializer after the last element (an event with 3D and no explicit
        // spatializer); empty: none
        std::string spatialPlugin;
        // a spatializer element (explicit or implicit) uses this plugin instead of its own (the engine's choice
        // within the budget of spatial voices); empty: its own
        std::string spatialOverride;
        // an element's `sidechain` as the index of a track of the event (chains of events); null or -1: not a track
        int (*trackOf)(const std::string& id, const void* user) = nullptr;
        const void* trackUser = nullptr;
    };

    EffectChain(const std::vector<EffectElement>& elements, const Setup& setup);
    ~EffectChain();
    EffectChain(const EffectChain&) = delete;
    EffectChain& operator=(const EffectChain&) = delete;

    // The plugins of `elements` in order (ids and plugin ids): whether setValues() is enough.
    bool sameShape(const std::vector<EffectElement>& elements) const;
    static std::string signature(const std::vector<EffectElement>& elements);
    // New parameter values and bypass of a chain of the same shape (control thread).
    void setValues(const std::vector<EffectElement>& elements);
    // One parameter now (snapshots, modulation): element index, parameter index (control thread).
    void setParam(int element, int param, float value);
    // Audio thread: a parameter's modulation for this block, an offset in `unit` on top of its value (applied and
    // clamped to [min, max]; the parameter ramps to it over the block, without its smoothing). clearMods() takes
    // every modulation off (a new set of modulations).
    void setMod(int element, int param, float offset, ModUnit unit, float min, float max);
    void clearMods();
    // Audio thread: the notes of this block for its instrument (an element of kind Instrument, which writes its
    // output instead of processing its input); valid until process() returns.
    void setNotes(const NoteEvent* notes, uint32_t count) {
        notes_ = notes;
        noteCount_ = count;
    }
    bool instrument() const { return instrument_; }
    // Audio thread: the gain of the instrument's output in this block (from .. to, a straight line): the track's
    // volume, automation, mute and layer, applied before the track's effects.
    void setInstrumentGain(float from, float to) {
        instGainFrom_ = from;
        instGainTo_ = to;
    }
    int find(const std::string& elementId) const;
    int count() const;
    const PluginInfo* info(int element) const;  // null for a missing plugin or the fader

    uint32_t channels() const { return channels_; }        // in
    uint32_t outChannels() const { return outChannels_; }  // after the last element
    bool spatial() const;          // it has a spatializer
    AudioEffect* spatialEffect();  // the spatializer's plugin (main-thread updates), or null
    bool hasFader() const;
    // The longest tail of its elements, and its latency (frames).
    uint32_t tailFrames() const { return tail_; }
    uint32_t latencyFrames() const { return latency_; }
    bool ringing() const;  // an element says it still sounds (a spatializer's room reverb)
    bool needsSidechain(int element) const;
    // The track of the event that keys an element (-1: none).
    int keyTrack(int element) const;
    // Any thread: an element's readout (gain reduction ...).
    float readout(int element, int index) const;
    // Any thread: nanoseconds the element's processing took since the last call (measured while g_audioCosts is on).
    uint64_t takeCost(int element);
    const std::string& elementId(int element) const;
    // Any thread: the index of an element that went faulty since the last call (-1: none).
    int takeFault();
    void reset();  // control thread: forget what sounded
    // Audio thread: when the chain is only the fader and one effect that processes interleaved buffers (a 3D event
    // without effects: fader + spatializer), runs it without the planar copies; false when it cannot (the caller
    // then calls process()). `io` already has the fader's gain applied.
    bool direct() const { return !graph_ && elements_.size() == 2; }
    bool processDirect(const float* io, float* out, uint32_t frames, const SpatialParams* spatial);

    // Audio thread. `io`: interleaved, channels() in; out: interleaved, outChannels() (may be `io` when they are
    // the same). `fader`: the fader's gain per frame (null: 1). `sidechain[i]`: the key input (interleaved
    // stereo) of element i, null when nothing is routed to it. `spatial`: the 3D view of this block.
    void process(const float* io, float* out, uint32_t frames, const float* fader = nullptr, const float* const* sidechain = nullptr,
                 const SpatialParams* spatial = nullptr, const Transport* transport = nullptr, uint32_t keyChannels = 2);

private:
    // One input of an element of a graph (or of its output): whose sound, how loud, how much later so that it lines up
    // with the inputs that took longer.
    struct Link {
        int from = -1;              // an element, -1: the chain's input
        std::string to;             // the element of the description it is read from, and which of its links
        int index = -1;
        size_t value = 0;           // its gain in the values
        float now = 1.0f;           // audio thread: where the gain is
        uint32_t delay = 0, at = 0; // frames, the position in `line`
        std::vector<float> line;    // planar, 2 x delay
    };
    void copyValues(const std::vector<EffectElement>& elements, std::vector<float>& values, std::vector<uint8_t>& bypass) const;
    static std::string shapeOf(const std::vector<EffectElement>& elements);
    void takeValues();  // audio thread: the values the control thread wrote
    // Audio thread: element k works on `cur` (ch channels, planar); its output is in `cur` after it (`next` is the other
    // buffer). Returns the channels of the output.
    uint32_t runElement(size_t k, float*& cur, float*& next, uint32_t ch, uint32_t frames, const float* fader, const float* const* sidechain, const SpatialParams* spatial,
                        const Transport* transport, uint32_t keyChannels);
    // Audio thread: the sum of `links` into `dst` (planar), as `ch` channels.
    void gather(std::vector<Link>& links, float* dst, uint32_t ch, uint32_t frames);

    uint32_t rate_ = 48000;
    uint32_t maxFrames_ = 4096;
    uint32_t channels_ = 2, outChannels_ = 2;
    uint32_t tail_ = 0, latency_ = 0;
    std::vector<std::unique_ptr<Element>> elements_;
    std::string shape_;  // of the elements it was made from (sameShape)
    bool graph_ = false;
    std::vector<size_t> order_;                 // graph: the elements as they run
    std::vector<std::vector<Link>> links_;      // graph: per element its inputs
    std::vector<uint32_t> inputChannels_;       // graph: per element the channels its inputs are summed in
    std::vector<Link> outLinks_;
    std::vector<std::vector<float>> outputs_;   // graph: per element what it gave this block (planar)
    std::vector<float> input_;                  // graph: what the chain got (planar)
    // planar buffers: two of 2 x maxFrames (ping-pong) and the dry copy for crossfades
    std::vector<float> a_, b_, dry_, key_[2];
    std::vector<float> zeros_;
    // values: control writes `shared_` under the flag, audio copies it into `audio_`
    std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    std::vector<float> shared_, audio_;
    std::vector<uint8_t> sharedBypass_, audioBypass_;
    // modulation (audio thread): per value its offset, unit and range; modOn_ marks the modulated ones
    struct Mod {
        float offset = 0.0f, min = 0.0f, max = 1.0f;
        ModUnit unit = ModUnit::Range;
    };
    std::vector<Mod> mods_;
    std::vector<uint8_t> modOn_;
    bool modded_ = false;
    const NoteEvent* notes_ = nullptr;
    uint32_t noteCount_ = 0;
    bool instrument_ = false;
    float instGainFrom_ = 1.0f, instGainTo_ = 1.0f;
    float target(const Element& el, int p) const;
    uint32_t sharedVersion_ = 0, audioVersion_ = 0;
    std::atomic<int> fault_{-1};
};

}  // namespace me::audio
