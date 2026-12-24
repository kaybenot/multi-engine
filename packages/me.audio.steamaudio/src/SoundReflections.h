#pragma once
// Reflections per sound (SpatialParams::reflections): the few sounds that ask for it get the echoes of the place they
// are in, traced from where they are to the listener, instead of a share of the reverb of the listener's room.
//
// A fixed pool of slots ("reflectionsMaxSounds"), each a simulation source and a convolution effect in ambisonics.
// Three threads meet here:
//   main thread        give() / move() / release(): which sound has which slot. A sound without one tries every frame: a
//                      free slot, one whose sound is over, or that of a sound much quieter than it.
//   reflection thread  simulate(): the impulse response of every slot in use, a few times a second and at once when a
//                      sound got a slot (under the lock of the simulation: the scene must not change meanwhile).
//                      A sound at a place whose reflections were baked gets them from the probes around the listener: no rays.
//   audio thread       voices write their sound into their slot's ring; mixBlock() runs the effects, once a block, so an
//                      echo rings on when the sound and its voice are gone.
//
// A sound that just started has no response yet (it takes tens of milliseconds, longer than a gunshot). Its slot keeps
// what it sent, and when the response is there it runs through the effect at once: the past is dropped, and the echoes
// from then on are the ones the whole sound makes.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <phonon.h>

#include "me/core/Types.h"

namespace me {

struct SoundReflectionSettings {
    int maxSounds = 8;
    int rays = 2048;         // from each sound
    int bounces = 8;
    float duration = 1.0f;   // seconds of echoes
    int order = 1;           // ambisonic order: how sharp their directions are
    float gain = 1.0f;
    float interval = 0.1f;   // seconds between simulations
    int threads = 2;
};

class SoundReflections {
public:
    // A sound that may have a slot (a member of its voice).
    struct Client {
        std::atomic<uint64_t> handle{0};  // 0: none; else (slot + 1) << 32 | the slot's generation
    };

    struct Slot {
        IPLSource source = nullptr;
        IPLReflectionEffect effect = nullptr;
        // main thread
        Client* client = nullptr;  // null: free, or its sound is over (it may ring)
        float score = 0.0f;
        // main thread -> reflection thread
        std::mutex mutex;
        Vec3 position, forward{0, 0, -1};
        bool used = false;  // it has a client
        // the sound it belongs to now, and the one the response in `source` is for
        std::atomic<uint32_t> generation{0}, ready{0};
        std::atomic<bool> ringing{false};
        // audio thread
        std::vector<float> send;  // a ring, written at the engine's reverb cursor
        uint32_t playing = 0;     // the generation heard (0: none yet)
        uint64_t taken = 0;       // sends before here went into the effect (a multiple of the block size)
        uint64_t silentFrames = 0;
        bool replaced = false;    // another sound took it: the old one's echoes fade out in the next block
        std::vector<float> last;  // the last block heard, in ambisonics (what they fade out from)
    };

