#include "EventNode.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace me::audio {

namespace {

constexpr uint32_t kRing = 256;          // commands in flight per node (more wait in `overflow_`)
constexpr ma_uint64 kEngineChunk = 512;  // frames per graph read (readEngine)
constexpr float kHalfPi = 1.57079632679f;

void eventNodeProcess(ma_node* node, const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    // the ma_node_base is the first member of EventNode
    reinterpret_cast<EventNode*>(node)->process(framesIn, frameCountIn, framesOut, frameCountOut);
}

// without inputs: a source, processed whenever its output is read
ma_node_vtable g_sourceVtable = {eventNodeProcess, nullptr, 0, 1, 0};
// with input buses for streamed sounds: processed even while nothing plays into them
ma_node_vtable g_inputVtable = {eventNodeProcess, nullptr, MA_NODE_BUS_COUNT_UNKNOWN, 1,
                                MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT};

bool seqDone(uint32_t applied, uint32_t seq) { return static_cast<int32_t>(applied - seq) >= 0; }

}  // namespace

float fadeGain(FadeCurve curve, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (curve) {
        case FadeCurve::EqualPower: return std::sin(t * kHalfPi);
        case FadeCurve::Exponential: return t * t * t;  // about linear in decibels over the useful range
        case FadeCurve::SCurve: return t * t * (3.0f - 2.0f * t);
        case FadeCurve::Linear:
        default: return t;
    }
}

EventNode::EventNode(Setup setup)
    : graph_(setup.graph),
      channels_(std::clamp<uint32_t>(setup.channels, 1, 2)),
      tracks_(std::max<uint32_t>(1, setup.tracks)),
      streamInputs_(setup.streamInputs),
      maxFrames_(std::max<uint32_t>(64, setup.maxFrames)),
      spatial_(std::move(setup.spatial)),
      ring_(kRing),
      voices_(std::max<uint32_t>(1, setup.maxVoices)),
      endedFlags_(std::max<uint32_t>(1, setup.maxVoices)),
      trackPeaks_(static_cast<size_t>(std::max<uint32_t>(1, setup.tracks)) * 2),
      slots_(std::max<uint32_t>(1, setup.maxVoices)) {
    std::memset(&base_, 0, sizeof(base_));
    for (auto& f : endedFlags_) f.store(0, std::memory_order_relaxed);
    for (auto& p : trackPeaks_) p.store(0.0f, std::memory_order_relaxed);
    mix_.assign(static_cast<size_t>(maxFrames_) * channels_, 0.0f);
    if (tracks_ > 1) trackMix_.assign(static_cast<size_t>(maxFrames_) * channels_ * tracks_, 0.0f);
    std::vector<ma_uint32> inChannels(streamInputs_, channels_);
    const ma_uint32 outChannels = 2;
    ma_node_config nc = ma_node_config_init();
    nc.vtable = streamInputs_ ? &g_inputVtable : &g_sourceVtable;
    nc.inputBusCount = streamInputs_;
    nc.pInputChannels = streamInputs_ ? inChannels.data() : nullptr;
    nc.outputBusCount = 1;
    nc.pOutputChannels = &outChannels;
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
    }
}

bool EventNode::render(Voice& v, Frame now, uint32_t frames, float* buffer) {
    const Frame end = now + frames;
    if (v.stopFrame && v.stopFrame <= now) return false;
    if (v.startFrame >= end) return true;  // later
    const uint32_t first = v.startFrame > now ? static_cast<uint32_t>(v.startFrame - now) : 0u;
    if (!v.begun) {  // where the sound is at the first frame it plays: it may have started earlier (made real late)
        const Frame at = now + first;
        if (at > v.startFrame) v.position += static_cast<double>(at - v.startFrame) * v.rate;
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
        v.position = pos + v.rate;
    }
    v.gain = v.gainTarget;
    return true;
}

