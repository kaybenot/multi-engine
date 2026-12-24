#pragma once
// One playing event in the node graph: a miniaudio node of ours that renders the whole instance - its voices
// (clips reading decoded sound data: offset, loop, reverse, pitch, fade curves), its tracks with their effect
// chains, meters and sends, the event's gain and fade, and the event's chain with the spatializer - into the
// event's bus (output 0) and the buses its tracks send to (outputs 1..). It replaces what was a ma_sound per
// voice, a sound group per instance and a VoiceNode per 3D instance (docs/design/audio-workstation.md, section 3).
//
// Threads. The engine's control thread (holding the engine's lock) is the only producer of commands; the audio
// thread drains them at the start of each processing call and never waits, locks or allocates. Every command
// carries absolute engine frames, so where a voice starts or stops does not depend on when the command arrives
// (as long as it arrives before that frame: the engine schedules 100 ms ahead). The audio thread publishes the
// sequence number of the last command it applied; the control side frees what a command retired (a voice's
// sound data, a slot) only once that number has passed it.
//
// Streamed sounds are not read here: they stay ma_sounds (miniaudio reads them from pages its job thread
// decodes) attached to the node's input bus of their track, and are mixed into that track.
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include <miniaudio.h>

#include "EffectChain.h"
#include "ModProgram.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Spatializer.h"

namespace me::audio {

struct SoundData;

class EventNode {
public:
    using Frame = int64_t;

    struct Setup {
        ma_node_graph* graph = nullptr;
        uint32_t channels = 2;     // of the mix inside: 1 when every sound is mono and the event goes through a 3D voice
        uint32_t tracks = 1;
        // Lanes: clips with a chain of their own (AudioEventDesc::lanes), each the track it plays into. A lane is a strip
        // like a track, numbered on from the tracks (strip `tracks + n`): voices, notes, chains, modulation, meters and
        // alignment take strips. It is processed before the tracks and mixed into its track at the track's volume
        // (setTrackGain of the lane), before the track's chain.
        std::vector<int> lanes;
        uint32_t streamInputs = 0; // input buses (one per strip) for streamed sounds; 0: none
        uint32_t maxVoices = 16;   // voice slots
        uint32_t maxFrames = 512;  // the largest processing call (readEngine reads the graph in pieces of 512)
        uint32_t sampleRate = 48000;
        // the event's chain (fader, effects, spatializer): null for a 2D event without effects (the gain and fade are
        // applied directly, a mono mix is doubled to stereo)
        std::unique_ptr<EffectChain> chain;
        std::vector<std::unique_ptr<EffectChain>> trackChains;  // per strip, null for none
        // per track: the outputs (1..) it sends to, with their gain
        std::vector<std::vector<std::pair<int, float>>> sends;
        uint32_t outputs = 1;  // 1 + the buses tracks send to
        // frames each track is delayed by so that tracks whose chains have less latency line up with the latest
        std::vector<uint32_t> trackDelays;
        // frames the sounds that play straight into a track wait for its lanes (the lanes' trackDelays line the lanes up
        // with each other)
        std::vector<uint32_t> directDelays;
        // the event's modulations (null: none)
        std::unique_ptr<ModProgram> mods;
    };

    // What a voice plays (decoded data; owned by the engine, kept alive until the voice is retired).
    struct Source {
        const float* samples = nullptr;  // interleaved
        uint64_t frames = 0;
        uint32_t channels = 1;
    };

    struct VoiceStart {
        int slot = 0;
        int track = 0;
        Source source;
        Frame startFrame = 0;   // engine frame of its first output sample (may be in the past: it starts now)
        double position = 0.0;  // source frames into the sound at startFrame (with loop / reverse applied by the node)
        double rate = 1.0;      // source frames per output frame (pitch)
        bool loop = false;
        bool reverse = false;
        float gain = 1.0f;
        // fade in: from `fadeInFrom` (0..1 of the fade) to full over `fadeInFrames`, from engine frame
        // `fadeInStart` on; 0 frames: none
        Frame fadeInStart = 0;
        Frame fadeInFrames = 0;
        float fadeInFrom = 0.0f;
        FadeCurve fadeInCurve = FadeCurve::Linear;
        // stop: at stopFrame, the fade ending there; 0: plays until its sound ends
        Frame stopFrame = 0;
        Frame fadeOutFrames = 0;
        FadeCurve fadeOutCurve = FadeCurve::Linear;
    };

    explicit EventNode(Setup setup);
    ~EventNode();  // detaches the node first
    EventNode(const EventNode&) = delete;
    EventNode& operator=(const EventNode&) = delete;