    static std::unique_ptr<SoundReflections> create(IPLContext context, IPLHRTF hrtf, IPLAudioSettings audio, const SoundReflectionSettings& settings,
                                                    bool binaural) {
        auto r = std::unique_ptr<SoundReflections>(new SoundReflections());
        r->settings_ = settings;
        r->audio_ = audio;
        r->hrtf_ = hrtf;
        r->binaural_ = binaural;
        r->channels_ = (settings.order + 1) * (settings.order + 1);
        r->irSize_ = std::max<IPLint32>(audio.frameSize, static_cast<IPLint32>(settings.duration * static_cast<float>(audio.samplingRate)));
        IPLSimulationSettings ss{};
        ss.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
        ss.sceneType = IPL_SCENETYPE_DEFAULT;
        ss.reflectionType = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
        ss.maxNumOcclusionSamples = 1;
        ss.maxNumRays = settings.rays;
        ss.numDiffuseSamples = 32;
        ss.maxDuration = settings.duration;
        ss.maxOrder = settings.order;
        ss.maxNumSources = settings.maxSounds;
        ss.numThreads = settings.threads;
        ss.numVisSamples = 1;
        ss.samplingRate = audio.samplingRate;
        ss.frameSize = audio.frameSize;
        if (iplSimulatorCreate(context, &ss, &r->simulator_) != IPL_STATUS_SUCCESS) return nullptr;
        IPLAmbisonicsDecodeEffectSettings ds{};
        ds.speakerLayout.type = IPL_SPEAKERLAYOUTTYPE_STEREO;
        ds.hrtf = hrtf;
        ds.maxOrder = settings.order;
        if (iplAmbisonicsDecodeEffectCreate(context, &audio, &ds, &r->decode_) != IPL_STATUS_SUCCESS) return nullptr;
        const size_t frame = static_cast<size_t>(audio.frameSize);
        // what a slot keeps while its first response is traced: 0.5 s, whole blocks
        const size_t ring = std::max<size_t>(8, static_cast<size_t>(audio.samplingRate) / 2 / frame) * frame;
        for (int i = 0; i < settings.maxSounds; ++i) {
            auto slot = std::make_unique<Slot>();
            IPLSourceSettings source{};
            source.flags = IPL_SIMULATIONFLAGS_REFLECTIONS;
            if (iplSourceCreate(r->simulator_, &source, &slot->source) != IPL_STATUS_SUCCESS) return nullptr;
            IPLReflectionEffectSettings rs{};
            rs.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
            rs.irSize = r->irSize_;
            rs.numChannels = r->channels_;
            slot->send.assign(ring, 0.0f);
            slot->last.assign(frame * static_cast<size_t>(r->channels_), 0.0f);
            const bool ok = iplReflectionEffectCreate(context, &audio, &rs, &slot->effect) == IPL_STATUS_SUCCESS;
            if (ok) iplSourceAdd(slot->source, r->simulator_);
            r->slots_.push_back(std::move(slot));
            if (!ok) return nullptr;
        }
        r->in_.assign(frame, 0.0f);
        r->out_.assign(frame * static_cast<size_t>(r->channels_), 0.0f);
        r->sum_.assign(frame * static_cast<size_t>(r->channels_), 0.0f);
        r->stereo_.assign(frame * 2, 0.0f);
        r->pointers(r->out_, r->outPtr_);
        r->pointers(r->sum_, r->sumPtr_);
        return r;
    }

    ~SoundReflections() {
        for (auto& s : slots_) {
            if (s->effect) iplReflectionEffectRelease(&s->effect);
            if (s->source) {
                iplSourceRemove(s->source, simulator_);
                iplSourceRelease(&s->source);
            }
        }
        for (IPLProbeBatch b : probes_) iplSimulatorRemoveProbeBatch(simulator_, b);
        if (decode_) iplAmbisonicsDecodeEffectRelease(&decode_);
        if (simulator_) iplSimulatorRelease(&simulator_);
    }
    SoundReflections(const SoundReflections&) = delete;
    SoundReflections& operator=(const SoundReflections&) = delete;

    // The scene, new or changed (main thread, the simulation idle).
    void setScene(IPLScene scene) {
        iplSimulatorSetScene(simulator_, scene);
        iplSimulatorCommit(simulator_);
        hasScene_ = scene != nullptr;
    }

    // Baked probes with reflections of sounds in them (main thread, the simulation idle; the batch stays the caller's).
    void addProbes(IPLProbeBatch batch) {
        iplSimulatorAddProbeBatch(simulator_, batch);
        iplSimulatorCommit(simulator_);
        probes_.push_back(batch);
    }
    void removeProbes(IPLProbeBatch batch) {
        if (std::erase(probes_, batch) == 0) return;
        iplSimulatorRemoveProbeBatch(simulator_, batch);
        iplSimulatorCommit(simulator_);
    }

