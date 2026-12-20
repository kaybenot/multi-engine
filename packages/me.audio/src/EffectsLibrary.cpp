// The effects of the audio workstation's stage 3 (docs/design/audio-workstation.md, section 4): utility, a
// multi-band EQ and a multi-mode filter, dynamics, two reverbs, modulation effects, distortion, a pitch shifter
// and meters. Each is a plugin (me/audio/Plugin.h) like any other, with presets.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "DspKit.h"
#include "Fft.h"
#include "me/assets/AssetDatabase.h"
#include "me/audio/EffectMath.h"
#include "me/audio/Loudness.h"
#include "me/audio/Plugin.h"
#include "me/audio/SoundFile.h"

namespace me::audio {

namespace {

using namespace dsp;

template <class T>
std::unique_ptr<AudioEffect> make() {
    return std::make_unique<T>();
}

// ==================================================================================== utility

const ParamInfo kGainParams[] = {
    {"gain", "Gain", "dB", -60.0f, 24.0f, 0.0f, ParamScale::Decibel},
    {"invert", "Invert phase", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle},
};

class GainEffect final : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}
    void process(const ProcessContext& c) override {
        const float sign = c.params[1].end > 0.5f ? -1.0f : 1.0f;
        const float g0 = dbToLin(c.params[0].start) * sign, g1 = dbToLin(c.params[0].end) * sign;
        const float step = (g1 - g0) / static_cast<float>(std::max<uint32_t>(1, c.frames));
        for (uint32_t ch = 0; ch < c.channels; ++ch) {
            float g = g0;
            for (uint32_t i = 0; i < c.frames; ++i, g += step) c.out[ch][i] = c.in[ch][i] * g;
        }
    }
};

const ParamInfo kStereoParams[] = {
    {"pan", "Pan", "", -1.0f, 1.0f, 0.0f},
    {"width", "Width", "%", 0.0f, 2.0f, 1.0f},
    {"swap", "Swap channels", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle},
    {"mono", "Mono", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle},
};

// Width (mid / side), balance, swapping and summing of the two channels.
class StereoEffect final : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}
    void process(const ProcessContext& c) override {
        const bool swap = c.params[2].end > 0.5f, mono = c.params[3].end > 0.5f;
        for (uint32_t i = 0; i < c.frames; ++i) {
            float l = c.in[0][i], r = c.in[1][i];
            const float width = mono ? 0.0f : c.param(1, i);
            const float mid = 0.5f * (l + r), side = 0.5f * (l - r) * width;
            l = mid + side;
            r = mid - side;
            const float pan = c.param(0, i);  // balance: the far side gets quieter
            if (pan > 0.0f) l *= 1.0f - pan;
            else r *= 1.0f + pan;
            if (swap) std::swap(l, r);
            c.out[0][i] = l;
            c.out[1][i] = r;
        }
    }
};

// ==================================================================================== EQ

const char* const kBandTypes[] = {"Bell", "Low shelf", "High shelf", "Low cut 12 dB", "Low cut 24 dB", "High cut 12 dB", "High cut 24 dB", "Notch"};
constexpr int kEqBands = 8;
constexpr float kEqDefaultFreq[kEqBands] = {40.0f, 120.0f, 350.0f, 900.0f, 2200.0f, 5000.0f, 10000.0f, 16000.0f};
constexpr int kEqDefaultType[kEqBands] = {3, 1, 0, 0, 0, 0, 2, 5};

// 8 bands x (on, type, frequency, gain, q)
struct EqParams {
    ParamInfo params[kEqBands * 5];
    std::string ids[kEqBands * 5];
    std::string groups[kEqBands];
    EqParams() {
        static const char* names[5] = {"On", "Type", "Frequency", "Gain", "Q"};
        for (int b = 0; b < kEqBands; ++b) {
            groups[b] = "Band " + std::to_string(b + 1);
            for (int k = 0; k < 5; ++k) ids[b * 5 + k] = "band" + std::to_string(b + 1) + "." + (k == 0 ? "on" : k == 1 ? "type" : k == 2 ? "frequency" : k == 3 ? "gain" : "q");
            ParamInfo* p = &params[b * 5];
            p[0] = {ids[b * 5].c_str(), names[0], "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, true, 0.02f, groups[b].c_str()};
            p[1] = {ids[b * 5 + 1].c_str(), names[1], "", 0.0f, 7.0f, static_cast<float>(kEqDefaultType[b]), ParamScale::Linear, ParamType::Choice, kBandTypes, 8, false, 0.0f, groups[b].c_str()};
            p[2] = {ids[b * 5 + 2].c_str(), names[2], "Hz", 20.0f, 20000.0f, kEqDefaultFreq[b], ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.03f, groups[b].c_str()};
            p[3] = {ids[b * 5 + 3].c_str(), names[3], "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.03f, groups[b].c_str()};
            p[4] = {ids[b * 5 + 4].c_str(), names[4], "", 0.1f, 18.0f, 0.707f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.03f, groups[b].c_str()};
        }
    }
};
const EqParams& eqParams() {
    static const EqParams p;
    return p;
}

class EqEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        spectrum_.prepare(sampleRate);
        for (auto& b : last_) b = {-1, -1, -1, -1, -1};
    }
    void reset() override {
        for (auto& band : sections_)
            for (auto& s : band) s.clear();
    }
    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.channels; ++ch)
            if (c.out[ch] != c.in[ch]) std::memcpy(c.out[ch], c.in[ch], sizeof(float) * c.frames);
        for (int b = 0; b < kEqBands; ++b) {
            const ParamValue* p = c.params + b * 5;
            if (p[0].end < 0.5f) continue;
            const std::array<float, 5> now = {p[0].end, p[1].end, p[2].end, p[3].end, p[4].end};
            if (now != last_[b]) {
                design(b, static_cast<int>(now[1] + 0.5f), now[2], now[3], now[4]);
                last_[b] = now;
            }
            for (int s = 0; s < sectionsOf_[b]; ++s)
                for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) sections_[b][s].run(c.out[ch], c.frames, static_cast<int>(ch));
        }
        spectrum_.feed(c.out, c.channels, c.frames);
    }
    float readout(int index) const override { return spectrum_.band(index); }

    // The sections of a band (also what the editor's curve is computed with).
    static int designBand(Biquad* out, int type, float rate, float frequency, float gainDb, float q) {
        switch (type) {
            case 1: out[0].set(Biquad::LowShelf, rate, frequency, q, gainDb); return 1;
            case 2: out[0].set(Biquad::HighShelf, rate, frequency, q, gainDb); return 1;
            case 3: out[0].set(Biquad::Highpass, rate, frequency, 0.7071f); return 1;
            case 4: out[0].set(Biquad::Highpass, rate, frequency, 0.5412f), out[1].set(Biquad::Highpass, rate, frequency, 1.3066f); return 2;
            case 5: out[0].set(Biquad::Lowpass, rate, frequency, 0.7071f); return 1;
            case 6: out[0].set(Biquad::Lowpass, rate, frequency, 0.5412f), out[1].set(Biquad::Lowpass, rate, frequency, 1.3066f); return 2;
            case 7: out[0].set(Biquad::Notch, rate, frequency, q); return 1;
            default: out[0].set(Biquad::Peak, rate, frequency, q, gainDb); return 1;
        }
    }

private:
    void design(int b, int type, float frequency, float gainDb, float q) {
        // keep the filter state (no click) when only coefficients change
        Biquad fresh[2];
        sectionsOf_[b] = designBand(fresh, type, rate_, frequency, gainDb, q);
        for (int s = 0; s < 2; ++s) {
            sections_[b][s].b0 = fresh[s].b0, sections_[b][s].b1 = fresh[s].b1, sections_[b][s].b2 = fresh[s].b2;
            sections_[b][s].a1 = fresh[s].a1, sections_[b][s].a2 = fresh[s].a2;
        }
    }
    float rate_ = 48000.0f;
    Biquad sections_[kEqBands][2];
    int sectionsOf_[kEqBands] = {};
    std::array<float, 5> last_[kEqBands];
    SpectrumTap spectrum_;
};

// ==================================================================================== filter

const char* const kFilterModes[] = {"Low-pass", "High-pass", "Band-pass", "Notch"};
const char* const kFilterSlopes[] = {"12 dB / octave", "24 dB / octave"};
const ParamInfo kFilterParams[] = {
    {"mode", "Mode", "", 0.0f, 3.0f, 0.0f, ParamScale::Linear, ParamType::Choice, kFilterModes, 4, false},
    {"cutoff", "Cutoff", "Hz", 20.0f, 20000.0f, 2000.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.03f},
    {"resonance", "Resonance", "%", 0.0f, 1.0f, 0.2f},
    {"slope", "Slope", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Choice, kFilterSlopes, 2, false},
};

