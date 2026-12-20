// Clips stretched in time without changing their pitch (AudioClip::stretch, and loops fitted to the event's tempo):
// the decoded sound is stretched once, offline, with Signalsmith Stretch (MIT), and the result is cached like a
// sound of its own (SoundCache), so playing a stretched clip costs what playing any clip costs.
#include "Stretch.h"

#include <algorithm>
#include <cmath>
#include <vector>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "signalsmith-stretch.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace me::audio {

std::shared_ptr<SoundData> stretchSound(const SoundData& in, double factor) {
    if (in.frames == 0 || in.channels == 0 || !(factor > 0.0)) return nullptr;
    factor = std::clamp(factor, 0.25, 4.0);
    const int channels = static_cast<int>(in.channels);
    const int inFrames = static_cast<int>(std::min<uint64_t>(in.frames, 0x7fffffff));
    const int outFrames = std::max(1, static_cast<int>(std::llround(static_cast<double>(inFrames) * factor)));
    // planar copies of the input; the output comes planar too
    std::vector<std::vector<float>> input(static_cast<size_t>(channels), std::vector<float>(static_cast<size_t>(inFrames)));
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < inFrames; ++i) input[static_cast<size_t>(c)][static_cast<size_t>(i)] = in.samples[static_cast<size_t>(i) * in.channels + static_cast<size_t>(c)];
    std::vector<std::vector<float>> output(static_cast<size_t>(channels), std::vector<float>(static_cast<size_t>(outFrames)));
    signalsmith::stretch::SignalsmithStretch<float> stretch;
    stretch.presetDefault(channels, static_cast<float>(in.sampleRate ? in.sampleRate : 48000));
    std::vector<float*> inPtr, outPtr;
    for (auto& v : input) inPtr.push_back(v.data());
    for (auto& v : output) outPtr.push_back(v.data());
    // the whole sound in one go: the stretcher aligns its latency itself
    stretch.exact(inPtr.data(), inFrames, outPtr.data(), outFrames);
    auto out = std::make_shared<SoundData>();
    out->channels = in.channels;
    out->sampleRate = in.sampleRate;
    out->frames = static_cast<uint64_t>(outFrames);
    out->samples.resize(static_cast<size_t>(outFrames) * in.channels);
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < outFrames; ++i) out->samples[static_cast<size_t>(i) * in.channels + static_cast<size_t>(c)] = output[static_cast<size_t>(c)][static_cast<size_t>(i)];
    return out;
}

AssetId stretchedKey(AssetId sound, float factor) {
    if (factor == 1.0f || !(factor > 0.0f)) return sound;
    const uint64_t q = static_cast<uint64_t>(std::llround(static_cast<double>(factor) * 10000.0));
    uint64_t h = sound ^ (q * 0x9E3779B97F4A7C15ull);
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 29;
    return h == sound ? h + 1 : h;
}

}  // namespace me::audio
