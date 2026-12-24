#include "me/audio/SoundFile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>

#include <miniaudio.h>
#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/SoundGraph.h"
#include "me/core/VirtualFiles.h"
#include "AudioFiles.h"

namespace me::audio {
namespace fs = std::filesystem;

namespace {

std::string lowerExtension(const fs::path& file) {
    std::string e = file.extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e;
}

// ---- IMA ADPCM (the DVI variant .wav files hold): 4 bits per sample, the step adapts to the signal
constexpr int kIndexTable[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
constexpr int kStepTable[89] = {7,    8,    9,    10,   11,   12,   13,   14,   16,   17,   19,   21,    23,    25,    28,    31,    34,    37,
                                41,   45,   50,   55,   60,   66,   73,   80,   88,   97,   107,  118,   130,   143,   157,   173,   190,   209,
                                230,  253,  279,  307,  337,  371,  408,  449,  494,  544,  598,  658,   724,   796,   876,   963,   1060,  1166,
                                1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660,  4026,  4428,  4871,  5358,  5894,  6484,
                                7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

struct AdpcmState {
    int predictor = 0;
    int index = 0;

    uint8_t encode(int sample) {
        int diff = sample - predictor;
        uint8_t code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }
        const int step = kStepTable[index];
        int delta = step >> 3;
        if (diff >= step) {
            code |= 4;
            diff -= step;
            delta += step;
        }
        if (diff >= step >> 1) {
            code |= 2;
            diff -= step >> 1;
            delta += step >> 1;
        }
        if (diff >= step >> 2) {
            code |= 1;
            delta += step >> 2;
        }
        predictor = std::clamp(predictor + ((code & 8) ? -delta : delta), -32768, 32767);
        index = std::clamp(index + kIndexTable[code], 0, 88);
        return code;
    }
};

int16_t toInt16(float v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)); }

}  // namespace

struct SoundDecoder::Impl {
    ma_decoder decoder;
    std::shared_ptr<SoundData> data;  // null: the file cannot be read
    std::vector<float> buffer;
    // a sound graph is not decoded but rendered, whole, by the first step()
    fs::path graph;
    uint32_t graphRate = 0;
};

SoundDecoder::SoundDecoder(const fs::path& file, uint32_t sampleRate) : impl_(std::make_unique<Impl>()) {
    Impl& m = *impl_;
    if (lowerExtension(file) == kSoundGraphExtension) {
        m.graph = file;
        m.graphRate = sampleRate;
        return;
    }
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, sampleRate);
    if (initDecoder(file, config, m.decoder) != MA_SUCCESS) return;  // loose, or in a game build's content package
    if (m.decoder.outputChannels == 0 || m.decoder.outputSampleRate == 0) {
        ma_decoder_uninit(&m.decoder);
        return;
    }
    m.data = std::make_shared<SoundData>();
    m.data->channels = m.decoder.outputChannels;
    m.data->sampleRate = m.decoder.outputSampleRate;
    ma_uint64 expected = 0;
    if (ma_decoder_get_length_in_pcm_frames(&m.decoder, &expected) == MA_SUCCESS && expected > 0)
        m.data->samples.reserve(static_cast<size_t>(expected) * m.data->channels);
}

SoundDecoder::~SoundDecoder() {
    if (impl_->data && impl_->graph.empty()) ma_decoder_uninit(&impl_->decoder);
}

bool SoundDecoder::step(uint32_t frames) {
    Impl& m = *impl_;
    if (!m.graph.empty()) {
        SoundGraphDesc desc;
        if (!m.data && readSoundGraph(m.graph, desc)) m.data = renderSoundGraph(desc, m.graphRate, sharedSoundLoader());
        return false;
    }
    if (!m.data) return false;
    m.buffer.resize(static_cast<size_t>(frames) * m.data->channels);
    ma_uint64 read = 0;
    const ma_result r = ma_decoder_read_pcm_frames(&m.decoder, m.buffer.data(), frames, &read);
    if (read > 0) m.data->samples.insert(m.data->samples.end(), m.buffer.begin(), m.buffer.begin() + static_cast<size_t>(read) * m.data->channels);
    return r == MA_SUCCESS && read > 0;
}

std::shared_ptr<SoundData> SoundDecoder::take() {
    Impl& m = *impl_;
    if (!m.data) return nullptr;
    if (m.graph.empty()) ma_decoder_uninit(&m.decoder);
    std::shared_ptr<SoundData> data = std::move(m.data);
    data->frames = data->samples.size() / data->channels;
    data->samples.shrink_to_fit();
    if (data->frames == 0) return nullptr;
    return data;
}

