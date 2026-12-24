// The effects me.audio ships with, as plugins (me/audio/Plugin.h): the nine of the mixer of 0.4 (same parameter
// names and the same DSP, so a Mixer.json of version 3 sounds as it did), the fader and the built-in panner.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"
#include "me/audio/SpatialEffect.h"
#include "me/audio/Spatializer.h"

namespace me::audio {

namespace {

constexpr float kPi = 3.14159265358979f;

float coefficient(float seconds, float rate) { return seconds <= 0.0f ? 0.0f : std::exp(-1.0f / (seconds * rate)); }

// ------------------------------------------------------------------------------------ filters

enum class FilterShape { Lowpass, Highpass, Peak, LowShelf, HighShelf };

// A second-order filter (the Audio EQ Cookbook's formulas), transposed direct form II, per channel.
struct Biquad {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2] = {0, 0}, z2[2] = {0, 0};

    void set(FilterShape type, float rate, float frequency, float q, float gainDb) {
        const float f = std::clamp(frequency, 10.0f, rate * 0.45f);
        const float w = 2.0f * kPi * f / rate, cs = std::cos(w), sn = std::sin(w);
        const float alpha = sn / (2.0f * std::max(0.05f, q));
        const float A = std::pow(10.0f, gainDb / 40.0f);
        float a0 = 1, na1 = 0, na2 = 0, nb0 = 1, nb1 = 0, nb2 = 0;
        switch (type) {
            case FilterShape::Highpass:
                nb0 = (1 + cs) * 0.5f, nb1 = -(1 + cs), nb2 = (1 + cs) * 0.5f;
                a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha;
                break;
            case FilterShape::Peak:
                nb0 = 1 + alpha * A, nb1 = -2 * cs, nb2 = 1 - alpha * A;
                a0 = 1 + alpha / A, na1 = -2 * cs, na2 = 1 - alpha / A;
                break;
            case FilterShape::LowShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) - (A - 1) * cs + k), nb1 = 2 * A * ((A - 1) - (A + 1) * cs), nb2 = A * ((A + 1) - (A - 1) * cs - k);
                a0 = (A + 1) + (A - 1) * cs + k, na1 = -2 * ((A - 1) + (A + 1) * cs), na2 = (A + 1) + (A - 1) * cs - k;
                break;
            }
            case FilterShape::HighShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) + (A - 1) * cs + k), nb1 = -2 * A * ((A - 1) + (A + 1) * cs), nb2 = A * ((A + 1) + (A - 1) * cs - k);
                a0 = (A + 1) - (A - 1) * cs + k, na1 = 2 * ((A - 1) - (A + 1) * cs), na2 = (A + 1) - (A - 1) * cs - k;
                break;
            }
            case FilterShape::Lowpass:
            default:
                nb0 = (1 - cs) * 0.5f, nb1 = 1 - cs, nb2 = (1 - cs) * 0.5f;
                a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha;
                break;
        }
        b0 = nb0 / a0, b1 = nb1 / a0, b2 = nb2 / a0, a1 = na1 / a0, a2 = na2 / a0;
    }

    void run(const float* in, float* out, uint32_t frames, int c) {
        float s1 = z1[c], s2 = z2[c];
        for (uint32_t i = 0; i < frames; ++i) {
            const float x = in[i];
            const float y = b0 * x + s1;
            s1 = b1 * x - a1 * y + s2;
            s2 = b2 * x - a2 * y;
            out[i] = y;
        }
        // denormals: a filter left ringing on silence must not slow the mixer down
        z1[c] = std::fabs(s1) < 1e-20f ? 0.0f : s1;
        z2[c] = std::fabs(s2) < 1e-20f ? 0.0f : s2;
    }
    void clear() { z1[0] = z1[1] = z2[0] = z2[1] = 0.0f; }
};