// A state-variable filter whose cutoff follows every sample (sweeps driven by a parameter stay smooth).
class FilterEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override {
        a_.clear();
        b_.clear();
    }
    void process(const ProcessContext& c) override {
        const int mode = static_cast<int>(c.params[0].end + 0.5f);
        const bool steep = c.params[3].end > 0.5f;
        const float res = std::clamp(c.params[2].end, 0.0f, 1.0f);
        const float q = 0.5f + res * res * 19.5f;
        for (uint32_t i = 0; i < c.frames; i += 16) {
            const uint32_t n = std::min<uint32_t>(16, c.frames - i);
            const float cutoff = c.param(1, i + n / 2);
            a_.set(rate_, cutoff, steep ? std::sqrt(q) : q);
            if (steep) b_.set(rate_, cutoff, std::sqrt(q));
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch)
                for (uint32_t k = i; k < i + n; ++k) {
                    float y = a_.tick(c.in[ch][k], static_cast<int>(ch), mode);
                    if (steep) y = b_.tick(y, static_cast<int>(ch), mode);
                    c.out[ch][k] = y;
                }
        }
        a_.flush();
        b_.flush();
    }

private:
    float rate_ = 48000.0f;
    Svf a_, b_;
};

// ==================================================================================== dynamics

const ParamInfo kGateParams[] = {
    {"threshold", "Threshold", "dB", -80.0f, 0.0f, -40.0f, ParamScale::Decibel},
    {"ratio", "Ratio", ":1", 1.0f, 20.0f, 20.0f, ParamScale::Log},
    {"range", "Range", "dB", -80.0f, 0.0f, -80.0f, ParamScale::Decibel},
    {"attack", "Attack", "s", 0.0001f, 0.1f, 0.001f, ParamScale::Log},
    {"hold", "Hold", "s", 0.0f, 1.0f, 0.05f},
    {"release", "Release", "s", 0.005f, 2.0f, 0.1f, ParamScale::Log},
};

// A noise gate (ratio 20) or a downward expander (lower ratios): below the threshold the sound is turned down,
// at most by the range.
class GateEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override {
        env_ = 0.0f;
        gain_ = 1.0f;
        hold_ = 0;
    }
    void process(const ProcessContext& c) override {
        const float threshold = dbToLin(c.params[0].end), ratio = std::max(1.0f, c.params[1].end), floor = dbToLin(c.params[2].end);
        const float attack = coef(c.params[3].end, rate_), release = coef(c.params[5].end, rate_);
        const uint32_t hold = static_cast<uint32_t>(c.params[4].end * rate_);
        const float detect = coef(0.002f, rate_);
        float lowest = 1.0f;
        for (uint32_t i = 0; i < c.frames; ++i) {
            float level = 0.0f;
            for (uint32_t ch = 0; ch < c.channels; ++ch) level = std::max(level, std::fabs(c.in[ch][i]));
            env_ = level > env_ ? level : level + (env_ - level) * detect;
            float target = 1.0f;
            if (env_ >= threshold) {
                hold_ = hold;
            } else if (hold_ > 0) {
                --hold_;
            } else {
                target = std::max(floor, env_ > 1e-9f ? std::pow(env_ / threshold, ratio - 1.0f) : 0.0f);
            }
            gain_ = target > gain_ ? target + (gain_ - target) * attack : target + (gain_ - target) * release;
            lowest = std::min(lowest, gain_);
            for (uint32_t ch = 0; ch < c.channels; ++ch) c.out[ch][i] = c.in[ch][i] * gain_;
        }
        env_ = flushTiny(env_);
        reduction_ = linToDb(lowest);
    }
    float readout(int) const override { return reduction_; }

private:
    float rate_ = 48000.0f, env_ = 0.0f, gain_ = 1.0f, reduction_ = 0.0f;
    uint32_t hold_ = 0;
};

