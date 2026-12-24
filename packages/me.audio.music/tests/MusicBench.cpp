// The audio thread's time for a song made with the workstation's instruments (run it in Release; the numbers go into
// docs/design/audio-workstation-benchmark.md): 16 bars at 120 bpm of drums (the sampler as a drum kit: kick, snare,
// hats, 16th notes), bass (the synthesizer, mono, filter envelope), a pad (the synthesizer, 5 unison voices, chords),
// a lead (the synthesizer with a delay), effects on the tracks (EQ and compressor on the drums, reverb on the pad,
// a compressor and a limiter on the event), and an Intensity parameter that brings in a layer and opens the pad's
// filter (modulation). Measured: milliseconds per 512-frame block (10.67 ms at 48 kHz), average, 99th percentile and
// worst, with the share of real time.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/music/Instruments.h"
#include "me/audio/Bake.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/SoundFile.h"
#ifdef ME_AUDIO_BAKE
#include "AudioBake.h"
#endif
#include "me/core/Log.h"

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

int g_owner = 0;

void writeWav(const fs::path& file, float seconds, float (*sample)(float t)) {
    const uint32_t frames = static_cast<uint32_t>(seconds * 48000.0f);
    std::vector<int16_t> pcm(frames);
    for (uint32_t i = 0; i < frames; ++i) pcm[i] = static_cast<int16_t>(std::lround(std::clamp(sample(static_cast<float>(i) / 48000.0f), -1.0f, 1.0f) * 30000.0f));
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

uint32_t g_noise = 1;
float noise() {
    g_noise = g_noise * 1664525u + 1013904223u;
    return static_cast<float>(g_noise >> 8) / 8388608.0f - 1.0f;
}

EffectElement element(const char* id, const char* plugin, std::vector<std::pair<std::string, float>> params = {}) {
    EffectElement e;
    e.id = id;
    e.plugin = plugin;
    e.params = std::move(params);
    return e;
}

}  // namespace