std::shared_ptr<SoundData> decodeSoundFile(const fs::path& file, uint32_t sampleRate) {
    SoundDecoder decoder(file, sampleRate);
    while (decoder.step(16384)) {}
    return decoder.take();
}

bool readSoundFileInfo(const fs::path& file, SoundFileInfo& out) {
    out = SoundFileInfo{};
    const std::string ext = lowerExtension(file);
    if (ext == kSoundGraphExtension) {
        SoundGraphDesc desc;
        if (!readSoundGraph(file, desc)) return false;
        out.channels = static_cast<uint32_t>(desc.channels);
        out.sampleRate = 48000;  // (it is rendered at any rate)
        out.frames = static_cast<uint64_t>(std::llround(static_cast<double>(desc.length) * out.sampleRate));
        if (out.frames == 0)  // it lasts until it is silent: only making it tells
            if (const auto sound = decodeSoundFile(file, out.sampleRate)) out.frames = sound->frames;
        return true;
    }
    out.compressed = ext == ".mp3" || ext == ".ogg";
    if (ext == ".wav") {  // PCM (1) and float (3) are plain; anything else (ADPCM, ...) is compressed already
        std::ifstream in(file, std::ios::binary);  // the editor's sources (the header only)
        char riff[12] = {};
        if (!in.read(riff, 12) || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return false;
        for (;;) {
            char id[4];
            uint32_t size = 0;
            if (!in.read(id, 4) || !in.read(reinterpret_cast<char*>(&size), 4)) break;
            if (std::memcmp(id, "fmt ", 4) == 0) {
                uint16_t tag = 0;
                in.read(reinterpret_cast<char*>(&tag), 2);
                if (tag == 0xFFFE && size >= 26) {  // extensible: the real format is in the sub-format
                    in.seekg(22, std::ios::cur);
                    in.read(reinterpret_cast<char*>(&tag), 2);
                }
                out.compressed = tag != 1 && tag != 3;
                break;
            }
            in.seekg(size + (size & 1), std::ios::cur);
        }
    }
    ma_decoder decoder;
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    if (initDecoder(file, config, decoder) != MA_SUCCESS) return false;
    out.channels = decoder.outputChannels;
    out.sampleRate = decoder.outputSampleRate;
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS) out.frames = length;
    ma_decoder_uninit(&decoder);
    return out.channels > 0 && out.sampleRate > 0;
}

std::vector<float> soundPeaks(const SoundData& sound, uint32_t framesPerPeak) {
    std::vector<float> peaks;
    if (sound.channels == 0 || framesPerPeak == 0) return peaks;
    const uint64_t count = (sound.frames + framesPerPeak - 1) / framesPerPeak;
    peaks.reserve(static_cast<size_t>(count) * 2);
    for (uint64_t p = 0; p < count; ++p) {
        const uint64_t begin = p * framesPerPeak, end = std::min<uint64_t>(sound.frames, begin + framesPerPeak);
        float lo = 0.0f, hi = 0.0f;
        const float* s = sound.samples.data() + begin * sound.channels;
        const float* last = sound.samples.data() + end * sound.channels;
        for (; s < last; ++s) {
            lo = std::min(lo, *s);
            hi = std::max(hi, *s);
        }
        peaks.push_back(lo);
        peaks.push_back(hi);
    }
    return peaks;
}

