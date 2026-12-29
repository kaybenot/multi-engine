#include "me/assets/AssetManager.h"
#include "me/assets/GeneratedAssets.h"
#include "me/assets/RuntimeMeshes.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <shared_mutex>
#include <thread>

#include "me/core/JobSystem.h"
#include "me/core/Log.h"
#include "me/core/VirtualFiles.h"

namespace me {
namespace fs = std::filesystem;

namespace {

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

FileStamp stampOf(const fs::path& file) {
    if (RuntimeMeshes::isFile(file)) {  // in memory
        uint64_t revision = 0;
        RuntimeMeshes::instance().find(file, &revision);
        return static_cast<FileStamp>(revision);
    }
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    if (ec) return vfs::isFile(file) ? 1 : 0;  // a file in a content package: there, and it never changes
    const FileStamp stamp = static_cast<FileStamp>(t.time_since_epoch().count());
    return stamp == 0 ? 1 : stamp;  // 0 means "not looked at"
}

std::string fileKey(const fs::path& file) { return file.lexically_normal().generic_string(); }

// Versions are unique in the process: a holder that compares versions notices a slot that was made again.
std::atomic<uint64_t> g_version{0};

}  // namespace

size_t AssetSet::done() const {
    size_t n = 0;
    for (const auto& slot : slots_) n += slot->state.load(std::memory_order_acquire) != AssetState::Loading ? 1 : 0;
    return n;
}

struct AssetManager::Impl {
    using SlotPtr = std::shared_ptr<detail::AssetSlot>;
    struct Type {
        Loader loader;  // loader.load empty: none registered
        std::unordered_map<AssetId, SlotPtr> byId;
        std::unordered_map<std::string, SlotPtr> byFile;
        std::atomic<uint64_t> generation{1};
        size_t budget = 0;
        uint64_t evicted = 0;
    };
    mutable std::shared_mutex mutex;  // types and their slot tables
    std::unordered_map<std::type_index, std::unique_ptr<Type>> types;
    std::atomic<int> loading{0};
    std::mutex idleMutex;
    std::condition_variable idle;
    std::mutex settledMutex;
    std::condition_variable settled;  // an asset is no longer Loading
    std::atomic<uint64_t> loads{0}, reloads{0};
    std::atomic<uint64_t> trimClock{1};
    std::atomic<uint64_t> useTick{1};
    std::atomic<bool> overBudget{false};  // a type takes more than its budget: what was in use is looked at again
    std::mutex pollMutex;
    double lastPoll = 0.0;
    // fileChanged(): when each file was last looked at
    std::mutex watchMutex;
    std::unordered_map<std::string, double> watched;

    // Returns when a load that another thread does has ended. (Woken by it: a sleep of a fraction of a millisecond takes
    // whole ones on Windows.)
    void settle(const detail::AssetSlot& slot) {
        std::unique_lock lock(settledMutex);
        settled.wait(lock, [&] { return slot.state.load(std::memory_order_acquire) != AssetState::Loading; });
    }
    void setState(detail::AssetSlot& slot, AssetState state) {
        {
            std::lock_guard lock(settledMutex);
            slot.state.store(state, std::memory_order_release);
        }
        settled.notify_all();
    }

    Type& type(std::type_index index) {  // (exclusive lock held)
        auto& entry = types[index];
        if (!entry) entry = std::make_unique<Type>();
        return *entry;
    }
    const Type* find(std::type_index index) const {
        const auto it = types.find(index);
        return it == types.end() ? nullptr : it->second.get();
    }
    Type* find(std::type_index index) {
        const auto it = types.find(index);
        return it == types.end() ? nullptr : it->second.get();
    }

