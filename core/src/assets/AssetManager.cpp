#include "me/assets/AssetManager.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <thread>

#include "me/core/JobSystem.h"
#include "me/core/Log.h"

namespace me {
namespace fs = std::filesystem;

namespace {

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

FileStamp stampOf(const fs::path& file) {
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    if (ec) return 0;
    const FileStamp stamp = static_cast<FileStamp>(t.time_since_epoch().count());
    return stamp == 0 ? 1 : stamp;  // 0 means "not looked at"
}

}  // namespace

struct AssetManager::Impl {
    mutable std::mutex mutex;
    std::unordered_map<std::type_index, Loader> loaders;
    std::map<std::pair<std::type_index, AssetId>, std::shared_ptr<detail::AssetSlot>> slots;
    std::atomic<int> loading{0};
    std::condition_variable idle;
    std::atomic<uint64_t> loads{0}, reloads{0};
    uint64_t trimClock = 1;
    double lastPoll = 0.0;
    // fileChanged(): when each file was last looked at
    std::mutex watchMutex;
    std::unordered_map<std::string, double> watched;
};

AssetManager& AssetManager::instance() {
    // Never destroyed: loads may still run on job threads while the process ends.
    static AssetManager* manager = new AssetManager();
    return *manager;
}

AssetManager::AssetManager() : impl_(std::make_unique<Impl>()) {}
AssetManager::~AssetManager() = default;

void AssetManager::setLoader(std::type_index type, Loader loader) {
    std::lock_guard lock(impl_->mutex);
    impl_->loaders[type] = std::move(loader);
}

void AssetManager::removeLoader(std::type_index type) {
    waitIdle();  // no job may still be inside the loader's code (its package is going away)
    std::lock_guard lock(impl_->mutex);
    impl_->loaders.erase(type);
    for (auto it = impl_->slots.begin(); it != impl_->slots.end();) it = it->first.first == type ? impl_->slots.erase(it) : std::next(it);
}

// Reads the slot's file with the loader (the calling thread: a job, or the caller of get()).
void AssetManager::read(const std::shared_ptr<detail::AssetSlot>& slot, const Loader& loader, bool reload) {
    std::string error;
    std::shared_ptr<void> value = loader.load ? loader.load(slot->file, &error) : nullptr;
    const FileStamp stamp = stampOf(slot->file);
    {
        std::lock_guard lock(slot->mutex);
        if (value) {
            slot->bytes = loader.bytes ? loader.bytes(value.get()) : 0;
            slot->value = std::move(value);
            slot->error.clear();
        } else {
            slot->error = error.empty() ? "cannot read " + slot->file.generic_string() : error;
            if (!reload) slot->value.reset();  // a file that broke keeps its last good version
        }
        slot->stamp = stamp;
    }
    const bool usable = [&] {
        std::lock_guard lock(slot->mutex);
        return slot->value != nullptr;
    }();
    slot->version.fetch_add(1, std::memory_order_acq_rel);
    slot->state.store(usable ? AssetState::Ready : AssetState::Failed, std::memory_order_release);
    (reload ? impl_->reloads : impl_->loads).fetch_add(1, std::memory_order_relaxed);
    if (!usable || !error.empty()) logWarn("assets: {}", slot->error);
}

// One load ended (after the job let go of its slot: waitIdle() + trim() sees it unused).
void AssetManager::loaded() {
    if (impl_->loading.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard lock(impl_->mutex);
        impl_->idle.notify_all();
    }
}

std::shared_ptr<detail::AssetSlot> AssetManager::acquire(std::type_index type, AssetId id, bool wait) {
    std::shared_ptr<detail::AssetSlot> slot;
    Loader loader;
    bool start = false;
    {
        std::lock_guard lock(impl_->mutex);
        auto& entry = impl_->slots[{type, id}];
        if (!entry) {
            entry = std::make_shared<detail::AssetSlot>();
            entry->id = id;
            entry->type = type;
            const auto found = impl_->loaders.find(type);
            AssetDatabase* assets = activeAssets();
            const AssetInfo* info = assets ? assets->find(id) : nullptr;
            if (found == impl_->loaders.end() || !info) {
                entry->error = !info ? "no asset " + AssetDatabase::idToString(id) : std::string("no loader for assets of this type");
                entry->state.store(AssetState::Failed, std::memory_order_release);
            } else {
                entry->file = info->path;
                loader = found->second;
                start = true;
                impl_->loading.fetch_add(1, std::memory_order_acq_rel);
            }
        }
        slot = entry;
        slot->lastUsed.store(impl_->trimClock, std::memory_order_relaxed);
    }
    if (start) {
        if (wait) {
            read(slot, loader, false);
            loaded();
        } else {
            JobSystem::instance().run(
                [this, slot, loader]() mutable {
                    read(slot, loader, false);
                    slot.reset();
                    loaded();
                },
                JobSystem::Priority::Background);
        }
    } else if (wait) {
        // somebody else is loading it: a job. Wait for it (helping with other jobs would risk running a long one).
        while (slot->state.load(std::memory_order_acquire) == AssetState::Loading) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return slot;
}

void AssetManager::setHotReload(bool enabled) { hotReload_.store(enabled, std::memory_order_relaxed); }

void AssetManager::pollChanges() {
    if (!hotReload()) return;
    const double t = nowSeconds();
    std::vector<std::pair<std::shared_ptr<detail::AssetSlot>, Loader>> changed;
    {
        std::lock_guard lock(impl_->mutex);
        if (t - impl_->lastPoll < 0.5) return;
        impl_->lastPoll = t;
        for (auto& [key, slot] : impl_->slots) {
            if (slot->file.empty() || slot->state.load(std::memory_order_acquire) == AssetState::Loading) continue;
            const FileStamp stamp = stampOf(slot->file);
            bool differs = false;
            {
                std::lock_guard slotLock(slot->mutex);
                differs = stamp != 0 && slot->stamp != 0 && stamp != slot->stamp;
                if (slot->stamp == 0) slot->stamp = stamp;  // loaded before hot reload was on
            }
            if (!differs) continue;
            const auto found = impl_->loaders.find(key.first);
            if (found == impl_->loaders.end()) continue;
            impl_->loading.fetch_add(1, std::memory_order_acq_rel);
            changed.emplace_back(slot, found->second);
        }
    }
    for (auto& [slot, loader] : changed)
        JobSystem::instance().run(
            [this, slot = slot, loader = loader]() mutable {
                read(slot, loader, true);
                slot.reset();
                loaded();
            },
            JobSystem::Priority::Background);
}

void AssetManager::invalidate(AssetId id) {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->slots.begin(); it != impl_->slots.end();) {
        // holders keep what they have; the next load() makes a new slot and reads the file again
        if (it->first.second == id && it->second->state.load(std::memory_order_acquire) != AssetState::Loading) it = impl_->slots.erase(it);
        else ++it;
    }
}

void AssetManager::invalidateAll() {
    std::lock_guard lock(impl_->mutex);
    for (auto it = impl_->slots.begin(); it != impl_->slots.end();)
        it = it->second->state.load(std::memory_order_acquire) != AssetState::Loading ? impl_->slots.erase(it) : std::next(it);
    std::lock_guard watchLock(impl_->watchMutex);
    impl_->watched.clear();
}

bool AssetManager::fileChanged(const fs::path& file, FileStamp& stamp) {
    if (!hotReload()) return false;
    const double t = nowSeconds();
    {
        std::lock_guard lock(impl_->watchMutex);
        double& last = impl_->watched[file.generic_string()];
        if (stamp != 0 && t - last < 0.5) return false;
        last = t;
    }
    const FileStamp current = stampOf(file);
    if (stamp == 0) {
        stamp = current;
        return false;
    }
    if (current == 0 || current == stamp) return false;
    stamp = current;
    return true;
}

FileStamp AssetManager::fileStamp(const fs::path& file) const { return stampOf(file); }

AssetManager::Stats AssetManager::stats() const {
    Stats s;
    std::lock_guard lock(impl_->mutex);
    for (const auto& [key, slot] : impl_->slots) {
        switch (slot->state.load(std::memory_order_acquire)) {
            case AssetState::Loading: ++s.loading; break;
            case AssetState::Failed: ++s.failed; break;
            case AssetState::Ready: {
                ++s.assets;
                std::lock_guard slotLock(slot->mutex);
                s.bytes += slot->bytes;
                break;
            }
        }
    }
    s.loads = impl_->loads.load(std::memory_order_relaxed);
    s.reloads = impl_->reloads.load(std::memory_order_relaxed);
    return s;
}

void AssetManager::trim(unsigned keepRecent) {
    std::lock_guard lock(impl_->mutex);
    const uint64_t clock = impl_->trimClock++;
    for (auto it = impl_->slots.begin(); it != impl_->slots.end();) {
        const detail::AssetSlot& slot = *it->second;
        const bool unused = it->second.use_count() == 1 && slot.state.load(std::memory_order_acquire) != AssetState::Loading;
        const bool old = slot.lastUsed.load(std::memory_order_relaxed) + keepRecent <= clock;
        it = unused && old ? impl_->slots.erase(it) : std::next(it);
    }
}

void AssetManager::waitIdle() {
    std::unique_lock lock(impl_->mutex);
    impl_->idle.wait(lock, [this] { return impl_->loading.load(std::memory_order_acquire) <= 0; });
}

}  // namespace me
