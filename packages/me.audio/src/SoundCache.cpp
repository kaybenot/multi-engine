#include "SoundCache.h"

#include <algorithm>

#include "Stretch.h"
#include "me/core/VirtualFiles.h"

namespace me::audio {
namespace fs = std::filesystem;

SoundCache::~SoundCache() { stop(); }

void SoundCache::start(uint32_t sampleRate, size_t budgetBytes, bool async) {
    stop();
    rate_ = sampleRate;
    budget_ = budgetBytes;
    async_ = async;
    counters_ = {};
    if (async_) inbox_ = std::make_shared<Inbox>();
}

void SoundCache::stop() {
    if (inbox_) {
        // jobs that did not start yet end at once; the ones decoding finish (their code is this library's)
        inbox_->closed.store(true, std::memory_order_release);
        for (const JobSystem::Handle& job : pending_) JobSystem::instance().wait(job);
    }
    pending_.clear();
    slices_.clear();
    inbox_.reset();
    entries_.clear();
    bytes_ = 0;
    loading_ = 0;
}

void SoundCache::finish(Entry& e, std::shared_ptr<SoundData> data) {
    ++counters_.decoded;
    if (!data) {
        e.state = State::Failed;
        e.failedAt = vfs::generation();
        return;
    }
    e.state = State::Ready;
    e.frames = data->frames;
    e.channels = data->channels;
    e.known = true;
    e.lastUsed = ++clock_;
    bytes_ += data->bytes();
    e.data = std::move(data);
    e.waiting = true;
    e.arrived = std::chrono::steady_clock::now();
}

void SoundCache::queue(AssetId id, const fs::path& file, Entry& e) {
    e.state = State::Queued;
    e.generation = ++generation_;
    const float stretch = e.stretch;
    auto decode = [](const fs::path& f, uint32_t rate, float factor) -> std::shared_ptr<SoundData> {
        std::shared_ptr<SoundData> data = decodeSoundFile(f, rate);
        if (data && factor != 1.0f) data = stretchSound(*data, factor);
        return data;
    };
    e.file = file;
    if (!async_) {
        ++counters_.decodedByCaller;
        finish(e, decode(file, rate_, stretch));
        return;
    }
    ++loading_;
    if constexpr (!kThreads) {
        const auto opened = vfs::open(file);
        slices_.push_back({id, e.generation, stretch, opened ? opened->size() : 0, file, nullptr});
        return;
    }
    // Decoded by a Background job: on a worker that has nothing else to do, several sounds side by side.
    std::erase_if(pending_, [](const JobSystem::Handle& job) { return job.done(); });
    pending_.push_back(JobSystem::instance().run(
        [inbox = inbox_, id, file, generation = e.generation, rate = rate_, stretch, decode] {
            if (inbox->closed.load(std::memory_order_acquire)) return;
            std::shared_ptr<SoundData> data = decode(file, rate, stretch);
            std::lock_guard lock(inbox->mutex);
            inbox->results.push_back({id, generation, std::move(data)});
        },
        JobSystem::Priority::Background));
}

void SoundCache::work(double seconds) {
    if (slices_.empty() || !inbox_) return;
    using Clock = std::chrono::steady_clock;
    const auto until = Clock::now() + std::chrono::duration<double>(seconds);
    do {
        const auto next = std::min_element(slices_.begin(), slices_.end(), [](const Slice& a, const Slice& b) { return a.fileBytes < b.fileBytes; });
        const auto it = entries_.find(next->id);
        const bool wanted = it != entries_.end() && it->second.generation == next->generation;
        if (wanted) {
            if (!next->decoder) next->decoder = std::make_unique<SoundDecoder>(next->file, rate_);
            if (next->decoder->step(4096)) continue;  // (on to the loop's condition)
            std::shared_ptr<SoundData> data = next->decoder->take();
            if (data && next->stretch != 1.0f) data = stretchSound(*data, next->stretch);
            inbox_->results.push_back({next->id, next->generation, std::move(data)});  // ready() takes it
        }
        slices_.erase(next);
    } while (!slices_.empty() && Clock::now() < until);
}

std::shared_ptr<const SoundData> SoundCache::get(AssetId id, const fs::path& file, float stretch) {
    auto [it, added] = entries_.try_emplace(id);
    Entry& e = it->second;
    e.stretch = stretch;
    if (added || e.state == State::None || (e.state == State::Ready && !e.data) ||  // new, or its samples were dropped,
        (e.state == State::Failed && e.failedAt != vfs::generation()))                           // or its file may have come (a web game)
        queue(id, file, e);
    if (e.state != State::Ready) return nullptr;
    e.lastUsed = ++clock_;
    std::shared_ptr<const SoundData> data = e.data;  // (in use now: trim() keeps it, also when it alone is over the budget)
    if (e.waiting) {
        e.waiting = false;
        trim();
    }
    return data;
}

void SoundCache::request(AssetId id, const fs::path& file, float stretch) { (void)get(id, file, stretch); }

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
    // stretched versions of the same file go with it
    if (it->second.stretch == 1.0f && !it->second.file.empty()) {
        std::vector<AssetId> stretched;
        for (const auto& [key, other] : entries_)
            if (key != id && other.stretch != 1.0f && other.file == it->second.file) stretched.push_back(key);
        for (AssetId key : stretched) invalidate(key);
    }
    Entry& e = entries_[id];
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
    if (!async_ || !inbox_) return out;
    std::vector<Result> results;
    {
        std::lock_guard lock(inbox_->mutex);
        results.swap(inbox_->results);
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
    // A sound that has just been decoded is wanted by a voice that takes it at the next tick. Dropped before that, one
    // larger than what is left of the budget would be decoded again and again and never play.
    const auto now = std::chrono::steady_clock::now();
    auto expected = [&](const Entry& e) { return e.waiting && now - e.arrived < std::chrono::seconds(1); };
    std::vector<std::pair<uint64_t, AssetId>> unused;
    for (const auto& [id, e] : entries_)
        if (!expected(e) && e.data && e.pins == 0 && e.data.use_count() == 1) unused.emplace_back(e.lastUsed, id);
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
