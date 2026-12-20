// An instrument of a project package: a bell (two sines a little out of tune, a bright strike that fades faster
// than the body), eight voices. An instrument is an AudioEffect of kind Instrument: process() gets the block's notes
// (ProcessContext::notes, with the frame inside the block each happens at) and writes its output; it has no input.
// In the Audio Designer it is in the instrument list of an instrument track (Add track > Instrument track), plays
// note clips from the piano roll and the step sequencer, and its parameters are knobs, automation and modulation
// targets like an effect's.
#include <cmath>
#include <memory>

#include "me/audio/Plugin.h"

namespace {

using namespace me::audio;

class BellInstrument final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override { rate_ = static_cast<float>(sampleRate); }
    void reset() override {
        for (Voice& v : voices_) v = Voice{};
    }

    void process(const ProcessContext& c) override {
        const float decay = c.params[0].end;              // seconds for the body to fall by 60 dB
        const float bright = c.params[1].end;             // how loud the strike is
        const float gain = std::pow(10.0f, c.params[2].end / 20.0f);
        const float bodyStep = std::pow(0.001f, 1.0f / (decay * rate_));
        const float strikeStep = std::pow(0.001f, 1.0f / (decay * 0.15f * rate_));
        const float releaseStep = std::pow(0.001f, 1.0f / (0.08f * rate_));  // a note-off damps it in 80 ms
        for (uint32_t ch = 0; ch < c.outChannels; ++ch)
            for (uint32_t i = 0; i < c.frames; ++i) c.out[ch][i] = 0.0f;
        uint32_t next = 0;  // the next note of the block
        for (uint32_t i = 0; i < c.frames; ++i) {
            while (next < c.noteCount && c.notes[next].offset <= i) noteEvent(c.notes[next++]);
            float s = 0.0f;
            for (Voice& v : voices_) {
                if (!v.on) continue;
                s += v.level * (v.body * std::sin(v.phase1) + bright * v.strike * std::sin(v.phase2));
                v.phase1 += v.step1;
                v.phase2 += v.step2;
                if (v.phase1 > 6.2831853f) v.phase1 -= 6.2831853f;
                if (v.phase2 > 6.2831853f) v.phase2 -= 6.2831853f;
                v.body *= v.released ? releaseStep : bodyStep;
                v.strike *= v.released ? releaseStep : strikeStep;
                if (v.body < 1e-5f && v.strike < 1e-5f) v.on = false;
            }
            for (uint32_t ch = 0; ch < c.outChannels; ++ch) c.out[ch][i] = s * gain;
        }
    }

    // a tail: voices ring after their notes end
    uint32_t tailFrames() const override { return static_cast<uint32_t>(rate_ * 4.0f); }
    float readout(int index) const override {  // 0: voices sounding (the Audio Profiler shows it)
        if (index != 0) return 0.0f;
        int n = 0;
        for (const Voice& v : voices_) n += v.on ? 1 : 0;
        return static_cast<float>(n);
    }

private:
    struct Voice {
        bool on = false, released = false;
        int key = 0;
        float level = 0.0f, body = 0.0f, strike = 0.0f;
        float phase1 = 0.0f, phase2 = 0.0f, step1 = 0.0f, step2 = 0.0f;
    };

    void noteEvent(const NoteEvent& n) {
        if (n.velocity == 0) {  // note off: damp that key's voices
            for (Voice& v : voices_)
                if (v.on && v.key == n.key) v.released = true;
            return;
        }
        // a free voice, or the quietest one
        Voice* best = &voices_[0];
        for (Voice& v : voices_) {
            if (!v.on) {
                best = &v;
                break;
            }
            if (v.body < best->body) best = &v;
        }
        const float hz = 440.0f * std::pow(2.0f, (static_cast<float>(n.key) - 69.0f) / 12.0f);
        *best = Voice{};
        best->on = true;
        best->key = n.key;
        best->level = 0.25f * static_cast<float>(n.velocity) / 127.0f;
        best->body = 1.0f;
        best->strike = 1.0f;
        best->step1 = 6.2831853f * hz / rate_;
        best->step2 = 6.2831853f * hz * 2.76f / rate_;  // an inharmonic partial: what makes it a bell
    }

    float rate_ = 48000.0f;
    Voice voices_[8];
};

const ParamInfo kParams[] = {
    {"decay", "Decay", "s", 0.2f, 8.0f, 2.5f, ParamScale::Log},
    {"strike", "Strike", "%", 0.0f, 1.0f, 0.5f},
    {"gain", "Gain", "dB", -24.0f, 12.0f, 0.0f, ParamScale::Decibel},
};

const PluginInfo kInfo{"com.example.bell", "Example Bell", "Instrument", 1, PluginKind::Instrument, kPluginHasTail, kParams, 3,
                       "Two sines out of tune with a bright strike: the example of a project's own instrument."};

std::unique_ptr<AudioEffect> createBell() { return std::make_unique<BellInstrument>(); }

}  // namespace

// Registered by the package (GainPackage.cpp) next to the effect.
void registerBell() { registerPlugin({&kInfo, &createBell}); }
void unregisterBell() { unregisterPlugin("com.example.bell"); }
