#include "BusStrip.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace me::audio {

namespace {

constexpr float kOffCutoff = 19999.0f;

}  // namespace

std::vector<EffectElement> BusStrip::withEnd(const std::vector<EffectElement>& chain, float limiterCeilingDb, float lowpassHz) const {
    std::vector<EffectElement> list = chain;
    if (limiterCeilingDb < 0.01f) {  // the limiter at the end of Master
        EffectElement limiter;
        limiter.id = "masterLimiter";
        limiter.plugin = "me.limiter";
        limiter.params = {{"threshold", limiterCeilingDb}, {"release", 0.1f}};
        list.push_back(std::move(limiter));
    }
    EffectElement lowpass;  // the snapshots' low-pass, after everything
    lowpass.id = "snapshotLowpass";
    lowpass.plugin = "me.lowpass";
    lowpass.bypass = lowpassHz >= kOffCutoff;
    lowpass.params = {{"frequency", std::min(lowpassHz, 20000.0f)}, {"q", 0.707f}};
    list.push_back(std::move(lowpass));
    return list;
}

BusStrip::BusStrip(const std::vector<EffectElement>& chain, uint32_t sampleRate, float limiterCeilingDb, uint32_t maxFrames)
    : rate_(sampleRate ? sampleRate : 48000), design_(chain), ceiling_(limiterCeilingDb), hasLimiter_(limiterCeilingDb < 0.01f) {
    EffectChain::Setup setup;
    setup.sampleRate = rate_;
    setup.maxFrames = maxFrames;
    setup.channels = 2;
    const std::vector<EffectElement> list = withEnd(chain, limiterCeilingDb, lowpassHz_);
    chain_ = std::make_unique<EffectChain>(list, setup);
    keys_.assign(static_cast<size_t>(chain_->count()), nullptr);
    for (int i = 0; i < chain_->count(); ++i) {
        if (chain_->needsSidechain(i) && sidechains_ < kMaxEffects) {
            sidechainElement_.push_back(i);
            ++sidechains_;
        }
        if (const PluginInfo* info = chain_->info(i); info && (std::string(info->id) == "me.compressor" || std::string(info->id) == "me.limiter"))
            dynamics_.push_back(i);
    }
    lowpass_ = chain_->find("snapshotLowpass");
}

BusStrip::~BusStrip() = default;

bool BusStrip::matches(const std::vector<EffectElement>& chain, float limiterCeilingDb) const {
    if ((limiterCeilingDb < 0.01f) != hasLimiter_) return false;
    return chain_->sameShape(withEnd(chain, limiterCeilingDb, lowpassHz_));
}

void BusStrip::setEffects(const std::vector<EffectElement>& chain, float limiterCeilingDb) {
    design_ = chain;
    ceiling_ = limiterCeilingDb;
    chain_->setValues(withEnd(design_, ceiling_, lowpassHz_));
}

void BusStrip::setLowpass(float hz) {
    if (hz == lowpassHz_) return;
    lowpassHz_ = hz;
    chain_->setValues(withEnd(design_, ceiling_, lowpassHz_));
}

bool BusStrip::setParam(const std::string& elementId, const std::string& paramId, float value) {
    for (EffectElement& e : design_)
        if (e.id == elementId) {
            e.setParam(paramId, value);
            chain_->setValues(withEnd(design_, ceiling_, lowpassHz_));
            return true;
        }
    return false;
}

std::string BusStrip::takeFault() {
    const int fault = chain_->takeFault();
    if (fault < 0) return {};
    const std::vector<EffectElement> list = withEnd(design_, ceiling_, lowpassHz_);
    return fault < static_cast<int>(list.size()) ? list[static_cast<size_t>(fault)].plugin + " (" + list[static_cast<size_t>(fault)].id + ")" : std::string("?");
}

void BusStrip::process(float* io, const float* const* sidechain, uint32_t frames) {
    std::fill(keys_.begin(), keys_.end(), nullptr);
    for (int s = 0; s < sidechains_; ++s) keys_[static_cast<size_t>(sidechainElement_[static_cast<size_t>(s)])] = sidechain ? sidechain[s] : nullptr;
    chain_->process(io, io, frames, nullptr, keys_.data());
    float reduction = 0.0f;
    for (int e : dynamics_) reduction = std::min(reduction, chain_->readout(e, 0));

    // the meter: the peak falls 24 dB per second, the RMS averages about 0.3 s
    const float seconds = static_cast<float>(frames) / static_cast<float>(rate_);
    const float peakFall = std::pow(10.0f, -24.0f * seconds / 20.0f);
    const float rmsKeep = std::exp(-seconds / 0.3f);
    for (int c = 0; c < 2; ++c) {
        float peak = 0.0f, sum = 0.0f;
        for (uint32_t i = 0; i < frames; ++i) {
            const float v = io[i * 2 + c];
            peak = std::max(peak, std::fabs(v));
            sum += v * v;
        }
        if (peak > 1.0f) clipped_.store(true, std::memory_order_relaxed);
        peakHold_[c] = std::max(peak, peakHold_[c] * peakFall);
        if (peakHold_[c] < 1e-6f) peakHold_[c] = 0.0f;
        meanSquare_[c] = meanSquare_[c] * rmsKeep + (frames ? sum / static_cast<float>(frames) : 0.0f) * (1.0f - rmsKeep);
        if (meanSquare_[c] < 1e-12f) meanSquare_[c] = 0.0f;
        peak_[c].store(peakHold_[c], std::memory_order_relaxed);
        rms_[c].store(std::sqrt(meanSquare_[c]), std::memory_order_relaxed);
    }
    reduction_.store(reduction, std::memory_order_relaxed);
}

MeterLevels BusStrip::levels() {
    MeterLevels l;
    for (int c = 0; c < 2; ++c) {
        l.peak[c] = peak_[c].load(std::memory_order_relaxed);
        l.rms[c] = rms_[c].load(std::memory_order_relaxed);
    }
    l.clipped = clipped_.exchange(false, std::memory_order_relaxed);
    return l;
}

}  // namespace me::audio
