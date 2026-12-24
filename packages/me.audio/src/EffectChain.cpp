#include "EffectChain.h"

#include "me/audio/ChainGraph.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <nlohmann/json.hpp>

namespace me::audio {

namespace {

constexpr float kCrossfadeSeconds = 0.01f;  // bypass on / off

bool isFinite(const float* p, uint32_t n) {
    // one pass, vectorizable: x - x is 0 for finite x, NaN for NaN and infinity
    float acc = 0.0f;
    for (uint32_t i = 0; i < n; ++i) acc += p[i] - p[i];
    return acc == 0.0f;
}

}  // namespace

struct EffectChain::Element {
    enum class Kind : uint8_t { Plugin, Missing, Fader };
    Kind kind = Kind::Missing;
    std::string id;
    std::string pluginId;
    std::string state;  // the element's state as written (a new one makes a new chain: an impulse response loads)
    const PluginInfo* info = nullptr;
    std::unique_ptr<AudioEffect> effect;
    uint32_t inChannels = 2, outChannels = 2;
    size_t firstValue = 0;
    int paramCount = 0;
    std::vector<float> current;      // audio thread: where each parameter is
    std::vector<ParamValue> block;   // audio thread: this block's ramps
    std::vector<float> smoothing;    // seconds, per parameter
    float wet = 1.0f;                // 1 = processed, 0 = bypassed (crossfades between)
    bool faulty = false;
    bool spatial = false;
    bool sidechain = false;
    int keyTrack = -1;
    bool primed = false;             // the first block takes the values as they are (no ramp from defaults)
    std::atomic<uint64_t> costNs{0}; // its processing time (g_audioCosts)
};

EffectChain::EffectChain(const std::vector<EffectElement>& elements, const Setup& setup)
    : rate_(setup.sampleRate ? setup.sampleRate : 48000), maxFrames_(std::max<uint32_t>(64, setup.maxFrames)), channels_(std::clamp<uint32_t>(setup.channels, 1, 2)) {
    std::vector<EffectElement> list = elements;
    bool haveFader = false, haveSpatial = false;
    for (const EffectElement& e : list) {
        haveFader = haveFader || e.plugin == "me.fader";
        if (const PluginFactory* f = findPlugin(e.plugin); f && (f->info->flags & kPluginSpatial)) haveSpatial = true;
    }
    if (setup.fader && !haveFader) {
        EffectElement fader;
        fader.id = "fader";
        fader.plugin = "me.fader";
        list.insert(list.begin(), fader);
    }
    if (!setup.spatialPlugin.empty() && !haveSpatial) {
        EffectElement spatial;
        spatial.id = "spatializer";
        spatial.plugin = setup.spatialPlugin;
        list.push_back(spatial);
    }
    shape_ = shapeOf(elements);
    ChainPlan plan = planChain(list);
    if (plan.linear && std::any_of(list.begin(), list.end(), isChainEnd)) {  // the ends of a graph that is a plain chain do nothing
        std::erase_if(list, isChainEnd);
        for (EffectElement& e : list) e.wired = false;
        plan = planChain(list);
    }
    graph_ = !plan.linear;
    links_.resize(graph_ ? list.size() : 0);
    inputChannels_.assign(links_.size(), channels_);
    std::vector<uint32_t> late(list.size(), 0);  // graph: how late each element's output is
    elements_.resize(list.size());
    // the channels links come in, and how late the latest of them is
    auto channelsOf = [&](const std::vector<ChainPlan::Input>& in) {
        uint32_t c = in.empty() ? channels_ : 1u;
        for (const auto& l : in) c = std::max(c, l.from < 0 ? channels_ : elements_[static_cast<size_t>(l.from)]->outChannels);
        return c;
    };
    auto latest = [&](const std::vector<ChainPlan::Input>& in) {
        uint32_t frames = 0;
        for (const auto& l : in) frames = std::max(frames, l.from < 0 ? 0u : late[static_cast<size_t>(l.from)]);
        return frames;
    };
    std::vector<uint32_t> tails(list.size(), 0);
    uint32_t ch = channels_;
    size_t values = 0;
    for (const int at : plan.order) {
        const EffectElement& e = list[static_cast<size_t>(at)];
        const std::vector<ChainPlan::Input>& inputs = plan.inputs[static_cast<size_t>(at)];
        if (graph_) inputChannels_[static_cast<size_t>(at)] = ch = channelsOf(inputs);
        auto el = std::make_unique<Element>();
        el->id = e.id;
        el->pluginId = e.plugin;
        el->sidechain = !e.sidechain.empty();
        if (el->sidechain && setup.trackOf) el->keyTrack = setup.trackOf(e.sidechain, setup.trackUser);
        std::string pluginId = e.plugin;
        const PluginFactory* factory = findPlugin(pluginId);
        if (factory && (factory->info->flags & kPluginSpatial) && !setup.spatialOverride.empty()) {
            if (const PluginFactory* other = findPlugin(setup.spatialOverride)) factory = other;
        }
        if (e.plugin == "me.fader") {
            el->kind = Element::Kind::Fader;
            el->inChannels = el->outChannels = ch;
        } else if (!factory) {
            el->kind = Element::Kind::Missing;  // passes the sound through; the file keeps what it said
            el->inChannels = el->outChannels = ch;
        } else {
            el->kind = Element::Kind::Plugin;
            el->info = factory->info;
            if (factory->info->kind == PluginKind::Instrument) instrument_ = true;
            const uint32_t flags = factory->info->flags;
            el->spatial = (flags & kPluginSpatial) != 0;
            if (el->spatial) {
                el->inChannels = ch;
                el->outChannels = 2;
            } else if (flags & kPluginStereoOnly) {
                el->inChannels = el->outChannels = 2;
            } else if (flags & kPluginMonoOnly) {
                el->inChannels = el->outChannels = 1;
            } else {
                el->inChannels = el->outChannels = ch;
            }
            el->effect = factory->create();
            if (!el->effect) {
                el->kind = Element::Kind::Missing;
                el->inChannels = el->outChannels = ch;
            } else {
                el->effect->prepare(rate_, maxFrames_, el->inChannels);
                if (!e.state.is_null()) el->effect->loadState(e.state);
                if (!e.state.is_null()) el->state = e.state.dump();
                el->paramCount = factory->info->paramCount;
                el->current.resize(static_cast<size_t>(el->paramCount));
                el->block.resize(static_cast<size_t>(el->paramCount));
                el->smoothing.resize(static_cast<size_t>(el->paramCount));
                for (int p = 0; p < el->paramCount; ++p) {
                    el->current[static_cast<size_t>(p)] = factory->info->params[p].defaultValue;
                    el->smoothing[static_cast<size_t>(p)] = factory->info->params[p].smoothingSeconds;
                }
                tails[static_cast<size_t>(at)] = el->effect->tailFrames();
                late[static_cast<size_t>(at)] = el->effect->latencyFrames();
            }
        }
        uint32_t tail = 0;
        for (const auto& l : inputs) tail = std::max(tail, l.from < 0 ? 0u : tails[static_cast<size_t>(l.from)]);
        tails[static_cast<size_t>(at)] += tail;
        late[static_cast<size_t>(at)] += latest(inputs);
        el->firstValue = values;
        values += static_cast<size_t>(el->paramCount);
        ch = el->outChannels;
        elements_[static_cast<size_t>(at)] = std::move(el);
    }
    outChannels_ = setup.outChannels ? std::clamp<uint32_t>(setup.outChannels, 1, 2) : (graph_ ? channelsOf(plan.output) : ch);
    latency_ = latest(plan.output);
    for (const auto& l : plan.output) tail_ = std::max(tail_, l.from < 0 ? 0u : tails[static_cast<size_t>(l.from)]);
    if (graph_) {
        auto links = [&](const std::vector<ChainPlan::Input>& in, const std::string& to) {
            std::vector<Link> out;
            const uint32_t last = latest(in);
            for (const auto& l : in) {
                Link k;
                k.from = l.from;
                k.to = to;
                k.index = l.link;
                k.value = values++;
                k.now = l.gain;
                k.delay = last - (l.from < 0 ? 0u : late[static_cast<size_t>(l.from)]);
                k.line.assign(static_cast<size_t>(k.delay) * 2, 0.0f);
                out.push_back(std::move(k));
            }
            return out;
        };
        for (const int at : plan.order) {
            order_.push_back(static_cast<size_t>(at));
            links_[static_cast<size_t>(at)] = links(plan.inputs[static_cast<size_t>(at)], list[static_cast<size_t>(at)].id);
        }
        outLinks_ = links(plan.output, {});
        outputs_.assign(list.size(), std::vector<float>(static_cast<size_t>(maxFrames_) * 2, 0.0f));
        input_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    }
    shared_.assign(values, 0.0f);
    mods_.assign(values, Mod{});
    modOn_.assign(values, 0);
    sharedBypass_.assign(elements_.size(), 0);
    copyValues(list, shared_, sharedBypass_);
    audio_ = shared_;
    audioBypass_ = sharedBypass_;
    sharedVersion_ = audioVersion_ = 1;
    const size_t planar = static_cast<size_t>(maxFrames_) * 2;
    a_.assign(planar, 0.0f);
    b_.assign(planar, 0.0f);
    dry_.assign(planar, 0.0f);
    key_[0].assign(maxFrames_, 0.0f);
    key_[1].assign(maxFrames_, 0.0f);
    zeros_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    for (auto& el : elements_) el->wet = audioBypass_[static_cast<size_t>(&el - elements_.data())] ? 0.0f : 1.0f;
}

EffectChain::~EffectChain() = default;

std::string EffectChain::signature(const std::vector<EffectElement>& elements) {
    std::string s;
    for (const EffectElement& e : elements) s += e.id + ':' + e.plugin + ':' + e.sidechain + ':' + (e.state.is_null() ? std::string() : e.state.dump()) + ';';
    return s + shapeOf(elements);
}

std::string EffectChain::shapeOf(const std::vector<EffectElement>& elements) {
    std::string s;
    for (const EffectElement& e : elements) {
        s += e.id + ':' + e.plugin + (e.sidechain.empty() ? ":" : ":key:") + (e.state.is_null() ? std::string() : e.state.dump());
        if (e.wired) {
            s += '<';
            for (const EffectLink& l : e.inputs) s += l.from + (l.gainDb == 0.0f ? "," : "*,");  // (a level that moves is a value)
        }
        s += ';';
    }
    return s;
}

void EffectChain::setMod(int element, int param, float offset, ModUnit unit, float min, float max) {
    if (element < 0 || element >= static_cast<int>(elements_.size())) return;
    const Element& el = *elements_[static_cast<size_t>(element)];
    if (param < 0 || param >= el.paramCount) return;
    const size_t i = el.firstValue + static_cast<size_t>(param);
    mods_[i] = {offset, min, max, unit};
    modOn_[i] = 1;
    modded_ = true;
}

void EffectChain::clearMods() {
    if (!modded_) return;
    std::fill(modOn_.begin(), modOn_.end(), uint8_t{0});
    modded_ = false;
}

float EffectChain::target(const Element& el, int p) const {
    const size_t i = el.firstValue + static_cast<size_t>(p);
    const float v = audio_[i];
    if (!modded_ || !modOn_[i]) return v;
    const Mod& m = mods_[i];
    return applyMod(v, m.offset, m.unit, m.min, m.max);
}

bool EffectChain::sameShape(const std::vector<EffectElement>& elements) const { return shapeOf(elements) == shape_; }

void EffectChain::copyValues(const std::vector<EffectElement>& elements, std::vector<float>& values, std::vector<uint8_t>& bypass) const {
    for (size_t k = 0; k < elements_.size(); ++k) {
        const Element& el = *elements_[k];
        const EffectElement* src = nullptr;
        for (const EffectElement& e : elements)
            if (e.id == el.id) src = &e;
        bypass[k] = src && src->bypass ? 1 : 0;
        for (int p = 0; p < el.paramCount; ++p) {
            const ParamInfo& info = el.info->params[p];
            float v = src ? src->param(info.id, info.defaultValue) : info.defaultValue;
            v = std::clamp(v, std::min(info.min, info.max), std::max(info.min, info.max));
            values[el.firstValue + static_cast<size_t>(p)] = v;
        }
    }
    auto gains = [&](const std::vector<Link>& links) {
        for (const Link& l : links) {
            values[l.value] = 1.0f;
            if (l.index < 0) continue;
            for (const EffectElement& e : elements)
                if (e.id == l.to && l.index < static_cast<int>(e.inputs.size())) values[l.value] = dbToGain(e.inputs[static_cast<size_t>(l.index)].gainDb);
        }
    };
    for (const auto& links : links_) gains(links);
    gains(outLinks_);
}

void EffectChain::setValues(const std::vector<EffectElement>& elements) {
    std::vector<float> values(shared_.size());
    std::vector<uint8_t> bypass(elements_.size());
    copyValues(elements, values, bypass);
    while (lock_.test_and_set(std::memory_order_acquire)) {
    }
    shared_ = values;  // same size: no allocation while the flag is held
    sharedBypass_ = bypass;
    ++sharedVersion_;
    lock_.clear(std::memory_order_release);
}

void EffectChain::setParam(int element, int param, float value) {
    if (element < 0 || element >= static_cast<int>(elements_.size())) return;
    const Element& el = *elements_[static_cast<size_t>(element)];
    if (param < 0 || param >= el.paramCount) return;
    const ParamInfo& info = el.info->params[param];
    value = std::clamp(value, std::min(info.min, info.max), std::max(info.min, info.max));
    while (lock_.test_and_set(std::memory_order_acquire)) {
    }
    shared_[el.firstValue + static_cast<size_t>(param)] = value;
    ++sharedVersion_;
    lock_.clear(std::memory_order_release);
}

int EffectChain::find(const std::string& elementId) const {
    for (size_t i = 0; i < elements_.size(); ++i)
        if (elements_[i]->id == elementId) return static_cast<int>(i);
    return -1;
}

int EffectChain::count() const { return static_cast<int>(elements_.size()); }

const PluginInfo* EffectChain::info(int element) const {
    return element >= 0 && element < static_cast<int>(elements_.size()) ? elements_[static_cast<size_t>(element)]->info : nullptr;
}

bool EffectChain::spatial() const {
    for (const auto& el : elements_)
        if (el->spatial) return true;
    return false;
}

AudioEffect* EffectChain::spatialEffect() {
    for (auto& el : elements_)
        if (el->spatial) return el->effect.get();
    return nullptr;
}

bool EffectChain::hasFader() const {
    for (const auto& el : elements_)
        if (el->kind == Element::Kind::Fader) return true;
    return false;
}

bool EffectChain::ringing() const {
    for (const auto& el : elements_)
        if (el->effect && el->effect->ringing()) return true;
    return false;
}

int EffectChain::keyTrack(int element) const {
    return element >= 0 && element < static_cast<int>(elements_.size()) ? elements_[static_cast<size_t>(element)]->keyTrack : -1;
}

bool EffectChain::needsSidechain(int element) const {
    return element >= 0 && element < static_cast<int>(elements_.size()) && elements_[static_cast<size_t>(element)]->sidechain;
}

float EffectChain::readout(int element, int index) const {
    if (element < 0 || element >= static_cast<int>(elements_.size())) return 0.0f;
    const Element& el = *elements_[static_cast<size_t>(element)];
    return el.effect ? el.effect->readout(index) : 0.0f;
}

int EffectChain::takeFault() { return fault_.exchange(-1); }

uint64_t EffectChain::takeCost(int element) {
    if (element < 0 || element >= static_cast<int>(elements_.size())) return 0;
    return elements_[static_cast<size_t>(element)]->costNs.exchange(0, std::memory_order_relaxed);
}

const std::string& EffectChain::elementId(int element) const {
    static const std::string none;
    if (element < 0 || element >= static_cast<int>(elements_.size())) return none;
    return elements_[static_cast<size_t>(element)]->id;
}

void EffectChain::reset() {
    for (auto& el : elements_)
        if (el->effect) el->effect->reset();
    for (auto& links : links_)
        for (Link& l : links) std::fill(l.line.begin(), l.line.end(), 0.0f);
    for (Link& l : outLinks_) std::fill(l.line.begin(), l.line.end(), 0.0f);
}

void EffectChain::takeValues() {
    if (lock_.test_and_set(std::memory_order_acquire)) return;
    if (sharedVersion_ != audioVersion_) {
        audio_ = shared_;
        audioBypass_ = sharedBypass_;
        audioVersion_ = sharedVersion_;
    }
    lock_.clear(std::memory_order_release);
}

bool EffectChain::processDirect(const float* io, float* out, uint32_t frames, const SpatialParams* spatial) {
    if (graph_ || outChannels_ != 2 || elements_.size() != 2 || elements_[0]->kind != Element::Kind::Fader || elements_[1]->kind != Element::Kind::Plugin) return false;
    Element& el = *elements_[1];
    if (el.faulty || el.wet < 1.0f) return false;
    takeValues();
    if (audioBypass_[1]) return false;
    for (int p = 0; p < el.paramCount; ++p) {
        const float v = target(el, p);
        if (el.primed && el.current[static_cast<size_t>(p)] != v) return false;  // moving parameters: the full path ramps them
    }
    for (int p = 0; p < el.paramCount; ++p) {
        const float v = target(el, p);
        el.current[static_cast<size_t>(p)] = v;
        el.block[static_cast<size_t>(p)] = {v, v};
    }
    el.primed = true;
    ProcessContext ctx;
    ctx.frames = std::min(frames, maxFrames_);
    ctx.channels = el.inChannels;
    ctx.outChannels = el.outChannels;
    ctx.sampleRate = rate_;
    ctx.params = el.block.data();
    ctx.spatial = spatial;
    if (!el.effect->processInterleaved(ctx, io, out)) return false;
    if (!isFinite(out, ctx.frames * el.outChannels)) {
        el.faulty = true;
        el.wet = 0.0f;
        int none = -1;
        fault_.compare_exchange_strong(none, 1);
        return false;
    }
    return true;
}

uint32_t EffectChain::runElement(size_t k, float*& cur, float*& next, uint32_t ch, uint32_t frames, const float* fader, const float* const* sidechain, const SpatialParams* spatial,
                               const Transport* transport, uint32_t keyChannels) {
    const size_t stride = maxFrames_;
    const float blockSeconds = static_cast<float>(frames) / static_cast<float>(rate_);
    const float wetStep = blockSeconds / kCrossfadeSeconds;
    Element& el = *elements_[k];
    // the channels this element takes: a mono signal into a stereo-only effect is doubled, a stereo one into a
    // mono-only effect mixed down
    if (el.inChannels != ch) {
        if (ch == 1 && el.inChannels == 2) std::memcpy(cur + stride, cur, sizeof(float) * frames);
        else if (ch == 2 && el.inChannels == 1)
            for (uint32_t i = 0; i < frames; ++i) cur[i] = 0.5f * (cur[i] + cur[stride + i]);
        ch = el.inChannels;
    }
    const float wetTarget = audioBypass_[k] || el.faulty ? 0.0f : 1.0f;
    const float wetFrom = el.wet;
    const float wetTo = wetTarget > wetFrom ? std::min(wetTarget, wetFrom + wetStep) : std::max(wetTarget, wetFrom - wetStep);
    el.wet = wetTo;
    if (el.kind == Element::Kind::Missing) return ch;
    if (el.kind == Element::Kind::Fader) {
        if (fader)
            for (uint32_t c = 0; c < ch; ++c)
                for (uint32_t i = 0; i < frames; ++i) cur[c * stride + i] *= fader[i];
        return ch;
    }
    // parameters: from where they are towards their value, in a straight line over the block (smoothed)
    for (int p = 0; p < el.paramCount; ++p) {
        const float goal = target(el, p);
        float& now = el.current[static_cast<size_t>(p)];
        ParamValue& v = el.block[static_cast<size_t>(p)];
        if (!el.primed || now == goal) {
            now = goal;
            v.start = v.end = goal;
            continue;
        }
        // a modulated parameter goes where its modulation says over the block (the modulation is smooth already)
        const bool modulated = modded_ && modOn_[el.firstValue + static_cast<size_t>(p)];
        const float smoothing = modulated ? 0.0f : el.smoothing[static_cast<size_t>(p)];
        const float k01 = smoothing <= blockSeconds ? 1.0f : blockSeconds / smoothing;
        float end = now + (goal - now) * k01;
        if (std::fabs(end - goal) <= 1e-6f * std::max(1.0f, std::fabs(goal))) end = goal;
        v.start = now;
        v.end = end;
        now = end;
    }
    el.primed = true;
    const uint32_t outCh = el.outChannels;
    if (wetFrom <= 0.0f && wetTo <= 0.0f) {
        // bypassed: the sound goes past it (a spatializer still makes stereo of it)
        if (outCh == 2 && ch == 1) std::memcpy(cur + stride, cur, sizeof(float) * frames);
        return outCh;
    }
    const bool blend = wetFrom < 1.0f || wetTo < 1.0f;
    if (blend) {
        for (uint32_t c = 0; c < ch; ++c) std::memcpy(dry_.data() + c * stride, cur + c * stride, sizeof(float) * frames);
        if (outCh == 2 && ch == 1) std::memcpy(dry_.data() + stride, cur, sizeof(float) * frames);
    }
    const float* inPtr[2] = {cur, cur + stride};
    float* outPtr[2] = {next, next + stride};
    const float* keyPtr[2] = {nullptr, nullptr};
    const float* const* key = nullptr;
    if (el.sidechain) {
        const float* src = sidechain ? sidechain[k] : nullptr;
        if (src) {
            const uint32_t kc = std::max<uint32_t>(1, keyChannels);
            for (uint32_t i = 0; i < frames; ++i) {
                key_[0][i] = src[i * kc];
                key_[1][i] = src[i * kc + (kc > 1 ? 1 : 0)];
            }
            keyPtr[0] = key_[0].data();
            keyPtr[1] = key_[1].data();
        } else {  // routed, but nothing plays into it: a silent key (not its own input)
            keyPtr[0] = zeros_.data();
            keyPtr[1] = zeros_.data();
        }
        key = keyPtr;
    }
    ProcessContext ctx;
    ctx.in = inPtr;
    ctx.out = outPtr;
    ctx.frames = frames;
    ctx.channels = ch;
    ctx.outChannels = outCh;
    ctx.sampleRate = rate_;
    ctx.params = el.block.data();
    ctx.sidechain = key;
    ctx.transport = transport;
    ctx.spatial = spatial;
    if (el.info && el.info->kind == PluginKind::Instrument) {
        ctx.notes = notes_;
        ctx.noteCount = noteCount_;
    }
    if (g_audioCosts.load(std::memory_order_relaxed)) {
        const uint64_t t0 = audioClockNs();
        el.effect->process(ctx);
        el.costNs.fetch_add(audioClockNs() - t0, std::memory_order_relaxed);
    } else {
        el.effect->process(ctx);
    }
    if (el.info && el.info->kind == PluginKind::Instrument && (instGainFrom_ != 1.0f || instGainTo_ != 1.0f)) {
        const float step = (instGainTo_ - instGainFrom_) / static_cast<float>(frames);
        for (uint32_t c = 0; c < outCh; ++c) {
            float* o = next + c * stride;
            float g = instGainFrom_;
            for (uint32_t i = 0; i < frames; ++i) o[i] *= (g += step);
        }
    }
    // an instrument plays on top of what comes in: the track's sounds
    if (el.info && el.info->kind == PluginKind::Instrument)
        for (uint32_t c = 0; c < outCh; ++c) {
            float* o = next + c * stride;
            const float* i0 = cur + std::min(c, ch - 1) * stride;
            for (uint32_t i = 0; i < frames; ++i) o[i] += i0[i];
        }
    // an effect that outputs NaN or infinity is taken out (its input goes on) and reported once
    bool finite = true;
    for (uint32_t c = 0; c < outCh && finite; ++c) finite = isFinite(next + c * stride, frames);
    if (!finite) {
        el.faulty = true;
        el.wet = 0.0f;
        int none = -1;
        fault_.compare_exchange_strong(none, static_cast<int>(k));
        for (uint32_t c = 0; c < outCh; ++c) std::memcpy(next + c * stride, cur + std::min(c, ch - 1) * stride, sizeof(float) * frames);
    } else if (blend) {
        const float step = (wetTo - wetFrom) / static_cast<float>(frames);
        for (uint32_t c = 0; c < outCh; ++c) {
            float w = wetFrom;
            float* o = next + c * stride;
            const float* d = dry_.data() + c * stride;
            for (uint32_t i = 0; i < frames; ++i, w += step) o[i] = d[i] + (o[i] - d[i]) * w;
        }
    }
    std::swap(cur, next);
    return outCh;
}

void EffectChain::gather(std::vector<Link>& links, float* dst, uint32_t ch, uint32_t frames) {
    const size_t stride = maxFrames_;
    for (uint32_t c = 0; c < ch; ++c) std::memset(dst + c * stride, 0, sizeof(float) * frames);
    for (Link& l : links) {
        const float* src = l.from < 0 ? input_.data() : outputs_[static_cast<size_t>(l.from)].data();
        const uint32_t have = l.from < 0 ? channels_ : elements_[static_cast<size_t>(l.from)]->outChannels;
        const float goal = audio_[l.value], step = (goal - l.now) / static_cast<float>(std::max<uint32_t>(1, frames));
        for (uint32_t c = 0; c < ch; ++c) {
            const float* in = src + std::min(c, have - 1) * stride;
            float* out = dst + c * stride;
            float* line = l.line.data() + static_cast<size_t>(c) * l.delay;
            const bool mix = ch == 1 && have == 2;  // (a stereo sound into a mono output)
            uint32_t at = l.at;
            float g = l.now;
            for (uint32_t i = 0; i < frames; ++i) {
                float x = mix ? 0.5f * (in[i] + in[stride + i]) : in[i];
                if (l.delay) {
                    std::swap(x, line[at]);
                    if (++at >= l.delay) at = 0;
                }
                out[i] += x * (g += step);
            }
            if (c + 1 == ch) l.at = at;
        }
        l.now = goal;
    }
}

void EffectChain::process(const float* io, float* out, uint32_t frames, const float* fader, const float* const* sidechain, const SpatialParams* spatial,
                          const Transport* transport, uint32_t keyChannels) {
    frames = std::min(frames, maxFrames_);
    takeValues();
    const size_t stride = maxFrames_;
    float* cur = a_.data();
    float* next = b_.data();
    uint32_t ch = channels_;
    float* first = graph_ ? input_.data() : cur;
    for (uint32_t c = 0; c < ch; ++c)
        for (uint32_t i = 0; i < frames; ++i) first[c * stride + i] = io[i * ch + c];
    if (graph_) {
        for (const size_t k : order_) {
            ch = inputChannels_[k];
            gather(links_[k], cur, ch, frames);
            ch = runElement(k, cur, next, ch, frames, fader, sidechain, spatial, transport, keyChannels);
            for (uint32_t c = 0; c < ch; ++c) std::memcpy(outputs_[k].data() + c * stride, cur + c * stride, sizeof(float) * frames);
        }
        ch = outChannels_;
        gather(outLinks_, cur, ch, frames);
    } else {
        for (size_t k = 0; k < elements_.size(); ++k) ch = runElement(k, cur, next, ch, frames, fader, sidechain, spatial, transport, keyChannels);
    }
    // the chain's output format
    if (ch == 1 && outChannels_ == 2) std::memcpy(cur + stride, cur, sizeof(float) * frames);
    if (ch == 2 && outChannels_ == 1)
        for (uint32_t i = 0; i < frames; ++i) cur[i] = 0.5f * (cur[i] + cur[stride + i]);
    const uint32_t oc = outChannels_;
    for (uint32_t c = 0; c < oc; ++c)
        for (uint32_t i = 0; i < frames; ++i) out[i * oc + c] = cur[c * stride + i];
}

}  // namespace me::audio
