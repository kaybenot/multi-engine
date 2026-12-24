// What a sound is like in numbers (SoundAnalysis of me/audio/SoundGraph.h).
#include <algorithm>
#include <cmath>
#include <complex>

#include <nlohmann/json.hpp>

#include "me/audio/Loudness.h"
#include "me/audio/SoundGraph.h"

namespace me::audio {

namespace {

float toDb(float x) { return x > 1e-6f ? 20.0f * std::log10(x) : -120.0f; }

void fft(std::vector<std::complex<float>>& x) {
    const size_t n = x.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const std::complex<float> step = std::polar(1.0f, -6.2831853f / static_cast<float>(len));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (size_t k = 0; k < len / 2; ++k, w *= step) {
                const auto a = x[i + k], b = x[i + k + len / 2] * w;
                x[i + k] = a + b;
                x[i + k + len / 2] = a - b;
            }
        }
    }
}

struct Spectrum {
    float centroid = 0.0f, flatness = 0.0f;
};
// Of a piece of a mono signal (one window of at most 4096 samples from its middle).
Spectrum spectrumOf(const std::vector<float>& mono, size_t from, size_t to, float rate) {
    constexpr size_t kSize = 4096;
    if (to <= from) return {};
    const size_t length = std::min(kSize, to - from), start = from + (to - from - length) / 2;
    std::vector<std::complex<float>> x(kSize);
    for (size_t i = 0; i < length; ++i) x[i] = mono[start + i] * (0.5f - 0.5f * std::cos(6.2831853f * (static_cast<float>(i) + 0.5f) / static_cast<float>(length)));
    fft(x);
    double sum = 0.0, weighted = 0.0, logs = 0.0;
    int bins = 0;
    for (size_t k = 2; k < kSize / 2; ++k) {
        const float hz = static_cast<float>(k) * rate / static_cast<float>(kSize);
        if (hz > 16000.0f) break;
        const double power = std::norm(x[k]) + 1e-12;
        sum += power;
        weighted += power * hz;
        logs += std::log(power);
        ++bins;
    }
    Spectrum s;
    if (sum > 1e-7 && bins > 0) {
        s.centroid = static_cast<float>(weighted / sum);
        s.flatness = static_cast<float>(std::exp(logs / bins) / (sum / bins));
    }
    return s;
}

// The fundamental by autocorrelation; 0 when nothing repeats.
float pitchOf(const std::vector<float>& mono, size_t at, float rate) {
    const size_t window = std::min<size_t>(mono.size(), static_cast<size_t>(rate * 0.06f));
    if (window < 256) return 0.0f;
    const size_t start = std::min(at, mono.size() - window);
    const size_t half = window / 2;
    double energy = 0.0;
    for (size_t i = 0; i < half; ++i) energy += static_cast<double>(mono[start + i]) * mono[start + i];
    if (energy < 1e-7) return 0.0f;
    std::vector<float> r(half, 0.0f);
    float best = 0.0f;
    const size_t shortest = std::max<size_t>(2, static_cast<size_t>(rate / 5000.0f));
    bool dipped = false;
    for (size_t lag = 1; lag < half; ++lag) {
        double sum = 0.0, other = 0.0;
        for (size_t i = 0; i < half; ++i) sum += static_cast<double>(mono[start + i]) * mono[start + i + lag], other += static_cast<double>(mono[start + i + lag]) * mono[start + i + lag];
        r[lag] = static_cast<float>(sum / std::sqrt(energy * other + 1e-12));
        dipped = dipped || r[lag] < 0.3f;  // (the first peak is the sound with itself)
        if (dipped && lag >= shortest) best = std::max(best, r[lag]);
        else r[lag] = 0.0f;
    }
    if (best < 0.7f) return 0.0f;
    for (size_t lag = shortest; lag + 1 < half; ++lag)
        if (r[lag] >= best * 0.92f && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) {
            const float a = r[lag - 1], b = r[lag], c = r[lag + 1], d = a - 2.0f * b + c;
            return rate / (static_cast<float>(lag) + (std::fabs(d) > 1e-9f ? 0.5f * (a - c) / d : 0.0f));
        }
    return 0.0f;
}

}  // namespace