    bool valid() const { return valid_; }
    ma_node* node() { return reinterpret_cast<ma_node*>(&base_); }
    uint32_t channels() const { return channels_; }
    int maxVoices() const { return static_cast<int>(voices_.size()); }

    // ---- control thread
    // A free slot, or -1. The slot is taken until release(slot).
    int acquire();
    void start(const VoiceStart& v);
    void setStop(int slot, Frame stopFrame, Frame fadeFrames, FadeCurve curve);  // stopFrame 0: none
    void setLoop(int slot, bool loop);
    void setVoiceGain(int slot, float gain);   // ramps over one block
    void setVoiceRate(int slot, double rate);
    // Stops a voice at once and gives its slot back when the audio thread has seen it.
    void release(int slot);
    // True when the slot's voice has ended by itself (its sound or its stop frame); it still needs release().
    bool ended(int slot) const;
    // The event's gain (ramps over one block) and its fade (linear, like the sound group's fader of before):
    // from `from` (< 0: wherever it is) to `to` over `frames`, starting at `startFrame` (< 0: at once).
    void setGain(float gain);
    void fade(float from, float to, Frame frames, Frame startFrame = -1);
    // Per-track meters (the editor's preview): off by default, so a game pays nothing for them.
    void setMetering(bool on) { metering_.store(on, std::memory_order_relaxed); }
    // The highest sample of a track's channel since the last call (linear, 1 = full scale), and clears it.
    float takeTrackPeak(int track, int channel);
    // The 3D view for the next block (the spatializer element of the chain).
    void setSpatial(const SpatialParams& p);
    // The spatializer element's plugin (main-thread updates), or null for a 2D event.
    AudioEffect* spatialEffect() { return chain_ ? chain_->spatialEffect() : nullptr; }
    // The event's chain and a track's (values change in place; null when there is none).
    EffectChain* chain() { return chain_; }
    EffectChain* trackChain(int track) { return track >= 0 && track < static_cast<int>(trackChains_.size()) ? trackChains_[static_cast<size_t>(track)] : nullptr; }
    // Replaces the event's chain (track -1) or a track's with one of another shape: the audio thread crossfades from
    // the old one over 10 ms, then the old one is freed here (collect()).
    void swapChain(int track, std::unique_ptr<EffectChain> chain);
    // A send's level (gain) now.
    void setSendGain(int track, int send, float gain);
    // ---- modulation
    // The program the audio thread runs from its next block (null: none); sources with the same id keep their
    // state. The old one is freed in collect().
    void swapMods(std::unique_ptr<ModProgram> mods);
    // The program the control thread writes curve offsets into (the latest one given), or null.
    ModProgram* mods() { return mods_; }
    // Where the event's timeline is, for curves in time and envelopes: engine frame of timeline 0, the loop region
    // and the pass it was released in (INT_MAX: not released).
    void setClock(Frame baseFrame, bool loopRegion, double loopStart, double loopEnd, int releasedPass);
    // The event was released or is stopping (envelopes go to their release), from `frame` on.
    void setRelease(Frame frame);
    // A metronome click at `frame` (accented: the first beat of a bar), mixed into the output (the editor's preview).
    void click(Frame frame, bool accent);
    // A note for a track's instrument at `frame`: on (velocity 1..127), off (velocity 0), or every note off (key 255).
    void note(int track, Frame frame, int key, int velocity);
    void dropNotes(Frame from);  // notes sent ahead that start at `from` or later do not play (the timeline moved)
    // The gain of an instrument track's instrument, or of a lane on its way into its track (the track's volume,
    // automation, mute and layer): ramps over one block; the first one given is taken at once.
    void setTrackGain(int track, float gain);
    // Any thread: something of the event still sounds though nothing plays into it (a tail of its effects).
    bool ringing() const { return ringing_.load(std::memory_order_relaxed); }
    // The plugin id of an element that went faulty since the last call ("" = none).
    std::string takeFault();
    // Any thread: nanoseconds the node took (all of it, and a track's instrument and effects) and the blocks it
    // processed since the last call (measured while g_audioCosts is on).
    uint64_t takeCost(uint32_t& blocks) {
        blocks = costBlocks_.exchange(0, std::memory_order_relaxed);
        return costNs_.exchange(0, std::memory_order_relaxed);
    }
    uint64_t takeTrackCost(int track) {
        return track >= 0 && track < static_cast<int>(tracks_) ? trackCostNs_[static_cast<size_t>(track)].exchange(0, std::memory_order_relaxed) : 0;
    }
    // Sequence number of the last command the audio thread applied; commands up to it are done.
    uint32_t applied() const { return applied_.load(std::memory_order_acquire); }
    uint32_t issued() const { return issued_; }
    // Keeps `data` (a voice's sound) alive until the audio thread has applied every command issued so far.
    void keep(std::shared_ptr<const void> data);
    // Sends what waited for room in the ring, frees slots whose release the audio thread has applied and what
    // keep() held; true if a slot was freed.
    bool collect();

