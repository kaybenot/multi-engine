// Audio tests (no sound card: the engine mixes into memory): event files (timelines, parameters,
// automation, the stage-1 format), the mixer file, distance attenuation, the built-in panner, and the
// engine playing real .wav files of a temporary project: panning, limits, buses, the focus, timeline
// scheduling with a loop region and release, conditions, automation, seeking parameters, global
// parameters, instrument fades, snapshots (volume and lowpass).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <fstream>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AcousticTiles.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/AudioSystem.h"
#include "me/audio/Bake.h"
#include "me/audio/ChainGraph.h"
#ifdef ME_AUDIO_BAKE
#include "AudioBake.h"
#endif
#include "me/audio/Loudness.h"
#include "me/audio/Midi.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/Plugin.h"
#include "me/packages/Package.h"
#include "me/audio/SoundBanks.h"
#include "me/audio/SoundFile.h"
#include "me/audio/SoundGraph.h"
#include "me/audio/Spatializer.h"
#include "me/core/JobSystem.h"  // kThreads
#include "me/core/VirtualFiles.h"
#include "ModProgram.h"
#include "me/testing/Check.h"

#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace me::audio::detail {
bool mixing();  // EventNode.cpp: true on a thread while it mixes
}

using namespace me;
using namespace me::audio;
namespace fs = std::filesystem;

namespace {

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
    AudioClip& in = d.simpleInstrument();
    in.sounds = {{0x1234, 1.0f}, {0xabcd, 3.0f}};
    in.playlist = Playlist::Shuffle;
    in.loop = true;
    d.volumeDb = -3.0f;
    d.pitchRandomSemitones = 2.0f;
    d.bus = "SFX";
    d.rolloff = Rolloff::Linear;
    d.maxInstances = 4;
    d.stealing = Stealing::None;
    CHECK(d.isSimple() && d.loops());
    AudioEventDesc r = AudioEventDesc::fromJson(d.toJson());
    CHECK(r.isSimple() && r.tracks.size() == 1 && r.tracks[0].clips.size() == 1);
    const AudioClip& ri = r.simpleInstrument();
    CHECK(ri.sounds.size() == 2 && ri.sounds[1].source == 0xabcd && near(ri.sounds[1].weight, 3.0f));
    CHECK(ri.playlist == Playlist::Shuffle && ri.loop && near(r.volumeDb, -3.0f) && near(r.pitchRandomSemitones, 2.0f));
    CHECK(r.bus == "SFX" && r.rolloff == Rolloff::Linear && r.maxInstances == 4 && r.stealing == Stealing::None);

    // stage-1 files: {"sounds", "playlist", "loop"} = one track with one instrument
    const AudioEventDesc h = AudioEventDesc::fromJson(
        nlohmann::json{{"sounds", {"00000000000000ff"}}, {"loop", true}, {"playlist", "sequential"}, {"minDistance", 5}, {"maxDistance", 2}});
    CHECK(h.tracks.size() == 1 && h.tracks[0].clips.size() == 1);
    CHECK(h.allSounds().size() == 1 && h.allSounds()[0] == 0xff);
    CHECK(h.tracks[0].clips[0].loop && h.tracks[0].clips[0].playlist == Playlist::Sequential && h.loops());
    CHECK(near(h.minDistance, 5.0f) && near(h.maxDistance, 5.0f) && h.spatial);  // nonsense is clamped

    // a timeline: tracks, parameters, automation, a condition, the loop region
    AudioEventDesc t;
    t.parameters.push_back({"Speed", 0.0f, 100.0f, 10.0f, 50.0f});
    AudioTrack a;
    a.name = "Engine";
    a.volumeDb = -2.0f;
    AudioClip i1;
    i1.start = 0.5f;
    i1.length = 2.0f;
    i1.sounds = {{0x10, 1.0f}};
    i1.fadeIn = 0.1f;
    i1.probability = 0.5f;
    i1.conditionParameter = "Speed";
    i1.conditionMin = 20.0f;
    i1.conditionMax = 80.0f;
    a.clips.push_back(i1);
    AutomationCurve c;
    c.target = AutomationTarget::Pitch;
    c.parameter = "Speed";
    c.curve = Curve::lines({{0.0f, 0.0f}, {100.0f, 12.0f}});
    a.automation.push_back(c);
    t.tracks.push_back(a);
    t.tracks.push_back(AudioTrack{});
    t.tracks[1].mute = true;
    t.loopRegion = true;
    t.loopStart = 0.5f;
    t.loopEnd = 2.5f;
    CHECK(!t.isSimple() && t.loops());
    const AudioEventDesc tr = AudioEventDesc::fromJson(t.toJson());
    CHECK(tr.tracks.size() == 2 && tr.tracks[0].name == "Engine" && near(tr.tracks[0].volumeDb, -2.0f) && tr.tracks[1].mute);
    CHECK(tr.parameters.size() == 1 && tr.findParameter("Speed") && near(tr.findParameter("Speed")->max, 100.0f) &&
          near(tr.findParameter("Speed")->defaultValue, 10.0f) && near(tr.findParameter("Speed")->seekSpeed, 50.0f));
    CHECK(!tr.findParameter("Nope"));
    const AudioClip& ti = tr.tracks[0].clips[0];
    CHECK(near(ti.start, 0.5f) && near(ti.length, 2.0f) && near(ti.fadeIn, 0.1f) && near(ti.probability, 0.5f));
    CHECK(ti.conditionParameter == "Speed" && near(ti.conditionMin, 20.0f) && near(ti.conditionMax, 80.0f));
    CHECK(tr.loopRegion && near(tr.loopStart, 0.5f) && near(tr.loopEnd, 2.5f));
    const AutomationCurve& tc = tr.tracks[0].automation[0];
    CHECK(tc.target == AutomationTarget::Pitch && tc.parameter == "Speed" && tc.curve.keys.size() == 2 && near(tc.curve.keys[0].time, 0.0f));
    CHECK(near(tc.curve.evaluate(50.0f), 6.0f) && near(tc.curve.evaluate(-10.0f), 0.0f) && near(tc.curve.evaluate(200.0f), 12.0f));  // flat beyond the ends
    CHECK(near(AutomationCurve{}.curve.evaluate(3.0f), 0.0f));
    {  // two points at one place: the first one's value there, a jump right after it
        const nlohmann::json jump{{"tracks", nlohmann::json::array({{{"id", "t1"}, {"automation", nlohmann::json::array({{{"parameter", "P"}, {"points", nlohmann::json::array({{0, 0}, {1, 0}, {1, -20}, {2, -20}})}}})}}})}};
        const Curve curve = AudioEventDesc::fromJson(jump).tracks.at(0).automation.at(0).curve;
        CHECK(near(curve.evaluate(1.0f), 0.0f) && near(curve.evaluate(1.001f), -20.0f));
    }
    CHECK(near(tr.timelineLength(), 2.5f));
    AudioEventDesc noLoop = tr;
    noLoop.loopRegion = false;
    CHECK(!noLoop.loops());

