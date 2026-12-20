// me.sampler: plays sounds of the project mapped over keys and velocities (zones), as an instrument plugin. One sound
// across the keyboard (its root key at its own pitch), or zones with key and velocity ranges, round robin and loop
// points (crossfaded); a drum kit mode (each key its sound at its own pitch, one shot, choke groups such as an open
// and a closed hi-hat). AHDSR, a filter, velocity, glide, a voice limit; stolen voices fade over 5 ms.
#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/audio/music/Instruments.h"
#include "me/core/Json.h"

namespace me::audio {

using json = nlohmann::json;

json SamplerState::toJson() const {
    json zs = json::array();
    char id[17];
    for (const SamplerZone& z : zones) {
        std::snprintf(id, sizeof(id), "%016llx", static_cast<unsigned long long>(z.sound));
        json j{{"sound", id}, {"keyLow", z.keyLow}, {"keyHigh", z.keyHigh}, {"rootKey", z.rootKey}};
        if (z.velocityLow != 1 || z.velocityHigh != 127) j["velocity"] = json::array({z.velocityLow, z.velocityHigh});
        if (z.tune != 0.0f) j["tune"] = z.tune;
        if (z.gainDb != 0.0f) j["gainDb"] = z.gainDb;
        if (z.loop) j["loop"] = json::array({z.loopStart, z.loopEnd});
        if (z.roundRobin) j["roundRobin"] = z.roundRobin;
        if (z.choke) j["choke"] = z.choke;
        zs.push_back(j);
    }
    json j{{"zones", zs}};
    if (drumKit) j["drumKit"] = true;
    return j;
}

SamplerState SamplerState::fromJson(const json& j) {
    SamplerState s;
    if (!j.is_object()) return s;
    jsonRead(j, "drumKit", s.drumKit);
    if (auto it = j.find("zones"); it != j.end() && it->is_array())
        for (const json& zj : *it) {
            SamplerZone z;
            std::string id;
            jsonRead(zj, "sound", id);
            z.sound = std::strtoull(id.c_str(), nullptr, 16);
            jsonRead(zj, "keyLow", z.keyLow);
            jsonRead(zj, "keyHigh", z.keyHigh);
            jsonRead(zj, "rootKey", z.rootKey);
            if (auto v = zj.find("velocity"); v != zj.end() && v->is_array() && v->size() == 2) z.velocityLow = (*v)[0].get<int>(), z.velocityHigh = (*v)[1].get<int>();
            jsonRead(zj, "tune", z.tune);
            jsonRead(zj, "gainDb", z.gainDb);
            if (auto l = zj.find("loop"); l != zj.end() && l->is_array() && l->size() == 2) {
                z.loop = true;
                z.loopStart = std::max(0.0, (*l)[0].get<double>());
                z.loopEnd = std::max(0.0, (*l)[1].get<double>());
            }
            jsonRead(zj, "roundRobin", z.roundRobin);
            jsonRead(zj, "choke", z.choke);
            z.keyLow = std::clamp(z.keyLow, 0, 127);
            z.keyHigh = std::clamp(z.keyHigh, z.keyLow, 127);
            z.rootKey = std::clamp(z.rootKey, 0, 127);
            z.velocityLow = std::clamp(z.velocityLow, 1, 127);
            z.velocityHigh = std::clamp(z.velocityHigh, z.velocityLow, 127);
            s.zones.push_back(z);
        }
    return s;
}

namespace {

enum P : int { Attack, Hold, Decay, Sustain, Release, Cutoff, Resonance, Velocity, Tune, Glide, LoopFade, Voices, Gain, Count };

const ParamInfo kParams[] = {
    {"attack", "Attack", "s", 0.0005f, 10, 0.001f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Envelope"},
    {"hold", "Hold", "s", 0, 5, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Envelope"},
    {"decay", "Decay", "s", 0.001f, 10, 1.0f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Envelope"},
    {"sustain", "Sustain", "%", 0, 1, 1.0f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Envelope"},
    {"release", "Release", "s", 0.001f, 10, 0.2f, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Envelope"},
    {"cutoff", "Cutoff", "Hz", 20, 20000, 20000, ParamScale::Log, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"resonance", "Resonance", "%", 0, 1, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Filter"},
    {"velocity", "Velocity", "%", 0, 1, 0.7f, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Play"},
    {"tune", "Tune", "st", -24, 24, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Play"},
    {"glide", "Glide", "s", 0, 2, 0, ParamScale::Linear, ParamType::Float, nullptr, 0, true, 0.02f, "Play"},
    {"loopFade", "Loop crossfade", "s", 0, 0.5f, 0.01f, ParamScale::Linear, ParamType::Float, nullptr, 0, false, 0.02f, "Play"},
    {"voices", "Voices", "", 1, 64, 16, ParamScale::Linear, ParamType::Integer, nullptr, 0, false, 0.02f, "Play"},
    {"gain", "Gain", "dB", -40, 12, 0, ParamScale::Decibel, ParamType::Float, nullptr, 0, true, 0.02f, "Play"},
};
static_assert(sizeof(kParams) / sizeof(kParams[0]) == P::Count);

const PluginInfo kInfo{"me.sampler", "Sampler", "Instrument", 1, PluginKind::Instrument, 0, kParams, P::Count,
                       "Sounds of the project over keys and velocities: zones, round robin, loops, a drum kit with choke groups; SFZ and SoundFont import."};

constexpr int kSpare = 8;

struct Voice {
    bool active = false;
    int key = 0;
    int zone = -1;
    float velocity = 1.0f;
    uint64_t age = 0;
    double position = 0.0;  // frames into the sound
    double pitch = 60.0, targetPitch = 60.0;
    int stage = 0;  // 0 attack, 1 hold, 2 decay/sustain, 3 release
    double env = 0.0, held = 0.0;
    double ic1[2] = {0, 0}, ic2[2] = {0, 0};
    int killing = 0, killLength = 1;
};

class Sampler final : public AudioEffect {
public:
    void prepare(uint32_t sampleRate, uint32_t, uint32_t) override {
        rate_ = sampleRate ? sampleRate : 48000;
        voices_.assign(64 + kSpare, Voice{});
        load();
    }
    void reset() override {
        for (Voice& v : voices_) v = Voice{};
    }
    bool saveState(json& out) const override {
        out = state_.toJson();
        return true;
    }
    bool loadState(const json& in) override {
        state_ = SamplerState::fromJson(in);
        load();
        return true;
    }
    bool ringing() const override {
        for (const Voice& v : voices_)
            if (v.active) return true;
        return false;
    }
    float readout(int index) const override {  // 0: voices playing (not the ones fading after a steal)
        if (index != 0) return 0.0f;
        int n = 0;
        for (const Voice& v : voices_) n += v.active && !v.killing ? 1 : 0;
        return static_cast<float>(n);
    }

    void process(const ProcessContext& c) override {
        for (uint32_t ch = 0; ch < c.outChannels; ++ch) std::fill(c.out[ch], c.out[ch] + c.frames, 0.0f);
        uint32_t next = 0, from = 0;
        const int limit = std::clamp(static_cast<int>(c.params[Voices].end + 0.5f), 1, 64);
        while (from < c.frames) {
            while (next < c.noteCount && c.notes[next].offset <= from) handle(c.notes[next++], limit, c.params[Glide].end);
            const uint32_t to = next < c.noteCount ? std::min(c.frames, std::max(from + 1, c.notes[next].offset)) : c.frames;
            render(c, from, to);
            from = to;
        }
        while (next < c.noteCount) handle(c.notes[next++], limit, c.params[Glide].end);
    }

private:
    // the zones' sounds, decoded at the engine's rate (control thread)
    void load() {
        sounds_.clear();
        for (const SamplerZone& z : state_.zones)
            sounds_.push_back(z.sound ? loadPluginSound(z.sound, rate_) : nullptr);
        roundRobin_.assign(state_.zones.size(), 0);
    }

    int pickZone(int key, int velocity) {
        int found = -1;
        // candidates: the first zone that covers the note, and with round robin the next of its group in turn
        std::vector<int>& group = candidates_;
        group.clear();
        for (size_t i = 0; i < state_.zones.size(); ++i) {
            const SamplerZone& z = state_.zones[i];
            if (key < z.keyLow || key > z.keyHigh || velocity < z.velocityLow || velocity > z.velocityHigh || !sounds_[i]) continue;
            if (found < 0) found = static_cast<int>(i);
            if (z.roundRobin && z.roundRobin == state_.zones[static_cast<size_t>(found)].roundRobin && group.size() < group.capacity()) group.push_back(static_cast<int>(i));
        }
        if (found < 0 || group.size() < 2) return found;
        int& turn = roundRobin_[static_cast<size_t>(found)];
        const int pick = group[static_cast<size_t>(turn % static_cast<int>(group.size()))];
        ++turn;
        return pick;
    }

    void kill(Voice& v) {
        v.killLength = std::max(1, static_cast<int>(rate_ / 200));
        v.killing = v.killLength;
    }

    void handle(const NoteEvent& n, int limit, float glide) {
        if (n.velocity == 0) {
            if (state_.drumKit) return;  // one shot: plays to its end
            for (Voice& v : voices_)
                if (v.active && v.key == n.key && !v.killing && v.stage < 3) v.stage = 3;
            return;
        }
        const int zone = pickZone(n.key, n.velocity);
        if (zone < 0) return;
        // choke groups (drum kits): the new note stops the others of its group
        if (const int choke = state_.zones[static_cast<size_t>(zone)].choke)
            for (Voice& v : voices_)
                if (v.active && !v.killing && v.zone >= 0 && state_.zones[static_cast<size_t>(v.zone)].choke == choke) kill(v);
        int playing = 0;
        for (const Voice& v : voices_) playing += v.active && !v.killing ? 1 : 0;
        if (playing >= limit) {
            Voice* victim = nullptr;
            for (Voice& v : voices_)
                if (v.active && !v.killing && (!victim || (v.stage == 3 && victim->stage != 3) || ((v.stage == 3) == (victim->stage == 3) && v.age < victim->age)))
                    victim = &v;
            if (victim) kill(*victim);
        }
        Voice* slot = nullptr;
        for (Voice& v : voices_)
            if (!v.active) {
                slot = &v;
                break;
            }
        if (!slot) return;
        *slot = Voice{};
        slot->active = true;
        slot->key = n.key;
        slot->zone = zone;
        slot->velocity = static_cast<float>(n.velocity) / 127.0f;
        slot->age = ++clock_;
        slot->targetPitch = n.key;
        slot->pitch = glide > 0.0f && lastKey_ >= 0 ? lastKey_ : n.key;
        lastKey_ = n.key;
    }

    void render(const ProcessContext& c, uint32_t from, uint32_t to) {
        const auto p = [&](int i) { return c.params[i].end; };
        const double rate = static_cast<double>(rate_);
        const double attack = p(Attack), hold = p(Hold), decay = p(Decay), sustain = p(Sustain), release = p(Release);
        const double cutoff = p(Cutoff), res = p(Resonance), velSens = p(Velocity), tune = p(Tune), glide = p(Glide);
        const double gain = std::pow(10.0, p(Gain) / 20.0);
        const bool filtered = cutoff < 19999.0;
        const double k = 2.0 - 2.0 * std::min(0.98, res);
        const double g = std::tan(3.141592653589793 * std::min(cutoff, rate * 0.45) / rate);
        const double a1 = 1.0 / (1.0 + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const double glideStep = glide > 0.0 ? 1.0 - std::exp(-1.0 / (glide * rate * 0.25)) : 1.0;
        const uint64_t fadeFrames = static_cast<uint64_t>(p(LoopFade) * rate);
        for (Voice& v : voices_) {
            if (!v.active) continue;
            const SamplerZone& z = state_.zones[static_cast<size_t>(v.zone)];
            const SoundData* s = sounds_[static_cast<size_t>(v.zone)].get();
            if (!s || s->frames < 2) {
                v.active = false;
                continue;
            }
            const uint32_t sc = s->channels;
            const float* data = s->samples.data();
            const uint64_t frames = s->frames;
            const uint64_t endFrame = static_cast<uint64_t>(z.loopEnd * rate), startFrame = static_cast<uint64_t>(z.loopStart * rate);
            const uint64_t loopEnd = z.loop ? (endFrame > 0 && endFrame <= frames ? endFrame : frames) : frames;
            const uint64_t loopStart = z.loop ? std::min(startFrame, loopEnd > 2 ? loopEnd - 2 : 0) : 0;
            const uint64_t xf = z.loop ? std::min<uint64_t>(fadeFrames, std::min(loopStart, loopEnd - loopStart)) : 0;
            const double zoneGain = std::pow(10.0, z.gainDb / 20.0) * (1.0 - velSens + velSens * v.velocity) * gain;
            for (uint32_t i = from; i < to; ++i) {
                // the envelope
                switch (v.stage) {
                    case 0:
                        v.env += 1.0 / std::max(1.0, attack * rate);
                        if (v.env >= 1.0) v.env = 1.0, v.stage = 1, v.held = 0.0;
                        break;
                    case 1:
                        v.held += 1.0 / rate;
                        if (v.held >= hold) v.stage = 2;
                        break;
                    case 2: v.env += (sustain - v.env) * (1.0 - std::exp(-5.0 / std::max(1.0, decay * rate))); break;
                    default:
                        v.env -= v.env * (1.0 - std::exp(-5.0 / std::max(1.0, release * rate)));
                        if (v.env < 1e-5) v.active = false;
                        break;
                }
                if (!v.active) break;
                double level = v.env * zoneGain;
                if (v.killing) {
                    level *= static_cast<double>(v.killing) / v.killLength;
                    if (--v.killing <= 0) {
                        v.active = false;
                        break;
                    }
                }
                // the sample (linear interpolation); in a loop the last `xf` frames blend into the ones before the start
                const uint64_t i0 = static_cast<uint64_t>(v.position);
                if (i0 + 1 >= frames && !z.loop) {
                    v.active = false;
                    break;
                }
                const double frac = v.position - static_cast<double>(i0);
                auto at = [&](uint64_t f, uint32_t ch) { return data[std::min(f, frames - 1) * sc + std::min(ch, sc - 1)]; };
                double xs[2];
                for (uint32_t ch = 0; ch < 2; ++ch) {
                    double x = at(i0, ch) + (at(i0 + 1, ch) - at(i0, ch)) * frac;
                    if (xf > 0 && i0 >= loopEnd - xf && i0 < loopEnd) {
                        const double w = static_cast<double>(i0 - (loopEnd - xf)) / static_cast<double>(xf);  // 0 -> 1 towards the end
                        const uint64_t j = i0 - (loopEnd - loopStart);
                        const double y = at(j, ch) + (at(j + 1, ch) - at(j, ch)) * frac;
                        x = x * (1.0 - w) + y * w;
                    }
                    xs[ch] = x;
                }
                if (filtered)
                    for (int ch = 0; ch < 2; ++ch) {
                        const double v3 = xs[ch] - v.ic2[ch];
                        const double v1 = a1 * v.ic1[ch] + a2 * v3;
                        const double v2 = v.ic2[ch] + a2 * v.ic1[ch] + a3 * v3;
                        v.ic1[ch] = 2.0 * v1 - v.ic1[ch];
                        v.ic2[ch] = 2.0 * v2 - v.ic2[ch];
                        xs[ch] = v2;
                    }
                if (c.outChannels >= 2) {
                    c.out[0][i] += static_cast<float>(xs[0] * level);
                    c.out[1][i] += static_cast<float>(xs[1] * level);
                } else {
                    c.out[0][i] += static_cast<float>(0.5 * (xs[0] + xs[1]) * level);
                }
                // on: the playback rate (the key against the zone's root, or its own pitch in a drum kit)
                v.pitch += (v.targetPitch - v.pitch) * glideStep;
                const double semis = (state_.drumKit ? 0.0 : v.pitch - z.rootKey) + tune + z.tune / 100.0;
                v.position += std::exp2(semis / 12.0);
                if (z.loop && v.position >= static_cast<double>(loopEnd)) v.position -= static_cast<double>(loopEnd - loopStart);
            }
        }
    }

    uint32_t rate_ = 48000;
    SamplerState state_;
    std::vector<std::shared_ptr<SoundData>> sounds_;  // per zone
    std::vector<int> roundRobin_;
    std::vector<int> candidates_ = std::vector<int>(0);
    std::vector<Voice> voices_;
    uint64_t clock_ = 0;
    int lastKey_ = -1;

public:
    Sampler() { candidates_.reserve(64); }
};

}  // namespace

const PluginInfo& samplerInfo() { return kInfo; }
std::unique_ptr<AudioEffect> makeSampler() { return std::make_unique<Sampler>(); }

}  // namespace me::audio
