#include "EventNode.h"

#include "me/core/JobSystem.h"  // kThreads

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86_FP)
#include <xmmintrin.h>
#endif

namespace me::audio {

namespace {

constexpr uint32_t kRing = 256;          // commands in flight per node (more wait in `overflow_`)
constexpr ma_uint64 kEngineChunk = 512;  // frames per graph read (readEngine)

void eventNodeProcess(ma_node* node, const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    // the ma_node_base is the first member of EventNode
    reinterpret_cast<EventNode*>(node)->process(framesIn, frameCountIn, framesOut, frameCountOut);
}

// without inputs: a source, processed whenever its output is read
ma_node_vtable g_sourceVtable = {eventNodeProcess, nullptr, 0, 1, 0};
// with input buses for streamed sounds: processed even while nothing plays into them
ma_node_vtable g_inputVtable = {eventNodeProcess, nullptr, MA_NODE_BUS_COUNT_UNKNOWN, 1,
                                MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT};
// with outputs for sends (several outputs take miniaudio's cached path, which processes a node without inputs only
// when it is told to)
ma_node_vtable g_sourceSendsVtable = {eventNodeProcess, nullptr, 0, MA_NODE_BUS_COUNT_UNKNOWN,
                                      MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT};
ma_node_vtable g_inputSendsVtable = {eventNodeProcess, nullptr, MA_NODE_BUS_COUNT_UNKNOWN, MA_NODE_BUS_COUNT_UNKNOWN,
                                     MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT};
constexpr float kSwapSeconds = 0.01f;

bool seqDone(uint32_t applied, uint32_t seq) { return static_cast<int32_t>(applied - seq) >= 0; }

}  // namespace

EventNode::EventNode(Setup setup)
    : graph_(setup.graph),
      channels_(std::clamp<uint32_t>(setup.channels, 1, 2)),
      tracks_(std::max<uint32_t>(1, setup.tracks) + static_cast<uint32_t>(setup.lanes.size())),
      mainTracks_(std::max<uint32_t>(1, setup.tracks)),
      streamInputs_(setup.streamInputs),
      maxFrames_(std::max<uint32_t>(64, setup.maxFrames)),
      outputs_(std::max<uint32_t>(1, setup.outputs)),
      sampleRate_(setup.sampleRate ? setup.sampleRate : 48000),
      ring_(kRing),
      voices_(std::max<uint32_t>(1, setup.maxVoices)),
      endedFlags_(std::max<uint32_t>(1, setup.maxVoices)),
      trackPeaks_((static_cast<size_t>(std::max<uint32_t>(1, setup.tracks)) + setup.lanes.size()) * 2),
      slots_(std::max<uint32_t>(1, setup.maxVoices)) {
    parents_.assign(mainTracks_, -1);
    for (int parent : setup.lanes) parents_.push_back(std::clamp(parent, 0, static_cast<int>(mainTracks_) - 1));
    for (uint32_t t = mainTracks_; t < tracks_; ++t) stripOrder_.push_back(t);
    for (uint32_t t = 0; t < mainTracks_; ++t) stripOrder_.push_back(t);
    trackCostNs_ = std::make_unique<std::atomic<uint64_t>[]>(tracks_);
    std::memset(&base_, 0, sizeof(base_));
    for (auto& f : endedFlags_) f.store(0, std::memory_order_relaxed);
    for (auto& p : trackPeaks_) p.store(0.0f, std::memory_order_relaxed);
    // chains: the node owns them; the audio thread works with the pointers
    if (setup.chain) {
        chain_ = setup.chain.get();
        chainTail_ = std::max(chainTail_, chain_->tailFrames());
        owned_.push_back(std::move(setup.chain));
    }
    trackChains_.assign(tracks_, nullptr);
    for (size_t t = 0; t < setup.trackChains.size() && t < tracks_; ++t)
        if (setup.trackChains[t]) {
            trackChains_[t] = setup.trackChains[t].get();
            chainTail_ = std::max(chainTail_, trackChains_[t]->tailFrames());
            owned_.push_back(std::move(setup.trackChains[t]));
        }
    audioChain_ = chain_;
    audioTracks_ = trackChains_;
    sends_ = std::move(setup.sends);
    sends_.resize(tracks_);
    fades_.assign(tracks_ + 1, Fade{});
    swapDone_ = std::vector<std::atomic<uint32_t>>(tracks_ + 1);
    for (auto& d : swapDone_) d.store(0, std::memory_order_relaxed);
    bool anySend = false;
    for (const auto& s : sends_) anySend = anySend || !s.empty();
    mix_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    // tracks need buffers of their own when there are several, or a track has a chain or sends
    bool split = tracks_ > 1 || anySend;
    for (EffectChain* c : trackChains_) split = split || c;  // (an instrument is the first element of its track's chain)
    if (split) trackMix_.assign(static_cast<size_t>(maxFrames_) * 2 * tracks_, 0.0f);
    fader_.assign(maxFrames_, 1.0f);
    keys_.assign(64, nullptr);
    notes_.reserve(1024);
    blockNotes_.reserve(1024);
    trackGainNow_.assign(tracks_, 1.0f);
    trackGainTo_.assign(tracks_, 1.0f);
    instGainNow_.assign(tracks_, -1.0f);
    instGainTo_.assign(tracks_, 1.0f);
    trackRate_.assign(tracks_, 1.0);
    trackLevels_.assign(tracks_, 0.0f);
    if (setup.mods && !setup.mods->empty()) {
        mods_ = audioMods_ = setup.mods.get();
        ownedMods_.push_back(std::move(setup.mods));
    }
    auto lines = [&](std::vector<Align>& out, const std::vector<uint32_t>& delays) {
        out.resize(tracks_);
        for (uint32_t t = 0; t < tracks_ && t < delays.size(); ++t) {
            out[t].frames = delays[t];
            out[t].line.assign(static_cast<size_t>(delays[t]) * 2, 0.0f);
        }
    };
    lines(align_, setup.trackDelays);
    lines(direct_, setup.directDelays);
    swapIn_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    swapOut_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    out2_.assign(static_cast<size_t>(maxFrames_) * 2, 0.0f);
    std::vector<ma_uint32> inChannels(streamInputs_, channels_);
    std::vector<ma_uint32> outChannels(outputs_, 2);
    ma_node_config nc = ma_node_config_init();
    nc.vtable = streamInputs_ ? (outputs_ > 1 ? &g_inputSendsVtable : &g_inputVtable) : (outputs_ > 1 ? &g_sourceSendsVtable : &g_sourceVtable);
    nc.inputBusCount = streamInputs_;
    nc.pInputChannels = streamInputs_ ? inChannels.data() : nullptr;
    nc.outputBusCount = outputs_;
    nc.pOutputChannels = outChannels.data();
    valid_ = graph_ && ma_node_init(graph_, &nc, nullptr, &base_) == MA_SUCCESS;
}

EventNode::~EventNode() {
    // detaching waits until the audio thread is not reading the node: nothing of it is used after this
    if (valid_) ma_node_uninit(&base_, nullptr);
}

// ------------------------------------------------------------------------------------ control thread

void EventNode::push(Command& c) {
    c.seq = ++issued_;
    if (!overflow_.empty() || !valid_) {
        overflow_.push_back(c);
        collect();
        return;
    }
    const uint32_t head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) >= kRing) {
        overflow_.push_back(c);
        return;
    }
    ring_[head % kRing] = c;
    head_.store(head + 1, std::memory_order_release);
}