    // Mixer.json: buses (no Master, no duplicates) and snapshots
    const MixerDesc m = MixerDesc::fromJson(nlohmann::json{
        {"buses", {{{"name", "Music"}, {"volumeDb", -6}}, {{"name", "Master"}}, {{"name", "Music"}}}},
        {"snapshots", {{{"name", "Underwater"}, {"fadeIn", 1.5}, {"buses", {{{"bus", "Master"}, {"volumeDb", -10}, {"lowpassHz", 800}}}}}}}});
    CHECK(m.buses.size() == 1 && m.buses[0].name == "Music" && near(m.buses[0].volumeDb, -6.0f));
    const SnapshotDesc* s = m.findSnapshot("Underwater");
    CHECK(s && near(s->fadeIn, 1.5f) && near(s->fadeOut, 0.5f) && s->buses.size() == 1 && near(s->buses[0].lowpassHz, 800.0f));
    const MixerDesc m2 = MixerDesc::fromJson(m.toJson());
    CHECK(m2.findSnapshot("Underwater") && near(m2.findSnapshot("Underwater")->buses[0].volumeDb, -10.0f) && !m2.findSnapshot("x"));

    // audio.project.json: global parameters
    AudioProjectSettings ps;
    ps.globalParameters.push_back({"TimeOfDay", 0.0f, 24.0f, 12.0f, 0.0f});
    const AudioProjectSettings ps2 = AudioProjectSettings::fromJson(ps.toJson());
    CHECK(ps2.globalParameters.size() == 1 && ps2.globalParameters[0].name == "TimeOfDay" && near(ps2.globalParameters[0].defaultValue, 12.0f));

    // parameter names as hashes (FNV-1a 32, like C#'s AudioParameters.Hash)
    CHECK(parameterHash("") == 0x811c9dc5u && parameterHash("a") == 0xe40c292cu);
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

// Mixes `seconds` in blocks of 10 ms (the engine updated before each, like a game's frames) and
// returns the energy of every block.
std::vector<double> run(float seconds) {
    constexpr uint32_t kBlock = 480;
    std::vector<double> energy;
    const int blocks = static_cast<int>(seconds * 100.0f + 0.5f);
    for (int i = 0; i < blocks; ++i) {
        AudioEngine::instance().update();
        double l = 0, r = 0;
        mix(kBlock, l, r);
        energy.push_back(l + r);
    }
    return energy;
}
// Average energy of the blocks between `from` and `to` seconds of what run() returned.
double energyAt(const std::vector<double>& e, float from, float to) {
    const size_t a = static_cast<size_t>(from * 100.0f), b = std::min(e.size(), static_cast<size_t>(to * 100.0f));
    if (a >= b) return 0.0;
    double sum = 0.0;
    for (size_t i = a; i < b; ++i) sum += e[i];
    return sum / static_cast<double>(b - a);
}

int g_owner = 0;
std::shared_ptr<AudioEventDesc> timelineEvent() {
    auto d = std::make_shared<AudioEventDesc>();
    d->spatial = false;
    d->fadeOut = 0.0f;
    d->tracks.push_back(AudioTrack{});
    return d;
}
AudioClip instrument(AssetId sound, float start, float length) {
    AudioClip in;
    in.sounds = {{sound, 1.0f}};
    in.start = start;
    in.length = length;
    return in;
}

void testTimeline(AssetId shortId, AssetId toneId) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;

    // two tracks: 0 .. 0.3 s, and 0.6 s .. the end of the 1 s sound
    {
        auto d = timelineEvent();
        d->tracks[0].clips.push_back(instrument(shortId, 0.0f, 0.3f));
        d->tracks.push_back(AudioTrack{});
        d->tracks[1].clips.push_back(instrument(shortId, 0.6f, 0.0f));
        const InstanceId id = engine.play(0x5001, d, p);
        CHECK(id != 0);
        const auto e = run(2.0f);
        const double loud = energyAt(e, 0.05f, 0.25f);
        CHECK(loud > 1.0);
        CHECK(energyAt(e, 0.35f, 0.55f) < loud * 1e-4);
        CHECK(energyAt(e, 0.7f, 1.5f) > loud * 0.5);
        CHECK(energyAt(e, 1.65f, 2.0f) < loud * 1e-4);
        CHECK(!engine.playing(id));  // nothing more to come: over
    }

