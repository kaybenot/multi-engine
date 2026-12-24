#include "SoundNodes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

#include "Formula.h"

namespace me::audio {

namespace {

constexpr float kPi = 3.14159265f;
constexpr float kTau = 6.28318530718f;

// ------------------------------------------------------------------------------------ the catalogue

constexpr ParamInfo number(const char* id, const char* name, const char* unit, float min, float max, float value, ParamScale scale = ParamScale::Linear) {
    ParamInfo p{};
    p.id = id;
    p.name = name;
    p.unit = unit;
    p.min = min;
    p.max = max;
    p.defaultValue = value;
    p.scale = scale;
    return p;
}
template <int N>
constexpr ParamInfo choice(const char* id, const char* name, const char* const (&names)[N], int value) {
    ParamInfo p{};
    p.id = id;
    p.name = name;
    p.unit = "";
    p.max = static_cast<float>(N - 1);
    p.defaultValue = static_cast<float>(value);
    p.type = ParamType::Choice;
    p.choices = names;
    p.choiceCount = N;
    p.modulatable = false;
    return p;
}
constexpr ParamInfo toggle(const char* id, const char* name, bool value) {
    ParamInfo p{};
    p.id = id;
    p.name = name;
    p.unit = "";
    p.defaultValue = value ? 1.0f : 0.0f;
    p.type = ParamType::Toggle;
    p.modulatable = false;
    return p;
}
constexpr ParamInfo integer(const char* id, const char* name, int min, int max, int value) {
    ParamInfo p = number(id, name, "", static_cast<float>(min), static_cast<float>(max), static_cast<float>(value));
    p.type = ParamType::Integer;
    p.modulatable = false;
    return p;
}
constexpr ParamScale kLog = ParamScale::Log;

const char* const kWaves[] = {"Sine", "Triangle", "Saw", "Square"};
const char* const kNoises[] = {"White", "Pink", "Brown", "Blue", "Violet"};
const char* const kLfoWaves[] = {"Sine", "Triangle", "Saw up", "Saw down", "Square", "Random steps", "Random smooth"};
const char* const kFilters[] = {"Low-pass", "High-pass", "Band-pass", "Notch", "Peak", "All-pass"};
const char* const kSlopes[] = {"12 dB/oct", "24 dB/oct"};
const char* const kDrives[] = {"Soft", "Hard", "Fold", "Asymmetric", "Rectify"};
const char* const kMaths[] = {"Subtract", "Divide", "Minimum", "Maximum", "Power", "Difference", "Greater", "Less"};
const char* const kMaterials[] = {"Bar", "Bell", "Metal plate", "Drum skin", "Glass", "Wood", "String", "Tube"};
const char* const kVowels[] = {"A", "E", "I", "O", "U"};
const char* const kCurves[] = {"Straight", "Smooth", "Steps"};
const char* const kSweeps[] = {"Exponential", "Straight"};

const SoundNodeInput kGateIn[] = {{"gate", "Gate"}};
const SoundNodeInput kTriggerIn[] = {{"trigger", "Trigger"}};
const SoundNodeInput kSoundIn[] = {{"in", "Sound"}};
const SoundNodeInput kTwoIn[] = {{"a", "A"}, {"b", "B"}};
const SoundNodeInput kFourIn[] = {{"a", "A"}, {"b", "B"}, {"c", "C"}, {"d", "D"}};
const SoundNodeInput kOscIn[] = {{"pm", "Phase"}, {"sync", "Sync"}};
const SoundNodeInput kStrikeIn[] = {{"in", "Exciter"}, {"trigger", "Trigger"}};
const SoundNodeInput kHoldIn[] = {{"in", "Value"}, {"trigger", "Trigger"}};

const ParamInfo kOsc[] = {choice("shape", "Shape", kWaves, 0), number("freq", "Frequency", "Hz", 0.01f, 20000, 440, kLog), number("pitch", "Pitch", "st", -48, 48, 0),
                          number("width", "Pulse width", "", 0.02f, 0.98f, 0.5f), number("index", "Phase amount", "", 0, 10, 1), number("phase", "Start phase", "", 0, 1, 0),
                          toggle("track", "Follow the key", true)};
const ParamInfo kUnison[] = {choice("shape", "Shape", kWaves, 2), number("freq", "Frequency", "Hz", 0.01f, 20000, 220, kLog), number("pitch", "Pitch", "st", -48, 48, 0),
                             integer("voices", "Voices", 1, 16, 7), number("detune", "Detune", "ct", 0, 200, 20), number("spread", "Stereo", "", 0, 1, 0.7f), toggle("track", "Follow the key", true)};
const ParamInfo kAdditive[] = {number("freq", "Frequency", "Hz", 1, 20000, 220, kLog), number("pitch", "Pitch", "st", -48, 48, 0), integer("partials", "Partials", 1, 128, 16),
                               number("tilt", "Falloff", "dB/oct", -24, 6, -6), number("odd", "Odd only", "", 0, 1, 0), number("stretch", "Stretch", "", 0, 0.2f, 0),
                               number("shimmer", "Shimmer", "", 0, 1, 0), toggle("track", "Follow the key", true)};
const ParamInfo kNoise[] = {choice("color", "Color", kNoises, 0), toggle("stereo", "Stereo", false)};
const ParamInfo kCrackle[] = {number("density", "Density", "Hz", 0.1f, 5000, 40, kLog), number("size", "Size", "s", 0.00002f, 0.05f, 0.0005f, kLog), number("vary", "Variation", "", 0, 1, 0.8f)};
const ParamInfo kSample[] = {number("speed", "Speed", "x", 0, 8, 1), number("offset", "Offset", "s", 0, 60, 0), toggle("loop", "Loop", false), toggle("reverse", "Backwards", false),
                             toggle("track", "Follow the key", true)};
const ParamInfo kGrains[] = {number("position", "Position", "", 0, 1, 0.2f), number("density", "Grains", "Hz", 0.5f, 400, 30, kLog), number("size", "Size", "s", 0.002f, 1, 0.08f, kLog),
                             number("pitch", "Pitch", "st", -48, 48, 0), number("scatter", "Scatter", "", 0, 1, 0.1f), number("detune", "Random pitch", "st", 0, 24, 0),
                             number("spread", "Stereo", "", 0, 1, 0.5f), toggle("track", "Follow the key", true)};
const ParamInfo kPluck[] = {number("freq", "Frequency", "Hz", 20, 5000, 220, kLog), number("decay", "Decay", "s", 0.02f, 30, 2, kLog), number("bright", "Brightness", "", 0, 1, 0.6f),
                            number("pick", "Pick position", "", 0, 0.5f, 0.15f), toggle("track", "Follow the key", true)};
const ParamInfo kModal[] = {choice("material", "Material", kMaterials, 0), number("freq", "Frequency", "Hz", 20, 12000, 440, kLog), number("decay", "Decay", "s", 0.005f, 30, 0.8f, kLog),
                            number("damping", "High damping", "", 0, 1, 0.5f), number("bright", "Brightness", "", 0, 1, 0.6f), number("vary", "Imperfection", "", 0, 1, 0.1f),
                            integer("modes", "Modes", 1, 64, 12), toggle("track", "Follow the key", true)};
const ParamInfo kImpulse[] = {number("level", "Level", "", 0, 1, 1)};
const ParamInfo kClock[] = {number("rate", "Rate", "Hz", 0.05f, 200, 4, kLog), number("random", "Irregular", "", 0, 1, 0), number("speedup", "Speeds up", "x/s", -4, 4, 0), integer("count", "Count (0: endless)", 0, 1000, 0)};

const ParamInfo kEnv[] = {number("attack", "Attack", "s", 0, 20, 0.002f, kLog), number("hold", "Hold", "s", 0, 20, 0), number("decay", "Decay", "s", 0.0005f, 30, 0.3f, kLog),
                          number("sustain", "Sustain", "", 0, 1, 0), number("release", "Release", "s", 0.0005f, 30, 0.2f, kLog), number("curve", "Curve", "", 0, 1, 0.7f), number("delay", "Delay", "s", 0, 30, 0)};
const ParamInfo kSweep[] = {number("from", "From", "", -20000, 20000, 1000), number("to", "To", "", -20000, 20000, 100), number("time", "Time", "s", 0.0005f, 30, 0.3f, kLog),
                            number("delay", "Delay", "s", 0, 30, 0), choice("curve", "Curve", kSweeps, 0)};
const ParamInfo kCurve[] = {choice("shape", "Shape", kCurves, 0), number("speed", "Speed", "x", 0, 16, 1), toggle("loop", "Repeat", false)};
const ParamInfo kLfo[] = {choice("shape", "Shape", kLfoWaves, 0), number("rate", "Rate", "Hz", 0.01f, 200, 5, kLog), number("min", "Lowest", "", -20000, 20000, -1), number("max", "Highest", "", -20000, 20000, 1),
                          number("phase", "Start phase", "", 0, 1, 0), number("fade", "Fade in", "s", 0, 20, 0)};
const ParamInfo kHold[] = {number("rate", "Rate", "Hz", 0.05f, 2000, 8, kLog), number("glide", "Glide", "s", 0, 5, 0)};
const ParamInfo kFollow[] = {number("attack", "Attack", "s", 0.0001f, 2, 0.005f, kLog), number("release", "Release", "s", 0.001f, 5, 0.1f, kLog)};
const ParamInfo kKeyNode[] = {number("scale", "Times", "x", 0, 16, 1)};
const ParamInfo kVelocity[] = {number("min", "Softest", "", -20000, 20000, 0), number("max", "Hardest", "", -20000, 20000, 1)};
const ParamInfo kValue[] = {number("value", "Value", "", -20000, 20000, 1)};

const ParamInfo kMix[] = {number("mix", "A to B", "", 0, 1, 0.5f)};
const ParamInfo kMath[] = {choice("op", "Operation", kMaths, 0), number("value", "B when not wired", "", -20000, 20000, 1)};
const ParamInfo kMap[] = {number("inMin", "From: lowest", "", -20000, 20000, 0), number("inMax", "From: highest", "", -20000, 20000, 1), number("outMin", "To: lowest", "", -20000, 20000, 0),
                          number("outMax", "To: highest", "", -20000, 20000, 1), number("curve", "Curve", "", -1, 1, 0), toggle("clamp", "Stay in range", true)};
const ParamInfo kSmooth[] = {number("time", "Time", "s", 0, 10, 0.05f, kLog)};

const ParamInfo kFilter[] = {choice("mode", "Mode", kFilters, 0), number("cutoff", "Cutoff", "Hz", 10, 20000, 1000, kLog), number("q", "Resonance", "Q", 0.3f, 40, 0.707f, kLog), choice("slope", "Slope", kSlopes, 0),
                             toggle("track", "Follow the key", false)};
const ParamInfo kComb[] = {number("freq", "Frequency", "Hz", 20, 10000, 220, kLog), number("feedback", "Feedback", "", -0.999f, 0.999f, 0.8f), number("damp", "Damping", "", 0, 1, 0.2f), toggle("track", "Follow the key", true)};
const ParamInfo kFormant[] = {choice("from", "Vowel A", kVowels, 0), choice("to", "Vowel B", kVowels, 3), number("morph", "A to B", "", 0, 1, 0), number("size", "Throat", "x", 0.4f, 2.5f, 1), number("q", "Sharpness", "Q", 2, 40, 10, kLog)};

const ParamInfo kGain[] = {number("gain", "Gain", "dB", -60, 40, 0, ParamScale::Decibel)};
const ParamInfo kDrive[] = {choice("shape", "Shape", kDrives, 0), number("drive", "Drive", "dB", 0, 60, 12, ParamScale::Decibel), number("bias", "Bias", "", -1, 1, 0), number("level", "Level", "dB", -40, 12, 0, ParamScale::Decibel)};
const ParamInfo kCrush[] = {number("bits", "Bits", "", 1, 16, 8), number("rate", "Sample rate", "Hz", 100, 48000, 11025, kLog)};
const ParamInfo kCompare[] = {number("above", "Above", "", -20000, 20000, 0.5f)};

const ParamInfo kDelay[] = {number("time", "Time", "s", 0.0007f, 5, 0.25f, kLog), number("feedback", "Feedback", "", 0, 0.99f, 0.3f), number("damp", "Damping", "", 0, 1, 0.3f)};
const ParamInfo kPan[] = {number("pan", "Position", "", -1, 1, 0)};
const ParamInfo kOutput[] = {number("gain", "Gain", "dB", -60, 24, 0, ParamScale::Decibel)};

template <int I, int P>
SoundNodeInfo row(const char* type, const char* name, const char* category, const char* text, const SoundNodeInput (&in)[I], const ParamInfo (&params)[P], uint32_t flags = 0) {
    return {type, name, category, text, in, I, params, P, flags};
}
template <int P>
SoundNodeInfo source(const char* type, const char* name, const char* category, const char* text, const ParamInfo (&params)[P], uint32_t flags = 0) {
    return {type, name, category, text, nullptr, 0, params, P, flags};
}
template <int I>
SoundNodeInfo plain(const char* type, const char* name, const char* category, const char* text, const SoundNodeInput (&in)[I], uint32_t flags = 0) {
    return {type, name, category, text, in, I, nullptr, 0, flags};
}

// ------------------------------------------------------------------------------------ helpers

inline float polyBlep(float t, float dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    }
    if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}
inline float wrap(float p) { return p - std::floor(p); }
// A band-limited wave at phase p (0..1) that moves by dt per sample.
inline float wave(int shape, float p, float dt, float width) {
    switch (shape) {
        case 1: return 1.0f - 4.0f * std::fabs(wrap(p + 0.25f) - 0.5f);
        case 2: return dt < 0.5f ? 2.0f * p - 1.0f - polyBlep(p, dt) : 0.0f;
        case 3: return dt < 0.5f ? (p < width ? 1.0f : -1.0f) + polyBlep(p, dt) - polyBlep(wrap(p - width + 1.0f), dt) : 0.0f;
        default: return std::sin(kTau * p);
    }
}
inline float semitones(float st) { return st == 0.0f ? 1.0f : std::exp2(st * (1.0f / 12.0f)); }
inline float fromDb(float db) { return std::pow(10.0f, db * 0.05f); }

// The rising edges of a trigger (above 0.5).
struct Edge {
    bool high = false;
    bool rise(float x) {
        const bool now = x > 0.5f;
        const bool edge = now && !high;
        high = now;
        return edge;
    }
};

class Base : public SoundKernel {
public:
    Base(const SoundNode& node, const SoundKernelSetup& s) : setup_(s) { (void)node; }

protected:
    SoundKernelSetup setup_;
    SoundRandom random_;
    void seed(const SoundNote& note) { random_.seed(note.seed, setup_.id); }
};
int option(const SoundNode& n, const char* id, float fallback) { return static_cast<int>(std::lround(n.param(id, fallback))); }

// ------------------------------------------------------------------------------------ sources

class OscKernel final : public Base {
public:
    OscKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), shape_(option(n, "shape", 0)), track_(option(n, "track", 1) != 0) {}
    void reset(const SoundNote&) override {
        first_ = true;
        sync_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const float base = track_ ? b.note->ratio : 1.0f;
        if (first_) {
            phase_ = b.params[5][0];
            first_ = false;
        }
        for (uint32_t i = 0; i < b.frames; ++i) {
            const float hz = b.params[1][i] * base * semitones(b.params[2][i]);
            const float dt = std::fabs(hz) / b.rate;
            if (b.in[1].l && sync_.rise(b.in[1].l[i])) phase_ = b.params[5][i];
            const float p = b.in[0].l ? wrap(static_cast<float>(phase_) + b.in[0].l[i] * b.params[4][i]) : static_cast<float>(phase_);
            b.l[i] = wave(shape_, p, dt, b.params[3][i]);
            phase_ += static_cast<double>(hz) / b.rate;
            phase_ -= std::floor(phase_);
        }
    }

private:
    int shape_;
    bool track_, first_ = true;
    double phase_ = 0.0;
    Edge sync_;
};

