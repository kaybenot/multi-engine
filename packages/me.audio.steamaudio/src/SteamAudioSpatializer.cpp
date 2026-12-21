// Package me.audio.steamaudio: Steam Audio (phonon) as the spatializer of package me.audio.
//
// One IPLContext and one HRTF for the process (created when the audio engine starts), and per 3D
// sound a voice with Steam Audio's effects, run on the audio thread in blocks of the engine's
// frameSize:
//
//   input (1-2 ch) -> direct effect (distance attenuation, air absorption, occlusion, transmission)
//                  -> binaural effect (HRTF, headphones)      -> stereo
//                     or panning effect (speakers, mono in)  -> stereo
//   input (mono)   -> the room's reverb, shared by every voice (below)
//
// The reverb is one reflection effect for all voices (the listener's room has one reverb): each voice adds
// its send, sample by sample, to a shared ring (SharedReverb), and the engine mixes the effect's output once
// per block through Spatializer::processReverb(). A voice costs its direct path only, however many play, and
// a sound's tail rings on after the sound (and its voice) are gone.
//
// The engine may ask for any number of frames, so a voice collects input until a whole block is
// there and plays its output one block later (frameSize samples of latency, ~11 ms at 512 / 48 kHz).
//
// Acoustics (Acoustics below): the acoustic geometry of the world heard becomes an IPLScene: one static mesh
// for all AcousticGeometry boxes and one per triangle mesh (collision meshes of models, terrain), each rebuilt
// only when it changed (Steam Audio's materials). Every 3D sound has an IPLSource; each frame the main
// thread sets their inputs, runs the direct simulation (occlusion: volumetric or raycast,
// transmission through the materials) and hands the results to the voices. A thread of its own runs
// the reflection simulation of a source at the listener a few times a second: the room's reverb
// times (RT60 per band), which every voice's parametric reverb uses. Structural changes (the scene,
// adding / removing sources) need the simulator idle: they wait (try_lock, next frame) while the
// reflection thread runs. Without geometry there is neither occlusion nor reverb (open air).
//
// Next steps (see Documentation~): baked probes, pathing, convolution reverb with an ambisonic mixer.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>
#include <phonon.h>

#include "me/audio/Plugin.h"
#include "me/audio/SpatialEffect.h"
#include "me/audio/Spatializer.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/core/VirtualFiles.h"