bool EventNode::collect() {
    // what did not fit in the ring goes now, in order
    size_t sent = 0;
    while (sent < overflow_.size()) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= kRing) break;
        ring_[head % kRing] = overflow_[sent++];
        head_.store(head + 1, std::memory_order_release);
    }
    if (sent) overflow_.erase(overflow_.begin(), overflow_.begin() + static_cast<std::ptrdiff_t>(sent));
    const uint32_t done = applied();
    std::erase_if(kept_, [&](const auto& k) { return seqDone(done, k.first); });
    // modulation programs replaced: freed once the audio thread took the new one
    std::erase_if(retiredMods_, [&](const RetiredMods& r) {
        if (!seqDone(done, r.seq)) return false;
        std::erase_if(ownedMods_, [&](const std::unique_ptr<ModProgram>& p) { return p.get() == r.mods; });
        return true;
    });
    // chains replaced: freed once the audio thread finished crossfading from them
    std::erase_if(retired_, [&](const Retired& r) {
        if (!seqDone(done, r.seq) || !seqDone(swapDone_[static_cast<size_t>(r.slot + 1)].load(std::memory_order_acquire), r.seq)) return false;
        std::erase_if(owned_, [&](const std::unique_ptr<EffectChain>& c) { return c.get() == r.chain; });
        return true;
    });
    bool freed = false;
    for (Slot& s : slots_)
        if (s.taken && s.releasedAt && seqDone(done, s.releasedAt)) {
            s.taken = false;
            s.releasedAt = 0;
            freed = true;
        }
    return freed;
}

void EventNode::keep(std::shared_ptr<const void> data) {
    if (data) kept_.emplace_back(issued_, std::move(data));
}

int EventNode::acquire() {
    for (size_t i = 0; i < slots_.size(); ++i)
        if (!slots_[i].taken) {
            slots_[i].taken = true;
            slots_[i].releasedAt = 0;
            endedFlags_[i].store(0, std::memory_order_relaxed);  // its previous voice is gone (its Kill was applied)
            return static_cast<int>(i);
        }
    if (collect()) return acquire();
    return -1;
}

void EventNode::start(const VoiceStart& v) {
    Command c;
    c.op = Op::Start;
    c.slot = v.slot;
    c.start = v;
    push(c);
}

void EventNode::setStop(int slot, Frame stopFrame, Frame fadeFrames, FadeCurve curve) {
    Command c;
    c.op = Op::Stop;
    c.slot = slot;
    c.frame = stopFrame;
    c.frames = fadeFrames;
    c.curve = curve;
    push(c);
}

void EventNode::setLoop(int slot, bool loop) {
    Command c;
    c.op = Op::Loop;
    c.slot = slot;
    c.value = loop ? 1.0f : 0.0f;
    push(c);
}

void EventNode::setVoiceGain(int slot, float gain) {
    Command c;
    c.op = Op::Gain;
    c.slot = slot;
    c.value = gain;
    push(c);
}

void EventNode::setTrackGain(int track, float gain) {
    Command c;
    c.op = Op::TrackGain;
    c.slot = track;
    c.value = gain;
    push(c);
}

void EventNode::setVoiceRate(int slot, double rate) {
    Command c;
    c.op = Op::Rate;
    c.slot = slot;
    c.rate = rate;
    push(c);
}

void EventNode::release(int slot) {
    if (slot < 0 || slot >= static_cast<int>(slots_.size()) || !slots_[static_cast<size_t>(slot)].taken) return;
    Command c;
    c.op = Op::Kill;
    c.slot = slot;
    push(c);
    slots_[static_cast<size_t>(slot)].releasedAt = c.seq;
}

bool EventNode::ended(int slot) const {
    return slot >= 0 && slot < static_cast<int>(endedFlags_.size()) && endedFlags_[static_cast<size_t>(slot)].load(std::memory_order_acquire) != 0;
}

void EventNode::setGain(float gain) {
    Command c;
    c.op = Op::EventGain;
    c.value = gain;
    push(c);
}

void EventNode::fade(float from, float to, Frame frames, Frame startFrame) {
    Command c;
    c.op = Op::EventFade;
    c.value = from;
    c.value2 = to;
    c.frames = std::max<Frame>(1, frames);
    c.frame = startFrame;
    push(c);
}

