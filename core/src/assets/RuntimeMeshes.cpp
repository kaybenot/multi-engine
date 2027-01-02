#include "me/assets/RuntimeMeshes.h"

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "me/assets/AssetDatabase.h"
#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"

namespace me {

namespace fs = std::filesystem;

namespace {

constexpr const char* kFolder = "/multi-engine-memory";  // (no such folder on disk)

bool same(const RuntimeMeshBytes& a, const RuntimeMeshBytes& b) { return a == b || (a && b && *a == *b); }

}  // namespace

struct RuntimeMeshes::Impl {
    // One of the two files.
    struct Part {
        RuntimeMeshBytes bytes;
        uint64_t revision = 0;
    };
    struct Owner {
        uint64_t id = 0;
        bool drawn = false, collides = false;
    };
    struct Entry {
        std::string name;
        std::vector<Owner> owners;
        Part drawn, collision;
        uint64_t revision = 0;
    };
    mutable std::shared_mutex mutex;
    std::unordered_map<uint64_t, Entry> entries;
    std::atomic<size_t> known{0};  // no lock for the many lookups of games without such meshes
    std::atomic<uint64_t> generation{0};

    // (exclusive lock held) True: the content is another one now.
    bool put(Entry& e, Part& part, RuntimeMeshBytes bytes) {
        if (same(part.bytes, bytes)) return false;
        part.bytes = std::move(bytes);
        e.revision = nextRevision();
        part.revision = part.bytes ? e.revision : 0;
        return true;
    }
    uint64_t revisions = 0;
    uint64_t nextRevision() { return ++revisions; }

    // (exclusive lock held) One owner less. True: something is gone.
    bool drop(Entry& e, uint64_t owner, bool& had) {
        had = std::erase_if(e.owners, [&](const Owner& o) { return o.id == owner; }) > 0;
        return had && settle(e);
    }
    // Parts no owner has any more go.
    bool settle(Entry& e) {
        bool drawn = false, collides = false;
        for (const Owner& o : e.owners) drawn |= o.drawn, collides |= o.collides;
        bool changed = false;
        if (!drawn) changed |= put(e, e.drawn, nullptr);
        if (!collides) changed |= put(e, e.collision, nullptr);
        return changed;
    }