const ParamInfo kMultibandParams[] = {
    {"lowCross", "Low / mid", "Hz", 40.0f, 1000.0f, 200.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.05f, "Crossovers"},
    {"highCross", "Mid / high", "Hz", 1000.0f, 12000.0f, 3000.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.05f, "Crossovers"},
    {"low.threshold", "Threshold", "dB", -60.0f, 0.0f, -20.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Low"},
    {"low.ratio", "Ratio", ":1", 1.0f, 20.0f, 3.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Low"},
    {"low.gain", "Gain", "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Low"},
    {"mid.threshold", "Threshold", "dB", -60.0f, 0.0f, -20.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Mid"},
    {"mid.ratio", "Ratio", ":1", 1.0f, 20.0f, 3.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Mid"},
    {"mid.gain", "Gain", "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Mid"},
    {"high.threshold", "Threshold", "dB", -60.0f, 0.0f, -20.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "High"},
    {"high.ratio", "Ratio", ":1", 1.0f, 20.0f, 3.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "High"},
    {"high.gain", "Gain", "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "High"},
    {"attack", "Attack", "s", 0.0005f, 0.2f, 0.01f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Timing"},
    {"release", "Release", "s", 0.01f, 2.0f, 0.15f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Timing"},
};

// Three bands split by Linkwitz-Riley crossovers (4th order: they sum back flat), each with a compressor of its own.
class MultibandEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t maxFrames, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        for (auto& b : band_) b.assign(static_cast<size_t>(maxFrames), 0.0f);
        lowF_ = highF_ = -1.0f;
    }
    void reset() override {
        for (auto& f : filters_) f.clear();
        for (auto& e : env_) e = 0.0f;
    }
    void process(const ProcessContext& c) override {
        const float lowF = c.params[0].end, highF = std::max(c.params[1].end, lowF * 1.5f);
        if (lowF != lowF_ || highF != highF_) {
            // LR4 = two Butterworth sections in a row, at each crossover; the low band also passes through an all-pass
            // at the high crossover (its low-pass + high-pass) so the three bands stay in phase
            for (int k = 0; k < 2; ++k) {
                filters_[0 + k].set(Biquad::Lowpass, rate_, lowF, 0.7071f);
                filters_[2 + k].set(Biquad::Highpass, rate_, lowF, 0.7071f);
                filters_[4 + k].set(Biquad::Lowpass, rate_, highF, 0.7071f);
                filters_[6 + k].set(Biquad::Highpass, rate_, highF, 0.7071f);
                filters_[8 + k].set(Biquad::Lowpass, rate_, highF, 0.7071f);
                filters_[10 + k].set(Biquad::Highpass, rate_, highF, 0.7071f);
            }
            lowF_ = lowF;
            highF_ = highF;
        }
        const float attack = coef(c.params[11].end, rate_), release = coef(c.params[12].end, rate_);
        float lowest = 1.0f;
        for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
            const int cc = static_cast<int>(ch);
            float* low = band_[0].data();
            float* mid = band_[1].data();
            float* high = band_[2].data();
            float* tmp = band_[3].data();
            std::memcpy(low, c.in[ch], sizeof(float) * c.frames);
            std::memcpy(mid, c.in[ch], sizeof(float) * c.frames);
            filters_[0].run(low, c.frames, cc), filters_[1].run(low, c.frames, cc);  // low = LP(low cross)
            filters_[2].run(mid, c.frames, cc), filters_[3].run(mid, c.frames, cc);  // rest = HP(low cross)
            std::memcpy(high, mid, sizeof(float) * c.frames);
            filters_[4].run(mid, c.frames, cc), filters_[5].run(mid, c.frames, cc);    // mid = LP(high cross) of the rest
            filters_[6].run(high, c.frames, cc), filters_[7].run(high, c.frames, cc);  // high = HP(high cross) of the rest
            std::memcpy(tmp, low, sizeof(float) * c.frames);  // the low band's all-pass at the high crossover
            filters_[8].run(low, c.frames, cc), filters_[9].run(low, c.frames, cc);
            filters_[10].run(tmp, c.frames, cc), filters_[11].run(tmp, c.frames, cc);
            for (uint32_t i = 0; i < c.frames; ++i) low[i] += tmp[i];
            float* bands[3] = {low, mid, high};
            for (int b = 0; b < 3; ++b) {
                const float threshold = dbToLin(c.params[2 + b * 3].end), ratio = std::max(1.0f, c.params[3 + b * 3].end), gain = dbToLin(c.params[4 + b * 3].end);
                float& env = env_[b * 2 + cc];
                for (uint32_t i = 0; i < c.frames; ++i) {
                    const float level = std::fabs(bands[b][i]);
                    env = level > env ? level + (env - level) * attack : level + (env - level) * release;
                    float g = env > threshold ? std::pow(env / threshold, 1.0f / ratio - 1.0f) : 1.0f;
                    lowest = std::min(lowest, g);
                    bands[b][i] *= g * gain;
                }
                env = flushTiny(env);
            }
            for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = low[i] + mid[i] + high[i];
        }
        reduction_ = linToDb(lowest);
    }
    float readout(int) const override { return reduction_; }

private:
    float rate_ = 48000.0f, lowF_ = -1.0f, highF_ = -1.0f, reduction_ = 0.0f;
    Biquad filters_[12];
    std::vector<float> band_[4];
    float env_[6] = {};
};

const ParamInfo kLookaheadParams[] = {
    {"threshold", "Ceiling", "dB", -24.0f, 0.0f, -1.0f, ParamScale::Decibel},
    {"release", "Release", "s", 0.005f, 2.0f, 0.1f, ParamScale::Log},
};

// A limiter that sees 5 ms ahead: the gain is already down when a peak arrives, so nothing passes the ceiling and
// the gain never drops within a sample. Its latency is those 5 ms (tracks of an event are aligned for it).
class LookaheadLimiterEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        ahead_ = std::max<uint32_t>(1, static_cast<uint32_t>(0.005f * rate_));
        for (auto& l : line_) l.assign(ahead_, 0.0f);
        need_.assign(ahead_, 1.0f);
        reset();
    }
    void reset() override {
        for (auto& l : line_) std::fill(l.begin(), l.end(), 0.0f);
        std::fill(need_.begin(), need_.end(), 1.0f);
        at_ = 0;
        gain_ = 1.0f;
    }
    void process(const ProcessContext& c) override {
        const float ceiling = dbToLin(c.params[0].end), release = coef(c.params[1].end, rate_);
        float lowest = 1.0f;
        for (uint32_t i = 0; i < c.frames; ++i) {
            float level = 0.0f;
            for (uint32_t ch = 0; ch < c.channels; ++ch) level = std::max(level, std::fabs(c.in[ch][i]));
            need_[at_] = level > ceiling ? ceiling / level : 1.0f;
            // the lowest gain any sample in the window needs (a short window: a plain scan)
            float wanted = 1.0f;
            for (float n : need_) wanted = std::min(wanted, n);
            gain_ = wanted < gain_ ? wanted : wanted + (gain_ - wanted) * release;
            lowest = std::min(lowest, gain_);
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float delayed = line_[ch][at_];
                line_[ch][at_] = c.in[ch][i];
                c.out[ch][i] = delayed * gain_;
            }
            if (++at_ >= ahead_) at_ = 0;
        }
        reduction_ = linToDb(lowest);
    }
    uint32_t latencyFrames() const override { return ahead_; }
    float readout(int) const override { return reduction_; }

private:
    float rate_ = 48000.0f, gain_ = 1.0f, reduction_ = 0.0f;
    uint32_t ahead_ = 240, at_ = 0;
    std::vector<float> line_[2], need_;
};

// ==================================================================================== reverbs

const ParamInfo kRoomParams[] = {
    {"decay", "Decay", "s", 0.1f, 20.0f, 1.8f, ParamScale::Log},
    {"size", "Size", "%", 0.3f, 2.0f, 1.0f},
    {"predelay", "Pre-delay", "s", 0.0f, 0.2f, 0.02f},
    {"damping", "Damping", "%", 0.0f, 1.0f, 0.4f},
    {"modulation", "Modulation", "%", 0.0f, 1.0f, 0.3f},
    {"lowcut", "Low cut", "Hz", 20.0f, 1000.0f, 80.0f, ParamScale::Log},
    {"highcut", "High cut", "Hz", 1000.0f, 20000.0f, 12000.0f, ParamScale::Log},
    {"width", "Width", "%", 0.0f, 1.0f, 1.0f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.25f},
};

// A feedback delay network of 8 lines with a Householder matrix: a dense, smooth room. Pre-delay, a filter on the
// input, damping in the loop (highs die faster), slow modulation of two lines (no metallic ring).
class RoomReverbEffect final : public AudioEffect {
public:
    static constexpr int kLines = 8;
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        for (auto& l : lines_) l.allocate(static_cast<size_t>(0.2f * rate_));  // 2 x 67 ms at the largest size, plus modulation
        predelay_.allocate(static_cast<size_t>(0.21f * rate_));
        reset();
    }
    void reset() override {
        for (auto& l : lines_) l.clear();
        predelay_.clear();
        for (auto& d : damp_) d = 0.0f;
        inLow_[0] = inLow_[1] = inHigh_[0] = inHigh_[1] = 0.0f;
    }
    void process(const ProcessContext& c) override {
        static const float kBaseMs[kLines] = {29.7f, 37.1f, 41.1f, 43.7f, 47.9f, 53.3f, 59.9f, 67.1f};
        decay_ = std::max(0.1f, c.params[0].end);
        const float size = c.params[1].end;
        float lengths[kLines], gains[kLines];
        for (int k = 0; k < kLines; ++k) {
            lengths[k] = kBaseMs[k] * 0.001f * size * rate_;
            gains[k] = std::pow(10.0f, -3.0f * lengths[k] / (decay_ * rate_));  // -60 dB after `decay` seconds
        }
        const float predelay = c.params[2].end * rate_;
        const float damping = std::clamp(c.params[3].end, 0.0f, 0.95f);
        const float modDepth = c.params[4].end * 0.0008f * rate_;
        const float lowA = std::exp(-kTwoPi * c.params[5].end / rate_), highA = std::exp(-kTwoPi * c.params[6].end / rate_);
        const float width = c.params[7].end, mix = c.params[8].end;
        const float wet = mix, dry = 1.0f - mix;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float inL = c.in[0][i], inR = c.channels > 1 ? c.in[1][i] : inL;
            float x = 0.5f * (inL + inR);
            // the input: a low cut and a high cut (one-pole each), then the pre-delay
            inLow_[0] = x + (inLow_[0] - x) * lowA;
            x -= inLow_[0];
            inHigh_[0] = x + (inHigh_[0] - x) * highA;
            x = inHigh_[0];
            predelay_.push(x);
            x = predelay > 0.5f ? predelay_.read(predelay) : x;
            // the lines' outputs, damped
            float out[kLines];
            const float mod = static_cast<float>(lfo_.next(0.37, rate_, 0));
            float sum = 0.0f;
            for (int k = 0; k < kLines; ++k) {
                const float extra = k == 1 ? mod * modDepth : k == 5 ? -mod * modDepth : 0.0f;
                float y = lines_[k].read(lengths[k] + extra);
                damp_[k] = y + (damp_[k] - y) * damping;
                out[k] = damp_[k] * gains[k];
                sum += out[k];
            }
            // Householder: y - 2 / N * sum, then the input in, alternating signs
            const float h = sum * (2.0f / kLines);
            for (int k = 0; k < kLines; ++k) lines_[k].push(flushTiny(out[k] - h + (k & 1 ? -x : x) * 0.35f));
            float l = (out[0] - out[2] + out[4] - out[6] + out[1] * 0.5f) * 0.5f;
            float r = (out[1] - out[3] + out[5] - out[7] + out[2] * 0.5f) * 0.5f;
            const float m = 0.5f * (l + r), s = 0.5f * (l - r) * width;
            l = m + s;
            r = m - s;
            c.out[0][i] = inL * dry + l * wet;
            if (c.outChannels > 1) c.out[1][i] = inR * dry + r * wet;
        }
    }
    uint32_t tailFrames() const override { return static_cast<uint32_t>(std::min(30.0f, decay_ + 0.25f) * rate_); }

private:
    float rate_ = 48000.0f, decay_ = 1.8f;
    DelayLine lines_[kLines];
    DelayLine predelay_;
    float damp_[kLines] = {};
    float inLow_[2] = {}, inHigh_[2] = {};
    Lfo lfo_;
};

const ParamInfo kConvolutionParams[] = {
    {"mix", "Mix", "%", 0.0f, 1.0f, 1.0f},
    {"gain", "Gain", "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel},
};

}  // namespace

// The sound an effect's state names (an impulse response): AudioEngine.cpp resolves the asset id through the
// active asset database and decodes the file at the engine's rate. Control thread.
std::shared_ptr<SoundData> loadPluginSound(AssetId id, uint32_t sampleRate);

namespace {

// Convolution with an impulse response from Audio/Sources (state: {"ir": "<asset id>"}): uniformly partitioned
// (128-frame partitions, overlap-save in the frequency domain), so its latency is one partition.
class ConvolutionEffect final : public AudioEffect {
public:
    static constexpr uint32_t kPart = 128;
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = sampleRate;
        fft_.resize(kPart * 2);
        build();
    }
    void reset() override {
        for (auto& f : fdl_) std::fill(f.begin(), f.end(), std::complex<float>{});
        for (auto& b : inBuf_) std::fill(b.begin(), b.end(), 0.0f);
        for (auto& b : outBuf_) std::fill(b.begin(), b.end(), 0.0f);
        fill_ = 0;
    }
    bool loadState(const nlohmann::json& state) override {
        state_ = state;
        build();
        return true;
    }
    bool saveState(nlohmann::json& out) const override {
        if (state_.is_null()) return false;
        out = state_;
        return true;
    }
    void process(const ProcessContext& c) override {
        const float mix = c.params[0].end, gain = dbToLin(c.params[1].end);
        for (uint32_t i = 0; i < c.frames; ++i) {
            for (uint32_t ch = 0; ch < 2; ++ch) inBuf_[ch][kPart + fill_] = c.in[std::min(ch, c.channels - 1)][i];
            const float dry0 = c.in[0][i], dry1 = c.in[std::min(1u, c.channels - 1)][i];
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float wetSample = outBuf_[ch][fill_] * gain;
                c.out[ch][i] = (ch == 0 ? dry0 : dry1) * (1.0f - mix) + wetSample * mix;
            }
            if (++fill_ == kPart) {
                fill_ = 0;
                block(c.channels);
            }
        }
    }
    uint32_t latencyFrames() const override { return kPart; }
    uint32_t tailFrames() const override { return static_cast<uint32_t>(parts_ * kPart); }

