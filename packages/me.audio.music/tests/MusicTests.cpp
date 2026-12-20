// Tests of package me.audio.music: instrument tracks of me.audio played by its instruments. A note starts on its
// exact sample, the synthesizer is in tune (A4 = 440 Hz), stealing voices does not click, polyphony stays within
// the limit, a pattern shared by two clips changes both, the sampler plays its zones at the right pitch, round
// robin and drum-kit choke groups.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/music/Instruments.h"
#include "../editor/InstrumentImport.h"
#include "me/core/Log.h"

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x)                                                                    \
    do {                                                                            \
        ++g_checks;                                                                 \
        if (!(x)) {                                                                 \
            ++g_failed;                                                             \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x);            \
        }                                                                           \
    } while (0)

int g_owner = 0;
constexpr float kRate = 48000.0f;

bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

bool startEngine() {
    StartOptions o;
    o.noDevice = true;
    o.loading = Loading::Sync;
    o.seed = 7;
    return AudioEngine::instance().start(o);
}

// An event with one instrument track: `plugin` with `params`, one clip of `pattern` from 0 for `seconds`.
std::shared_ptr<AudioEventDesc> noteEvent(const char* plugin, std::vector<std::pair<std::string, float>> params, AudioPattern pattern, float seconds,
                                          float tempo = 120.0f) {
    auto d = std::make_shared<AudioEventDesc>();
    d->tempo = tempo;
    d->spatial = false;
    d->fadeOut = 0.0f;
    AudioTrack t;
    t.instrument.id = "inst";
    t.instrument.plugin = plugin;
    t.instrument.params = std::move(params);
    AudioClip c;
    c.start = 0.0f;
    c.length = seconds;
    c.pattern = "p1";
    t.clips.push_back(c);
    d->tracks.push_back(t);
    pattern.id = "p1";
    d->patterns.push_back(pattern);
    d->assignIds();
    return d;
}

std::vector<float> render(std::shared_ptr<AudioEventDesc> d, float seconds, InstanceId* idOut = nullptr) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;
    const InstanceId id = engine.play(0x9001, d, p);
    if (idOut) *idOut = id;
    std::vector<float> out, block(512 * 2);
    for (uint32_t done = 0; done < static_cast<uint32_t>(seconds * kRate); done += 512) {
        engine.update();
        engine.readFrames(block.data(), 512);
        out.insert(out.end(), block.begin(), block.end());
    }
    engine.stopOwner(&g_owner, true);
    return out;
}

size_t firstSound(const std::vector<float>& s, size_t from = 0, float threshold = 1e-4f) {
    for (size_t i = from; i * 2 < s.size(); ++i)
        if (std::fabs(s[i * 2]) > threshold) return i;
    return SIZE_MAX;
}

// The frequency of a stretch of the left channel, from its zero crossings (rising), interpolated.
double frequencyOf(const std::vector<float>& s, size_t from, size_t to) {
    double first = -1.0, last = -1.0;
    int crossings = 0;
    for (size_t i = from; i + 1 < to && (i + 1) * 2 < s.size(); ++i) {
        const float a = s[i * 2], b = s[(i + 1) * 2];
        if (a < 0.0f && b >= 0.0f) {
            const double at = static_cast<double>(i) + a / (a - b);
            if (first < 0.0) first = at;
            else ++crossings;
            last = at;
        }
    }
    return crossings > 0 ? kRate * crossings / (last - first) : 0.0;
}

void writeSine(const fs::path& file, float hz, float seconds) {
    const uint32_t frames = static_cast<uint32_t>(seconds * kRate);
    std::vector<int16_t> pcm(frames);
    for (uint32_t i = 0; i < frames; ++i) pcm[i] = static_cast<int16_t>(std::lround(std::sin(6.283185307 * hz * i / kRate) * 16000.0));
    std::ofstream f(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4);
    u32(36 + frames * 2);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(48000);
    u32(96000);
    u16(2);
    u16(16);
    f.write("data", 4);
    u32(frames * 2);
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size() * 2));
}