class UnisonKernel final : public Base {
public:
    UnisonKernel(const SoundNode& n, const SoundKernelSetup& s)
        : Base(n, s), shape_(option(n, "shape", 2)), track_(option(n, "track", 1) != 0), phases_(static_cast<size_t>(std::max(1, option(n, "voices", 7)))) {}
    void reset(const SoundNote& note) override {
        seed(note);
        for (double& p : phases_) p = random_.unit();
    }
    void process(const SoundBlock& b) override {
        std::memset(b.l, 0, sizeof(float) * b.frames);
        if (b.r) std::memset(b.r, 0, sizeof(float) * b.frames);
        const float base = track_ ? b.note->ratio : 1.0f;
        const float level = 1.0f / std::sqrt(static_cast<float>(phases_.size()));
        const float detune = b.params[4][0], spread = b.params[5][0];
        for (size_t v = 0; v < phases_.size(); ++v) {
            const float at = phases_.size() > 1 ? 2.0f * static_cast<float>(v) / static_cast<float>(phases_.size() - 1) - 1.0f : 0.0f;
            const float factor = base * semitones(at * detune * 0.01f);
            const float pan = (v % 2 ? -1.0f : 1.0f) * std::fabs(at) * spread;
            const float gl = level * std::sqrt(std::min(1.0f, 1.0f - pan)), gr = level * std::sqrt(std::min(1.0f, 1.0f + pan));
            for (uint32_t i = 0; i < b.frames; ++i) {
                const float hz = b.params[1][i] * factor * semitones(b.params[2][i]);
                const float x = wave(shape_, static_cast<float>(phases_[v]), std::fabs(hz) / b.rate, 0.5f);
                b.l[i] += x * (b.r ? gl : level);
                if (b.r) b.r[i] += x * gr;
                phases_[v] += static_cast<double>(hz) / b.rate;
                phases_[v] -= std::floor(phases_[v]);
            }
        }
    }

private:
    int shape_;
    bool track_;
    std::vector<double> phases_;
};

