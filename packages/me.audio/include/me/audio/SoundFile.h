#pragma once
// Sound files outside the engine's mixer: decoding a whole file (wav, flac, mp3, ogg; a .soundgraph is rendered) to floats, the peaks an
// editor draws a waveform from, and what a game build does with the project's sounds.
//
// A build writes sounds as IMA ADPCM .wav files (4 bits per sample: a quarter of 16-bit PCM) at the project's
// sample rate, so a game is smaller and never resamples while it loads. ADPCM is a fixed-rate codec without a
// psychoacoustic model: fine for effects, steps, voices; audible as a faint hiss on quiet, pure sounds. Files
// that are compressed already (ogg, mp3), the sounds of streaming events (music), of events that loop (a
// compressed sound may be up to 7 samples longer: no seamless loop) and of events marked lossless are copied
// as they are.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace me::audio {

struct SoundData {
    std::vector<float> samples;  // interleaved
    uint32_t channels = 0;
    uint32_t sampleRate = 0;
    uint64_t frames = 0;
    size_t bytes() const { return samples.size() * sizeof(float); }
};

// Decodes a whole file to 32-bit float at `sampleRate` (0 = the file's). Null when it cannot be read.
std::shared_ptr<SoundData> decodeSoundFile(const std::filesystem::path& file, uint32_t sampleRate);

// The same a piece at a time, for a process without threads (the web build): step() until it returns false, then
// take().
class SoundDecoder {
public:
    SoundDecoder(const std::filesystem::path& file, uint32_t sampleRate);
    ~SoundDecoder();
    SoundDecoder(const SoundDecoder&) = delete;
    SoundDecoder& operator=(const SoundDecoder&) = delete;
    bool step(uint32_t frames);
    std::shared_ptr<SoundData> take();  // null when the file cannot be read

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// What a sound file is, from its header (no decoding): false when it cannot be read.
struct SoundFileInfo {
    uint32_t channels = 0;
    uint32_t sampleRate = 0;
    uint64_t frames = 0;      // 0 when the format does not say (ogg)
    bool compressed = false;  // lossy already: mp3, ogg, or a wav that is not plain PCM / float
};
bool readSoundFileInfo(const std::filesystem::path& file, SoundFileInfo& out);

// The lowest and highest sample of every `framesPerPeak` frames, all channels together: what a waveform is
// drawn from. Two floats (min, max) per peak.
std::vector<float> soundPeaks(const SoundData& sound, uint32_t framesPerPeak);

// Writes `sound` as an IMA ADPCM .wav (mono or stereo; more channels are mixed down to stereo).
bool writeAdpcmWav(const std::filesystem::path& file, const SoundData& sound, std::string* error = nullptr);

// A project's Audio/ folder for a game build: `from` -> `to`. Everything is copied; sound files under
// Sources/ that are plain PCM (wav) or flac become ADPCM at `sampleRate` unless an event says otherwise (see
// the top of this file). `compress` false: a plain copy. Returns false with `error` when a file cannot be
// written.
struct AudioBuildReport {
    int files = 0;
    int compressed = 0;
    int rendered = 0;          // sound graphs that became sounds
    uint64_t bytesBefore = 0;  // of the sounds that were compressed
    uint64_t bytesAfter = 0;
};
bool buildAudioFolder(const std::filesystem::path& from, const std::filesystem::path& to, bool compress, AudioBuildReport& report,
                      std::string* error = nullptr);

}  // namespace me::audio
