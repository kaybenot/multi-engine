#pragma once
// Small DSP pieces the built-in effects share: a state-variable filter, Cookbook biquads with cascades, an LFO,
// delay lines with fractional reads, tempo-synced lengths, a spectrum tap for the editor's panels. Everything is
// allocated in prepare-like calls (control thread) and allocation-free per sample.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

#include "Fft.h"
#include "me/audio/Plugin.h"

namespace me::audio::dsp {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline float dbToLin(float db) { return std::pow(10.0f, db / 20.0f); }
inline float linToDb(float g) { return g <= 1e-9f ? -180.0f : 20.0f * std::log10(g); }
inline float coef(float seconds, float rate) { return seconds <= 0.0f ? 0.0f : std::exp(-1.0f / (seconds * rate)); }
inline float flushTiny(float v) { return std::fabs(v) < 1e-20f ? 0.0f : v; }

// The Cookbook's biquad (transposed direct form II), one state per channel.
struct Biquad {
    enum Shape { Lowpass, Highpass, Bandpass, Notch, Peak, LowShelf, HighShelf, Allpass };
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1[2] = {0, 0}, z2[2] = {0, 0};

    void set(Shape type, float rate, float frequency, float q, float gainDb = 0.0f) {
        const float f = std::clamp(frequency, 10.0f, rate * 0.49f);
        const float w = kTwoPi * f / rate, cs = std::cos(w), sn = std::sin(w);
        const float alpha = sn / (2.0f * std::max(0.025f, q));
        const float A = std::pow(10.0f, gainDb / 40.0f);
        float a0 = 1, na1 = 0, na2 = 0, nb0 = 1, nb1 = 0, nb2 = 0;
        switch (type) {
            case Highpass: nb0 = (1 + cs) * 0.5f, nb1 = -(1 + cs), nb2 = (1 + cs) * 0.5f, a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha; break;
            case Bandpass: nb0 = alpha, nb1 = 0, nb2 = -alpha, a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha; break;
            case Notch: nb0 = 1, nb1 = -2 * cs, nb2 = 1, a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha; break;
            case Allpass: nb0 = 1 - alpha, nb1 = -2 * cs, nb2 = 1 + alpha, a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha; break;
            case Peak: nb0 = 1 + alpha * A, nb1 = -2 * cs, nb2 = 1 - alpha * A, a0 = 1 + alpha / A, na1 = -2 * cs, na2 = 1 - alpha / A; break;
            case LowShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) - (A - 1) * cs + k), nb1 = 2 * A * ((A - 1) - (A + 1) * cs), nb2 = A * ((A + 1) - (A - 1) * cs - k);
                a0 = (A + 1) + (A - 1) * cs + k, na1 = -2 * ((A - 1) + (A + 1) * cs), na2 = (A + 1) + (A - 1) * cs - k;
                break;
            }
            case HighShelf: {
                const float k = 2 * std::sqrt(A) * alpha;
                nb0 = A * ((A + 1) + (A - 1) * cs + k), nb1 = -2 * A * ((A - 1) + (A + 1) * cs), nb2 = A * ((A + 1) + (A - 1) * cs - k);
                a0 = (A + 1) - (A - 1) * cs + k, na1 = 2 * ((A - 1) - (A + 1) * cs), na2 = (A + 1) - (A - 1) * cs - k;
                break;
            }
            case Lowpass:
            default: nb0 = (1 - cs) * 0.5f, nb1 = 1 - cs, nb2 = (1 - cs) * 0.5f, a0 = 1 + alpha, na1 = -2 * cs, na2 = 1 - alpha; break;
        }
        b0 = nb0 / a0, b1 = nb1 / a0, b2 = nb2 / a0, a1 = na1 / a0, a2 = na2 / a0;
    }
    float tick(float x, int c) {
        const float y = b0 * x + z1[c];
        z1[c] = b1 * x - a1 * y + z2[c];
        z2[c] = b2 * x - a2 * y;
        return y;
    }
    void run(float* io, uint32_t frames, int c) {
        float s1 = z1[c], s2 = z2[c];
        for (uint32_t i = 0; i < frames; ++i) {
            const float x = io[i];
            const float y = b0 * x + s1;
            s1 = b1 * x - a1 * y + s2;
            s2 = b2 * x - a2 * y;
            io[i] = y;
        }
        z1[c] = flushTiny(s1);
        z2[c] = flushTiny(s2);
    }
    void clear() { z1[0] = z1[1] = z2[0] = z2[1] = 0.0f; }
    // The response at `frequency` (magnitude, linear): what the editor draws.
    float magnitude(float frequency, float rate) const {
        const std::complex<float> z = std::polar(1.0f, -kTwoPi * frequency / rate);
        const std::complex<float> num = b0 + b1 * z + b2 * z * z, den = 1.0f + a1 * z + a2 * z * z;
        return std::abs(num / den);
    }
};