    // ---- audio thread
    void process(const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut);

private:
    enum class Op : uint8_t { Start, Stop, Loop, Gain, Rate, Kill, EventGain, EventFade, SwapChain, SendGain, SwapMods, Clock, Release, Click, Note, DropNotes, TrackGain };
    struct Command {
        Op op = Op::Start;
        uint32_t seq = 0;
        int slot = 0;
        VoiceStart start;   // Start
        Frame frame = 0;    // Stop / EventFade start
        Frame frames = 0;   // Stop / EventFade length
        FadeCurve curve = FadeCurve::Linear;
        float value = 0.0f, value2 = 0.0f;  // Gain / Loop / EventGain / EventFade (from, to) / SendGain
        double rate = 1.0;
        EffectChain* chainPtr = nullptr;    // SwapChain (slot: the track, -1 the event)
        int send = 0;                       // SendGain
        ModProgram* modsPtr = nullptr;      // SwapMods
        double loopStart = 0.0, loopEnd = 0.0;  // Clock (frame: timeline 0, slot: released pass, send: loop region)
    };
    struct Voice {  // audio thread
        bool active = false;
        int track = 0;
        Source source;
        Frame startFrame = 0;
        double position = 0.0;
        double rate = 1.0;
        bool loop = false, reverse = false;
        bool begun = false;   // its first sample has played (fade-in anchored)
        Frame fadeInStart = 0, fadeInFrames = 0;
        float fadeInFrom = 0.0f;
        FadeCurve fadeInCurve = FadeCurve::Linear;
        Frame stopFrame = 0, fadeOutFrames = 0;
        FadeCurve fadeOutCurve = FadeCurve::Linear;
        float gain = 1.0f, gainTarget = 1.0f;
    };
    struct Slot {  // control thread
        bool taken = false;
        uint32_t releasedAt = 0;  // seq of its Kill (0: not released)
    };

    void push(Command& c);
    void drain(Frame now);
    void apply(const Command& c, Frame now);
    // Mixes one voice into `out` (its track's buffer) for `frames` frames from engine frame `now`. False when it
    // ended.
    bool render(Voice& v, Frame now, uint32_t frames, float* out, double rateScale);
    // Audio thread: the modulations' values for this block, applied to the chains; per-track and event gain and rate
    // factors for the rest of the block.
    void runMods(Frame now, uint32_t frames);
    // Runs a chain on `io` (in place when the channels stay), crossfading from the chain it replaced.
    void runChain(int slot, float* io, float* out, uint32_t frames, const float* fader);
    void processBlock(const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut);

