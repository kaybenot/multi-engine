#pragma once
// One playing event in the node graph: a miniaudio node of ours that renders the whole instance - its voices
// (clips reading decoded sound data: offset, loop, reverse, pitch, fade curves), its tracks, the event's
// gain and fade, and the 3D voice (panner or spatializer) - into the event's bus. It replaces what was a
// ma_sound per voice, a sound group per instance and a VoiceNode per 3D instance (docs/design/
// audio-workstation.md, section 3).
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

#include "me/audio/AudioEvent.h"
#include "me/audio/Spatializer.h"

namespace me::audio {

struct SoundData;

// Gain of a fade at `t` (0..1 of the fade: 0 = silent, 1 = full), for each curve.
float fadeGain(FadeCurve curve, float t);

class EventNode {
public:
    using Frame = int64_t;

    struct Setup {
        ma_node_graph* graph = nullptr;
        uint32_t channels = 2;     // of the mix inside: 1 when every sound is mono and the event goes through a 3D voice
        uint32_t tracks = 1;
        uint32_t streamInputs = 0; // input buses (one per track) for streamed sounds; 0: none
        uint32_t maxVoices = 16;   // voice slots
        uint32_t maxFrames = 4096; // the largest processing call
        std::unique_ptr<SpatialVoice> spatial;  // null: 2D (the mix goes out as it is, mono duplicated)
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
    // The 3D voice's parameters for the next block.
    void setSpatial(const SpatialParams& p);
    SpatialVoice* spatialVoice() { return spatial_.get(); }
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
    enum class Op : uint8_t { Start, Stop, Loop, Gain, Rate, Kill, EventGain, EventFade };
    struct Command {
        Op op = Op::Start;
        uint32_t seq = 0;
        int slot = 0;
        VoiceStart start;   // Start
        Frame frame = 0;    // Stop / EventFade start
        Frame frames = 0;   // Stop / EventFade length
        FadeCurve curve = FadeCurve::Linear;
        float value = 0.0f, value2 = 0.0f;  // Gain / Loop / EventGain / EventFade (from, to)
        double rate = 1.0;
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
    bool render(Voice& v, Frame now, uint32_t frames, float* out);

    ma_node_base base_;  // first member: miniaudio passes the node as ma_node*
    ma_node_graph* graph_ = nullptr;
    bool valid_ = false;
    uint32_t channels_ = 2;
    uint32_t tracks_ = 1;
    uint32_t streamInputs_ = 0;
    uint32_t maxFrames_ = 4096;
    std::unique_ptr<SpatialVoice> spatial_;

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

// Reads the node graph in pieces of at most 512 frames (one internal chunk of miniaudio for two channels), so
// every node's processing call starts at the graph's time and EventNode knows the exact engine frame.
ma_result readEngine(ma_engine* engine, float* out, ma_uint64 frames, ma_uint64* read);

}  // namespace me::audio