private:
    // the impulse response in partitions (frequency domain), from the state's sound
    void build() {
        parts_ = 0;
        for (auto& h : h_) h.clear();
        for (int ch = 0; ch < 2; ++ch) {
            inBuf_[ch].assign(kPart * 2, 0.0f);
            outBuf_[ch].assign(kPart, 0.0f);
        }
        work_.assign(kPart * 2, {});
        if (!state_.is_object() || !state_.contains("ir") || !state_["ir"].is_string() || rate_ == 0) return;
        const auto ir = loadPluginSound(AssetDatabase::idFromString(state_["ir"].get<std::string>()), rate_);
        if (!ir || ir->frames == 0) return;
        const uint64_t frames = std::min<uint64_t>(ir->frames, static_cast<uint64_t>(rate_) * 20);  // 20 s at most
        parts_ = static_cast<uint32_t>((frames + kPart - 1) / kPart);
        // normalized so the response's energy is about 1 (a loud IR does not blow the output up)
        double energy = 0.0;
        for (uint64_t i = 0; i < frames * ir->channels; ++i) energy += static_cast<double>(ir->samples[i]) * ir->samples[i];
        const float norm = energy > 0.0 ? static_cast<float>(1.0 / std::sqrt(energy / std::max<uint32_t>(1, ir->channels))) : 1.0f;
        for (int ch = 0; ch < 2; ++ch) {
            const uint32_t src = std::min<uint32_t>(static_cast<uint32_t>(ch), ir->channels - 1);
            h_[ch].assign(static_cast<size_t>(parts_) * kPart * 2, {});
            fdl_[ch].assign(static_cast<size_t>(parts_) * kPart * 2, {});
            for (uint32_t p = 0; p < parts_; ++p) {
                std::complex<float>* H = &h_[ch][static_cast<size_t>(p) * kPart * 2];
                for (uint32_t k = 0; k < kPart; ++k) {
                    const uint64_t at = static_cast<uint64_t>(p) * kPart + k;
                    H[k] = {at < frames ? ir->samples[at * ir->channels + src] * norm : 0.0f, 0.0f};
                }
                fft_.transform(H, false);
            }
        }
        fdlAt_ = 0;
    }
    void block(uint32_t channels) {
        if (parts_ == 0) {
            for (auto& b : outBuf_) std::fill(b.begin(), b.end(), 0.0f);
            for (auto& b : inBuf_) std::memmove(b.data(), b.data() + kPart, sizeof(float) * kPart);
            return;
        }
        fdlAt_ = (fdlAt_ + parts_ - 1) % parts_;
        for (uint32_t ch = 0; ch < 2; ++ch) {
            if (ch >= channels && ch > 0) {  // mono: the second channel is the first
                outBuf_[1] = outBuf_[0];
                continue;
            }
            // the newest 2 partitions of input, to the frequency domain, into the delay line
            std::complex<float>* X = &fdl_[ch][static_cast<size_t>(fdlAt_) * kPart * 2];
            for (uint32_t k = 0; k < kPart * 2; ++k) X[k] = {inBuf_[ch][k], 0.0f};
            fft_.transform(X, false);
            std::fill(work_.begin(), work_.end(), std::complex<float>{});
            for (uint32_t p = 0; p < parts_; ++p) {
                const std::complex<float>* Xp = &fdl_[ch][static_cast<size_t>((fdlAt_ + p) % parts_) * kPart * 2];
                const std::complex<float>* Hp = &h_[ch][static_cast<size_t>(p) * kPart * 2];
                for (uint32_t k = 0; k < kPart * 2; ++k) work_[k] += Xp[k] * Hp[k];
            }
            fft_.transform(work_.data(), true);
            for (uint32_t k = 0; k < kPart; ++k) outBuf_[ch][k] = work_[kPart + k].real();
            std::memmove(inBuf_[ch].data(), inBuf_[ch].data() + kPart, sizeof(float) * kPart);
        }
    }
    uint32_t rate_ = 0;
    nlohmann::json state_;
    Fft fft_;
    uint32_t parts_ = 0, fill_ = 0, fdlAt_ = 0;
    std::vector<std::complex<float>> h_[2], fdl_[2], work_;
    std::vector<float> inBuf_[2], outBuf_[2];
};

// ==================================================================================== modulation

const ParamInfo kChorusParams[] = {
    {"rate", "Rate", "Hz", 0.02f, 5.0f, 0.4f, ParamScale::Log},
    {"depth", "Depth", "s", 0.0f, 0.012f, 0.003f},
    {"delay", "Delay", "s", 0.002f, 0.03f, 0.012f, ParamScale::Log},
    {"feedback", "Feedback", "%", 0.0f, 0.9f, 0.0f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.5f},
};
const ParamInfo kFlangerParams[] = {
    {"rate", "Rate", "Hz", 0.02f, 5.0f, 0.2f, ParamScale::Log},
    {"depth", "Depth", "s", 0.0f, 0.005f, 0.002f},
    {"delay", "Delay", "s", 0.0001f, 0.01f, 0.001f, ParamScale::Log},
    {"feedback", "Feedback", "%", -0.95f, 0.95f, 0.6f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.5f},
};

// A modulated delay: chorus (longer, no feedback) and flanger (short, with feedback). Stereo: the two channels'
// oscillators are a quarter turn apart.
class ModDelayEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        for (auto& l : line_) l.allocate(static_cast<size_t>(0.05f * rate_));
    }
    void reset() override {
        for (auto& l : line_) l.clear();
        fb_[0] = fb_[1] = 0.0f;
    }
    void process(const ProcessContext& c) override {
        const double hz = c.params[0].end;
        const float depth = c.params[1].end * rate_, delay = c.params[2].end * rate_, feedback = c.params[3].end, mix = c.params[4].end;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const double phase = lfo_.phase;
            lfo_.next(hz, rate_, 0);
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float m = Lfo::shapeAt(phase + ch * 0.25, 0);
                const float x = c.in[ch][i];
                line_[ch].push(flushTiny(x + fb_[ch] * feedback));
                const float y = line_[ch].read(std::max(1.0f, delay + depth * 0.5f * (1.0f + m)));
                fb_[ch] = y;
                c.out[ch][i] = x * (1.0f - mix) + y * mix;
            }
        }
    }

private:
    float rate_ = 48000.0f;
    DelayLine line_[2];
    float fb_[2] = {};
    Lfo lfo_;
};

const char* const kPhaserStages[] = {"4", "6", "8", "12"};
const ParamInfo kPhaserParams[] = {
    {"rate", "Rate", "Hz", 0.02f, 5.0f, 0.3f, ParamScale::Log},
    {"depth", "Depth", "%", 0.0f, 1.0f, 0.7f},
    {"center", "Center", "Hz", 200.0f, 5000.0f, 1000.0f, ParamScale::Log},
    {"stages", "Stages", "", 0.0f, 3.0f, 1.0f, ParamScale::Linear, ParamType::Choice, kPhaserStages, 4, false},
    {"feedback", "Feedback", "%", 0.0f, 0.9f, 0.4f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.5f},
};

// First-order all-passes in a row whose corner sweeps with an oscillator: notches that move.
class PhaserEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override {
        std::memset(z_, 0, sizeof(z_));
        fb_[0] = fb_[1] = 0.0f;
    }
    void process(const ProcessContext& c) override {
        static const int kCounts[4] = {4, 6, 8, 12};
        const int stages = kCounts[std::clamp(static_cast<int>(c.params[3].end + 0.5f), 0, 3)];
        const double hz = c.params[0].end;
        const float depth = c.params[1].end, center = c.params[2].end, feedback = c.params[4].end, mix = c.params[5].end;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const double phase = lfo_.phase;
            lfo_.next(hz, rate_, 0);
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float m = Lfo::shapeAt(phase + ch * 0.25, 0);
                const float f = std::clamp(center * std::pow(2.0f, m * depth * 2.0f), 50.0f, rate_ * 0.45f);
                const float t = std::tan(kPi * f / rate_);
                const float a = (t - 1.0f) / (t + 1.0f);
                float y = c.in[ch][i] + fb_[ch] * feedback;
                for (int s = 0; s < stages; ++s) {
                    const float o = a * y + z_[ch][s];
                    z_[ch][s] = flushTiny(y - a * o);
                    y = o;
                }
                fb_[ch] = flushTiny(y);
                c.out[ch][i] = c.in[ch][i] * (1.0f - mix) + y * mix;
            }
        }
    }