    // Where the loader's file of an asset is; "" with `error` when the database does not know the asset or it
    // is not what the loader reads.
    static fs::path locate(const Loader& loader, AssetId id, std::string& error) {
        if (isRuntimeMesh(id) && !loader.importedExtension.empty()) return RuntimeMeshes::file(id, loader.importedExtension.c_str());
        const AssetDatabase* assets = activeAssets();
        if (!assets || id == 0) {
            error = "no asset " + AssetDatabase::idToString(id);
            return {};
        }
        if (!loader.importedExtension.empty()) return assets->importedPath(id, loader.importedExtension.c_str());
        const AssetInfo* info = assets->find(id);
        if (!info) {
            error = "no asset " + AssetDatabase::idToString(id);
            return {};
        }
        if ((loader.checkKind && loader.kind != AssetType::Unknown && info->type != loader.kind) ||
            (!loader.extension.empty() && info->path.extension() != loader.extension)) {
            error = info->relative + " is not an asset of this type";
            return {};
        }
        return info->path;
    }

    // Nobody holds the asset, nor (AssetManager::registerLoader(), `held`) what is in it (exclusive lock held).
    static bool unused(const Type& t, const SlotPtr& slot) {
        if (slot.use_count() != 1 || slot->pinned || slot->reloading.load(std::memory_order_acquire) ||
            slot->state.load(std::memory_order_acquire) == AssetState::Loading)
            return false;
        if (!t.loader.held) return true;
        std::lock_guard slotLock(slot->mutex);
        return !slot->value || !t.loader.held(slot->value.get());
    }

