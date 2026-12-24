// Steam Audio tests (no sound card: the engine mixes into memory): a tone left, right, ahead and
// far away through the binaural (HRTF) and the panning path of the spatializer; acoustics: a wall
// between the source and the listener (occlusion, transmission), and the reverb of a closed room; baked probes
// (SteamAudioProbeTests.inl); reflections per sound (SteamAudioReflectionTests.inl); probes placed by
// hand and baked reflections (SteamAudioStaticTests.inl).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include <nlohmann/json.hpp>

#include "me/audio/AcousticTiles.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/Spatializer.h"
#include "me/core/VirtualFiles.h"
#include "me/packages/Package.h"
#include "me/testing/Check.h"

namespace me {
std::unique_ptr<Package> createSteamAudioPackage();
}

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

// 2 s of a tone, or of noise. A room answers one frequency much louder or quieter than the next, and other than that a
// moment later: echoes are measured with noise.
void writeSound(const fs::path& file, bool noise) {
    const uint32_t rate = 48000, frames = rate * 2;
    std::vector<int16_t> samples(frames);
    uint32_t random = 1;
    float low = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) {
        random = random * 1664525u + 1013904223u;
        low += 0.2f * (static_cast<float>(random >> 8) / 8388608.0f - 1.0f - low);  // (little above a few kHz)
        const float tone = std::sin(6.2831853f * 440.0f * static_cast<float>(i) / static_cast<float>(rate));
        samples[i] = static_cast<int16_t>((noise ? low : tone) * 16000.0f);
    }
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

const int g_owner = 0;

// Left / right energy of a tone at `position` (after it settled: the voice's first block is silence).
void listen(AssetId event, Vec3 position, double& left, double& right, int settle = 1) {
    AudioEngine& engine = AudioEngine::instance();
    const void* owner = &g_owner;
    engine.setListener(owner, Listener{});
    PlayParams p;
    p.owner = owner;
    p.positioned = true;
    p.position = position;
    const InstanceId id = engine.play(event, p);
    CHECK(id != 0);
    engine.update();
    std::vector<float> buffer(4800 * 2);
    for (int i = 0; i < settle; ++i) {
        engine.readFrames(buffer.data(), 4800);
        engine.update();
    }
    engine.readFrames(buffer.data(), 4800);
    left = right = 0.0;
    for (size_t i = 0; i < 4800; ++i) {
        left += buffer[i * 2] * buffer[i * 2];
        right += buffer[i * 2 + 1] * buffer[i * 2 + 1];
    }
    engine.stop(id, true);
}

}  // namespace

#include "SteamAudioProbeTests.inl"
#include "SteamAudioReflectionTests.inl"
#include "SteamAudioStaticTests.inl"