private:
    float rate_ = 48000.0f;
    float z_[2][12] = {};
    float fb_[2] = {};
    Lfo lfo_;
};

const char* const kLfoShapes[] = {"Sine", "Triangle", "Square"};
const ParamInfo kTremoloParams[] = {
    {"rate", "Rate", "Hz", 0.1f, 20.0f, 5.0f, ParamScale::Log},
    {"sync", "Sync", "", 0.0f, static_cast<float>(kSyncCount - 1), 0.0f, ParamScale::Linear, ParamType::Choice, syncNames(), kSyncCount, false},
    {"depth", "Depth", "%", 0.0f, 1.0f, 0.5f},
    {"shape", "Shape", "", 0.0f, 2.0f, 0.0f, ParamScale::Linear, ParamType::Choice, kLfoShapes, 3, false},
    {"autopan", "Auto-pan", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle},
};

// The level goes up and down with an oscillator (or, auto-pan, from one side to the other); synced to the tempo when
// the event has one.
class TremoloEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override { lfo_.phase = 0.0; }
    void process(const ProcessContext& c) override {
        const int sync = static_cast<int>(c.params[1].end + 0.5f);
        const double period = syncSeconds(sync, c.transport, 1.0 / std::max(0.01f, c.params[0].end));
        const double hz = 1.0 / period;
        const int shape = static_cast<int>(c.params[3].end + 0.5f);
        const bool pan = c.params[4].end > 0.5f && c.channels > 1;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float depth = c.param(2, i);
            const float m = lfo_.next(hz, rate_, shape);  // -1..1
            if (pan) {
                const float p = 0.5f * (1.0f + m * depth);  // 0 left .. 1 right
                c.out[0][i] = c.in[0][i] * std::cos(p * kPi * 0.5f) * 1.4142f;
                c.out[1][i] = c.in[1][i] * std::sin(p * kPi * 0.5f) * 1.4142f;
            } else {
                const float g = 1.0f - depth * 0.5f * (1.0f - m);
                for (uint32_t ch = 0; ch < c.channels; ++ch) c.out[ch][i] = c.in[ch][i] * g;
            }
        }
    }

private:
    float rate_ = 48000.0f;
    Lfo lfo_;
};

// ==================================================================================== distortion

const char* const kDriveShapes[] = {"Soft", "Hard", "Tube", "Fold"};
const ParamInfo kDistortionParams[] = {
    {"drive", "Drive", "dB", 0.0f, 40.0f, 12.0f},
    {"shape", "Shape", "", 0.0f, 3.0f, 0.0f, ParamScale::Linear, ParamType::Choice, kDriveShapes, 4, false},
    {"tone", "Tone", "Hz", 500.0f, 20000.0f, 8000.0f, ParamScale::Log},
    {"output", "Output", "dB", -24.0f, 12.0f, -6.0f, ParamScale::Decibel},
    {"mix", "Mix", "%", 0.0f, 1.0f, 1.0f},
};

class DistortionEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override { tone_[0] = tone_[1] = 0.0f; }
    static float shape(float x, int s) {
        switch (s) {
            case 1: return std::clamp(x, -1.0f, 1.0f);
            case 2: return x >= 0.0f ? 1.0f - std::exp(-x) : -0.7f * (1.0f - std::exp(1.4f * x));  // asymmetric: even harmonics
            case 3: {  // folds back over 1
                float y = x;
                for (int k = 0; k < 4 && std::fabs(y) > 1.0f; ++k) y = y > 0.0f ? 2.0f - y : -2.0f - y;
                return y;
            }
            default: return std::tanh(x);
        }
    }
    void process(const ProcessContext& c) override {
        const int s = static_cast<int>(c.params[1].end + 0.5f);
        const float out = dbToLin(c.params[3].end), mix = c.params[4].end;
        const float a = std::exp(-kTwoPi * c.params[2].end / rate_);
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float drive = dbToLin(c.param(0, i));
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float x = c.in[ch][i];
                float y = shape(x * drive, s);
                tone_[ch] = y + (tone_[ch] - y) * a;
                c.out[ch][i] = x * (1.0f - mix) + tone_[ch] * out * mix;
            }
        }
        tone_[0] = flushTiny(tone_[0]);
        tone_[1] = flushTiny(tone_[1]);
    }

private:
    float rate_ = 48000.0f;
    float tone_[2] = {};
};

const ParamInfo kCrusherParams[] = {
    {"bits", "Bits", "", 1.0f, 16.0f, 8.0f, ParamScale::Linear, ParamType::Integer},
    {"downsample", "Downsample", "x", 1.0f, 32.0f, 4.0f, ParamScale::Linear, ParamType::Integer},
    {"mix", "Mix", "%", 0.0f, 1.0f, 1.0f},
};

class BitcrusherEffect final : public AudioEffect {
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {
        held_[0] = held_[1] = 0.0f;
        count_ = 0;
    }
    void process(const ProcessContext& c) override {
        const float steps = std::pow(2.0f, std::clamp(std::round(c.params[0].end), 1.0f, 16.0f) - 1.0f);
        const int every = std::max(1, static_cast<int>(std::round(c.params[1].end)));
        const float mix = c.params[2].end;
        for (uint32_t i = 0; i < c.frames; ++i) {
            const bool take = count_ == 0;
            if (++count_ >= every) count_ = 0;
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                if (take) held_[ch] = std::round(c.in[ch][i] * steps) / steps;
                c.out[ch][i] = c.in[ch][i] * (1.0f - mix) + held_[ch] * mix;
            }
        }
    }

private:
    float held_[2] = {};
    int count_ = 0;
};

// ==================================================================================== pitch

const ParamInfo kPitchParams[] = {
    {"semitones", "Pitch", "st", -24.0f, 24.0f, 0.0f},
    {"cents", "Fine", "ct", -100.0f, 100.0f, 0.0f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 1.0f},
};

// Two read heads moving through a delay line at the new speed, half a window apart, crossfaded with a raised cosine:
// the pitch changes, the length does not. Latency: half a window (about 25 ms).
class PitchShiftEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        window_ = 0.05f * rate_;
        for (auto& l : line_) l.allocate(static_cast<size_t>(window_ * 2.0f) + 8);
        phase_ = 0.0f;
    }
    void reset() override {
        for (auto& l : line_) l.clear();
        phase_ = 0.0f;
    }
    void process(const ProcessContext& c) override {
        const float ratio = std::pow(2.0f, (c.params[0].end + c.params[1].end * 0.01f) / 12.0f);
        const float mix = c.params[2].end;
        const float step = (1.0f - ratio) / window_;  // how fast the heads' delay moves, in windows per frame
        for (uint32_t i = 0; i < c.frames; ++i) {
            phase_ += step;
            phase_ -= std::floor(phase_);
            const float p2 = phase_ + 0.5f - std::floor(phase_ + 0.5f);
            const float w1 = 0.5f - 0.5f * std::cos(kTwoPi * phase_), w2 = 0.5f - 0.5f * std::cos(kTwoPi * p2);
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                line_[ch].push(c.in[ch][i]);
                const float y = line_[ch].read(1.0f + phase_ * window_) * w1 + line_[ch].read(1.0f + p2 * window_) * w2;
                c.out[ch][i] = c.in[ch][i] * (1.0f - mix) + y * mix;
            }
        }
    }
    uint32_t latencyFrames() const override { return static_cast<uint32_t>(window_ * 0.5f); }

private:
    float rate_ = 48000.0f, window_ = 2400.0f, phase_ = 0.0f;
    DelayLine line_[2];
};

// ==================================================================================== meters

// The spectrum of what passes (readouts 0..63, dB) and its peak / RMS (64, 65): for the editor's panel; the sound
// passes unchanged.
class AnalyzerEffect final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { tap_.prepare(sampleRate); }
    void reset() override {}
    void process(const ProcessContext& c) override {
        float peak = 0.0f, sum = 0.0f;
        for (uint32_t ch = 0; ch < c.channels; ++ch) {
            for (uint32_t i = 0; i < c.frames; ++i) {
                const float x = c.in[ch][i];
                peak = std::max(peak, std::fabs(x));
                sum += x * x;
                c.out[ch][i] = x;
            }
        }
        peak_.store(linToDb(peak), std::memory_order_relaxed);
        rms_.store(linToDb(std::sqrt(sum / static_cast<float>(std::max<uint32_t>(1, c.frames * c.channels)))), std::memory_order_relaxed);
        tap_.feed(c.out, c.channels, c.frames);
    }
    float readout(int index) const override {
        if (index == SpectrumTap::kBands) return peak_.load(std::memory_order_relaxed);
        if (index == SpectrumTap::kBands + 1) return rms_.load(std::memory_order_relaxed);
        return tap_.band(index);
    }