class AdditiveKernel final : public Base {
public:
    AdditiveKernel(const SoundNode& n, const SoundKernelSetup& s)
        : Base(n, s), track_(option(n, "track", 1) != 0), partials_(static_cast<size_t>(std::max(1, option(n, "partials", 16)))) {}
    void reset(const SoundNote& note) override {
        seed(note);
        for (Partial& p : partials_) p = {random_.unit(), 0.0f, random_.unit(), 0.2f + 3.0f * random_.unit()};
        first_ = true;
    }
    void process(const SoundBlock& b) override {
        std::memset(b.l, 0, sizeof(float) * b.frames);
        const float hz = b.params[0][0] * (track_ ? b.note->ratio : 1.0f) * semitones(b.params[1][0]);
        const float tilt = b.params[3][0], odd = b.params[4][0], stretch = b.params[5][0], shimmer = b.params[6][0];
        float energy = 0.0f;
        for (size_t k = 0; k < partials_.size(); ++k) {
            const float g = fromDb(tilt * std::log2(static_cast<float>(k + 1)));
            energy += g * g;
        }
        const float level = 1.0f / std::sqrt(std::max(energy, 1e-9f));
        for (size_t k = 0; k < partials_.size(); ++k) {
            Partial& p = partials_[k];
            const float n = static_cast<float>(k + 1);
            const float f = hz * n * std::sqrt(1.0f + stretch * n * n) / std::sqrt(1.0f + stretch);
            float target = f < b.rate * 0.48f ? level * fromDb(tilt * std::log2(n)) : 0.0f;
            if (k % 2 == 1) target *= 1.0f - std::clamp(odd, 0.0f, 1.0f);
            p.slow = wrap(p.slow + p.speed * static_cast<float>(b.frames) / b.rate);
            target *= 1.0f - shimmer * 0.5f * (1.0f + std::sin(kTau * p.slow));
            if (first_) p.gain = target;
            const float step = (target - p.gain) / static_cast<float>(b.frames);
            if (p.gain != 0.0f || target != 0.0f)
                for (uint32_t i = 0; i < b.frames; ++i) {
                    p.gain += step;
                    b.l[i] += std::sin(kTau * p.phase) * p.gain;
                    p.phase = wrap(p.phase + f / b.rate);
                }
            p.gain = target;
        }
        first_ = false;
    }

private:
    struct Partial {
        float phase = 0.0f, gain = 0.0f, slow = 0.0f, speed = 1.0f;
    };
    bool track_, first_ = true;
    std::vector<Partial> partials_;
};

class NoiseKernel final : public Base {
public:
    NoiseKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), color_(option(n, "color", 0)), stereo_(option(n, "stereo", 0) != 0) {}
    void reset(const SoundNote& note) override {
        seed(note);
        other_.seed(note.seed ^ 0x55aa55aau, setup_.id);
        for (State& s : states_) s = State{};
    }
    void process(const SoundBlock& b) override {
        run(states_[0], random_, b.l, b.frames);
        if (!b.r) return;
        if (stereo_) run(states_[1], other_, b.r, b.frames);
        else std::memcpy(b.r, b.l, sizeof(float) * b.frames);
    }

private:
    struct State {
        float p[7] = {}, last = 0.0f, last2 = 0.0f, brown = 0.0f;
    };
    void run(State& s, SoundRandom& random, float* out, uint32_t frames) const {
        for (uint32_t i = 0; i < frames; ++i) {
            const float w = random.bipolar();
            switch (color_) {
                case 1: {  // pink (Paul Kellet's filter)
                    s.p[0] = 0.99886f * s.p[0] + w * 0.0555179f;
                    s.p[1] = 0.99332f * s.p[1] + w * 0.0750759f;
                    s.p[2] = 0.96900f * s.p[2] + w * 0.1538520f;
                    s.p[3] = 0.86650f * s.p[3] + w * 0.3104856f;
                    s.p[4] = 0.55000f * s.p[4] + w * 0.5329522f;
                    s.p[5] = -0.7616f * s.p[5] - w * 0.0168980f;
                    out[i] = 0.16f * (s.p[0] + s.p[1] + s.p[2] + s.p[3] + s.p[4] + s.p[5] + s.p[6] + w * 0.5362f);
                    s.p[6] = w * 0.115926f;
                    break;
                }
                case 2:
                    s.brown = s.brown * 0.998f + w * 0.05f;
                    out[i] = std::clamp(s.brown, -1.0f, 1.0f);
                    break;
                case 3: out[i] = 0.5f * (w - s.last), s.last = w; break;
                case 4: out[i] = 0.25f * (w - 2.0f * s.last + s.last2), s.last2 = s.last, s.last = w; break;
                default: out[i] = w; break;
            }
        }
    }
    int color_;
    bool stereo_;
    State states_[2];
    SoundRandom other_;
};

class CrackleKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote& note) override {
        seed(note);
        level_ = 0.0f;
        hp_ = 0.0f;
    }
    void process(const SoundBlock& b) override {
        const float chance = b.params[0][0] / b.rate, vary = std::clamp(b.params[2][0], 0.0f, 1.0f);
        const float fall = std::exp(-1.0f / std::max(1.0f, b.params[1][0] * b.rate));
        for (uint32_t i = 0; i < b.frames; ++i) {
            if (random_.unit() < chance) {
                const float amount = 1.0f - vary * random_.unit();
                level_ = random_.next() & 1u ? amount * amount : -amount * amount;
            }
            hp_ += (level_ - hp_) * 0.002f;  // (no steady part)
            b.l[i] = level_ - hp_;
            level_ *= fall;
        }
    }

private:
    float level_ = 0.0f, hp_ = 0.0f;
};

// A recording read at any speed (linear between samples).
struct Tape {
    const SoundData* s = nullptr;
    float read(double at, uint32_t channel, bool loop) const {
        if (!s || s->frames == 0) return 0.0f;
        const double n = static_cast<double>(s->frames);
        if (loop) at -= std::floor(at / n) * n;
        if (at < 0.0 || at >= n) return 0.0f;
        const uint64_t i0 = static_cast<uint64_t>(at);
        const uint64_t i1 = i0 + 1 < s->frames ? i0 + 1 : (loop ? 0 : i0);
        const uint32_t c = std::min(channel, s->channels - 1);
        const float a = s->samples[i0 * s->channels + c], b = s->samples[i1 * s->channels + c];
        return a + (b - a) * static_cast<float>(at - static_cast<double>(i0));
    }
};

class SampleKernel final : public Base {
public:
    SampleKernel(const SoundNode& n, const SoundKernelSetup& s)
        : Base(n, s), loop_(option(n, "loop", 0) != 0), reverse_(option(n, "reverse", 0) != 0), track_(option(n, "track", 1) != 0), tape_{setup_.sound.get()} {}
    void reset(const SoundNote&) override {
        at_ = 0.0;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const double frames = tape_.s ? static_cast<double>(tape_.s->frames) : 0.0;
        const double step = tape_.s ? static_cast<double>(tape_.s->sampleRate) / b.rate : 0.0;
        for (uint32_t i = 0; i < b.frames; ++i) {
            if (b.in[0].l && edge_.rise(b.in[0].l[i])) at_ = 0.0;
            const double from = at_ + static_cast<double>(b.params[1][i]) * (tape_.s ? tape_.s->sampleRate : 0);
            const double at = reverse_ ? frames - 1.0 - from : from;
            b.l[i] = tape_.read(at, 0, loop_);
            if (b.r) b.r[i] = tape_.read(at, 1, loop_);
            at_ += step * b.params[0][i] * (track_ ? b.note->ratio : 1.0f);
        }
    }

private:
    bool loop_, reverse_, track_;
    Tape tape_;
    double at_ = 0.0;
    Edge edge_;
};

class GrainsKernel final : public Base {
public:
    GrainsKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), track_(option(n, "track", 1) != 0), tape_{setup_.sound.get()}, grains_(256) {}
    void reset(const SoundNote& note) override {
        seed(note);
        for (Grain& g : grains_) g.left = 0;
        wait_ = 0.0f;
    }
    void process(const SoundBlock& b) override {
        std::memset(b.l, 0, sizeof(float) * b.frames);
        if (b.r) std::memset(b.r, 0, sizeof(float) * b.frames);
        if (!tape_.s || !tape_.s->frames) return;
        const float overlap = std::max(1.0f, b.params[1][0] * b.params[2][0]);
        const float level = 1.0f / std::sqrt(overlap);
        for (uint32_t i = 0; i < b.frames; ++i) {
            wait_ -= 1.0f;
            if (wait_ <= 0.0f) {
                wait_ += b.rate / std::max(0.01f, b.params[1][i]) * (1.0f + 0.5f * random_.bipolar());
                for (Grain& g : grains_) {
                    if (g.left) continue;
                    g.total = g.left = std::max<uint32_t>(8, static_cast<uint32_t>(b.params[2][i] * b.rate));
                    const float where = std::clamp(b.params[0][i] + b.params[4][i] * random_.bipolar(), 0.0f, 1.0f);
                    g.at = where * static_cast<double>(tape_.s->frames);
                    g.step = static_cast<double>(tape_.s->sampleRate) / b.rate * semitones(b.params[3][i] + b.params[5][i] * random_.bipolar()) * (track_ ? b.note->ratio : 1.0f);
                    const float pan = b.params[6][i] * random_.bipolar();
                    g.l = std::sqrt(std::min(1.0f, 1.0f - pan));
                    g.r = std::sqrt(std::min(1.0f, 1.0f + pan));
                    break;
                }
            }
        }
        for (Grain& g : grains_) {
            for (uint32_t i = 0; i < b.frames && g.left; ++i, --g.left, g.at += g.step) {
                const float w = std::sin(kPi * static_cast<float>(g.left) / static_cast<float>(g.total));
                b.l[i] += tape_.read(g.at, 0, true) * w * w * level * (b.r ? g.l : 1.0f);
                if (b.r) b.r[i] += tape_.read(g.at, 1, true) * w * w * level * g.r;
            }
        }
    }

