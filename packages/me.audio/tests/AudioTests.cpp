// Audio tests (no sound card: the engine mixes into memory): event files, distance attenuation,
// the built-in panner, and the engine playing, panning, limiting and stopping real .wav files of a
// temporary project.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Spatializer.h"

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            ++g_failures;                                                    \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

// A mono 16-bit .wav: a sine of `hz` for `seconds`.
void writeTone(const fs::path& file, float hz, float seconds, uint32_t rate = 48000) {
    const uint32_t frames = static_cast<uint32_t>(seconds * static_cast<float>(rate));
    std::vector<int16_t> samples(frames);
    for (uint32_t i = 0; i < frames; ++i)
        samples[i] = static_cast<int16_t>(std::sin(6.2831853f * hz * static_cast<float>(i) / static_cast<float>(rate)) * 16000.0f);
    std::ofstream out(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t dataBytes = frames * 2;
    out.write("RIFF", 4);
    u32(36 + dataBytes);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);  // PCM
    u16(1);  // mono
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    out.write("data", 4);
    u32(dataBytes);
    out.write(reinterpret_cast<const char*>(samples.data()), dataBytes);
}

// Energy of the left and right channels over `frames` mixed frames.
void mix(uint32_t frames, double& left, double& right) {
    std::vector<float> buffer(frames * 2);
    AudioEngine::instance().readFrames(buffer.data(), frames);
    left = right = 0.0;
    for (uint32_t i = 0; i < frames; ++i) {
        left += buffer[i * 2] * buffer[i * 2];
        right += buffer[i * 2 + 1] * buffer[i * 2 + 1];
    }
}

void testDistance() {
    CHECK(near(distanceGain(Rolloff::Inverse, 0.5f, 1.0f, 40.0f), 1.0f));
    CHECK(near(distanceGain(Rolloff::Inverse, 2.0f, 1.0f, 40.0f), 0.5f));
    CHECK(near(distanceGain(Rolloff::Inverse, 400.0f, 1.0f, 40.0f), 1.0f / 40.0f));  // held beyond max
    CHECK(near(distanceGain(Rolloff::Linear, 1.0f, 1.0f, 11.0f), 1.0f));
    CHECK(near(distanceGain(Rolloff::Linear, 6.0f, 1.0f, 11.0f), 0.5f));
    CHECK(near(distanceGain(Rolloff::Linear, 20.0f, 1.0f, 11.0f), 0.0f));
    CHECK(near(distanceGain(Rolloff::None, 1000.0f, 1.0f, 11.0f), 1.0f));
    CHECK(near(dbToGain(-6.0206f), 0.5f, 1e-3f));
    CHECK(near(semitonesToPitch(12.0f), 2.0f));
}

void testEventJson() {
    AudioEventDesc d;
    d.sounds = {{0x1234, 1.0f}, {0xabcd, 3.0f}};
    d.playlist = Playlist::Shuffle;
    d.volumeDb = -3.0f;
    d.pitchRandomSemitones = 2.0f;
    d.loop = true;
    d.bus = "SFX";
    d.rolloff = Rolloff::Linear;
    d.maxInstances = 4;
    d.stealing = Stealing::None;
    const AudioEventDesc r = AudioEventDesc::fromJson(d.toJson());
    CHECK(r.sounds.size() == 2 && r.sounds[1].source == 0xabcd && near(r.sounds[1].weight, 3.0f));
    CHECK(r.playlist == Playlist::Shuffle && near(r.volumeDb, -3.0f) && near(r.pitchRandomSemitones, 2.0f));
    CHECK(r.loop && r.bus == "SFX" && r.rolloff == Rolloff::Linear && r.maxInstances == 4 && r.stealing == Stealing::None);
    // hand-written files: missing keys keep defaults, nonsense is clamped
    const AudioEventDesc h = AudioEventDesc::fromJson(nlohmann::json{{"sounds", {"00000000000000ff"}}, {"minDistance", 5}, {"maxDistance", 2}});
    CHECK(h.sounds.size() == 1 && h.sounds[0].source == 0xff);
    CHECK(near(h.minDistance, 5.0f) && near(h.maxDistance, 5.0f) && h.spatial && !h.loop);
    const MixerDesc m = MixerDesc::fromJson(nlohmann::json{{"buses", {{{"name", "Music"}, {"volumeDb", -6}}, {{"name", "Master"}}, {{"name", "Music"}}}}});
    CHECK(m.buses.size() == 1 && m.buses[0].name == "Music" && near(m.buses[0].volumeDb, -6.0f));
}

