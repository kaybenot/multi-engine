// How long the audio thread takes to mix a block, and the control thread to tick, in the scenes the audio
// workstation work is measured with (docs/design/audio-workstation-benchmark.md). Run it in Release:
//
//   audio_bench [scene ...]        no scene: all of them
//   audio_bench --list
//
// Every scene makes a temporary project (48 kHz, blocks of 512 samples), starts the engine without a device,
// plays what the scene says, warms up for 100 blocks and then mixes 600 blocks, timing each (update(), which
// ticks the engine without a device, is timed apart: that is the control thread's work). Results: the average,
// the 99th percentile and the worst block in milliseconds and the average as a share of real time (a block of
// 512 samples is 10.67 ms of sound). One line per scene in the form of a Markdown table row.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"
#include "me/core/Log.h"

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kRate = 48000;
constexpr uint32_t kBlock = 512;
const int kOwner = 0;

void writeTone(const fs::path& file, float hz, float seconds, uint16_t channels) {
    const uint32_t frames = static_cast<uint32_t>(seconds * kRate);
    std::vector<int16_t> samples(static_cast<size_t>(frames) * channels);
    for (uint32_t i = 0; i < frames; ++i)
        for (uint16_t c = 0; c < channels; ++c)
            samples[static_cast<size_t>(i) * channels + c] =
                static_cast<int16_t>(std::sin(6.2831853f * (hz + 3.0f * c) * static_cast<float>(i) / kRate) * 3000.0f);
    std::ofstream out(file, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    const uint32_t bytes = static_cast<uint32_t>(samples.size() * 2);
    out.write("RIFF", 4);
    u32(36 + bytes);
    out.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(channels);
    u32(kRate);
    u32(kRate * 2 * channels);
    u16(static_cast<uint16_t>(2 * channels));
    u16(16);
    out.write("data", 4);
    u32(bytes);
    out.write(reinterpret_cast<const char*>(samples.data()), bytes);
}

struct Project {
    fs::path root;
    AssetDatabase assets;
    AssetId mono = 0, stereo = 0;
};

// A temporary project with a mono and a stereo sound and the given mixer.
bool makeProject(Project& p, const MixerDesc& mixer, int maxVoices) {
    p.root = fs::temp_directory_path() / "me_audio_bench";
    std::error_code ec;
    fs::remove_all(p.root, ec);
    ensureAudioProject(p.root / "Audio");
    writeTone(p.root / "Audio" / "Sources" / "mono.wav", 220.0f, 4.0f, 1);
    writeTone(p.root / "Audio" / "Sources" / "stereo.wav", 330.0f, 4.0f, 2);
    nlohmann::json project = AudioProjectSettings{}.toJson();
    project["sampleRate"] = kRate;
    project["frameSize"] = kBlock;
    project["maxVoices"] = maxVoices;
    writeJsonFile(p.root / "Audio" / "audio.project.json", project);
    writeJsonFile(p.root / "Audio" / "Mixer.json", mixer.toJson());
    if (!p.assets.open(p.root)) return false;
    const AssetInfo* mono = p.assets.findByPath(p.root / "Audio" / "Sources" / "mono.wav");
    const AssetInfo* stereo = p.assets.findByPath(p.root / "Audio" / "Sources" / "stereo.wav");
    if (!mono || !stereo) return false;
    p.mono = mono->id;
    p.stereo = stereo->id;
    setActiveAssets(&p.assets);
    return true;
}

void closeProject(Project& p) {
    AudioEngine::instance().shutdown();
    setActiveAssets(nullptr);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
}

std::shared_ptr<AudioEventDesc> loopingEvent(AssetId sound, bool spatial, const std::string& bus = "") {
    auto d = std::make_shared<AudioEventDesc>();
    d->simpleInstrument().sounds = {{sound, 1.0f}};
    d->simpleInstrument().loop = true;
    d->spatial = spatial;
    d->rolloff = Rolloff::None;
    d->bus = bus;
    return d;
}

PlayParams at(int i, int count, bool positioned) {
    PlayParams p;
    p.owner = &kOwner;
    p.positioned = positioned;
    const float angle = 6.2831853f * static_cast<float>(i) / static_cast<float>(std::max(1, count));
    p.position = {std::cos(angle) * 3.0f, 0.0f, std::sin(angle) * 3.0f};
    p.startTime = 0.013f * static_cast<float>(i % 50);  // not all in phase
    return p;
}

// EQ + compressor + delay: the chain the workstation's 32-instance target is about.
std::vector<EffectElement> eqCompDelay();
std::vector<EffectDesc> eqCompDelayDescs() {
    std::vector<EffectDesc> chain;
    EffectDesc low = EffectDesc::make(EffectType::LowShelf);
    low.gainDb = -3.0f;
    EffectDesc peak = EffectDesc::make(EffectType::Peak);
    peak.gainDb = 4.0f;
    EffectDesc high = EffectDesc::make(EffectType::HighShelf);
    high.gainDb = 2.0f;
    chain.push_back(low);
    chain.push_back(peak);
    chain.push_back(high);
    chain.push_back(EffectDesc::make(EffectType::Compressor));
    chain.push_back(EffectDesc::make(EffectType::Delay));
    return chain;
}
std::vector<EffectElement> eqCompDelay() {
    std::vector<EffectElement> out;
    const std::vector<EffectDesc> descs = eqCompDelayDescs();
    for (size_t i = 0; i < descs.size(); ++i) out.push_back(effectToElement(descs[i], static_cast<int>(i)));
    return out;
}

struct Result {
    double mixAvg = 0, mix99 = 0, mixWorst = 0, tickAvg = 0, tickWorst = 0;
    int voices = 0, instances = 0, virtuals = 0;
};

Result measure() {
    AudioEngine& engine = AudioEngine::instance();
    std::vector<float> buffer(static_cast<size_t>(kBlock) * 2);
    using clock = std::chrono::steady_clock;
    for (int i = 0; i < 100; ++i) {
        engine.update();
        engine.readFrames(buffer.data(), kBlock);
    }
    std::vector<double> mix, tick;
    for (int i = 0; i < 600; ++i) {
        const auto t0 = clock::now();
        engine.update();
        const auto t1 = clock::now();
        engine.readFrames(buffer.data(), kBlock);
        const auto t2 = clock::now();
        tick.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        mix.push_back(std::chrono::duration<double, std::milli>(t2 - t1).count());
    }
    auto avg = [](const std::vector<double>& v) {
        double s = 0;
        for (double x : v) s += x;
        return s / static_cast<double>(v.size());
    };
    auto pct = [](std::vector<double> v, double p) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
    };
    Result r;
    r.mixAvg = avg(mix);
    r.mix99 = pct(mix, 0.99);
    r.mixWorst = pct(mix, 1.0);
    r.tickAvg = avg(tick);
    r.tickWorst = pct(tick, 1.0);
    const AudioStats st = engine.stats();
    r.voices = st.voices;
    r.instances = st.instances;
    r.virtuals = st.virtualInstances;
    return r;
}