    // ---- main thread
    // A slot for a sound without one. False: every slot has a sound about as loud or louder.
    bool give(Client& client, float score, Vec3 position, Vec3 forward) {
        Slot* best = nullptr;
        size_t index = 0;
        float bestRank = 0.0f;
        for (size_t i = 0; i < slots_.size(); ++i) {
            Slot& s = *slots_[i];
            // free ones first, then those that only ring, then the quietest sound's
            const float rank = s.client ? s.score : s.ringing.load(std::memory_order_acquire) ? -1.0f : -2.0f;
            if (best && rank >= bestRank) continue;
            best = &s;
            index = i;
            bestRank = rank;
        }
        if (!best || (best->client && score < best->score * kSteal)) return false;
        if (best->client) best->client->handle.store(0, std::memory_order_release);
        best->client = &client;
        best->score = score;
        const uint32_t generation = best->generation.load(std::memory_order_relaxed) + 1;
        {
            std::lock_guard lock(best->mutex);
            best->position = position;
            best->forward = forward;
            best->used = true;
            best->ringing.store(true, std::memory_order_release);
            best->generation.store(generation, std::memory_order_release);
        }
        client.handle.store((static_cast<uint64_t>(index) + 1) << 32 | generation, std::memory_order_release);
        return true;
    }
    void move(const Client& client, float score, Vec3 position, Vec3 forward) {
        Slot* s = slotOf(client.handle.load(std::memory_order_relaxed));
        if (!s) return;
        s->score = score;
        std::lock_guard lock(s->mutex);
        s->position = position;
        s->forward = forward;
    }
    // The sound is over or wants no reflections any more: its echoes ring out.
    void release(Client& client) {
        if (Slot* s = slotOf(client.handle.load(std::memory_order_relaxed)); s && s->client == &client) {
            s->client = nullptr;
            std::lock_guard lock(s->mutex);
            s->used = false;
        }
        client.handle.store(0, std::memory_order_release);
    }
    int inUse() const {
        int n = 0;
        for (const auto& s : slots_) n += s->client || s->ringing.load(std::memory_order_relaxed) ? 1 : 0;
        return n;
    }

    // How many of them have no response yet (main thread): their echoes are still to come.
    int waiting() const {
        int n = 0;
        for (const auto& s : slots_) n += s->ringing.load(std::memory_order_acquire) && s->ready.load(std::memory_order_acquire) != s->generation.load(std::memory_order_acquire) ? 1 : 0;
        return n;
    }

    // How many of them have baked ones (any thread).
    int baked() const { return baked_.load(std::memory_order_relaxed); }

    // ---- reflection thread (or any, the simulation locked)
    // `bakedAt(position, layer)`: the baked reflections of a sound there, for this listener. Where there are none the sound
    // is traced, if there is something to trace (`geometry`).
    template <class BakedAt>
    void simulate(const IPLCoordinateSpace3& listener, bool geometry, const BakedAt& bakedAt) {
        bool any = false;
        int bakedSounds = 0;
        simulated_.assign(slots_.size(), 0);
        for (size_t i = 0; i < slots_.size(); ++i) {
            Slot& s = *slots_[i];
            IPLSimulationInputs in{};
            {
                std::lock_guard lock(s.mutex);
                const uint32_t generation = s.generation.load(std::memory_order_acquire);
                // (a sound that ended before its response was there still gets one: its echoes are to come)
                if (s.used || s.ready.load(std::memory_order_relaxed) != generation) simulated_[i] = generation;
                in.source = space(s.position, s.forward);
                if (simulated_[i]) {
                    if (bakedAt(s.position, in.bakedDataIdentifier)) in.baked = IPL_TRUE;
                    else if (!geometry || !hasScene_) simulated_[i] = 0;
                }
                if (in.baked && s.used) ++bakedSounds;
            }
            in.flags = simulated_[i] ? IPL_SIMULATIONFLAGS_REFLECTIONS : static_cast<IPLSimulationFlags>(0);
            in.distanceAttenuationModel.type = IPL_DISTANCEATTENUATIONTYPE_DEFAULT;
            in.airAbsorptionModel.type = IPL_AIRABSORPTIONTYPE_DEFAULT;
            in.reverbScale[0] = in.reverbScale[1] = in.reverbScale[2] = 1.0f;
            iplSourceSetInputs(s.source, IPL_SIMULATIONFLAGS_REFLECTIONS, &in);
            any = any || simulated_[i];
        }
        baked_.store(bakedSounds, std::memory_order_relaxed);
        if (!any) return;
        IPLSimulationSharedInputs shared{};
        shared.listener = listener;
        shared.numRays = settings_.rays;
        shared.numBounces = settings_.bounces;
        shared.duration = settings_.duration;
        shared.order = settings_.order;
        shared.irradianceMinDistance = 1.0f;
        iplSimulatorSetSharedInputs(simulator_, IPL_SIMULATIONFLAGS_REFLECTIONS, &shared);
        iplSimulatorRunReflections(simulator_);
        for (size_t i = 0; i < slots_.size(); ++i)
            if (simulated_[i]) slots_[i]->ready.store(simulated_[i], std::memory_order_release);
    }

