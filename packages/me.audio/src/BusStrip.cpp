#include "BusStrip.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace me::audio {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kOffCutoff = 19999.0f;

// A second-order filter (the Audio EQ Cookbook's formulas), transposed direct form II, two channels.
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2] = {0, 0}, z2[2] = {0, 0};

    void set(EffectType type, float rate, float frequency, float q, float gainDb) {
        const float f = std::clamp(frequency, 10.0f, rate * 0.45f);
        const float w = 2.0f * kPi * f / rate, cs = std::cos(w), sn = std::sin(w);
        const float alpha = sn / (2.0f * std::max(0.05f, q));
        const float A = std::pow(10.0f, gainDb / 40.0f);
        float a0 = 1, na1 = 0, na2 = 0, nb0 = 1, nb1 = 0, nb2 = 0;
        switch (type) {
            case EffectType::Highpass:
                nb0 = (1 + cs) * 0.5f, nb1 = -(1 + cs), nb2 = (1 + cs) * 0.5f;
                a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha;
                break;
            case EffectType::Peak:
                nb0 = 1 + alpha * A, nb1 = -2 * cs, nb2 = 1 - alpha * A;
                a0 = 1 + alpha / A, na1 = -2 * cs, na2 = 1 - alpha / A;
                break;
            case EffectType::LowShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) - (A - 1) * cs + k), nb1 = 2 * A * ((A - 1) - (A + 1) * cs), nb2 = A * ((A + 1) - (A - 1) * cs - k);
                a0 = (A + 1) + (A - 1) * cs + k, na1 = -2 * ((A - 1) + (A + 1) * cs), na2 = (A + 1) + (A - 1) * cs - k;
                break;
            }
            case EffectType::HighShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) + (A - 1) * cs + k), nb1 = -2 * A * ((A - 1) + (A + 1) * cs), nb2 = A * ((A + 1) + (A - 1) * cs - k);
                a0 = (A + 1) - (A - 1) * cs + k, na1 = 2 * ((A - 1) - (A + 1) * cs), na2 = (A + 1) - (A - 1) * cs - k;
                break;
            }
            case EffectType::Lowpass:
            default:
                nb0 = (1 - cs) * 0.5f, nb1 = 1 - cs, nb2 = (1 - cs) * 0.5f;
                a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha;
                break;
        }
        b0 = nb0 / a0, b1 = nb1 / a0, b2 = nb2 / a0, a1 = na1 / a0, a2 = na2 / a0;
    }

    void process(float* io, uint32_t frames) {
        for (int c = 0; c < 2; ++c) {
            float s1 = z1[c], s2 = z2[c];
            float* p = io + c;
            for (uint32_t i = 0; i < frames; ++i, p += 2) {
                const float x = *p;
                const float y = b0 * x + s1;
                s1 = b1 * x - a1 * y + s2;
                s2 = b2 * x - a2 * y;
                *p = y;
            }
            // denormals: a filter left ringing on silence must not slow the mixer down
            z1[c] = std::fabs(s1) < 1e-20f ? 0.0f : s1;
            z2[c] = std::fabs(s2) < 1e-20f ? 0.0f : s2;
        }
    }
};

float coefficient(float seconds, float rate) { return seconds <= 0.0f ? 0.0f : std::exp(-1.0f / (seconds * rate)); }

// A feedback comb with a low-pass in its loop and an all-pass: the pieces of the reverb.
struct Comb {
    std::vector<float> buffer;
    size_t at = 0;
    float store = 0;
    float process(float in, float feedback, float damp) {
        const float out = buffer[at];
        store = out * (1.0f - damp) + store * damp;
        buffer[at] = in + store * feedback;
        if (++at >= buffer.size()) at = 0;
        return out;
    }
};
struct Allpass {
    std::vector<float> buffer;
    size_t at = 0;
    float process(float in) {
        const float bufferOut = buffer[at];
        buffer[at] = in + bufferOut * 0.5f;
        if (++at >= buffer.size()) at = 0;
        return bufferOut - in;
    }
};

constexpr int kCombs = 8, kAllpasses = 4;
constexpr int kCombTuning[kCombs] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};  // samples at 44.1 kHz
constexpr int kAllpassTuning[kAllpasses] = {556, 441, 341, 225};
constexpr int kStereoSpread = 23;

}  // namespace