struct Scene {
    const char* name;
    const char* what;
    std::function<bool(Result&)> run;
};

bool startEngine() {
    StartOptions o;
    o.noDevice = true;
    o.loading = Loading::Sync;
    o.seed = 1;
    if (!AudioEngine::instance().start(o)) return false;
    AudioEngine::instance().setListener(&kOwner, Listener{});
    return true;
}

// `count` looping sounds, 2D or 3D (built-in panner), all into Master.
bool oneShots(Result& r, int count, bool spatial, bool stereo) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 1024) || !startEngine()) return false;
    auto d = loopingEvent(stereo ? p.stereo : p.mono, spatial);
    for (int i = 0; i < count; ++i) AudioEngine::instance().play(0x100, d, at(i, count, spatial));
    r = measure();
    closeProject(p);
    return true;
}

// 32 instances, each with EQ + compressor + delay in the event's own chain (stage 2 on).
bool eventChains32(Result& r) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 1024) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, true);
    d->chain = eqCompDelay();
    for (int i = 0; i < 32; ++i) AudioEngine::instance().play(0x600, d, at(i, 32, true));
    r = measure();
    closeProject(p);
    return true;
}

// The same 32 instances with five modulations each (stage 4 on): an LFO on the EQ, an envelope on the volume, a curve
// in time on the track, a curve against Distance on the pitch, a follower on the delay's mix.
bool eventMods32(Result& r) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 1024) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, true);
    d->chain = eqCompDelay();
    d->assignIds();
    const std::string eq = d->chain.front().id, delay = d->chain.back().id;
    Modulation lfo, env, time, curve, follow;
    lfo.target = eq + ".gain", lfo.source = ModSource::Lfo, lfo.depth = 3.0f, lfo.rate = 2.0f;
    env.target = "event.volume", env.source = ModSource::Envelope, env.depth = 20.0f;
    time.target = d->tracks[0].id + ".volume", time.source = ModSource::Time, time.curve = Curve::lines({{0.0f, 0.0f}, {2.0f, -6.0f}});
    curve.target = "event.pitch", curve.source = ModSource::Parameter, curve.parameter = "Distance", curve.curve = Curve::lines({{0.0f, 0.0f}, {40.0f, -1.0f}});
    follow.target = delay + ".mix", follow.source = ModSource::Follower, follow.follow = d->tracks[0].id, follow.depth = 0.3f;
    d->modulations = {lfo, env, time, curve, follow};
    d->assignIds();
    for (int i = 0; i < 32; ++i) AudioEngine::instance().play(0x650, d, at(i, 32, true));
    r = measure();
    closeProject(p);
    return true;
}