private:
    struct Grain {
        double at = 0.0, step = 1.0;
        uint32_t left = 0, total = 1;
        float l = 1.0f, r = 1.0f;
    };
    bool track_;
    Tape tape_;
    std::vector<Grain> grains_;
    float wait_ = 0.0f;
};

// A string: a delay line one period long that loses its highs as it goes round (Karplus, Strong).
class PluckKernel final : public Base {
public:
    PluckKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), track_(option(n, "track", 1) != 0), line_(static_cast<size_t>(s.rate / 10.0f) + 8, 0.0f) {}
    void reset(const SoundNote& note) override {
        seed(note);
        std::fill(line_.begin(), line_.end(), 0.0f);
        write_ = 0;
        low_ = 0.0f;
        burst_ = 0;
        edge_ = Edge{};
        first_ = true;
    }
    void process(const SoundBlock& b) override {
        const float hz = std::clamp(b.params[0][0] * (track_ ? b.note->ratio : 1.0f), 10.5f, b.rate * 0.25f);
        const float bright = std::clamp(b.params[2][0], 0.0f, 1.0f);
        const float keep = 0.03f + 0.96f * bright;  // one-pole low-pass in the loop
        const float period = b.rate / hz - (1.0f - keep) / keep;  // (its delay taken off, so that it is in tune)
        const float loss = std::pow(10.0f, -3.0f / (std::max(0.001f, b.params[1][0]) * hz));
        const uint32_t size = static_cast<uint32_t>(line_.size());
        const float pick = std::max(1.0f, b.params[3][0] * b.rate / hz);
        for (uint32_t i = 0; i < b.frames; ++i) {
            if ((first_ && !b.in[1].l) || (b.in[1].l && edge_.rise(b.in[1].l[i]))) burst_ = b.in[0].l ? 0 : static_cast<uint32_t>(b.rate / hz);
            first_ = false;
            float x = b.in[0].l ? b.in[0].l[i] : 0.0f;
            if (burst_) {
                --burst_;
                const float n = random_.bipolar();
                x += excite_ += (n - excite_) * (0.2f + 0.8f * bright);
            }
            const float d = std::max(2.0f, period);
            const float at = static_cast<float>(write_) - d;
            const float p = at < 0.0f ? at + static_cast<float>(size) : at;
            const uint32_t i0 = static_cast<uint32_t>(p) % size, i1 = (i0 + 1) % size;
            const float back = line_[i0] + (line_[i1] - line_[i0]) * (p - std::floor(p));
            low_ += (back - low_) * keep;
            const float v = x + low_ * loss;
            line_[write_] = v;
            // plucked away from the middle: the comb of the pick's place
            const uint32_t picked = (write_ + size - std::min(size - 1, static_cast<uint32_t>(pick))) % size;
            b.l[i] = b.params[3][0] > 0.001f ? 0.7f * (v - line_[picked]) : v;
            if (++write_ >= size) write_ = 0;
        }
    }

private:
    bool track_, first_ = true;
    std::vector<float> line_;
    uint32_t write_ = 0, burst_ = 0;
    float low_ = 0.0f, excite_ = 0.0f;
    Edge edge_;
};

// A struck body: a bank of resonators at the frequencies a bar, a bell, a drum skin ... rings at.
class ModalKernel final : public Base {
public:
    ModalKernel(const SoundNode& n, const SoundKernelSetup& s)
        : Base(n, s), material_(option(n, "material", 0)), track_(option(n, "track", 1) != 0), modes_(static_cast<size_t>(std::max(1, option(n, "modes", 12)))) {}
    void reset(const SoundNote& note) override {
        seed(note);
        for (Mode& m : modes_) m = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, random_.bipolar(), random_.unit()};
        first_ = true;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const float hz = b.params[1][0] * (track_ ? b.note->ratio : 1.0f);
        const float decay = std::max(0.002f, b.params[2][0]), damping = b.params[3][0], bright = std::clamp(b.params[4][0], 0.0f, 1.0f), vary = b.params[5][0];
        for (size_t k = 0; k < modes_.size(); ++k) {
            Mode& m = modes_[k];
            const float ratio = ratioOf(k) * (1.0f + 0.04f * vary * m.offset);
            const float f = hz * ratio;
            if (f >= b.rate * 0.48f || f <= 0.0f) {
                m.g = 0.0f;
                continue;
            }
            const float seconds = decay * std::pow(ratio, -2.0f * damping) * (1.0f - 0.3f * vary * m.strength);
            const float r = std::exp(-6.9078f / std::max(1.0f, seconds * b.rate));
            m.a1 = 2.0f * r * std::cos(kTau * f / b.rate);
            m.a2 = -r * r;
            m.g = std::sin(kTau * f / b.rate) * std::pow(ratio, -3.0f * (1.0f - bright)) * (1.0f - 0.6f * vary * m.strength);
        }
        const float level = 1.0f / std::sqrt(static_cast<float>(modes_.size()));
        for (uint32_t i = 0; i < b.frames; ++i) {
            float x = b.in[0].l ? b.in[0].l[i] : 0.0f;
            if ((first_ && !b.in[0].l && !b.in[1].l) || (b.in[1].l && edge_.rise(b.in[1].l[i]))) x += 1.0f;  // a knock
            first_ = false;
            float sum = 0.0f;
            for (Mode& m : modes_) {
                const float y = m.a1 * m.y1 + m.a2 * m.y2 + x * m.g;
                m.y2 = m.y1;
                m.y1 = y;
                sum += y;
            }
            b.l[i] = sum * level;
        }
    }

private:
    struct Mode {
        float a1 = 0.0f, a2 = 0.0f, g = 0.0f, y1 = 0.0f, y2 = 0.0f, offset = 0.0f, strength = 0.0f;
    };
    float ratioOf(size_t k) const {
        static constexpr float bar[] = {1.0f, 2.756f, 5.404f, 8.933f, 13.34f, 18.64f, 24.81f, 31.87f};
        static constexpr float bell[] = {0.5f, 1.0f, 1.183f, 1.506f, 2.0f, 2.514f, 2.662f, 3.011f, 4.166f, 5.433f, 6.796f, 8.215f};
        static constexpr float plate[] = {1.0f, 1.58f, 2.24f, 2.92f, 3.42f, 4.02f, 4.86f, 5.51f, 6.28f, 7.14f, 8.33f, 9.41f, 10.6f, 12.1f, 13.7f, 15.2f};
        static constexpr float skin[] = {1.0f, 1.593f, 2.136f, 2.296f, 2.653f, 2.917f, 3.156f, 3.501f, 3.6f, 3.652f, 4.06f, 4.154f};
        static constexpr float glass[] = {1.0f, 2.32f, 4.25f, 6.63f, 9.38f, 12.22f, 15.6f, 19.1f};
        static constexpr float wood[] = {1.0f, 2.572f, 4.644f, 6.984f, 9.723f, 12.0f, 14.9f};
        auto pick = [&](const float* list, size_t n) { return k < n ? list[k] : list[n - 1] * (1.0f + 0.27f * static_cast<float>(k - n + 1)); };
        switch (material_) {
            case 1: return pick(bell, std::size(bell));
            case 2: return pick(plate, std::size(plate));
            case 3: return pick(skin, std::size(skin));
            case 4: return pick(glass, std::size(glass));
            case 5: return pick(wood, std::size(wood));
            case 6: return static_cast<float>(k + 1);
            case 7: return static_cast<float>(2 * k + 1);
            default: return pick(bar, std::size(bar));
        }
    }
    int material_;
    bool track_, first_ = true;
    std::vector<Mode> modes_;
    Edge edge_;
};

class ImpulseKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override {
        first_ = true;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        for (uint32_t i = 0; i < b.frames; ++i) {
            const bool hit = b.in[0].l ? edge_.rise(b.in[0].l[i]) : first_;
            first_ = false;
            b.l[i] = hit ? b.params[0][i] : 0.0f;
        }
    }

private:
    bool first_ = true;
    Edge edge_;
};

// Triggers at a rate (one sample at 1), the first at the start.
class ClockKernel final : public Base {
public:
    ClockKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), count_(option(n, "count", 0)) {}
    void reset(const SoundNote& note) override {
        seed(note);
        wait_ = 0.0;
        done_ = 0;
    }
    void process(const SoundBlock& b) override {
        for (uint32_t i = 0; i < b.frames; ++i) {
            b.l[i] = 0.0f;
            if (count_ > 0 && done_ >= count_) continue;
            wait_ -= 1.0;
            if (wait_ > 0.0) continue;
            b.l[i] = 1.0f;
            ++done_;
            const float seconds = static_cast<float>(b.at + i) / b.rate;
            const float rate = std::max(0.01f, b.params[0][i] * std::exp2(b.params[2][i] * seconds));
            wait_ += std::max(2.0, static_cast<double>(b.rate / rate) * (1.0 + 0.9 * b.params[1][i] * random_.bipolar()));
        }
    }

private:
    int count_, done_ = 0;
    double wait_ = 0.0;
};

// ------------------------------------------------------------------------------------ envelopes and modulation

class EnvKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override {
        stage_ = Stage::Idle;
        value_ = from_ = 0.0f;
        at_ = 0.0f;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const float* gate = b.in[0].l ? b.in[0].l : b.gate;
        const float dt = 1.0f / b.rate;
        for (uint32_t i = 0; i < b.frames; ++i) {
            if (edge_.rise(gate[i])) enter(b.params[6][i] > 0.0f ? Stage::Delay : Stage::Attack);
            else if (!edge_.high && stage_ != Stage::Release && stage_ != Stage::Idle && (b.params[3][i] > 0.0f || !b.in[0].l)) enter(Stage::Release);
            // (a short trigger into an envelope without sustain plays it to its end)
            const float bend = 1.0f + 6.0f * std::clamp(b.params[5][i], 0.0f, 1.0f);
            at_ += dt;
            switch (stage_) {
                case Stage::Idle: break;
                case Stage::Delay:
                    if (at_ >= b.params[6][i]) enter(Stage::Attack);
                    break;
                case Stage::Attack: {
                    const float k = b.params[0][i] <= dt ? 1.0f : std::min(1.0f, at_ / b.params[0][i]);
                    value_ = from_ + (1.0f - from_) * k;
                    if (k >= 1.0f) enter(Stage::Hold);
                    break;
                }
                case Stage::Hold:
                    if (at_ >= b.params[1][i]) enter(Stage::Decay);
                    break;
                case Stage::Decay: {
                    const float k = std::min(1.0f, at_ / std::max(dt, b.params[2][i])), s = b.params[3][i];
                    value_ = s + (from_ - s) * fall(k, bend);
                    break;
                }
                case Stage::Release: {
                    const float k = std::min(1.0f, at_ / std::max(dt, b.params[4][i]));
                    value_ = from_ * fall(k, bend);
                    if (k >= 1.0f) stage_ = Stage::Idle;
                    break;
                }
            }
            b.l[i] = value_;
        }
    }

private:
    enum class Stage : uint8_t { Idle, Delay, Attack, Hold, Decay, Release };
    static float fall(float k, float bend) {  // 1 to 0: straight (bend 1) to exponential
        if (bend <= 1.001f) return 1.0f - k;
        const float end = std::exp(-bend);
        return (std::exp(-bend * k) - end) / (1.0f - end);
    }
    void enter(Stage s) {
        stage_ = s;
        at_ = 0.0f;
        from_ = value_;
    }
    Stage stage_ = Stage::Idle;
    float value_ = 0.0f, from_ = 0.0f, at_ = 0.0f;
    Edge edge_;
};

class SweepKernel final : public Base {
public:
    SweepKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), straight_(option(n, "curve", 0) == 1) {}
    void reset(const SoundNote&) override {
        at_ = 0.0f;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const float dt = 1.0f / b.rate;
        for (uint32_t i = 0; i < b.frames; ++i, at_ += dt) {
            if (b.in[0].l && edge_.rise(b.in[0].l[i])) at_ = 0.0f;
            const float from = b.params[0][i], to = b.params[1][i], k = std::clamp((at_ - b.params[3][i]) / std::max(dt, b.params[2][i]), 0.0f, 1.0f);
            if (straight_) b.l[i] = from + (to - from) * k;
            else if (from * to > 0.0f) b.l[i] = from * std::pow(to / from, k);  // even steps in pitch
            else b.l[i] = to + (from - to) * (std::exp(-5.0f * k) - 0.0067379f) / 0.9932621f;
        }
    }

private:
    bool straight_;
    float at_ = 0.0f;
    Edge edge_;
};

class CurveKernel final : public Base {
public:
    CurveKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), shape_(option(n, "shape", 0)), loop_(option(n, "loop", 0) != 0), points_(n.points) {
        std::stable_sort(points_.begin(), points_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    void reset(const SoundNote&) override {
        at_ = 0.0;
        k_ = 0;
        edge_ = Edge{};
    }
    void process(const SoundBlock& b) override {
        const double end = points_.empty() ? 0.0 : points_.back().first;
        for (uint32_t i = 0; i < b.frames; ++i) {
            if (b.in[0].l && edge_.rise(b.in[0].l[i])) at_ = 0.0, k_ = 0;
            if (loop_ && end > 0.0 && at_ >= end) at_ = std::fmod(at_, end), k_ = 0;
            b.l[i] = value(static_cast<float>(at_));
            at_ += b.params[1][i] / static_cast<double>(b.rate);
        }
    }

private:
    float value(float t) {
        if (points_.empty()) return 0.0f;
        while (k_ + 1 < points_.size() && points_[k_ + 1].first <= t) ++k_;
        const auto& a = points_[k_];
        if (k_ + 1 >= points_.size() || t <= a.first || shape_ == 2) return a.second;
        const auto& b = points_[k_ + 1];
        float k = b.first > a.first ? (t - a.first) / (b.first - a.first) : 1.0f;
        if (shape_ == 1) k = k * k * (3.0f - 2.0f * k);
        return a.second + (b.second - a.second) * k;
    }
    int shape_;
    bool loop_;
    std::vector<std::pair<float, float>> points_;
    double at_ = 0.0;
    size_t k_ = 0;
    Edge edge_;
};

class LfoKernel final : public Base {
public:
    LfoKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), shape_(option(n, "shape", 0)) {}
    void reset(const SoundNote& note) override {
        seed(note);
        first_ = true;
        edge_ = Edge{};
        held_ = random_.bipolar();
        next_ = random_.bipolar();
        seconds_ = 0.0f;
    }
    void process(const SoundBlock& b) override {
        if (first_) phase_ = b.params[4][0], first_ = false;
        for (uint32_t i = 0; i < b.frames; ++i) {
            if (b.in[0].l && edge_.rise(b.in[0].l[i])) phase_ = b.params[4][i], seconds_ = 0.0f;
            float v = 0.0f;
            switch (shape_) {
                case 1: v = 1.0f - 4.0f * std::fabs(wrap(phase_ + 0.25f) - 0.5f); break;
                case 2: v = 2.0f * phase_ - 1.0f; break;
                case 3: v = 1.0f - 2.0f * phase_; break;
                case 4: v = phase_ < 0.5f ? 1.0f : -1.0f; break;
                case 5: v = held_; break;
                case 6: v = held_ + (next_ - held_) * phase_ * phase_ * (3.0f - 2.0f * phase_); break;
                default: v = std::sin(kTau * phase_); break;
            }
            const float fade = b.params[5][i] > 0.0f ? std::min(1.0f, seconds_ / b.params[5][i]) : 1.0f;
            const float low = b.params[2][i], high = b.params[3][i];
            b.l[i] = 0.5f * (low + high) + 0.5f * (high - low) * v * fade;
            seconds_ += 1.0f / b.rate;
            phase_ += b.params[1][i] / b.rate;
            if (phase_ >= 1.0f || phase_ < 0.0f) {
                phase_ = wrap(phase_);
                held_ = next_;
                next_ = random_.bipolar();
            }
        }
    }

private:
    int shape_;
    bool first_ = true;
    float phase_ = 0.0f, held_ = 0.0f, next_ = 0.0f, seconds_ = 0.0f;
    Edge edge_;
};

class HoldKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote& note) override {
        seed(note);
        wait_ = 0.0f;
        first_ = true;
        edge_ = Edge{};
        goal_ = value_ = 0.0f;
    }
    void process(const SoundBlock& b) override {
        for (uint32_t i = 0; i < b.frames; ++i) {
            bool take = first_;
            if (b.in[1].l) take = edge_.rise(b.in[1].l[i]) || take;
            else if ((wait_ -= 1.0f) <= 0.0f) wait_ += b.rate / std::max(0.001f, b.params[0][i]), take = true;
            if (take) goal_ = b.in[0].l ? b.in[0].l[i] : random_.bipolar();
            if (first_) value_ = goal_;
            first_ = false;
            value_ = b.params[1][i] > 0.0f ? value_ + (goal_ - value_) * (1.0f - std::exp(-3.0f / (b.params[1][i] * b.rate))) : goal_;
            b.l[i] = value_;
        }
    }

private:
    float wait_ = 0.0f, goal_ = 0.0f, value_ = 0.0f;
    bool first_ = true;
    Edge edge_;
};

class FollowKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override { level_ = 0.0f; }
    void process(const SoundBlock& b) override {
        const float up = 1.0f - std::exp(-1.0f / std::max(1.0f, b.params[0][0] * b.rate)), down = 1.0f - std::exp(-1.0f / std::max(1.0f, b.params[1][0] * b.rate));
        for (uint32_t i = 0; i < b.frames; ++i) {
            const float x = b.in[0].l ? std::max(std::fabs(b.in[0].l[i]), std::fabs(b.in[0].r[i])) : 0.0f;
            level_ += (x - level_) * (x > level_ ? up : down);
            b.l[i] = level_;
        }
    }

private:
    float level_ = 0.0f;
};

// A value of the voice: the key, the velocity, the gate, a macro, a constant, the time.
class VoiceKernel final : public Base {
public:
    enum class What : uint8_t { Key, Velocity, Gate, Macro, Value, Time };
    VoiceKernel(const SoundNode& n, const SoundKernelSetup& s, What what) : Base(n, s), what_(what) {}
    void reset(const SoundNote&) override {}
    void process(const SoundBlock& b) override {
        for (uint32_t i = 0; i < b.frames; ++i) {
            switch (what_) {
                case What::Key: b.l[i] = b.note->hz * b.params[0][i]; break;
                case What::Velocity: b.l[i] = b.params[0][i] + (b.params[1][i] - b.params[0][i]) * b.note->velocity; break;
                case What::Gate: b.l[i] = b.gate[i]; break;
                case What::Macro: b.l[i] = setup_.macro >= 0 && b.note->macros ? b.note->macros[setup_.macro] : 0.0f; break;
                case What::Value: b.l[i] = b.params[0][i]; break;
                case What::Time: b.l[i] = static_cast<float>(b.at + i) / b.rate; break;
            }
        }
    }

private:
    What what_;
};