float EventNode::takeTrackPeak(int track, int channel) {
    const size_t i = static_cast<size_t>(track) * 2 + static_cast<size_t>(channel);
    return track >= 0 && channel >= 0 && channel < 2 && i < trackPeaks_.size() ? trackPeaks_[i].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
}

void EventNode::swapChain(int track, std::unique_ptr<EffectChain> chain) {
    if (track < -1 || track >= static_cast<int>(tracks_)) return;
    EffectChain*& current = track < 0 ? chain_ : trackChains_[static_cast<size_t>(track)];
    Command c;
    c.op = Op::SwapChain;
    c.slot = track;
    c.chainPtr = chain.get();
    EffectChain* old = current;
    current = chain.get();
    if (chain) {
        chainTail_ = std::max(chainTail_, chain->tailFrames());
        owned_.push_back(std::move(chain));
    }
    push(c);
    if (old) retired_.push_back({track, c.seq, old});
}

void EventNode::swapMods(std::unique_ptr<ModProgram> mods) {
    if (mods && mods->empty()) mods.reset();
    if (!mods && !mods_) return;
    Command c;
    c.op = Op::SwapMods;
    c.modsPtr = mods.get();
    ModProgram* old = mods_;
    mods_ = mods.get();
    if (mods) ownedMods_.push_back(std::move(mods));
    push(c);
    if (old) retiredMods_.push_back({c.seq, old});
}

void EventNode::setClock(Frame baseFrame, bool loopRegion, double loopStart, double loopEnd, int releasedPass) {
    Command c;
    c.op = Op::Clock;
    c.frame = baseFrame;
    c.send = loopRegion ? 1 : 0;
    c.loopStart = loopStart;
    c.loopEnd = loopEnd;
    c.slot = releasedPass;
    push(c);
}

void EventNode::note(int track, Frame frame, int key, int velocity) {
    Command c;
    c.op = Op::Note;
    c.slot = track;
    c.frame = frame;
    c.send = key;
    c.value = static_cast<float>(velocity);
    push(c);
}

void EventNode::dropNotes(Frame from) {
    Command c;
    c.op = Op::DropNotes;
    c.frame = from;
    push(c);
}

void EventNode::click(Frame frame, bool accent) {
    Command c;
    c.op = Op::Click;
    c.frame = frame;
    c.send = accent ? 1 : 0;
    push(c);
}

void EventNode::setRelease(Frame frame) {
    Command c;
    c.op = Op::Release;
    c.frame = frame;
    push(c);
}

void EventNode::setSendGain(int track, int send, float gain) {
    Command c;
    c.op = Op::SendGain;
    c.slot = track;
    c.send = send;
    c.value = gain;
    push(c);
}

std::string EventNode::takeFault() {
    auto name = [](EffectChain* chain, int element) -> std::string {
        const PluginInfo* info = chain->info(element);
        return info ? info->id : "?";
    };
    if (chain_)
        if (const int f = chain_->takeFault(); f >= 0) return name(chain_, f);
    for (EffectChain* c : trackChains_)
        if (c)
            if (const int f = c->takeFault(); f >= 0) return name(c, f);
    return {};
}

void EventNode::setSpatial(const SpatialParams& p) {
    while (spatialLock_.test_and_set(std::memory_order_acquire)) {
    }
    spatialShared_ = p;
    spatialLock_.clear(std::memory_order_release);
}

// ------------------------------------------------------------------------------------ audio thread

void EventNode::drain(Frame now) {
    const uint32_t head = head_.load(std::memory_order_acquire);
    uint32_t tail = tail_.load(std::memory_order_relaxed);
    if (tail == head) return;
    uint32_t last = 0;
    while (tail != head) {
        const Command& c = ring_[tail % kRing];
        apply(c, now);
        last = c.seq;
        ++tail;
    }
    tail_.store(tail, std::memory_order_release);
    applied_.store(last, std::memory_order_release);
}

