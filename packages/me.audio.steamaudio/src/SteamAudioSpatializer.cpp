// Package me.audio.steamaudio: Steam Audio (phonon) as the spatializer of package me.audio.
//
// One IPLContext and one HRTF for the process (created when the audio engine starts), and per 3D
// sound a voice with Steam Audio's effects, run on the audio thread in blocks of the engine's
// frameSize:
//
//   input (1-2 ch) -> direct effect (distance attenuation, air absorption)
//                  -> binaural effect (HRTF, headphones)      -> stereo
//                     or panning effect (speakers, mono in)  -> stereo
//
// The engine may ask for any number of frames, so a voice collects input until a whole block is
// there and plays its output one block later (frameSize samples of latency, ~11 ms at 512 / 48 kHz).
//
// Next steps of the integration (see Documentation~): occlusion and transmission against the scene's
// geometry (IPLScene + IPLSimulator::runDirect), reflections / reverb (runReflections on a thread of
// its own), pathing and baked probes.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

#include <nlohmann/json.hpp>
#include <phonon.h>

#include "me/audio/Spatializer.h"
#include "me/core/Log.h"
#include "me/packages/Package.h"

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

class SteamAudioVoice final : public SpatialVoice {
public:
    SteamAudioVoice(IPLContext context, IPLHRTF hrtf, IPLAudioSettings settings, IPLHRTFInterpolation interpolation, uint32_t channels)
        : context_(context), hrtf_(hrtf), settings_(settings), interpolation_(interpolation), channels_(channels == 2 ? 2u : 1u) {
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
    }

    ~SteamAudioVoice() override {
        if (direct_) iplDirectEffectRelease(&direct_);
        if (binaural_) iplBinauralEffectRelease(&binaural_);
        if (panning_) iplPanningEffectRelease(&panning_);
    }

    bool ok() const { return ok_; }

    void process(const SpatialParams& params, const float* in, float* out, uint32_t frames) override {
        const uint32_t frame = static_cast<uint32_t>(settings_.frameSize);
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

        // distance attenuation (the event's curve) and air absorption, in place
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
    std::vector<float> in_[2], mono_, out_[2];  // one block, deinterleaved
    uint32_t inFill_ = 0;
    std::vector<float> ring_;  // output waiting to be played, interleaved stereo
    size_t ringRead_ = 0;
    size_t ringCount_ = 0;  // frames in the ring
};

class SteamAudioPackage final : public Package, public Spatializer {
public:
    SteamAudioPackage() { setSpatializer(this); }
    ~SteamAudioPackage() override {
        if (spatializer() == this) setSpatializer(nullptr);  // stops the sounds using our voices, then stop()
        stop();
    }

    const char* name() const override { return "Steam Audio"; }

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
            std::ifstream in(file, std::ios::binary);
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
        return true;
    }

    void stop() override {
        if (hrtf_) iplHRTFRelease(&hrtf_);
        if (context_) iplContextRelease(&context_);
        hrtf_ = nullptr;
        context_ = nullptr;
    }

    std::unique_ptr<SpatialVoice> createVoice(uint32_t inputChannels) override {
        if (!context_ || !hrtf_) return nullptr;
        auto voice = std::make_unique<SteamAudioVoice>(context_, hrtf_, settings_, interpolation_, inputChannels);
        if (!voice->ok()) return nullptr;
        return voice;
    }

private:
    IPLContext context_ = nullptr;
    IPLHRTF hrtf_ = nullptr;
    IPLAudioSettings settings_{};
    IPLHRTFInterpolation interpolation_ = IPL_HRTFINTERPOLATION_NEAREST;
};

}  // namespace

std::unique_ptr<Package> createSteamAudioPackage() { return std::make_unique<SteamAudioPackage>(); }

}  // namespace me