int main() {
    auto package = createSteamAudioPackage();  // registers itself as the spatializer
    const fs::path root = fs::temp_directory_path() / "me_steamaudio_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    ensureAudioProject(root / "Audio");
    writeSound(root / "Audio" / "Sources" / "tone.wav", false);
    writeSound(root / "Audio" / "Sources" / "noise.wav", true);
    AssetDatabase assets;
    CHECK(assets.open(root));
    setActiveAssets(&assets);
    const AssetInfo* toneInfo = assets.findByPath(root / "Audio" / "Sources" / "tone.wav");
    CHECK(toneInfo != nullptr);
    const AssetId tone = toneInfo ? toneInfo->id : 0;  // AssetInfo pointers do not survive refresh()
    const AssetInfo* noiseInfo = assets.findByPath(root / "Audio" / "Sources" / "noise.wav");
    CHECK(noiseInfo != nullptr);
    const AssetId noise = noiseInfo ? noiseInfo->id : 0;
    for (int hrtf = 1; tone && hrtf >= 0; --hrtf) {
        AudioEventDesc d;
        d.simpleInstrument().sounds = {{tone, 1.0f}};
        d.hrtf = hrtf != 0;
        writeAudioEvent(root / "Audio" / "Events" / "Tone.audioevent", d);
        assets.refresh();
        const AssetInfo* evInfo = assets.findByPath(root / "Audio" / "Events" / "Tone.audioevent");
        CHECK(evInfo != nullptr);
        if (!evInfo) break;
        const AssetInfo copy = *evInfo;
        const AssetInfo* ev = &copy;
        StartOptions options;
        options.noDevice = true;
        AudioEngine& engine = AudioEngine::instance();
        CHECK(engine.start(options));
        CHECK(engine.stats().spatializer == "Steam Audio");
        double l = 0, r = 0;
        listen(ev->id, {-3, 0, 0}, l, r);
        std::printf("  %s left:  L %.1f R %.1f\n", hrtf ? "hrtf" : "pan ", l, r);
        CHECK(l > 1.0 && l > r * 2.0);
        listen(ev->id, {3, 0, 0}, l, r);
        std::printf("  %s right: L %.1f R %.1f\n", hrtf ? "hrtf" : "pan ", l, r);
        CHECK(r > 1.0 && r > l * 2.0);
        double nearL = 0, nearR = 0;
        listen(ev->id, {0, 0, -3}, nearL, nearR);
        std::printf("  %s ahead: L %.1f R %.1f\n", hrtf ? "hrtf" : "pan ", nearL, nearR);
        CHECK(nearL > 1.0 && std::fabs(nearL - nearR) < 0.25 * nearL);
        listen(ev->id, {0, 0, -30}, l, r);
        CHECK(l < nearL * 0.1);  // inverse distance: 10x farther, 100x less energy
        engine.shutdown();
    }
    // ---- acoustics: the world of g_owner is the one heard
    if (tone) {
        AudioEventDesc d;
        d.simpleInstrument().sounds = {{tone, 1.0f}};
        d.simpleInstrument().loop = true;
        writeAudioEvent(root / "Audio" / "Events" / "Tone.audioevent", d);
        assets.refresh();
        const AssetInfo* evInfo = assets.findByPath(root / "Audio" / "Events" / "Tone.audioevent");
        const AssetId ev = evInfo ? evInfo->id : 0;
        StartOptions options;
        options.noDevice = true;
        AudioEngine& engine = AudioEngine::instance();
        CHECK(engine.start(options));
        engine.addWorld(&g_owner);
        double openL = 0, openR = 0, l = 0, r = 0;
        listen(ev, {0, 0, -6}, openL, openR);
        CHECK(openL > 1.0);
        // a concrete wall between: occluded, a little gets through
        AcousticBox wall;
        wall.center = {0, 0, -3};
        wall.axes[0] = {6, 0, 0};
        wall.axes[1] = {0, 6, 0};
        wall.axes[2] = {0, 0, 0.15f};
        wall.material = 2;  // Concrete
        engine.setGeometry(&g_owner, {wall});
        engine.update();
        listen(ev, {0, 0, -6}, l, r);
        std::printf("  wall: open %.1f, behind the wall %.2f (%s)\n", openL, l, engine.stats().acoustics.c_str());
        CHECK(l < openL * 0.1);
        CHECK(engine.stats().acoustics.find("1 box") == 0);
        // on the same side as the listener: heard as before
        listen(ev, {0, 0, 2}, l, r);
        double frontL = 0, frontR = 0;
        engine.setGeometry(&g_owner, {});
        engine.update();
        listen(ev, {0, 0, 2}, frontL, frontR);
        CHECK(std::fabs(l - frontL) < frontL * 0.2);
        // the same wall as triangles (the collision mesh of a model): occluded too, and only that mesh is rebuilt
        {
            AcousticMesh mesh;
            mesh.id = 77;
            mesh.revision = 1;
            mesh.material = 2;
            mesh.vertices = {{-6, -6, -3}, {6, -6, -3}, {6, 6, -3}, {-6, 6, -3}};
            mesh.indices = {0, 1, 2, 0, 2, 3};
            engine.setGeometry(&g_owner, {}, {mesh});
            engine.update();
            double ml = 0, mr = 0;
            listen(ev, {0, 0, -6}, ml, mr);
            std::printf("  mesh wall: behind it %.2f (%s)\n", ml, engine.stats().acoustics.c_str());
            CHECK(ml < openL * 0.1);
            CHECK(engine.stats().acoustics.find("0 boxes, 1 mesh (2 triangles)") == 0);
            mesh.revision = 2;  // it moved away: sound passes again
            for (Vec3& v : mesh.vertices) v.z = -40.0f;
            engine.setGeometry(&g_owner, {}, {mesh});
            engine.update();
            listen(ev, {0, 0, -6}, ml, mr);
            CHECK(std::fabs(ml - openL) < openL * 0.2);
            engine.setGeometry(&g_owner, {});
            engine.update();
        }
        // a closed concrete room around the listener: reverb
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
        slab({0, -2, 0}, {6, 0, 0}, {0, 0.1f, 0}, {0, 0, 6});  // floor
        slab({0, 3, 0}, {6, 0, 0}, {0, 0.1f, 0}, {0, 0, 6});   // ceiling
        slab({-6, 0.5f, 0}, {0.1f, 0, 0}, {0, 2.6f, 0}, {0, 0, 6});
        slab({6, 0.5f, 0}, {0.1f, 0, 0}, {0, 2.6f, 0}, {0, 0, 6});
        slab({0, 0.5f, -6}, {6, 0, 0}, {0, 2.6f, 0}, {0, 0, 0.1f});
        slab({0, 0.5f, 6}, {6, 0, 0}, {0, 2.6f, 0}, {0, 0, 0.1f});
        engine.setGeometry(&g_owner, room);
        bool reverb = false;
        for (int i = 0; i < 100 && !reverb; ++i) {  // the reflection thread needs a moment
            engine.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            reverb = engine.stats().acoustics.find(", reverb ") != std::string::npos;
        }
        std::printf("  room: %s\n", engine.stats().acoustics.c_str());
        CHECK(reverb);
        // a short sound (0.3 s): in the room its reverb rings on after it
        AudioEventDesc shortDesc;
        shortDesc.simpleInstrument().sounds = {{tone, 1.0f}};
        shortDesc.simpleInstrument().length = 0.3f;
        auto shortEvent = std::make_shared<AudioEventDesc>(shortDesc);
        auto blocks = [&](std::vector<double>& energy, bool& playingAt05) {
            PlayParams p;
            p.owner = &g_owner;
            p.positioned = true;
            p.position = {0, 0, -3};
            const InstanceId id = engine.play(0x5150, shortEvent, p);
            CHECK(id != 0);
            std::vector<float> buffer(2400 * 2);
            energy.clear();
            for (int b = 0; b < 16; ++b) {  // 0.8 s in blocks of 50 ms
                engine.update();
                engine.readFrames(buffer.data(), 2400);
                double e = 0.0;
                for (float s : buffer) e += s * s;
                energy.push_back(e);
                if (b == 10) playingAt05 = engine.playing(id);
            }
            engine.stop(id, true);
        };
        std::vector<double> inRoom, dry;
        bool roomPlaying = false, dryPlaying = true;
        blocks(inRoom, roomPlaying);
        engine.setGeometry(&g_owner, {});
        // the room is gone at the first update that finds the reflection thread idle: a slow machine needs some
        bool openAir = false;
        for (int i = 0; i < 100 && !openAir; ++i) {
            engine.update();
            openAir = engine.stats().acoustics.find("no acoustic geometry") == 0;
            if (!openAir) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        CHECK(openAir);
        blocks(dry, dryPlaying);
        std::printf("  tail at 0.5 s: dry %.6f, in the room %.6f (sound at 0.1 s: %.1f)\n", dry[10], inRoom[10], dry[2]);
        CHECK(dry[2] > 1.0 && inRoom[2] > 1.0);
        CHECK(dry[10] < 1e-6 && !dryPlaying);   // dry: over when the sound is
        // the room rings on after the sound, and its voice, are gone: the reverb is one for all voices
        CHECK(inRoom[10] > dry[2] * 1e-4 && !roomPlaying);
        engine.removeWorld(&g_owner);
        engine.shutdown();
    }

    if (tone) testProbes(assets, root, tone);
    if (noise) testReflections(root, noise);
    if (tone) {
        const AssetInfo* dry = assets.findByPath(root / "Audio" / "Events" / "Dry.audioevent");  // (written by testProbes)
        CHECK(dry != nullptr);
        if (dry) testProbesByHand(tone, dry->id);
    }
    if (noise) testBakedReflections(root, noise);

    package.reset();
    CHECK(spatializer() == nullptr);
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
