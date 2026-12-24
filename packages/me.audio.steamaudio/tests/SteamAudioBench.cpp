// How long the audio thread takes to mix a block with many 3D sounds in a room (Steam Audio: HRTF, occlusion,
// reverb). Run it in Release:
//
//   steamaudio_bench [voices = 64] [maxSpatialVoices = the project's default] [sounds with reflections of their own = 0] [baked]
//
// It makes a temporary project (one mono sound, one looping 3D event), a closed concrete room around the
// listener, plays the event `voices` times around the listener and mixes 600 blocks of the engine's block size
// without a device, timing each. "baked": the reflections of the sounds come from baked probes instead of rays. The
// numbers are in docs/design/audio-engine.md, audio-stage4.md and audio-stage5.md.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Spatializer.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"

namespace me {
std::unique_ptr<Package> createSteamAudioPackage();
}

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

void writeTone(const fs::path& file) {
    const uint32_t rate = 48000, frames = rate * 2;
    std::vector<int16_t> samples(frames);
    for (uint32_t i = 0; i < frames; ++i) samples[i] = static_cast<int16_t>(std::sin(6.2831853f * 440.0f * static_cast<float>(i) / rate) * 4000.0f);
    std::ofstream out(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4);
    u32(36 + frames * 2);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    out.write("data", 4);
    u32(frames * 2);
    out.write(reinterpret_cast<const char*>(samples.data()), frames * 2);
}

}  // namespace