namespace me {

namespace {

using namespace me::audio;
namespace fs = std::filesystem;

void IPLCALL phononLog(IPLLogLevel level, const char* message) {
    std::string text = message ? message : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    if (level == IPL_LOGLEVEL_ERROR) logError("steam audio: {}", text);
    else if (level == IPL_LOGLEVEL_WARNING) logWarn("steam audio: {}", text);
    else logDebug("steam audio: {}", text);
}

IPLVector3 ipl(Vec3 v) { return {v.x, v.y, v.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

IPLCoordinateSpace3 coordinates(Vec3 origin, Vec3 forward, Vec3 up) {
    const float len = std::sqrt(lengthSq(forward));
    const Vec3 ahead = len > 1e-6f ? forward * (1.0f / len) : Vec3{0, 0, -1};
    Vec3 right = cross(ahead, up);
    const float rl = std::sqrt(lengthSq(right));
    right = rl > 1e-6f ? right * (1.0f / rl) : Vec3{1, 0, 0};
    return {ipl(right), ipl(cross(right, ahead)), ipl(ahead), ipl(origin)};
}

class SteamAudioVoice;

// The simulation side, shared by the package and its voices (main thread unless noted).
struct Acoustics {
    // settings ("spatializer" of audio.project.json)
    bool enabled = true;
    bool volumetric = true;     // occlusion: volumetric (partly occluded sources) or raycast
    float occlusionRadius = 0.5f;
    bool reverb = true;
    float reverbGain = 0.6f;
    int reverbRays = 4096;
    int reverbBounces = 16;
    float reverbDuration = 2.0f;
    float reverbInterval = 0.25f;  // seconds between reflection simulations

    IPLContext context = nullptr;
    IPLAudioSettings audio{};
    IPLSimulator simulator = nullptr;
    IPLScene scene = nullptr;
    IPLStaticMesh mesh = nullptr;  // the boxes
    struct BuiltMesh {
        uint64_t revision = 0;
        IPLStaticMesh mesh = nullptr;
        int triangles = 0;
    };
    std::unordered_map<uint64_t, BuiltMesh> meshes;  // AcousticMesh::id -> what is in the scene
    IPLSource listenerSource = nullptr;
    int boxes = 0;
    int triangles = 0;  // of the meshes
    std::atomic<bool> hasGeometry{false};

    // structural changes vs. the reflection thread
    std::mutex simulation;
    std::vector<SteamAudioVoice*> pendingAdd;
    std::vector<IPLSource> pendingRemove;
    bool pendingGeometry = false;
    std::vector<AcousticBox> geometry;
    std::vector<AcousticMesh> geometryMeshes;
    std::set<SteamAudioVoice*> voices;  // added to the simulator

    // the reflection thread and its results (read by voices on the audio thread)
    std::thread thread;
    std::mutex wake;
    std::condition_variable cv;
    bool quit = false;
    AcousticListener listener;  // guarded by wake
    std::atomic<float> reverbTimes[3]{0.0f, 0.0f, 0.0f};
    std::atomic<bool> reverbValid{false};

    // ---- the reverb every voice shares (audio thread only)
    // Voices add their sends to `send` at `cursor + i` while a block is mixed; the engine's call to
    // processReverb() takes what was written before `cursor`, runs the effect in blocks of the frame size and
    // moves the cursor on. A voice mixed after that call in the same block is heard one block later: nothing
    // for a reverb.
    struct SharedReverb {
        IPLReflectionEffect effect = nullptr;
        IPLint32 irSize = 0;
        std::vector<float> send;      // a ring of mono samples
        uint64_t cursor = 0;          // where this block's sends begin
        uint64_t taken = 0;           // sends before here went into the effect
        std::vector<float> in, out;   // one block
        uint32_t inFill = 0;
        std::vector<float> ready;     // the effect's output waiting to be mixed (a ring)
        size_t readyRead = 0, readyCount = 0;
        uint64_t silentFrames = 0;    // since a send was last audible
        bool ringing = false;
    } shared;
    std::atomic<int> reverbVoices{0};  // statistics: voices that feed the shared reverb
};

class SteamAudioVoice final : public SpatialVoice {
public:
    SteamAudioVoice(IPLContext context, IPLHRTF hrtf, IPLAudioSettings settings, IPLHRTFInterpolation interpolation, uint32_t channels,
                    std::shared_ptr<Acoustics> acoustics)
        : context_(context), hrtf_(hrtf), settings_(settings), interpolation_(interpolation), channels_(channels == 2 ? 2u : 1u),
          acoustics_(std::move(acoustics)) {
        const size_t frame = static_cast<size_t>(settings_.frameSize);
        for (auto* b : {&in_[0], &in_[1], &mono_, &out_[0], &out_[1]}) b->assign(frame, 0.0f);
        ring_.assign(frame * 2 * 2, 0.0f);  // 2 blocks of stereo frames
        ringCount_ = frame;                 // one block of silence: the latency that lets blocks fill up

        IPLDirectEffectSettings direct{};
        direct.numChannels = static_cast<IPLint32>(channels_);
        IPLBinauralEffectSettings binaural{};
        binaural.hrtf = hrtf_;
        IPLPanningEffectSettings panning{};
        panning.speakerLayout.type = IPL_SPEAKERLAYOUTTYPE_STEREO;
        ok_ = iplDirectEffectCreate(context_, &settings_, &direct, &direct_) == IPL_STATUS_SUCCESS &&
              iplBinauralEffectCreate(context_, &settings_, &binaural, &binaural_) == IPL_STATUS_SUCCESS &&
              iplPanningEffectCreate(context_, &settings_, &panning, &panning_) == IPL_STATUS_SUCCESS;
        Acoustics* a = acoustics_.get();
        if (!ok_ || !a || !a->simulator) return;
        // a simulation source (added to the simulator by the package when it is idle)
        IPLSourceSettings ss{};
        ss.flags = IPL_SIMULATIONFLAGS_DIRECT;
        if (iplSourceCreate(a->simulator, &ss, &source_) != IPL_STATUS_SUCCESS) source_ = nullptr;
        else a->pendingAdd.push_back(this);
    }

    ~SteamAudioVoice() override {
        if (Acoustics* a = acoustics_.get()) {  // main thread
            std::erase(a->pendingAdd, this);
            if (a->voices.erase(this) && source_) a->pendingRemove.push_back(source_);  // removed when the simulator is idle
            else if (source_) iplSourceRelease(&source_);
        }
        if (direct_) iplDirectEffectRelease(&direct_);
        if (binaural_) iplBinauralEffectRelease(&binaural_);
        if (panning_) iplPanningEffectRelease(&panning_);
    }

    bool ok() const { return ok_; }
    IPLSource source() const { return source_; }

    // Main thread: where the source is for the next direct simulation.
    // how much of the direct sound the geometry takes away (Steam Audio's occlusion is what gets through)
    float occlusion() const override { return simulated_.load(std::memory_order_acquire) ? 1.0f - occlusion_.load(std::memory_order_relaxed) : 0.0f; }
    void update(const SpatialParams& p) override {
        if (!source_) return;
        const Acoustics& a = *acoustics_;
        IPLSimulationInputs in{};
        in.flags = IPL_SIMULATIONFLAGS_DIRECT;
        in.directFlags = static_cast<IPLDirectSimulationFlags>(IPL_DIRECTSIMULATIONFLAGS_OCCLUSION | IPL_DIRECTSIMULATIONFLAGS_TRANSMISSION);
        in.source = coordinates(p.source, p.sourceForward, {0, 1, 0});
        in.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
        in.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
        in.occlusionType = a.volumetric ? IPL_OCCLUSIONTYPE_VOLUMETRIC : IPL_OCCLUSIONTYPE_RAYCAST;
        in.occlusionRadius = a.occlusionRadius;
        in.numOcclusionSamples = 16;
        in.reverbScale[0] = in.reverbScale[1] = in.reverbScale[2] = 1.0f;
        in.numTransmissionRays = 4;
        iplSourceSetInputs(source_, IPL_SIMULATIONFLAGS_DIRECT, &in);
    }

    // Main thread, after a direct simulation: its results for the audio thread.
    void takeResults() {
        IPLSimulationOutputs out{};
        iplSourceGetOutputs(source_, IPL_SIMULATIONFLAGS_DIRECT, &out);
        occlusion_.store(std::clamp(out.direct.occlusion, 0.0f, 1.0f), std::memory_order_relaxed);
        for (int b = 0; b < 3; ++b) transmission_[b].store(std::clamp(out.direct.transmission[b], 0.0f, 1.0f), std::memory_order_relaxed);
        simulated_.store(true, std::memory_order_release);
    }
    void clearResults() { simulated_.store(false, std::memory_order_release); }

    void process(const SpatialParams& params, const float* in, float* out, uint32_t frames) override {
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        // the room's reverb takes the sound before the walls between it and the listener: mono, a little
        // louder than the direct sound far away (reverb fills the room). Into the ring all voices share.
        if (Acoustics* a = acoustics_.get(); a && a->shared.effect && params.reverb && params.spatialBlend > 0.0f &&
                                             a->reverbValid.load(std::memory_order_acquire)) {
            Acoustics::SharedReverb& s = a->shared;
            const float send = std::sqrt(std::max(0.0f, params.distanceGain)) * a->reverbGain * std::clamp(params.spatialBlend, 0.0f, 1.0f);
            const size_t size = s.send.size();
            const uint32_t n = static_cast<uint32_t>(std::min<size_t>(frames, size / 2));
            size_t at = static_cast<size_t>(s.cursor % size);
            if (channels_ == 2) {
                for (uint32_t i = 0; i < n; ++i) {
                    s.send[at] += send * 0.5f * (in[i * 2] + in[i * 2 + 1]);
                    if (++at == size) at = 0;
                }
            } else {
                for (uint32_t i = 0; i < n; ++i) {
                    s.send[at] += send * in[i];
                    if (++at == size) at = 0;
                }
            }
        }
        uint32_t done = 0;
        while (done < frames) {
            // take input up to the end of the block
            const uint32_t n = std::min(frames - done, frame - inFill_);
            for (uint32_t i = 0; i < n; ++i)
                for (uint32_t c = 0; c < channels_; ++c) in_[c][inFill_ + i] = in[(done + i) * channels_ + c];
            inFill_ += n;
            if (inFill_ == frame) {
                processBlock(params);
                inFill_ = 0;
            }
            // and give the same number of frames out of the ring
            for (uint32_t i = 0; i < n; ++i) {
                out[(done + i) * 2] = ring_[ringRead_ * 2];
                out[(done + i) * 2 + 1] = ring_[ringRead_ * 2 + 1];
                ringRead_ = (ringRead_ + 1) % ringFrames();
            }
            ringCount_ -= n;
            done += n;
        }
    }

private:
    size_t ringFrames() const { return ring_.size() / 2; }

    void processBlock(const SpatialParams& p) {
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        const float blend = std::clamp(p.spatialBlend, 0.0f, 1.0f);
        float* inPtr[2] = {in_[0].data(), in_[1].data()};
        float* outPtr[2] = {out_[0].data(), out_[1].data()};
        IPLAudioBuffer inBuf{static_cast<IPLint32>(channels_), static_cast<IPLint32>(frame), inPtr};
        IPLAudioBuffer outBuf{2, static_cast<IPLint32>(frame), outPtr};

        const Acoustics* a = acoustics_.get();

        // distance attenuation (the event's curve), air absorption, occlusion and transmission, in place
        IPLDirectEffectParams direct{};
        direct.flags = IPL_DIRECTEFFECTFLAGS_APPLYDISTANCEATTENUATION;
        direct.distanceAttenuation = 1.0f + (p.distanceGain - 1.0f) * blend;
        if (p.airAbsorption && blend > 0.0f) {
            IPLAirAbsorptionModel model{};
            model.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            float bands[IPL_NUM_BANDS] = {1, 1, 1};
            iplAirAbsorptionCalculate(context_, {p.source.x, p.source.y, p.source.z}, {p.listener.x, p.listener.y, p.listener.z}, &model, bands);
            for (int b = 0; b < IPL_NUM_BANDS; ++b) direct.airAbsorption[b] = 1.0f + (bands[b] - 1.0f) * blend;
            direct.flags = static_cast<IPLDirectEffectFlags>(direct.flags | IPL_DIRECTEFFECTFLAGS_APPLYAIRABSORPTION);
        }
        if (p.occlusion && a && a->hasGeometry.load(std::memory_order_relaxed) && simulated_.load(std::memory_order_acquire)) {
            direct.flags = static_cast<IPLDirectEffectFlags>(direct.flags | IPL_DIRECTEFFECTFLAGS_APPLYOCCLUSION | IPL_DIRECTEFFECTFLAGS_APPLYTRANSMISSION);
            direct.transmissionType = IPL_TRANSMISSIONTYPE_FREQDEPENDENT;
            direct.occlusion = 1.0f + (occlusion_.load(std::memory_order_relaxed) - 1.0f) * blend;
            for (int b = 0; b < IPL_NUM_BANDS; ++b) direct.transmission[b] = 1.0f + (transmission_[b].load(std::memory_order_relaxed) - 1.0f) * blend;
        }
        iplDirectEffectApply(direct_, &direct, &inBuf, &inBuf);

        const Vec3 d = directionInListenerSpace(p);
        if (p.hrtf) {
            IPLBinauralEffectParams binaural{};
            binaural.direction = {d.x, d.y, d.z};
            binaural.interpolation = interpolation_;
            binaural.spatialBlend = blend;
            binaural.hrtf = hrtf_;
            iplBinauralEffectApply(binaural_, &binaural, &inBuf, &outBuf);
        } else {
            // speakers: the panning effect takes mono; the unpanned part keeps the input's channels
            for (uint32_t i = 0; i < frame; ++i) mono_[i] = channels_ == 2 ? 0.5f * (in_[0][i] + in_[1][i]) : in_[0][i];
            float* monoPtr[1] = {mono_.data()};
            IPLAudioBuffer monoBuf{1, static_cast<IPLint32>(frame), monoPtr};
            IPLPanningEffectParams panning{};
            panning.direction = {d.x, d.y, d.z};
            iplPanningEffectApply(panning_, &panning, &monoBuf, &outBuf);
            if (blend < 1.0f)
                for (uint32_t i = 0; i < frame; ++i) {
                    out_[0][i] = out_[0][i] * blend + in_[0][i] * (1.0f - blend);
                    out_[1][i] = out_[1][i] * blend + in_[channels_ - 1][i] * (1.0f - blend);
                }
        }
        // into the ring, interleaved
        size_t write = (ringRead_ + ringCount_) % ringFrames();
        for (uint32_t i = 0; i < frame; ++i) {
            ring_[write * 2] = out_[0][i];
            ring_[write * 2 + 1] = out_[1][i];
            write = (write + 1) % ringFrames();
        }
        ringCount_ += frame;
    }

    IPLContext context_;
    IPLHRTF hrtf_;
    IPLAudioSettings settings_;
    IPLHRTFInterpolation interpolation_;
    uint32_t channels_;
    IPLDirectEffect direct_ = nullptr;
    IPLBinauralEffect binaural_ = nullptr;
    IPLPanningEffect panning_ = nullptr;
    bool ok_ = false;
    std::shared_ptr<Acoustics> acoustics_;
    IPLSource source_ = nullptr;
    std::atomic<float> occlusion_{1.0f};
    std::atomic<float> transmission_[3]{1.0f, 1.0f, 1.0f};
    std::atomic<bool> simulated_{false};
    std::vector<float> in_[2], mono_, out_[2];  // one block, deinterleaved
    uint32_t inFill_ = 0;
    std::vector<float> ring_;  // output waiting to be played, interleaved stereo
    size_t ringRead_ = 0;
    size_t ringCount_ = 0;  // frames in the ring
};

// Steam Audio's voices as the spatializer element of 3D events' chains (me/audio/SpatialEffect.h): "me.steamaudio".
std::unique_ptr<SpatialVoice> steamAudioVoice(uint32_t channels) {
    Spatializer* s = spatializer();
    return s ? s->createVoice(channels) : nullptr;
}
std::unique_ptr<AudioEffect> makeSteamAudioEffect() { return std::make_unique<SpatialVoiceEffect>(&steamAudioVoice); }
const PluginInfo kSteamAudioInfo{"me.steamaudio", "Steam Audio", "Spatial", 1, PluginKind::Effect, kPluginSpatial, spatialParams(), kSpatialParamCount,
                                 "Binaural 3D (HRTF), air absorption, occlusion through the scene's acoustic geometry and the room's reverb."};

class SteamAudioPackage final : public Package, public Spatializer {
public:
    SteamAudioPackage() {
        registerPlugin({&kSteamAudioInfo, &makeSteamAudioEffect});
        setSpatializer(this);
    }
    ~SteamAudioPackage() override {
        if (spatializer() == this) setSpatializer(nullptr);  // stops the sounds using our voices, then stop()
        unregisterPlugin("me.steamaudio");
        stop();
    }

    const char* name() const override { return "Steam Audio"; }
    const char* pluginId() const override { return "me.steamaudio"; }

    bool start(const SpatializerSetup& setup, std::string* error) override {
        stop();
        IPLContextSettings cs{};
        cs.version = STEAMAUDIO_VERSION;
        cs.logCallback = phononLog;
        cs.simdLevel = IPL_SIMDLEVEL_AVX2;
        if (iplContextCreate(&cs, &context_) != IPL_STATUS_SUCCESS) {
            if (error) *error = "iplContextCreate failed";
            context_ = nullptr;
            return false;
        }
        settings_.samplingRate = static_cast<IPLint32>(setup.sampleRate);
        settings_.frameSize = static_cast<IPLint32>(setup.frameSize);
        interpolation_ = IPL_HRTFINTERPOLATION_NEAREST;

        // settings ("spatializer" of Audio/audio.project.json)
        std::string hrtfFile = "default";
        float hrtfVolumeDb = 0.0f;
        if (setup.settings && setup.settings->is_object()) {
            const nlohmann::json& s = *setup.settings;
            hrtfFile = s.value("hrtf", hrtfFile);
            if (s.value("interpolation", std::string("nearest")) == "bilinear") interpolation_ = IPL_HRTFINTERPOLATION_BILINEAR;
            hrtfVolumeDb = s.value("hrtfVolumeDb", 0.0f);
        }
        IPLHRTFSettings hs{};
        hs.type = IPL_HRTFTYPE_DEFAULT;
        hs.volume = std::pow(10.0f, hrtfVolumeDb / 20.0f);
        hs.normType = IPL_HRTFNORMTYPE_NONE;
        std::vector<char> sofa;
        if (!hrtfFile.empty() && hrtfFile != "default") {
            fs::path file = fs::path(std::u8string(hrtfFile.begin(), hrtfFile.end()));
            if (file.is_relative()) file = fs::path(std::u8string(setup.audioDir.begin(), setup.audioDir.end())) / file;
            vfs::IStream in(file);
            sofa.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (sofa.empty()) {
                logWarn("steam audio: cannot read the HRTF {}: using the default one", file.generic_string());
            } else {
                hs.type = IPL_HRTFTYPE_SOFA;
                hs.sofaData = reinterpret_cast<const IPLuint8*>(sofa.data());
                hs.sofaDataSize = static_cast<int>(sofa.size());
            }
        }
        IPLerror r = iplHRTFCreate(context_, &settings_, &hs, &hrtf_);
        if (r != IPL_STATUS_SUCCESS && hs.type == IPL_HRTFTYPE_SOFA) {  // a broken file: the default HRTF
            logWarn("steam audio: the HRTF {} cannot be used: using the default one", hrtfFile);
            hs = IPLHRTFSettings{};
            hs.type = IPL_HRTFTYPE_DEFAULT;
            hs.volume = 1.0f;
            r = iplHRTFCreate(context_, &settings_, &hs, &hrtf_);
        }
        if (r != IPL_STATUS_SUCCESS) {
            if (error) *error = "iplHRTFCreate failed";
            stop();
            return false;
        }
        logInfo("steam audio {}.{}.{}: HRTF {}, {} interpolation", STEAMAUDIO_VERSION_MAJOR, STEAMAUDIO_VERSION_MINOR, STEAMAUDIO_VERSION_PATCH,
                hs.type == IPL_HRTFTYPE_SOFA ? hrtfFile : std::string("default"),
                interpolation_ == IPL_HRTFINTERPOLATION_BILINEAR ? "bilinear" : "nearest");
        startAcoustics(setup.settings);
        return true;
    }

    // ---- acoustics
    void startAcoustics(const nlohmann::json* settingsJson) {
        auto a = std::make_shared<Acoustics>();
        a->context = context_;
        a->audio = settings_;
        if (settingsJson && settingsJson->is_object()) {
            const nlohmann::json& s = *settingsJson;
            a->enabled = s.value("acoustics", true);
            a->volumetric = s.value("occlusion", std::string("volumetric")) != "raycast";
            a->occlusionRadius = std::clamp(s.value("occlusionRadius", a->occlusionRadius), 0.01f, 10.0f);
            a->reverb = s.value("reverb", true);
            a->reverbGain = std::clamp(s.value("reverbGain", a->reverbGain), 0.0f, 4.0f);
            a->reverbRays = std::clamp(s.value("reverbRays", a->reverbRays), 256, 32768);
            a->reverbBounces = std::clamp(s.value("reverbBounces", a->reverbBounces), 1, 64);
            a->reverbDuration = std::clamp(s.value("reverbDuration", a->reverbDuration), 0.1f, 10.0f);
        }
        if (!a->enabled) return;
        IPLSimulationSettings ss{};
        ss.flags = static_cast<IPLSimulationFlags>(IPL_SIMULATIONFLAGS_DIRECT | (a->reverb ? IPL_SIMULATIONFLAGS_REFLECTIONS : 0));
        ss.sceneType = IPL_SCENETYPE_DEFAULT;
        ss.reflectionType = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
        ss.maxNumOcclusionSamples = 16;
        ss.maxNumRays = a->reverbRays;
        ss.numDiffuseSamples = 32;
        ss.maxDuration = a->reverbDuration;
        ss.maxOrder = 1;
        ss.maxNumSources = 512;
        ss.numThreads = 2;
        ss.samplingRate = settings_.samplingRate;
        ss.frameSize = settings_.frameSize;
        if (iplSimulatorCreate(context_, &ss, &a->simulator) != IPL_STATUS_SUCCESS) {
            logWarn("steam audio: the acoustic simulation cannot start: no occlusion or reverb");
            return;
        }
        if (a->reverb) {
            IPLSourceSettings ls{};
            ls.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            if (iplSourceCreate(a->simulator, &ls, &a->listenerSource) == IPL_STATUS_SUCCESS) {
                iplSourceAdd(a->listenerSource, a->simulator);
                iplSimulatorCommit(a->simulator);
                a->thread = std::thread([raw = a.get()] { reflectionThread(*raw); });
                // the one reverb of the listener's room
                Acoustics::SharedReverb& s = a->shared;
                s.irSize = static_cast<IPLint32>(a->reverbDuration * static_cast<float>(settings_.samplingRate));
                IPLReflectionEffectSettings rs{};
                rs.type = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                rs.irSize = s.irSize;
                rs.numChannels = 1;
                if (iplReflectionEffectCreate(context_, &settings_, &rs, &s.effect) == IPL_STATUS_SUCCESS) {
                    const size_t frame = static_cast<size_t>(settings_.frameSize);
                    s.send.assign(std::max<size_t>(frame * 16, 16384), 0.0f);
                    s.in.assign(frame, 0.0f);
                    s.out.assign(frame, 0.0f);
                    s.ready.assign(std::max<size_t>(frame * 16, 16384), 0.0f);
                } else {
                    s.effect = nullptr;
                }
            } else {
                a->listenerSource = nullptr;
                a->reverb = false;
            }
        }
        acoustics_ = std::move(a);
    }

    void stopAcoustics() {
        std::shared_ptr<Acoustics> a = std::move(acoustics_);
        if (!a) return;
        {
            std::lock_guard lock(a->wake);
            a->quit = true;
        }
        a->cv.notify_all();
        if (a->thread.joinable()) a->thread.join();
        // the engine destroyed every voice before stop(): only their sources wait for removal
        for (IPLSource s : a->pendingRemove) {
            iplSourceRemove(s, a->simulator);
            iplSourceRelease(&s);
        }
        a->pendingRemove.clear();
        if (a->shared.effect) iplReflectionEffectRelease(&a->shared.effect);  // the engine took its reverb node away before stop()
        if (a->listenerSource) iplSourceRelease(&a->listenerSource);
        for (auto& [id, built] : a->meshes)
            if (built.mesh) iplStaticMeshRelease(&built.mesh);
        a->meshes.clear();
        if (a->mesh) iplStaticMeshRelease(&a->mesh);
        if (a->scene) iplSceneRelease(&a->scene);
        if (a->simulator) iplSimulatorRelease(&a->simulator);
    }

    // The reverb of where the listener is: a reflection simulation of a source at the listener, a
    // few times a second, on this thread.
    static void reflectionThread(Acoustics& a) {
        std::unique_lock wakeLock(a.wake);
        while (!a.quit) {
            a.cv.wait_for(wakeLock, std::chrono::milliseconds(static_cast<int>(a.reverbInterval * 1000.0f)));
            if (a.quit) break;
            const AcousticListener l = a.listener;
            wakeLock.unlock();
            {
                std::lock_guard sim(a.simulation);
                if (a.hasGeometry.load()) {
                    IPLSimulationSharedInputs shared{};
                    shared.listener = coordinates(l.position, l.forward, l.up);
                    shared.numRays = a.reverbRays;
                    shared.numBounces = a.reverbBounces;
                    shared.duration = a.reverbDuration;
                    shared.order = 1;
                    shared.irradianceMinDistance = 1.0f;
                    iplSimulatorSetSharedInputs(a.simulator, IPL_SIMULATIONFLAGS_REFLECTIONS, &shared);
                    IPLSimulationInputs in{};
                    in.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
                    in.source = shared.listener;
                    in.reverbScale[0] = in.reverbScale[1] = in.reverbScale[2] = 1.0f;
                    iplSourceSetInputs(a.listenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &in);
                    iplSimulatorRunReflections(a.simulator);
                    IPLSimulationOutputs out{};
                    iplSourceGetOutputs(a.listenerSource, IPL_SIMULATIONFLAGS_REFLECTIONS, &out);
                    float longest = 0.0f;
                    for (int b = 0; b < 3; ++b) {
                        const float t = std::clamp(out.reflections.reverbTimes[b], 0.0f, a.reverbDuration);
                        a.reverbTimes[b].store(t, std::memory_order_relaxed);
                        longest = std::max(longest, t);
                    }
                    a.reverbValid.store(longest > 0.01f, std::memory_order_release);
                } else {
                    a.reverbValid.store(false, std::memory_order_release);
                }
            }
            wakeLock.lock();
        }
    }

    static std::vector<IPLMaterial> materials() {
        std::vector<IPLMaterial> out;
        for (uint32_t i = 0; i < acousticMaterialCount(); ++i) {
            const AcousticMaterial& m = acousticMaterial(i);
            out.push_back({{m.absorption[0], m.absorption[1], m.absorption[2]}, m.scattering, {m.transmission[0], m.transmission[1], m.transmission[2]}});
        }
        return out;
    }

    // The scene after a change of the geometry (the simulator must be idle): the boxes' mesh is made again, and
    // of the triangle meshes only those that are new or changed.
    void applyGeometry(Acoustics& a) {
        if (!a.scene) {
            IPLSceneSettings sc{};
            sc.type = IPL_SCENETYPE_DEFAULT;
            if (iplSceneCreate(a.context, &sc, &a.scene) != IPL_STATUS_SUCCESS) {
                a.scene = nullptr;
                return;
            }
            iplSimulatorSetScene(a.simulator, a.scene);
        }
        const std::vector<IPLMaterial> mats = materials();
        // ---- boxes
        if (a.mesh) {
            iplStaticMeshRemove(a.mesh, a.scene);
            iplStaticMeshRelease(&a.mesh);
        }
        a.boxes = static_cast<int>(a.geometry.size());
        if (!a.geometry.empty()) {
            std::vector<IPLVector3> vertices;
            std::vector<IPLTriangle> triangles;
            std::vector<IPLint32> materialIndices;
            // the 12 triangles of each box, wound outwards
            static const int kFaces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
            for (const AcousticBox& b : a.geometry) {
                const IPLint32 base = static_cast<IPLint32>(vertices.size());
                for (int c = 0; c < 8; ++c) {
                    const float sx = (c & 1) ? 1.0f : -1.0f, sy = (c & 2) ? 1.0f : -1.0f, sz = (c & 4) ? 1.0f : -1.0f;
                    vertices.push_back(ipl(b.center + b.axes[0] * sx + b.axes[1] * sy + b.axes[2] * sz));
                }
                const IPLint32 material = static_cast<IPLint32>(b.material < acousticMaterialCount() ? b.material : 0);
                for (const auto& f : kFaces) {
                    triangles.push_back({{base + f[0], base + f[1], base + f[2]}});
                    triangles.push_back({{base + f[0], base + f[2], base + f[3]}});
                    materialIndices.push_back(material);
                    materialIndices.push_back(material);
                }
            }
            IPLStaticMeshSettings ms{};
            ms.numVertices = static_cast<IPLint32>(vertices.size());
            ms.numTriangles = static_cast<IPLint32>(triangles.size());
            ms.numMaterials = static_cast<IPLint32>(mats.size());
            ms.vertices = vertices.data();
            ms.triangles = triangles.data();
            ms.materialIndices = materialIndices.data();
            ms.materials = const_cast<IPLMaterial*>(mats.data());
            if (iplStaticMeshCreate(a.scene, &ms, &a.mesh) == IPL_STATUS_SUCCESS) iplStaticMeshAdd(a.mesh, a.scene);
            else a.mesh = nullptr;
        }
        // ---- triangle meshes: gone ones leave, new and changed ones are built
        std::set<uint64_t> wanted;
        for (const AcousticMesh& m : a.geometryMeshes) wanted.insert(m.id);
        for (auto it = a.meshes.begin(); it != a.meshes.end();) {
            if (wanted.count(it->first)) {
                ++it;
                continue;
            }
            if (it->second.mesh) {
                iplStaticMeshRemove(it->second.mesh, a.scene);
                iplStaticMeshRelease(&it->second.mesh);
            }
            it = a.meshes.erase(it);
        }
        for (const AcousticMesh& m : a.geometryMeshes) {
            Acoustics::BuiltMesh& built = a.meshes[m.id];
            if (built.mesh && built.revision == m.revision) continue;
            if (built.mesh) {
                iplStaticMeshRemove(built.mesh, a.scene);
                iplStaticMeshRelease(&built.mesh);
            }
            built.revision = m.revision;
            built.triangles = 0;
            const size_t count = m.indices.size() / 3;
            if (count == 0 || m.vertices.empty()) continue;
            std::vector<IPLVector3> vertices;
            vertices.reserve(m.vertices.size());
            for (const Vec3& v : m.vertices) vertices.push_back(ipl(v));
            std::vector<IPLTriangle> triangles;
            triangles.reserve(count);
            const auto limit = static_cast<uint32_t>(m.vertices.size());
            for (size_t i = 0; i < count; ++i) {
                const uint32_t i0 = m.indices[i * 3], i1 = m.indices[i * 3 + 1], i2 = m.indices[i * 3 + 2];
                if (i0 >= limit || i1 >= limit || i2 >= limit) continue;
                triangles.push_back({{static_cast<IPLint32>(i0), static_cast<IPLint32>(i1), static_cast<IPLint32>(i2)}});
            }
            if (triangles.empty()) continue;
            std::vector<IPLint32> materialIndices(triangles.size(), static_cast<IPLint32>(m.material < acousticMaterialCount() ? m.material : 0));
            IPLStaticMeshSettings ms{};
            ms.numVertices = static_cast<IPLint32>(vertices.size());
            ms.numTriangles = static_cast<IPLint32>(triangles.size());
            ms.numMaterials = static_cast<IPLint32>(mats.size());
            ms.vertices = vertices.data();
            ms.triangles = triangles.data();
            ms.materialIndices = materialIndices.data();
            ms.materials = const_cast<IPLMaterial*>(mats.data());
            if (iplStaticMeshCreate(a.scene, &ms, &built.mesh) == IPL_STATUS_SUCCESS) {
                iplStaticMeshAdd(built.mesh, a.scene);
                built.triangles = static_cast<int>(triangles.size());
            } else {
                built.mesh = nullptr;
            }
        }
        a.triangles = 0;
        bool any = a.mesh != nullptr;
        for (const auto& [id, built] : a.meshes) {
            a.triangles += built.triangles;
            any = any || built.mesh;
        }
        iplSceneCommit(a.scene);
        a.hasGeometry.store(any);
        if (!any) {
            a.reverbValid.store(false);
            for (SteamAudioVoice* v : a.voices) v->clearResults();
        }
    }

    void setGeometry(const std::vector<AcousticBox>& boxes) override { setGeometry(boxes, {}); }

    void setGeometry(const std::vector<AcousticBox>& boxes, const std::vector<AcousticMesh>& meshes) override {
        if (!acoustics_) return;
        acoustics_->geometry = boxes;
        acoustics_->geometryMeshes = meshes;
        acoustics_->pendingGeometry = true;
    }

    // Audio thread, once per block: what the voices sent since the last call goes through the one reflection
    // effect; its output, a block of the frame size at a time, is handed out as it is asked for.
    bool processReverb(float* out, uint32_t frames) override {
        Acoustics* a = acoustics_.get();
        if (!a || !a->shared.effect) return false;
        Acoustics::SharedReverb& s = a->shared;
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
        const size_t sendSize = s.send.size(), readySize = s.ready.size();
        // sends written before the cursor are complete: into the effect, block by block
        if (s.cursor - s.taken > sendSize) s.taken = s.cursor - sendSize;  // never read (a stall): dropped
        while (s.taken < s.cursor) {
            const size_t at = static_cast<size_t>(s.taken % sendSize);
            const float v = s.send[at];
            s.send[at] = 0.0f;
            ++s.taken;
            s.silentFrames = std::fabs(v) > 1e-5f ? 0 : s.silentFrames + 1;
            s.in[s.inFill++] = v;
            if (s.inFill < frame) continue;
            s.inFill = 0;
            // a silent room is not computed: after its tail (the reverb's length) nothing more comes out
            const bool active = s.silentFrames < static_cast<uint64_t>(s.irSize) + frame * 2;
            if (active) {
                IPLReflectionEffectParams rp{};
                rp.type = IPL_REFLECTIONEFFECTTYPE_PARAMETRIC;
                for (int b = 0; b < IPL_NUM_BANDS; ++b) rp.reverbTimes[b] = a->reverbTimes[b].load(std::memory_order_relaxed);
                rp.numChannels = 1;
                rp.irSize = s.irSize;
                float* rin[1] = {s.in.data()};
                float* rout[1] = {s.out.data()};
                IPLAudioBuffer rinBuf{1, static_cast<IPLint32>(frame), rin};
                IPLAudioBuffer routBuf{1, static_cast<IPLint32>(frame), rout};
                iplReflectionEffectApply(s.effect, &rp, &rinBuf, &routBuf, nullptr);
            } else {
                std::fill(s.out.begin(), s.out.end(), 0.0f);
            }
            s.ringing = active;
            if (s.readyCount + frame > readySize) {  // nobody takes the output (cannot happen while the engine mixes)
                s.readyRead = 0;
                s.readyCount = 0;
            }
            size_t write = (s.readyRead + s.readyCount) % readySize;
            for (uint32_t i = 0; i < frame; ++i) {
                s.ready[write] = s.out[i];
                if (++write == readySize) write = 0;
            }
            s.readyCount += frame;
        }
        s.cursor += frames;  // this block's sends begin here
        if (!s.ringing && s.readyCount == 0) return false;
        for (uint32_t i = 0; i < frames; ++i) {
            float v = 0.0f;
            if (s.readyCount > 0) {
                v = s.ready[s.readyRead];
                if (++s.readyRead == readySize) s.readyRead = 0;
                --s.readyCount;
            }
            out[i * 2] = v;
            out[i * 2 + 1] = v;
        }
        return true;
    }

    void update(const AcousticListener& listener) override {
        Acoustics* a = acoustics_.get();
        if (!a) return;
        // structural changes when the reflection thread is not simulating (else next frame)
        if ((a->pendingGeometry || !a->pendingAdd.empty() || !a->pendingRemove.empty()) && a->simulation.try_lock()) {
            if (a->pendingGeometry) applyGeometry(*a);
            for (IPLSource s : a->pendingRemove) {
                iplSourceRemove(s, a->simulator);
                iplSourceRelease(&s);
            }
            for (SteamAudioVoice* v : a->pendingAdd) {
                iplSourceAdd(v->source(), a->simulator);
                a->voices.insert(v);
            }
            a->pendingRemove.clear();
            a->pendingAdd.clear();
            a->pendingGeometry = false;
            iplSimulatorCommit(a->simulator);
            a->simulation.unlock();
        }
        {
            std::lock_guard lock(a->wake);
            a->listener = listener;
        }
        if (!a->hasGeometry.load() || a->voices.empty()) return;
        // occlusion and transmission of every sound (cheap enough for the main thread)
        IPLSimulationSharedInputs shared{};
        shared.listener = coordinates(listener.position, listener.forward, listener.up);
        shared.numRays = a->reverbRays;
        shared.numBounces = a->reverbBounces;
        shared.duration = a->reverbDuration;
        shared.order = 1;
        shared.irradianceMinDistance = 1.0f;
        iplSimulatorSetSharedInputs(a->simulator, IPL_SIMULATIONFLAGS_DIRECT, &shared);
        iplSimulatorRunDirect(a->simulator);
        for (SteamAudioVoice* v : a->voices) v->takeResults();
    }

    std::string status() const override {
        const Acoustics* a = acoustics_.get();
        if (!a || !a->simulator) return "acoustics off";
        if (!a->hasGeometry.load()) return "no acoustic geometry (open air)";
        std::string s = std::to_string(a->boxes) + (a->boxes == 1 ? " box" : " boxes");
        if (!a->meshes.empty()) s += ", " + std::to_string(a->meshes.size()) + (a->meshes.size() == 1 ? " mesh (" : " meshes (") + std::to_string(a->triangles) + " triangles)";
        if (a->reverbValid.load()) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), ", reverb %.2f / %.2f / %.2f s", a->reverbTimes[0].load(), a->reverbTimes[1].load(), a->reverbTimes[2].load());
            s += buf;
        } else if (a->reverb) {
            s += ", no reverb here";
        }
        return s;
    }

    void stop() override {
        stopAcoustics();
        if (hrtf_) iplHRTFRelease(&hrtf_);
        if (context_) iplContextRelease(&context_);
        hrtf_ = nullptr;
        context_ = nullptr;
    }

    std::unique_ptr<SpatialVoice> createVoice(uint32_t inputChannels) override {
        if (!context_ || !hrtf_) return nullptr;
        auto voice = std::make_unique<SteamAudioVoice>(context_, hrtf_, settings_, interpolation_, inputChannels, acoustics_);
        if (!voice->ok()) return nullptr;
        return voice;
    }

private:
    IPLContext context_ = nullptr;
    IPLHRTF hrtf_ = nullptr;
    IPLAudioSettings settings_{};
    IPLHRTFInterpolation interpolation_ = IPL_HRTFINTERPOLATION_NEAREST;
    std::shared_ptr<Acoustics> acoustics_;
};

}  // namespace

std::unique_ptr<Package> createSteamAudioPackage() { return std::make_unique<SteamAudioPackage>(); }

}  // namespace me