// The topology-preserving state-variable filter (Simper): smooth under fast cutoff changes, all four outputs.
struct Svf {
    float ic1[2] = {0, 0}, ic2[2] = {0, 0};
    float a1 = 1, a2 = 0, a3 = 0, k = 1;
    void set(float rate, float cutoff, float q) {
        const float g = std::tan(kPi * std::clamp(cutoff, 10.0f, rate * 0.49f) / rate);
        k = 1.0f / std::max(0.05f, q);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    // mode: 0 low-pass, 1 high-pass, 2 band-pass, 3 notch
    float tick(float v0, int c, int mode) {
        const float v3 = v0 - ic2[c];
        const float v1 = a1 * ic1[c] + a2 * v3;
        const float v2 = ic2[c] + a2 * ic1[c] + a3 * v3;
        ic1[c] = 2.0f * v1 - ic1[c];
        ic2[c] = 2.0f * v2 - ic2[c];
        switch (mode) {
            case 1: return v0 - k * v1 - v2;
            case 2: return v1;
            case 3: return v0 - k * v1;
            default: return v2;
        }
    }
    void clear() { ic1[0] = ic1[1] = ic2[0] = ic2[1] = 0.0f; }
    void flush() {
        for (int c = 0; c < 2; ++c) ic1[c] = flushTiny(ic1[c]), ic2[c] = flushTiny(ic2[c]);
    }
};

// A delay line with fractional (linear) reads. Its size is fixed by allocate().
struct DelayLine {
    std::vector<float> buf;
    size_t at = 0;
    void allocate(size_t frames) {
        buf.assign(std::max<size_t>(4, frames + 2), 0.0f);
        at = 0;
    }
    void clear() { std::fill(buf.begin(), buf.end(), 0.0f); }
    void push(float x) {
        buf[at] = x;
        if (++at >= buf.size()) at = 0;
    }
    // `delay` frames ago (>= 1 after the push of this frame's sample: 0 is the sample just pushed)
    float read(float delay) const {
        const float d = std::clamp(delay, 0.0f, static_cast<float>(buf.size() - 2));
        const size_t whole = static_cast<size_t>(d);
        const float frac = d - static_cast<float>(whole);
        const size_t n = buf.size();
        const size_t i0 = (at + n - 1 - whole) % n, i1 = (at + n - 2 - whole) % n;
        return buf[i0] + (buf[i1] - buf[i0]) * frac;
    }
};

// A low-frequency oscillator: shape 0 sine, 1 triangle, 2 square, 3 saw; output -1..1.
struct Lfo {
    double phase = 0.0;
    static float shapeAt(double p, int shape) {
        p -= std::floor(p);
        switch (shape) {
            case 1: return static_cast<float>(p < 0.5 ? 4.0 * p - 1.0 : 3.0 - 4.0 * p);
            case 2: return p < 0.5 ? 1.0f : -1.0f;
            case 3: return static_cast<float>(2.0 * p - 1.0);
            default: return std::sin(kTwoPi * static_cast<float>(p));
        }
    }
    float next(double hz, double rate, int shape, double offset = 0.0) {
        const float v = shapeAt(phase + offset, shape);
        phase += hz / rate;
        if (phase >= 1.0) phase -= std::floor(phase);
        return v;
    }
};

// Tempo-synced lengths: the names of the choice and beats per division.
inline const char* const* syncNames() {
    static const char* const names[] = {"Off", "1/1", "1/2", "1/4", "1/4 dotted", "1/4 triplet", "1/8", "1/8 dotted", "1/8 triplet", "1/16", "1/32"};
    return names;
}
constexpr int kSyncCount = 11;
inline double syncBeats(int choice) {
    static const double beats[] = {0.0, 4.0, 2.0, 1.0, 1.5, 2.0 / 3.0, 0.5, 0.75, 1.0 / 3.0, 0.25, 0.125};
    return choice > 0 && choice < kSyncCount ? beats[choice] : 0.0;
}
// Seconds of a synced division at the transport's tempo; `fallback` when not synced or there is no tempo.
inline double syncSeconds(int choice, const Transport* t, double fallback) {
    const double beats = syncBeats(choice);
    if (beats <= 0.0 || !t || t->tempo <= 0.0) return fallback;
    return beats * 60.0 / t->tempo;
}

// What the editor's panels draw of an effect's output: a spectrum in 64 bands from 20 Hz to 20 kHz (dB). The audio
// thread computes it only while somebody reads it (a readout in the last second): it costs a game nothing.
class SpectrumTap {
public:
    static constexpr int kBands = 64;
    static constexpr uint32_t kSize = 2048;
    void prepare(uint32_t rate) {
        rate_ = rate;
        ring_.assign(kSize, 0.0f);
        work_.assign(kSize, {});
        fft_.resize(kSize);
        for (auto& b : bands_) b.store(-120.0f, std::memory_order_relaxed);
    }
    // Audio thread: one mono sample at a time is too slow; a block of channel 0 (and 1, averaged).
    void feed(const float* const* ch, uint32_t channels, uint32_t frames) {
        if (wanted_.load(std::memory_order_relaxed) <= 0) return;
        for (uint32_t i = 0; i < frames; ++i) {
            const float x = channels > 1 ? 0.5f * (ch[0][i] + ch[1][i]) : ch[0][i];
            ring_[at_] = x;
            if (++at_ >= kSize) at_ = 0;
        }
        since_ += frames;
        if (since_ < kSize / 2) return;
        since_ = 0;
        wanted_.fetch_sub(1, std::memory_order_relaxed);
        for (uint32_t i = 0; i < kSize; ++i) {
            const float w = 0.5f - 0.5f * std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(kSize));
            work_[i] = {ring_[(at_ + i) % kSize] * w, 0.0f};
        }
        fft_.transform(work_.data(), false);
        const float scale = 4.0f / static_cast<float>(kSize);
        for (int b = 0; b < kBands; ++b) {
            const float f0 = 20.0f * std::pow(1000.0f, static_cast<float>(b) / kBands), f1 = 20.0f * std::pow(1000.0f, static_cast<float>(b + 1) / kBands);
            const uint32_t i0 = std::max<uint32_t>(1, static_cast<uint32_t>(f0 / static_cast<float>(rate_) * kSize));
            const uint32_t i1 = std::max<uint32_t>(i0 + 1, std::min<uint32_t>(kSize / 2, static_cast<uint32_t>(f1 / static_cast<float>(rate_) * kSize)));
            float peak = 0.0f;
            for (uint32_t i = i0; i < i1; ++i) peak = std::max(peak, std::abs(work_[i]) * scale);
            const float db = linToDb(peak);
            const float old = bands_[b].load(std::memory_order_relaxed);
            bands_[b].store(db > old ? db : old + (db - old) * 0.35f, std::memory_order_relaxed);  // falls back gently
        }
    }
    // Any thread: band 0..63 in dB; keeps the analysis on for about a second.
    float band(int b) const {
        wanted_.store(24, std::memory_order_relaxed);
        return b >= 0 && b < kBands ? bands_[b].load(std::memory_order_relaxed) : -120.0f;
    }
    static float bandFrequency(int b) { return 20.0f * std::pow(1000.0f, (static_cast<float>(b) + 0.5f) / kBands); }

private:
    uint32_t rate_ = 48000;
    std::vector<float> ring_;
    std::vector<std::complex<float>> work_;
    Fft fft_;
    uint32_t at_ = 0, since_ = 0;
    std::atomic<float> bands_[kBands];
    mutable std::atomic<int> wanted_{0};
};

}  // namespace me::audio::dsp