const ParamInfo kCutParams[] = {
    {"frequency", "Frequency", "Hz", 20.0f, 20000.0f, 1000.0f, ParamScale::Log},
    {"q", "Resonance (Q)", "", 0.1f, 18.0f, 0.707f, ParamScale::Log},
};
const ParamInfo kBandParams[] = {
    {"frequency", "Frequency", "Hz", 20.0f, 20000.0f, 1000.0f, ParamScale::Log},
    {"q", "Width (Q)", "", 0.1f, 18.0f, 0.707f, ParamScale::Log},
    {"gain", "Gain", "dB", -24.0f, 24.0f, 0.0f, ParamScale::Decibel},
};

template <FilterShape Shape>
class FilterEffect : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = static_cast<float>(sampleRate);
        applied_ = false;
    }
    void reset() override { biquad_.clear(); }
    void process(const ProcessContext& c) override {
        const float f = c.params[0].end, q = c.params[1].end;
        const float g = kHasGain ? c.params[2].end : 0.0f;
        if (!applied_ || f != f_ || q != q_ || g != g_) {
            biquad_.set(Shape, rate_, f, q, g);
            f_ = f, q_ = q, g_ = g;
            applied_ = true;
        }
        for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) biquad_.run(c.in[ch], c.out[ch], c.frames, static_cast<int>(ch));
    }
    static constexpr bool kHasGain = Shape == FilterShape::Peak || Shape == FilterShape::LowShelf || Shape == FilterShape::HighShelf;

private:
    Biquad biquad_;
    float rate_ = 48000.0f;
    float f_ = 0, q_ = 0, g_ = 0;
    bool applied_ = false;
};

// ------------------------------------------------------------------------------------ dynamics

const ParamInfo kCompressorParams[] = {
    {"threshold", "Threshold", "dB", -60.0f, 0.0f, -18.0f, ParamScale::Decibel},
    {"ratio", "Ratio", ":1", 1.0f, 20.0f, 4.0f, ParamScale::Log},
    {"attack", "Attack", "s", 0.0001f, 0.5f, 0.01f, ParamScale::Log},
    {"release", "Release", "s", 0.005f, 3.0f, 0.2f, ParamScale::Log},
    {"makeup", "Make-up", "dB", 0.0f, 24.0f, 0.0f, ParamScale::Decibel},
    {"knee", "Knee", "dB", 0.0f, 24.0f, 0.0f},
};

class CompressorEffect : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override { envelope_ = 0.0f; }
    void process(const ProcessContext& c) override {
        const float threshold = dbToGain(c.params[0].end), ratio = std::max(1.0f, c.params[1].end);
        const float attack = coefficient(c.params[2].end, rate_), release = coefficient(c.params[3].end, rate_), makeup = dbToGain(c.params[4].end);
        const float* key0 = c.sidechain ? c.sidechain[0] : c.in[0];
        const float* key1 = c.sidechain ? c.sidechain[1] : (c.channels > 1 ? c.in[1] : c.in[0]);
        const float knee = c.params[5].end;
        const float thresholdDb = c.params[0].end;
        float envelope = envelope_, lowest = 1.0f;
        if (knee <= 0.0f) {  // a hard knee (0.4's compressor), without the soft knee's branches
            const float exponent = 1.0f / ratio - 1.0f;
            for (uint32_t i = 0; i < c.frames; ++i) {
                const float level = std::max(std::fabs(key0[i]), std::fabs(key1[i]));
                envelope = level > envelope ? level + (envelope - level) * attack : level + (envelope - level) * release;
                float gain = envelope > threshold ? std::pow(envelope / threshold, exponent) : 1.0f;
                lowest = std::min(lowest, gain);
                gain *= makeup;
                for (uint32_t ch = 0; ch < c.channels; ++ch) c.out[ch][i] = c.in[ch][i] * gain;
            }
            envelope_ = envelope < 1e-20f ? 0.0f : envelope;
            reduction_ = lowest >= 1.0f ? 0.0f : 20.0f * std::log10(std::max(lowest, 1e-6f));
            return;
        }
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float level = std::max(std::fabs(key0[i]), std::fabs(key1[i]));
            envelope = level > envelope ? level + (envelope - level) * attack : level + (envelope - level) * release;
            float gain = 1.0f;
            if (envelope > 1e-9f) {  // a soft knee: the ratio comes in gradually over `knee` dB around the threshold
                const float over = 20.0f * std::log10(envelope) - thresholdDb;
                float reductionDb = 0.0f;
                if (2.0f * over >= knee) reductionDb = (1.0f / ratio - 1.0f) * over;
                else if (2.0f * over > -knee) reductionDb = (1.0f / ratio - 1.0f) * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
                gain = std::pow(10.0f, reductionDb / 20.0f);
            }
            lowest = std::min(lowest, gain);
            gain *= makeup;
            for (uint32_t ch = 0; ch < c.channels; ++ch) c.out[ch][i] = c.in[ch][i] * gain;
        }
        envelope_ = envelope < 1e-20f ? 0.0f : envelope;
        reduction_ = lowest >= 1.0f ? 0.0f : 20.0f * std::log10(std::max(lowest, 1e-6f));
    }
    float readout(int) const override { return reduction_; }