// ------------------------------------------------------------------------------------ math

// Works on each channel for itself: `fn(channel input a, b, frame)`.
template <class Fn>
void perChannel(const SoundBlock& b, Fn&& fn) {
    static const float zeros[kSoundBlock] = {};
    for (int c = 0; c < (b.r ? 2 : 1); ++c) {
        float* out = c ? b.r : b.l;
        fn(out, c, [&](int input) { return b.in[input].l ? (c ? b.in[input].r : b.in[input].l) : zeros; });
    }
}

enum class Simple : uint8_t { Add, Multiply, Mix, Math, Map, Gain, Compare };
class SimpleKernel final : public Base {
public:
    SimpleKernel(const SoundNode& n, const SoundKernelSetup& s, Simple what)
        : Base(n, s), what_(what), op_(option(n, "op", 0)), clamp_(option(n, "clamp", 1) != 0) {}
    void reset(const SoundNote&) override {}
    void process(const SoundBlock& b) override {
        perChannel(b, [&](float* out, int, auto&& input) {
            const float* x = input(0);
            switch (what_) {
                case Simple::Add:
                    for (int k = 0; k < 4; ++k) {
                        const float* in = input(k);
                        for (uint32_t i = 0; i < b.frames; ++i) out[i] = (k ? out[i] : 0.0f) + in[i];
                    }
                    break;
                case Simple::Multiply: {  // (an input nothing is wired to is 1)
                    std::fill(out, out + b.frames, b.in[0].l || b.in[1].l || b.in[2].l || b.in[3].l ? 1.0f : 0.0f);
                    for (int k = 0; k < 4; ++k)
                        if (b.in[k].l)
                            for (uint32_t i = 0; i < b.frames; ++i) out[i] *= input(k)[i];
                    break;
                }
                case Simple::Mix: {
                    const float* y = input(1);
                    for (uint32_t i = 0; i < b.frames; ++i) out[i] = x[i] + (y[i] - x[i]) * b.params[0][i];
                    break;
                }
                case Simple::Math: {
                    const float* y = b.in[1].l ? input(1) : b.params[1];
                    for (uint32_t i = 0; i < b.frames; ++i) out[i] = apply(x[i], y[i]);
                    break;
                }
                case Simple::Map:
                    for (uint32_t i = 0; i < b.frames; ++i) {
                        const float lo = b.params[0][i], hi = b.params[1][i];
                        float k = hi == lo ? 0.0f : (x[i] - lo) / (hi - lo);
                        if (clamp_) k = std::clamp(k, 0.0f, 1.0f);
                        if (const float bend = b.params[4][i]; bend != 0.0f && k > 0.0f) k = std::pow(k, std::exp2(bend * 3.0f));
                        out[i] = b.params[2][i] + (b.params[3][i] - b.params[2][i]) * k;
                    }
                    break;
                case Simple::Gain:
                    for (uint32_t i = 0; i < b.frames; ++i) {
                        if (i == 0 || b.params[0][i] != b.params[0][i - 1]) gain_ = fromDb(b.params[0][i]);
                        out[i] = x[i] * gain_;
                    }
                    break;
                case Simple::Compare:
                    for (uint32_t i = 0; i < b.frames; ++i) out[i] = x[i] > b.params[0][i] ? 1.0f : 0.0f;
                    break;
            }
        });
    }

private:
    float apply(float x, float y) const {
        switch (op_) {
            case 0: return x - y;
            case 1: return y == 0.0f ? 0.0f : x / y;
            case 2: return std::min(x, y);
            case 3: return std::max(x, y);
            case 4: return x < 0.0f ? -std::pow(-x, y) : std::pow(x, y);
            case 5: return std::fabs(x - y);
            case 6: return x > y ? 1.0f : 0.0f;
            default: return x < y ? 1.0f : 0.0f;
        }
    }
    Simple what_;
    int op_;
    bool clamp_;
    float gain_ = 1.0f;
};

class SmoothKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override { first_ = true; }
    void process(const SoundBlock& b) override {
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* x = input(0);
            if (first_) value_[c] = x[0];
            const float k = b.params[0][0] > 0.0f ? 1.0f - std::exp(-3.0f / (b.params[0][0] * b.rate)) : 1.0f;
            for (uint32_t i = 0; i < b.frames; ++i) out[i] = value_[c] += (x[i] - value_[c]) * k;
        });
        first_ = false;
    }

private:
    float value_[2] = {};
    bool first_ = true;
};

class FormulaKernel final : public Base {
public:
    FormulaKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s) {
        std::string error;
        if (!formula_.compile(n.text, &error) && setup_.error) *setup_.error = "formula: " + error;
    }
    void reset(const SoundNote& note) override {
        seed(note);
        for (auto& y : y_) y[0] = y[1] = 0.0f;
    }
    void process(const SoundBlock& b) override {
        float names[Formula::kNames];
        names[Formula::F] = b.note->hz;
        names[Formula::V] = b.note->velocity;
        names[Formula::Rate] = b.rate;
        perChannel(b, [&](float* out, int c, auto&& input) {
            for (uint32_t i = 0; i < b.frames; ++i) {
                names[Formula::T] = static_cast<float>(static_cast<double>(b.at + i) / b.rate);
                for (int k = 0; k < 4; ++k) names[Formula::A + k] = input(k)[i];
                names[Formula::Gate] = b.gate[i];
                names[Formula::Y] = y_[c][0];
                names[Formula::Y2] = y_[c][1];
                float v = formula_.run(names, random_);
                if (!std::isfinite(v)) v = 0.0f;
                y_[c][1] = y_[c][0];
                out[i] = y_[c][0] = v;
            }
        });
    }

private:
    Formula formula_;
    float y_[2][2] = {};
};

// ------------------------------------------------------------------------------------ filters

// A state-variable filter that stays in tune while its cutoff moves (the trapezoidal form of Simper).
struct Svf {
    float s1 = 0.0f, s2 = 0.0f;
    void run(float x, float g, float k, float& low, float& band, float& high) {
        const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const float v3 = x - s2, v1 = a1 * s1 + a2 * v3, v2 = s2 + a2 * s1 + a3 * v3;
        s1 = 2.0f * v1 - s1;
        s2 = 2.0f * v2 - s2;
        low = v2;
        band = v1;
        high = x - k * v1 - v2;
    }
};
inline float warp(float hz, float rate) { return std::tan(kPi * std::clamp(hz, 1.0f, rate * 0.49f) / rate); }

class FilterKernel final : public Base {
public:
    FilterKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), mode_(option(n, "mode", 0)), stages_(option(n, "slope", 0) == 1 ? 2 : 1), track_(option(n, "track", 0) != 0) {}
    void reset(const SoundNote&) override {
        for (auto& c : state_)
            for (Svf& s : c) s = Svf{};
        last_ = -1.0f;
    }
    void process(const SoundBlock& b) override {
        const float ratio = track_ ? b.note->ratio : 1.0f;
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* x = input(0);
            for (uint32_t i = 0; i < b.frames; ++i) {
                const float hz = b.params[1][i] * ratio;
                if (hz != last_) last_ = hz, g_ = warp(hz, b.rate);
                const float k = 1.0f / std::max(0.05f, b.params[2][i]);
                float v = x[i];
                for (int s = 0; s < stages_; ++s) {
                    float low, band, high;
                    state_[c][s].run(v, g_, k, low, band, high);
                    switch (mode_) {
                        case 1: v = high; break;
                        case 2: v = band * k; break;
                        case 3: v = low + high; break;
                        case 4: v = low - high; break;
                        case 5: v = low + high - k * band; break;
                        default: v = low; break;
                    }
                }
                out[i] = v;
            }
        });
    }

private:
    int mode_, stages_;
    bool track_;
    Svf state_[2][2];
    float last_ = -1.0f, g_ = 0.0f;
};

class CombKernel final : public Base {
public:
    CombKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), track_(option(n, "track", 1) != 0) {
        for (auto& l : line_) l.assign(static_cast<size_t>(s.rate / 10.0f) + 8, 0.0f);
    }
    void reset(const SoundNote&) override {
        for (auto& l : line_) std::fill(l.begin(), l.end(), 0.0f);
        write_[0] = write_[1] = 0;
        low_[0] = low_[1] = 0.0f;
    }
    void process(const SoundBlock& b) override {
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* x = input(0);
            const uint32_t size = static_cast<uint32_t>(line_[c].size());
            for (uint32_t i = 0; i < b.frames; ++i) {
                const float d = std::clamp(b.rate / std::max(10.5f, b.params[0][i] * (track_ ? b.note->ratio : 1.0f)), 1.0f, static_cast<float>(size - 2));
                float p = static_cast<float>(write_[c]) - d;
                if (p < 0.0f) p += static_cast<float>(size);
                const uint32_t i0 = static_cast<uint32_t>(p) % size, i1 = (i0 + 1) % size;
                const float back = line_[c][i0] + (line_[c][i1] - line_[c][i0]) * (p - std::floor(p));
                low_[c] += (back - low_[c]) * (1.0f - 0.95f * std::clamp(b.params[2][i], 0.0f, 1.0f));
                out[i] = line_[c][write_[c]] = x[i] + low_[c] * std::clamp(b.params[1][i], -0.9999f, 0.9999f);
                if (++write_[c] >= size) write_[c] = 0;
            }
        });
    }