bool writeAdpcmWav(const fs::path& file, const SoundData& sound, std::string* error) {
    if (sound.channels == 0 || sound.frames == 0 || sound.sampleRate == 0) {
        if (error) *error = "no sound to write to " + file.generic_string();
        return false;
    }
    const uint32_t channels = sound.channels >= 2 ? 2u : 1u;
    // 16-bit samples, at most two channels (more are mixed down: the left ones to the left, the right ones to the right)
    std::vector<int16_t> pcm(static_cast<size_t>(sound.frames) * channels);
    for (uint64_t f = 0; f < sound.frames; ++f) {
        const float* in = sound.samples.data() + f * sound.channels;
        if (sound.channels <= 2) {
            for (uint32_t c = 0; c < channels; ++c) pcm[f * channels + c] = toInt16(in[c]);
        } else {
            float left = 0.0f, right = 0.0f;
            int nl = 0, nr = 0;
            for (uint32_t c = 0; c < sound.channels; ++c) {
                if (c % 2 == 0) left += in[c], ++nl;
                else right += in[c], ++nr;
            }
            pcm[f * 2] = toInt16(left / static_cast<float>(std::max(1, nl)));
            pcm[f * 2 + 1] = toInt16(right / static_cast<float>(std::max(1, nr)));
        }
    }
    // a block: per channel a header (its first sample and step index), then its other samples in groups of 8
    const uint32_t perChannel = 256u * (sound.sampleRate <= 11025 ? 1u : sound.sampleRate <= 22050 ? 2u : 4u);
    const uint32_t blockAlign = perChannel * channels;
    const uint32_t samplesPerBlock = (perChannel - 4) * 2 + 1;
    const uint64_t blocks = (sound.frames + samplesPerBlock - 1) / samplesPerBlock;
    // The last block holds only the groups of 8 samples the sound needs: readers count the sound's length from
    // the bytes of data (the "fact" chunk is ignored for this format by many), so a whole last block would add
    // up to 40 ms of the last sample. This way at most 7 samples are added.
    const uint64_t lastSamples = sound.frames - (blocks - 1) * samplesPerBlock;
    const uint32_t lastGroups = static_cast<uint32_t>((lastSamples - 1 + 7) / 8);
    std::vector<uint8_t> data(static_cast<size_t>(blocks - 1) * blockAlign + (4 + lastGroups * 4) * channels, 0);
    AdpcmState state[2];
    // the step the sound starts with: the size of its first move (the codec would need many samples to get
    // there from its smallest step: a sound that starts abruptly would start wrong)
    for (uint32_t c = 0; c < channels && sound.frames > 1; ++c) {
        const int move = std::abs(static_cast<int>(pcm[channels + c]) - static_cast<int>(pcm[c]));
        while (state[c].index < 88 && kStepTable[state[c].index] < move) ++state[c].index;
    }
    auto sampleAt = [&](uint64_t frame, uint32_t c) -> int { return pcm[std::min<uint64_t>(frame, sound.frames - 1) * channels + c]; };  // the end repeats
    for (uint64_t b = 0; b < blocks; ++b) {
        uint8_t* block = data.data() + b * blockAlign;
        const uint64_t first = b * samplesPerBlock;
        for (uint32_t c = 0; c < channels; ++c) {
            const int s = sampleAt(first, c);
            state[c].predictor = s;
            block[c * 4] = static_cast<uint8_t>(s & 0xFF);
            block[c * 4 + 1] = static_cast<uint8_t>((s >> 8) & 0xFF);
            block[c * 4 + 2] = static_cast<uint8_t>(state[c].index);
            block[c * 4 + 3] = 0;
        }
        uint8_t* out = block + 4 * channels;
        const uint32_t groups = b + 1 == blocks ? lastGroups : (samplesPerBlock - 1) / 8;
        for (uint32_t group = 0; group < groups; ++group) {
            for (uint32_t c = 0; c < channels; ++c) {
                for (uint32_t i = 0; i < 8; ++i) {
                    const uint8_t code = state[c].encode(sampleAt(first + 1 + group * 8 + i, c));
                    out[i / 2] = static_cast<uint8_t>(i % 2 == 0 ? code : (out[i / 2] | (code << 4)));
                }
                out += 4;
            }
        }
    }
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t dataBytes = static_cast<uint32_t>(data.size());
    out.write("RIFF", 4);
    u32(4 + (8 + 20) + (8 + 4) + (8 + dataBytes));
    out.write("WAVEfmt ", 8);
    u32(20);
    u16(0x11);  // IMA ADPCM
    u16(static_cast<uint16_t>(channels));
    u32(sound.sampleRate);
    u32(static_cast<uint32_t>(static_cast<uint64_t>(sound.sampleRate) * blockAlign / samplesPerBlock));
    u16(static_cast<uint16_t>(blockAlign));
    u16(4);
    u16(2);
    u16(static_cast<uint16_t>(samplesPerBlock));
    out.write("fact", 4);
    u32(4);
    u32(static_cast<uint32_t>(sound.frames));
    out.write("data", 4);
    u32(dataBytes);
    out.write(reinterpret_cast<const char*>(data.data()), dataBytes);
    if (!out) {
        if (error) *error = "cannot write " + file.generic_string();
        return false;
    }
    return true;
}

