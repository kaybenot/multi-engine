// An audio effect of a project package: a volume knob and a soft clipper ("drive"), and next to it an instrument
// (BellInstrument.cpp). The package registers them with me.audio when the package loads and takes them away when it
// unloads; me.audio does the rest (the effect is in the
// editor's list of effects, its panel is made from its parameters, it can be automated, it is saved with events and
// the mixer, and an event that uses it opens even when this package is off).
#include <cmath>
#include <memory>

#include "me/audio/Plugin.h"
#include "me/packages/Package.h"

namespace {

using namespace me::audio;

class GainEffect final : public AudioEffect {
public:
    // The control thread, before any sound: nothing to allocate here.
    void prepare(uint32_t, uint32_t, uint32_t) override {}
    void reset() override {}

    // The audio thread: no allocation, no lock, no logging. Parameters come as ramps over the block
    // (context.param(i, frame) gives the value at a frame), so turning a knob never clicks.
    void process(const ProcessContext& c) override {
        const bool soft = c.params[1].end > 0.0f;
        for (uint32_t ch = 0; ch < c.channels; ++ch) {
            const float* in = c.in[ch];
            float* out = c.out[ch];
            for (uint32_t i = 0; i < c.frames; ++i) {
                const float gain = std::pow(10.0f, c.param(0, i) / 20.0f);
                float x = in[i] * gain;
                if (soft) {  // soft clipping: drive pushes it into tanh, then back to about the same level
                    const float drive = 1.0f + c.param(1, i) * 9.0f;
                    x = std::tanh(x * drive) / std::tanh(drive);
                }
                out[i] = x;
            }
        }
    }
};

const ParamInfo kParams[] = {
    {"gain", "Gain", "dB", -48.0f, 24.0f, 0.0f, ParamScale::Decibel},
    {"drive", "Drive", "%", 0.0f, 1.0f, 0.0f},
};

const PluginInfo kInfo{"com.example.gain", "Example Gain", "Utility", 1, PluginKind::Effect, 0, kParams, 2,
                       "A volume knob with a soft clipper: the example of a project's own effect."};

std::unique_ptr<AudioEffect> createGain() { return std::make_unique<GainEffect>(); }

}  // namespace

void registerBell();  // BellInstrument.cpp
void unregisterBell();

namespace {

class AudioGainPackage final : public me::Package {
public:
    AudioGainPackage() {
        registerPlugin({&kInfo, &createGain});
        registerBell();
    }
    ~AudioGainPackage() override {
        unregisterPlugin("com.example.gain");
        unregisterBell();
    }
};

}  // namespace

namespace me {
std::unique_ptr<Package> createAudioGainPackage() { return std::make_unique<AudioGainPackage>(); }
}  // namespace me