// 1000 3D instances with that chain, 64 voices: the 936 virtual ones process no effects.
bool virtualChains(Result& r) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 64) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, true);
    d->chain = eqCompDelay();
    for (int i = 0; i < 1000; ++i) AudioEngine::instance().play(0x700, d, at(i, 1000, true));
    r = measure();
    closeProject(p);
    return true;
}

// 32 instances, each with EQ + compressor + delay. Before the workstation, a chain exists only on a bus, so each
// instance plays into a bus of its own with that chain (the same work per instance, plus a bus fader).
bool chains32(Result& r) {
    MixerDesc m = MixerDesc::defaults();
    for (int i = 0; i < 32; ++i) {
        BusDesc b;
        b.name = "Chain" + std::to_string(i);
        b.chain = eqCompDelay();
        m.buses.push_back(b);
    }
    Project p;
    if (!makeProject(p, m, 1024) || !startEngine()) return false;
    for (int i = 0; i < 32; ++i) AudioEngine::instance().play(0x200 + static_cast<AssetId>(i), loopingEvent(p.mono, true, "Chain" + std::to_string(i)), at(i, 32, true));
    r = measure();
    closeProject(p);
    return true;
}

// The same chain once, on a bus all 32 instances play into.
bool sharedChain(Result& r) {
    MixerDesc m = MixerDesc::defaults();
    BusDesc b;
    b.name = "Chain";
    b.chain = eqCompDelay();
    m.buses.push_back(b);
    Project p;
    if (!makeProject(p, m, 1024) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, true, "Chain");
    for (int i = 0; i < 32; ++i) AudioEngine::instance().play(0x300, d, at(i, 32, true));
    r = measure();
    closeProject(p);
    return true;
}

// 1000 instances with a budget of 64 voices: 936 virtual. What a virtual instance costs (control thread).
bool virtualVoices(Result& r) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 64) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, true);
    for (int i = 0; i < 1000; ++i) AudioEngine::instance().play(0x400, d, at(i, 1000, true));
    r = measure();
    closeProject(p);
    return true;
}

// 100 instances, each with automation of volume and pitch against a parameter that keeps moving: the control
// tick's cost of parameters.
bool automation100(Result& r) {
    Project p;
    if (!makeProject(p, MixerDesc::defaults(), 1024) || !startEngine()) return false;
    auto d = loopingEvent(p.mono, false);
    d->parameters.push_back({"Speed", 0.0f, 1.0f, 0.0f, 1.0f});
    AutomationCurve vol;
    vol.target = AutomationTarget::Volume;
    vol.parameter = "Speed";
    vol.curve = Curve::lines({{0.0f, -12.0f}, {1.0f, 0.0f}});
    AutomationCurve pitch = vol;
    pitch.target = AutomationTarget::Pitch;
    pitch.curve = Curve::lines({{0.0f, -2.0f}, {1.0f, 2.0f}});
    d->tracks[0].automation = {vol, pitch};
    std::vector<InstanceId> ids;
    for (int i = 0; i < 100; ++i) ids.push_back(AudioEngine::instance().play(0x500, d, at(i, 100, false)));
    for (size_t i = 0; i < ids.size(); ++i) AudioEngine::instance().setParameter(ids[i], "Speed", i % 2 ? 1.0f : 0.0f);
    r = measure();
    closeProject(p);
    return true;
}

std::vector<Scene> scenes() {
    return {
        {"oneshots-64", "64 sounds, 2D, mono", [](Result& r) { return oneShots(r, 64, false, false); }},
        {"oneshots-256", "256 sounds, 2D, mono", [](Result& r) { return oneShots(r, 256, false, false); }},
        {"oneshots-64-3d", "64 sounds, 3D (built-in panner), mono", [](Result& r) { return oneShots(r, 64, true, false); }},
        {"oneshots-256-3d", "256 sounds, 3D (built-in panner), mono", [](Result& r) { return oneShots(r, 256, true, false); }},
        {"oneshots-256-stereo", "256 sounds, 2D, stereo", [](Result& r) { return oneShots(r, 256, false, true); }},
        {"chains-32", "32 3D sounds, each with EQ (3 bands) + compressor + delay in its event's chain", eventChains32},
        {"chains-32-buses", "32 3D sounds, each into a bus of its own with EQ (3 bands) + compressor + delay", chains32},
        {"mods-32", "chains-32 with 5 modulations per instance (LFO, envelope, time curve, Distance curve, follower)", eventMods32},
        {"virtual-1000-chains", "1000 3D sounds with that chain, 64 voices (936 virtual)", virtualChains},
        {"chain-shared", "32 sounds into one bus with EQ (3 bands) + compressor + delay", sharedChain},
        {"virtual-1000", "1000 3D sounds, 64 voices (936 virtual)", virtualVoices},
        {"automation-100", "100 sounds, volume + pitch automation on a moving parameter", automation100},
    };
}

}  // namespace