void EventNode::apply(const Command& c, Frame now) {
    Voice* v = c.slot >= 0 && c.slot < static_cast<int>(voices_.size()) ? &voices_[static_cast<size_t>(c.slot)] : nullptr;
    switch (c.op) {
        case Op::Start: {
            if (!v) break;
            const VoiceStart& s = c.start;
            *v = Voice{};
            v->active = s.source.samples && s.source.frames > 0;
            v->track = s.track;
            v->source = s.source;
            v->startFrame = s.startFrame;
            v->position = s.position;
            v->rate = s.rate;
            v->loop = s.loop;
            v->reverse = s.reverse;
            v->fadeInStart = s.fadeInStart;
            v->fadeInFrames = s.fadeInFrames;
            v->fadeInFrom = s.fadeInFrom;
            v->fadeInCurve = s.fadeInCurve;
            v->stopFrame = s.stopFrame;
            v->fadeOutFrames = s.fadeOutFrames;
            v->fadeOutCurve = s.fadeOutCurve;
            v->gain = v->gainTarget = s.gain;
            if (!v->active) endedFlags_[static_cast<size_t>(c.slot)].store(1, std::memory_order_release);
            break;
        }
        case Op::Stop:
            if (v) {
                v->stopFrame = c.frame;
                v->fadeOutFrames = c.frames;
                v->fadeOutCurve = c.curve;
            }
            break;
        case Op::Loop:
            if (v) v->loop = c.value != 0.0f;
            break;
        case Op::Gain:
            if (v) v->gainTarget = c.value;
            break;
        case Op::TrackGain:
            if (c.slot >= 0 && c.slot < static_cast<int>(tracks_)) {
                instGainTo_[static_cast<size_t>(c.slot)] = c.value;
                if (instGainNow_[static_cast<size_t>(c.slot)] < 0.0f) instGainNow_[static_cast<size_t>(c.slot)] = c.value;
            }
            break;
        case Op::Rate:
            if (v) v->rate = c.rate;
            break;
        case Op::Kill:
            if (v) v->active = false;
            break;
        case Op::EventGain:
            gainTarget_ = c.value;
            if (!gainSet_) gain_ = gainTarget_;  // the first value holds from the first sample
            gainSet_ = true;
            break;
        case Op::EventFade:
            fadeFrom_ = c.value;
            fadeTo_ = c.value2;
            fadeFrames_ = c.frames;
            fadeStart_ = c.frame < 0 ? now : c.frame;
            fadePending_ = true;
            break;
        case Op::SwapChain: {
            const size_t s = static_cast<size_t>(c.slot + 1);
            Fade& f = fades_[s];
            EffectChain*& current = c.slot < 0 ? audioChain_ : audioTracks_[static_cast<size_t>(c.slot)];
            if (f.old) swapDone_[s].store(f.seq, std::memory_order_release);  // a crossfade that was going on: the older chain is let go now
            f.old = current;
            f.seq = c.seq;
            f.total = std::max<uint32_t>(1, static_cast<uint32_t>(kSwapSeconds * static_cast<float>(sampleRate_)));
            f.left = f.old ? f.total : 0;
            current = c.chainPtr;
            if (!f.old) swapDone_[s].store(c.seq, std::memory_order_release);
            break;
        }
        case Op::SendGain:
            if (c.slot >= 0 && c.slot < static_cast<int>(sends_.size()) && c.send >= 0 && c.send < static_cast<int>(sends_[static_cast<size_t>(c.slot)].size()))
                sends_[static_cast<size_t>(c.slot)][static_cast<size_t>(c.send)].second = c.value;
            break;
        case Op::SwapMods: {
            // what the old program moved goes back to its own value (the new one sets its targets this block)
            if (audioChain_) audioChain_->clearMods();
            for (EffectChain* t : audioTracks_)
                if (t) t->clearMods();
            if (c.modsPtr && audioMods_) c.modsPtr->carry(*audioMods_);
            if (!audioMods_) modsPrimed_ = false;
            audioMods_ = c.modsPtr;
            std::fill(trackGainTo_.begin(), trackGainTo_.end(), 1.0f);
            std::fill(trackRate_.begin(), trackRate_.end(), 1.0);
            eventGainTo_ = 1.0f;
            eventRate_ = 1.0;
            break;
        }
        case Op::Clock:
            clockBase_ = c.frame;
            clockLoop_ = c.send != 0;
            clockLoopStart_ = c.loopStart;
            clockLoopEnd_ = c.loopEnd;
            clockPass_ = c.slot;
            clockSet_ = true;
            break;
        case Op::Release:
            if (releaseFrame_ < 0) releaseFrame_ = c.frame;
            break;
        case Op::Note:
            if (notes_.size() < notes_.capacity()) notes_.push_back({c.frame, c.slot, static_cast<uint8_t>(std::clamp(c.send, 0, 255)), static_cast<uint8_t>(std::clamp(static_cast<int>(c.value), 0, 127))});
            break;
        case Op::DropNotes:
            std::erase_if(notes_, [&](const PendingNote& n) { return n.frame >= c.frame && n.velocity > 0; });
            break;
        case Op::Click:
            for (Click& k : clicks_)
                if (!k.active) {
                    k = {c.frame, c.send != 0, true};
                    break;
                }
            break;
    }
}

void EventNode::runChain(int slot, float* io, float* out, uint32_t frames, const float* fader) {
    if (costing_ && slot >= 0) {
        costing_ = false;
        const uint64_t t0 = audioClockNs();
        runChain(slot, io, out, frames, fader);
        trackCostNs_[static_cast<size_t>(slot)].fetch_add(audioClockNs() - t0, std::memory_order_relaxed);
        costing_ = true;
        return;
    }
    EffectChain* chain = slot < 0 ? audioChain_ : audioTracks_[static_cast<size_t>(slot)];
    Fade& f = fades_[static_cast<size_t>(slot + 1)];
    const uint32_t inCh = chain ? chain->channels() : (f.old ? f.old->channels() : channels_);
    const uint32_t outCh = chain ? chain->outChannels() : (f.old ? f.old->outChannels() : inCh);
    if (f.old) std::memcpy(swapIn_.data(), io, sizeof(float) * frames * inCh);
    // what keys its elements: tracks of this event (their buffers, before their own chains if they come later)
    const float* const* keys = nullptr;
    if (chain) {
        const int n = std::min<int>(chain->count(), static_cast<int>(keys_.size()));
        bool any = false;
        for (int e = 0; e < n; ++e) {
            const int t = chain->keyTrack(e);
            keys_[static_cast<size_t>(e)] = t >= 0 && t < static_cast<int>(tracks_) ? (trackMix_.empty() ? mix_.data() : trackMix_.data() + static_cast<size_t>(t) * maxFrames_ * 2) : nullptr;
            any = any || keys_[static_cast<size_t>(e)];
        }
        if (any) keys = keys_.data();
    }
    if (chain) chain->process(io, out, frames, fader, keys, &spatialAudio_, nullptr, channels_);
    else if (out != io) std::memcpy(out, io, sizeof(float) * frames * inCh);
    if (!f.old) return;
    // crossfade from the chain this one replaced (its output in swapOut_)
    f.old->process(swapIn_.data(), swapOut_.data(), frames, fader, nullptr, &spatialAudio_);
    const uint32_t oldOut = f.old->outChannels();
    for (uint32_t i = 0; i < frames; ++i) {
        const float w = f.left > 0 ? static_cast<float>(f.left) / static_cast<float>(f.total) : 0.0f;  // weight of the old one
        if (f.left > 0) --f.left;
        for (uint32_t c = 0; c < outCh; ++c) {
            const float o = swapOut_[i * oldOut + std::min(c, oldOut - 1)];
            out[i * outCh + c] = out[i * outCh + c] * (1.0f - w) + o * w;
        }
    }
    if (f.left == 0) {
        f.old = nullptr;
        swapDone_[static_cast<size_t>(slot + 1)].store(f.seq, std::memory_order_release);
    }
}

