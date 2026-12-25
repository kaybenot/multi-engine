#pragma once
// Loaded assets of the process: one place that knows what is in memory, loads on the job system and decides
// when files are looked at again.
//
// A package registers how its kind of asset is read from a file (a loader for a C++ type) and asks for assets
// by id. What it gets is shared: the same asset asked for twice is loaded once, and it stays in memory while
// anybody holds it (and for a while after, see trim() and budgets).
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
// screen needs an asset. get() reads on the calling thread (code that must have the asset before it goes on:
// a server tick, a tool, a test). preload() asks for many at once, preloadSet() for everything a list of
// assets needs, whatever their types (a map's assets behind its loading screen).
//
// Where the file is. By default it is the asset's own file (the active AssetDatabase knows it). A loader may
// say instead that it reads derived data (AssetLoaderOptions::importedExtension: Library/Imported/<id>.skel),
// and loadFile() / getFile() take a file that is no asset at all (a navigation mesh folder's index).
//
// Files that change. While a project is worked on (the editor, tools, tests: hot reload on, the default) assets
// are checked against their files a few times a second, from one place (pollChanges()), and read again when a
// file changed; whoever holds an AssetRef sees the new one at its next get() and a new version(), and
// generation<T>() of the type grows. A built game (GameRuntime::load) turns hot reload off: it never looks at a
// file again once it is loaded, and fileChanged() (for code that keeps its own data of a file) answers "no"
// without touching the disk.
//
// Memory. Loaders say how many bytes an asset takes. A type may have a budget (setBudget<T>()): when its
// assets take more, those that nobody holds and that were not used lately are dropped, least recently used
// first (they load again when asked for). trim() drops everything nobody holds (a map change). Some assets are used
// through something they contain (a body keeps Jolt's shape, not the asset): their loader says so (`held`).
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
    std::filesystem::path file;       // "" while the asset is not known to the database
    std::atomic<AssetState> state{AssetState::Loading};
    std::mutex mutex;                 // value, error, file, stamp
    std::shared_ptr<void> value;      // the loaded asset (replaced when its file is read again)
    std::string error;
    FileStamp stamp = 0;              // the file's time when it was read (0: there was no file)
    std::atomic<uint64_t> version{0};  // changes with every load: a holder that keeps derived data compares it
    std::atomic<uint64_t> lastUsed{0};  // trim() clock
    std::atomic<uint64_t> lastTick{0};  // use clock (budgets)
    std::atomic<bool> reloading{false};
    std::atomic<bool> claimed{false};  // somebody reads it for the first time (its job, or who needed it before the job came to it)
    size_t bytes = 0;
    bool pinned = false;  // put() of an asset without a file: stays until its type is cleared
    bool byFile = false;  // asked for by file, not by id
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
    // Changes when the asset was loaded again (a changed file). Never the same for two loads of the process,
    // also of different assets.
    uint64_t version() const { return slot_ ? slot_->version.load(std::memory_order_acquire) : 0; }

private:
    friend class AssetManager;
    std::shared_ptr<detail::AssetSlot> slot_;
};

// What a loader reads and how much of it may stay in memory.
struct AssetLoaderOptions {
    // The file is derived data of the asset, Library/Imported/<id><importedExtension> (".skel"), not the
    // asset's own file. Such assets need no entry in the database.
    const char* importedExtension = nullptr;
    // Only assets of this kind (Unknown: any) ...
    AssetType kind = AssetType::Unknown;
    // ... checked when an asset is asked for (false: `kind` only says what preloadSet() hands to this loader).
    bool checkKind = true;
    // ... whose file has this extension (null: any): several loaders may share a kind (".blendtree", ".animator").
    const char* extension = nullptr;
    // A file that does not exist is no problem worth a warning (derived data that not every asset has).
    bool optional = false;
    // false: pollChanges() / refresh() leave the type alone; its owner says when a file is to be read again
    // (invalidate<T>()). For assets that are edited in memory (a terrain being sculpted must not be replaced by
    // the file the editor has just saved).
    bool watch = true;
    // Bytes the assets of the type may take before unused ones are dropped (0: no limit); see setBudget().
    size_t budget = 0;
    // What warnings start with ("animation": "animation: cannot read ...").
    const char* label = "assets";
};

// Assets kept in memory together, of whatever types (preloadSet()).
class AssetSet {
public:
    size_t size() const { return slots_.size(); }
    bool empty() const { return slots_.empty(); }
    // How many are not loading any more (ready or failed).
    size_t done() const;
    bool ready() const { return done() == slots_.size(); }
    void clear() { slots_.clear(); }

private:
    friend class AssetManager;
    std::vector<std::shared_ptr<detail::AssetSlot>> slots_;
};

class AssetManager {
public:
    static AssetManager& instance();

