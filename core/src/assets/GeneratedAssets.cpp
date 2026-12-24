#include "me/assets/GeneratedAssets.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "me/core/Log.h"

namespace me {

namespace fs = std::filesystem;

namespace {

constexpr const char* kPartFolder = "part";  // files being written: <folder>/part/<process and number>/<name>

std::string processTag() {
    static const std::string tag = [] {
        std::random_device random;
        return AssetDatabase::idToString((uint64_t{random()} << 32) | random());
    }();
    return tag;
}

class PartFiles final : public GeneratedFiles {
public:
    PartFiles(fs::path folder, AssetId id) : folder_(std::move(folder)), name_(AssetDatabase::idToString(id)) {}
    fs::path file(const char* extension) const override { return folder_ / (name_ + extension); }

private:
    fs::path folder_;
    std::string name_;
};

// The asset a file of the folder belongs to (0: not a file of ours).
AssetId idOf(const fs::path& file) {
    const std::string name = file.filename().string();
    return name.size() > 16 && name[16] == '.' ? AssetDatabase::idFromString(std::string_view(name).substr(0, 16)) : 0;
}

}  // namespace

struct GeneratedAssets::Impl {
    struct Entry {
        AssetInfo info;
        Maker maker;
        std::mutex making;
        std::string failed;  // (guarded by making) why it could not be made
    };
    mutable std::shared_mutex mutex;
    std::unordered_map<AssetId, std::shared_ptr<Entry>> entries;
    // AssetInfo is handed out by pointer: what was removed is kept (an info is small)
    std::unordered_map<AssetId, std::shared_ptr<Entry>> removed;
    std::atomic<size_t> known{0};  // no lock for the many lookups of projects without generated assets
    fs::path folder;
    std::atomic<uint64_t> maxBytes{0};
    std::atomic<uint64_t> bytes{0};  // in the folder, as far as this process knows
    std::atomic<uint64_t> parts{0};
    std::mutex trimming;