void testPanner() {
    SpatialParams p;
    p.listener = {0, 0, 0};
    p.source = {5, 0, 0};  // listener looks along -Z: +X is to the right
    CHECK(near(directionInListenerSpace(p).x, 1.0f));
    p.source = {0, 0, -3};
    CHECK(near(directionInListenerSpace(p).z, -1.0f));
    p.listenerForward = {1, 0, 0};  // turned right: the source ahead (-Z) is now on the left
    CHECK(near(directionInListenerSpace(p).x, -1.0f));

    auto voice = createPannerVoice(1);
    std::vector<float> in(64, 1.0f), out(128);
    p.listenerForward = {0, 0, -1};
    p.source = {-4, 0, 0};  // left
    p.distanceGain = 0.5f;
    voice->process(p, in.data(), out.data(), 64);
    CHECK(near(out[126], 0.5f) && near(out[127], 0.0f));  // left at the distance gain, right silent
    p.spatialBlend = 0.0f;  // 2D: as recorded
    voice->process(p, in.data(), out.data(), 64);
    CHECK(near(out[126], 1.0f) && near(out[127], 1.0f));
}

void testEngine() {
    const fs::path root = fs::temp_directory_path() / "me_audio_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(ensureAudioProject(root / "Audio"));
    CHECK(!ensureAudioProject(root / "Audio"));  // nothing more to create
    writeTone(root / "Audio" / "Sources" / "tone.wav", 440.0f, 2.0f);
    AssetDatabase assets;
    CHECK(assets.open(root));
    setActiveAssets(&assets);
    const AssetInfo* tone = assets.findByPath(root / "Audio" / "Sources" / "tone.wav");
    CHECK(tone && tone->type == AssetType::Audio);
    if (!tone) return;

    AudioEventDesc d;
    d.sounds = {{tone->id, 1.0f}};
    d.bus = "SFX";
    d.maxInstances = 1;
    d.stealing = Stealing::None;
    d.fadeOut = 0.02f;
    CHECK(writeAudioEvent(root / "Audio" / "Events" / "Tone.audioevent", d));
    assets.refresh();
    const AssetInfo* ev = assets.findByPath(root / "Audio" / "Events" / "Tone.audioevent");
    CHECK(ev && ev->type == AssetType::AudioEvent);
    if (!ev) return;

    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    const int owner = 0;
    engine.setListener(&owner, Listener{});
    double l = 0, r = 0;

    // 2D: both ears equally
    PlayParams flat;
    flat.owner = &owner;
    const InstanceId a = engine.play(ev->id, flat);
    CHECK(a != 0);
    CHECK(engine.play(ev->id, flat) == 0);  // maxInstances 1, no stealing
    mix(4800, l, r);
    CHECK(l > 1.0 && std::fabs(l - r) < l * 0.01);
    engine.stop(a);
    mix(4800, l, r);  // the fade-out runs
    engine.update();
    CHECK(!engine.playing(a));
    mix(1024, l, r);
    CHECK(l < 1e-6 && r < 1e-6);

    // 3D, on the left: the built-in panner
    PlayParams left = flat;
    left.positioned = true;
    left.position = {-3, 0, 0};
    const InstanceId b = engine.play(ev->id, left);
    CHECK(b != 0);
    engine.update();
    mix(4800, l, r);
    CHECK(l > 1.0 && r < l * 0.05);
    CHECK(engine.stats().voices3d == 1);

    // the bus: muted
    engine.setBusVolume("SFX", 0.0f);
    mix(4800, l, r);  // volume changes may take a block to apply
    mix(1024, l, r);
    CHECK(l < 1e-6);
    engine.setBusVolume("SFX", 1.0f);
    CHECK(near(engine.busVolume("SFX"), 1.0f));

    // the focus: other owners' sounds are muted
    const int other = 0;
    engine.setFocus(&other);
    mix(4800, l, r);
    mix(1024, l, r);
    CHECK(l < 1e-6);
    engine.setFocus(nullptr);

    engine.stopOwner(&owner, true);
    CHECK(!engine.playing(b));
    CHECK(engine.play(0x1234, flat) == 0);  // not an event
    engine.shutdown();
    CHECK(!engine.running());
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    testDistance();
    testEventJson();
    testPanner();
    testEngine();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