bool buildAudioFolder(const fs::path& from, const fs::path& to, bool compress, AudioBuildReport& report, std::string* error) {
    std::error_code ec;
    if (!fs::is_directory(from, ec)) return true;
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    auto copy = [&](const fs::path& file, const fs::path& target) {
        fs::create_directories(target.parent_path(), ec);
        fs::copy_file(file, target, fs::copy_options::overwrite_existing, ec);
        if (ec) return fail("cannot copy " + file.generic_string() + ": " + ec.message());
        ++report.files;
        return true;
    };
    uint32_t sampleRate = AudioProjectSettings{}.sampleRate;
    {
        nlohmann::json j;
        if (readJsonFile(from / "audio.project.json", j)) sampleRate = AudioProjectSettings::fromJson(j).sampleRate;
    }
    // sounds that stay as they are: those of streaming events (music is compressed already, and long), of
    // events marked lossless and of events that loop
    std::set<AssetId> keep;
    if (compress) {
        for (auto it = fs::recursive_directory_iterator(from / "Events", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (!it->is_regular_file() || it->path().extension() != ".audioevent") continue;
            AudioEventDesc d;
            if (!readAudioEvent(it->path(), d)) continue;
            // seamless loops stay exact: the codec's blocks can add a few samples to a sound's end
            if (!d.stream && !d.lossless && !d.loops()) continue;
            for (AssetId sound : d.allSounds()) keep.insert(sound);
        }
        ec.clear();
    }
    auto idOf = [](const fs::path& file) -> AssetId {
        fs::path meta = file;
        meta += ".meta";
        nlohmann::json j;
        return readJsonFile(meta, j) && j.is_object() ? AssetDatabase::idFromString(j.value("guid", std::string())) : 0;
    };
    const fs::path sources = from / "Sources";
    std::vector<fs::path> all;
    for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file()) all.push_back(it->path());
    std::sort(all.begin(), all.end());
    std::set<fs::path> done;  // written already: rendered and compressed sounds and their .meta files
    // Sound graphs become sounds, so that a game loads them like any other. Those an instrument plays stay graphs.
    std::vector<fs::path> graphs;
    for (const fs::path& file : all) {
        if (lowerExtension(file) == kSoundGraphExtension) graphs.push_back(file);
        if (const AssetId id = file.extension() == ".meta" ? 0 : idOf(file)) shareSoundPath(id, file);
    }
    if (!graphs.empty()) {
        std::set<AssetId> played;
        for (const fs::path& file : all) {
            AudioEventDesc d;
            if (file.extension() != ".audioevent" || !readAudioEvent(file, d)) continue;
            for (const AudioTrack& t : d.tracks)
                if (const auto& state = t.instrument.state; state.is_object() && state.contains("graph") && state["graph"].is_string())
                    played.insert(AssetDatabase::idFromString(state["graph"].get<std::string>()));
        }
        for (const fs::path& file : graphs) {
            const AssetId id = idOf(file);
            if (played.count(id)) continue;
            const auto sound = decodeSoundFile(file, sampleRate);
            if (!sound) continue;
            fs::path target = to / file.lexically_relative(from);
            target += ".wav";
            const bool ok = compress && !keep.count(id) ? writeAdpcmWav(target, *sound, error)
                                                        : (fs::create_directories(target.parent_path(), ec), writeWavFile(target, sound->samples.data(), sound->frames, sound->channels, sound->sampleRate, 24, error));
            if (!ok) return false;
            ++report.files;
            ++report.rendered;
            done.insert(file);
            fs::path meta = file, targetMeta = target;
            meta += ".meta";
            targetMeta += ".meta";
            if (fs::exists(meta, ec)) {
                if (!copy(meta, targetMeta)) return false;
                done.insert(meta);
            }
        }
    }
    if (compress) {
        for (const fs::path& file : all) {
            const std::string ext = lowerExtension(file);
            if (ext != ".wav" && ext != ".flac") continue;
            const fs::path inSources = file.lexically_relative(sources);
            if (inSources.empty() || *inSources.begin() == "..") continue;
            const AssetId id = idOf(file);
            if (!id || keep.count(id)) continue;
            fs::path sourceAsWav = file;
            sourceAsWav.replace_extension(".wav");
            if (ext != ".wav" && fs::exists(sourceAsWav, ec)) continue;  // x.flac next to an x.wav keeps its name
            SoundFileInfo info;
            if (!readSoundFileInfo(file, info) || info.compressed) continue;
            const auto decoded = decodeSoundFile(file, sampleRate);
            if (!decoded) continue;
            fs::path target = to / file.lexically_relative(from);
            target.replace_extension(".wav");
            if (!writeAdpcmWav(target, *decoded, error)) return false;
            const uint64_t before = fs::file_size(file, ec), after = fs::file_size(target, ec);
            if (after >= before) {  // not smaller (a tiny file): the original
                fs::remove(target, ec);
                continue;
            }
            ++report.files;
            ++report.compressed;
            report.bytesBefore += before;
            report.bytesAfter += after;
            done.insert(file);
            // its .meta goes with it under the new name: the asset keeps its id
            fs::path meta = file, targetMeta = target;
            meta += ".meta";
            targetMeta += ".meta";
            if (fs::exists(meta, ec)) {
                if (!copy(meta, targetMeta)) return false;
                done.insert(meta);
            }
        }
    }
    for (const fs::path& file : all)
        if (!done.count(file) && !copy(file, to / file.lexically_relative(from))) return false;
    return true;
}

}  // namespace me::audio