void testSynth() {
    const std::vector<std::pair<std::string, float>> sine = {{"osc1", 3.0f}, {"mix", 0.0f}, {"cutoff", 20000.0f}, {"filterEnv", 0.0f}, {"resonance", 0.0f}, {"velocity", 0.0f},
                                                             {"ampAttack", 0.001f}, {"ampSustain", 1.0f}, {"ampDecay", 0.001f}, {"gain", -6.0f}};
    // ---- a note on beat 1 at 120 bpm starts at 0.5 s, on its sample; A4 is 440 Hz
    {
        AudioPattern p;
        p.length = 4.0f;
        p.notes = {{69, 1.0f, 2.0f, 100}};
        const std::vector<float> out = render(noteEvent("me.synth", sine, p, 2.0f), 2.0f);
        const size_t onset = firstSound(out);
        CHECK(onset >= 24000 && onset <= 24002);
        const double hz = frequencyOf(out, 30000, 60000);
        CHECK(near(hz, 440.0, 0.5));
        std::printf("  synth: the note sounds from frame %zu (24000 expected), %.2f Hz (440 expected)\n", onset, hz);
    }
    // ---- polyphony within the limit, and stealing without a click: 8 notes at once on 4 voices
    {
        AudioPattern p;
        p.length = 4.0f;
        for (int k = 0; k < 8; ++k) p.notes.push_back({60 + k, static_cast<float>(k) * 0.25f, 3.0f, 100});
        auto params = sine;
        params.push_back({"voices", 4.0f});
        auto d = noteEvent("me.synth", params, p, 2.0f);
        InstanceId id = 0;
        AudioEngine& engine = AudioEngine::instance();
        PlayParams pp;
        pp.owner = &g_owner;
        id = engine.play(0x9002, d, pp);
        std::vector<float> out, block(512 * 2);
        float most = 0.0f;
        for (int b = 0; b < 180; ++b) {
            engine.update();
            engine.readFrames(block.data(), 512);
            out.insert(out.end(), block.begin(), block.end());
            most = std::max(most, engine.readout(id, 0, "inst", 0));
        }
        engine.stopOwner(&g_owner, true);
        CHECK(most >= 3.5f && most <= 4.0f);
        // a click: a jump between samples far larger than the sines' own steps (8 sines of at most 600 Hz)
        float jump = 0.0f;
        for (size_t i = 2; i + 2 < out.size(); i += 2) jump = std::max(jump, std::fabs((out[i + 2] - out[i]) - (out[i] - out[i - 2])));
        CHECK(jump < 0.02f);
        std::printf("  synth: 8 notes on 4 voices: at most %.0f playing, largest change of slope %.4f (no click)\n", most, jump);
    }
    // ---- a pattern shared by two clips: editing it changes both
    {
        AudioPattern p;
        p.length = 2.0f;
        p.notes = {{69, 0.0f, 0.5f, 100}};
        auto d = noteEvent("me.synth", sine, p, 1.0f);
        AudioClip second = d->tracks[0].clips[0];
        second.id.clear();
        second.start = 1.0f;
        d->tracks[0].clips.push_back(second);
        d->assignIds();
        d->patterns[0].notes[0].key = 81;  // an octave up: both clips play it
        const std::vector<float> out = render(d, 2.0f);
        const double a = frequencyOf(out, 2000, 10000), b = frequencyOf(out, 50000, 58000);
        CHECK(near(a, 880.0, 1.0) && near(b, 880.0, 1.0));
        std::printf("  synth: a shared pattern edited once: %.1f Hz and %.1f Hz in its two clips\n", a, b);
    }
    // ---- an instrument track's volume, mute and layer apply to its instrument (as to a clip's sound)
    {
        AudioPattern p;
        p.length = 4.0f;
        p.notes = {{69, 0.0f, 4.0f, 100}};
        auto rms = [](const std::vector<float>& s) {
            double e = 0.0;
            for (size_t i = 20000; i < 40000; ++i) e += static_cast<double>(s[i]) * s[i];
            return std::sqrt(e / 20000.0);
        };
        const double full = rms(render(noteEvent("me.synth", sine, p, 1.0f), 1.0f));
        auto quieter = noteEvent("me.synth", sine, p, 1.0f);
        quieter->tracks[0].volumeDb = -6.0206f;
        const double half = rms(render(quieter, 1.0f));
        auto muted = noteEvent("me.synth", sine, p, 1.0f);
        muted->tracks[0].mute = true;
        const double none = rms(render(muted, 1.0f));
        auto layered = noteEvent("me.synth", sine, p, 1.0f);
        AudioParameterDesc intensity;
        intensity.name = "Intensity";
        layered->parameters = {intensity};
        layered->tracks[0].layer.parameter = "Intensity";
        layered->tracks[0].layer.min = 0.5f;
        const double off = rms(render(layered, 1.0f));
        CHECK(full > 0.1 && near(half, full * 0.5, full * 0.01) && none < 1e-6 && off < 1e-6);
        std::printf("  synth: track at 0 dB %.3f rms, at -6 dB %.3f, muted %.1e, a layer that is off %.1e\n", full, half, none, off);
    }
}