    // ---- audio thread
    // The slot of a voice that is about to send (at `cursor`), or null when it has none (any more).
    Slot* sending(const Client& client, uint64_t cursor) {
        const uint64_t handle = client.handle.load(std::memory_order_acquire);
        Slot* s = slotOf(handle);
        const auto generation = static_cast<uint32_t>(handle);
        if (!s || s->generation.load(std::memory_order_acquire) != generation) return nullptr;
        if (s->playing != generation) {  // the first block of this sound
            s->replaced = s->replaced || s->playing != 0;
            s->playing = generation;
            std::fill(s->send.begin(), s->send.end(), 0.0f);
            const uint64_t frame = static_cast<uint64_t>(audio_.frameSize);
            s->taken = cursor / frame * frame;
            s->silentFrames = 0;
        }
        return s;
    }

    // Adds the echoes of the block of sends that begins at `start` (a multiple of the block size). False: silence.
    bool mixBlock(uint64_t start, const IPLCoordinateSpace3& listener, float* left, float* right) {
        const uint64_t frame = static_cast<uint64_t>(audio_.frameSize);
        std::fill(sum_.begin(), sum_.end(), 0.0f);
        bool any = false;
        for (auto& slot : slots_) {
            Slot& s = *slot;
            if (s.playing && s.generation.load(std::memory_order_acquire) != s.playing) {  // given away, the new sound is yet to send
                s.playing = 0;
                s.replaced = true;
            }
            if (s.replaced) {
                // What the last sound left behind goes in one block instead of being cut: its last block, played backwards
                // (it goes on where it ended). Not a block of the effect: a response is handed to the effect once, and the
                // new sound's may be there already; the effect would take it here and lose it in the reset.
                s.replaced = false;
                fadeOut(s);
                iplReflectionEffectReset(s.effect);
                any = true;
            }
            if (!s.playing) continue;
            const uint64_t size = s.send.size();
            const uint64_t end = start + frame;
            if (s.ready.load(std::memory_order_acquire) != s.playing) {  // its response is on its way
                any = true;
                if (end + frame - s.taken > size) skip(s, frame);  // it takes long: the oldest is lost
                continue;
            }
            if (end > s.taken + size) skip(s, (end - s.taken - size + frame - 1) / frame * frame);  // (a stall)
            const uint64_t tail = static_cast<uint64_t>(irSize_) + frame * 2;
            while (s.taken < end) {
                for (uint64_t i = 0; i < frame; ++i) {
                    float& v = s.send[static_cast<size_t>((s.taken + i) % size)];
                    in_[static_cast<size_t>(i)] = v;
                    s.silentFrames = std::fabs(v) > 1e-6f ? 0 : s.silentFrames + 1;
                    v = 0.0f;
                }
                s.taken += frame;
                if (s.silentFrames >= tail) {  // nothing rings in it any more
                    std::fill(s.last.begin(), s.last.end(), 0.0f);
                    continue;
                }
                apply(s);
                if (s.taken >= end) {
                    for (size_t i = 0; i < out_.size(); ++i) sum_[i] += out_[i];
                    std::copy(out_.begin(), out_.end(), s.last.begin());
                    any = true;
                }
            }
            s.ringing.store(s.silentFrames < tail, std::memory_order_release);
        }
        if (!any) return false;
        IPLAmbisonicsDecodeEffectParams dp{};
        dp.order = settings_.order;
        dp.hrtf = hrtf_;
        dp.orientation = listener;
        dp.binaural = binaural_ ? IPL_TRUE : IPL_FALSE;
        float* st[2] = {stereo_.data(), stereo_.data() + frame};
        IPLAudioBuffer in{channels_, audio_.frameSize, sumPtr_.data()};
        IPLAudioBuffer out{2, audio_.frameSize, st};
        iplAmbisonicsDecodeEffectApply(decode_, &dp, &in, &out);
        for (const float x : stereo_)
            if (!std::isfinite(x)) return true;  // never NaN into the mix
        for (uint64_t i = 0; i < frame; ++i) {
            left[i] += st[0][i];
            right[i] += st[1][i];
        }
        return true;
    }

private:
    static constexpr float kSteal = 1.5f;  // how much louder a sound must be to take another one's slot

