// me.soundgraph: a sound graph as an instrument (me/audio/SoundGraph.h). Every key is a voice of the graph's own,
// with its frequency, velocity and gate; the graph's first eight macros are parameters, so a track can automate them.
// State: {"graph": "<asset id of a .soundgraph>", "voices": 8}, or the graph itself under "desc" (the editor plays a
// graph that is not saved yet that way).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/assets/AssetDatabase.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Plugin.h"
#include "me/audio/SoundGraph.h"

namespace me::audio {

namespace {

constexpr int kMacros = 8;

constexpr ParamInfo macro(const char* id, const char* name) {
    ParamInfo p{};
    p.id = id;
    p.name = name;
    p.unit = "";
    p.min = -1.0f;
    p.max = 1.0f;
    p.group = "Macros (added to the graph's own values)";
    return p;
}
const ParamInfo kParams[] = {
    {"gain", "Gain", "dB", -40, 12, -6, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Voices"},
    {"velocity", "Velocity", "%", 0, 1, 0.6f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Voices"},
    {"tune", "Tune", "st", -48, 48, 0, ParamScale::Linear, ParamType::Integer, nullptr, 0, false, 0.02f, "Voices"},
    macro("macro1", "Macro 1"), macro("macro2", "Macro 2"), macro("macro3", "Macro 3"), macro("macro4", "Macro 4"),
    macro("macro5", "Macro 5"), macro("macro6", "Macro 6"), macro("macro7", "Macro 7"), macro("macro8", "Macro 8"),
};
const PluginInfo kInfo{"me.soundgraph", "Sound graph", "Instrument", 1, PluginKind::Instrument, 0, kParams, static_cast<int>(std::size(kParams)),
                       "Plays a sound graph on the keys: every note is a voice of the graph."};

class GraphInstrument final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t maxFrames, uint32_t) override {
        rate_ = sampleRate;
        for (auto& b : buffer_) b.assign(maxFrames, 0.0f);
        build();
    }
    void reset() override {
        for (Slot& s : slots_) s.active = false;
        active_.store(0, std::memory_order_relaxed);
    }
    bool saveState(nlohmann::json& out) const override {
        out = state_;
        return !state_.is_null();
    }
    bool loadState(const nlohmann::json& in) override {
        state_ = in;
        build();
        return true;
    }
    float readout(int) const override { return static_cast<float>(active_.load(std::memory_order_relaxed)); }
    bool ringing() const override { return active_.load(std::memory_order_relaxed) > 0; }

    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.outChannels; ++ch) std::fill(c.out[ch], c.out[ch] + c.frames, 0.0f);
        if (slots_.empty()) return;
        for (int m = 0; m < std::min<int>(kMacros, static_cast<int>(macros_.size())); ++m) {
            const SoundMacro& k = macros_[static_cast<size_t>(m)];
            const float v = std::clamp(k.value + c.params[3 + m].end * (k.max - k.min), k.min, k.max);
            for (Slot& s : slots_)
                if (s.active) s.voice->setMacro(m, v);
        }
        for (uint32_t at = 0, note = 0; at < c.frames;) {
            for (; note < c.noteCount && c.notes[note].offset <= at; ++note) play(c, c.notes[note]);
            const uint32_t end = note < c.noteCount ? std::min(c.frames, c.notes[note].offset) : c.frames;
            for (Slot& s : slots_)
                if (s.active) run(c, s, at, end - at);
            at = end;
        }
        int active = 0;
        for (const Slot& s : slots_) active += s.active ? 1 : 0;
        active_.store(active, std::memory_order_relaxed);
    }

private:
    struct Slot {
        std::unique_ptr<SoundGraphVoice> voice;
        bool active = false, held = false, fading = false;
        int key = 0;
        uint64_t since = 0;
        float gain = 1.0f, fade = 1.0f;
        uint32_t quiet = 0;
    };