struct BusStrip::State {
    EffectType type = EffectType::Lowpass;
    Biquad biquad;
    // compressor / limiter
    float envelope = 0.0f;   // of the detector, linear
    float gain = 1.0f;       // smoothed
    float attackCoef = 0, releaseCoef = 0, threshold = 1, ratio = 1, makeup = 1;
    // reverb
    Comb combs[2][kCombs];
    Allpass allpasses[2][kAllpasses];
    float combFeedback = 0.8f, combDamp = 0.2f;
    // delay
    std::vector<float> delay[2];
    size_t delayAt = 0, delayFrames = 1;
    float feedback = 0, mix = 0;
};

BusStrip::Param BusStrip::paramOf(const EffectDesc& e) {
    Param p;
    p.type = static_cast<uint8_t>(e.type);
    p.bypass = e.bypass;
    p.frequency = e.frequency;
    p.q = e.q;
    p.gainDb = e.gainDb;
    p.thresholdDb = e.thresholdDb;
    p.ratio = e.ratio;
    p.attack = e.attack;
    p.release = e.release;
    p.makeupDb = e.makeupDb;
    p.decay = e.decay;
    p.damping = e.damping;
    p.time = e.time;
    p.feedback = e.feedback;
    p.mix = e.mix;
    return p;
}

BusStrip::BusStrip(const std::vector<EffectDesc>& effects, uint32_t sampleRate, float limiterCeilingDb) : rate_(sampleRate ? sampleRate : 48000) {
    const float scale = static_cast<float>(rate_) / 44100.0f;
    for (const EffectDesc& e : effects) {
        if (count_ >= kMaxEffects) break;
        auto s = std::make_unique<State>();
        s->type = e.type;
        if (e.type == EffectType::Reverb) {
            for (int c = 0; c < 2; ++c) {
                for (int i = 0; i < kCombs; ++i)
                    s->combs[c][i].buffer.assign(static_cast<size_t>((kCombTuning[i] + c * kStereoSpread) * scale) + 1, 0.0f);
                for (int i = 0; i < kAllpasses; ++i)
                    s->allpasses[c][i].buffer.assign(static_cast<size_t>((kAllpassTuning[i] + c * kStereoSpread) * scale) + 1, 0.0f);
            }
        } else if (e.type == EffectType::Delay) {
            for (auto& line : s->delay) line.assign(static_cast<size_t>(rate_) * 4 + 1, 0.0f);  // the longest delay: 4 s
        }
        states_.push_back(std::move(s));
        ++count_;
    }
    hasLimiter_ = limiterCeilingDb < 0.01f;
    if (hasLimiter_) {
        auto s = std::make_unique<State>();
        s->type = EffectType::Limiter;
        states_.push_back(std::move(s));
        ++count_;
    }
    lowpassState_ = std::make_unique<State>();
    setEffects(effects, limiterCeilingDb);
    audio_ = shared_;
}

BusStrip::~BusStrip() = default;

bool BusStrip::matches(const std::vector<EffectDesc>& effects, float limiterCeilingDb) const {
    const int own = count_ - (hasLimiter_ ? 1 : 0);
    if ((limiterCeilingDb < 0.01f) != hasLimiter_ || static_cast<int>(std::min<size_t>(effects.size(), kMaxEffects)) != own) return false;
    int sidechains = 0;
    for (int i = 0; i < own; ++i) {
        if (states_[static_cast<size_t>(i)]->type != effects[static_cast<size_t>(i)].type) return false;
        if (effects[static_cast<size_t>(i)].type == EffectType::Compressor && !effects[static_cast<size_t>(i)].sidechain.empty()) ++sidechains;
    }
    return sidechains == sidechains_;
}

void BusStrip::setEffects(const std::vector<EffectDesc>& effects, float limiterCeilingDb) {
    Shared next;
    int sidechains = 0;
    const int own = count_ - (hasLimiter_ ? 1 : 0);
    for (int i = 0; i < own && i < static_cast<int>(effects.size()); ++i) {
        const EffectDesc& e = effects[static_cast<size_t>(i)];
        next.params[i] = paramOf(e);
        if (e.type == EffectType::Compressor && !e.sidechain.empty()) next.params[i].sidechain = sidechains++;
    }
    if (hasLimiter_) {
        Param& p = next.params[own];
        p.type = static_cast<uint8_t>(EffectType::Limiter);
        p.thresholdDb = limiterCeilingDb;
        p.release = 0.1f;
    }
    sidechains_ = sidechains;
    while (lock_.test_and_set(std::memory_order_acquire)) {
    }
    next.lowpass = shared_.lowpass;
    next.version = shared_.version + 1;
    shared_ = next;
    lock_.clear(std::memory_order_release);
}