    ma_node_base base_;  // first member: miniaudio passes the node as ma_node*
    std::atomic<uint64_t> costNs_{0};
    std::atomic<uint32_t> costBlocks_{0};
    std::unique_ptr<std::atomic<uint64_t>[]> trackCostNs_;
    bool costing_ = false;  // audio thread: measuring this block
    ma_node_graph* graph_ = nullptr;
    bool valid_ = false;
    uint32_t channels_ = 2;
    uint32_t tracks_ = 1;  // strips: the tracks, then the lanes
    uint32_t mainTracks_ = 1;
    std::vector<int> parents_;       // per strip: the track a lane plays into, -1 for a track
    std::vector<uint32_t> stripOrder_;  // lanes first
    uint32_t streamInputs_ = 0;
    uint32_t maxFrames_ = 512;
    uint32_t outputs_ = 1;
    // chains: owned here (control thread); the audio thread uses the raw pointers
    std::vector<std::unique_ptr<EffectChain>> owned_;
    EffectChain* chain_ = nullptr;
    std::vector<EffectChain*> trackChains_;
    struct Fade {  // a chain being replaced (audio thread)
        EffectChain* old = nullptr;
        uint32_t left = 0, total = 1;
        uint32_t seq = 0;
    };
    EffectChain* audioChain_ = nullptr;      // the audio thread's view of chain_ / trackChains_ (follows SwapChain)
    std::vector<EffectChain*> audioTracks_;
    uint32_t sampleRate_ = 48000;
    std::vector<Fade> fades_;                     // [slot + 1]
    std::vector<std::atomic<uint32_t>> swapDone_; // [slot + 1]: seq of the last swap whose crossfade is over
    struct Retired {
        int slot;
        uint32_t seq;
        EffectChain* chain;
    };
    std::vector<Retired> retired_;  // control thread
    std::vector<std::vector<std::pair<int, float>>> sends_;  // audio thread copy of the sends (gains change by command)
    std::vector<float> fader_, swapIn_, swapOut_, out2_;
    std::vector<const float*> keys_;  // per element of the chain being run (audio thread)
    struct Align {  // a track's delay line for latency (audio thread)
        std::vector<float> line;
        uint32_t frames = 0, at = 0;
    };
    std::vector<Align> align_, direct_;
    void delay(Align& line, float* buffer, uint32_t frames);
    // modulation: programs owned here (control thread), the audio thread runs `audioMods_`
    std::vector<std::unique_ptr<ModProgram>> ownedMods_;
    ModProgram* mods_ = nullptr;
    struct RetiredMods {
        uint32_t seq;
        ModProgram* mods;
    };
    std::vector<RetiredMods> retiredMods_;
    ModProgram* audioMods_ = nullptr;
    Frame clockBase_ = 0;
    bool clockSet_ = false, clockLoop_ = false;
    double clockLoopStart_ = 0.0, clockLoopEnd_ = 0.0;
    int clockPass_ = INT_MAX;
    Frame releaseFrame_ = -1;
    std::vector<float> trackGainNow_, trackGainTo_;  // linear, per track (ramped over a block)
    std::vector<float> instGainNow_, instGainTo_;    // an instrument track's own gain (setTrackGain); < 0: none given yet
    std::vector<double> trackRate_;                  // per track
    float eventGainNow_ = 1.0f, eventGainTo_ = 1.0f;
    double eventRate_ = 1.0;
    std::vector<float> trackLevels_;  // RMS of each track's last block (followers)
    bool modsActive_ = false;
    bool modsPrimed_ = false;
    struct Click {  // a metronome click (audio thread)
        Frame frame = 0;
        bool accent = false;
        bool active = false;
    };
    Click clicks_[8];
    struct PendingNote {  // a note waiting for its block (audio thread)
        Frame frame = 0;
        int track = 0;
        uint8_t key = 0, velocity = 0;
    };
    std::vector<PendingNote> notes_;   // capacity reserved: no allocation on the audio thread
    std::vector<NoteEvent> blockNotes_;  // this block's notes of one track  // the first block of a program (after none) starts at its values, without a ramp
    uint32_t silentFrames_ = 0;
    uint32_t chainTail_ = 0;
    std::atomic<bool> ringing_{false};

    // command ring (single producer: control thread, single consumer: audio thread)
    std::vector<Command> ring_;
    std::atomic<uint32_t> head_{0};  // written by the producer
    std::atomic<uint32_t> tail_{0};  // written by the consumer
    std::vector<Command> overflow_;  // control thread: commands that did not fit, sent at the next push
    uint32_t issued_ = 0;
    std::atomic<uint32_t> applied_{0};

    // audio thread state
    std::vector<Voice> voices_;
    std::vector<std::atomic<uint8_t>> endedFlags_;  // audio thread sets, control thread reads
    std::vector<float> trackMix_;  // [track][frame][channel], with more than one track
    std::atomic<bool> metering_{false};
    std::vector<std::atomic<float>> trackPeaks_;  // [track * 2 + channel]
    std::vector<float> mix_;       // [frame][channel]
    float gain_ = 1.0f, gainTarget_ = 1.0f;
    float faderNow_ = 1.0f;  // the last gain of the fader curve
    bool gainSet_ = false;
    // the event's fade
    float fadeFrom_ = 1.0f, fadeTo_ = 1.0f, fadeNow_ = 1.0f;
    Frame fadeStart_ = 0, fadeFrames_ = 0;
    bool fadePending_ = false;  // `fadeFrom_` < 0: take where it is when the fade starts

    // 3D
    std::atomic_flag spatialLock_ = ATOMIC_FLAG_INIT;
    SpatialParams spatialShared_;
    SpatialParams spatialAudio_;

    // control thread
    std::vector<Slot> slots_;
    std::vector<std::pair<uint32_t, std::shared_ptr<const void>>> kept_;
};

namespace detail {
// True on a thread while it mixes (inside readEngine): the tests count allocations made there (there must be none).
bool mixing();
}  // namespace detail

// Reads the node graph in pieces of at most 512 frames (one internal chunk of miniaudio for two channels), so
// every node's processing call starts at the graph's time and EventNode knows the exact engine frame.
ma_result readEngine(ma_engine* engine, float* out, ma_uint64 frames, ma_uint64* read);

}  // namespace me::audio