private:
    SpectrumTap tap_;
    std::atomic<float> peak_{-120.0f}, rms_{-120.0f};
};

const ParamInfo kLoudnessParams[] = {
    {"reset", "Reset", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
};

// Loudness as it plays (BS.1770): momentary, short-term and integrated LUFS (gated, from a histogram of 400 ms
// blocks), loudness range and true peak. Readouts 0..4. The sound passes unchanged.
class LoudnessEffect final : public AudioEffect {
public:
    static constexpr int kBins = 1000;  // -70 .. +30 LUFS in steps of 0.1 LU
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = sampleRate;
        step_ = std::max<uint32_t>(1, sampleRate / 10);
        // K-weighting at this rate, as Loudness.cpp does
        const double pi = 3.14159265358979323846;
        auto set = [&](Section& s, double b0, double b1, double b2, double a1, double a2) { s.b0 = b0, s.b1 = b1, s.b2 = b2, s.a1 = a1, s.a2 = a2; };
        {
            const double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
            const double k = std::tan(pi * f0 / sampleRate), vh = std::pow(10.0, g / 20.0), vb = std::pow(vh, 0.4996667741545416), a0 = 1.0 + k / q + k * k;
            for (int c = 0; c < 2; ++c)
                set(shelf_[c], (vh + vb * k / q + k * k) / a0, 2.0 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0);
        }
        {
            const double f0 = 38.13547087602444, q = 0.5003270373238773, k = std::tan(pi * f0 / sampleRate), a0 = 1.0 + k / q + k * k;
            for (int c = 0; c < 2; ++c) set(high_[c], 1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) / a0, (1.0 - k / q + k * k) / a0);
        }
        reset();
    }
    void reset() override {
        steps_.fill(0.0);
        stepAt_ = 0;
        stepCount_ = 0;
        acc_ = 0.0;
        inStep_ = 0;
        hist_.fill(0);
        shortHist_.fill(0);
        truePeak_.store(-120.0f);
        peakLin_ = 0.0f;
        for (auto& s : shelf_) s.clear();
        for (auto& s : high_) s.clear();
        for (auto& v : out_) v.store(-70.0f);
        out_[3].store(-120.0f);
        out_[4].store(0.0f);
        histFrames_ = 0;
    }
    void process(const ProcessContext& c) override {
        if (c.params[0].end > 0.5f && !resetHeld_) reset();
        resetHeld_ = c.params[0].end > 0.5f;
        for (uint32_t i = 0; i < c.frames; ++i) {
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                const float x = c.in[ch][i];
                c.out[ch][i] = x;
                const double y = high_[ch].run(shelf_[ch].run(x));
                acc_ += y * y;
                // true peak: a cheap estimate between samples (the parabola through three samples)
                const float prev = last_[ch];
                peakLin_ = std::max(peakLin_, std::max(std::fabs(x), std::fabs(0.5f * (prev + x)) * 1.04f));
                last_[ch] = x;
            }
            if (++inStep_ == step_) stepDone();
        }
        truePeak_.store(linToDb(peakLin_), std::memory_order_relaxed);
        out_[3].store(linToDb(peakLin_), std::memory_order_relaxed);
    }
    float readout(int index) const override { return index >= 0 && index < 5 ? out_[index].load(std::memory_order_relaxed) : 0.0f; }

private:
    struct Section {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, x1 = 0, x2 = 0, y1 = 0, y2 = 0;
        double run(double x) {
            const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            x2 = x1, x1 = x, y2 = y1, y1 = std::fabs(y) < 1e-30 ? 0.0 : y;
            return y;
        }
        void clear() { x1 = x2 = y1 = y2 = 0.0; }
    };
    static double lufs(double meanSquare) { return meanSquare <= 1e-20 ? -70.0 : -0.691 + 10.0 * std::log10(meanSquare); }
    static int bin(double l) { return std::clamp(static_cast<int>((l + 70.0) * 10.0), 0, kBins - 1); }
    void stepDone() {
        steps_[stepAt_] = acc_;
        stepAt_ = (stepAt_ + 1) % steps_.size();
        stepCount_ = std::min<uint32_t>(stepCount_ + 1, static_cast<uint32_t>(steps_.size()));
        acc_ = 0.0;
        inStep_ = 0;
        auto window = [&](uint32_t n) {
            double sum = 0.0;
            for (uint32_t k = 1; k <= n; ++k) sum += steps_[(stepAt_ + steps_.size() - k) % steps_.size()];
            return lufs(sum / (static_cast<double>(n) * step_));
        };
        if (stepCount_ >= 4) {
            const double m = window(4);
            out_[0].store(static_cast<float>(m), std::memory_order_relaxed);
            if (m > -70.0) ++hist_[static_cast<size_t>(bin(m))];
            // integrated: the blocks above -70 LUFS, then those within 10 LU of their mean
            double sum = 0.0;
            uint64_t n = 0;
            for (int b = 0; b < kBins; ++b)
                if (hist_[static_cast<size_t>(b)]) sum += hist_[static_cast<size_t>(b)] * std::pow(10.0, (b / 10.0 - 70.0 + 0.691) / 10.0), n += hist_[static_cast<size_t>(b)];
            if (n) {
                const double gate = lufs(sum / static_cast<double>(n)) - 10.0;
                double sum2 = 0.0;
                uint64_t n2 = 0;
                for (int b = std::max(0, bin(gate)); b < kBins; ++b)
                    if (hist_[static_cast<size_t>(b)]) sum2 += hist_[static_cast<size_t>(b)] * std::pow(10.0, (b / 10.0 - 70.0 + 0.691) / 10.0), n2 += hist_[static_cast<size_t>(b)];
                if (n2) out_[2].store(static_cast<float>(lufs(sum2 / static_cast<double>(n2))), std::memory_order_relaxed);
            }
        }
        if (stepCount_ >= 30) {
            const double s = window(30);
            out_[1].store(static_cast<float>(s), std::memory_order_relaxed);
            if (s > -70.0) ++shortHist_[static_cast<size_t>(bin(s))];
            // range: 10th to 95th percentile of short-term values above (their mean - 20 LU)
            uint64_t total = 0;
            for (uint64_t v : shortHist_) total += v;
            if (total > 1) {
                uint64_t seen = 0;
                int lo = -1, hi = -1;
                for (int b = 0; b < kBins; ++b) {
                    seen += shortHist_[static_cast<size_t>(b)];
                    if (lo < 0 && seen >= total / 10) lo = b;
                    if (hi < 0 && seen >= total * 95 / 100) hi = b;
                }
                if (lo >= 0 && hi >= 0) out_[4].store(static_cast<float>((hi - lo) / 10.0), std::memory_order_relaxed);
            }
        }
    }
    uint32_t rate_ = 48000, step_ = 4800, inStep_ = 0, stepAt_ = 0, stepCount_ = 0;
    std::array<double, 30> steps_{};
    double acc_ = 0.0;
    std::array<uint64_t, kBins> hist_{}, shortHist_{};
    uint64_t histFrames_ = 0;
    Section shelf_[2], high_[2];
    float last_[2] = {};
    float peakLin_ = 0.0f;
    bool resetHeld_ = false;
    std::atomic<float> truePeak_{-120.0f};
    std::atomic<float> out_[5];
};

// ==================================================================================== presets and registration

// One preset: a name and the values it sets (the others go to their defaults).
#define ME_VALUES(name) const PresetValue name[]
#define ME_COUNT(arr) static_cast<int>(sizeof(arr) / sizeof(arr[0]))

ME_VALUES(gUnity) = {{"gain", 0.0f}};
ME_VALUES(gMinus6) = {{"gain", -6.0f}};
ME_VALUES(gPlus6) = {{"gain", 6.0f}};
ME_VALUES(gFlip) = {{"invert", 1.0f}};
const PluginPreset kGainPresets[] = {{"Unity", gUnity, 1}, {"-6 dB", gMinus6, 1}, {"+6 dB", gPlus6, 1}, {"Phase flip", gFlip, 1}};

ME_VALUES(sWide) = {{"width", 1.6f}};
ME_VALUES(sNarrow) = {{"width", 0.5f}};
ME_VALUES(sMono) = {{"mono", 1.0f}};
ME_VALUES(sSwap) = {{"swap", 1.0f}};
const PluginPreset kStereoPresets[] = {{"Wide", sWide, 1}, {"Narrow", sNarrow, 1}, {"Mono", sMono, 1}, {"Swap left and right", sSwap, 1}};