int main() {
    setLogLevel(LogLevel::Warn);
    registerPlugin({&synthInfo(), &makeSynth});
    registerPlugin({&samplerInfo(), &makeSampler});
    const fs::path root = fs::temp_directory_path() / "me_music_bench";
    std::error_code ec;
    fs::remove_all(root, ec);
    ensureAudioProject(root / "Audio");
    const fs::path src = root / "Audio" / "Sources";
    writeWav(src / "kick.wav", 0.4f, [](float t) { return std::sin(6.2831853f * (50.0f + 120.0f * std::exp(-t * 30.0f)) * t) * std::exp(-t * 8.0f); });
    writeWav(src / "snare.wav", 0.3f, [](float t) { return (0.6f * noise() + 0.4f * std::sin(6.2831853f * 190.0f * t)) * std::exp(-t * 14.0f); });
    writeWav(src / "hat.wav", 0.15f, [](float t) { return 0.5f * noise() * std::exp(-t * 40.0f); });
    AssetDatabase assets;
    assets.open(root);
    setActiveAssets(&assets);
    auto idOf = [&](const char* name) {
        const AssetInfo* info = assets.findByPath(src / name);
        return info ? info->id : AssetId(0);
    };

    auto d = std::make_shared<AudioEventDesc>();
    d->tempo = 120.0f;
    d->spatial = false;
    d->sections = {{"Song", 0.0f, 32.0f, true}};  // 16 bars, looping
    AudioParameterDesc intensity;
    intensity.name = "Intensity";
    d->parameters = {intensity};
    auto track = [&](const char* name, const char* plugin, std::vector<std::pair<std::string, float>> params, const char* pattern) {
        AudioTrack t;
        t.name = name;
        t.instrument = element("inst", plugin, std::move(params));
        AudioClip c;
        c.start = 0.0f;
        c.length = 32.0f;
        c.pattern = pattern;
        t.clips.push_back(c);
        return t;
    };
    // drums: kick on the beats, snare on 2 and 4, hats on 16ths
    SamplerState kit;
    kit.drumKit = true;
    SamplerZone z;
    z.sound = idOf("kick.wav"), z.keyLow = z.keyHigh = z.rootKey = 36;
    kit.zones.push_back(z);
    z.sound = idOf("snare.wav"), z.keyLow = z.keyHigh = z.rootKey = 38;
    kit.zones.push_back(z);
    z.sound = idOf("hat.wav"), z.keyLow = z.keyHigh = z.rootKey = 42;
    kit.zones.push_back(z);
    AudioTrack drums = track("Drums", "me.sampler", {}, "drums");
    drums.instrument.state = kit.toJson();
    drums.chain = {element("eq", "me.eq", {{"band2.on", 1.0f}, {"band2.frequency", 80.0f}, {"band2.gain", 3.0f}}), element("comp", "me.compressor", {{"threshold", -18.0f}})};
    AudioPattern drumPattern;
    drumPattern.id = "drums";
    drumPattern.length = 4.0f;
    for (int b = 0; b < 4; ++b) drumPattern.notes.push_back({36, static_cast<float>(b), 0.25f, 120});
    for (int b : {1, 3}) drumPattern.notes.push_back({38, static_cast<float>(b), 0.25f, 110});
    for (int s = 0; s < 16; ++s) drumPattern.notes.push_back({42, s * 0.25f, 0.1f, s % 2 ? 70 : 100});
    // bass
    AudioTrack bass = track("Bass", "me.synth", {{"mono", 1.0f}, {"osc2Semitones", -12.0f}, {"sub", 0.5f}, {"cutoff", 600.0f}, {"filterEnv", 3.0f}, {"filtDecay", 0.2f}}, "bass");
    AudioPattern bassPattern;
    bassPattern.id = "bass";
    bassPattern.length = 4.0f;
    for (int e = 0; e < 8; ++e) bassPattern.notes.push_back({36 + (e % 4 == 3 ? 7 : 0), e * 0.5f, 0.4f, 100});
    // a pad: chords with 5 unison voices, reverb, its filter opened by Intensity
    AudioTrack pad = track("Pad", "me.synth", {{"unison", 5.0f}, {"unisonDetune", 18.0f}, {"cutoff", 1200.0f}, {"ampAttack", 0.4f}, {"ampRelease", 1.0f}, {"voices", 16.0f}}, "pad");
    pad.chain = {element("rv", "me.roomReverb", {{"mix", 0.35f}})};
    AudioPattern padPattern;
    padPattern.id = "pad";
    padPattern.length = 8.0f;
    for (int chord = 0; chord < 2; ++chord)
        for (int k : {0, 4, 7, 11}) padPattern.notes.push_back({60 + k + chord * 5, chord * 4.0f, 3.9f, 80});
    // a lead with a delay, a layer that comes in with Intensity
    AudioTrack lead = track("Lead", "me.synth", {{"osc1", 1.0f}, {"cutoff", 3000.0f}, {"glide", 0.05f}, {"mono", 1.0f}}, "lead");
    lead.chain = {element("dl", "me.delay", {{"mix", 0.3f}, {"sync", 7.0f}})};
    lead.layer.parameter = "Intensity";
    lead.layer.min = 0.5f;
    AudioPattern leadPattern;
    leadPattern.id = "lead";
    leadPattern.length = 8.0f;
    const int melody[] = {72, 74, 76, 79, 76, 74, 72, 67};
    for (int n = 0; n < 8; ++n) leadPattern.notes.push_back({melody[n], n * 1.0f, 0.9f, 100});
    d->tracks = {drums, bass, pad, lead};
    d->patterns = {drumPattern, bassPattern, padPattern, leadPattern};
    d->chain = {element("comp", "me.compressor", {{"threshold", -12.0f}, {"ratio", 2.0f}}), element("lim", "me.lookaheadLimiter")};
    d->assignIds();
    Modulation open;
    open.target = d->tracks[2].id + ".inst.cutoff";
    open.source = ModSource::Parameter;
    open.parameter = "Intensity";
    open.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, 2.0f}});
    d->modulations = {open};
    d->assignIds();

    // the audio thread's time per block while `desc` plays (one engine start each)
    struct Stats {
        double avg = 0, p99 = 0, worst = 0;
        float peak = 0;
    };
    auto measure = [&](std::shared_ptr<AudioEventDesc> desc) {
        StartOptions o;
        o.noDevice = true;
        o.loading = Loading::Sync;
        AudioEngine& engine = AudioEngine::instance();
        engine.start(o);
        PlayParams p;
        p.owner = &g_owner;
        p.parameters = {{"Intensity", 1.0f}};
        const InstanceId id = engine.play(0xB001, desc, p);
        std::vector<float> block(512 * 2);
        using clock = std::chrono::steady_clock;
        for (int i = 0; i < 100; ++i) {  // warm up: the sounds decoded, the reverb filled
            engine.update();
            engine.readFrames(block.data(), 512);
        }
        std::vector<double> ms;
        Stats st;
        for (int i = 0; i < 1500; ++i) {  // 16 s: the whole song once, and half of it again
            engine.update();
            const auto t0 = clock::now();
            engine.readFrames(block.data(), 512);
            ms.push_back(std::chrono::duration<double, std::milli>(clock::now() - t0).count());
            for (float v : block) st.peak = std::max(st.peak, std::fabs(v));
        }
        engine.stop(id, true);
        engine.shutdown();
        std::sort(ms.begin(), ms.end());
        double sum = 0.0;
        for (double v : ms) sum += v;
        st.avg = sum / static_cast<double>(ms.size());
        st.p99 = ms[ms.size() * 99 / 100];
        st.worst = ms.back();
        return st;
    };
    const double block_ms = 512.0 / 48.0;
    std::printf("| Scene | What | Mix avg ms | 99%% ms | Worst ms | %% of real time |\n|---|---|---|---|---|---|\n");
    auto row = [&](const char* scene, const char* what, const Stats& st) {
        std::printf("| %s | %s | %.3f | %.3f | %.3f | %.1f%% |\n", scene, what, st.avg, st.p99, st.worst, 100.0 * st.avg / block_ms);
    };
    const Stats live = measure(d);
    row("song", "16 bars: drums (sampler), bass, pad (5 unison), lead (synth), EQ / compressor / reverb / delay, compressor + limiter, Intensity modulation", live);
