#pragma once
// What a mixer bus does to the sound that passes through it, after its fader: its chain of effects (EffectChain:
// any registered plugins, the effects of Mixer.json version 3 as built-in ones), the limiter at the end of Master,
// the low-pass of active snapshots, and the meter. One BusStrip per bus; the audio thread calls process(), the
// engine's thread sets values (never waiting for each other: the audio thread keeps the previous block's values
// while a write is in progress).
//
// The shape of the chain (which plugins, in which order, which of them take a sidechain) is fixed when a strip is
// made; values, bypass, snapshot parameters and the snapshot low-pass change while it plays. A change of the shape
// makes a new strip.
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "EffectChain.h"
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
    static constexpr int kMaxEffects = 64;  // elements with a sidechain input at most (the node's input buses)

    // `limiterCeilingDb` < 0.01: a limiter at the end of the chain (the Master bus); >= 0.01: none.
    BusStrip(const std::vector<EffectElement>& chain, uint32_t sampleRate, float limiterCeilingDb = 1.0f, uint32_t maxFrames = 4096);
    ~BusStrip();

    // True if `chain` has the shape this strip was made for (so setEffects() is enough).
    bool matches(const std::vector<EffectElement>& chain, float limiterCeilingDb) const;
    void setEffects(const std::vector<EffectElement>& chain, float limiterCeilingDb);
    // The snapshots' low-pass (Hz); >= 20000 = off.
    void setLowpass(float hz);
    // A parameter of an element now (snapshots): false when there is no such element or parameter.
    bool setParam(const std::string& elementId, const std::string& paramId, float value);

    // How many sidechain inputs the strip has: one per element with a sidechain, in chain order.
    int sidechainCount() const { return sidechains_; }

    // Audio thread. `io`: interleaved stereo, processed in place. `sidechain[i]`: the i-th sidechain input
    // (stereo, `frames` frames) or null when nothing plays into it.
    void process(float* io, const float* const* sidechain, uint32_t frames);

    // Any thread: the levels now (peaks fall back by themselves); reading clears `clipped`.
    MeterLevels levels();
    // Decibels of gain reduction the strip's compressors and limiter apply now (0 = none, negative).
    float gainReductionDb() const { return reduction_.load(std::memory_order_relaxed); }
    // The id of an element that went faulty since the last call ("" = none).
    std::string takeFault();
    EffectChain& chain() { return *chain_; }

private:
    std::vector<EffectElement> withEnd(const std::vector<EffectElement>& chain, float limiterCeilingDb, float lowpassHz) const;

    uint32_t rate_;
    std::unique_ptr<EffectChain> chain_;
    std::vector<EffectElement> design_;  // the user's chain as last set (the low-pass is put after it)
    float ceiling_ = 1.0f;
    bool hasLimiter_ = false;
    int sidechains_ = 0;
    std::vector<int> sidechainElement_;  // input i -> element index
    std::vector<const float*> keys_;     // per element, this block (audio thread)
    std::vector<int> dynamics_;          // elements whose readout(0) is a gain reduction
    int lowpass_ = -1;                   // the element of the snapshot low-pass
    float lowpassHz_ = 20000.0f;

    std::atomic<float> peak_[2] = {0.0f, 0.0f};
    std::atomic<float> rms_[2] = {0.0f, 0.0f};
    std::atomic<bool> clipped_{false};
    std::atomic<float> reduction_{0.0f};
    float meanSquare_[2] = {0, 0};  // audio thread
    float peakHold_[2] = {0, 0};
};

}  // namespace me::audio
