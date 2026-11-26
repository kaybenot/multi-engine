#pragma once
// Loaded assets of the process: one place that knows what is in memory, loads on the job system and decides
// when files are looked at again.
//
// A package registers how its kind of asset is read from a file (a loader for a C++ type) and asks for assets
// by id. What it gets is shared: the same asset asked for twice is loaded once, and it stays in memory while
// anybody holds it (and for a while after, see trim()).
//
//   AssetManager::instance().registerLoader<VolumeProfile>([](const std::filesystem::path& file, std::string* error) {
//       auto profile = std::make_shared<VolumeProfile>();
//       return readVolumeProfile(file, *profile, error) ? profile : nullptr;
//   });
//   AssetRef<VolumeProfile> profile = AssetManager::instance().load<VolumeProfile>(id);   // returns at once
//   if (const VolumeProfile* p = profile.get()) ...                                       // null until it is ready
//   auto now = AssetManager::instance().get<VolumeProfile>(id);                           // or: loaded before it returns
//
// Loading runs as a Background job (me/core/JobSystem.h): a frame never reads a file because something on
// screen needs an asset. preload() asks for many at once (a map's assets behind its loading screen).
//
// Files that change. While a project is worked on (the editor, tools, tests: hot reload on, the default) assets
// are checked against their files a few times a second, from one place (pollChanges()), and read again when a
// file changed; whoever holds an AssetRef sees the new one at its next get(). A built game (GameRuntime::load)
// turns hot reload off: it never looks at a file again once it is loaded, and fileChanged() (for code that
// keeps its own data of a file) answers "no" without touching the disk. Caches of packages that are not
// AssetRefs yet ask hotReload() before they look at a file's time.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "me/assets/AssetDatabase.h"

namespace me {

enum class AssetState : uint8_t {
    Loading,  // asked for, not read yet
    Ready,
    Failed,   // no such asset, no loader for it, or its file could not be read (error())
};

// A file's time as fileChanged() keeps it (0: not looked at).
using FileStamp = int64_t;

namespace detail {
struct AssetSlot {
    AssetId id = 0;
    std::type_index type{typeid(void)};
    std::filesystem::path file;
    std::atomic<AssetState> state{AssetState::Loading};
    std::mutex mutex;                 // value, error
    std::shared_ptr<void> value;      // the loaded asset (replaced when its file is read again)
    std::string error;
    FileStamp stamp = 0;
    std::atomic<uint64_t> version{0};  // counts loads: a holder that keeps derived data compares it
    std::atomic<uint64_t> lastUsed{0};
    size_t bytes = 0;
};
}  // namespace detail

// A shared asset of type T. Cheap to copy; null (default) refers to nothing.
template <class T>
class AssetRef {
public:
    AssetRef() = default;
    explicit operator bool() const { return slot_ != nullptr; }
    AssetId id() const { return slot_ ? slot_->id : 0; }
    AssetState state() const { return slot_ ? slot_->state.load(std::memory_order_acquire) : AssetState::Failed; }
    bool ready() const { return state() == AssetState::Ready; }
    // The asset, or null while it loads or when it failed. The pointer stays valid while the returned
    // shared_ptr lives (also when the file is read again meanwhile).
    std::shared_ptr<const T> get() const {
        if (!slot_ || slot_->state.load(std::memory_order_acquire) != AssetState::Ready) return nullptr;
        std::lock_guard lock(slot_->mutex);
        return std::static_pointer_cast<const T>(slot_->value);
    }
    // Why it failed ("" otherwise).
    std::string error() const {
        if (!slot_) return {};
        std::lock_guard lock(slot_->mutex);
        return slot_->error;
    }
    // Changes when the asset was loaded again (a changed file).
    uint64_t version() const { return slot_ ? slot_->version.load(std::memory_order_acquire) : 0; }

private:
    friend class AssetManager;
    std::shared_ptr<detail::AssetSlot> slot_;
};

class AssetManager {
public:
    static AssetManager& instance();

