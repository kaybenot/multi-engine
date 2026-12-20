#include "me/audio/Loudness.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace me::audio {

namespace {

constexpr double kPi = 3.14159265358979323846;

// A second-order section, direct form I, in double (the K-weighting's low corner is 38 Hz).
struct Section {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    double run(double x) {
        const double y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

// The K-weighting of BS.1770 for any sample rate (the two stages' analog prototypes, bilinear transform).
void kWeighting(double rate, Section& shelf, Section& highpass) {
    {
        const double f0 = 1681.974450955533, gain = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan(kPi * f0 / rate);
        const double vh = std::pow(10.0, gain / 20.0);
        const double vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        shelf.b0 = (vh + vb * k / q + k * k) / a0;
        shelf.b1 = 2.0 * (k * k - vh) / a0;
        shelf.b2 = (vh - vb * k / q + k * k) / a0;
        shelf.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf.a2 = (1.0 - k / q + k * k) / a0;
    }
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan(kPi * f0 / rate);
        const double a0 = 1.0 + k / q + k * k;
        highpass.b0 = 1.0;
        highpass.b1 = -2.0;
        highpass.b2 = 1.0;
        highpass.a1 = 2.0 * (k * k - 1.0) / a0;
        highpass.a2 = (1.0 - k / q + k * k) / a0;
    }
}

double toLufs(double meanSquare) { return meanSquare <= 1e-20 ? -70.0 : -0.691 + 10.0 * std::log10(meanSquare); }

// Mean square sums of consecutive steps of `step` frames; windows are made of several steps.
double windowLoudness(const std::vector<double>& steps, size_t first, size_t count, size_t stepFrames) {
    double sum = 0.0;
    for (size_t i = first; i < first + count && i < steps.size(); ++i) sum += steps[i];
    return toLufs(sum / static_cast<double>(count * stepFrames));
}

// The highest absolute value of the signal between its samples: 4x oversampling through a windowed sinc.
float truePeak(const float* samples, uint64_t frames, uint32_t channels, uint32_t used) {
    constexpr int kPhases = 4, kTaps = 12;  // per phase
    static float filter[kPhases][kTaps];
    static bool made = false;
    if (!made) {
        for (int p = 0; p < kPhases; ++p)
            for (int t = 0; t < kTaps; ++t) {
                const double x = (t - kTaps / 2 + 1) - static_cast<double>(p) / kPhases;  // distance in input samples
                const double sinc = std::fabs(x) < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x);
                const double w = 0.5 + 0.5 * std::cos(kPi * x / (kTaps / 2.0));                   // Hann
                filter[p][t] = static_cast<float>(sinc * w);
            }
        made = true;
    }
    float peak = 0.0f;
    for (uint32_t c = 0; c < used; ++c) {
        for (uint64_t i = 0; i < frames; ++i) {
            for (int p = 0; p < kPhases; ++p) {
                float acc = 0.0f;
                for (int t = 0; t < kTaps; ++t) {
                    const int64_t at = static_cast<int64_t>(i) + t - kTaps / 2 + 1;
                    if (at < 0 || at >= static_cast<int64_t>(frames)) continue;
                    acc += filter[p][t] * samples[static_cast<uint64_t>(at) * channels + c];
                }
                peak = std::max(peak, std::fabs(acc));
            }
        }
    }
    return peak;
}

}  // namespace