void EventNode::runMods(Frame now, uint32_t frames) {
    ModProgram* p = audioMods_;
    modsActive_ = p != nullptr;
    if (!p) return;
    const double rate = static_cast<double>(sampleRate_);
    ModProgram::Clock clock;
    clock.blockSeconds = static_cast<double>(frames) / rate;
    const double tau = clockSet_ ? static_cast<double>(now - clockBase_) / rate : 0.0;
    clock.sinceStart = std::max(0.0, tau);
    clock.timeline = clock.sinceStart;
    if (clockLoop_ && clockLoopEnd_ > clockLoopStart_ && tau >= clockLoopEnd_ && clockPass_ > 0) {
        // where the playhead is in the loop region (as the engine's timeline: pass k from loopEnd on)
        const double r = clockLoopEnd_ - clockLoopStart_;
        const int k = std::min(1 + static_cast<int>(std::floor((tau - clockLoopEnd_) / r)), clockPass_);
        const double passStart = clockLoopEnd_ + (k - 1) * r;
        clock.timeline = clockLoopStart_ + (tau - passStart);
    }
    clock.sinceRelease = releaseFrame_ >= 0 && now >= releaseFrame_ ? static_cast<double>(now - releaseFrame_) / rate : -1.0;
    clock.trackLevels = trackLevels_.data();
    p->run(clock);
    for (uint32_t t = 0; t < tracks_; ++t) {
        trackGainTo_[t] = 1.0f;
        trackRate_[t] = 1.0;
    }
    eventGainTo_ = 1.0f;
    eventRate_ = 1.0;
    for (const ModProgram::Target& t : p->targets()) {
        switch (t.kind) {
            case ModTargetKind::EventVolume: eventGainTo_ = std::pow(10.0f, std::clamp(t.value, -120.0f, 24.0f) / 20.0f); break;
            case ModTargetKind::EventPitch: eventRate_ = std::exp2(static_cast<double>(std::clamp(t.value, -48.0f, 48.0f)) / 12.0); break;
            case ModTargetKind::TrackVolume:
                if (t.track >= 0 && t.track < static_cast<int>(tracks_)) trackGainTo_[static_cast<size_t>(t.track)] = std::pow(10.0f, std::clamp(t.value, -120.0f, 24.0f) / 20.0f);
                break;
            case ModTargetKind::TrackPitch:
                if (t.track >= 0 && t.track < static_cast<int>(tracks_)) trackRate_[static_cast<size_t>(t.track)] = std::exp2(static_cast<double>(std::clamp(t.value, -48.0f, 48.0f)) / 12.0);
                break;
            case ModTargetKind::Param: {
                EffectChain* c = t.track < 0 ? audioChain_ : (t.track < static_cast<int>(audioTracks_.size()) ? audioTracks_[static_cast<size_t>(t.track)] : nullptr);
                if (c) c->setMod(t.element, t.param, t.value, t.unit, t.min, t.max);
                // the track's instrument: the note clips with effects of their own play a copy of it
                if (c && c->instrument() && t.element == 0 && t.track < static_cast<int>(mainTracks_))
                    for (uint32_t l = mainTracks_; l < tracks_; ++l)
                        if (parents_[l] == t.track && audioTracks_[l] && audioTracks_[l]->instrument()) audioTracks_[l]->setMod(0, t.param, t.value, t.unit, t.min, t.max);
                break;
            }
            default: break;
        }
    }
    for (uint32_t l = mainTracks_; l < tracks_; ++l) trackRate_[l] = trackRate_[static_cast<size_t>(parents_[l])];
    if (!modsPrimed_) {
        trackGainNow_ = trackGainTo_;  // (same size: no allocation)
        eventGainNow_ = eventGainTo_;
        modsPrimed_ = true;
    }
}

bool EventNode::render(Voice& v, Frame now, uint32_t frames, float* buffer, double rateScale) {
    const Frame end = now + frames;
    if (v.stopFrame && v.stopFrame <= now) return false;
    if (v.startFrame >= end) return true;  // later
    const uint32_t first = v.startFrame > now ? static_cast<uint32_t>(v.startFrame - now) : 0u;
    if (!v.begun) {  // where the sound is at the first frame it plays: it may have started earlier (made real late)
        const Frame at = now + first;
        if (at > v.startFrame) v.position += static_cast<double>(at - v.startFrame) * v.rate * rateScale;
        v.begun = true;
    }
    const double length = static_cast<double>(v.source.frames);
    const uint64_t n = v.source.frames;
    const uint32_t srcCh = v.source.channels;
    const float* s = v.source.samples;
    const float gainStep = (v.gainTarget - v.gain) / static_cast<float>(frames);
    float gain = v.gain + gainStep * static_cast<float>(first);
    const bool fadingIn = v.fadeInFrames > 0;
    const bool hasStop = v.stopFrame > 0;
    const Frame fadeOutFrom = hasStop ? v.stopFrame - v.fadeOutFrames : 0;
    const double step = v.rate * rateScale;  // source frames per output frame (pitch, and its modulation)
    float* out = buffer + static_cast<size_t>(first) * channels_;
    for (uint32_t k = first; k < frames; ++k, out += channels_, gain += gainStep) {
        const Frame f = now + k;
        if (hasStop && f >= v.stopFrame) {
            v.gain = v.gainTarget;
            return false;
        }
        double pos = v.position;
        if (pos >= length) {
            if (!v.loop) {
                v.gain = v.gainTarget;
                return false;
            }
            pos = std::fmod(pos, length);
            v.position = pos;
        }
        // the interpolation runs one source frame behind (from silence before the first sample), as miniaudio's
        // resampler did: what played through it before sounds the same now
        const bool before = pos < 0.0;
        const uint64_t i0 = before ? 0 : static_cast<uint64_t>(pos);
        const float frac = static_cast<float>(before ? pos + 1.0 : pos - static_cast<double>(i0));
        uint64_t i1 = before ? 0 : i0 + 1;
        const bool haveNext = i1 < n || v.loop;
        if (i1 >= n) i1 = 0;
        const uint64_t r0 = v.reverse ? n - 1 - i0 : i0;
        const uint64_t r1 = v.reverse ? n - 1 - i1 : i1;
        float env = gain;
        if (fadingIn) {
            const Frame into = f - v.fadeInStart;
            if (into < v.fadeInFrames) env *= fadeGain(v.fadeInCurve, v.fadeInFrom + (1.0f - v.fadeInFrom) * static_cast<float>(into) / static_cast<float>(v.fadeInFrames));
        }
        if (hasStop && v.fadeOutFrames > 0 && f >= fadeOutFrom)
            env *= fadeGain(v.fadeOutCurve, static_cast<float>(v.stopFrame - f) / static_cast<float>(v.fadeOutFrames));
        if (srcCh == 1) {
            const float a = before ? 0.0f : s[r0], b = haveNext ? s[r1] : 0.0f;
            const float x = (a + (b - a) * frac) * env;
            out[0] += x;
            if (channels_ == 2) out[1] += x;
        } else {
            const float* p0 = s + r0 * srcCh;
            const float* p1 = s + r1 * srcCh;
            const float a0 = before ? 0.0f : p0[0], a1 = before ? 0.0f : p0[1];
            const float l = a0 + ((haveNext ? p1[0] : 0.0f) - a0) * frac;
            const float r = a1 + ((haveNext ? p1[1] : 0.0f) - a1) * frac;
            if (channels_ == 2) {
                out[0] += l * env;
                out[1] += r * env;
            } else {
                out[0] += 0.5f * (l + r) * env;
            }
        }
        v.position = pos + step;
    }
    v.gain = v.gainTarget;
    return true;
}