    // How assets of type T are read from a file: returns the asset, or null with `error`. Called on job threads
    // (several at once for different files): it must not touch anything but its file. `bytes` (optional) says
    // how much memory an asset takes, for the statistics, budgets and trim(). `held` (optional) says that something
    // still uses what is in the asset although nobody holds the asset itself: dropping it would free nothing, and the
    // next one to ask would load it a second time. Called under a lock, from any thread: it only looks.
    template <class T>
    void registerLoader(std::function<std::shared_ptr<T>(const std::filesystem::path& file, std::string* error)> load,
                        std::function<size_t(const T&)> bytes = nullptr, const AssetLoaderOptions& options = {},
                        std::function<bool(const T&)> held = nullptr) {
        Loader loader;
        loader.load = [load = std::move(load)](const std::filesystem::path& file, std::string* error) -> std::shared_ptr<void> { return load(file, error); };
        if (bytes) loader.bytes = [bytes = std::move(bytes)](const void* value) { return bytes(*static_cast<const T*>(value)); };
        if (held) loader.held = [held = std::move(held)](const void* value) { return held(*static_cast<const T*>(value)); };
        setLoader(std::type_index(typeid(T)), std::move(loader), options);
    }
    // Also forgets the type's assets (the package that knows how to free them is going away).
    template <class T>
    void unregisterLoader() {
        removeLoader(std::type_index(typeid(T)));
    }
    template <class T>
    bool hasLoader() const {
        return hasLoader(std::type_index(typeid(T)));
    }