private:
    float rate_ = 48000.0f, envelope_ = 0.0f, reduction_ = 0.0f;
};

const ParamInfo kLimiterParams[] = {
    {"threshold", "Ceiling", "dB", -24.0f, 0.0f, -1.0f, ParamScale::Decibel},
    {"release", "Release", "s", 0.005f, 2.0f, 0.1f, ParamScale::Log},
};

// No look-ahead (no latency): the gain drops at once to keep the sample under the ceiling and comes back with the
// release time.
class LimiterEffect : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override { gain_ = 1.0f; }
    void process(const ProcessContext& c) override {
        const float threshold = dbToGain(c.params[0].end), release = coefficient(c.params[1].end, rate_);
        float gain = gain_, lowest = 1.0f;
        for (uint32_t i = 0; i < c.frames; ++i) {
            float level = 0.0f;
            for (uint32_t ch = 0; ch < c.channels; ++ch) level = std::max(level, std::fabs(c.in[ch][i]));
            const float wanted = level > threshold ? threshold / level : 1.0f;
            gain = wanted < gain ? wanted : wanted + (gain - wanted) * release;
            lowest = std::min(lowest, gain);
            for (uint32_t ch = 0; ch < c.channels; ++ch) c.out[ch][i] = c.in[ch][i] * gain;
        }
        gain_ = gain;
        reduction_ = lowest >= 1.0f ? 0.0f : 20.0f * std::log10(std::max(lowest, 1e-6f));
    }
    float readout(int) const override { return reduction_; }

private:
    float rate_ = 48000.0f, gain_ = 1.0f, reduction_ = 0.0f;
};

// ------------------------------------------------------------------------------------ space

const ParamInfo kReverbParams[] = {
    {"decay", "Decay", "s", 0.1f, 20.0f, 1.5f, ParamScale::Log},
    {"damping", "Damping", "", 0.0f, 1.0f, 0.5f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.25f},
};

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