ME_VALUES(eFlat) = {{"band1.on", 0.0f}};
ME_VALUES(eLowCut) = {{"band1.on", 1.0f}, {"band1.type", 4.0f}, {"band1.frequency", 80.0f}};
ME_VALUES(ePresence) = {{"band5.on", 1.0f}, {"band5.type", 0.0f}, {"band5.frequency", 3000.0f}, {"band5.gain", 3.0f}, {"band5.q", 1.0f}};
ME_VALUES(eTelephone) = {{"band1.on", 1.0f}, {"band1.type", 4.0f}, {"band1.frequency", 400.0f}, {"band8.on", 1.0f}, {"band8.type", 6.0f},
                         {"band8.frequency", 3400.0f}, {"band4.on", 1.0f}, {"band4.frequency", 1500.0f}, {"band4.gain", 4.0f}};
ME_VALUES(eAir) = {{"band7.on", 1.0f}, {"band7.type", 2.0f}, {"band7.frequency", 10000.0f}, {"band7.gain", 3.0f}};
ME_VALUES(eMud) = {{"band3.on", 1.0f}, {"band3.type", 0.0f}, {"band3.frequency", 300.0f}, {"band3.gain", -4.0f}, {"band3.q", 1.2f}};
const PluginPreset kEqPresets[] = {{"Flat", eFlat, 1}, {"Low cut 80 Hz", eLowCut, 3}, {"Presence", ePresence, 5},
                                   {"Telephone", eTelephone, ME_COUNT(eTelephone)}, {"Air", eAir, 4}, {"Less mud", eMud, 5}};

ME_VALUES(fSweep) = {{"mode", 0.0f}, {"cutoff", 800.0f}, {"resonance", 0.3f}};
ME_VALUES(fHigh) = {{"mode", 1.0f}, {"cutoff", 300.0f}, {"resonance", 0.1f}};
ME_VALUES(fWah) = {{"mode", 2.0f}, {"cutoff", 900.0f}, {"resonance", 0.7f}};
ME_VALUES(fRadio) = {{"mode", 2.0f}, {"cutoff", 1500.0f}, {"resonance", 0.4f}, {"slope", 1.0f}};
ME_VALUES(fNotch) = {{"mode", 3.0f}, {"cutoff", 1000.0f}, {"resonance", 0.5f}};
const PluginPreset kFilterPresets[] = {{"Low-pass, closing", fSweep, 3}, {"High-pass", fHigh, 3}, {"Wah", fWah, 3}, {"Radio", fRadio, 4}, {"Notch", fNotch, 3}};

ME_VALUES(gtNoise) = {{"threshold", -45.0f}, {"ratio", 20.0f}, {"range", -80.0f}};
ME_VALUES(gtSoft) = {{"threshold", -35.0f}, {"ratio", 2.0f}, {"range", -20.0f}, {"release", 0.3f}};
ME_VALUES(gtDrums) = {{"threshold", -30.0f}, {"ratio", 20.0f}, {"hold", 0.01f}, {"release", 0.05f}};
const PluginPreset kGatePresets[] = {{"Noise gate", gtNoise, 3}, {"Soft expander", gtSoft, 4}, {"Tight drums", gtDrums, 4}};

ME_VALUES(mbGlue) = {{"low.ratio", 2.0f}, {"mid.ratio", 2.0f}, {"high.ratio", 2.0f}, {"low.threshold", -18.0f}, {"mid.threshold", -18.0f}, {"high.threshold", -18.0f}};
ME_VALUES(mbBoom) = {{"low.threshold", -30.0f}, {"low.ratio", 4.0f}, {"mid.ratio", 1.0f}, {"high.ratio", 1.0f}};
ME_VALUES(mbBroadcast) = {{"low.threshold", -24.0f}, {"mid.threshold", -24.0f}, {"high.threshold", -24.0f}, {"low.ratio", 4.0f},
                          {"mid.ratio", 4.0f}, {"high.ratio", 4.0f}, {"mid.gain", 4.0f}, {"high.gain", 3.0f}};
const PluginPreset kMultibandPresets[] = {{"Gentle glue", mbGlue, ME_COUNT(mbGlue)}, {"Less boom", mbBoom, 4}, {"Broadcast", mbBroadcast, ME_COUNT(mbBroadcast)}};

ME_VALUES(rSmall) = {{"decay", 0.6f}, {"size", 0.5f}, {"predelay", 0.005f}, {"damping", 0.5f}};
ME_VALUES(rHall) = {{"decay", 2.8f}, {"size", 1.6f}, {"predelay", 0.03f}, {"damping", 0.35f}};
ME_VALUES(rCathedral) = {{"decay", 7.0f}, {"size", 2.0f}, {"predelay", 0.05f}, {"damping", 0.3f}};
ME_VALUES(rPlate) = {{"decay", 1.6f}, {"size", 0.8f}, {"predelay", 0.0f}, {"damping", 0.15f}, {"modulation", 0.5f}};
ME_VALUES(rCave) = {{"decay", 4.0f}, {"size", 1.4f}, {"predelay", 0.02f}, {"damping", 0.6f}, {"lowcut", 40.0f}};
const PluginPreset kRoomPresets[] = {{"Small room", rSmall, 4}, {"Hall", rHall, 4}, {"Cathedral", rCathedral, 4}, {"Plate", rPlate, 5}, {"Cave", rCave, 5}};

ME_VALUES(chSubtle) = {{"rate", 0.3f}, {"depth", 0.002f}, {"mix", 0.3f}};
ME_VALUES(chWide) = {{"rate", 0.6f}, {"depth", 0.005f}, {"mix", 0.5f}};
ME_VALUES(chThick) = {{"rate", 1.2f}, {"depth", 0.008f}, {"delay", 0.02f}, {"feedback", 0.3f}, {"mix", 0.5f}};
const PluginPreset kChorusPresets[] = {{"Subtle", chSubtle, 3}, {"Wide", chWide, 3}, {"Thick", chThick, 5}};
ME_VALUES(flJet) = {{"rate", 0.15f}, {"depth", 0.003f}, {"feedback", 0.8f}};
ME_VALUES(flSlow) = {{"rate", 0.05f}, {"depth", 0.004f}, {"feedback", 0.5f}};
ME_VALUES(flMetal) = {{"rate", 0.8f}, {"depth", 0.001f}, {"delay", 0.0005f}, {"feedback", -0.9f}};
const PluginPreset kFlangerPresets[] = {{"Jet", flJet, 3}, {"Slow sweep", flSlow, 3}, {"Metallic", flMetal, 4}};
ME_VALUES(phClassic) = {{"stages", 0.0f}, {"rate", 0.4f}, {"feedback", 0.3f}};
ME_VALUES(phDeep) = {{"stages", 2.0f}, {"rate", 0.2f}, {"depth", 0.9f}, {"feedback", 0.6f}};
ME_VALUES(phSlow) = {{"stages", 3.0f}, {"rate", 0.05f}, {"depth", 0.8f}};
const PluginPreset kPhaserPresets[] = {{"Classic", phClassic, 3}, {"Deep", phDeep, 4}, {"Slow", phSlow, 3}};
ME_VALUES(trSlow) = {{"rate", 2.0f}, {"depth", 0.4f}};
ME_VALUES(trFast) = {{"rate", 9.0f}, {"depth", 0.7f}};
ME_VALUES(trPan) = {{"rate", 0.5f}, {"depth", 0.8f}, {"autopan", 1.0f}};
const PluginPreset kTremoloPresets[] = {{"Slow", trSlow, 2}, {"Fast", trFast, 2}, {"Auto-pan", trPan, 3}};

ME_VALUES(dWarm) = {{"drive", 6.0f}, {"shape", 2.0f}, {"tone", 6000.0f}, {"output", -3.0f}};
ME_VALUES(dCrunch) = {{"drive", 18.0f}, {"shape", 0.0f}, {"tone", 5000.0f}, {"output", -9.0f}};
ME_VALUES(dFuzz) = {{"drive", 34.0f}, {"shape", 1.0f}, {"tone", 3500.0f}, {"output", -14.0f}};
ME_VALUES(dFold) = {{"drive", 20.0f}, {"shape", 3.0f}, {"tone", 9000.0f}, {"output", -8.0f}};
const PluginPreset kDistortionPresets[] = {{"Warm", dWarm, 4}, {"Crunch", dCrunch, 4}, {"Fuzz", dFuzz, 4}, {"Fold", dFold, 4}};
ME_VALUES(bc8) = {{"bits", 8.0f}, {"downsample", 2.0f}};
ME_VALUES(bcLofi) = {{"bits", 6.0f}, {"downsample", 6.0f}, {"mix", 0.7f}};
ME_VALUES(bcRadio) = {{"bits", 10.0f}, {"downsample", 4.0f}};
const PluginPreset kCrusherPresets[] = {{"8-bit", bc8, 2}, {"Lo-fi", bcLofi, 3}, {"Old radio", bcRadio, 2}};
ME_VALUES(psUp) = {{"semitones", 12.0f}};
ME_VALUES(psDown) = {{"semitones", -12.0f}};
ME_VALUES(psFifth) = {{"semitones", 7.0f}};
ME_VALUES(psDetune) = {{"cents", 12.0f}, {"mix", 0.5f}};
const PluginPreset kPitchPresets[] = {{"Octave up", psUp, 1}, {"Octave down", psDown, 1}, {"Fifth up", psFifth, 1}, {"Detune", psDetune, 2}};

