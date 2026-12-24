#pragma once
// Decoded sounds of the audio engine: every sound file that plays without streaming is decoded once (32-bit
// float, the file's channels, the engine's sample rate) and kept, so playing it again costs nothing but mixing.
//
//   - Decoding runs on the cache's loader thread, never on the caller's (asynchronous mode); get() returns
//     null until the sound is there, and ready() names the sounds that arrived since the last call.
//     Synchronous mode (tests, offline mixing) decodes inside get(). Without threads (the web build) asynchronous
//     mode decodes a piece at a time inside work(), the shortest files first.
//   - A budget in bytes: when the cache is over it, the sounds played longest ago that nothing plays now
//     and nothing pinned are dropped. Sounds in use are never dropped.
//   - Pinned sounds (preloaded events) stay until unpinned.
//   - The length of every sound seen stays known after its samples are dropped (virtual voices need it).
//
// One thread calls the cache (the audio engine, under its lock); the loader thread is internal.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "me/core/JobSystem.h"
#include "me/assets/AssetDatabase.h"
#include "me/audio/SoundFile.h"

namespace me::audio {

class SoundCache {
public:
    struct Stats {
        size_t bytes = 0;         // decoded samples held
        size_t budget = 0;
        int sounds = 0;           // decoded sounds held
        int loading = 0;          // queued or being decoded
        uint64_t decoded = 0;     // files decoded since start()
        uint64_t decodedByCaller = 0;  // of those, inside get() / preload() (synchronous mode)
        uint64_t evicted = 0;
    };

    SoundCache() = default;
    ~SoundCache();
    SoundCache(const SoundCache&) = delete;
    SoundCache& operator=(const SoundCache&) = delete;

    void start(uint32_t sampleRate, size_t budgetBytes, bool async);
    // Without threads: decodes what is queued for about `seconds`. Elsewhere it does nothing.
    void work(double seconds);
    void stop();  // joins the loader thread and drops everything
    bool async() const { return async_; }

    // The decoded sound, or null: it is not decoded yet (then it is queued; watch ready()) or cannot be read
    // (failed()).
    // `stretch` != 1: the sound stretched in time by that factor (Stretch.h), cached under `id` (stretchedKey()).
    std::shared_ptr<const SoundData> get(AssetId id, const std::filesystem::path& file, float stretch = 1.0f);
    // Queues the sound without waiting for it (synchronous mode: decodes it now).
    void request(AssetId id, const std::filesystem::path& file, float stretch = 1.0f);
    bool failed(AssetId id) const;
    bool loaded(AssetId id) const;
    // Frames of the sound at the cache's sample rate, and its channels; false while it has never been decoded.
    bool info(AssetId id, uint64_t& frames, uint32_t& channels) const;

    // Pinned sounds are not dropped for the budget. Counts: pin twice, unpin twice.
    void pin(AssetId id);
    void unpin(AssetId id);
    // Forgets a sound (its file changed) or all of them; sounds that play keep their samples until they end.
    void invalidate(AssetId id);
    void clear();

    // Takes the loader's results (call it every tick): returns the ids that became available or failed.
    std::vector<AssetId> ready();
    // Drops unused sounds until the cache fits its budget.
    void trim();
    Stats stats() const;

private:
    enum class State : uint8_t { None, Queued, Ready, Failed };
    struct Entry {
        State state = State::None;  // None: nothing asked yet (pinned only, or forgotten)
        std::shared_ptr<const SoundData> data;
        uint64_t frames = 0;
        uint32_t channels = 0;
        bool known = false;  // frames / channels valid (also after its samples were dropped)
        uint64_t lastUsed = 0;
        int pins = 0;
        // decoded for a voice that has not taken it yet: until then (at most a moment) the budget does not drop it
        bool waiting = false;
        std::chrono::steady_clock::time_point arrived{};
        uint64_t generation = 0;  // results of an older request are thrown away
        uint32_t failedAt = 0;  // Failed: vfs::generation() then
        float stretch = 1.0f;     // a stretched version of a sound
        std::filesystem::path file;  // (to forget stretched versions with their file)
    };
    struct Result {
        AssetId id;
        uint64_t generation;
        std::shared_ptr<SoundData> data;
    };
    // Where the decoding jobs (Background jobs of the process's job system, me/core/JobSystem.h) leave their
    // results. Shared with the jobs: one that starts after stop() finds it closed and does nothing.
    struct Inbox {
        std::mutex mutex;
        std::vector<Result> results;
        std::atomic<bool> closed{false};
    };
    // A sound decoded by work()
    struct Slice {
        AssetId id;
        uint64_t generation;
        float stretch;
        uint64_t fileBytes;
        std::filesystem::path file;
        std::unique_ptr<SoundDecoder> decoder;  // null: not begun
    };
    void queue(AssetId id, const std::filesystem::path& file, Entry& e);
    void finish(Entry& e, std::shared_ptr<SoundData> data);

    uint32_t rate_ = 48000;
    size_t budget_ = 0;
    bool async_ = false;
    std::unordered_map<AssetId, Entry> entries_;
    size_t bytes_ = 0;
    uint64_t clock_ = 0;
    uint64_t generation_ = 0;
    Stats counters_;
    int loading_ = 0;

    std::vector<Slice> slices_;
    std::shared_ptr<Inbox> inbox_;
    std::vector<JobSystem::Handle> pending_;  // jobs that may still run (stop() waits for them)
};

}  // namespace me::audio