    // How assets of type T are read from a file: returns the asset, or null with `error`. Called on job threads
    // (several at once for different files): it must not touch anything but its file. `bytes` (optional) says
    // how much memory an asset takes, for the statistics and trim().
    template <class T>
    void registerLoader(std::function<std::shared_ptr<T>(const std::filesystem::path& file, std::string* error)> load,
                        std::function<size_t(const T&)> bytes = nullptr) {
        Loader loader;
        loader.load = [load = std::move(load)](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<void> { return load(file, error); };
        if (bytes) loader.bytes = [bytes = std::move(bytes)](const void* value) { return bytes(*static_cast<const T*>(value)); };
        setLoader(std::type_index(typeid(T)), std::move(loader));
    }
    template <class T>
    void unregisterLoader() {
        removeLoader(std::type_index(typeid(T)));
    }

    // The asset, loading in the background if it is not in memory (the active AssetDatabase says where its
    // file is). Returns at once.
    template <class T>
    AssetRef<T> load(AssetId id) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), id, false);
        return ref;
    }
    // The asset, read before this returns if it is not in memory (tools, tests, code that cannot wait). Null
    // when it cannot be loaded.
    template <class T>
    std::shared_ptr<const T> get(AssetId id) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), id, true);
        return ref.get();
    }
    // Starts loading every asset of the list (of type T) and returns the references; ready(refs) says when
    // all of them are there.
    template <class T>
    std::vector<AssetRef<T>> preload(const std::vector<AssetId>& ids) {
        std::vector<AssetRef<T>> out;
        out.reserve(ids.size());
        for (AssetId id : ids) out.push_back(load<T>(id));
        return out;
    }

    // ---- files that change
    // On unless a built game turned it off (see the top of this file).
    void setHotReload(bool enabled);
    bool hotReload() const { return hotReload_.load(std::memory_order_relaxed); }
    // The editor, every frame: a few times a second it looks at the files of loaded assets and reads the
    // changed ones again. Nothing when hot reload is off.
    void pollChanges();
    // Read everything again at the next use (the editor after it imported files, a tool that wrote assets).
    void invalidate(AssetId id);
    void invalidateAll();

    // For code that keeps its own data of a file: true when the file changed since `stamp` was taken (and
    // `stamp` is updated). With hot reload off it returns false and does not touch the disk; with it on a file
    // is looked at twice a second at most. A `stamp` of 0 takes the file's time and reports no change.
    bool fileChanged(const std::filesystem::path& file, FileStamp& stamp);
    // The file's time now (0: no such file).
    FileStamp fileStamp(const std::filesystem::path& file) const;

    // ---- memory
    struct Stats {
        size_t assets = 0;   // in memory
        size_t loading = 0;
        size_t failed = 0;
        size_t bytes = 0;    // as the loaders report
        uint64_t loads = 0;  // files read since the process started
        uint64_t reloads = 0;
    };
    Stats stats() const;
    // Drops assets nobody holds any more. `keepRecent`: those used within this many trim() calls stay (a map
    // change frees what the old map used, not what both use).
    void trim(unsigned keepRecent = 0);
    // Blocks until nothing is loading (tests, a loading screen that wants everything).
    void waitIdle();

    AssetManager(const AssetManager&) = delete;
    AssetManager& operator=(const AssetManager&) = delete;

private:
    struct Loader {
        std::function<std::shared_ptr<void>(const std::filesystem::path&, std::string*)> load;
        std::function<size_t(const void*)> bytes;
    };
    AssetManager();
    ~AssetManager();
    void setLoader(std::type_index type, Loader loader);
    void removeLoader(std::type_index type);
    std::shared_ptr<detail::AssetSlot> acquire(std::type_index type, AssetId id, bool wait);
    void read(const std::shared_ptr<detail::AssetSlot>& slot, const Loader& loader, bool reload);
    void loaded();

    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> hotReload_{true};
};

}  // namespace me