    // The asset, loading in the background if it is not in memory (the active AssetDatabase says where its
    // file is). Returns at once.
    template <class T>
    AssetRef<T> load(AssetId id) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), id, nullptr, false);
        return ref;
    }
    // The same, read before this returns if it is not in memory.
    template <class T>
    AssetRef<T> loadNow(AssetId id) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), id, nullptr, true);
        return ref;
    }
    // The asset, read before this returns if it is not in memory (a server tick, tools, tests, code that
    // cannot wait). Null when it cannot be loaded.
    template <class T>
    std::shared_ptr<const T> get(AssetId id) {
        return loadNow<T>(id).get();
    }
    // Like loadNow(), and with hot reload on the file is looked at first: one that changed is read again before
    // this returns. For code that runs now and then and must not start from a stale file (a prefab that is
    // spawned, a collision shape that is made, a map instance that starts); everything else gets changes
    // through pollChanges().
    template <class T>
    AssetRef<T> loadFresh(AssetId id) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), id, nullptr, true, true);
        return ref;
    }
    template <class T>
    AssetRef<T> loadFileFresh(const std::filesystem::path& file) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), 0, &file, true, true);
        return ref;
    }
    // The asset if it is in memory (or loading); a null reference otherwise. Never reads anything.
    template <class T>
    AssetRef<T> find(AssetId id) const {
        AssetRef<T> ref;
        ref.slot_ = peek(std::type_index(typeid(T)), id);
        return ref;
    }
    // An asset that is a file outside the database (its path is its name).
    template <class T>
    AssetRef<T> loadFile(const std::filesystem::path& file) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), 0, &file, false);
        return ref;
    }
    template <class T>
    AssetRef<T> loadFileNow(const std::filesystem::path& file) {
        AssetRef<T> ref;
        ref.slot_ = acquire(std::type_index(typeid(T)), 0, &file, true);
        return ref;
    }
    template <class T>
    std::shared_ptr<const T> getFile(const std::filesystem::path& file) {
        return loadFileNow<T>(file).get();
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
    // Starts loading whatever the registered loaders make of the listed assets (every loader that names the
    // asset's kind, AssetLoaderOptions::kind) and keeps it in memory while the returned set lives: the assets
    // of a map behind its loading screen. Ids of unknown assets and of kinds nobody loads are skipped.
    AssetSet preloadSet(const std::vector<AssetId>& ids);

    // The asset is this from now on, whatever its file says (an editor that shows what is being edited, a test
    // that has no file). Without a file (an id the database does not know) it stays until its type is cleared.
    // Holders see it at their next get().
    template <class T>
    void put(AssetId id, std::shared_ptr<T> value) {
        putValue(std::type_index(typeid(T)), id, std::static_pointer_cast<void>(std::move(value)));
    }
    // Whether the asset was put() without a file.
    template <class T>
    bool isPut(AssetId id) const {
        return isPinned(std::type_index(typeid(T)), id);
    }

    // ---- files that change
    // On unless a built game turned it off (see the top of this file).
    void setHotReload(bool enabled);
    bool hotReload() const { return hotReload_.load(std::memory_order_relaxed); }
    // Every frame (the editor, a client, a server's systems): a few times a second it looks at the files of
    // loaded assets and reads the changed ones again, in the background. Without hot reload it only moves the
    // clock budgets go by.
    void pollChanges();
    // The same check now and on this thread, done when it returns (tests, tools, the editor before it starts
    // the game). Nothing when hot reload is off.
    void refresh();
    // Reads the assets that could not be loaded again, in the background: files that were not there may have come (a web
    // game mounted the package of another map). Whoever holds an AssetRef sees them. Also with hot reload off.
    void retryFailed();
    // Read everything again at the next use (the editor after it imported files, a tool that wrote assets).
    void invalidate(AssetId id);
    void invalidateAll();
    // The content behind the id is another one now, or gone (me/assets/RuntimeMeshes.h): what is loaded or being loaded is forgotten,
    // whatever its type, and the next load() reads anew. Holders keep what they have.
    void forget(AssetId id);
    // Forget the assets of one type (settings they were made with changed). `alsoPut`: those of put() too.
    template <class T>
    void invalidateAll(bool alsoPut) {
        invalidateType(std::type_index(typeid(T)), alsoPut);
    }
    template <class T>
    void invalidate(AssetId id) {
        invalidateOne(std::type_index(typeid(T)), id);
    }
    // Grows whenever an asset of the type changed after it was first handed out (read again, put(), forgotten):
    // code that keeps things made from assets of the type looks them up again when it differs.
    template <class T>
    uint64_t generation() const {
        return generationOf(std::type_index(typeid(T)));
    }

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
        uint64_t evicted = 0;  // dropped because a budget was exceeded
    };
    Stats stats() const;
    struct TypeStats {
        size_t assets = 0;
        size_t bytes = 0;
        size_t budget = 0;
        uint64_t evicted = 0;
    };
    template <class T>
    TypeStats typeStats() const {
        return typeStatsOf(std::type_index(typeid(T)));
    }
    // Bytes the assets of type T may take (0: no limit). Assets somebody holds and those used since the last
    // but one pollChanges() are never dropped, so a budget smaller than what a frame uses does no harm.
    template <class T>
    void setBudget(size_t bytes) {
        setBudgetOf(std::type_index(typeid(T)), bytes);
    }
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
        std::function<bool(const void*)> held;
        std::string importedExtension, extension, label;
        AssetType kind = AssetType::Unknown;
        bool checkKind = true;
        bool optional = false;
        bool watch = true;
    };
    AssetManager();
    ~AssetManager();
    void setLoader(std::type_index type, Loader loader, const AssetLoaderOptions& options);
    void removeLoader(std::type_index type);
    bool hasLoader(std::type_index type) const;
    std::shared_ptr<detail::AssetSlot> acquire(std::type_index type, AssetId id, const std::filesystem::path* file, bool wait, bool fresh = false);
    std::shared_ptr<detail::AssetSlot> peek(std::type_index type, AssetId id) const;
    void read(const std::shared_ptr<detail::AssetSlot>& slot, const Loader& loader, bool reload);
    void loaded(std::type_index type);
    void checkFiles(bool now, bool onlyFailed = false);
    void putValue(std::type_index type, AssetId id, std::shared_ptr<void> value);
    bool isPinned(std::type_index type, AssetId id) const;
    void invalidateType(std::type_index type, bool alsoPut);
    void invalidateOne(std::type_index type, AssetId id);
    uint64_t generationOf(std::type_index type) const;
    TypeStats typeStatsOf(std::type_index type) const;
    void setBudgetOf(std::type_index type, size_t bytes);

    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> hotReload_{true};
};

// The loaders of one package. The package registers them when it starts (its Package object) and takes them
// away when it ends; code that uses the package's assets without the package object (tests, tools) gets them
// at first use, which is why the package's accessors call ensure() (one atomic read once they are there).
//
//   AssetLoaderSet& loaders() {
//       static AssetLoaderSet set([](AssetManager& m) { m.registerLoader<Foo>(readFoo); },
//                                 [](AssetManager& m) { m.unregisterLoader<Foo>(); });
//       return set;
//   }
class AssetLoaderSet {
public:
    using Function = void (*)(AssetManager&);
    AssetLoaderSet(Function add, Function remove) : add_(add), remove_(remove) {}
    void ensure() {
        if (registered_.load(std::memory_order_acquire)) return;
        std::lock_guard lock(mutex_);
        if (registered_.load(std::memory_order_relaxed)) return;
        add_(AssetManager::instance());
        registered_.store(true, std::memory_order_release);
    }
    void remove() {
        std::lock_guard lock(mutex_);
        if (!registered_.load(std::memory_order_relaxed)) return;
        remove_(AssetManager::instance());
        registered_.store(false, std::memory_order_release);
    }

private:
    Function add_, remove_;
    std::mutex mutex_;
    std::atomic<bool> registered_{false};
};

}  // namespace me