Loudness measureLoudness(const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate) {
    Loudness out;
    if (!samples || frames == 0 || channels == 0 || sampleRate == 0) return out;
    const uint32_t used = std::min<uint32_t>(channels, 2);
    float peak = 0.0f;
    for (uint64_t i = 0; i < frames * channels; ++i) peak = std::max(peak, std::fabs(samples[i]));
    out.samplePeakDb = peak > 0.0f ? 20.0f * std::log10(peak) : -120.0f;
    const float tp = std::max(peak, truePeak(samples, frames, channels, used));
    out.truePeakDb = tp > 0.0f ? 20.0f * std::log10(tp) : -120.0f;

    // K-weighted mean square in steps of 100 ms (both channels weighted 1)
    const size_t stepFrames = std::max<size_t>(1, sampleRate / 10);
    std::vector<double> steps;
    Section shelf[2], highpass[2];
    for (uint32_t c = 0; c < used; ++c) kWeighting(sampleRate, shelf[c], highpass[c]);
    double acc = 0.0;
    size_t inStep = 0;
    for (uint64_t i = 0; i < frames; ++i) {
        for (uint32_t c = 0; c < used; ++c) {
            const double y = highpass[c].run(shelf[c].run(samples[i * channels + c]));
            acc += y * y;
        }
        if (++inStep == stepFrames) {
            steps.push_back(acc);
            acc = 0.0;
            inStep = 0;
        }
    }
    if (inStep > 0) steps.push_back(acc * static_cast<double>(stepFrames) / static_cast<double>(inStep));  // the last, partial step
    // momentary (400 ms = 4 steps) and short-term (3 s = 30 steps) windows, every 100 ms
    std::vector<double> momentary, shortTerm;
    const size_t m = std::min<size_t>(4, steps.size()), s = std::min<size_t>(30, steps.size());
    for (size_t i = 0; i + m <= steps.size(); ++i) momentary.push_back(windowLoudness(steps, i, m, stepFrames));
    for (size_t i = 0; i + s <= steps.size(); ++i) shortTerm.push_back(windowLoudness(steps, i, s, stepFrames));
    for (double l : momentary) out.momentaryMax = std::max(out.momentaryMax, static_cast<float>(l));
    for (double l : shortTerm) out.shortTermMax = std::max(out.shortTermMax, static_cast<float>(l));
    // integrated: the momentary blocks above -70 LUFS, then those above (their mean - 10 LU)
    auto gatedMean = [&](double relative) {
        double sum = 0.0;
        size_t n = 0;
        for (size_t i = 0; i < momentary.size(); ++i) {
            if (momentary[i] <= -70.0) continue;
            double e = 0.0;
            for (size_t k = i; k < i + m; ++k) e += steps[k];
            if (relative > -1e9 && momentary[i] <= relative) continue;
            sum += e / static_cast<double>(m * stepFrames);
            ++n;
        }
        return n ? toLufs(sum / static_cast<double>(n)) : -70.0;
    };
    const double ungated = gatedMean(-1e10);
    if (ungated > -70.0) out.integrated = static_cast<float>(gatedMean(ungated - 10.0));
    // loudness range: short-term values above -70 and above (their mean - 20 LU), 10th to 95th percentile
    std::vector<double> st;
    double stSum = 0.0;
    for (double l : shortTerm)
        if (l > -70.0) {
            st.push_back(l);
            stSum += std::pow(10.0, (l + 0.691) / 10.0);
        }
    if (!st.empty()) {
        const double gate = toLufs(stSum / static_cast<double>(st.size())) - 20.0;
        std::erase_if(st, [&](double l) { return l <= gate; });
        std::sort(st.begin(), st.end());
        if (st.size() > 1) {
            const double lo = st[static_cast<size_t>(0.10 * static_cast<double>(st.size() - 1))];
            const double hi = st[static_cast<size_t>(0.95 * static_cast<double>(st.size() - 1))];
            out.range = static_cast<float>(hi - lo);
        }
    }
    return out;
}

BandLevels measureBands(const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate) {
    BandLevels out;
    const double rate = sampleRate ? sampleRate : 48000.0;
    for (int b = 0; b < BandLevels::kBands; ++b) {
        out.db[b] = -120.0f;
        const double f0 = BandLevels::kCenters[b];
        if (f0 * 1.41 >= rate * 0.5 || frames == 0 || channels == 0) continue;
        // a band-pass (RBJ, constant 0 dB peak gain) an octave wide, twice for steeper skirts, over the mono mix
        const double w = 2.0 * 3.14159265358979 * f0 / rate, q = 1.414, alpha = std::sin(w) / (2.0 * q);
        const double a0 = 1.0 + alpha, b0 = alpha / a0, b2 = -alpha / a0, a1 = -2.0 * std::cos(w) / a0, a2 = (1.0 - alpha) / a0;
        double x1[2] = {0, 0}, x2[2] = {0, 0}, y1[2] = {0, 0}, y2[2] = {0, 0}, energy = 0.0;
        for (uint64_t i = 0; i < frames; ++i) {
            double x = 0.0;
            for (uint32_t c = 0; c < std::min<uint32_t>(channels, 2); ++c) x += samples[i * channels + c];
            x /= std::min<uint32_t>(channels, 2);
            for (int s = 0; s < 2; ++s) {
                const double y = b0 * x + b2 * x2[s] - a1 * y1[s] - a2 * y2[s];
                x2[s] = x1[s], x1[s] = x, y2[s] = y1[s], y1[s] = y;
                x = y;
            }
            energy += x * x;
        }
        const double rms = std::sqrt(energy / static_cast<double>(frames));
        if (rms > 1e-6) out.db[b] = static_cast<float>(20.0 * std::log10(rms));
    }
    return out;
}

}  // namespace me::audio