    // a loop region 0 .. 0.5 s around an instrument of 0.2 s: it plays every 0.5 s until released
    {
        auto d = timelineEvent();
        d->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.2f));
        d->loopRegion = true;
        d->loopStart = 0.0f;
        d->loopEnd = 0.5f;
        const InstanceId id = engine.play(0x5002, d, p);
        auto e = run(0.75f);
        CHECK(near(engine.timelinePosition(id), 0.25f, 0.02f));  // the playhead jumped back
        const auto e2 = run(0.55f);
        e.insert(e.end(), e2.begin(), e2.end());
        engine.release(id);  // at 1.3 s: this pass ends at 1.5 s, the playhead leaves the region
        const auto e3 = run(0.7f);
        e.insert(e.end(), e3.begin(), e3.end());
        const double loud = energyAt(e, 0.02f, 0.18f);
        CHECK(loud > 1.0);
        CHECK(energyAt(e, 0.25f, 0.45f) < loud * 1e-4);
        CHECK(energyAt(e, 0.52f, 0.68f) > loud * 0.5);
        CHECK(energyAt(e, 0.75f, 0.95f) < loud * 1e-4);
        CHECK(energyAt(e, 1.02f, 1.18f) > loud * 0.5);
        CHECK(energyAt(e, 1.55f, 2.0f) < loud * 1e-4);  // released: no fourth round
        CHECK(!engine.playing(id));
    }

    // a looping instrument without a length inside a loop region: cut at the region's end, again from
    // its start; released, it plays its 2 s sound to the end
    {
        auto d = timelineEvent();
        AudioClip in = instrument(toneId, 0.0f, 0.0f);
        d->tracks[0].clips.push_back(in);
        d->loopRegion = true;
        d->loopEnd = 0.4f;
        const InstanceId id = engine.play(0x5003, d, p);
        const auto e = run(1.0f);
        CHECK(energyAt(e, 0.0f, 1.0f) > 1.0 && engine.playing(id));
        engine.release(id);  // at 1.0 s: the instrument started at 0.8 s plays on to 2.8 s
        const auto e2 = run(1.5f);
        CHECK(energyAt(e2, 1.0f, 1.5f) > 1.0 && engine.playing(id));
        const auto e3 = run(0.6f);
        CHECK(energyAt(e3, 0.4f, 0.6f) < 1e-4 && !engine.playing(id));
    }

    // an instrument's fade-in, then its end with a fade-out
    {
        auto d = timelineEvent();
        AudioClip in = instrument(toneId, 0.0f, 0.6f);
        in.fadeIn = 0.3f;
        in.fadeOut = 0.2f;
        d->tracks[0].clips.push_back(in);
        engine.play(0x5004, d, p);
        const auto e = run(0.8f);
        const double full = energyAt(e, 0.32f, 0.38f);
        CHECK(full > 1.0);
        CHECK(energyAt(e, 0.0f, 0.05f) < full * 0.1);   // fading in
        CHECK(energyAt(e, 0.52f, 0.58f) < full * 0.5);  // fading out
        CHECK(energyAt(e, 0.65f, 0.8f) < full * 1e-4);
    }

    // a muted track and a probability of 0 play nothing (the event is over at once)
    {
        auto d = timelineEvent();
        d->tracks[0].mute = true;
        d->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.5f));
        d->tracks.push_back(AudioTrack{});
        AudioClip never = instrument(toneId, 0.0f, 0.5f);
        never.probability = 0.0f;
        d->tracks[1].clips.push_back(never);
        engine.play(0x5005, d, p);
        const auto e = run(0.3f);
        CHECK(energyAt(e, 0.0f, 0.3f) < 1e-6);
    }
}

#include "NestedTests.inl"

void testParameters(AssetId toneId) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;

    // a condition: plays only while Speed is in 0.5 .. 1 when the playhead reaches it
    auto c = timelineEvent();
    c->parameters.push_back({"Speed", 0.0f, 1.0f, 0.0f, 0.0f});
    AudioClip in = instrument(toneId, 0.0f, 0.3f);
    in.conditionParameter = "Speed";
    in.conditionMin = 0.5f;
    in.conditionMax = 1.0f;
    c->tracks[0].clips.push_back(in);
    engine.play(0x6001, c, p);
    CHECK(energyAt(run(0.2f), 0.0f, 0.2f) < 1e-6);
    PlayParams fast = p;
    fast.parameters = {{"Speed", 0.8f}};
    const InstanceId cf = engine.play(0x6001, c, fast);
    CHECK(near(engine.parameter(cf, "Speed"), 0.8f));
    CHECK(energyAt(run(0.2f), 0.0f, 0.2f) > 1.0);
    run(0.2f);

    // automation: the track's volume against Speed (0 dB at 0, -20 dB at 1)
    auto a = timelineEvent();
    a->parameters.push_back({"Speed", 0.0f, 1.0f, 0.0f, 0.0f});
    a->tracks[0].clips.push_back(instrument(toneId, 0.0f, 1.5f));
    AutomationCurve curve;
    curve.parameter = "Speed";
    curve.curve = Curve::lines({{0.0f, 0.0f}, {1.0f, -20.0f}});
    a->tracks[0].automation.push_back(curve);
    const InstanceId ai = engine.play(0x6002, a, p);
    const double loud = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(loud > 1.0);
    engine.setParameter(ai, "Speed", 1.0f, true);
    const double quiet = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(quiet > loud * 0.005 && quiet < loud * 0.02);  // -20 dB = 1/100 of the energy
    engine.setParameter(ai, "Speed", 5.0f, true);  // clamped to the range
    CHECK(near(engine.parameter(ai, "Speed"), 1.0f));
    engine.stop(ai, true);

    // seeking: the value moves 2 units per second towards what is set
    auto s = timelineEvent();
    s->parameters.push_back({"Rpm", 0.0f, 10.0f, 0.0f, 2.0f});
    s->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.0f));
    s->tracks[0].clips.back().loop = true;
    const InstanceId si = engine.play(0x6003, s, p);
    engine.setParameter(si, "Rpm", 10.0f);
    run(1.0f);
    CHECK(near(engine.parameter(si, "Rpm"), 2.0f, 0.1f));
    engine.setParameter(si, "Rpm", 0.0f, true);
    CHECK(near(engine.parameter(si, "Rpm"), 0.0f));
    CHECK(near(engine.parameter(si, "Nope"), 0.0f));
    engine.stop(si, true);
    run(0.05f);  // the mixer still holds a few frames of a block

    // a global parameter (audio.project.json) drives a condition of any event
    CHECK(near(engine.globalParameter("Danger"), 0.0f));
    auto g = timelineEvent();
    AudioClip gi = instrument(toneId, 0.0f, 0.3f);
    gi.conditionParameter = "Danger";
    gi.conditionMin = 0.5f;
    gi.conditionMax = 1.0f;
    g->tracks[0].clips.push_back(gi);
    engine.play(0x6004, g, p);
    CHECK(energyAt(run(0.2f), 0.0f, 0.2f) < 1e-6);
    engine.setGlobalParameter("Danger", 1.0f, true);
    CHECK(near(engine.globalParameter("Danger"), 1.0f));
    engine.play(0x6004, g, p);
    CHECK(energyAt(run(0.2f), 0.0f, 0.2f) > 1.0);
    engine.setGlobalParameter("Danger", 0.0f, true);
    engine.stopOwner(&g_owner, true);
    run(0.05f);
}

