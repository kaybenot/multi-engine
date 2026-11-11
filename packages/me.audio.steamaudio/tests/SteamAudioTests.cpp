// Steam Audio tests (no sound card: the engine mixes into memory): a tone left, right, ahead and
// far away through the binaural (HRTF) and the panning path of the spatializer.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/Spatializer.h"
#include "me/packages/Package.h"

namespace me {
std::unique_ptr<Package> createSteamAudioPackage();
}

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

void writeTone(const fs::path& file) {
    const uint32_t rate = 48000, frames = rate * 2;
    std::vector<int16_t> samples(frames);
    for (uint32_t i = 0; i < frames; ++i)
        samples[i] = static_cast<int16_t>(std::sin(6.2831853f * 440.0f * static_cast<float>(i) / static_cast<float>(rate)) * 16000.0f);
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

// Left / right energy of a tone at `position` (after it settled: the voice's first block is silence).
void listen(AssetId event, Vec3 position, double& left, double& right) {
    AudioEngine& engine = AudioEngine::instance();
    static const int owner = 0;
    engine.setListener(&owner, Listener{});
    PlayParams p;
    p.owner = &owner;
    p.positioned = true;
    p.position = position;
    const InstanceId id = engine.play(event, p);
    CHECK(id != 0);
    engine.update();
    std::vector<float> buffer(4800 * 2);
    engine.readFrames(buffer.data(), 4800);
    engine.readFrames(buffer.data(), 4800);
    left = right = 0.0;
    for (size_t i = 0; i < 4800; ++i) {
        left += buffer[i * 2] * buffer[i * 2];
        right += buffer[i * 2 + 1] * buffer[i * 2 + 1];
    }
    engine.stop(id, true);
}

}  // namespace

int main() {
    auto package = createSteamAudioPackage();  // registers itself as the spatializer
    const fs::path root = fs::temp_directory_path() / "me_steamaudio_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    ensureAudioProject(root / "Audio");
    writeTone(root / "Audio" / "Sources" / "tone.wav");
    AssetDatabase assets;
    CHECK(assets.open(root));
    setActiveAssets(&assets);
    const AssetInfo* toneInfo = assets.findByPath(root / "Audio" / "Sources" / "tone.wav");
    CHECK(toneInfo != nullptr);
    const AssetId tone = toneInfo ? toneInfo->id : 0;  // AssetInfo pointers do not survive refresh()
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
    package.reset();
    CHECK(spatializer() == nullptr);
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