const PluginInfo kGainInfo{"me.gain", "Gain", "Utility", 1, PluginKind::Effect, 0, kGainParams, 2, "Turns the sound up or down (and can flip its phase).",
                           kGainPresets, ME_COUNT(kGainPresets)};
const PluginInfo kStereoInfo{"me.stereo", "Stereo", "Utility", 1, PluginKind::Effect, kPluginStereoOnly, kStereoParams, 4,
                             "Stereo width, balance, swapping and summing the channels.", kStereoPresets, ME_COUNT(kStereoPresets)};
const PluginInfo kEqInfo{"me.eq", "EQ", "Filter", 1, PluginKind::Effect, 0, eqParams().params, kEqBands * 5,
                         "Eight bands: bells, shelves, low and high cuts (12 or 24 dB per octave), notches.", kEqPresets, ME_COUNT(kEqPresets)};
const PluginInfo kFilterInfo{"me.filter", "Filter", "Filter", 1, PluginKind::Effect, 0, kFilterParams, 4,
                             "A resonant low-pass, high-pass, band-pass or notch that sweeps smoothly (drive its cutoff by a parameter).", kFilterPresets,
                             ME_COUNT(kFilterPresets)};
const PluginInfo kGateInfo{"me.gate", "Gate", "Dynamics", 1, PluginKind::Effect, 0, kGateParams, 6, "Turns the sound down below a threshold: a noise gate or an expander.",
                           kGatePresets, ME_COUNT(kGatePresets)};
const PluginInfo kMultibandInfo{"me.multiband", "Multiband compressor", "Dynamics", 1, PluginKind::Effect, 0, kMultibandParams, 13,
                                "Three bands, each compressed on its own.", kMultibandPresets, ME_COUNT(kMultibandPresets)};
const PluginInfo kRoomInfo{"me.roomReverb", "Room reverb", "Space", 1, PluginKind::Effect, kPluginHasTail | kPluginStereoOnly, kRoomParams, 9,
                           "A dense, smooth reverb: size, decay, pre-delay, damping, modulation.", kRoomPresets, ME_COUNT(kRoomPresets)};
const PluginInfo kConvolutionInfo{"me.convolution", "Convolution reverb", "Space", 1, PluginKind::Effect, kPluginHasTail | kPluginHasLatency | kPluginStereoOnly,
                                  kConvolutionParams, 2, "The reverb of a recorded space: an impulse response from Audio/Sources."};
const PluginInfo kChorusInfo{"me.chorus", "Chorus", "Modulation", 1, PluginKind::Effect, 0, kChorusParams, 5, "Thickens the sound with a slowly moving copy.",
                             kChorusPresets, ME_COUNT(kChorusPresets)};
const PluginInfo kFlangerInfo{"me.flanger", "Flanger", "Modulation", 1, PluginKind::Effect, 0, kFlangerParams, 5, "A sweeping comb: the jet sound.", kFlangerPresets,
                              ME_COUNT(kFlangerPresets)};
const PluginInfo kPhaserInfo{"me.phaser", "Phaser", "Modulation", 1, PluginKind::Effect, 0, kPhaserParams, 6, "Moving notches from a chain of all-passes.", kPhaserPresets,
                             ME_COUNT(kPhaserPresets)};
const PluginInfo kTremoloInfo{"me.tremolo", "Tremolo / auto-pan", "Modulation", 1, PluginKind::Effect, 0, kTremoloParams, 5,
                              "The level (or the side) moves with an oscillator, synced to the tempo when the event has one.", kTremoloPresets, ME_COUNT(kTremoloPresets)};
const PluginInfo kDistortionInfo{"me.distortion", "Distortion", "Distortion", 1, PluginKind::Effect, 0, kDistortionParams, 5,
                                 "Overdrive and distortion with four curves and a tone control.", kDistortionPresets, ME_COUNT(kDistortionPresets)};
const PluginInfo kCrusherInfo{"me.bitcrusher", "Bitcrusher", "Distortion", 1, PluginKind::Effect, 0, kCrusherParams, 3, "Fewer bits and a lower sample rate: lo-fi.",
                              kCrusherPresets, ME_COUNT(kCrusherPresets)};
const PluginInfo kPitchInfo{"me.pitchShift", "Pitch shifter", "Pitch", 1, PluginKind::Effect, kPluginHasLatency, kPitchParams, 3,
                            "Changes the pitch without changing the length.", kPitchPresets, ME_COUNT(kPitchPresets)};
const PluginInfo kLookaheadInfo{"me.lookaheadLimiter", "Look-ahead limiter", "Dynamics", 1, PluginKind::Effect, kPluginHasLatency, kLookaheadParams, 2,
                                "A limiter that sees 5 ms ahead: nothing passes the ceiling (5 ms of latency)."};
const PluginInfo kAnalyzerInfo{"me.analyzer", "Spectrum analyzer", "Meter", 1, PluginKind::Effect, 0, nullptr, 0, "Shows the spectrum of what passes; changes nothing."};
const PluginInfo kLoudnessInfo{"me.loudness", "Loudness meter", "Meter", 1, PluginKind::Effect, 0, kLoudnessParams, 1,
                               "Momentary, short-term and integrated loudness (LUFS), loudness range and true peak; changes nothing."};

}  // namespace

void registerLibraryPlugins() {
    registerPlugin({&kGainInfo, &make<GainEffect>});
    registerPlugin({&kStereoInfo, &make<StereoEffect>});
    registerPlugin({&kEqInfo, &make<EqEffect>});
    registerPlugin({&kFilterInfo, &make<FilterEffect>});
    registerPlugin({&kGateInfo, &make<GateEffect>});
    registerPlugin({&kMultibandInfo, &make<MultibandEffect>});
    registerPlugin({&kLookaheadInfo, &make<LookaheadLimiterEffect>});
    registerPlugin({&kRoomInfo, &make<RoomReverbEffect>});
    registerPlugin({&kConvolutionInfo, &make<ConvolutionEffect>});
    registerPlugin({&kChorusInfo, &make<ModDelayEffect>});
    registerPlugin({&kFlangerInfo, &make<ModDelayEffect>});
    registerPlugin({&kPhaserInfo, &make<PhaserEffect>});
    registerPlugin({&kTremoloInfo, &make<TremoloEffect>});
    registerPlugin({&kDistortionInfo, &make<DistortionEffect>});
    registerPlugin({&kCrusherInfo, &make<BitcrusherEffect>});
    registerPlugin({&kPitchInfo, &make<PitchShiftEffect>});
    registerPlugin({&kAnalyzerInfo, &make<AnalyzerEffect>});
    registerPlugin({&kLoudnessInfo, &make<LoudnessEffect>});
}

float eqBandMagnitude(int type, float rate, float frequency, float gainDb, float q, float at) {
    Biquad b[2];
    const int n = EqEffect::designBand(b, type, rate, frequency, gainDb, q);
    float m = 1.0f;
    for (int i = 0; i < n; ++i) m *= b[i].magnitude(at, rate);
    return m;
}

float filterMagnitude(int mode, int slope, float cutoff, float resonance, float rate, float at) {
    // the state-variable filter has the response of the Cookbook's biquads of the same Q
    const float res = std::clamp(resonance, 0.0f, 1.0f);
    float q = 0.5f + res * res * 19.5f;
    if (slope) q = std::sqrt(q);
    Biquad b;
    b.set(mode == 1 ? Biquad::Highpass : mode == 2 ? Biquad::Bandpass : mode == 3 ? Biquad::Notch : Biquad::Lowpass, rate, cutoff, q);
    float m = b.magnitude(at, rate);
    if (mode == 2) m *= 1.0f / std::max(0.05f, 1.0f / q);  // the SVF's band-pass peaks at Q, not at 1
    return slope ? m * m : m;
}

float compressorCurve(float inDb, float thresholdDb, float ratio, float kneeDb) {
    const float over = inDb - thresholdDb;
    ratio = std::max(1.0f, ratio);
    if (kneeDb <= 0.0f) return over > 0.0f ? thresholdDb + over / ratio : inDb;
    if (2.0f * over >= kneeDb) return inDb + (1.0f / ratio - 1.0f) * over;
    if (2.0f * over > -kneeDb) return inDb + (1.0f / ratio - 1.0f) * (over + kneeDb * 0.5f) * (over + kneeDb * 0.5f) / (2.0f * kneeDb);
    return inDb;
}

}  // namespace me::audio