void testSampler(const fs::path& root, AssetDatabase& assets) {
    writeSine(root / "Audio" / "Sources" / "a440.wav", 440.0f, 1.0f);
    writeSine(root / "Audio" / "Sources" / "c.wav", 261.6256f, 1.0f);
    assets.refresh();
    const AssetInfo* a = assets.findByPath(root / "Audio" / "Sources" / "a440.wav");
    const AssetInfo* c = assets.findByPath(root / "Audio" / "Sources" / "c.wav");
    CHECK(a && c);
    if (!a || !c) return;
    // ---- one sound across the keyboard: its root A4, the note E5 plays a fifth up (659.26 Hz)
    {
        SamplerState s;
        SamplerZone z;
        z.sound = a->id;
        z.rootKey = 69;
        s.zones = {z};
        AudioPattern p;
        p.length = 4.0f;
        p.notes = {{76, 0.0f, 2.0f, 127}};
        auto d = noteEvent("me.sampler", {{"velocity", 0.0f}}, p, 1.0f);
        d->tracks[0].instrument.state = s.toJson();
        const std::vector<float> out = render(d, 0.8f);
        const double hz = frequencyOf(out, 4800, 28800);
        CHECK(near(hz, 659.255, 1.0));
        std::printf("  sampler: root A4, note E5: %.2f Hz (659.26 expected)\n", hz);
    }
    // ---- a drum kit: each key its sound at its own pitch; one choke group: the second note stops the first
    {
        SamplerState s;
        s.drumKit = true;
        SamplerZone hat;
        hat.sound = a->id, hat.keyLow = hat.keyHigh = 42, hat.choke = 1;
        SamplerZone open = hat;
        open.sound = c->id, open.keyLow = open.keyHigh = 46;
        s.zones = {open, hat};
        AudioPattern p;
        p.length = 4.0f;
        p.notes = {{46, 0.0f, 0.1f, 127}, {42, 1.0f, 0.1f, 127}};  // open hat at 0, closed at 0.5 s chokes it
        auto d = noteEvent("me.sampler", {{"velocity", 0.0f}}, p, 1.0f);
        d->tracks[0].instrument.state = s.toJson();
        const std::vector<float> out = render(d, 0.9f);
        const double first = frequencyOf(out, 2400, 19200), second = frequencyOf(out, 26400, 40000);
        CHECK(near(first, 261.63, 1.0) && near(second, 440.0, 1.0));  // pure: the choked sound is gone
        std::printf("  sampler: drum kit: %.1f Hz, then %.1f Hz alone (choke group)\n", first, second);
        // round trip of the state
        const SamplerState back = SamplerState::fromJson(s.toJson());
        CHECK(back.drumKit && back.zones.size() == 2 && back.zones[1].choke == 1 && back.zones[0].sound == c->id);
    }
}

// SFZ: a global and a group passing opcodes down, note names, a loop, round robin; the samples copied.
void testSfz(const fs::path& root) {
    const fs::path dir = root / "sfz";
    fs::create_directories(dir / "samples");
    writeSine(dir / "samples" / "low.wav", 220.0f, 0.5f);
    writeSine(dir / "samples" / "high.wav", 880.0f, 0.5f);
    std::ofstream(dir / "piano.sfz") << "// a test instrument\n"
                                        "<control> default_path=samples/\n"
                                        "<global> volume=-3\n"
                                        "<group> lovel=1 hivel=127 seq_length=2\n"
                                        "<region> sample=low.wav lokey=c3 hikey=b3 pitch_keycenter=a3 loop_mode=loop_continuous loop_start=4800 loop_end=9599\n"
                                        "<region> sample=high.wav key=81 tune=-10\n";
    std::vector<ImportedZone> zones;
    std::string error;
    CHECK(importSfz(dir / "piano.sfz", root / "Audio" / "Sources" / "piano", zones, &error));
    CHECK(zones.size() == 2);
    if (zones.size() == 2) {
        const SamplerZone& a = zones[0].zone;
        CHECK(a.keyLow == 48 && a.keyHigh == 59 && a.rootKey == 57 && near(a.gainDb, -3.0, 1e-4) && a.loop && near(a.loopStart, 0.1, 1e-6) && near(a.loopEnd, 0.2, 1e-6));
        CHECK(a.roundRobin > 0);
        const SamplerZone& b = zones[1].zone;
        CHECK(b.keyLow == 81 && b.keyHigh == 81 && b.rootKey == 81 && near(b.tune, -10.0, 1e-4) && !b.loop);
        CHECK(fs::exists(zones[0].file) && zones[0].file.parent_path() == root / "Audio" / "Sources" / "piano");
    }
    CHECK(parseKey("c4") == 60 && parseKey("C#4") == 61 && parseKey("eb2") == 39 && parseKey("60") == 60 && parseKey("x") == -1);
    std::printf("  sfz: %zu zones imported (note names, a loop, round robin, the samples copied)\n", zones.size());
}

}  // namespace

int main() {
    setLogLevel(LogLevel::Warn);
    registerPlugin({&synthInfo(), &makeSynth});
    registerPlugin({&samplerInfo(), &makeSampler});
    // a project with a sound folder for the sampler
    const fs::path root = fs::temp_directory_path() / "me_music_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(ensureAudioProject(root / "Audio"));
    MixerDesc mixer = MixerDesc::defaults();
    mixer.limiter = false;  // exact samples
    CHECK(writeJsonFile(root / "Audio" / "Mixer.json", mixer.toJson()));
    AssetDatabase assets;
    const bool opened = assets.open(root);
    CHECK(opened);
    setActiveAssets(&assets);
    CHECK(startEngine());
    testSynth();
    testSampler(root, assets);
    testSfz(root);
    AudioEngine::instance().shutdown();
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