    void build() {
        slots_.clear();
        macros_.clear();
        if (!rate_ || !state_.is_object()) return;
        SoundGraphDesc desc;
        if (const auto it = state_.find("desc"); it != state_.end() && it->is_object()) {
            desc = SoundGraphDesc::fromJson(*it);
        } else if (const auto g = state_.find("graph"); g != state_.end() && g->is_string()) {
            const AssetDatabase* assets = activeAssets();
            const AssetInfo* info = assets ? assets->find(AssetDatabase::idFromString(g->get<std::string>())) : nullptr;
            if (!info || !readSoundGraph(info->path, desc)) return;
        } else {
            return;
        }
        const auto program = SoundGraphProgram::build(desc, rate_, [](AssetId sound, uint32_t rate) { return loadPluginSound(sound, rate); });
        macros_ = desc.macros;
        voices_ = 8;
        if (const auto v = state_.find("voices"); v != state_.end() && v->is_number()) voices_ = std::max(1, v->get<int>());
        slots_.resize(static_cast<size_t>(voices_) + 2);  // two to fade out what a new note takes the place of
        for (Slot& s : slots_) s.voice = std::make_unique<SoundGraphVoice>(program);
    }

    void play(const ProcessContext& c, const NoteEvent& n) {
        if (n.velocity == 0) {
            for (Slot& s : slots_)
                if (s.active && s.held && s.key == n.key) s.held = false, s.voice->release();
            return;
        }
        int sounding = 0;
        Slot* oldest = nullptr;
        for (Slot& s : slots_)
            if (s.active && !s.fading) {
                ++sounding;
                if (!oldest || (!s.held && oldest->held) || (s.held == oldest->held && s.since < oldest->since)) oldest = &s;
            }
        if (sounding >= voices_ && oldest) oldest->fading = true;
        Slot* free = nullptr;
        for (Slot& s : slots_)
            if (!s.active) free = &s;
        if (!free) free = oldest;
        if (!free) return;
        const float velocity = static_cast<float>(n.velocity) / 127.0f, amount = std::clamp(c.params[1].end, 0.0f, 1.0f);
        free->active = free->held = true;
        free->fading = false;
        free->fade = 1.0f;
        free->key = n.key;
        free->since = ++notes_;
        free->quiet = 0;
        free->gain = 1.0f - amount + amount * velocity * velocity;
        free->voice->start(n.key + static_cast<int>(std::lround(c.params[2].end)), velocity, static_cast<uint32_t>(notes_));
    }

    void run(const ProcessContext& c, Slot& s, uint32_t at, uint32_t frames) {
        if (!frames) return;
        float* l = buffer_[0].data();
        float* r = buffer_[1].data();
        std::fill(l, l + frames, 0.0f);
        std::fill(r, r + frames, 0.0f);
        s.voice->process(l, r, frames, 1.0f);
        const float gain = s.gain * dbToGain(c.params[0].end), step = 1.0f / (0.005f * static_cast<float>(rate_));
        float peak = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            if (s.fading) s.fade = std::max(0.0f, s.fade - step);
            const float g = gain * s.fade;
            peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
            if (c.outChannels == 1) {
                c.out[0][at + i] += 0.5f * (l[i] + r[i]) * g;
            } else {
                c.out[0][at + i] += l[i] * g;
                c.out[1][at + i] += r[i] * g;
            }
        }
        s.quiet = peak < 1e-4f ? s.quiet + frames : 0;
        // over: faded, or silent for a while (a held key gives a slow sound more time to begin)
        if ((s.fading && s.fade <= 0.0f) || s.quiet > rate_ / (s.held ? 1u : 5u) * (s.held ? 2u : 1u)) s.active = false;
    }

    uint32_t rate_ = 0;
    int voices_ = 8;
    uint64_t notes_ = 0;
    nlohmann::json state_;
    std::vector<SoundMacro> macros_;
    std::vector<Slot> slots_;
    std::vector<float> buffer_[2];
    std::atomic<int> active_{0};
};

}  // namespace

void registerGraphInstrument() {
    registerPlugin({&kInfo, [] { return std::unique_ptr<AudioEffect>(new GraphInstrument); }});
}

}  // namespace me::audio