void testSnapshots(AssetId toneId, AssetId highId) {
    AudioEngine& engine = AudioEngine::instance();
    PlayParams p;
    p.owner = &g_owner;
    auto d = timelineEvent();
    d->bus = "SFX";
    d->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.0f));
    d->tracks[0].clips.back().loop = true;
    const InstanceId id = engine.play(0x7001, d, p);
    const double full = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(full > 1.0);
    // Quiet: SFX -20 dB, fading in over 0.1 s
    engine.startSnapshot("Quiet");
    const auto e = run(0.3f);
    CHECK(near(engine.snapshotIntensity("Quiet"), 1.0f));
    const double quiet = energyAt(e, 0.2f, 0.3f);
    CHECK(quiet > full * 0.005 && quiet < full * 0.02);
    engine.stopSnapshot("Quiet");
    const double back = energyAt(run(0.3f), 0.2f, 0.3f);
    CHECK(near(engine.snapshotIntensity("Quiet"), 0.0f) && back > full * 0.8);
    engine.startSnapshot("Nope");  // not in Mixer.json: a warning, nothing else
    CHECK(near(engine.snapshotIntensity("Nope"), 0.0f));
    engine.stop(id, true);

    // Muffle: Master lowpass at 300 Hz: a 6 kHz tone all but vanishes
    const InstanceId h = engine.play(0x7002, [&] {
        auto hd = timelineEvent();
        hd->tracks[0].clips.push_back(instrument(highId, 0.0f, 0.0f));
        hd->tracks[0].clips.back().loop = true;
        return hd;
    }(), p);
    const double bright = energyAt(run(0.2f), 0.05f, 0.2f);
    CHECK(bright > 1.0);
    engine.startSnapshot("Muffle");
    const double muffled = energyAt(run(0.2f), 0.1f, 0.2f);
    CHECK(muffled < bright * 0.05);
    engine.stopSnapshot("Muffle");
    const double open = energyAt(run(0.2f), 0.1f, 0.2f);
    CHECK(open > bright * 0.8);
    engine.stop(h, true);
    run(0.05f);
}

// A spatializer that records what the engine hands it (geometry, the listener) and whose voices pass
// the sound through and ring on while g_ringing says so.
bool g_ringing = false;
struct FakeVoice final : SpatialVoice {
    void process(const SpatialParams&, const float* in, float* out, uint32_t frames) override { std::copy(in, in + frames * 2, out); }
    void update(const SpatialParams& p) override {
        lastReverb = p.reverb;
        lastReflections = p.reflections;
        lastVolume = p.volume;
    }
    bool ringing() const override { return g_ringing; }
    static inline bool lastReverb = false;
    static inline float lastReflections = 0.0f, lastVolume = 0.0f;
};
struct FakeSpatializer final : Spatializer {
    const char* name() const override { return "fake"; }
    bool start(const SpatializerSetup&, std::string*) override { return true; }
    void stop() override {}
    std::unique_ptr<SpatialVoice> createVoice(uint32_t) override { return std::make_unique<FakeVoice>(); }
    void setGeometry(const std::vector<AcousticBox>& b) override {
        ++geometryCalls;
        boxes = b;
    }
    void update(const AcousticListener& l) override { listener = l; }
    std::string status() const override { return std::to_string(boxes.size()) + " boxes"; }
    int geometryCalls = 0;
    std::vector<AcousticBox> boxes;
    AcousticListener listener;
};

