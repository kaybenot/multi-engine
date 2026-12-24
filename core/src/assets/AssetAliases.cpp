#include "me/assets/AssetAliases.h"

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace me {

namespace {

struct Aliases {
    std::shared_mutex mutex;
    std::unordered_map<uint64_t, uint64_t> originals;
    std::atomic<size_t> count{0};
};

Aliases& aliases() {
    static Aliases* a = new Aliases();  // lives until exit (worlds may outlive statics)
    return *a;
}

}  // namespace

void setAssetAlias(uint64_t alias, uint64_t original) {
    if (!alias || alias == original) return;
    Aliases& a = aliases();
    std::unique_lock lock(a.mutex);
    a.originals[alias] = original;
    a.count.store(a.originals.size(), std::memory_order_release);
}

void removeAssetAlias(uint64_t alias) {
    Aliases& a = aliases();
    std::unique_lock lock(a.mutex);
    a.originals.erase(alias);
    a.count.store(a.originals.size(), std::memory_order_release);
}

uint64_t originalAsset(uint64_t id) {
    Aliases& a = aliases();
    if (a.count.load(std::memory_order_acquire) == 0) return id;
    std::shared_lock lock(a.mutex);
    const auto it = a.originals.find(id);
    return it == a.originals.end() ? id : it->second;
}

}  // namespace me