SoundAnalysis analyzeSound(const SoundData& sound) {
    SoundAnalysis a;
    if (!sound.frames || !sound.channels || !sound.sampleRate) return a;
    const float rate = static_cast<float>(sound.sampleRate);
    a.seconds = static_cast<float>(sound.frames) / rate;
    const size_t n = static_cast<size_t>(sound.frames);
    std::vector<float> mono(n);
    double square = 0.0, sides = 0.0;
    float peak = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const float l = sound.samples[i * sound.channels], r = sound.channels > 1 ? sound.samples[i * sound.channels + 1] : l;
        mono[i] = 0.5f * (l + r);
        square += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        sides += 0.5 * static_cast<double>(l - r) * (l - r);
        peak = std::max({peak, std::fabs(l), std::fabs(r)});
    }
    a.peakDb = toDb(peak);
    a.rmsDb = toDb(static_cast<float>(std::sqrt(square / static_cast<double>(n))));
    a.width = square > 0.0 ? static_cast<float>(std::min(1.0, sides / square * 0.5)) : 0.0f;
    a.loudness = measureLoudness(sound.samples.data(), sound.frames, sound.channels, sound.sampleRate).integrated;
    // the level in steps of 5 ms: where it is loudest, how fast it falls
    const size_t step = std::max<size_t>(1, static_cast<size_t>(rate * 0.005f));
    std::vector<float> level;
    for (size_t i = 0; i < n; i += step) {
        double e = 0.0;
        const size_t end = std::min(n, i + step);
        for (size_t k = i; k < end; ++k) e += static_cast<double>(mono[k]) * mono[k];
        level.push_back(static_cast<float>(std::sqrt(e / static_cast<double>(end - i))));
    }
    const size_t loudest = static_cast<size_t>(std::max_element(level.begin(), level.end()) - level.begin());
    a.attack = static_cast<float>(loudest * step) / rate;
    size_t last = level.size();
    while (last > loudest + 1 && level[last - 1] < level[loudest] * 0.1f) --last;
    a.decay20 = static_cast<float>((last - loudest) * step) / rate;
    const Spectrum whole = spectrumOf(mono, loudest * step, std::min(n, loudest * step + 4096), rate);
    a.noisiness = std::clamp(whole.flatness * 2.0f, 0.0f, 1.0f);
    a.pitch = pitchOf(mono, std::min(n - 1, loudest * step + step), rate);
    a.loopSeam = std::fabs(sound.samples[0] - sound.samples[(n - 1) * sound.channels]);
    double weights = 0.0, centres = 0.0;
    for (size_t part = 0; part < 16; ++part) {
        const size_t from = n * part / 16, to = n * (part + 1) / 16;
        double e = 0.0;
        for (size_t k = from; k < to; ++k) e += static_cast<double>(mono[k]) * mono[k];
        a.envelopeDb.push_back(to > from ? toDb(static_cast<float>(std::sqrt(e / static_cast<double>(to - from)))) : -120.0f);
        const Spectrum s = spectrumOf(mono, from, to, rate);
        a.centroids.push_back(s.centroid);
        weights += e;
        centres += e * s.centroid;
    }
    a.centroid = weights > 0.0 ? static_cast<float>(centres / weights) : 0.0f;
    const BandLevels bands = measureBands(sound.samples.data(), sound.frames, sound.channels, sound.sampleRate);
    for (int b = 0; b < BandLevels::kBands; ++b) a.bandsDb.emplace_back(BandLevels::kCenters[b], bands.db[b]);
    return a;
}

nlohmann::json SoundAnalysis::toJson() const {
    auto tidy = [&](float v, int digits) {
        const double k = std::pow(10.0, digits);
        return std::round(static_cast<double>(v) * k) / k;
    };
    nlohmann::json envelope = nlohmann::json::array(), bright = nlohmann::json::array(), bands = nlohmann::json::object();
    for (float v : envelopeDb) envelope.push_back(tidy(v, 1));
    for (float v : centroids) bright.push_back(static_cast<int>(v));
    for (const auto& [hz, db] : bandsDb) bands[hz < 1000.0f ? std::to_string(static_cast<int>(hz)) : std::to_string(static_cast<int>(hz / 1000.0f)) + "k"] = tidy(db, 1);
    return {{"seconds", tidy(seconds, 3)}, {"peakDb", tidy(peakDb, 1)}, {"rmsDb", tidy(rmsDb, 1)}, {"loudnessLufs", tidy(loudness, 1)}, {"attackSeconds", tidy(attack, 3)},
            {"decay20dBSeconds", tidy(decay20, 3)}, {"brightnessHz", static_cast<int>(centroid)}, {"pitchHz", tidy(pitch, 1)}, {"noisiness", tidy(noisiness, 2)},
            {"stereoWidth", tidy(width, 2)}, {"loopSeam", tidy(loopSeam, 3)}, {"levelOverTimeDb", envelope}, {"brightnessOverTimeHz", bright}, {"octaveBandsDb", bands}};
}

}  // namespace me::audio