    const Entry* find(uint64_t id) const {
        const auto it = entries.find(id);
        return it == entries.end() ? nullptr : &it->second;
    }
    // (no lock held) After the content changed and before anybody is told: what was loaded of it is forgotten.
    void changed(const std::vector<uint64_t>& ids) {
        if (ids.empty()) return;
        for (uint64_t id : ids) AssetManager::instance().forget(id);
        generation.fetch_add(1, std::memory_order_acq_rel);
    }
};

RuntimeMeshes::RuntimeMeshes() : impl_(std::make_unique<Impl>()) {}
RuntimeMeshes::~RuntimeMeshes() = default;

RuntimeMeshes& RuntimeMeshes::instance() {
    static RuntimeMeshes* meshes = new RuntimeMeshes();  // jobs may still read one while the process ends
    return *meshes;
}

uint64_t RuntimeMeshes::idOf(std::string_view name) {
    // FNV spreads the last letters of a name little: without the mixing (of splitmix64), pieces of a world whose names
    // differ in their last digits only often got the same 40 bits.
    uint64_t h = fnv1a64(name);
    h = (h ^ (h >> 30)) * 0xBF58'476D'1CE4'E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D0'49BB'1331'11EBull;
    return kRuntimeMeshIds | ((h ^ (h >> 31)) & 0xFF'FFFF'FFFFull);
}

uint64_t RuntimeMeshes::newOwner() {
    static std::atomic<uint64_t> last{0};
    return last.fetch_add(1) + 1;
}

uint64_t RuntimeMeshes::set(uint64_t owner, std::string_view name, RuntimeMeshBytes drawn, RuntimeMeshBytes collision, std::string* error) {
    const auto fail = [&](std::string why) {
        if (error) *error = std::move(why);
        return uint64_t{0};
    };
    if (name.empty()) return fail("a runtime mesh needs a name");
    if (!drawn && !collision) return fail("nothing in the runtime mesh \"" + std::string(name) + "\"");
    const uint64_t id = idOf(name);
    bool changed = false;
    {
        std::unique_lock lock(impl_->mutex);
        Impl::Entry& e = impl_->entries[id];
        if (e.owners.empty()) e.name = name;
        else if (e.name != name) return fail("the runtime meshes \"" + std::string(name) + "\" and \"" + e.name + "\" have the same id: rename one");
        Impl::Owner* mine = nullptr;
        for (Impl::Owner& o : e.owners)
            if (o.id == owner) mine = &o;
        if (!mine) mine = &e.owners.emplace_back(Impl::Owner{owner});
        mine->drawn = drawn != nullptr;
        mine->collides = collision != nullptr;
        if (drawn) changed |= impl_->put(e, e.drawn, std::move(drawn));
        if (collision) changed |= impl_->put(e, e.collision, std::move(collision));
        changed |= impl_->settle(e);
        impl_->known.store(impl_->entries.size(), std::memory_order_release);
    }
    if (changed) impl_->changed({id});
    return id;
}

bool RuntimeMeshes::remove(uint64_t owner, uint64_t id) {
    bool had = false, changed = false;
    {
        std::unique_lock lock(impl_->mutex);
        const auto it = impl_->entries.find(id);
        if (it == impl_->entries.end()) return false;
        changed = impl_->drop(it->second, owner, had);
        if (it->second.owners.empty()) impl_->entries.erase(it);
        impl_->known.store(impl_->entries.size(), std::memory_order_release);
    }
    if (changed) impl_->changed({id});
    return had;
}

void RuntimeMeshes::removeAll(uint64_t owner) {
    std::vector<uint64_t> gone;
    {
        std::unique_lock lock(impl_->mutex);
        std::erase_if(impl_->entries, [&](auto& entry) {
            bool had = false;
            if (impl_->drop(entry.second, owner, had)) gone.push_back(entry.first);
            return entry.second.owners.empty();
        });
        impl_->known.store(impl_->entries.size(), std::memory_order_release);
    }
    impl_->changed(gone);
}

bool RuntimeMeshes::contains(uint64_t id) const { return revision(id) != 0; }

uint64_t RuntimeMeshes::revision(uint64_t id) const {
    if (!isRuntimeMesh(id) || impl_->known.load(std::memory_order_acquire) == 0) return 0;
    std::shared_lock lock(impl_->mutex);
    const Impl::Entry* e = impl_->find(id);
    return e ? e->revision : 0;
}

uint64_t RuntimeMeshes::drawnRevision(uint64_t id) const {
    if (!isRuntimeMesh(id) || impl_->known.load(std::memory_order_acquire) == 0) return 0;
    std::shared_lock lock(impl_->mutex);
    const Impl::Entry* e = impl_->find(id);
    return e ? e->drawn.revision : 0;
}

uint64_t RuntimeMeshes::collisionRevision(uint64_t id) const {
    if (!isRuntimeMesh(id) || impl_->known.load(std::memory_order_acquire) == 0) return 0;
    std::shared_lock lock(impl_->mutex);
    const Impl::Entry* e = impl_->find(id);
    return e ? e->collision.revision : 0;
}

uint64_t RuntimeMeshes::generation() const { return impl_->generation.load(std::memory_order_acquire); }

void RuntimeMeshes::touch() { impl_->generation.fetch_add(1, std::memory_order_acq_rel); }

std::string RuntimeMeshes::name(uint64_t id) const {
    std::shared_lock lock(impl_->mutex);
    const Impl::Entry* e = impl_->find(id);
    return e ? e->name : std::string();
}

RuntimeMeshes::Stats RuntimeMeshes::stats() const {
    std::shared_lock lock(impl_->mutex);
    Stats s;
    s.meshes = impl_->entries.size();
    for (const auto& [id, e] : impl_->entries) s.bytes += (e.drawn.bytes ? e.drawn.bytes->size() : 0) + (e.collision.bytes ? e.collision.bytes->size() : 0);
    return s;
}

fs::path RuntimeMeshes::file(uint64_t id, const char* extension) { return fs::path(kFolder) / (AssetDatabase::idToString(id) + extension); }

bool RuntimeMeshes::isFile(const fs::path& file) {
    static const fs::path folder(kFolder);
    return file.parent_path() == folder;
}

RuntimeMeshBytes RuntimeMeshes::find(const fs::path& file, uint64_t* revision) const {
    if (impl_->known.load(std::memory_order_acquire) == 0 || !isFile(file)) return nullptr;
    const uint64_t id = AssetDatabase::idFromString(file.stem().string());
    const std::string extension = file.extension().string();
    std::shared_lock lock(impl_->mutex);
    const Impl::Entry* e = impl_->find(id);
    if (!e) return nullptr;
    const Impl::Part* part = extension == ".mesh" ? &e->drawn : extension == ".col" ? &e->collision : nullptr;
    if (!part || !part->bytes) return nullptr;
    if (revision) *revision = part->revision;
    return part->bytes;
}

}  // namespace me
