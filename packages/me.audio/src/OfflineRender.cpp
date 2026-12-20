#include "me/audio/OfflineRender.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

#include "me/audio/AudioEngine.h"

namespace me::audio {

namespace {

const int kListener = 0;  // the offline engine's only owner

}  // namespace

bool renderEvent(const AudioEventDesc& event, const RenderOptions& options, RenderResult& out, std::string* error) {
    out = RenderResult{};
    std::unique_ptr<AudioEngine> engine = AudioEngine::createOffline();
    StartOptions start;
    start.noDevice = true;
    start.loading = Loading::Sync;
    start.seed = options.seed ? options.seed : 1;
    start.audioDir = options.audioDir;
    if (!engine->start(start, error)) return false;
    if (options.mixer) engine->setMixerOverride(options.mixer);
    engine->setListener(&kListener, Listener{});
    auto desc = std::make_shared<AudioEventDesc>(event);
    desc->cooldown = 0.0f;
    if (!options.tracks.empty())
        for (size_t t = 0; t < desc->tracks.size(); ++t)
            if (std::find(options.tracks.begin(), options.tracks.end(), static_cast<int>(t)) == options.tracks.end()) desc->tracks[t].mute = true;
    PlayParams params;
    params.owner = &kListener;
    params.positioned = options.positioned;
    params.position = options.position;
    params.startTime = options.startTime;
    params.parameters = options.parameters;
    const InstanceId id = engine->play(0x0ff11e0ff11eull, desc, params);
    const uint32_t rate = engine->stats().sampleRate ? engine->stats().sampleRate : 48000;
    out.sampleRate = rate;
    if (!id) {
        engine->shutdown();
        if (error) *error = "the event plays nothing (no sound, or every track muted)";
        return false;
    }
    // where a looping event is let go: its timeline's end (clips without a length count as their sound)
    double releaseAt = options.releaseAt;
    if (releaseAt < 0.0 && desc->loops()) {
        float longest = 0.0f;
        for (AssetId sound : desc->allSounds()) longest = std::max(longest, engine->soundLength(sound));
        releaseAt = std::max(0.0f, desc->timelineLength(longest) - options.startTime);
    }
    constexpr uint32_t kBlock = 512;
    const uint64_t maxFrames = static_cast<uint64_t>(std::max(0.0f, options.maxSeconds) * static_cast<float>(rate));
    const uint64_t tailFrames = static_cast<uint64_t>(std::max(0.0f, options.tailSeconds) * static_cast<float>(rate));
    std::vector<float> block(kBlock * 2);
    bool released = false;
    uint64_t endedAt = 0;
    bool ended = false;
    out.samples.reserve(static_cast<size_t>(std::min<uint64_t>(maxFrames, static_cast<uint64_t>(rate) * 60)) * 2);
    while (out.frames < maxFrames) {
        if (!released && releaseAt >= 0.0 && static_cast<double>(out.frames) >= releaseAt * rate) {
            engine->release(id);
            released = true;
        }
        engine->update();
        engine->readFrames(block.data(), kBlock);
        out.latencyFrames = std::max(out.latencyFrames, engine->trackLatency(id));
        const uint64_t take = std::min<uint64_t>(kBlock, maxFrames - out.frames);
        out.samples.insert(out.samples.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(take * 2));
        out.frames += take;
        if (!ended && !engine->playing(id)) {
            ended = true;
            endedAt = out.frames;
        }
        if (ended && out.frames >= endedAt + tailFrames) break;
    }
    engine->shutdown();
    out.loudness = measureLoudness(out.samples.data(), out.frames, 2, rate);
    return true;
}

bool writeWavFile(const std::filesystem::path& file, const float* samples, uint64_t frames, uint32_t channels, uint32_t sampleRate, int bits,
                  std::string* error) {
    if (bits != 16 && bits != 24 && bits != 32) bits = 24;
    std::ofstream f(file, std::ios::binary);
    if (!f) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    const uint32_t bytesPerSample = static_cast<uint32_t>(bits / 8);
    const uint64_t dataBytes = frames * channels * bytesPerSample;
    if (dataBytes > 0xFFFFFFF0ull) {
        if (error) *error = "too long for a .wav file";
        return false;
    }
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4);
    u32(static_cast<uint32_t>(36 + dataBytes));
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(bits == 32 ? 3 : 1);  // IEEE float or PCM
    u16(static_cast<uint16_t>(channels));
    u32(sampleRate);
    u32(sampleRate * channels * bytesPerSample);
    u16(static_cast<uint16_t>(channels * bytesPerSample));
    u16(static_cast<uint16_t>(bits));
    f.write("data", 4);
    u32(static_cast<uint32_t>(dataBytes));
    std::vector<char> buffer;
    buffer.reserve(static_cast<size_t>(std::min<uint64_t>(dataBytes, 1u << 20)));
    for (uint64_t i = 0; i < frames * channels; ++i) {
        const float s = std::clamp(samples[i], -1.0f, 1.0f);
        if (bits == 32) {
            buffer.insert(buffer.end(), reinterpret_cast<const char*>(&samples[i]), reinterpret_cast<const char*>(&samples[i]) + 4);
        } else if (bits == 24) {
            const int32_t v = static_cast<int32_t>(std::lround(s * 8388607.0f));
            buffer.push_back(static_cast<char>(v & 0xff));
            buffer.push_back(static_cast<char>((v >> 8) & 0xff));
            buffer.push_back(static_cast<char>((v >> 16) & 0xff));
        } else {
            const int16_t v = static_cast<int16_t>(std::lround(s * 32767.0f));
            buffer.push_back(static_cast<char>(v & 0xff));
            buffer.push_back(static_cast<char>((v >> 8) & 0xff));
        }
        if (buffer.size() >= (1u << 20)) {
            f.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            buffer.clear();
        }
    }
    f.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    if (!f) {
        if (error) *error = "cannot write " + file.string();
        return false;
    }
    return true;
}

}  // namespace me::audio