    // Unused assets of a type beyond its budget, least recently used first (exclusive lock held).
    void enforceBudget(Type& t) {
        if (t.budget == 0) return;
        size_t bytes = 0;
        std::vector<const SlotPtr*> old;
        const uint64_t tick = useTick.load(std::memory_order_relaxed);
        auto look = [&](const SlotPtr& slot) {
            if (slot->state.load(std::memory_order_acquire) != AssetState::Ready) return;
            {
                std::lock_guard slotLock(slot->mutex);
                bytes += slot->bytes;
            }
            if (slot->lastTick.load(std::memory_order_relaxed) + 1 < tick) old.push_back(&slot);
        };
        for (const auto& [id, slot] : t.byId) look(slot);
        for (const auto& [file, slot] : t.byFile) look(slot);
        if (bytes <= t.budget) return;
        std::sort(old.begin(), old.end(), [](const SlotPtr* a, const SlotPtr* b) {
            return (*a)->lastTick.load(std::memory_order_relaxed) < (*b)->lastTick.load(std::memory_order_relaxed);
        });
        for (const SlotPtr* entry : old) {
            if (bytes <= t.budget) break;
            if (!unused(t, *entry)) continue;
            detail::AssetSlot* slot = entry->get();
            bytes -= std::min(bytes, slot->bytes);
            ++t.evicted;
            if (slot->byFile) t.byFile.erase(fileKey(slot->file));
            else t.byId.erase(slot->id);
        }
        if (bytes > t.budget) overBudget.store(true, std::memory_order_relaxed);
    }
};

AssetManager& AssetManager::instance() {
    // Never destroyed: loads may still run on job threads while the process ends.
    static AssetManager* manager = new AssetManager();
    return *manager;
}

AssetManager::AssetManager() : impl_(std::make_unique<Impl>()) {}
AssetManager::~AssetManager() = default;

void AssetManager::setLoader(std::type_index type, Loader loader, const AssetLoaderOptions& options) {
    loader.importedExtension = options.importedExtension ? options.importedExtension : "";
    loader.extension = options.extension ? options.extension : "";
    loader.label = options.label ? options.label : "assets";
    loader.kind = options.kind;
    loader.checkKind = options.checkKind;
    loader.optional = options.optional;
    loader.watch = options.watch;
    std::unique_lock lock(impl_->mutex);
    Impl::Type& t = impl_->type(type);
    t.loader = std::move(loader);
    if (options.budget) t.budget = options.budget;
    // what was asked for while nobody could load it is asked for again
    std::erase_if(t.byId, [](const auto& kv) { return kv.second->state.load(std::memory_order_acquire) == AssetState::Failed; });
    std::erase_if(t.byFile, [](const auto& kv) { return kv.second->state.load(std::memory_order_acquire) == AssetState::Failed; });
}

void AssetManager::removeLoader(std::type_index type) {
    waitIdle();  // no job may still be inside the loader's code (its package is going away)
    std::unique_lock lock(impl_->mutex);
    Impl::Type* t = impl_->find(type);
    if (!t) return;
    t->loader = Loader{};
    t->byId.clear();
    t->byFile.clear();
    t->generation.fetch_add(1, std::memory_order_acq_rel);
}

bool AssetManager::hasLoader(std::type_index type) const {
    std::shared_lock lock(impl_->mutex);
    const Impl::Type* t = impl_->find(type);
    return t && t->loader.load != nullptr;
}

// Reads the slot's file with the loader (the calling thread: a job, or the caller of get()).
void AssetManager::read(const std::shared_ptr<detail::AssetSlot>& slot, const Loader& loader, bool reload) {
    fs::path file;
    {
        std::lock_guard lock(slot->mutex);
        file = slot->file;
    }
    std::string error;
    GeneratedAssets::instance().prepare(file, &error);
    const FileStamp stamp = stampOf(file);
    // a file that is not there: nothing to read (and nothing to say when the loader expects that)
    const bool missing = stamp == 0;
    if (missing) vfs::reportMissing(file);
    std::shared_ptr<void> value = loader.load && !missing ? loader.load(file, &error) : nullptr;
    bool usable = false;
    std::string problem;
    {
        std::lock_guard lock(slot->mutex);
        if (value) {
            slot->bytes = loader.bytes ? loader.bytes(value.get()) : 0;
            slot->value = std::move(value);
            slot->error.clear();
        } else {
            slot->error = error.empty() ? "cannot read " + file.generic_string() : error;
            if (!reload) slot->value.reset();  // a file that broke keeps its last good version
            if (!(missing && loader.optional)) problem = slot->error;
        }
        slot->stamp = stamp;
        usable = slot->value != nullptr;
    }
    slot->version.store(g_version.fetch_add(1, std::memory_order_acq_rel) + 1, std::memory_order_release);
    impl_->setState(*slot, usable ? AssetState::Ready : AssetState::Failed);
    slot->reloading.store(false, std::memory_order_release);
    (reload ? impl_->reloads : impl_->loads).fetch_add(1, std::memory_order_relaxed);
    if (!problem.empty()) logWarn("{}: {}", loader.label, problem);
}

// One load ended (after the job let go of its slot: waitIdle() + trim() sees it unused).
void AssetManager::loaded(std::type_index type) {
    {
        std::unique_lock lock(impl_->mutex);
        if (Impl::Type* t = impl_->find(type)) impl_->enforceBudget(*t);
    }
    if (impl_->loading.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard lock(impl_->idleMutex);
        impl_->idle.notify_all();
    }
}

std::shared_ptr<detail::AssetSlot> AssetManager::peek(std::type_index type, AssetId id) const {
    std::shared_lock lock(impl_->mutex);
    const Impl::Type* t = impl_->find(type);
    if (!t) return nullptr;
    const auto it = t->byId.find(id);
    return it == t->byId.end() ? nullptr : it->second;
}

std::shared_ptr<detail::AssetSlot> AssetManager::acquire(std::type_index type, AssetId id, const fs::path* file, bool wait, bool fresh) {
    std::shared_ptr<detail::AssetSlot> slot;
    const std::string key = file ? fileKey(*file) : std::string();
    {  // the usual case: it is there
        std::shared_lock lock(impl_->mutex);
        if (const Impl::Type* t = impl_->find(type)) {
            if (file) {
                const auto it = t->byFile.find(key);
                if (it != t->byFile.end()) slot = it->second;
            } else {
                const auto it = t->byId.find(id);
                if (it != t->byId.end()) slot = it->second;
            }
        }
    }
    Loader loader;
    bool start = false;
    if (!slot) {
        std::unique_lock lock(impl_->mutex);
        Impl::Type& t = impl_->type(type);
        auto& entry = file ? t.byFile[key] : t.byId[id];
        if (!entry) {
            entry = std::make_shared<detail::AssetSlot>();
            entry->id = id;
            entry->type = type;
            entry->byFile = file != nullptr;
            if (!t.loader.load) {
                entry->error = "no loader for assets of this type";
                entry->state.store(AssetState::Failed, std::memory_order_release);
            } else {
                entry->file = file ? *file : Impl::locate(t.loader, id, entry->error);
                if (entry->file.empty()) {
                    entry->state.store(AssetState::Failed, std::memory_order_release);
                } else {
                    loader = t.loader;
                    start = true;
                    impl_->loading.fetch_add(1, std::memory_order_acq_rel);
                }
            }
        }
        slot = entry;
    }
    // (written only when they change: many threads read the same assets every tick)
    if (const uint64_t clock = impl_->trimClock.load(std::memory_order_relaxed); slot->lastUsed.load(std::memory_order_relaxed) != clock)
        slot->lastUsed.store(clock, std::memory_order_relaxed);
    if (const uint64_t tick = impl_->useTick.load(std::memory_order_relaxed); slot->lastTick.load(std::memory_order_relaxed) != tick)
        slot->lastTick.store(tick, std::memory_order_relaxed);
    if (start) {
        if (wait) {
            if (slot->claimed.exchange(true, std::memory_order_acq_rel)) {  // another thread was quicker
                impl_->settle(*slot);
            } else {
                read(slot, loader, false);
            }
            loaded(type);
        } else {
            JobSystem::instance().run(
                [this, slot, loader, type]() mutable {
                    if (!slot->claimed.exchange(true, std::memory_order_acq_rel)) read(slot, loader, false);
                    slot.reset();
                    loaded(type);
                },
                JobSystem::Priority::Background);
        }
    } else if (wait) {
        // Somebody else is to load it. A job that has not come to it yet: it is read here, now (the job may wait for this
        // very thread: a worker that needs the asset). Otherwise wait for it to end (helping with other jobs would risk
        // running a long one).
        if (slot->state.load(std::memory_order_acquire) == AssetState::Loading && !slot->claimed.exchange(true, std::memory_order_acq_rel)) {
            {
                std::shared_lock lock(impl_->mutex);
                if (const Impl::Type* t = impl_->find(type)) loader = t->loader;
            }
            impl_->loading.fetch_add(1, std::memory_order_acq_rel);
            read(slot, loader, false);
            loaded(type);
        }
        impl_->settle(*slot);
        if (fresh && hotReload()) {
            // it was in memory: is it still what the file says?
            {
                std::shared_lock lock(impl_->mutex);
                if (const Impl::Type* t = impl_->find(type)) loader = t->loader;
            }
            bool differs = false;
            if (loader.load && loader.watch) {
                std::lock_guard slotLock(slot->mutex);
                if (!slot->pinned) {
                    if (slot->file.empty()) {
                        std::string ignored;
                        slot->file = Impl::locate(loader, slot->id, ignored);
                        differs = !slot->file.empty();
                    } else {
                        const FileStamp stamp = stampOf(slot->file);
                        differs = stamp != 0 && stamp != slot->stamp;
                    }
                }
            }
            if (differs && !slot->reloading.exchange(true, std::memory_order_acq_rel)) {
                impl_->loading.fetch_add(1, std::memory_order_acq_rel);
                read(slot, loader, true);
                {
                    std::shared_lock lock(impl_->mutex);
                    if (Impl::Type* t = impl_->find(type)) t->generation.fetch_add(1, std::memory_order_acq_rel);
                }
                loaded(type);
            }
        }
    }
    return slot;
}

AssetSet AssetManager::preloadSet(const std::vector<AssetId>& ids) {
    AssetSet set;
    const AssetDatabase* assets = activeAssets();
    if (!assets) return set;
    // which types take which kinds (the loaders may change while this runs: the list is a copy)
    struct Taker {
        std::type_index type;
        AssetType kind;
        std::string extension;
    };
    std::vector<Taker> takers;
    {
        std::shared_lock lock(impl_->mutex);
        for (const auto& [type, t] : impl_->types)
            if (t->loader.load && t->loader.kind != AssetType::Unknown) takers.push_back({type, t->loader.kind, t->loader.extension});
    }
    for (AssetId id : ids) {
        const AssetInfo* info = assets->find(id);
        if (!info) continue;
        for (const Taker& taker : takers) {
            if (taker.kind != info->type) continue;
            if (!taker.extension.empty() && info->path.extension() != taker.extension) continue;
            set.slots_.push_back(acquire(taker.type, id, nullptr, false));
        }
    }
    return set;
}

void AssetManager::putValue(std::type_index type, AssetId id, std::shared_ptr<void> value) {
    if (id == 0 || !value) return;
    std::shared_ptr<detail::AssetSlot> slot;
    std::function<size_t(const void*)> bytes;
    {
        std::unique_lock lock(impl_->mutex);
        Impl::Type& t = impl_->type(type);
        auto& entry = t.byId[id];
        if (!entry) {
            entry = std::make_shared<detail::AssetSlot>();
            entry->id = id;
            entry->type = type;
            std::string ignored;
            if (t.loader.load) entry->file = Impl::locate(t.loader, id, ignored);
        }
        slot = entry;
        bytes = t.loader.bytes;
        t.generation.fetch_add(1, std::memory_order_acq_rel);
    }
    // (a load that is running for it ends after this and wins: the file's content. Editors put() what they then write.)
    {
        std::lock_guard lock(slot->mutex);
        slot->pinned = slot->file.empty() || stampOf(slot->file) == 0;
        slot->stamp = slot->pinned ? 0 : stampOf(slot->file);
        slot->bytes = bytes ? bytes(value.get()) : 0;
        slot->value = std::move(value);
        slot->error.clear();
    }
    slot->version.store(g_version.fetch_add(1, std::memory_order_acq_rel) + 1, std::memory_order_release);
    impl_->setState(*slot, AssetState::Ready);
    slot->lastUsed.store(impl_->trimClock.load(std::memory_order_relaxed), std::memory_order_relaxed);
    slot->lastTick.store(impl_->useTick.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

bool AssetManager::isPinned(std::type_index type, AssetId id) const {
    std::shared_lock lock(impl_->mutex);
    const Impl::Type* t = impl_->find(type);
    if (!t) return false;
    const auto it = t->byId.find(id);
    if (it == t->byId.end()) return false;
    std::lock_guard slotLock(it->second->mutex);
    return it->second->pinned;
}

void AssetManager::setHotReload(bool enabled) { hotReload_.store(enabled, std::memory_order_relaxed); }

void AssetManager::pollChanges() {
    const uint64_t tick = impl_->useTick.fetch_add(1, std::memory_order_relaxed);
    // (not only when something loads: what was needed until the last load may not be anymore)
    if (tick % 16 == 0 && impl_->overBudget.exchange(false, std::memory_order_relaxed)) {
        std::unique_lock lock(impl_->mutex);
        for (auto& [type, t] : impl_->types) impl_->enforceBudget(*t);
    }
    if (!hotReload()) return;
    {
        const double t = nowSeconds();
        std::lock_guard lock(impl_->pollMutex);
        if (t - impl_->lastPoll < 0.5) return;
        impl_->lastPoll = t;
    }
    checkFiles(false);
}

void AssetManager::refresh() {
    if (!hotReload()) return;
    waitIdle();
    checkFiles(true);
}

void AssetManager::retryFailed() { checkFiles(false, true); }

// Looks at the file of every loaded asset (onlyFailed: of those that could not be read) and reads the changed ones again: as background jobs, or (`now`) on
// this thread before it returns.
void AssetManager::checkFiles(bool now, bool onlyFailed) {
    struct Candidate {
        std::shared_ptr<detail::AssetSlot> slot;
        std::type_index type;
        Loader loader;
    };
    std::vector<Candidate> candidates;
    {
        std::shared_lock lock(impl_->mutex);
        for (const auto& [type, t] : impl_->types) {
            if (!t->loader.load || (!t->loader.watch && !onlyFailed)) continue;
            auto look = [&](const std::shared_ptr<detail::AssetSlot>& slot) {
                const AssetState state = slot->state.load(std::memory_order_acquire);
                if (state == AssetState::Loading || (onlyFailed && state != AssetState::Failed) || slot->reloading.load(std::memory_order_acquire)) return;
                candidates.push_back({slot, type, t->loader});
            };
            for (const auto& [id, slot] : t->byId) look(slot);
            for (const auto& [file, slot] : t->byFile) look(slot);
        }
    }
    std::vector<Candidate> changed;
    for (Candidate& c : candidates) {
        bool differs = false;
        {
            std::lock_guard slotLock(c.slot->mutex);
            if (c.slot->pinned) continue;
            if (c.slot->file.empty()) {
                // the database did not know the asset when it was asked for: maybe it does now
                std::string ignored;
                c.slot->file = Impl::locate(c.loader, c.slot->id, ignored);
                differs = !c.slot->file.empty();
            } else {
                // a file that is gone keeps what was read from it
                const FileStamp stamp = stampOf(c.slot->file);
                differs = stamp != 0 && stamp != c.slot->stamp;
            }
        }
        if (!differs || c.slot->reloading.exchange(true, std::memory_order_acq_rel)) continue;
        impl_->loading.fetch_add(1, std::memory_order_acq_rel);
        changed.push_back(std::move(c));
    }
    for (Candidate& c : changed) {
        auto job = [this, slot = std::move(c.slot), loader = std::move(c.loader), type = c.type]() mutable {
            read(slot, loader, true);
            slot.reset();
            {
                std::shared_lock lock(impl_->mutex);
                if (Impl::Type* t = impl_->find(type)) t->generation.fetch_add(1, std::memory_order_acq_rel);
            }
            loaded(type);
        };
        if (now) job();
        else JobSystem::instance().run(std::move(job), JobSystem::Priority::Background);
    }
}

void AssetManager::invalidate(AssetId id) {
    std::unique_lock lock(impl_->mutex);
    for (auto& [type, t] : impl_->types) {
        const auto it = t->byId.find(id);
        // holders keep what they have; the next load() makes a new slot and reads the file again
        if (it == t->byId.end() || it->second->state.load(std::memory_order_acquire) == AssetState::Loading) continue;
        {
            std::lock_guard slotLock(it->second->mutex);
            if (it->second->pinned) continue;
        }
        t->byId.erase(it);
        t->generation.fetch_add(1, std::memory_order_acq_rel);
    }
}

void AssetManager::forget(AssetId id) {
    std::unique_lock lock(impl_->mutex);
    for (auto& [type, t] : impl_->types)
        if (t->byId.erase(id) > 0) t->generation.fetch_add(1, std::memory_order_acq_rel);  // (a job that reads one keeps its slot)
}

void AssetManager::invalidateOne(std::type_index type, AssetId id) {
    std::unique_lock lock(impl_->mutex);
    Impl::Type* t = impl_->find(type);
    if (!t) return;
    const auto it = t->byId.find(id);
    if (it == t->byId.end() || it->second->state.load(std::memory_order_acquire) == AssetState::Loading) return;
    t->byId.erase(it);  // also an asset of put(): the caller names it
    t->generation.fetch_add(1, std::memory_order_acq_rel);
}

void AssetManager::invalidateType(std::type_index type, bool alsoPut) {
    std::unique_lock lock(impl_->mutex);
    Impl::Type* t = impl_->find(type);
    if (!t) return;
    auto drop = [&](auto& table) {
        for (auto it = table.begin(); it != table.end();) {
            bool keep = it->second->state.load(std::memory_order_acquire) == AssetState::Loading;
            if (!keep && !alsoPut) {
                std::lock_guard slotLock(it->second->mutex);
                keep = it->second->pinned;
            }
            it = keep ? std::next(it) : table.erase(it);
        }
    };
    drop(t->byId);
    drop(t->byFile);
    t->generation.fetch_add(1, std::memory_order_acq_rel);
}

void AssetManager::invalidateAll() {
    {
        std::unique_lock lock(impl_->mutex);
        for (auto& [type, t] : impl_->types) {
            auto drop = [&](auto& table) {
                for (auto it = table.begin(); it != table.end();) {
                    bool keep = it->second->state.load(std::memory_order_acquire) == AssetState::Loading;
                    if (!keep) {
                        std::lock_guard slotLock(it->second->mutex);
                        keep = it->second->pinned;
                    }
                    it = keep ? std::next(it) : table.erase(it);
                }
            };
            drop(t->byId);
            drop(t->byFile);
            t->generation.fetch_add(1, std::memory_order_acq_rel);
        }
    }
    std::lock_guard watchLock(impl_->watchMutex);
    impl_->watched.clear();
}

uint64_t AssetManager::generationOf(std::type_index type) const {
    std::shared_lock lock(impl_->mutex);
    const Impl::Type* t = impl_->find(type);
    return t ? t->generation.load(std::memory_order_acquire) : 0;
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
    std::shared_lock lock(impl_->mutex);
    for (const auto& [type, t] : impl_->types) {
        auto count = [&](const std::shared_ptr<detail::AssetSlot>& slot) {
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
        };
        for (const auto& [id, slot] : t->byId) count(slot);
        for (const auto& [file, slot] : t->byFile) count(slot);
        s.evicted += t->evicted;
    }
    s.loads = impl_->loads.load(std::memory_order_relaxed);
    s.reloads = impl_->reloads.load(std::memory_order_relaxed);
    return s;
}

AssetManager::TypeStats AssetManager::typeStatsOf(std::type_index type) const {
    TypeStats s;
    std::shared_lock lock(impl_->mutex);
    const Impl::Type* t = impl_->find(type);
    if (!t) return s;
    auto count = [&](const std::shared_ptr<detail::AssetSlot>& slot) {
        if (slot->state.load(std::memory_order_acquire) != AssetState::Ready) return;
        ++s.assets;
        std::lock_guard slotLock(slot->mutex);
        s.bytes += slot->bytes;
    };
    for (const auto& [id, slot] : t->byId) count(slot);
    for (const auto& [file, slot] : t->byFile) count(slot);
    s.budget = t->budget;
    s.evicted = t->evicted;
    return s;
}

void AssetManager::setBudgetOf(std::type_index type, size_t bytes) {
    std::unique_lock lock(impl_->mutex);
    Impl::Type& t = impl_->type(type);
    t.budget = bytes;
    impl_->enforceBudget(t);
}

void AssetManager::trim(unsigned keepRecent) {
    std::unique_lock lock(impl_->mutex);
    const uint64_t clock = impl_->trimClock.fetch_add(1, std::memory_order_relaxed);
    impl_->useTick.fetch_add(1, std::memory_order_relaxed);
    for (auto& [type, t] : impl_->types) {
        auto drop = [&](auto& table) {
            for (auto it = table.begin(); it != table.end();) {
                const bool old = it->second->lastUsed.load(std::memory_order_relaxed) + keepRecent <= clock;
                it = old && Impl::unused(*t, it->second) ? table.erase(it) : std::next(it);
            }
        };
        drop(t->byId);
        drop(t->byFile);
        impl_->enforceBudget(*t);
    }
}

void AssetManager::waitIdle() {
    std::unique_lock lock(impl_->idleMutex);
    impl_->idle.wait(lock, [this] { return impl_->loading.load(std::memory_order_acquire) <= 0; });
}

}  // namespace me