class ReverbEffect : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = sampleRate;
        const float scale = static_cast<float>(sampleRate) / 44100.0f;
        for (int c = 0; c < 2; ++c) {
            for (int i = 0; i < kCombs; ++i) combs_[c][i].buffer.assign(static_cast<size_t>((kCombTuning[i] + c * kStereoSpread) * scale) + 1, 0.0f);
            for (int i = 0; i < kAllpasses; ++i) allpasses_[c][i].buffer.assign(static_cast<size_t>((kAllpassTuning[i] + c * kStereoSpread) * scale) + 1, 0.0f);
        }
    }
    void reset() override {
        for (auto& row : combs_)
            for (auto& comb : row) {
                std::fill(comb.buffer.begin(), comb.buffer.end(), 0.0f);
                comb.store = 0.0f;
            }
        for (auto& row : allpasses_)
            for (auto& a : row) std::fill(a.buffer.begin(), a.buffer.end(), 0.0f);
    }
    void process(const ProcessContext& c) override {
        // a comb of N samples with feedback g loses 60 dB in  -3 N / (rate log10 g)  seconds
        const float meanDelay = 1400.0f / 44100.0f;
        decay_ = c.params[0].end;
        const float feedback = std::clamp(std::pow(10.0f, -3.0f * meanDelay / std::max(0.1f, decay_)), 0.0f, 0.985f);
        const float damp = std::clamp(c.params[1].end, 0.0f, 1.0f) * 0.8f;
        const float mix = c.params[2].end;
        const float wet = mix * 0.03f * 5.0f, dry = 1.0f - mix;  // 8 combs sum loud: scaled back
        const float* inL = c.in[0];
        const float* inR = c.in[1];
        for (uint32_t i = 0; i < c.frames; ++i) {
            const float l = inL[i], r = inR[i];
            const float in = (l + r) * 0.5f;
            for (int ch = 0; ch < 2; ++ch) {
                float out = 0.0f;
                for (auto& comb : combs_[ch]) out += comb.process(in, feedback, damp);
                for (auto& allpass : allpasses_[ch]) out = allpass.process(out);
                c.out[ch][i] = (ch == 0 ? l : r) * dry + out * wet;
            }
        }
    }
    uint32_t tailFrames() const override { return static_cast<uint32_t>(std::min(30.0f, decay_ * 1.2f) * static_cast<float>(rate_)); }

private:
    Comb combs_[2][kCombs];
    Allpass allpasses_[2][kAllpasses];
    uint32_t rate_ = 48000;
    float decay_ = 1.5f;
};