// Microseconds one block of 512 frames takes in every built-in effect, mono and stereo (the EQ with all eight bands on).
int benchEffects() {
    std::printf("| Effect | Mono us / block | Stereo us / block | %% of real time (stereo) |\n|---|---|---|---|\n");
    std::vector<float> noise(512 * 2);
    uint32_t seed = 1;
    for (float& v : noise) {
        seed = seed * 1664525u + 1013904223u;
        v = 0.3f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    for (const PluginFactory& f : plugins()) {
        if (f.info->kind != PluginKind::Effect || (f.info->flags & kPluginHidden) || std::string(f.info->id).rfind("me.", 0) != 0) continue;
        double us[2] = {-1.0, -1.0};
        for (uint32_t channels = 1; channels <= 2; ++channels) {
            if ((f.info->flags & kPluginStereoOnly) && channels == 1) continue;
            std::unique_ptr<AudioEffect> fx = f.create();
            fx->prepare(kRate, kBlock, channels);
            std::vector<ParamValue> params(static_cast<size_t>(f.info->paramCount));
            for (int p = 0; p < f.info->paramCount; ++p) {
                float v = f.info->params[p].defaultValue;
                if (std::string(f.info->params[p].id).find(".on") != std::string::npos) v = 1.0f;  // every band of the EQ
                params[static_cast<size_t>(p)] = {v, v};
            }
            std::vector<float> in[2] = {std::vector<float>(noise.begin(), noise.begin() + kBlock), std::vector<float>(noise.begin() + kBlock, noise.end())};
            std::vector<float> out[2] = {std::vector<float>(kBlock), std::vector<float>(kBlock)};
            const float* inPtr[2] = {in[0].data(), in[1].data()};
            float* outPtr[2] = {out[0].data(), out[1].data()};
            SpatialParams spatial;
            spatial.source = {2, 0, -1};
            ProcessContext ctx;
            ctx.in = inPtr;
            ctx.out = outPtr;
            ctx.frames = kBlock;
            ctx.channels = channels;
            ctx.outChannels = (f.info->flags & kPluginSpatial) ? 2 : channels;
            ctx.sampleRate = kRate;
            ctx.params = params.data();
            ctx.spatial = &spatial;
            for (int i = 0; i < 200; ++i) fx->process(ctx);
            const auto t0 = std::chrono::steady_clock::now();
            const int runs = 2000;
            for (int i = 0; i < runs; ++i) fx->process(ctx);
            us[channels - 1] = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / runs;
        }
        auto cell = [](double v) {
            char b[32];
            if (v < 0) return std::string("-");
            std::snprintf(b, sizeof(b), "%.1f", v);
            return std::string(b);
        };
        const double blockUs = 1e6 * kBlock / kRate;
        std::printf("| %s | %s | %s | %.2f%% |\n", f.info->id, cell(us[0]).c_str(), cell(us[1]).c_str(), 100.0 * (us[1] > 0 ? us[1] : us[0]) / blockUs);
    }
    return 0;
}

int main(int argc, char** argv) {
    setLogLevel(LogLevel::Warn);
    if (argc > 1 && std::strcmp(argv[1], "--effects") == 0) return benchEffects();
    std::vector<std::string> wanted;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            for (const Scene& s : scenes()) std::printf("%-22s %s\n", s.name, s.what);
            return 0;
        }
        wanted.emplace_back(argv[i]);
    }
    const double blockMs = 1000.0 * kBlock / kRate;
    std::printf("| Scene | What | Voices (virtual) | Mix avg ms | 99%% ms | Worst ms | %% of real time | Tick avg ms | Tick worst ms |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|\n");
    int failed = 0;
    for (const Scene& s : scenes()) {
        if (!wanted.empty() && std::find(wanted.begin(), wanted.end(), s.name) == wanted.end()) continue;
        Result r;
        if (!s.run(r)) {
            std::printf("| %s | %s | could not run |\n", s.name, s.what);
            ++failed;
            continue;
        }
        std::printf("| %s | %s | %d (%d) | %.3f | %.3f | %.3f | %.1f%% | %.3f | %.3f |\n", s.name, s.what, r.voices, r.virtuals, r.mixAvg, r.mix99, r.mixWorst,
                    100.0 * r.mixAvg / blockMs, r.tickAvg, r.tickWorst);
        std::fflush(stdout);
    }
    return failed ? 1 : 0;
}