void BusStrip::setLowpass(float hz) {
    while (lock_.test_and_set(std::memory_order_acquire)) {
    }
    if (shared_.lowpass != hz) {
        shared_.lowpass = hz;
        ++shared_.version;
    }
    lock_.clear(std::memory_order_release);
}

void BusStrip::apply(const Shared& s) {
    const float rate = static_cast<float>(rate_);
    for (int i = 0; i < count_; ++i) {
        const Param& p = s.params[i];
        State& st = *states_[static_cast<size_t>(i)];
        switch (st.type) {
            case EffectType::Lowpass:
            case EffectType::Highpass:
            case EffectType::Peak:
            case EffectType::LowShelf:
            case EffectType::HighShelf: st.biquad.set(st.type, rate, p.frequency, p.q, p.gainDb); break;
            case EffectType::Compressor:
                st.attackCoef = coefficient(p.attack, rate);
                st.releaseCoef = coefficient(p.release, rate);
                st.threshold = dbToGain(p.thresholdDb);
                st.ratio = std::max(1.0f, p.ratio);
                st.makeup = dbToGain(p.makeupDb);
                break;
            case EffectType::Limiter:
                st.attackCoef = 0.0f;
                st.releaseCoef = coefficient(p.release, rate);
                st.threshold = dbToGain(p.thresholdDb);
                break;
            case EffectType::Reverb: {
                // a comb of N samples with feedback g loses 60 dB in  -3 N / (rate log10 g)  seconds
                const float meanDelay = 1400.0f / 44100.0f;
                st.combFeedback = std::clamp(std::pow(10.0f, -3.0f * meanDelay / std::max(0.1f, p.decay)), 0.0f, 0.985f);
                st.combDamp = std::clamp(p.damping, 0.0f, 1.0f) * 0.8f;
                st.mix = p.mix;
                break;
            }
            case EffectType::Delay:
                st.delayFrames = std::clamp<size_t>(static_cast<size_t>(p.time * rate), 1, st.delay[0].size() - 1);
                st.feedback = p.feedback;
                st.mix = p.mix;
                break;
        }
    }
    lowpassOn_ = s.lowpass < kOffCutoff;
    if (lowpassOn_) lowpassState_->biquad.set(EffectType::Lowpass, rate, s.lowpass, 0.707f, 0.0f);
}