    SoundReflections() = default;

    static IPLCoordinateSpace3 space(Vec3 origin, Vec3 forward) {
        const float len = std::sqrt(lengthSq(forward));
        const Vec3 f = len > 1e-6f ? forward * (1.0f / len) : Vec3{0, 0, -1};
        const float rl = std::sqrt(f.x * f.x + f.z * f.z);
        const Vec3 r = rl > 1e-6f ? Vec3{-f.z / rl, 0, f.x / rl} : Vec3{1, 0, 0};
        return {{r.x, r.y, r.z}, {r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x}, {f.x, f.y, f.z}, {origin.x, origin.y, origin.z}};
    }
    Slot* slotOf(uint64_t handle) const {
        const uint64_t index = handle >> 32;
        return index == 0 || index > slots_.size() ? nullptr : slots_[static_cast<size_t>(index - 1)].get();
    }
    void pointers(std::vector<float>& buffer, std::vector<float*>& out) const {
        for (int c = 0; c < channels_; ++c) out.push_back(buffer.data() + static_cast<size_t>(c) * static_cast<size_t>(audio_.frameSize));
    }
    static void skip(Slot& s, uint64_t frames) {
        for (uint64_t i = 0; i < std::min<uint64_t>(frames, s.send.size()); ++i) s.send[static_cast<size_t>((s.taken + i) % s.send.size())] = 0.0f;
        s.taken += frames;
    }
    // in_ through a slot's response into out_
    void apply(Slot& s) {
        IPLSimulationOutputs outs{};
        iplSourceGetOutputs(s.source, IPL_SIMULATIONFLAGS_REFLECTIONS, &outs);
        IPLReflectionEffectParams rp = outs.reflections;
        rp.type = IPL_REFLECTIONEFFECTTYPE_CONVOLUTION;
        rp.numChannels = channels_;
        rp.irSize = irSize_;
        float* in[1] = {in_.data()};
        IPLAudioBuffer inBuf{1, audio_.frameSize, in};
        IPLAudioBuffer outBuf{channels_, audio_.frameSize, outPtr_.data()};
        iplReflectionEffectApply(s.effect, &rp, &inBuf, &outBuf, nullptr);
    }
    // The last block of a slot into the sum, backwards and down to silence.
    void fadeOut(Slot& s) {
        const size_t frame = static_cast<size_t>(audio_.frameSize);
        for (size_t c = 0; c < static_cast<size_t>(channels_); ++c)
            for (size_t i = 0; i < frame; ++i)
                sum_[c * frame + i] += s.last[c * frame + frame - 1 - i] * (1.0f - static_cast<float>(i + 1) / static_cast<float>(frame));
        std::fill(s.last.begin(), s.last.end(), 0.0f);
    }

    SoundReflectionSettings settings_;
    IPLAudioSettings audio_{};
    IPLHRTF hrtf_ = nullptr;
    bool binaural_ = true;
    int channels_ = 4;
    IPLint32 irSize_ = 0;
    IPLSimulator simulator_ = nullptr;
    IPLAmbisonicsDecodeEffect decode_ = nullptr;
    bool hasScene_ = false;
    std::vector<IPLProbeBatch> probes_;
    std::atomic<int> baked_{0};
    std::vector<std::unique_ptr<Slot>> slots_;
    std::vector<uint32_t> simulated_;  // simulate(): the generation each slot is simulated for (0: not)
    std::vector<float> in_, out_, sum_, stereo_;
    std::vector<float*> outPtr_, sumPtr_;
};

}  // namespace me