void EventNode::process(const float** framesIn, ma_uint32* frameCountIn, float** framesOut, ma_uint32* frameCountOut) {
    const uint32_t frames = std::min<uint32_t>(*frameCountOut, maxFrames_);
    const Frame now = static_cast<Frame>(ma_node_graph_get_time(graph_));
    drain(now);
    float* mix = mix_.data();
    const size_t samples = static_cast<size_t>(frames) * channels_;
    const size_t stride = static_cast<size_t>(maxFrames_) * channels_;  // between tracks in trackMix_
    std::memset(mix, 0, sizeof(float) * samples);
    const bool split = tracks_ > 1;  // with one track, the track is the mix
    if (split)
        for (uint32_t t = 0; t < tracks_; ++t) std::memset(trackMix_.data() + t * stride, 0, sizeof(float) * samples);
    auto trackBuffer = [&](int track) {
        return split ? trackMix_.data() + static_cast<size_t>(std::clamp<int>(track, 0, static_cast<int>(tracks_) - 1)) * stride : mix;
    };
    for (size_t i = 0; i < voices_.size(); ++i) {
        Voice& v = voices_[i];
        if (!v.active) continue;
        if (!render(v, now, frames, trackBuffer(v.track))) {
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
    for (uint32_t t = 0; t < (split ? tracks_ : 1u); ++t) {
        const float* tb = split ? trackMix_.data() + t * stride : mix;
        if (meter) {
            float peak[2] = {0.0f, 0.0f};
            for (size_t k = 0; k < samples; ++k) peak[k % channels_] = std::max(peak[k % channels_], std::fabs(tb[k]));
            if (channels_ == 1) peak[1] = peak[0];
            for (int c = 0; c < 2; ++c) {
                std::atomic<float>& p = trackPeaks_[t * 2 + static_cast<size_t>(c)];
                if (peak[c] > p.load(std::memory_order_relaxed)) p.store(peak[c], std::memory_order_relaxed);
            }
        }
        if (split)
            for (size_t k = 0; k < samples; ++k) mix[k] += tb[k];
    }
    // the event's gain (ramped) and fade (linear, as a sound group's fader)
    const float gainStep = (gainTarget_ - gain_) / static_cast<float>(std::max<uint32_t>(1, frames));
    float gain = gain_;
    const bool fading = fadePending_ || fadeNow_ != 1.0f;
    for (uint32_t k = 0; k < frames; ++k, gain += gainStep) {
        float g = gain;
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
        if (g == 1.0f) continue;
        for (uint32_t c = 0; c < channels_; ++c) mix[k * channels_ + c] *= g;
    }
    gain_ = gainTarget_;
    float* out = framesOut[0];
    if (spatial_) {
        if (!spatialLock_.test_and_set(std::memory_order_acquire)) {
            spatialAudio_ = spatialShared_;
            spatialLock_.clear(std::memory_order_release);
        }
        spatial_->process(spatialAudio_, mix, out, frames);
    } else if (channels_ == 2) {
        std::memcpy(out, mix, sizeof(float) * frames * 2);
    } else {
        for (uint32_t k = 0; k < frames; ++k) out[k * 2] = out[k * 2 + 1] = mix[k];
    }
    if (frames < *frameCountOut) std::memset(out + frames * 2, 0, sizeof(float) * (*frameCountOut - frames) * 2);
    if (frameCountIn)
        for (uint32_t t = 0; t < streamInputs_; ++t) frameCountIn[t] = *frameCountOut;
}

ma_result readEngine(ma_engine* engine, float* out, ma_uint64 frames, ma_uint64* read) {
    ma_uint64 total = 0;
    ma_result result = MA_SUCCESS;
    const ma_uint32 channels = ma_engine_get_channels(engine);
    while (total < frames) {
        const ma_uint64 want = std::min(kEngineChunk, frames - total);
        ma_uint64 got = 0;
        result = ma_engine_read_pcm_frames(engine, out + total * channels, want, &got);
        total += got;
        if (result != MA_SUCCESS || got == 0) break;
    }
    if (read) *read = total;
    return result;
}

}  // namespace me::audio