#ifdef ME_AUDIO_BAKE
    // baked: what a build plays (the Ogg Vorbis render of the tracks that sound the same every time, streamed)
    auto bake = [&](BakeMode mode, const char* name) {
        AudioEventDesc copy = *d;
        copy.bake = mode;
        const std::vector<int> tracks = tracksToBake(copy);
        MixerDesc empty;
        empty.limiter = false;
        RenderOptions ro;
        ro.mixer = &empty;
        ro.maxSeconds = 120.0f;
        ro.parameters = {{"Intensity", 0.0f}};
        RenderResult r;
        renderEvent(stemEvent(copy, tracks), ro, r);
        const fs::path file = root / (std::string(name) + ".ogg");
        writeOggVorbis(file, r.samples.data() + 2 * kPlaybackDelayFrames, r.frames - kPlaybackDelayFrames, 2, r.sampleRate, 0.5f);
        auto baked = std::make_shared<AudioEventDesc>(copy);
        const AssetId sound = 0xBA4EDull;
        replaceWithBaked(*baked, tracks, sound, static_cast<float>(r.frames) / r.sampleRate, renderLatency(r.latencyFrames, r.sampleRate));
        baked->stream = true;
        baked->files = {{sound, file}};
        return std::make_pair(baked, tracks.size());
    };
    {
        auto [autoBaked, n] = bake(BakeMode::Auto, "auto");
        char what[160];
        std::snprintf(what, sizeof(what), "the song baked (Auto: %zu of 4 tracks into a streamed Ogg Vorbis, pad and lead live)", n);
        row("song-baked", what, measure(autoBaked));
        auto [allBaked, m] = bake(BakeMode::Always, "always");
        std::snprintf(what, sizeof(what), "the song baked (Always: %zu of 4 tracks, the lead layer live)", m);
        row("song-baked-always", what, measure(allBaked));
    }
    // the codec: the whole mix at Vorbis qualities, against 16-bit WAV: size, error, decoding
    {
        RenderOptions ro;
        ro.maxSeconds = 32.0f;
        ro.parameters = {{"Intensity", 1.0f}};
        RenderResult mix;
        renderEvent(*d, ro, mix);
        const fs::path wav = root / "mix.wav";
        writeWavFile(wav, mix.samples.data(), mix.frames, 2, mix.sampleRate, 16);
        std::error_code e2;
        const double seconds = static_cast<double>(mix.frames) / mix.sampleRate;
        auto decodeMs = [&](const fs::path& f) {
            const auto t0 = std::chrono::steady_clock::now();
            const auto data = decodeSoundFile(f, 0);
            return std::make_pair(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), data);
        };
        const auto [wavMs, wavData] = decodeMs(wav);
        std::printf("\n| Format | Size (kB) | kbit/s | Error (dB under the signal) | Decoding %.0f s (ms) |\n|---|---|---|---|---|\n", seconds);
        std::printf("| WAV 16-bit | %.0f | %.0f | - | %.1f |\n", static_cast<double>(fs::file_size(wav, e2)) / 1024.0,
                    static_cast<double>(fs::file_size(wav, e2)) * 8.0 / 1000.0 / seconds, wavMs);
        for (float q : {0.0f, 0.3f, 0.5f, 0.8f}) {
            const fs::path ogg = root / ("mix" + std::to_string(static_cast<int>(q * 10)) + ".ogg");
            writeOggVorbis(ogg, mix.samples.data(), mix.frames, 2, mix.sampleRate, q);
            const auto [ms, data] = decodeMs(ogg);
            double signal = 0.0, error = 0.0;
            if (data && wavData) {
                // the decoder may give a few frames more or less at the ends: the middle is compared
                for (size_t i = 48000 * 2; i + 48000 * 2 < std::min(data->samples.size(), mix.samples.size()); ++i) {
                    signal += static_cast<double>(mix.samples[i]) * mix.samples[i];
                    error += static_cast<double>(data->samples[i] - mix.samples[i]) * (data->samples[i] - mix.samples[i]);
                }
            }
            std::printf("| Ogg Vorbis q%.1f | %.0f | %.0f | %.1f | %.1f |\n", q, static_cast<double>(fs::file_size(ogg, e2)) / 1024.0,
                        static_cast<double>(fs::file_size(ogg, e2)) * 8.0 / 1000.0 / seconds, 10.0 * std::log10(signal / std::max(1e-20, error)), ms);
        }
    }
#endif
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
    std::printf("(peak %.2f)\n", live.peak);
    return 0;
}
