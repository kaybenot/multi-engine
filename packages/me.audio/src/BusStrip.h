#pragma once
// What a mixer bus does to the sound that passes through it, after its fader: its chain of effects
// (filters, EQ bands, compressor with an optional sidechain, limiter, reverb, delay), the low-pass of active
// snapshots, and the meter. One BusStrip per bus; the audio thread calls process(), the engine's thread sets
// parameters (never waiting for each other: the audio thread keeps the previous block's values while a write
// is in progress).
//
// The kinds of effects in a strip are fixed when it is made (their buffers are allocated then); their
// parameters, bypass and the snapshot low-pass change while it plays. A change of the chain itself (an effect
// added, removed or retyped) makes a new strip.
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "me/audio/AudioEvent.h"

namespace me::audio {

// What a meter shows: the highest sample and the RMS level of each channel (linear, 1 = full scale), and
// whether the bus went over full scale since the meter was last read.
struct MeterLevels {
    float peak[2] = {0, 0};
    float rms[2] = {0, 0};
    bool clipped = false;
};

class BusStrip {
public:
    static constexpr int kMaxEffects = 16;

    // `limiterCeilingDb` < 0.01: a limiter at the end of the chain (the Master bus); >= 0.01: none.
    BusStrip(const std::vector<EffectDesc>& effects, uint32_t sampleRate, float limiterCeilingDb = 1.0f);
    ~BusStrip();

    // True if `effects` has the kinds this strip was made for (so setEffects() is enough).
    bool matches(const std::vector<EffectDesc>& effects, float limiterCeilingDb) const;
    void setEffects(const std::vector<EffectDesc>& effects, float limiterCeilingDb);
    // The snapshots' low-pass (Hz); >= 20000 = off.
    void setLowpass(float hz);

    // How many sidechain inputs the strip has: one per compressor with a sidechain, in chain order.
    int sidechainCount() const { return sidechains_; }

    // Audio thread. `io`: interleaved stereo, processed in place. `sidechain[i]`: the i-th sidechain input
    // (stereo, `frames` frames) or null when nothing plays into it.
    void process(float* io, const float* const* sidechain, uint32_t frames);

    // Any thread: the levels now (peaks fall back by themselves); reading clears `clipped`.
    MeterLevels levels();
    // Decibels of gain reduction the strip's compressors and limiter apply now (0 = none, negative).
    float gainReductionDb() const { return reduction_.load(std::memory_order_relaxed); }

private:
    struct Param {  // plain data: copied between threads
        uint8_t type = 0;
        bool bypass = false;
        float frequency = 1000, q = 0.707f, gainDb = 0;
        float thresholdDb = -18, ratio = 4, attack = 0.01f, release = 0.2f, makeupDb = 0;
        float decay = 1.5f, damping = 0.5f, time = 0.3f, feedback = 0.3f, mix = 0.25f;
        int sidechain = -1;
    };
    struct Shared {
        Param params[kMaxEffects + 1];
        float lowpass = 20000.0f;
        uint32_t version = 0;
    };
    struct State;  // per effect: filter memory, delay lines
    static Param paramOf(const EffectDesc& e);
    void apply(const Shared& s);  // audio thread: new coefficients

    uint32_t rate_;
    int count_ = 0;  // effects, with the limiter
    int sidechains_ = 0;
    bool hasLimiter_ = false;
    std::vector<std::unique_ptr<State>> states_;
    std::unique_ptr<State> lowpassState_;

    std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    Shared shared_;  // guarded by lock_
    Shared audio_;   // audio thread only
    uint32_t appliedVersion_ = ~0u;
    bool lowpassOn_ = false;

    std::atomic<float> peak_[2] = {0.0f, 0.0f};
    std::atomic<float> rms_[2] = {0.0f, 0.0f};
    std::atomic<bool> clipped_{false};
    std::atomic<float> reduction_{0.0f};
    float meanSquare_[2] = {0, 0};  // audio thread
    float peakHold_[2] = {0, 0};
};

}  // namespace me::audio