void BusStrip::process(float* io, const float* const* sidechain, uint32_t frames) {
    if (!lock_.test_and_set(std::memory_order_acquire)) {
        if (shared_.version != audio_.version) audio_ = shared_;
        lock_.clear(std::memory_order_release);
    }
    if (appliedVersion_ != audio_.version) {
        apply(audio_);
        appliedVersion_ = audio_.version;
    }
    float reduction = 1.0f;
    for (int e = 0; e < count_; ++e) {
        const Param& p = audio_.params[e];
        State& st = *states_[static_cast<size_t>(e)];
        if (p.bypass) continue;
        switch (st.type) {
            case EffectType::Lowpass:
            case EffectType::Highpass:
            case EffectType::Peak:
            case EffectType::LowShelf:
            case EffectType::HighShelf: st.biquad.process(io, frames); break;
            case EffectType::Compressor: {
                const float* key = p.sidechain >= 0 && sidechain ? sidechain[p.sidechain] : io;
                const bool external = p.sidechain >= 0;
                float envelope = st.envelope, lowest = 1.0f;
                for (uint32_t i = 0; i < frames; ++i) {
                    const float level = key ? std::max(std::fabs(key[i * 2]), std::fabs(key[i * 2 + 1])) : 0.0f;
                    envelope = level > envelope ? level + (envelope - level) * st.attackCoef : level + (envelope - level) * st.releaseCoef;
                    float gain = 1.0f;
                    if (envelope > st.threshold) gain = std::pow(envelope / st.threshold, 1.0f / st.ratio - 1.0f);
                    lowest = std::min(lowest, gain);
                    gain *= st.makeup;
                    io[i * 2] *= gain;
                    io[i * 2 + 1] *= gain;
                }
                st.envelope = envelope < 1e-20f ? 0.0f : envelope;
                (void)external;
                reduction = std::min(reduction, lowest);
                break;
            }
            case EffectType::Limiter: {
                // no look-ahead (no latency): the gain drops at once to keep the sample under the ceiling and
                // comes back with the release time
                float gain = st.gain, lowest = 1.0f;
                for (uint32_t i = 0; i < frames; ++i) {
                    const float level = std::max(std::fabs(io[i * 2]), std::fabs(io[i * 2 + 1]));
                    const float wanted = level > st.threshold ? st.threshold / level : 1.0f;
                    gain = wanted < gain ? wanted : wanted + (gain - wanted) * st.releaseCoef;
                    lowest = std::min(lowest, gain);
                    io[i * 2] *= gain;
                    io[i * 2 + 1] *= gain;
                }
                st.gain = gain;
                reduction = std::min(reduction, lowest);
                break;
            }
            case EffectType::Reverb: {
                const float wet = st.mix * 0.03f * 5.0f, dry = 1.0f - st.mix;  // 8 combs sum loud: scaled back
                for (uint32_t i = 0; i < frames; ++i) {
                    const float in = (io[i * 2] + io[i * 2 + 1]) * 0.5f;
                    for (int c = 0; c < 2; ++c) {
                        float out = 0.0f;
                        for (auto& comb : st.combs[c]) out += comb.process(in, st.combFeedback, st.combDamp);
                        for (auto& allpass : st.allpasses[c]) out = allpass.process(out);
                        io[i * 2 + c] = io[i * 2 + c] * dry + out * wet;
                    }
                }
                break;
            }
            case EffectType::Delay: {
                const size_t size = st.delay[0].size();
                size_t write = st.delayAt;
                for (uint32_t i = 0; i < frames; ++i) {
                    const size_t read = (write + size - st.delayFrames) % size;
                    for (int c = 0; c < 2; ++c) {
                        const float delayed = st.delay[c][read];
                        const float in = io[i * 2 + c];
                        st.delay[c][write] = in + delayed * st.feedback;
                        io[i * 2 + c] = in * (1.0f - st.mix) + delayed * st.mix;
                    }
                    if (++write >= size) write = 0;
                }
                st.delayAt = write;
                break;
            }
        }
    }
    if (lowpassOn_) lowpassState_->biquad.process(io, frames);

    // the meter: the peak falls 24 dB per second, the RMS averages about 0.3 s
    const float seconds = static_cast<float>(frames) / static_cast<float>(rate_);
    const float peakFall = std::pow(10.0f, -24.0f * seconds / 20.0f);
    const float rmsKeep = std::exp(-seconds / 0.3f);
    for (int c = 0; c < 2; ++c) {
        float peak = 0.0f, sum = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            const float v = io[i * 2 + c];
            peak = std::max(peak, std::fabs(v));
            sum += v * v;
        }
        if (peak > 1.0f) clipped_.store(true, std::memory_order_relaxed);
        peakHold_[c] = std::max(peak, peakHold_[c] * peakFall);
        if (peakHold_[c] < 1e-6f) peakHold_[c] = 0.0f;
        meanSquare_[c] = meanSquare_[c] * rmsKeep + (frames ? sum / static_cast<float>(frames) : 0.0f) * (1.0f - rmsKeep);
        if (meanSquare_[c] < 1e-12f) meanSquare_[c] = 0.0f;
        peak_[c].store(peakHold_[c], std::memory_order_relaxed);
        rms_[c].store(std::sqrt(meanSquare_[c]), std::memory_order_relaxed);
    }
    reduction_.store(reduction >= 1.0f ? 0.0f : 20.0f * std::log10(std::max(reduction, 1e-6f)), std::memory_order_relaxed);
}

MeterLevels BusStrip::levels() {
    MeterLevels l;
    for (int c = 0; c < 2; ++c) {
        l.peak[c] = peak_[c].load(std::memory_order_relaxed);
        l.rms[c] = rms_[c].load(std::memory_order_relaxed);
    }
    l.clipped = clipped_.exchange(false, std::memory_order_relaxed);
    return l;
}

}  // namespace me::audio
