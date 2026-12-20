#include "ModProgram.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <mutex>

namespace me::audio {

namespace {

uint32_t nextRandom(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}
float random11(uint32_t& s) { return static_cast<float>(nextRandom(s) & 0xffffff) / static_cast<float>(0x800000) - 1.0f; }

bool isAudioSource(ModSource s) { return s == ModSource::Time || s == ModSource::Lfo || s == ModSource::Envelope || s == ModSource::Follower; }

}  // namespace

namespace detail {
std::atomic<float>* busLevelSlot(const std::string& bus) {
    static std::mutex mutex;
    static std::map<std::string, std::atomic<float>*> slots;
    static std::deque<std::atomic<float>> storage;  // stable addresses
    std::lock_guard lock(mutex);
    auto it = slots.find(bus);
    if (it != slots.end()) return it->second;
    storage.emplace_back(0.0f);
    return slots[bus] = &storage.back();
}
}  // namespace detail

std::unique_ptr<ModProgram> ModProgram::build(const AudioEventDesc& desc, uint32_t seed, ElementIndex elementIndex, const void* user,
                                              const ModProgram* previous) {
    auto p = std::make_unique<ModProgram>();
    p->noise_ = seed ? seed : 0x9e3779b9u;
    uint32_t rng = seed ^ 0x51ed270bu;
    if (!rng) rng = 1;
    p->followedTracks_.assign(desc.tracks.size(), 0);
    // group by target address, in the order they first appear
    std::vector<std::string> addresses;
    for (const Modulation& m : desc.modulations)
        if (m.enabled && std::find(addresses.begin(), addresses.end(), m.target) == addresses.end()) addresses.push_back(m.target);
    std::vector<std::vector<const Modulation*>> audio;
    for (const std::string& address : addresses) {
        const ModTarget t = resolveModTarget(desc, address);
        if (t.kind == ModTargetKind::None) continue;
        int element = -1, param = -1;
        if (t.kind == ModTargetKind::Param) {
            element = elementIndex ? elementIndex(t.track, t.element, user) : -1;
            if (element < 0) continue;  // the chain the instance runs does not have it (yet)
            for (const EffectElement& e : t.track >= 0 ? desc.tracks[static_cast<size_t>(t.track)].elements() : desc.chain)
                if (e.id == t.element)
                    if (const PluginFactory* f = findPlugin(e.plugin)) param = paramIndex(*f->info, t.param);
            if (param < 0) continue;
        }
        Target& target = p->targets_.emplace_back();
        target.kind = t.kind;
        target.track = t.track;
        target.element = element;
        target.param = param;
        target.unit = t.unit;
        target.min = t.min;
        target.max = t.max;
        std::vector<const Modulation*> list;
        for (size_t i = 0; i < desc.modulations.size(); ++i) {
            const Modulation& m = desc.modulations[i];
            if (!m.enabled || m.target != address) continue;
            if (m.source == ModSource::Random) target.random += (m.bipolar ? random11(rng) : 0.5f * (random11(rng) + 1.0f)) * m.depth;
            else if (m.source == ModSource::Parameter) target.curves.push_back(static_cast<int>(i));
            else if (isAudioSource(m.source)) list.push_back(&m);
        }
        audio.push_back(std::move(list));
    }
    for (size_t k = 0; k < p->targets_.size(); ++k) {
        Target& target = p->targets_[k];
        target.firstSource = static_cast<int>(p->sources_.size());
        for (const Modulation* m : audio[k]) {
            Source& s = p->sources_.emplace_back();
            s.id = m->id;
            s.m = *m;
            s.phase = m->phase + (m->randomPhase ? 0.5 * (random11(rng) + 1.0f) : 0.0);
            if (m->source == ModSource::Follower) {
                if (m->follow.rfind("bus:", 0) == 0) {
                    s.followBus = detail::busLevelSlot(m->follow.substr(4));
                } else {
                    for (size_t t = 0; t < desc.tracks.size(); ++t)
                        if (desc.tracks[t].id == m->follow) s.followTrack = static_cast<int>(t);
                    if (s.followTrack >= 0) p->followedTracks_[static_cast<size_t>(s.followTrack)] = 1;
                }
            }
            if (previous)
                for (size_t o = 0; o < previous->sources_.size(); ++o)
                    if (previous->sources_[o].id == s.id && previous->sources_[o].m.source == s.m.source) s.carryFrom = static_cast<int>(o);
        }
        target.sourceCount = static_cast<int>(p->sources_.size()) - target.firstSource;
        target.hasAudio = target.sourceCount > 0;
    }
    return p;
}

void ModProgram::carry(const ModProgram& old) {
    for (Source& s : sources_) {
        if (s.carryFrom < 0 || s.carryFrom >= static_cast<int>(old.sources_.size())) continue;
        const Source& o = old.sources_[static_cast<size_t>(s.carryFrom)];
        s.phase = o.phase;
        s.held = o.held;
        s.env = o.env;
        s.releaseFrom = o.releaseFrom;
        s.releasedSeen = o.releasedSeen;
    }
}

void ModProgram::run(const Clock& c) {
    for (Target& t : targets_) {
        float sum = t.control.load(std::memory_order_relaxed) + t.random;
        for (int k = 0; k < t.sourceCount; ++k) {
            Source& s = sources_[static_cast<size_t>(t.firstSource + k)];
            const Modulation& m = s.m;
            switch (m.source) {
                case ModSource::Time:
                    // the value where the block ends (the chain ramps to it over the block)
                    sum += m.evaluate(static_cast<float>(c.timeline + c.blockSeconds));
                    break;
                case ModSource::Lfo: {
                    double hz = m.rate;
                    if (m.sync > 0 && m.sync < lfoSyncCount() && c.tempo > 0.0) hz = c.tempo / 60.0 / lfoSyncBeats()[m.sync];
                    const double before = s.phase;
                    s.phase += hz * c.blockSeconds;
                    if (std::floor(s.phase) != std::floor(before)) s.held = random11(noise_);  // a new cycle: a new held value
                    if (s.phase > 1e6) s.phase -= std::floor(s.phase);
                    float v = lfoValue(m.lfoShape, s.phase, s.held);
                    if (!m.bipolar) v = 0.5f * (v + 1.0f);
                    sum += v * m.depth;
                    break;
                }
                case ModSource::Envelope: {
                    const double end = c.sinceStart + c.blockSeconds;
                    if (c.sinceRelease >= 0.0 && !s.releasedSeen) {
                        s.releasedSeen = true;
                        s.releaseFrom = s.env;
                    }
                    s.env = envelopeValue(m, end, c.sinceRelease >= 0.0 ? c.sinceRelease + c.blockSeconds : -1.0, s.releaseFrom);
                    sum += (s.env - 1.0f) * m.depth;
                    break;
                }
                case ModSource::Follower: {
                    float level = 0.0f;
                    if (s.followBus) level = s.followBus->load(std::memory_order_relaxed);
                    else if (s.followTrack >= 0 && c.trackLevels) level = c.trackLevels[s.followTrack];
                    const float db = level > 1e-9f ? 20.0f * std::log10(level) : -200.0f;
                    const float x = std::clamp((db - m.floorDb) / -m.floorDb, 0.0f, 1.0f);
                    const float seconds = x > s.env ? m.attack : m.release;
                    const float k01 = seconds <= 0.0f ? 1.0f : 1.0f - std::exp(-static_cast<float>(c.blockSeconds) / seconds);
                    s.env += (x - s.env) * k01;
                    sum += s.env * m.depth;
                    break;
                }
                default: break;
            }
        }
        t.value = sum;
    }
}

}  // namespace me::audio