    std::shared_ptr<Entry> find(AssetId id) const {
        std::shared_lock lock(mutex);
        const auto it = entries.find(id);
        return it == entries.end() ? nullptr : it->second;
    }
};

GeneratedAssets::GeneratedAssets() : impl_(std::make_unique<Impl>()) {}
GeneratedAssets::~GeneratedAssets() = default;

GeneratedAssets& GeneratedAssets::instance() {
    static GeneratedAssets* assets = new GeneratedAssets();  // jobs may still use it while the process ends
    return *assets;
}

fs::path GeneratedAssets::folder() const {
    {
        std::shared_lock lock(impl_->mutex);
        if (!impl_->folder.empty()) return impl_->folder;
    }
    std::error_code ec;
    fs::path temp = fs::temp_directory_path(ec);
    if (ec) temp = ".";
    std::unique_lock lock(impl_->mutex);
    if (impl_->folder.empty()) impl_->folder = temp / ("multi-engine-" + processTag());
    return impl_->folder;
}

void GeneratedAssets::setLimit(uint64_t maxBytes) {
    if (impl_->maxBytes.exchange(maxBytes) != maxBytes) trim();
}

void GeneratedAssets::setFolder(const fs::path& folder) {
    {
        std::unique_lock lock(impl_->mutex);
        if (!folder.empty() && folder != impl_->folder) {
            impl_->folder = folder;
            for (auto& [id, entry] : impl_->entries) {
                // (a new object: somebody may be reading the old one's path)
                auto moved = std::make_shared<Impl::Entry>();
                moved->info = entry->info;
                moved->info.path = folder / entry->info.path.filename();
                moved->maker = entry->maker;
                impl_->removed.emplace(id, entry);
                entry = std::move(moved);
            }
        }
    }
    trim();
}

void GeneratedAssets::add(AssetId id, AssetType type, const char* extension, Maker maker) {
    if (id == 0 || contains(id)) return;
    const fs::path dir = folder();
    std::unique_lock lock(impl_->mutex);
    if (impl_->entries.count(id)) return;
    std::shared_ptr<Impl::Entry> entry;
    if (const auto old = impl_->removed.find(id); old != impl_->removed.end() && old->second->info.path.parent_path() == dir) {
        entry = old->second;
        impl_->removed.erase(old);
        std::lock_guard making(entry->making);
        entry->maker = std::move(maker);
        entry->failed.clear();
    } else {
        entry = std::make_shared<Impl::Entry>();
        entry->info.id = id;
        entry->info.type = type;
        entry->info.path = dir / (AssetDatabase::idToString(id) + extension);
        entry->info.relative = "generated/" + entry->info.path.filename().string();
        entry->maker = std::move(maker);
    }
    impl_->entries.emplace(id, std::move(entry));
    impl_->known.store(impl_->entries.size(), std::memory_order_release);
}

void GeneratedAssets::remove(AssetId id) {
    std::unique_lock lock(impl_->mutex);
    const auto it = impl_->entries.find(id);
    if (it == impl_->entries.end()) return;
    impl_->removed[id] = it->second;
    impl_->entries.erase(it);
    impl_->known.store(impl_->entries.size(), std::memory_order_release);
}

bool GeneratedAssets::contains(AssetId id) const { return find(id) != nullptr; }

size_t GeneratedAssets::count() const { return impl_->known.load(std::memory_order_acquire); }

const AssetInfo* GeneratedAssets::find(AssetId id) const {
    if (count() == 0) return nullptr;
    const auto entry = impl_->find(id);
    return entry ? &entry->info : nullptr;
}

fs::path GeneratedAssets::file(AssetId id, const char* extension) const {
    if (count() == 0) return {};
    const auto entry = impl_->find(id);
    return entry ? entry->info.path.parent_path() / (AssetDatabase::idToString(id) + extension) : fs::path();
}

bool GeneratedAssets::prepare(const fs::path& file, std::string* error) {
    if (count() == 0) return true;
    const AssetId id = idOf(file);
    const auto entry = id ? impl_->find(id) : nullptr;
    if (!entry || file.parent_path() != entry->info.path.parent_path()) return true;
    std::error_code ec;
    if (fs::is_regular_file(file, ec)) return true;
    std::lock_guard making(entry->making);
    if (fs::is_regular_file(file, ec)) return true;  // made while this thread waited
    if (!entry->failed.empty()) {
        if (error) *error = entry->failed;
        return false;
    }
    const fs::path dir = file.parent_path();
    const fs::path part = dir / kPartFolder / (processTag() + "-" + std::to_string(impl_->parts.fetch_add(1)));
    fs::create_directories(part, ec);
    std::string problem;
    bool made = !ec && entry->maker(PartFiles(part, id), &problem);
    if (ec) problem = "cannot write to " + dir.generic_string() + ": " + ec.message();
    uint64_t written = 0;
    if (made) {
        for (const auto& f : fs::directory_iterator(part, ec)) {
            std::error_code moved;
            const uint64_t size = f.file_size(moved);
            const fs::path to = dir / f.path().filename();
            fs::rename(f.path(), to, moved);
            // (another process may have put the same file there and be reading it: as good as this one)
            if (moved && !fs::is_regular_file(to, ec)) {
                made = false;
                problem = "cannot write " + to.generic_string() + ": " + moved.message();
            }
            if (!moved) written += size;
        }
    }
    fs::remove_all(part, ec);
    if (made && !fs::is_regular_file(file, ec)) {
        made = false;
        problem = "nothing makes " + file.filename().string();
        if (error) *error = problem;
        return false;  // the asset itself is fine: this is a file it does not have
    }
    if (!made) {
        entry->failed = problem.empty() ? "could not be generated" : problem;
        if (error) *error = entry->failed;
        return false;
    }
    if (const uint64_t total = impl_->bytes.fetch_add(written) + written; impl_->maxBytes.load() > 0 && total > impl_->maxBytes.load()) trim();
    return true;
}

void GeneratedAssets::trim() {
    fs::path dir;
    uint64_t limit = 0;
    std::unordered_set<AssetId> used;
    {
        std::shared_lock lock(impl_->mutex);
        dir = impl_->folder;
        limit = impl_->maxBytes.load();
        for (const auto& [id, entry] : impl_->entries) used.insert(id);
    }
    std::unique_lock trimming(impl_->trimming, std::try_to_lock);
    if (dir.empty() || !trimming) return;
    struct File {
        fs::path path;
        fs::file_time_type written;
        uint64_t size;
        bool used;
    };
    std::vector<File> files;
    uint64_t total = 0;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code error;
        if (!it->is_regular_file(error)) continue;
        const AssetId id = idOf(it->path());
        if (id == 0) continue;
        File f{it->path(), it->last_write_time(error), it->file_size(error), used.count(id) != 0};
        if (error) continue;
        total += f.size;
        files.push_back(std::move(f));
    }
    if (limit > 0 && total > limit) {
        // to nine tenths, so that not every new file has to look through the folder
        const uint64_t target = limit / 10 * 9;
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.written < b.written; });
        for (const File& f : files) {
            if (total <= target) break;
            if (f.used) continue;
            std::error_code error;
            if (fs::remove(f.path, error)) total -= f.size;
        }
    }
    impl_->bytes.store(total);
}

}  // namespace me
