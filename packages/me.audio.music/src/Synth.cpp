// me.synth: a subtractive synthesizer as an instrument plugin (me/audio/Plugin.h). Per voice: two oscillators
// (saw, square, triangle, sine; band-limited with PolyBLEP), a sub oscillator one octave down, noise, unison
// voices spread in stereo, a resonant state-variable filter with its own envelope and key tracking, an amplitude
// envelope, glide; one LFO for pitch, cutoff and level; mono or polyphonic with a voice limit. A voice that is
// taken for a new note fades out over 5 ms in a spare slot, so stealing never clicks.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "me/audio/music/Instruments.h"

namespace me::audio {

namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr int kMaxUnison = 7;
constexpr int kSpareVoices = 8;  // fading out after being stolen

const char* const kShapes[] = {"Saw", "Square", "Triangle", "Sine"};
const char* const kModes[] = {"Low-pass", "High-pass", "Band-pass"};
const char* const kLfoShapes[] = {"Sine", "Triangle", "Square", "Random steps"};

enum P : int {
    Osc1Shape, Osc2Shape, Osc2Semitones, Osc2Detune, OscMix, PulseWidth, Sub, Noise,
    Unison, UnisonDetune, UnisonSpread,
    Mode, Cutoff, Resonance, FilterEnv, KeyTrack,
    AmpAttack, AmpDecay, AmpSustain, AmpRelease,
    FiltAttack, FiltDecay, FiltSustain, FiltRelease,
    LfoShape, LfoRate, LfoPitch, LfoCutoff, LfoAmp,
    Glide, Mono, Voices, Velocity, Gain, Count
};

const ParamInfo kParams[] = {
    {"osc1", "Shape 1", "", 0, 3, 0, ParamScale::Linear, ParamType::Choice, kShapes, 4, false, 0.02f, "Oscillators"},
    {"osc2", "Shape 2", "", 0, 3, 1, ParamScale::Linear, ParamType::Choice, kShapes, 4, false, 0.02f, "Oscillators"},
    {"osc2Semitones", "Tune 2", "st", -24, 24, 0, ParamScale::Linear, ParamType::Integer, nullptr, 0, true, 0.02f, "Oscillators"},
    {"osc2Detune", "Detune 2", "ct", -50, 50, 7, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Oscillators"},
    {"mix", "Mix", "%", 0, 1, 0.5f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Oscillators"},
    {"pulseWidth", "Pulse width", "%", 0.05f, 0.95f, 0.5f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Oscillators"},
    {"sub", "Sub", "%", 0, 1, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Oscillators"},
    {"noise", "Noise", "%", 0, 1, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Oscillators"},
    {"unison", "Unison", "", 1, kMaxUnison, 1, ParamScale::Linear, ParamType::Integer, nullptr, 0, false, 0.02f, "Unison"},
    {"unisonDetune", "Spread (pitch)", "ct", 0, 50, 12, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Unison"},
    {"unisonSpread", "Spread (stereo)", "%", 0, 1, 0.6f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Unison"},
    {"mode", "Mode", "", 0, 2, 0, ParamScale::Linear, ParamType::Choice, kModes, 3, false, 0.02f, "Filter"},
    {"cutoff", "Cutoff", "Hz", 20, 20000, 6000, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"resonance", "Resonance", "%", 0, 1, 0.2f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"filterEnv", "Envelope", "oct", -6, 6, 2, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"keyTrack", "Key tracking", "%", 0, 1, 0.5f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"ampAttack", "Attack", "s", 0.001f, 10, 0.005f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Amplitude"},
    {"ampDecay", "Decay", "s", 0.001f, 10, 0.3f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Amplitude"},
    {"ampSustain", "Sustain", "%", 0, 1, 0.7f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Amplitude"},
    {"ampRelease", "Release", "s", 0.001f, 10, 0.25f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Amplitude"},
    {"filtAttack", "Attack", "s", 0.001f, 10, 0.005f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Filter envelope"},
    {"filtDecay", "Decay", "s", 0.001f, 10, 0.4f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Filter envelope"},
    {"filtSustain", "Sustain", "%", 0, 1, 0.2f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Filter envelope"},
    {"filtRelease", "Release", "s", 0.001f, 10, 0.3f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Filter envelope"},
    {"lfoShape", "Shape", "", 0, 3, 0, ParamScale::Linear, ParamType::Choice, kLfoShapes, 4, false, 0.02f, "LFO"},
    {"lfoRate", "Rate", "Hz", 0.05f, 30, 5, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "LFO"},
    {"lfoPitch", "To pitch", "st", 0, 2, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "LFO"},
    {"lfoCutoff", "To cutoff", "oct", 0, 4, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "LFO"},
    {"lfoAmp", "To level", "%", 0, 1, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "LFO"},
    {"glide", "Glide", "s", 0, 2, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Voices"},
    {"mono", "Mono", "", 0, 1, 0, ParamScale::Linear, ParamType::Toggle, nullptr, 0, false, 0.02f, "Voices"},
    {"voices", "Voices", "", 1, 32, 8, ParamScale::Linear, ParamType::Integer, nullptr, 0, false, 0.02f, "Voices"},
    {"velocity", "Velocity", "%", 0, 1, 0.6f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Voices"},
    {"gain", "Gain", "dB", -40, 12, -6, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Voices"},
};
static_assert(sizeof(kParams) / sizeof(kParams[0]) == P::Count);

#define ME_SYNTH_PRESET(name, ...) const PresetValue name[] = {__VA_ARGS__}
ME_SYNTH_PRESET(pBass, {"osc1", 0}, {"osc2", 1}, {"osc2Semitones", -12}, {"sub", 0.5f}, {"cutoff", 600}, {"resonance", 0.3f}, {"filterEnv", 3}, {"filtDecay", 0.25f},
                {"filtSustain", 0.1f}, {"ampSustain", 0.9f}, {"ampRelease", 0.08f}, {"mono", 1}, {"glide", 0.03f});
ME_SYNTH_PRESET(pPad, {"osc1", 0}, {"osc2", 0}, {"osc2Detune", 12}, {"unison", 5}, {"unisonDetune", 18}, {"cutoff", 2500}, {"filterEnv", 1}, {"ampAttack", 0.6f},
                {"ampRelease", 1.5f}, {"ampSustain", 0.8f}, {"lfoCutoff", 0.4f}, {"lfoRate", 0.3f});
ME_SYNTH_PRESET(pLead, {"osc1", 1}, {"osc2", 0}, {"osc2Detune", 9}, {"cutoff", 3500}, {"resonance", 0.4f}, {"filterEnv", 2}, {"mono", 1}, {"glide", 0.06f},
                {"lfoPitch", 0.15f}, {"lfoRate", 5.5f});
ME_SYNTH_PRESET(pPluck, {"osc1", 0}, {"osc2", 1}, {"cutoff", 900}, {"resonance", 0.25f}, {"filterEnv", 4}, {"filtDecay", 0.18f}, {"filtSustain", 0}, {"ampDecay", 0.35f},
                {"ampSustain", 0}, {"ampRelease", 0.2f});
ME_SYNTH_PRESET(pKeys, {"osc1", 2}, {"osc2", 3}, {"osc2Semitones", 12}, {"mix", 0.3f}, {"cutoff", 4000}, {"filterEnv", 1}, {"ampDecay", 1.2f}, {"ampSustain", 0.3f},
                {"ampRelease", 0.4f}, {"velocity", 0.8f});
ME_SYNTH_PRESET(pSine, {"osc1", 3}, {"mix", 0}, {"cutoff", 20000}, {"filterEnv", 0}, {"resonance", 0}, {"velocity", 0});
const PluginPreset kPresets[] = {
    {"Bass", pBass, sizeof(pBass) / sizeof(pBass[0])},
    {"Pad", pPad, sizeof(pPad) / sizeof(pPad[0])},
    {"Lead", pLead, sizeof(pLead) / sizeof(pLead[0])},
    {"Pluck", pPluck, sizeof(pPluck) / sizeof(pPluck[0])},
    {"Keys", pKeys, sizeof(pKeys) / sizeof(pKeys[0])},
    {"Sine", pSine, sizeof(pSine) / sizeof(pSine[0])},
};

const PluginInfo kInfo{"me.synth", "Synthesizer", "Instrument", 1, PluginKind::Instrument, 0, kParams, P::Count,
                       "Subtractive: two oscillators, sub, noise, unison, a resonant filter with its envelope, an LFO, glide, mono or poly.",
                       kPresets, sizeof(kPresets) / sizeof(kPresets[0])};

// PolyBLEP: the correction near a discontinuity of a naive saw or square (t: phase 0..1, dt: phase step)
inline double polyBlep(double t, double dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

inline double oscillator(int shape, double phase, double dt, double pw, double& tri) {
    switch (shape) {
        case 0: return 2.0 * phase - 1.0 - polyBlep(phase, dt);  // saw
        case 1: {                                               // square (pulse)
            double v = phase < pw ? 1.0 : -1.0;
            v += polyBlep(phase, dt);
            double p2 = phase - pw;
            if (p2 < 0.0) p2 += 1.0;
            v -= polyBlep(p2, dt);
            return v;
        }
        case 2: {  // triangle: the band-limited square integrated (leaky)
            double sq = phase < 0.5 ? 1.0 : -1.0;
            sq += polyBlep(phase, dt);
            double p2 = phase + 0.5;
            if (p2 >= 1.0) p2 -= 1.0;
            sq -= polyBlep(p2, dt);
            tri = dt * 4.0 * sq + (1.0 - dt * 0.05) * tri;
            return tri;
        }
        default: return std::sin(kTwoPi * phase);
    }
}

double keyHz(double key) { return 440.0 * std::exp2((key - 69.0) / 12.0); }

struct Envelope {
    enum Stage : uint8_t { Off, Attack, Decay, Sustain, Release } stage = Off;
    double value = 0.0;
    void start() { stage = Attack; }
    void release() {
        if (stage != Off) stage = Release;
    }
    // one sample; times in seconds
    double next(double a, double d, double s, double r, double rate) {
        switch (stage) {
            case Attack:
                value += 1.0 / std::max(1.0, a * rate);
                if (value >= 1.0) value = 1.0, stage = Decay;
                break;
            case Decay: {
                const double k = 1.0 - std::exp(-5.0 / std::max(1.0, d * rate));
                value += (s - value) * k;
                if (std::fabs(value - s) < 1e-4) value = s, stage = Sustain;
                break;
            }
            case Sustain: value = s; break;
            case Release: {
                const double k = 1.0 - std::exp(-5.0 / std::max(1.0, r * rate));
                value -= value * k;
                if (value < 1e-5) value = 0.0, stage = Off;
                break;
            }
            case Off: value = 0.0; break;
        }
        return value;
    }
};

struct Voice {
    bool active = false;
    int key = 0;
    float velocity = 1.0f;
    uint64_t age = 0;
    double pitch = 60.0, targetPitch = 60.0;  // in keys (glide moves pitch to target)
    std::array<double, kMaxUnison> phase1{}, phase2{}, tri1{}, tri2{};
    double subPhase = 0.0;
    Envelope amp, filt;
    double ic1[2] = {0, 0}, ic2[2] = {0, 0};  // the filter's state per channel
    int killing = 0;  // samples left of a 5 ms fade after being stolen (0: not stolen)
    int killLength = 1;
};

class Synth final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t channels) override {
        rate_ = sampleRate ? sampleRate : 48000;
        channels_ = std::max<uint32_t>(1, channels);
        voices_.assign(32 + kSpareVoices, Voice{});
    }
    void reset() override {
        for (Voice& v : voices_) v = Voice{};
        lfoPhase_ = 0.0;
    }
    bool ringing() const override {
        for (const Voice& v : voices_)
            if (v.active) return true;
        return false;
    }
    float readout(int index) const override {  // 0: voices playing (not counting the ones fading after a steal)
        if (index != 0) return 0.0f;
        int n = 0;
        for (const Voice& v : voices_) n += v.active && !v.killing ? 1 : 0;
        return static_cast<float>(n);
    }

    void process(const ProcessContext& c) override {
        const auto p = [&](int i) { return c.params[i].end; };
        const int limit = std::clamp(static_cast<int>(p(Voices) + 0.5f), 1, 32);
        const bool mono = p(Mono) > 0.5f;
        for (uint32_t ch = 0; ch < c.outChannels; ++ch) std::fill(c.out[ch], c.out[ch] + c.frames, 0.0f);
        uint32_t next = 0;
        uint32_t from = 0;
        // the block in pieces between note events: each event changes the voices at its frame
        while (from < c.frames) {
            while (next < c.noteCount && c.notes[next].offset <= from) handle(c.notes[next++], limit, mono, p(Glide));
            const uint32_t to = next < c.noteCount ? std::min(c.frames, std::max(from + 1, c.notes[next].offset)) : c.frames;
            render(c, from, to);
            from = to;
        }
        while (next < c.noteCount) handle(c.notes[next++], limit, mono, p(Glide));
    }

private:
    void handle(const NoteEvent& n, int limit, bool mono, float glide) {
        if (n.velocity == 0) {  // note off
            for (Voice& v : voices_)
                if (v.active && v.key == n.key && !v.killing) {
                    v.amp.release();
                    v.filt.release();
                }
            return;
        }
        const float vel = static_cast<float>(n.velocity) / 127.0f;
        if (mono) {
            // one voice: a new note moves it (gliding) and restarts its envelopes only when it had ended
            Voice* v = nullptr;
            for (Voice& x : voices_)
                if (x.active && !x.killing) v = &x;
            if (v) {
                v->key = n.key;
                v->targetPitch = n.key;
                if (glide <= 0.0f) v->pitch = n.key;
                v->velocity = vel;
                if (v->amp.stage == Envelope::Release || v->amp.stage == Envelope::Off) {
                    v->amp.start();
                    v->filt.start();
                }
                return;
            }
            start(n.key, vel, glide, lastPitch_);
            return;
        }
        int playing = 0;
        for (const Voice& v : voices_) playing += v.active && !v.killing ? 1 : 0;
        if (playing >= limit) steal();
        start(n.key, vel, glide, lastPitch_);
    }

    // the oldest voice (a releasing one first) fades out over 5 ms in its slot; the new note takes another
    void steal() {
        Voice* victim = nullptr;
        for (Voice& v : voices_) {
            if (!v.active || v.killing) continue;
            const bool releasing = v.amp.stage == Envelope::Release;
            const bool victimReleasing = victim && victim->amp.stage == Envelope::Release;
            if (!victim || (releasing && !victimReleasing) || (releasing == victimReleasing && v.age < victim->age)) victim = &v;
        }
        if (victim) {
            victim->killLength = std::max(1, static_cast<int>(rate_ / 200));
            victim->killing = victim->killLength;
        }
    }

    void start(int key, float vel, float glide, double from) {
        Voice* slot = nullptr;
        for (Voice& v : voices_)
            if (!v.active) {
                slot = &v;
                break;
            }
        if (!slot) {  // every slot busy (spares too): the oldest stolen one goes at once
            for (Voice& v : voices_)
                if (v.killing && (!slot || v.age < slot->age)) slot = &v;
            if (!slot) return;
        }
        *slot = Voice{};
        slot->active = true;
        slot->key = key;
        slot->velocity = vel;
        slot->age = ++clock_;
        slot->targetPitch = key;
        slot->pitch = glide > 0.0f && from > 0.0 ? from : key;
        for (int u = 0; u < kMaxUnison; ++u) {  // unison voices start at spread phases (no comb at the attack)
            slot->phase1[static_cast<size_t>(u)] = std::fmod(0.37 * u, 1.0);
            slot->phase2[static_cast<size_t>(u)] = std::fmod(0.61 * u + 0.13, 1.0);
        }
        slot->amp.start();
        slot->filt.start();
        lastPitch_ = key;
    }

    void render(const ProcessContext& c, uint32_t from, uint32_t to) {
        const auto p = [&](int i) { return c.params[i].end; };
        const double rate = static_cast<double>(rate_);
        const int shape1 = static_cast<int>(p(Osc1Shape) + 0.5f), shape2 = static_cast<int>(p(Osc2Shape) + 0.5f);
        const double semis2 = std::round(p(Osc2Semitones)) + p(Osc2Detune) / 100.0;
        const double mix = p(OscMix), pw = p(PulseWidth), sub = p(Sub), noise = p(Noise);
        const int unison = std::clamp(static_cast<int>(p(Unison) + 0.5f), 1, kMaxUnison);
        const double uDetune = p(UnisonDetune) / 100.0, uSpread = p(UnisonSpread);
        const int mode = static_cast<int>(p(Mode) + 0.5f);
        const double cutoff = p(Cutoff), res = p(Resonance), fenv = p(FilterEnv), ktrack = p(KeyTrack);
        const double lfoRate = p(LfoRate), lfoPitch = p(LfoPitch), lfoCut = p(LfoCutoff), lfoAmp = p(LfoAmp);
        const int lfoShape = static_cast<int>(p(LfoShape) + 0.5f);
        const double glide = p(Glide), velSens = p(Velocity), gain = std::pow(10.0, p(Gain) / 20.0) / std::sqrt(static_cast<double>(unison));
        const double k = 2.0 - 2.0 * std::min(0.98, res);  // the SVF's damping (resonance up: less damping)
        const double glideStep = glide > 0.0 ? 1.0 - std::exp(-1.0 / (glide * rate * 0.25)) : 1.0;
        for (uint32_t i = from; i < to; ++i) {
            // the LFO
            lfoPhase_ += lfoRate / rate;
            if (lfoPhase_ >= 1.0) {
                lfoPhase_ -= 1.0;
                noise_ = noise_ * 1664525u + 1013904223u;
                lfoHeld_ = static_cast<double>(noise_ >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0;
            }
            double lfo = 0.0;
            switch (lfoShape) {
                case 0: lfo = std::sin(kTwoPi * lfoPhase_); break;
                case 1: lfo = lfoPhase_ < 0.5 ? 4.0 * lfoPhase_ - 1.0 : 3.0 - 4.0 * lfoPhase_; break;
                case 2: lfo = lfoPhase_ < 0.5 ? 1.0 : -1.0; break;
                default: lfo = lfoHeld_; break;
            }
            double outL = 0.0, outR = 0.0;
            for (Voice& v : voices_) {
                if (!v.active) continue;
                v.pitch += (v.targetPitch - v.pitch) * glideStep;
                const double ampEnv = v.amp.next(p(AmpAttack), p(AmpDecay), p(AmpSustain), p(AmpRelease), rate);
                const double filtEnv = v.filt.next(p(FiltAttack), p(FiltDecay), p(FiltSustain), p(FiltRelease), rate);
                if (v.amp.stage == Envelope::Off) {
                    v.active = false;
                    continue;
                }
                double level = ampEnv * (1.0 - velSens + velSens * v.velocity) * (1.0 - lfoAmp * 0.5 * (1.0 - lfo));
                if (v.killing) {
                    level *= static_cast<double>(v.killing) / v.killLength;
                    if (--v.killing <= 0) {
                        v.active = false;
                        continue;
                    }
                }
                const double basePitch = v.pitch + lfo * lfoPitch;
                double sL = 0.0, sR = 0.0;
                for (int u = 0; u < unison; ++u) {
                    const double spread = unison > 1 ? (static_cast<double>(u) / (unison - 1) * 2.0 - 1.0) : 0.0;
                    const double f1 = keyHz(basePitch + spread * uDetune), f2 = keyHz(basePitch + semis2 + spread * uDetune);
                    const double dt1 = std::min(0.49, f1 / rate), dt2 = std::min(0.49, f2 / rate);
                    double& ph1 = v.phase1[static_cast<size_t>(u)];
                    double& ph2 = v.phase2[static_cast<size_t>(u)];
                    const double o = oscillator(shape1, ph1, dt1, pw, v.tri1[static_cast<size_t>(u)]) * (1.0 - mix) +
                                     oscillator(shape2, ph2, dt2, pw, v.tri2[static_cast<size_t>(u)]) * mix;
                    ph1 += dt1;
                    if (ph1 >= 1.0) ph1 -= 1.0;
                    ph2 += dt2;
                    if (ph2 >= 1.0) ph2 -= 1.0;
                    const double pan = 0.5 + 0.5 * spread * uSpread;
                    sL += o * std::sqrt(1.0 - pan);
                    sR += o * std::sqrt(pan);
                }
                const double fsub = keyHz(basePitch - 12.0);
                v.subPhase += fsub / rate;
                if (v.subPhase >= 1.0) v.subPhase -= 1.0;
                double extra = sub * std::sin(kTwoPi * v.subPhase);
                if (noise > 0.0) {
                    noise_ = noise_ * 1664525u + 1013904223u;
                    extra += noise * (static_cast<double>(noise_ >> 8) / static_cast<double>(1u << 24) * 2.0 - 1.0);
                }
                sL += extra * 0.7071;
                sR += extra * 0.7071;
                // the filter: cutoff with its envelope, key tracking and the LFO (in octaves)
                const double oct = fenv * filtEnv + ktrack * (basePitch - 60.0) / 12.0 + lfoCut * lfo;
                const double fc = std::clamp(cutoff * std::exp2(oct), 20.0, rate * 0.45);
                const double g = std::tan(3.141592653589793 * fc / rate);
                const double a1 = 1.0 / (1.0 + g * (g + k)), a2 = g * a1, a3 = g * a2;
                double xs[2] = {sL, sR};
                for (int ch = 0; ch < 2; ++ch) {
                    const double v3 = xs[ch] - v.ic2[ch];
                    const double v1 = a1 * v.ic1[ch] + a2 * v3;
                    const double v2 = v.ic2[ch] + a2 * v.ic1[ch] + a3 * v3;
                    v.ic1[ch] = 2.0 * v1 - v.ic1[ch];
                    v.ic2[ch] = 2.0 * v2 - v.ic2[ch];
                    xs[ch] = mode == 0 ? v2 : mode == 1 ? xs[ch] - k * v1 - v2 : v1;
                }
                outL += xs[0] * level;
                outR += xs[1] * level;
            }
            outL *= gain;
            outR *= gain;
            if (c.outChannels >= 2) {
                c.out[0][i] = static_cast<float>(outL);
                c.out[1][i] = static_cast<float>(outR);
            } else {
                c.out[0][i] = static_cast<float>(0.5 * (outL + outR));
            }
        }
    }

    uint32_t rate_ = 48000, channels_ = 2;
    std::vector<Voice> voices_;
    uint64_t clock_ = 0;
    double lfoPhase_ = 0.0, lfoHeld_ = 0.0, lastPitch_ = 0.0;
    uint32_t noise_ = 22222;
};

}  // namespace

const PluginInfo& synthInfo() { return kInfo; }
std::unique_ptr<AudioEffect> makeSynth() { return std::make_unique<Synth>(); }

}  // namespace me::audio