void EventNode::process(const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    costing_ = g_audioCosts.load(std::memory_order_relaxed);
    if (!costing_) return processBlock(framesIn, frameCountIn, framesOut, frameCountOut);
    const uint64_t t0 = audioClockNs();
    processBlock(framesIn, frameCountIn, framesOut, frameCountOut);
    costNs_.fetch_add(audioClockNs() - t0, std::memory_order_relaxed);
    costBlocks_.fetch_add(1, std::memory_order_relaxed);
}

void EventNode::delay(Align& a, float* buffer, uint32_t frames) {
    const uint32_t ch = channels_;
    for (uint32_t k = 0; k < frames; ++k) {
        for (uint32_t c = 0; c < ch; ++c) std::swap(a.line[static_cast<size_t>(a.at) * 2 + c], buffer[k * ch + c]);
        if (++a.at >= a.frames) a.at = 0;
    }
}

void EventNode::processBlock(const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    const uint32_t frames = std::min<uint32_t>(*frameCountOut, maxFrames_);
    const Frame now = static_cast<Frame>(ma_node_graph_get_time(graph_));
    drain(now);
    runMods(now, frames);
    for (uint32_t o = 1; o < outputs_; ++o)
        if (framesOut[o]) std::memset(framesOut[o], 0, sizeof(float) * (*frameCountOut) * 2);
    float* mix = mix_.data();
    const size_t samples = static_cast<size_t>(frames) * channels_;
    const size_t stride = static_cast<size_t>(maxFrames_) * 2;  // between tracks in trackMix_
    std::memset(mix, 0, sizeof(float) * samples);
    const bool split = !trackMix_.empty();  // else the only track is the mix
    if (split)
        for (uint32_t t = 0; t < tracks_; ++t) std::memset(trackMix_.data() + t * stride, 0, sizeof(float) * samples);
    auto trackBuffer = [&](int track) {
        return split ? trackMix_.data() + static_cast<size_t>(std::clamp<int>(track, 0, static_cast<int>(tracks_) - 1)) * stride : mix;
    };
    for (size_t i = 0; i < voices_.size(); ++i) {
        Voice& v = voices_[i];
        if (!v.active) continue;
        const double rateScale = modsActive_ ? trackRate_[static_cast<size_t>(std::clamp<int>(v.track, 0, static_cast<int>(tracks_) - 1))] * eventRate_ : 1.0;
        if (!render(v, now, frames, trackBuffer(v.track), rateScale)) {
            v.active = false;
            endedFlags_[i].store(1, std::memory_order_release);
        }
    }
    // streamed sounds, already at their voice's and track's volume
    if (streamInputs_ && framesIn) {
        const uint32_t inFrames = frameCountIn ? std::min<uint32_t>(frames, frameCountIn[0]) : frames;
        for (uint32_t t = 0; t < streamInputs_; ++t) {
            const float* in = framesIn[t];
            if (!in) continue;
            float* dst = trackBuffer(static_cast<int>(t));
            for (uint32_t k = 0; k < inFrames * channels_; ++k) dst[k] += in[k];
        }
    }
    const bool meter = metering_.load(std::memory_order_relaxed);
    // the notes of this block are handed out below; the later ones stay
    struct NotesDone {
        std::vector<PendingNote>& notes;
        Frame end;
        ~NotesDone() {
            std::erase_if(notes, [&](const PendingNote& n) { return n.frame < end; });
        }
    } notesDone{notes_, now + frames};
    for (uint32_t n = 0; n < (split ? tracks_ : 1u); ++n) {
        const uint32_t t = split ? stripOrder_[n] : 0u;
        const bool lane = parents_[t] >= 0;
        float* tb = split ? trackMix_.data() + t * stride : mix;
        // (sounds that play straight into a track wait for the latency of its lanes)
        if (!lane && direct_[t].frames > 0) delay(direct_[t], tb, frames);
        if (!lane && tracks_ > mainTracks_)
            for (uint32_t l = mainTracks_; l < tracks_; ++l) {
                if (parents_[l] != static_cast<int>(t)) continue;
                const float* from = trackMix_.data() + l * stride;
                const float step = (instGainTo_[l] - std::max(0.0f, instGainNow_[l])) / static_cast<float>(std::max<uint32_t>(1, frames));
                float g = std::max(0.0f, instGainNow_[l]);
                for (uint32_t k = 0; k < frames; ++k) {
                    g += step;
                    for (uint32_t c = 0; c < channels_; ++c) tb[k * channels_ + c] += from[k * channels_ + c] * g;
                }
                instGainNow_[l] = instGainTo_[l];
            }
        // the track's modulated volume (before its chain, where the track's own volume is)
        if (modsActive_ && (trackGainNow_[t] != 1.0f || trackGainTo_[t] != 1.0f)) {
            const float from = trackGainNow_[t], step = (trackGainTo_[t] - from) / static_cast<float>(std::max<uint32_t>(1, frames));
            for (uint32_t k = 0; k < frames; ++k) {
                const float g = from + step * static_cast<float>(k + 1);
                for (uint32_t c = 0; c < channels_; ++c) tb[k * channels_ + c] *= g;
            }
            trackGainNow_[t] = trackGainTo_[t];
        }
        // its instrument's notes of this block, in time order (an "all off" note sends note-offs for every key)
        if (split && audioTracks_[t] && audioTracks_[t]->instrument()) {
            blockNotes_.clear();
            for (const PendingNote& n : notes_)
                if (n.track == static_cast<int>(t) && n.frame < now + frames) {
                    const uint32_t offset = n.frame > now ? static_cast<uint32_t>(n.frame - now) : 0u;
                    if (n.key == 255) {
                        for (int k = 0; k < 128 && blockNotes_.size() < blockNotes_.capacity(); ++k) blockNotes_.push_back({offset, static_cast<uint8_t>(k), 0, 0});
                    } else if (blockNotes_.size() < blockNotes_.capacity()) {
                        blockNotes_.push_back({offset, n.key, n.velocity, 0});
                    }
                }
            std::stable_sort(blockNotes_.begin(), blockNotes_.end(), [](const NoteEvent& a, const NoteEvent& b) { return a.offset < b.offset; });
            audioTracks_[t]->setNotes(blockNotes_.data(), static_cast<uint32_t>(blockNotes_.size()));
        }
        if (split && !lane && audioTracks_[t] && audioTracks_[t]->instrument()) {  // its volume, mute, layer and modulated volume
            const float from = std::max(0.0f, instGainNow_[t]) * trackGainNow_[t], to = instGainTo_[t] * trackGainTo_[t];
            audioTracks_[t]->setInstrumentGain(instGainNow_[t] < 0.0f ? to : from, to);
            instGainNow_[t] = instGainTo_[t];
        }
        if (split && (audioTracks_[t] || fades_[t + 1].old)) runChain(static_cast<int>(t), tb, tb, frames, nullptr);
        if (split && audioTracks_[t]) audioTracks_[t]->setNotes(nullptr, 0);
        // its level, for followers of the next block
        if (audioMods_ && t < audioMods_->followedTracks().size() && audioMods_->followedTracks()[t]) {
            float sum = 0.0f;
            for (size_t k = 0; k < samples; ++k) sum += tb[k] * tb[k];
            trackLevels_[t] = std::sqrt(sum / static_cast<float>(std::max<size_t>(1, samples)));
        }
        // a track whose chain has less latency than another's waits for it
        if (align_[t].frames > 0) delay(align_[t], tb, frames);
        // what the track sends to buses (outputs 1..), after its chain
        if (split)
            for (const auto& [output, gain] : sends_[t]) {
                if (output <= 0 || output >= static_cast<int>(outputs_) || !framesOut[output]) continue;
                float* o = framesOut[output];
                if (channels_ == 2)
                    for (size_t k = 0; k < samples; ++k) o[k] += tb[k] * gain;
                else
                    for (uint32_t k = 0; k < frames; ++k) o[k * 2] += tb[k] * gain, o[k * 2 + 1] += tb[k] * gain;
            }
        if (meter) {
            float peak[2] = {0.0f, 0.0f};
            for (size_t k = 0; k < samples; ++k) peak[k % channels_] = std::max(peak[k % channels_], std::fabs(tb[k]));
            if (channels_ == 1) peak[1] = peak[0];
            for (int c = 0; c < 2; ++c) {
                std::atomic<float>& p = trackPeaks_[t * 2 + static_cast<size_t>(c)];
                if (peak[c] > p.load(std::memory_order_relaxed)) p.store(peak[c], std::memory_order_relaxed);
            }
        }
        if (split && !lane)
            for (size_t k = 0; k < samples; ++k) mix[k] += tb[k];
    }
    // the event's gain (ramped) and fade (linear, as a sound group's fader): the fader's curve for this block
    const float gainStep = (gainTarget_ - gain_) / static_cast<float>(std::max<uint32_t>(1, frames));
    float gain = gain_;
    const bool fading = fadePending_ || fadeNow_ != 1.0f;
    // the event's modulated volume rides on the gain
    const bool modGain = modsActive_ || eventGainNow_ != 1.0f;
    const float modFrom = eventGainNow_, modStep = (eventGainTo_ - eventGainNow_) / static_cast<float>(std::max<uint32_t>(1, frames));
    // a chain that is only the fader and the spatializer (a 3D event without effects) runs directly: the gain is
    // applied here as for a 2D event
    const bool direct = audioChain_ && !fades_[0].old && audioChain_->hasFader() && audioChain_->direct();
    const bool chained = (audioChain_ || fades_[0].old) && !direct;
    for (uint32_t k = 0; k < frames; ++k, gain += gainStep) {
        float g = gain;
        if (modGain) g *= modFrom + modStep * static_cast<float>(k + 1);
        if (fading) {
            const Frame f = now + k;
            if (fadePending_ && f >= fadeStart_) {
                if (fadeFrom_ < 0.0f) fadeFrom_ = fadeNow_;
                const Frame into = f - fadeStart_;
                if (into >= fadeFrames_) {
                    fadeNow_ = fadeTo_;
                    fadePending_ = false;
                } else {
                    fadeNow_ = fadeFrom_ + (fadeTo_ - fadeFrom_) * static_cast<float>(into) / static_cast<float>(fadeFrames_);
                }
            }
            g *= fadeNow_;
        }
        if (chained) {
            fader_[k] = g;
            continue;
        }
        if (g == 1.0f) continue;
        for (uint32_t c = 0; c < channels_; ++c) mix[k * channels_ + c] *= g;
    }
    gain_ = gainTarget_;
    eventGainNow_ = modsActive_ ? eventGainTo_ : 1.0f;
    float* out = framesOut[0];
    // what still sounds when nothing plays in: effects' tails keep the instance (and its node) alive
    if (chainTail_ > 0) {
        float level = 0.0f;
        for (size_t k = 0; k < samples; ++k) level = std::max(level, std::fabs(mix[k]));
        silentFrames_ = level > 1e-6f ? 0 : silentFrames_ + frames;
    }
    if (chained || direct) {
        if (!spatialLock_.test_and_set(std::memory_order_acquire)) {
            spatialAudio_ = spatialShared_;
            spatialLock_.clear(std::memory_order_release);
        }
    }
    if (direct && audioChain_->processDirect(mix, out, frames, &spatialAudio_)) {
        // done
    } else if (direct) {  // it could not (a parameter moving, bypass): the full chain, the gain already applied
        std::fill(fader_.begin(), fader_.begin() + frames, 1.0f);
        runChain(-1, mix, out2_.data(), frames, fader_.data());
        const uint32_t outCh = audioChain_->outChannels();
        for (uint32_t k = 0; k < frames; ++k) out[k * 2] = out2_[k * outCh], out[k * 2 + 1] = out2_[k * outCh + (outCh > 1 ? 1 : 0)];
    } else if (chained) {
        const uint32_t outCh = audioChain_ ? audioChain_->outChannels() : 2;
        if (outCh == 2) {
            runChain(-1, mix, out, frames, fader_.data());
        } else {
            runChain(-1, mix, out2_.data(), frames, fader_.data());
            for (uint32_t k = 0; k < frames; ++k) out[k * 2] = out[k * 2 + 1] = out2_[k];
        }
    } else if (channels_ == 2) {
        std::memcpy(out, mix, sizeof(float) * frames * 2);
    } else {
        for (uint32_t k = 0; k < frames; ++k) out[k * 2] = out[k * 2 + 1] = mix[k];
    }
    // metronome clicks (the preview): a short decaying sine, higher on the bar
    for (Click& k : clicks_) {
        if (!k.active) continue;
        const Frame length = static_cast<Frame>(sampleRate_ / 25);  // 40 ms
        if (k.frame + length <= now) {
            k.active = false;
            continue;
        }
        const double w = 2.0 * 3.14159265358979 * (k.accent ? 1600.0 : 1000.0) / sampleRate_;
        for (uint32_t i = 0; i < frames; ++i) {
            const Frame f = now + i - k.frame;
            if (f < 0 || f >= length) continue;
            const float x = static_cast<float>(std::sin(w * static_cast<double>(f)) * std::exp(-static_cast<double>(f) / (sampleRate_ * 0.008))) * (k.accent ? 0.35f : 0.25f);
            out[i * 2] += x;
            out[i * 2 + 1] += x;
        }
    }
    bool ringing = silentFrames_ < chainTail_;
    if (audioChain_ && audioChain_->ringing()) ringing = true;
    for (EffectChain* c : audioTracks_)  // an instrument's notes still sounding (their release)
        if (c && c->ringing()) ringing = true;
    ringing_.store(ringing, std::memory_order_relaxed);
    if (frames < *frameCountOut) std::memset(out + frames * 2, 0, sizeof(float) * (*frameCountOut - frames) * 2);
    if (frameCountIn)
        for (uint32_t t = 0; t < streamInputs_; ++t) frameCountIn[t] = *frameCountOut;
}