private:
    bool track_;
    std::vector<float> line_[2];
    uint32_t write_[2] = {};
    float low_[2] = {};
};

class FormantKernel final : public Base {
public:
    FormantKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), from_(std::clamp(option(n, "from", 0), 0, 4)), to_(std::clamp(option(n, "to", 3), 0, 4)) {}
    void reset(const SoundNote&) override {
        for (auto& c : state_)
            for (Svf& s : c) s = Svf{};
    }
    void process(const SoundBlock& b) override {
        static constexpr float hz[5][3] = {{800, 1150, 2900}, {400, 1700, 2600}, {300, 2100, 3000}, {450, 800, 2830}, {325, 700, 2700}};
        static constexpr float level[5][3] = {{1.0f, 0.5f, 0.12f}, {1.0f, 0.35f, 0.25f}, {1.0f, 0.2f, 0.15f}, {1.0f, 0.4f, 0.1f}, {1.0f, 0.2f, 0.05f}};
        const float t = std::clamp(b.params[2][0], 0.0f, 1.0f), k = 1.0f / std::max(0.5f, b.params[4][0]);
        float g[3], a[3];
        for (int f = 0; f < 3; ++f) {
            g[f] = warp((hz[from_][f] + (hz[to_][f] - hz[from_][f]) * t) / std::max(0.05f, b.params[3][0]), b.rate);
            a[f] = (level[from_][f] + (level[to_][f] - level[from_][f]) * t) * k * 3.0f;
        }
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* x = input(0);
            for (uint32_t i = 0; i < b.frames; ++i) {
                float sum = 0.0f;
                for (int f = 0; f < 3; ++f) {
                    float low, band, high;
                    state_[c][f].run(x[i], g[f], k, low, band, high);
                    sum += band * a[f];
                }
                out[i] = sum;
            }
        });
    }

private:
    int from_, to_;
    Svf state_[2][3];
};

// ------------------------------------------------------------------------------------ shaping and space

class DriveKernel final : public Base {
public:
    DriveKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s), shape_(option(n, "shape", 0)) {}
    void reset(const SoundNote&) override { x_[0] = x_[1] = y_[0] = y_[1] = 0.0f; }
    void process(const SoundBlock& b) override {
        const float level = fromDb(b.params[3][0]);
        const float dc = std::exp(-kTau * 10.0f / b.rate);
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* in = input(0);
            float gain = 1.0f;
            for (uint32_t i = 0; i < b.frames; ++i) {
                if (i == 0 || b.params[1][i] != b.params[1][i - 1]) gain = fromDb(b.params[1][i]);
                const float x = in[i] * gain + b.params[2][i];
                float v = 0.0f;
                switch (shape_) {
                    case 1: v = std::clamp(x, -1.0f, 1.0f); break;
                    case 2: v = 1.0f - 4.0f * std::fabs(wrap(x * 0.25f + 0.25f) - 0.5f); break;
                    case 3: v = x >= 0.0f ? std::tanh(x) : std::tanh(x * 0.4f) * 0.7f; break;
                    case 4: v = std::fabs(std::tanh(x)); break;
                    default: v = std::tanh(x); break;
                }
                y_[c] = v - x_[c] + dc * y_[c];  // the steady part a bias makes is taken out
                x_[c] = v;
                out[i] = y_[c] * level;
            }
        });
    }

private:
    int shape_;
    float x_[2] = {}, y_[2] = {};
};

class CrushKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override { wait_[0] = wait_[1] = held_[0] = held_[1] = 0.0f; }
    void process(const SoundBlock& b) override {
        perChannel(b, [&](float* out, int c, auto&& input) {
            const float* x = input(0);
            for (uint32_t i = 0; i < b.frames; ++i) {
                wait_[c] += std::min(1.0f, b.params[1][i] / b.rate);
                if (wait_[c] >= 1.0f) {
                    wait_[c] -= 1.0f;
                    const float steps = std::exp2(std::clamp(b.params[0][i], 1.0f, 24.0f) - 1.0f);
                    held_[c] = std::round(x[i] * steps) / steps;
                }
                out[i] = held_[c];
            }
        });
    }

private:
    float wait_[2] = {}, held_[2] = {};
};

// Echoes, without the sound itself. A loop of nodes may go through it: it reads its line first and takes this block's sound after every node ran,
// so its shortest time is one block.
class DelayKernel final : public Base {
public:
    DelayKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s) {
        float longest = 5.0f;
        if (const auto* l = n.links("time"); !l || l->empty()) longest = n.param("time", 0.25f);
        const size_t size = static_cast<size_t>(std::max(longest, 0.01f) * s.rate) + kSoundBlock * 2 + 8;
        for (int c = 0; c < (s.stereo ? 2 : 1); ++c) line_[c].assign(size, 0.0f);
    }
    void reset(const SoundNote&) override {
        for (auto& l : line_) std::fill(l.begin(), l.end(), 0.0f);
        write_ = 0;
        low_[0] = low_[1] = 0.0f;
    }
    void process(const SoundBlock& b) override {
        const uint32_t size = static_cast<uint32_t>(line_[0].size());
        for (int c = 0; c < (b.r ? 2 : 1); ++c) {
            float* out = c ? b.r : b.l;
            for (uint32_t i = 0; i < b.frames; ++i) {
                const float d = std::clamp(b.params[0][i] * b.rate, static_cast<float>(kSoundBlock), static_cast<float>(size - kSoundBlock - 2));
                float p = static_cast<float>(write_) + static_cast<float>(i) - d;
                if (p < 0.0f) p += static_cast<float>(size);
                const uint32_t i0 = static_cast<uint32_t>(p) % size, i1 = (i0 + 1) % size;
                out[i] = line_[c][i0] + (line_[c][i1] - line_[c][i0]) * (p - std::floor(p));
            }
        }
    }
    void feed(const SoundBlock& b) override {
        const uint32_t size = static_cast<uint32_t>(line_[0].size());
        for (int c = 0; c < (b.r ? 2 : 1); ++c) {
            float* out = c ? b.r : b.l;
            const float* x = c ? b.in[0].r : b.in[0].l;
            for (uint32_t i = 0; i < b.frames; ++i) {
                low_[c] += (out[i] - low_[c]) * (1.0f - 0.95f * std::clamp(b.params[2][i], 0.0f, 1.0f));
                line_[c][(write_ + i) % size] = (x ? x[i] : 0.0f) + low_[c] * std::clamp(b.params[1][i], 0.0f, 0.999f);
            }
        }
        write_ = (write_ + b.frames) % size;
    }

private:
    std::vector<float> line_[2];
    uint32_t write_ = 0;
    float low_[2] = {};
};

class PanKernel final : public Base {
public:
    using Base::Base;
    void reset(const SoundNote&) override {}
    void process(const SoundBlock& b) override {
        for (uint32_t i = 0; i < b.frames; ++i) {
            const float angle = (std::clamp(b.params[0][i], -1.0f, 1.0f) + 1.0f) * kPi * 0.25f;
            const float l = b.in[0].l ? b.in[0].l[i] : 0.0f, r = b.in[0].r ? b.in[0].r[i] : 0.0f;
            b.l[i] = l * std::cos(angle) * 1.41421356f;
            if (b.r) b.r[i] = r * std::sin(angle) * 1.41421356f;
        }
    }
};

// Any effect plugin (me/audio/Plugin.h).
class EffectKernel final : public Base {
public:
    EffectKernel(const SoundNode& n, const SoundKernelSetup& s) : Base(n, s) {
        const PluginFactory* f = findPlugin(n.text);
        if (!f || f->info->kind != PluginKind::Effect || (f->info->flags & kPluginSpatial)) {
            if (setup_.error) *setup_.error = n.text.empty() ? "no effect is chosen" : "there is no effect " + n.text;
            return;
        }
        effect_ = f->create();
        if (!effect_) return;
        effect_->prepare(static_cast<uint32_t>(s.rate), kSoundBlock, s.stereo ? 2u : 1u);
        params_.resize(static_cast<size_t>(f->info->paramCount));
        paramCount_ = f->info->paramCount;
    }
    void reset(const SoundNote&) override {
        if (effect_) effect_->reset();
        first_ = true;
    }
    void process(const SoundBlock& b) override {
        static const float zeros[kSoundBlock] = {};
        const float* in[2] = {b.in[0].l ? b.in[0].l : zeros, b.in[0].r ? b.in[0].r : zeros};
        float* out[2] = {b.l, b.r ? b.r : b.l};
        if (!effect_) {
            std::memcpy(b.l, in[0], sizeof(float) * b.frames);
            if (b.r) std::memcpy(b.r, in[1], sizeof(float) * b.frames);
            return;
        }
        for (int p = 0; p < paramCount_; ++p) {
            const float v = b.params[p][b.frames - 1];
            params_[static_cast<size_t>(p)] = {first_ ? v : params_[static_cast<size_t>(p)].end, v};
        }
        first_ = false;
        ProcessContext c;
        c.in = in;
        c.out = out;
        c.frames = b.frames;
        c.channels = c.outChannels = b.r ? 2 : 1;
        c.sampleRate = static_cast<uint32_t>(b.rate);
        c.params = params_.data();
        effect_->process(c);
    }

private:
    std::unique_ptr<AudioEffect> effect_;
    std::vector<ParamValue> params_;
    int paramCount_ = 0;
    bool first_ = true;
};