void testAcoustics(AssetId toneId) {
    CHECK(acousticMaterialCount() == 11);
    CHECK(std::string(acousticMaterial(2).name) == "Concrete" && std::string(acousticMaterial(999).name) == "Generic");
    AudioEventDesc e;
    e.reverb = false;
    CHECK(!AudioEventDesc::fromJson(e.toJson()).reverb && AudioEventDesc{}.reverb);
    e.reflections = 1.5f;  // the sound's own echoes: off unless an event asks for them, any level
    CHECK(near(AudioEventDesc::fromJson(e.toJson()).reflections, 1.5f) && AudioEventDesc{}.reflections == 0.0f);
    e.reflections = -1.0f;
    CHECK(AudioEventDesc::fromJson(e.toJson()).reflections == 0.0f);

    // the box of a component: its center moved by "center" in the entity's space (scaled, turned)
    {
        AcousticGeometry g;
        g.size = {4, 3, 1};
        g.center = {0, 1.5f, 0};  // a wall standing on its origin
        g.material = 10;
        Transform t;
        t.position = {10, 0, -2};
        t.scale = {1, 2, 1};
        AcousticBox b = acousticBoxOf(g, t);
        CHECK(near(b.center.x, 10.0f) && near(b.center.y, 3.0f) && near(b.center.z, -2.0f) && b.material == 10);
        CHECK(near(b.axes[0].x, 2.0f) && near(b.axes[1].y, 3.0f) && near(b.axes[2].z, 0.5f));
        g.center = {1, 0, 0};
        t.scale = {1, 1, 1};
        t.rotation = quatFromYawPitchRoll(1.5707963f);  // a quarter turn around Y: local +X is world -Z
        b = acousticBoxOf(g, t);
        CHECK(near(b.center.x, 10.0f) && near(b.center.z, -3.0f));
        CHECK(near(std::fabs(b.axes[0].z), 2.0f) && near(b.axes[0].x, 0.0f));
    }

    // materials guessed from names (Entity > Audio > Acoustic Geometry from Models)
    CHECK(acousticMaterialFromName("Concrete_Wall_01") == 2 && acousticMaterialFromName("oak_floor") == 8);
    CHECK(acousticMaterialFromName(" SM_Window glass") == 6 && acousticMaterialFromName("BRICKS") == 1);
    CHECK(acousticMaterialFromName("rug") == 5 && acousticMaterialFromName("thing") == 0 && acousticMaterialFromName("") == 0);

    // a probe volume: like a box, with its spacing and height
    {
        AcousticProbes probes;
        probes.size = {20, 4, 10};
        probes.spacing = 3.0f;
        Transform t;
        t.position = {5, 1, 0};
        const AcousticProbeVolume v = acousticProbeVolumeOf(probes, t);
        CHECK(near(v.center.x, 5.0f) && near(v.center.y, 3.0f) && near(v.axes[0].x, 10.0f) && near(v.axes[1].y, 2.0f) && near(v.axes[2].z, 5.0f));
        CHECK(near(v.spacing, 3.0f) && near(v.height, 1.5f));
        // a baked file's header
        std::vector<uint8_t> file;
        auto put = [&](const void* data, size_t n) { file.insert(file.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n); };
        put("MEAC", 4);
        const uint32_t header[4] = {1, 3, 2, 77};
        put(header, sizeof(header));
        const float volume[14] = {v.center.x, v.center.y, v.center.z, 10, 0, 0, 0, 2, 0, 0, 0, 5, 3, 1.5f};
        put(volume, sizeof(volume));
        AcousticProbeInfo info;
        CHECK(readAcousticProbeInfo(file, info));
        CHECK(info.version == 1 && info.reverb && info.pathing && info.order == 2 && info.probes == 77);
        CHECK(near(info.volume.center.y, 3.0f) && near(info.volume.axes[2].z, 5.0f) && near(info.volume.spacing, 3.0f));
        file[0] = 'X';
        CHECK(!readAcousticProbeInfo(file, info));
        CHECK(!readAcousticProbeInfo({}, info));
    }

    // a world's acoustic geometry for a bake: boxes, and the triangles of a built-in cube (no collision mesh: its
    // render mesh)
    {
        ComponentRegistry registry;
        registerBuiltins(registry);
        registerAudioComponents(registry);
        registry.finalize();
        World w(registry);
        const ComponentId transformId = registry.idOf(kTransformName), geometryId = registry.idOf(kAcousticGeometryName);
        const EntityId wall = w.create(), cube = w.create(), nothing = w.create();
        for (EntityId e : {wall, cube, nothing}) w.add(transformId, e);
        static_cast<Transform*>(w.get(transformId, cube))->position = {0, 10, 0};
        w.add(geometryId, wall);
        auto* g = static_cast<AcousticGeometry*>(w.add(geometryId, cube));
        g->shape = static_cast<uint32_t>(AcousticShape::Mesh);
        g->mesh = 0x4D45'0000'0000'0005ull;  // BuiltinMesh::Cube
        g->material = 9;
        auto* missing = static_cast<AcousticGeometry*>(w.add(geometryId, nothing));
        missing->shape = static_cast<uint32_t>(AcousticShape::Mesh);  // no Model, no mesh
        AssetDatabase noAssets;
        std::vector<AcousticBox> boxes;
        std::vector<AcousticMesh> meshes;
        const int unread = collectAcousticGeometry(w, noAssets, [&](EntityId e, Transform& out) {
            out = *static_cast<const Transform*>(w.get(transformId, e));
            return true;
        }, boxes, meshes);
        CHECK(boxes.size() == 1 && meshes.size() == 1 && unread == 1);
        CHECK(!meshes.empty() && meshes[0].material == 9 && meshes[0].indices.size() >= 36 && meshes[0].id == cube);
        float lowest = 1e9f;
        for (const Vec3& v : meshes.empty() ? std::vector<Vec3>{} : meshes[0].vertices) lowest = std::min(lowest, v.y);
        CHECK(near(lowest, 10.0f));  // the built-in cube stands on its origin, moved up by its Transform
        const char* from = nullptr;
        std::vector<Vec3> vertices;
        std::vector<uint32_t> indices;
        CHECK(readAcousticTriangles(noAssets, 0x4D45'0000'0000'0005ull, vertices, indices, &from) && std::string(from) == "built-in mesh");
        CHECK(!readAcousticTriangles(noAssets, 0x1234, vertices, indices, &from));
    }

    FakeSpatializer fake;
    setSpatializer(&fake);
    AudioEngine& engine = AudioEngine::instance();
    StartOptions options;
    options.noDevice = true;
    CHECK(engine.start(options));
    CHECK(engine.stats().spatializer == "fake");
    const int world = 0, other = 0;
    engine.addWorld(&world);
    engine.addWorld(&other);
    Listener l;
    l.position = {1, 2, 3};
    engine.setListener(&world, l);
    AcousticBox box;
    box.center = {0, 0, -5};
    box.material = 2;
    engine.setGeometry(&world, {box});
    engine.setFocus(&world);
    engine.update();
    CHECK(fake.geometryCalls == 1 && fake.boxes.size() == 1 && fake.boxes[0].material == 2);
    CHECK(near(fake.listener.position.y, 2.0f) && engine.stats().acoustics == "1 boxes");
    engine.setGeometry(&world, {box});  // the same: nothing new
    engine.update();
    CHECK(fake.geometryCalls == 1);
    box.center.x = 1.0f;
    engine.setGeometry(&world, {box, box});
    engine.update();
    CHECK(fake.geometryCalls == 2 && fake.boxes.size() == 2);
    engine.setGeometry(&other, {box});  // not the world heard
    engine.update();
    CHECK(fake.geometryCalls == 2);
    engine.setFocus(&other);  // now it is
    engine.update();
    CHECK(fake.geometryCalls == 3 && fake.boxes.size() == 1);
    engine.setFocus(&world);
    engine.removeWorld(&world);  // its geometry goes with it
    engine.update();
    CHECK(fake.boxes.empty());

    // a ringing voice keeps its sound alive after the sound itself ended
    engine.setFocus(nullptr);
    auto d = timelineEvent();
    d->spatial = true;
    d->reverb = false;
    d->reflections = 0.75f;
    d->tracks[0].clips.push_back(instrument(toneId, 0.0f, 0.1f));
    PlayParams p;
    p.owner = &other;
    p.positioned = true;
    g_ringing = true;
    const InstanceId id = engine.play(0x8001, d, p);
    CHECK(id != 0 && engine.stats().voices3d == 1 && !FakeVoice::lastReverb);
    CHECK(near(FakeVoice::lastReflections, 0.75f) && FakeVoice::lastVolume > 0.0f);
    run(0.3f);
    CHECK(engine.playing(id));
    g_ringing = false;
    run(0.02f);
    CHECK(!engine.playing(id));
    engine.removeWorld(&other);
    engine.shutdown();
    setSpatializer(nullptr);
}

#include "AcousticTileTests.inl"
#include "EngineTests.inl"
#include "LegacyRender.inl"
#include "ClipTests.inl"
#include "ChainTests.inl"
#include "GraphTests.inl"
#include "SoundGraphTests.inl"
#include "EffectTests.inl"
#include "ModTests.inl"
#include "MusicTests.inl"
#ifdef ME_AUDIO_BAKE
#include "BakeTests.inl"
#endif

// Several people on one screen (AudioEngine::setFocus): each world has its own listener, and what happens at one place in
// all of them is heard once, from the listener that hears it best.
void testSharedScreen(AssetId toneId) {
    AudioEngine& engine = AudioEngine::instance();
    const int first = 0, second = 0, elsewhere = 0;
    for (const int* world : {&first, &second, &elsewhere}) engine.addWorld(world);
    Listener at;
    engine.setListener(&first, at);
    at.position = {20, 0, 0};
    engine.setListener(&second, at);
    engine.setListener(&elsewhere, Listener{});
    engine.setFocus(std::vector<Owner>{&first, &second});
    CHECK(engine.focus() == &first);

    auto d = std::make_shared<AudioEventDesc>();
    d->simpleInstrument().sounds = {{toneId, 1.0f}};
    d->simpleInstrument().loop = true;
    d->spatial = true;
    auto play = [&](Owner owner, Vec3 position, uint64_t event = 0x9001) {
        PlayParams p;
        p.owner = owner;
        p.positioned = true;
        p.position = position;
        return engine.play(event, d, p);
    };
    double l = 0, r = 0;
    auto heard = [&] {
        engine.update();
        mix(4800, l, r);
        return l + r;
    };
    // one loop near the first player, in both worlds: as loud as in one, on the first player's side
    const InstanceId a = play(&first, {-3, 0, 0});
    CHECK(a && !engine.echo(a));
    heard();
    const double alone = heard();
    const InstanceId b = play(&second, {-3, 0, 0});
    CHECK(b && engine.echo(b) && !engine.echo(a));
    heard();
    CHECK(std::fabs(heard() - alone) < alone * 0.02 && l > r);
    // it moves to the second player: that copy is the one heard, on the side it is on for them
    engine.setPosition(a, {23, 0, 0}, {0, 0, -1});
    engine.setPosition(b, {23, 0, 0}, {0, 0, -1});
    heard();
    CHECK(engine.echo(a) && !engine.echo(b));
    CHECK(heard() > alone * 0.5 && r > l);
    // halfway, a little nearer to the first: it stays where it is instead of jumping back and forth
    engine.setPosition(a, {9.8f, 0, 0}, {0, 0, -1});
    engine.setPosition(b, {9.8f, 0, 0}, {0, 0, -1});
    heard();
    CHECK(engine.echo(a) && !engine.echo(b));
    // two different sounds of the same event: both are heard
    engine.setPosition(a, {-3, 0, 0}, {0, 0, -1});
    engine.setPosition(b, {23, 0, 0}, {0, 0, -1});
    heard();
    CHECK(!engine.echo(a) && !engine.echo(b));
    // the one that is heard stops: the other takes over
    engine.setPosition(b, {-3, 0, 0}, {0, 0, -1});
    heard();
    CHECK(engine.echo(b));
    engine.stop(a, true);
    heard();
    CHECK(!engine.echo(b));
    engine.stop(b, true);

    // music (no place): once, whoever plays it; another client's window is not heard at all
    PlayParams flat;
    flat.owner = &first;
    const InstanceId music = engine.play(0x9002, d, flat);
    flat.owner = &second;
    const InstanceId same = engine.play(0x9002, d, flat);
    CHECK(!engine.echo(music) && engine.echo(same));
    engine.stopOwner(&first, true);
    engine.stopOwner(&second, true);
    play(&elsewhere, {-3, 0, 0});
    heard();
    CHECK(heard() < 1e-6);
    // without a focus every world is heard (a game client: all of its worlds are on its screen)
    engine.setFocus(nullptr);
    const InstanceId c = play(&first, {-3, 0, 0});
    CHECK(engine.echo(c));
    engine.removeWorld(&elsewhere);
    engine.update();
    CHECK(!engine.echo(c));
    // alone again: nothing is compared
    engine.removeWorld(&second);
    engine.removeWorld(&first);
}

void testEngine() {
    const fs::path root = fs::temp_directory_path() / "me_audio_tests";
    std::error_code ec;
    fs::remove_all(root, ec);
    CHECK(ensureAudioProject(root / "Audio"));
    CHECK(!ensureAudioProject(root / "Audio"));  // nothing more to create
    writeTone(root / "Audio" / "Sources" / "tone.wav", 440.0f, 2.0f);
    writeTone(root / "Audio" / "Sources" / "short.wav", 440.0f, 1.0f);
    writeTone(root / "Audio" / "Sources" / "high.wav", 6000.0f, 2.0f);
    // a bus for snapshots to work on, two snapshots, a global parameter
    MixerDesc mixer = MixerDesc::defaults();
    SnapshotDesc quiet;
    quiet.name = "Quiet";
    quiet.fadeIn = 0.1f;
    quiet.fadeOut = 0.1f;
    quiet.buses.push_back({"SFX", -20.0f, 0.0f});
    mixer.snapshots.push_back(quiet);
    SnapshotDesc muffle;
    muffle.name = "Muffle";
    muffle.fadeIn = 0.0f;
    muffle.fadeOut = 0.0f;
    muffle.buses.push_back({"Master", 0.0f, 300.0f});
    mixer.snapshots.push_back(muffle);
    CHECK(writeJsonFile(root / "Audio" / "Mixer.json", mixer.toJson()));
    AudioProjectSettings settings;
    settings.globalParameters.push_back({"Danger", 0.0f, 1.0f, 0.0f, 0.0f});
    CHECK(writeJsonFile(root / "Audio" / "audio.project.json", settings.toJson()));
    AssetDatabase assets;
    CHECK(assets.open(root));
    setActiveAssets(&assets);
    const AssetInfo* tone = assets.findByPath(root / "Audio" / "Sources" / "tone.wav");
    const AssetInfo* shortTone = assets.findByPath(root / "Audio" / "Sources" / "short.wav");
    const AssetInfo* highTone = assets.findByPath(root / "Audio" / "Sources" / "high.wav");
    CHECK(tone && tone->type == AssetType::Audio && shortTone && highTone);
    if (!tone || !shortTone || !highTone) return;
    // ids, not pointers: refresh() rebuilds the database
    const AssetId toneId = tone->id, shortId = shortTone->id, highId = highTone->id;

    AudioEventDesc d;
    d.simpleInstrument().sounds = {{toneId, 1.0f}};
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

    // the focus: other worlds' sounds are muted, previews (not a world) never
    const int other = 0;
    engine.setFocus(&other);
    mix(4800, l, r);
    CHECK(l > 1.0);  // &owner is not a world
    engine.addWorld(&owner);
    engine.setFocus(nullptr);
    engine.setFocus(&other);
    mix(4800, l, r);
    mix(1024, l, r);
    CHECK(l < 1e-6);
    engine.setFocus(nullptr);
    engine.removeWorld(&owner);

    engine.stopOwner(&owner, true);
    testSharedScreen(toneId);
    CHECK(!engine.playing(b));
    CHECK(engine.play(0x1234, flat) == 0);  // not an event
    CHECK(near(engine.soundLength(shortId), 1.0f, 0.01f) && near(engine.soundLength(toneId), 2.0f, 0.01f));
    CHECK(engine.soundLength(0x1234) == 0.0f);

    testTimeline(shortId, toneId);
    testParameters(shortId);
    testSnapshots(toneId, highId);
    testAcoustics(toneId);
    testVoicesAndMixer(root, toneId, shortId, highId, ev->id);
    testNested(assets, root, toneId, shortId);
    testSoundBanks(assets, root, toneId, shortId, highId);
    testAcousticTiles(assets, root);  // (refreshes the assets: `ev` is no longer valid)

    engine.shutdown();
    CHECK(!engine.running());
    setActiveAssets(nullptr);
    assets.close();
    fs::remove_all(root, ec);
}

}  // namespace

// The sample Custom Effect, built against the SDK by build.bat test: the package loads, its effect is registered
// and sound goes through it; unloaded, the effect is gone and the chain passes the sound through.
int testSamplePackage(const fs::path& project) {
    PackageCatalog& catalog = PackageCatalog::instance();
    catalog.scanProject(project);
    const PackageManifest* m = catalog.find("com.example.audiogain");
    CHECK(m != nullptr);
    if (!m) return 1;
    std::string error;
    const PackageEntry* entry = catalog.loadRuntime(*m, &error);
    if (!entry) std::printf("  %s\n", error.c_str());
    CHECK(entry && entry->create);
    if (!entry || !entry->create) return 1;
    ClipProject p;
    CHECK(clipProject(p));
    setActiveAssets(&p.assets);
    {
        std::unique_ptr<Package> package = entry->create();
        CHECK(findPlugin("com.example.gain") != nullptr);
        CHECK(startClean());
        auto plain = oneTrack({clipOf(p.tone, 0.0f, 0.5f)});
        const float before = rmsOf(renderStereo(plain, 9600), 2 * 4800, 2 * 9600);
        auto through = oneTrack({clipOf(p.tone, 0.0f, 0.5f)});
        through->chain = {element("fx1", "com.example.gain", {{"gain", -6.0206f}})};
        const float after = rmsOf(renderStereo(through, 9600), 2 * 4800, 2 * 9600);
        CHECK(near(after, before * 0.5f, 0.005f));
        std::printf("  sample package: %.4f through com.example.gain at -6 dB, %.4f without\n", after, before);
        // its instrument: a note on an instrument track sounds, at the note's pitch
        CHECK(findPlugin("com.example.bell") != nullptr);
        {
            auto bell = std::make_shared<AudioEventDesc>();
            bell->tempo = 120.0f;
            AudioTrack t;
            t.instrument = element("inst", "com.example.bell");
            AudioClip c;
            c.length = 1.0f;
            c.pattern = "p1";
            t.clips.push_back(c);
            bell->tracks.push_back(t);
            AudioPattern pattern;
            pattern.id = "p1";
            pattern.length = 4.0f;
            pattern.notes = {{69, 0.0f, 1.0f, 120}};
            bell->patterns.push_back(pattern);
            bell->assignIds();
            const std::vector<float> rang = renderStereo(bell, 24000);
            const float level = rmsOf(rang, 2 * 2400, 2 * 24000);
            CHECK(level > 0.01f);
            std::printf("  sample package: com.example.bell rings at %.3f rms\n", level);
        }
        package.reset();  // unregisters the effect: the engine drops its instances first
        CHECK(findPlugin("com.example.gain") == nullptr);
        const float gone = rmsOf(renderStereo(through, 9600), 2 * 4800, 2 * 9600);
        CHECK(near(gone, before, 0.005f));  // a missing plugin passes the sound through
        AudioEngine::instance().shutdown();
    }
    setActiveAssets(nullptr);
    p.assets.close();
    std::error_code ec;
    fs::remove_all(p.root, ec);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}

// The English UI texts of every registered plugin (names, categories, descriptions, parameters, groups, choices,
// presets), one per line: what the editor's locales must translate.
// The nodes of sound graphs as Markdown (the end of Documentation~/en/sound-graphs.md).
int printNodeReference() {
    std::string category;
    for (const SoundNodeInfo& n : soundNodeTypes()) {
        if (category != n.category) {
            category = n.category;
            std::printf("\n### %s\n\n| Node | `type` | What it does | Knobs |\n|---|---|---|---|\n", n.category);
        }
        std::string knobs;
        for (int i = 0; i < n.paramCount; ++i) knobs += (i ? ", " : "") + std::string("`") + n.params[i].id + "`";
        std::printf("| %s | `%s` | %s | %s |\n", n.name, n.type, n.description, knobs.c_str());
    }
    return 0;
}

// The built-in plugins as Markdown (Documentation~/en/effects.md is written with it: audio_tests --plugin-reference).
static int printPluginReference() {
    const char* kinds[] = {"effect", "instrument", "modulator"};
    std::map<std::string, std::vector<const PluginInfo*>> byCategory;
    for (const PluginFactory& f : plugins())
        if (!(f.info->flags & kPluginHidden)) byCategory[f.info->category ? f.info->category : ""].push_back(f.info);
    std::printf("# Audio effects\n\nEvery effect that comes with the Audio package, by category: what it does, and its parameters with their ids (what\n"
                "modulation targets, snapshots, `Audio.SetBusEffectParameter` and the `audio_event` tool name), units, ranges and\n"
                "defaults. Generated from the plugins' own descriptions (`audio_tests --plugin-reference`). Effects of project\n"
                "packages describe themselves the same way: the `audio_plugins` tool lists every one registered.\n");
    for (const auto& [category, list] : byCategory) {
        std::printf("\n## %s\n", category.c_str());
        for (const PluginInfo* i : list) {
            std::printf("\n### %s (`%s`)\n\n%s", i->name, i->id, i->description ? i->description : "");
            std::string flags;
            if (i->flags & kPluginHasTail) flags += ", rings on after its input stops";
            if (i->flags & kPluginHasLatency) flags += ", late (the other tracks wait for it)";
            if (i->flags & kPluginSidechain) flags += ", can be keyed by another track or bus";
            if (i->flags & kPluginSpatial) flags += ", spatial (3D to stereo)";
            if (i->flags & kPluginStereoOnly) flags += ", stereo";
            if (i->kind != PluginKind::Effect) flags = std::string(", ") + kinds[static_cast<int>(i->kind)] + flags;
            if (!flags.empty()) std::printf(" (%s)", flags.c_str() + 2);
            std::printf("\n\n| Parameter | Id | Range | Default |\n|---|---|---|---|\n");
            for (int p = 0; p < i->paramCount; ++p) {
                const ParamInfo& pi = i->params[p];
                std::string name = pi.group ? std::string(pi.group) + ": " + pi.name : pi.name;
                std::string range;
                char buf[160];
                if (pi.type == ParamType::Toggle) {
                    range = "off / on";
                    std::snprintf(buf, sizeof(buf), "%s", pi.defaultValue > 0.5f ? "on" : "off");
                } else if (pi.type == ParamType::Choice && pi.choiceCount > 0) {
                    for (int c = 0; c < pi.choiceCount; ++c) range += (c ? ", " : "") + std::to_string(c) + " " + pi.choices[c];
                    const int d = std::clamp(static_cast<int>(pi.defaultValue), 0, pi.choiceCount - 1);
                    std::snprintf(buf, sizeof(buf), "%s", pi.choices[d]);
                } else if (pi.unit && std::strcmp(pi.unit, "%") == 0) {  // a share: 0..1 in files, shown as percent
                    char r[96];
                    std::snprintf(r, sizeof(r), "%g .. %g (%g .. %g %%)", pi.min, pi.max, pi.min * 100.0f, pi.max * 100.0f);
                    range = r;
                    std::snprintf(buf, sizeof(buf), "%g (%g %%)", pi.defaultValue, pi.defaultValue * 100.0f);
                } else {
                    char r[96];
                    std::snprintf(r, sizeof(r), "%g .. %g%s%s", pi.min, pi.max, pi.unit && *pi.unit ? " " : "", pi.unit ? pi.unit : "");
                    range = r;
                    std::snprintf(buf, sizeof(buf), "%g%s%s", pi.defaultValue, pi.unit && *pi.unit ? " " : "", pi.unit ? pi.unit : "");
                }
                std::printf("| %s | `%s` | %s | %s |\n", name.c_str(), pi.id, range.c_str(), buf);
            }
            if (i->presetCount > 0) {
                std::printf("\nPresets:");
                for (int p = 0; p < i->presetCount; ++p) std::printf("%s %s", p ? "," : "", i->presets[p].name);
                std::printf(".\n");
            }
        }
    }
    return 0;
}

static int printPluginStrings() {
    // (plugins() registers the built-in ones)
    std::set<std::string> out;
    auto add = [&](const char* s) {
        if (s && *s) out.insert(s);
    };
    for (const PluginFactory& f : plugins()) {
        const PluginInfo& i = *f.info;
        add(i.name);
        add(i.category);
        add(i.description);
        for (int p = 0; p < i.paramCount; ++p) {
            add(i.params[p].name);
            add(i.params[p].group);
            for (int c = 0; c < i.params[p].choiceCount; ++c) add(i.params[p].choices[c]);
        }
        for (int p = 0; p < i.presetCount; ++p) add(i.presets[p].name);
    }
    for (const std::string& s : out) std::printf("%s\n", s.c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--plugin-strings") == 0) return printPluginStrings();
    if (argc > 1 && std::strcmp(argv[1], "--plugin-reference") == 0) return printPluginReference();
    if (argc > 1 && std::strcmp(argv[1], "--node-reference") == 0) return printNodeReference();
    if (argc > 2 && std::strcmp(argv[1], "--sample-package") == 0) return testSamplePackage(argv[2]);
    // audio_tests --write-legacy-render: renders tests/data/legacy-render.bin again (see LegacyRender.inl)
    if (argc > 1 && std::strcmp(argv[1], "--write-legacy-render") == 0) {
        testLegacyRender(true);
        std::printf("%d checks, %d failed\n", g_checks, g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    testDistance();
    testEventJson();
    testPanner();
    testEngine();
    testLegacyRender(false);
    testClips();
    testChains();
    testGraphs();
    testSoundGraphs();
    testEffects();
    testModulation();
    testMusic();
    testMusicTiming();
    testMidi();
#ifdef ME_AUDIO_BAKE
    testBake();
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
