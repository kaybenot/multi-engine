#include "SoundCache.h"

#include <algorithm>

namespace me::audio {
namespace fs = std::filesystem;

SoundCache::~SoundCache() { stop(); }

void SoundCache::start(uint32_t sampleRate, size_t budgetBytes, bool async) {
    stop();
    rate_ = sampleRate;
    budget_ = budgetBytes;
    async_ = async;
    counters_ = {};
    if (async_) {
        quit_ = false;
        loader_ = std::thread([this] { loaderMain(); });
    }
}

void SoundCache::stop() {
    if (loader_.joinable()) {
        {
            std::lock_guard lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        loader_.join();
    }
    jobs_.clear();
    results_.clear();
    entries_.clear();
    bytes_ = 0;
    loading_ = 0;
}

void SoundCache::loaderMain() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
            if (quit_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        std::shared_ptr<SoundData> data = decodeSoundFile(job.file, rate_);
        std::lock_guard lock(mutex_);
        results_.push_back({job.id, job.generation, std::move(data)});
    }
}

void SoundCache::finish(Entry& e, std::shared_ptr<SoundData> data) {
    ++counters_.decoded;
    if (!data) {
        e.state = State::Failed;
        return;
    }
    e.state = State::Ready;
    e.frames = data->frames;
    e.channels = data->channels;
    e.known = true;
    e.lastUsed = ++clock_;
    bytes_ += data->bytes();
    e.data = std::move(data);
}

void SoundCache::queue(AssetId id, const fs::path& file, Entry& e) {
    e.state = State::Queued;
    e.generation = ++generation_;
    if (!async_) {
        ++counters_.decodedByCaller;
        finish(e, decodeSoundFile(file, rate_));
        trim();
        return;
    }
    ++loading_;
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back({id, file, e.generation});
    }
    wake_.notify_one();
}

std::shared_ptr<const SoundData> SoundCache::get(AssetId id, const fs::path& file) {
    auto [it, added] = entries_.try_emplace(id);
    Entry& e = it->second;
    if (added || e.state == State::None || (e.state == State::Ready && !e.data)) queue(id, file, e);  // new, or its samples were dropped
    if (e.state != State::Ready) return nullptr;
    e.lastUsed = ++clock_;
    return e.data;
}

void SoundCache::request(AssetId id, const fs::path& file) { (void)get(id, file); }

bool SoundCache::failed(AssetId id) const {
    const auto it = entries_.find(id);
    return it != entries_.end() && it->second.state == State::Failed;
}

bool SoundCache::loaded(AssetId id) const {
    const auto it = entries_.find(id);
    return it != entries_.end() && it->second.state == State::Ready && it->second.data;
}

bool SoundCache::info(AssetId id, uint64_t& frames, uint32_t& channels) const {
    const auto it = entries_.find(id);
    if (it == entries_.end() || !it->second.known) return false;
    frames = it->second.frames;
    channels = it->second.channels;
    return true;
}

void SoundCache::pin(AssetId id) { ++entries_[id].pins; }

void SoundCache::unpin(AssetId id) {
    const auto it = entries_.find(id);
    if (it != entries_.end() && it->second.pins > 0) --it->second.pins;
}

void SoundCache::invalidate(AssetId id) {
    const auto it = entries_.find(id);
    if (it == entries_.end()) return;
    Entry& e = it->second;
    if (e.data) bytes_ -= e.data->bytes();
    if (e.state == State::Queued && async_) --loading_;  // its result will be thrown away (generation)
    const int pins = e.pins;
    e = Entry{};
    e.pins = pins;
    e.state = State::None;  // nothing known, no samples: the next get() decodes it again
    e.generation = ++generation_;
}

void SoundCache::clear() {
    std::vector<AssetId> ids;
    ids.reserve(entries_.size());
    for (const auto& [id, e] : entries_) ids.push_back(id);
    for (AssetId id : ids) invalidate(id);
}

std::vector<AssetId> SoundCache::ready() {
    std::vector<AssetId> out;
    if (!async_) return out;
    std::vector<Result> results;
    {
        std::lock_guard lock(mutex_);
        results.swap(results_);
    }
    for (Result& r : results) {
        const auto it = entries_.find(r.id);
        if (it == entries_.end() || it->second.generation != r.generation || it->second.state != State::Queued) continue;
        --loading_;
        finish(it->second, std::move(r.data));
        out.push_back(r.id);
    }
    if (!out.empty()) trim();
    return out;
}

void SoundCache::trim() {
    if (bytes_ <= budget_) return;
    std::vector<std::pair<uint64_t, AssetId>> unused;
    for (const auto& [id, e] : entries_)
        if (e.data && e.pins == 0 && e.data.use_count() == 1) unused.emplace_back(e.lastUsed, id);
    std::sort(unused.begin(), unused.end());
    for (const auto& [used, id] : unused) {
        if (bytes_ <= budget_) break;
        Entry& e = entries_[id];
        bytes_ -= e.data->bytes();
        e.data.reset();  // its length stays known
        ++counters_.evicted;
    }
}

SoundCache::Stats SoundCache::stats() const {
    Stats s = counters_;
    s.bytes = bytes_;
    s.budget = budget_;
    s.loading = loading_;
    for (const auto& [id, e] : entries_)
        if (e.data) ++s.sounds;
    return s;
}

}  // namespace me::audio