namespace {
thread_local bool t_mixing = false;
}

namespace detail {
bool mixing() { return t_mixing; }
}  // namespace detail

ma_result readEngine(ma_engine* engine, float* out, ma_uint64 frames, ma_uint64* read) {
    // While mixing: denormal numbers are flushed to zero (a filter or reverb ringing out into silence would
    // otherwise slow every effect down), and the tests' allocation counter knows the audio thread by t_mixing.
    struct Mixing {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86_FP)
        unsigned csr = _mm_getcsr();
        Mixing() {
            _mm_setcsr(csr | 0x8040u);  // flush to zero, denormals are zero
            t_mixing = true;
        }
        ~Mixing() {
            _mm_setcsr(csr);
            t_mixing = false;
        }
#else
        Mixing() { t_mixing = true; }
        ~Mixing() { t_mixing = false; }
#endif
    } mixing;
    ma_uint64 total = 0;
    ma_result result = MA_SUCCESS;
    const ma_uint32 channels = ma_engine_get_channels(engine);
    while (total < frames) {
        const ma_uint64 want = std::min(kEngineChunk, frames - total);
        ma_uint64 got = 0;
        // without threads (the web build) streamed sounds read their files here, a little before they need it
        if constexpr (!kThreads)
            for (int jobs = 0; jobs < 64 && ma_resource_manager_process_next_job(ma_engine_get_resource_manager(engine)) == MA_SUCCESS; ++jobs) {}
        result = ma_engine_read_pcm_frames(engine, out + total * channels, want, &got);
        total += got;
        if (result != MA_SUCCESS || got == 0) break;
    }
    if (read) *read = total;
    return result;
}

}  // namespace me::audio