int main(int argc, char** argv) {
    const int voices = argc > 1 ? std::max(1, std::atoi(argv[1])) : 64;
    const int maxSpatial = argc > 2 ? std::atoi(argv[2]) : -1;
    const int own = argc > 3 ? std::max(0, std::atoi(argv[3])) : 0;
    const bool baked = argc > 4 && std::string_view(argv[4]) == "baked";
    setLogLevel(LogLevel::Warn);
    const fs::path root = fs::temp_directory_path() / "me_steamaudio_bench";
    std::error_code ec;
    fs::remove_all(root, ec);
    ensureAudioProject(root / "Audio");
    writeTone(root / "Audio" / "Sources" / "tone.wav");
    nlohmann::json project = AudioProjectSettings{}.toJson();
    project["maxVoices"] = 512;
    if (own > 0) project["spatializer"] = {{"reflectionsMaxSounds", own}};
    if (maxSpatial >= 0) project["maxSpatialVoices"] = maxSpatial;
    writeJsonFile(root / "Audio" / "audio.project.json", project);
    AssetDatabase assets;
    if (!assets.open(root)) return 1;
    setActiveAssets(&assets);
    const AssetInfo* tone = assets.findByPath(root / "Audio" / "Sources" / "tone.wav");
    if (!tone) return 1;
    AudioEventDesc d;
    d.simpleInstrument().sounds = {{tone->id, 1.0f}};
    d.simpleInstrument().loop = true;
    d.rolloff = Rolloff::None;
    d.reflections = own > 0 ? 1.0f : 0.0f;
    writeAudioEvent(root / "Audio" / "Events" / "Tone.audioevent", d);
    assets.refresh();
    const AssetInfo* ev = assets.findByPath(root / "Audio" / "Events" / "Tone.audioevent");
    if (!ev) return 1;
    const AssetId event = ev->id;

    std::unique_ptr<Package> package = createSteamAudioPackage();
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    if (!engine.start(options)) return 1;
    const int world = 0;
    engine.addWorld(&world);
    engine.setListener(&world, Listener{});
    // a closed concrete room, 12 x 5 x 12 m
    std::vector<AcousticBox> room;
    auto slab = [&](Vec3 c, Vec3 x, Vec3 y, Vec3 z) {
        AcousticBox b;
        b.center = c;
        b.axes[0] = x;
        b.axes[1] = y;
        b.axes[2] = z;
        b.material = 2;
        room.push_back(b);
    };
    slab({0, -2, 0}, {6, 0, 0}, {0, 0.1f, 0}, {0, 0, 6});
    slab({0, 3, 0}, {6, 0, 0}, {0, 0.1f, 0}, {0, 0, 6});
    slab({-6, 0.5f, 0}, {0.1f, 0, 0}, {0, 2.6f, 0}, {0, 0, 6});
    slab({6, 0.5f, 0}, {0.1f, 0, 0}, {0, 2.6f, 0}, {0, 0, 6});
    slab({0, 0.5f, -6}, {6, 0, 0}, {0, 2.6f, 0}, {0, 0, 0.1f});
    slab({0, 0.5f, 6}, {6, 0, 0}, {0, 2.6f, 0}, {0, 0, 0.1f});
    engine.setGeometry(&world, room);
    for (int i = 0; i < 200; ++i) {  // the reflection thread needs a moment
        engine.update();
        if (engine.stats().acoustics.find(", reverb ") != std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const auto placeOf = [&](int i) {
        const float angle = 6.2831853f * static_cast<float>(i) / static_cast<float>(voices);
        const float radius = 2.0f + 3.0f * static_cast<float>(i % 7) / 6.0f;
        return Vec3{std::cos(angle) * radius, 0.0f, std::sin(angle) * radius};
    };
    if (baked) {  // the sounds' own reflections from probes 2 m apart instead of rays
        AcousticBakeInput input;
        input.boxes = room;
        input.volume.center = {0, 0.5f, 0};
        input.volume.axes[0] = {6, 0, 0};
        input.volume.axes[1] = {0, 2.7f, 0};
        input.volume.axes[2] = {0, 0, 6};
        input.volume.height = 2.0f;
        input.settings.reverb = input.settings.pathing = false;
        for (int i = 0; i < voices; ++i) input.sounds.push_back({placeOf(i), 30.0f});
        AcousticBakeResult result;
        std::string error;
        const auto began = std::chrono::steady_clock::now();
        if (!engine.bakeAcoustics(input, result, {}, &error)) return std::printf("the bake failed: %s\n", error.c_str()), 1;
        std::printf("bake: %s, %.1f s\n", result.summary.c_str(), std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        engine.setProbes(&world, {std::make_shared<const std::vector<uint8_t>>(std::move(result.data))});
        for (int i = 0; i < 200 && engine.stats().acoustics.find(" probes") == std::string::npos; ++i) {
            engine.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    for (int i = 0; i < voices; ++i) {
        PlayParams p;
        p.owner = &world;
        p.positioned = true;
        p.position = placeOf(i);
        engine.play(event, p);
    }
    const AudioStats st = engine.stats();
    const uint32_t block = st.frameSize ? st.frameSize : 512;
    std::vector<float> buffer(static_cast<size_t>(block) * 2);
    using clock = std::chrono::steady_clock;
    for (int i = 0; i < 100; ++i) {  // warm up: voices start, the reverb fills
        engine.update();
        engine.readFrames(buffer.data(), block);
    }
    std::vector<double> mixMs, updateMs;
    for (int i = 0; i < 600; ++i) {
        auto t0 = clock::now();
        engine.update();
        auto t1 = clock::now();
        engine.readFrames(buffer.data(), block);
        auto t2 = clock::now();
        updateMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        mixMs.push_back(std::chrono::duration<double, std::milli>(t2 - t1).count());
    }
    auto average = [](const std::vector<double>& v) {
        double sum = 0.0;
        for (double x : v) sum += x;
        return sum / static_cast<double>(v.size());
    };
    auto percentile = [](std::vector<double> v, double p) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
    };
    const AudioStats after = engine.stats();
    const double blockMs = 1000.0 * block / (after.sampleRate ? after.sampleRate : 48000);
    std::printf("%d 3D sounds in a room (%s; %s)\n", after.voices3d, after.spatializer.c_str(), after.acoustics.c_str());
    std::printf("  mixing a block of %u samples (%.2f ms of sound): average %.3f ms, 99%% %.3f ms, worst %.3f ms = %.1f%% of real time\n", block,
                blockMs, average(mixMs), percentile(mixMs, 0.99), percentile(mixMs, 1.0), 100.0 * average(mixMs) / blockMs);
    std::printf("  update() per frame (positions, occlusion): average %.3f ms, worst %.3f ms\n", average(updateMs), percentile(updateMs, 1.0));
#ifndef _WIN32  // (std::clock is wall time there)
    // everything together (mixing, occlusion, tracing the reverb and the reflections) as a game runs it, 60 frames a second
    const auto began = clock::now();
    const std::clock_t cpu = std::clock();
    size_t mixed = 0;
    for (int frame = 1; frame <= 180; ++frame) {
        std::this_thread::sleep_until(began + std::chrono::microseconds(frame * 16667));
        engine.update();
        for (; mixed < static_cast<size_t>(frame) * 800; mixed += block) engine.readFrames(buffer.data(), block);
    }
    const double wall = std::chrono::duration<double>(clock::now() - began).count();
    std::printf("  in real time: %.0f%% of a core for all of it\n", 100.0 * static_cast<double>(std::clock() - cpu) / CLOCKS_PER_SEC / wall);
#endif
    engine.removeWorld(&world);
    engine.shutdown();
    package.reset();
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
    return 0;
}