const char* const kDelaySync[] = {"Off", "1/1", "1/2", "1/4", "1/4 dotted", "1/4 triplet", "1/8", "1/8 dotted", "1/8 triplet", "1/16", "1/32"};
const double kDelaySyncBeats[] = {0.0, 4.0, 2.0, 1.0, 1.5, 2.0 / 3.0, 0.5, 0.75, 1.0 / 3.0, 0.25, 0.125};
const ParamInfo kDelayParams[] = {
    {"time", "Time", "s", 0.001f, 4.0f, 0.3f, ParamScale::Log},
    {"feedback", "Feedback", "%", 0.0f, 0.95f, 0.3f},
    {"mix", "Mix", "%", 0.0f, 1.0f, 0.25f},
    {"sync", "Sync", "", 0.0f, 10.0f, 0.0f, ParamScale::Linear, ParamType::Choice, kDelaySync, 11, false},
    {"pingpong", "Ping-pong", "", 0.0f, 1.0f, 0.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
    {"lowcut", "Low cut", "Hz", 20.0f, 2000.0f, 20.0f, ParamScale::Log},
    {"highcut", "High cut", "Hz", 1000.0f, 20000.0f, 20000.0f, ParamScale::Log},
};

class DelayEffect : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t channels) override {
        rate_ = sampleRate;
        for (uint32_t c = 0; c < 2; ++c) lines_[c].assign(c < std::max<uint32_t>(channels, 2) ? static_cast<size_t>(sampleRate) * 4 + 1 : 1, 0.0f);  // the longest delay: 4 s
        at_ = 0;
    }
    void reset() override {
        for (auto& l : lines_) std::fill(l.begin(), l.end(), 0.0f);
        lowState_[0] = lowState_[1] = highState_[0] = highState_[1] = 0.0f;
    }
    void process(const ProcessContext& c) override {
        const size_t size = lines_[0].size();
        time_ = c.params[0].end;
        // synced to the tempo of the event (when it has one): the division in seconds
        const int sync = std::clamp(static_cast<int>(c.params[3].end + 0.5f), 0, 10);
        if (sync > 0 && c.transport && c.transport->tempo > 0.0) time_ = static_cast<float>(kDelaySyncBeats[sync] * 60.0 / c.transport->tempo);
        feedback_ = c.params[1].end;
        const size_t delayFrames = std::clamp<size_t>(static_cast<size_t>(time_ * static_cast<float>(rate_)), 1, size - 1);
        const float mix = c.params[2].end;
        const bool pingpong = c.params[4].end > 0.5f && c.channels > 1;
        const float lowcut = c.params[5].end, highcut = c.params[6].end;
        const bool filtered = lowcut > 20.5f || highcut < 19999.0f;
        const float lowA = std::exp(-2.0f * kPi * lowcut / static_cast<float>(rate_)), highA = std::exp(-2.0f * kPi * highcut / static_cast<float>(rate_));
        size_t write = at_;
        if (!filtered && !pingpong) {  // the plain delay of 0.4: the common case, without per-sample branches
            const uint32_t chans = std::min<uint32_t>(c.channels, 2);
            for (uint32_t ch = 0; ch < chans; ++ch) {
                float* line = lines_[ch].data();
                const float* in = c.in[ch];
                float* out = c.out[ch];
                size_t w = at_, r = (at_ + size - delayFrames) % size;
                for (uint32_t i = 0; i < c.frames; ++i) {
                    const float d = line[r], x = in[i];
                    line[w] = x + d * feedback_;
                    out[i] = x * (1.0f - mix) + d * mix;
                    if (++w >= size) w = 0;
                    if (++r >= size) r = 0;
                }
            }
            at_ = (at_ + c.frames) % size;
            return;
        }
        for (uint32_t i = 0; i < c.frames; ++i) {
            const size_t read = (write + size - delayFrames) % size;
            float delayed[2] = {lines_[0][read], c.channels > 1 ? lines_[1][read] : 0.0f};
            float back[2] = {delayed[0], delayed[1]};
            if (filtered)  // the echoes lose lows and highs as they repeat
                for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) {
                    lowState_[ch] = back[ch] + (lowState_[ch] - back[ch]) * lowA;
                    float x = back[ch] - (lowcut > 20.5f ? lowState_[ch] : 0.0f);
                    if (highcut < 19999.0f) {
                        highState_[ch] = x + (highState_[ch] - x) * highA;
                        x = highState_[ch];
                    }
                    back[ch] = x;
                }
            if (pingpong) {  // the input goes into the left line, each line feeds the other
                const float in = 0.5f * (c.in[0][i] + c.in[1][i]);
                lines_[0][write] = in + back[1] * feedback_;
                lines_[1][write] = back[0] * feedback_;
            } else {
                for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) lines_[ch][write] = c.in[ch][i] + back[ch] * feedback_;
            }
            for (uint32_t ch = 0; ch < c.channels && ch < 2; ++ch) c.out[ch][i] = c.in[ch][i] * (1.0f - mix) + delayed[ch] * mix;
            if (++write >= size) write = 0;
        }
        lowState_[0] = std::fabs(lowState_[0]) < 1e-20f ? 0.0f : lowState_[0];
        lowState_[1] = std::fabs(lowState_[1]) < 1e-20f ? 0.0f : lowState_[1];
        highState_[0] = std::fabs(highState_[0]) < 1e-20f ? 0.0f : highState_[0];
        highState_[1] = std::fabs(highState_[1]) < 1e-20f ? 0.0f : highState_[1];
        at_ = write;
    }
    uint32_t tailFrames() const override {
        // until the echoes fall 60 dB
        const float repeats = feedback_ > 0.001f ? std::min(200.0f, std::log(0.001f) / std::log(std::min(0.95f, feedback_))) : 1.0f;
        return static_cast<uint32_t>(std::min(30.0f, time_ * (repeats + 1.0f)) * static_cast<float>(rate_));
    }

private:
    std::vector<float> lines_[2];
    size_t at_ = 0;
    uint32_t rate_ = 48000;
    float time_ = 0.3f, feedback_ = 0.3f;
    float lowState_[2] = {0, 0}, highState_[2] = {0, 0};
};

// ------------------------------------------------------------------------------------ the fader and the panner

class FaderEffect : public AudioEffect {  // processed by the chain itself (EffectChain::process): a placeholder
public:
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}
    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.channels; ++ch)
            if (c.out[ch] != c.in[ch]) std::memcpy(c.out[ch], c.in[ch], sizeof(float) * c.frames);
    }
};

}  // namespace