template <class K>
std::unique_ptr<SoundKernel> make(const SoundNode& n, const SoundKernelSetup& s) {
    return std::make_unique<K>(n, s);
}

}  // namespace

const std::vector<SoundNodeInfo>& soundNodeTypes() {
    static const char* const S = "Sources";
    static const char* const E = "Envelopes and modulation";
    static const char* const M = "Math";
    static const char* const F = "Filters";
    static const char* const D = "Shaping";
    static const char* const P = "Space";
    static const std::vector<SoundNodeInfo> list = {
        row("osc", "Oscillator", S, "A tone. Wire another oscillator into Phase for FM, an LFO into Pitch for vibrato.", kOscIn, kOsc, kNodeMono),
        source("unison", "Unison oscillator", S, "Several detuned oscillators at once: wide, thick tones.", kUnison, kNodeStereo),
        source("additive", "Additive oscillator", S, "A tone built from sine partials: their falloff, only the odd ones, stretched like a bell's.", kAdditive, kNodeMono),
        source("noise", "Noise", S, "Hiss, wind, breath: white, pink (even to the ear), brown (rumble), blue, violet.", kNoise, kNodeStereo),
        source("crackle", "Crackle", S, "Random clicks: fire, rain, vinyl, sparks, gravel.", kCrackle, kNodeMono),
        row("pluck", "String", S, "A plucked string. Wire a sound into Exciter to bow or blow it.", kStrikeIn, kPluck, kNodeMono),
        row("modal", "Struck body", S, "What rings when a bar, bell, plate, drum, glass or piece of wood is hit. Wire noise or a click into Exciter to scrape or strike it.", kStrikeIn, kModal, kNodeMono),
        row("sample", "Recording", S, "A sound file of the project.", kTriggerIn, kSample, kNodeSound | kNodeStereo),
        source("grains", "Grains", S, "A cloud of small pieces of a recording: textures, freezes, time stretched far.", kGrains, kNodeSound | kNodeStereo),
        row("impulse", "Click", S, "One sample at the start, or at every trigger: the strike for strings, bodies and filters.", kTriggerIn, kImpulse, kNodeMono),
        source("clock", "Clock", S, "Triggers at a rate: repeats, rattles, bursts. Wire it into Trigger or Gate.", kClock, kNodeMono),

        row("env", "Envelope", E, "0 to 1 and back: attack, hold, decay, sustain while the key is down, release. Multiply a sound with it.", kGateIn, kEnv, kNodeMono),
        row("sweep", "Sweep", E, "Goes from one value to another in a time: the falling pitch of a kick or a laser.", kTriggerIn, kSweep, kNodeMono),
        row("curve", "Curve", E, "Any shape over time, drawn with points (seconds, value).", kTriggerIn, kCurve, kNodePoints | kNodeMono),
        row("lfo", "LFO", E, "A slow wave between two values.", kTriggerIn, kLfo, kNodeMono),
        row("hold", "Random / hold", E, "A new random value at a rate, or the value wired in held at every trigger.", kHoldIn, kHold, kNodeMono),
        row("follow", "Level follower", E, "How loud a sound is, 0 to 1.", kSoundIn, kFollow, kNodeMono),
        source("key", "Key", E, "The frequency of the key that plays.", kKeyNode, kNodeMono),
        source("velocity", "Velocity", E, "How hard the key was struck.", kVelocity, kNodeMono),
        SoundNodeInfo{"gate", "Gate", E, "1 while the key is held.", nullptr, 0, nullptr, 0, kNodeMono},
        SoundNodeInfo{"macro", "Macro", E, "A value of the graph that the editor and an instrument track can turn.", nullptr, 0, nullptr, 0, kNodeMacro | kNodeMono},

        source("value", "Value", M, "A number.", kValue, kNodeMono),
        plain("add", "Add", M, "The sum of what is wired in.", kFourIn),
        plain("multiply", "Multiply", M, "The product: a sound times its envelope; two sounds: ring modulation.", kFourIn),
        row("mix", "Mix", M, "From A to B.", kTwoIn, kMix),
        row("math", "Math", M, "Subtract, divide, minimum, maximum, power, compare.", kTwoIn, kMath),
        row("map", "Map range", M, "Takes one range to another: 0..1 to 200..2000 Hz.", kSoundIn, kMap),
        row("smooth", "Smooth", M, "Makes jumps glide.", kSoundIn, kSmooth),
        plain("formula", "Formula", M, "An expression run for every sample: osc(f * t) * decay(t, 0.3), or a + 0.9 * y for a filter.", kFourIn, kNodeFormula),
        SoundNodeInfo{"time", "Time", M, "Seconds since the start.", nullptr, 0, nullptr, 0, kNodeMono},

        row("filter", "Filter", F, "Low-pass, high-pass, band-pass, notch, peak, all-pass, with resonance.", kSoundIn, kFilter),
        row("comb", "Comb filter", F, "A short echo that rings at a pitch: metal, tubes, robots.", kSoundIn, kComb),
        row("formant", "Vowel filter", F, "The resonances of a mouth: A, E, I, O, U and between.", kSoundIn, kFormant),

        row("gain", "Gain", D, "Louder or quieter.", kSoundIn, kGain),
        row("drive", "Drive", D, "Clips or folds the sound: warmth to destruction.", kSoundIn, kDrive),
        row("crush", "Bit crusher", D, "Fewer bits and a lower sample rate: old games.", kSoundIn, kCrush),
        row("compare", "Threshold", D, "1 while the input is above a value, else 0: a trigger from a sound.", kSoundIn, kCompare),

        row("delay", "Delay", P, "The echoes of a sound (wire the sound past it to hear both). A loop of nodes may go through it.", kSoundIn, kDelay, kNodeBreaksLoop),
        row("pan", "Pan", P, "Left to right (the graph needs two channels).", kSoundIn, kPan, kNodeStereo),
        plain("effect", "Effect", P, "Any effect of the engine or of a package: reverb, chorus, EQ, compressor ...", kSoundIn, kNodeEffect),

        row("output", "Output", "Output", "What the graph gives.", kSoundIn, kOutput),
    };
    return list;
}

const SoundNodeInfo* findSoundNode(std::string_view type) {
    for (const SoundNodeInfo& n : soundNodeTypes())
        if (type == n.type) return &n;
    return nullptr;
}

const std::vector<std::pair<std::string, std::string>>& formulaHelp() { return Formula::help(); }

std::unique_ptr<SoundKernel> makeSoundKernel(const SoundNode& node, const SoundKernelSetup& s) {
    using Make = std::unique_ptr<SoundKernel> (*)(const SoundNode&, const SoundKernelSetup&);
    static const std::pair<const char*, Make> makers[] = {
        {"osc", &make<OscKernel>}, {"unison", &make<UnisonKernel>}, {"additive", &make<AdditiveKernel>}, {"noise", &make<NoiseKernel>}, {"crackle", &make<CrackleKernel>},
        {"pluck", &make<PluckKernel>}, {"modal", &make<ModalKernel>}, {"sample", &make<SampleKernel>}, {"grains", &make<GrainsKernel>}, {"impulse", &make<ImpulseKernel>},
        {"clock", &make<ClockKernel>}, {"env", &make<EnvKernel>}, {"sweep", &make<SweepKernel>}, {"curve", &make<CurveKernel>}, {"lfo", &make<LfoKernel>},
        {"hold", &make<HoldKernel>}, {"follow", &make<FollowKernel>}, {"smooth", &make<SmoothKernel>}, {"formula", &make<FormulaKernel>}, {"filter", &make<FilterKernel>},
        {"comb", &make<CombKernel>}, {"formant", &make<FormantKernel>}, {"drive", &make<DriveKernel>}, {"crush", &make<CrushKernel>}, {"delay", &make<DelayKernel>},
        {"pan", &make<PanKernel>}, {"effect", &make<EffectKernel>},
    };
    for (const auto& [type, maker] : makers)
        if (node.type == type) return maker(node, s);
    static const std::pair<const char*, VoiceKernel::What> voices[] = {{"key", VoiceKernel::What::Key}, {"velocity", VoiceKernel::What::Velocity}, {"gate", VoiceKernel::What::Gate},
                                                                       {"macro", VoiceKernel::What::Macro}, {"value", VoiceKernel::What::Value}, {"time", VoiceKernel::What::Time}};
    for (const auto& [type, what] : voices)
        if (node.type == type) return std::make_unique<VoiceKernel>(node, s, what);
    static const std::pair<const char*, Simple> simple[] = {{"add", Simple::Add}, {"multiply", Simple::Multiply}, {"mix", Simple::Mix}, {"math", Simple::Math},
                                                            {"map", Simple::Map}, {"gain", Simple::Gain}, {"compare", Simple::Compare}, {"output", Simple::Gain}};
    for (const auto& [type, what] : simple)
        if (node.type == type) return std::make_unique<SimpleKernel>(node, s, what);
    return nullptr;
}

}  // namespace me::audio
