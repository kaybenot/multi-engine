#pragma once
// How loud a piece of sound is, the way broadcast and streaming measure it (ITU-R BS.1770-4 / EBU R 128):
// loudness in LUFS from K-weighted, gated mean square, and the true peak (between samples, from 4x oversampling).
// Used to normalize clips, in export reports and by the loudness meter.
#include <cstdint>

namespace me::audio {

struct Loudness {
    float integrated = -70.0f;      // LUFS, gated over the whole piece (-70 = silence)
    float momentaryMax = -70.0f;    // LUFS, the loudest 400 ms
    float shortTermMax = -70.0f;    // LUFS, the loudest 3 s
    float range = 0.0f;             // LU, loudness range (10th to 95th percentile of short-term loudness)
    float samplePeakDb = -120.0f;   // dBFS, the highest sample
    float truePeakDb = -120.0f;     // dBTP, the highest point of the signal between samples
};

// `samples`: `frames` interleaved frames of `channels` channels (1 or 2; more: the first two) at `sampleRate`.
Loudness measureLoudness(const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate);

}  // namespace me::audio