// The settings every spatializer element understands (the built-in panner, Steam Audio): when the engine swaps one
// for the other (the budget of spatial voices), the element keeps its settings.
namespace {
const ParamInfo kSpatialParams[] = {
    {"blend", "Spatial blend", "%", 0.0f, 1.0f, 1.0f},
    {"hrtf", "HRTF (headphones)", "", 0.0f, 1.0f, 1.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
    {"airAbsorption", "Air absorption", "", 0.0f, 1.0f, 1.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
    {"occlusion", "Occlusion", "", 0.0f, 1.0f, 1.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
    {"reverb", "Reverb from the geometry", "", 0.0f, 1.0f, 1.0f, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false},
    {"reflections", "Own reflections", "%", 0.0f, 4.0f, 0.0f, ParamScale::Linear, ParamType::Float, nullptr, 0, false},
};
}  // namespace

const ParamInfo* spatialParams() { return kSpatialParams; }

// A spatializer element around a SpatialVoice (the voice turns 1 or 2 interleaved channels into interleaved stereo).
SpatialVoiceEffect::SpatialVoiceEffect(std::unique_ptr<SpatialVoice> (*make)(uint32_t)) : make_(make) {}
SpatialVoiceEffect::~SpatialVoiceEffect() = default;

void SpatialVoiceEffect::prepare(uint32_t, uint32_t maxFrames, uint32_t channels) {
    channels_ = std::clamp<uint32_t>(channels, 1, 2);
    voice_ = make_ ? make_(channels_) : nullptr;
    if (!voice_) voice_ = createPannerVoice(channels_);
    in_.assign(static_cast<size_t>(maxFrames) * channels_, 0.0f);
    out_.assign(static_cast<size_t>(maxFrames) * 2, 0.0f);
}

void SpatialVoiceEffect::reset() {}

void SpatialVoiceEffect::process(const ProcessContext& c) {
    if (!voice_ || !c.spatial) {
        for (uint32_t ch = 0; ch < 2; ++ch) std::memcpy(c.out[ch], c.in[std::min(ch, c.channels - 1)], sizeof(float) * c.frames);
        return;
    }
    for (uint32_t i = 0; i < c.frames; ++i)
        for (uint32_t ch = 0; ch < channels_; ++ch) in_[i * channels_ + ch] = c.in[ch][i];
    voice_->process(*c.spatial, in_.data(), out_.data(), c.frames);
    for (uint32_t i = 0; i < c.frames; ++i) {
        c.out[0][i] = out_[i * 2];
        c.out[1][i] = out_[i * 2 + 1];
    }
}

bool SpatialVoiceEffect::processInterleaved(const ProcessContext& c, const float* in, float* out) {
    if (!voice_ || !c.spatial || c.channels != channels_) return false;
    voice_->process(*c.spatial, in, out, c.frames);
    return true;
}

bool SpatialVoiceEffect::ringing() const { return voice_ && voice_->ringing(); }
float SpatialVoiceEffect::readout(int index) const { return index == 0 && voice_ ? voice_->occlusion() : 0.0f; }
void SpatialVoiceEffect::spatialUpdate(const SpatialParams& p) {
    if (voice_) voice_->update(p);
}

namespace {

const PresetValue cGentle[] = {{"threshold", -18.0f}, {"ratio", 2.0f}, {"attack", 0.02f}, {"release", 0.25f}, {"knee", 6.0f}};
const PresetValue cVocal[] = {{"threshold", -20.0f}, {"ratio", 4.0f}, {"attack", 0.005f}, {"release", 0.15f}, {"makeup", 4.0f}, {"knee", 6.0f}};
const PresetValue cDrums[] = {{"threshold", -24.0f}, {"ratio", 6.0f}, {"attack", 0.001f}, {"release", 0.08f}, {"makeup", 6.0f}};
const PresetValue cDuck[] = {{"threshold", -30.0f}, {"ratio", 20.0f}, {"attack", 0.005f}, {"release", 0.25f}};
const PluginPreset kCompressorPresets[] = {{"Gentle", cGentle, 5}, {"Vocal", cVocal, 6}, {"Drums", cDrums, 5}, {"Ducking (set Driven by)", cDuck, 4}};
const PresetValue lSafety[] = {{"threshold", -1.0f}, {"release", 0.1f}};
const PresetValue lLoud[] = {{"threshold", -0.3f}, {"release", 0.05f}};
const PresetValue lSoft[] = {{"threshold", -3.0f}, {"release", 0.3f}};
const PluginPreset kLimiterPresets[] = {{"Safety", lSafety, 2}, {"Loud", lLoud, 2}, {"Soft", lSoft, 2}};
const PresetValue vRoom[] = {{"decay", 0.8f}, {"damping", 0.6f}, {"mix", 0.2f}};
const PresetValue vHall[] = {{"decay", 2.5f}, {"damping", 0.4f}, {"mix", 0.3f}};
const PresetValue vSend[] = {{"decay", 1.8f}, {"damping", 0.5f}, {"mix", 1.0f}};
const PluginPreset kReverbPresets[] = {{"Room", vRoom, 3}, {"Hall", vHall, 3}, {"On a send bus", vSend, 3}};
const PresetValue dSlap[] = {{"time", 0.09f}, {"feedback", 0.0f}, {"mix", 0.3f}};
const PresetValue dEcho[] = {{"time", 0.35f}, {"feedback", 0.45f}, {"mix", 0.3f}, {"highcut", 6000.0f}};
const PresetValue dPing[] = {{"sync", 7.0f}, {"feedback", 0.5f}, {"mix", 0.35f}, {"pingpong", 1.0f}, {"lowcut", 150.0f}, {"highcut", 7000.0f}};
const PresetValue dTape[] = {{"time", 0.25f}, {"feedback", 0.6f}, {"mix", 0.35f}, {"lowcut", 300.0f}, {"highcut", 3000.0f}};
const PluginPreset kDelayPresets[] = {{"Slapback", dSlap, 3}, {"Echo", dEcho, 4}, {"Ping-pong (1/8 dotted)", dPing, 6}, {"Tape", dTape, 5}};
const PresetValue fpDark[] = {{"frequency", 2000.0f}, {"q", 0.707f}};
const PresetValue fpPhone[] = {{"frequency", 3400.0f}, {"q", 0.9f}};
const PresetValue fpMuffled[] = {{"frequency", 600.0f}, {"q", 0.707f}};
const PluginPreset kLowpassPresets[] = {{"Darker", fpDark, 2}, {"Telephone top", fpPhone, 2}, {"Behind a wall", fpMuffled, 2}};
const PresetValue hpRumble[] = {{"frequency", 40.0f}, {"q", 0.707f}};
const PresetValue hpThin[] = {{"frequency", 300.0f}, {"q", 0.707f}};
const PluginPreset kHighpassPresets[] = {{"Rumble", hpRumble, 2}, {"Thin", hpThin, 2}};

const PluginInfo kLowpassInfo{"me.lowpass", "Low-pass", "Filter", 1, PluginKind::Effect, 0, kCutParams, 2, "Lets the lows through, takes the highs away above its frequency.",
                              kLowpassPresets, 3};
const PluginInfo kHighpassInfo{"me.highpass", "High-pass", "Filter", 1, PluginKind::Effect, 0, kCutParams, 2, "Lets the highs through, takes the lows away below its frequency.",
                               kHighpassPresets, 2};
const PluginInfo kPeakInfo{"me.peak", "EQ band", "Filter", 1, PluginKind::Effect, 0, kBandParams, 3, "Raises or lowers a band of frequencies around its frequency."};
const PluginInfo kLowShelfInfo{"me.lowShelf", "Low shelf", "Filter", 1, PluginKind::Effect, 0, kBandParams, 3, "Raises or lowers everything below its frequency."};
const PluginInfo kHighShelfInfo{"me.highShelf", "High shelf", "Filter", 1, PluginKind::Effect, 0, kBandParams, 3, "Raises or lowers everything above its frequency."};
const PluginInfo kCompressorInfo{"me.compressor", "Compressor", "Dynamics", 1, PluginKind::Effect, kPluginSidechain, kCompressorParams, 6,
                                 "Turns loud parts down above the threshold; keyed by another track or bus it ducks (music under dialogue).", kCompressorPresets, 4};
const PluginInfo kLimiterInfo{"me.limiter", "Limiter", "Dynamics", 1, PluginKind::Effect, 0, kLimiterParams, 2, "Keeps every sample under the ceiling.", kLimiterPresets, 3};
const PluginInfo kReverbInfo{"me.reverb", "Reverb", "Space", 1, PluginKind::Effect, kPluginHasTail | kPluginStereoOnly, kReverbParams, 3,
                             "A room's reverberation (use mix 100% on a bus other buses and tracks send to).", kReverbPresets, 3};
const PluginInfo kDelayInfo{"me.delay", "Delay", "Space", 1, PluginKind::Effect, kPluginHasTail, kDelayParams, 7,
                            "Echoes: synced to the tempo, ping-pong between the sides, darker and thinner as they repeat.", kDelayPresets, 4};
const PluginInfo kFaderInfo{"me.fader", "Fader", "Utility", 1, PluginKind::Effect, kPluginHidden, nullptr, 0,
                            "The event's volume and fades: effects before it work on the sound before them, after it on the faded sound."};
const PluginInfo kPannerInfo{"me.panner", "Panner", "Spatial", 1, PluginKind::Effect, kPluginSpatial, kSpatialParams, kSpatialParamCount,
                             "3D by equal-power stereo panning and the event's distance attenuation."};

template <class T>
std::unique_ptr<AudioEffect> make() {
    return std::make_unique<T>();
}

std::unique_ptr<AudioEffect> makePanner() { return std::make_unique<SpatialVoiceEffect>(nullptr); }

// The voices of the active Spatializer (me/audio/Spatializer.h) for a spatializer that registered no plugin of its
// own: what 3D events played with before spatializers were elements of a chain.
std::unique_ptr<SpatialVoice> spatializerVoice(uint32_t channels) {
    Spatializer* s = spatializer();
    return s ? s->createVoice(channels) : nullptr;
}
std::unique_ptr<AudioEffect> makeSpatializer() { return std::make_unique<SpatialVoiceEffect>(&spatializerVoice); }
const PluginInfo kSpatializerInfo{"me.spatializer", "Spatializer", "Spatial", 1, PluginKind::Effect, kPluginSpatial | kPluginHidden, kSpatialParams,
                                  kSpatialParamCount, "The voices of the active spatializer package (it falls back to the panner without one)."};

}  // namespace

void registerLibraryPlugins();   // EffectsLibrary.cpp
void registerGraphInstrument();  // GraphInstrument.cpp

void registerBuiltinPlugins() {
    static std::once_flag once;
    std::call_once(once, [] {
        registerLibraryPlugins();
        registerGraphInstrument();
        registerPlugin({&kLowpassInfo, &make<FilterEffect<FilterShape::Lowpass>>});
        registerPlugin({&kHighpassInfo, &make<FilterEffect<FilterShape::Highpass>>});
        registerPlugin({&kPeakInfo, &make<FilterEffect<FilterShape::Peak>>});
        registerPlugin({&kLowShelfInfo, &make<FilterEffect<FilterShape::LowShelf>>});
        registerPlugin({&kHighShelfInfo, &make<FilterEffect<FilterShape::HighShelf>>});
        registerPlugin({&kCompressorInfo, &make<CompressorEffect>});
        registerPlugin({&kLimiterInfo, &make<LimiterEffect>});
        registerPlugin({&kReverbInfo, &make<ReverbEffect>});
        registerPlugin({&kDelayInfo, &make<DelayEffect>});
        registerPlugin({&kFaderInfo, &make<FaderEffect>});
        registerPlugin({&kPannerInfo, &makePanner});
        registerPlugin({&kSpatializerInfo, &makeSpatializer});
    });
}

}  // namespace me::audio
