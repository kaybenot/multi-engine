#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/EventBus.h"

// World::view(), ComponentHandle and the handle overloads of get()/add() exist (tests/ecs_bench.cpp).
#define ME_WORLD_HAS_VIEWS 1

namespace me {

class SplineCache;

namespace detail {

// EntityId -> a value, for the lookups of the entity/component store: an array access instead of a hash.
// Ids are spread over two ranges (server ids from 1, local ids from kFirstLocalEntity) and are never reused,
// so the array is paged: 1024 ids a page, pages only where there are entities, a page freed when its last
// entity goes. find() is two array reads; nothing is hashed and nothing allocates on the way.
template <class T, auto None>
class SparsePages {
public:
    static constexpr uint32_t kBits = 10, kSize = 1u << kBits, kMask = kSize - 1;

    T find(EntityId e) const {
        const bool local = e >= kFirstLocalEntity;
        const std::vector<std::unique_ptr<Page>>& pages = local ? high_ : low_;
        const uint32_t i = local ? e - kFirstLocalEntity : e;
        const uint32_t p = i >> kBits;
        if (p >= pages.size()) return None;
        const Page* page = pages[p].get();
        return page ? page->values[i & kMask] : T(None);
    }
    // `value` must not be None.
    void set(EntityId e, T value) {
        const bool local = e >= kFirstLocalEntity;
        std::vector<std::unique_ptr<Page>>& pages = local ? high_ : low_;
        const uint32_t i = local ? e - kFirstLocalEntity : e;
        const uint32_t p = i >> kBits;
        if (p >= pages.size()) pages.resize(size_t{p} + 1);
        if (!pages[p]) {
            pages[p] = std::make_unique<Page>();
            for (T& v : pages[p]->values) v = None;
            ++pageCount_;
        }
        Page& page = *pages[p];
        T& slot = page.values[i & kMask];
        if (slot == None) ++page.used;
        slot = value;
    }
    void erase(EntityId e) {
        const bool local = e >= kFirstLocalEntity;
        std::vector<std::unique_ptr<Page>>& pages = local ? high_ : low_;
        const uint32_t i = local ? e - kFirstLocalEntity : e;
        const uint32_t p = i >> kBits;
        if (p >= pages.size() || !pages[p]) return;
        Page& page = *pages[p];
        T& slot = page.values[i & kMask];
        if (slot == None) return;
        slot = None;
        if (--page.used == 0) {  // ids are not reused: a page nobody is in will not be needed again
            pages[p].reset();
            --pageCount_;
            while (!pages.empty() && !pages.back()) pages.pop_back();
        }
    }
    size_t bytes() const { return pageCount_ * sizeof(Page) + (low_.capacity() + high_.capacity()) * sizeof(std::unique_ptr<Page>); }

private:
    struct Page {
        uint32_t used = 0;
        T values[kSize];
    };
    std::vector<std::unique_ptr<Page>> low_, high_;  // ids below / from kFirstLocalEntity
    size_t pageCount_ = 0;
};

}  // namespace detail

template <class... T>
class WorldView;

// Minimal entity/component store. Components are plain bytes described by the
// ComponentRegistry, so the same memory can be used from C++ and C# (as `ref T`)
// and diffed generically by the replication system.
//
// Pointers returned by get()/add() stay valid until the next add()/remove()/destroy()
// of the same component type (storage is a dense array).
//
// Storage: a dense array per component type (data and the entities it belongs to) and a paged sparse
// array from entity id to the place in it (detail::SparsePages), so get() is array reads only. C++ code that
// works on several components of the same entities uses view():
//
//   const ComponentHandle<Transform> transform(registry);   // resolved once, not every frame
//   const ComponentHandle<Velocity> velocity(registry);
//   world.view(transform, velocity).each([&](EntityId e, Transform& t, Velocity& v) { t.position += v.value * dt; });
//
// Design and measurements: docs/design/ecs.md.
class World {
public:
    explicit World(const ComponentRegistry& registry);
    World(const World&) = delete;
    World& operator=(const World&) = delete;

    const ComponentRegistry& registry() const { return registry_; }

    EntityId create();                  // server-side and client-local entities
    bool createWithId(EntityId id);     // client: entities replicated from the server
    void destroy(EntityId e);
    bool alive(EntityId e) const { return records_.find(e) != nullptr; }
    size_t entityCount() const { return entities_.size(); }

    void* add(ComponentId c, EntityId e);  // zero-initialized; returns existing if present
    void remove(ComponentId c, EntityId e);
    void* get(ComponentId c, EntityId e) { return const_cast<void*>(static_cast<const World*>(this)->get(c, e)); }
    const void* get(ComponentId c, EntityId e) const {
        if (c >= pools_.size()) return nullptr;
        const Pool& pool = pools_[c];
        const uint32_t slot = pool.index.find(e);
        return slot == kNoSlot ? nullptr : pool.data.data() + size_t{slot} * pool.stride;
    }
    bool has(ComponentId c, EntityId e) const { return get(c, e) != nullptr; }

    // By C++ type: the component's id is looked up in the registry every call (cheap, but not free). Code that
    // runs every frame resolves a ComponentHandle<T> once and uses the overloads below.
    template <class T>
    T* add(EntityId e) { return static_cast<T*>(add(registry_.id<T>(), e)); }
    template <class T>
    T* get(EntityId e) { return static_cast<T*>(get(registry_.id<T>(), e)); }
    template <class T>
    const T* get(EntityId e) const { return static_cast<const T*>(get(registry_.id<T>(), e)); }

    // By handle (ComponentRegistry.h): no lookup of the type.
    template <class T>
    T* add(ComponentHandle<T> c, EntityId e) { return static_cast<T*>(add(c.id, e)); }
    template <class T>
    T* get(ComponentHandle<T> c, EntityId e) { return static_cast<T*>(const_cast<void*>(static_cast<const World*>(this)->get(c.id, e))); }
    template <class T>
    const T* get(ComponentHandle<T> c, EntityId e) const { return static_cast<const T*>(get(c.id, e)); }
    template <class T>
    bool has(ComponentHandle<T> c, EntityId e) const { return get(c.id, e) != nullptr; }
    template <class T>
    void remove(ComponentHandle<T> c, EntityId e) { remove(c.id, e); }

    // The entities that have all of the components, with their data: view(a, b).each([](EntityId, A&, B&) {...}).
    // It walks the smallest of the pools and looks the others up (array reads). Do not add / remove these
    // components or destroy entities while iterating.
    template <class... T>
    WorldView<T...> view(ComponentHandle<T>... components);
    template <class... T>
    WorldView<const T...> view(ComponentHandle<T>... components) const;

    void setOwner(EntityId e, ClientId owner);
    ClientId owner(EntityId e) const;

    // Component types attached to an entity (unordered).
    const std::vector<ComponentId>* componentsOf(EntityId e) const;
    // Dense list of entities that have component c (do not modify the world while iterating).
    const std::vector<EntityId>& entitiesWith(ComponentId c) const;

    template <class F>
    void forEachEntity(F&& f) const {
        for (const auto& [id, rec] : entities_) f(id);
    }
    // Every entity with component c and its data, in storage order: f(EntityId, const void*).
    // Faster than entitiesWith() + get() (no lookups). Do not add / remove c while iterating.
    template <class F>
    void forEachWith(ComponentId c, F&& f) const {
        if (c >= pools_.size()) return;
        const Pool& pool = pools_[c];
        for (size_t i = 0; i < pool.dense.size(); ++i) f(pool.dense[i], static_cast<const void*>(pool.data.data() + i * pool.stride));
    }
    // The same with write access: f(EntityId, void*) (systems that write a component of every
    // entity that has it in one pass). Do not add / remove c while iterating.
    template <class F>
    void forEachWith(ComponentId c, F&& f) {
        if (c >= pools_.size()) return;
        Pool& pool = pools_[c];
        for (size_t i = 0; i < pool.dense.size(); ++i) f(pool.dense[i], static_cast<void*>(pool.data.data() + i * pool.stride));
    }
    // The data of the dense pool of c: element i (the component of entitiesWith(c)[i]) is at
    // denseData(c) + i * registry().get(c).stride. Valid like get(): until the next add / remove of c.
    // For systems that remember where an entity's component is (check entitiesWith(c)[i] == e,
    // which is O(1), and look it up again only when it moved) instead of a lookup every tick.
    void* denseData(ComponentId c) { return c < pools_.size() ? pools_[c].data.data() : nullptr; }
    const void* denseData(ComponentId c) const { return c < pools_.size() ? pools_[c].data.data() : nullptr; }
    // Where an entity's component is in the dense pool of c (an index into entitiesWith(c)), or -1.
    int64_t denseIndex(ComponentId c, EntityId e) const;

    // Structural changes, for hosts that keep indexes over the world (the server's interest
    // management): entities created or destroyed, components added or removed, owner changed.
    // Off by default; when on, takeStructuralChanges() returns the entities touched since the
    // last call (destroyed ones included; an entity may appear more than once).
    void trackStructuralChanges(bool on);
    std::vector<EntityId> takeStructuralChanges();

    // Roughly how much memory the entities and components take (bytes; tools, statistics).
    size_t approximateBytes() const;

    // Client worlds hand out local ids from a separate range (see kFirstLocalEntity).
    void useLocalIdRange() { nextId_ = kFirstLocalEntity; }

    // Local events of this world (gameplay, UI, modules). The host (ServerHost / ClientHost)
    // dispatches them during the frame and calls endFrame() once per tick / frame.
    EventBus& events() { return events_; }
    const EventBus& events() const { return events_; }

    // The curves of its Spline components, measured (me/world/Spline.h). Any thread.
    SplineCache& splines() const { return *splines_; }

private:
    template <class... T>
    friend class WorldView;
    static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
    struct Pool {
        uint32_t stride = 0;
        std::vector<uint8_t> data;
        std::vector<EntityId> dense;
        detail::SparsePages<uint32_t, kNoSlot> index;  // entity -> its place in dense / data
    };
    struct EntityRecord {
        ClientId owner = kNoClient;
        std::vector<ComponentId> components;
        bool changeQueued = false;  // already in changed_
    };
    void noteChange(EntityId e, EntityRecord* record);
    EntityRecord* insert(EntityId id);

    // f(EntityId, T&...) for the entities that have every component of `ids`.
    template <class F, class... T>
    void eachJoined(const std::array<ComponentId, sizeof...(T)>& ids, F& f) {
        constexpr size_t n = sizeof...(T);
        Pool* pools[n];
        size_t lead = 0;
        for (size_t k = 0; k < n; ++k) {
            if (ids[k] >= pools_.size()) return;
            pools[k] = &pools_[ids[k]];
            if (pools[k]->dense.size() < pools[lead]->dense.size()) lead = k;
        }
        const Pool& driver = *pools[lead];
        for (size_t i = 0; i < driver.dense.size(); ++i) {
            const EntityId e = driver.dense[i];
            uint8_t* data[n];
            bool all = true;
            for (size_t k = 0; k < n; ++k) {
                if (k == lead) {
                    data[k] = pools[k]->data.data() + i * pools[k]->stride;
                    continue;
                }
                const uint32_t slot = pools[k]->index.find(e);
                if (slot == kNoSlot) {
                    all = false;
                    break;
                }
                data[k] = pools[k]->data.data() + size_t{slot} * pools[k]->stride;
            }
            if (!all) continue;
            [&]<size_t... I>(std::index_sequence<I...>) {
                f(e, *reinterpret_cast<std::tuple_element_t<I, std::tuple<T...>>*>(data[I])...);
            }(std::index_sequence_for<T...>{});
        }
    }

    const ComponentRegistry& registry_;
    std::vector<Pool> pools_;
    // The records live in the map (its order is the order of forEachEntity); records_ finds them without hashing.
    std::unordered_map<EntityId, EntityRecord> entities_;
    detail::SparsePages<EntityRecord*, nullptr> records_;
    EntityId nextId_ = 1;
    bool trackChanges_ = false;
    std::vector<EntityId> changed_;
    EventBus events_;
    std::shared_ptr<SplineCache> splines_;  // (shared: destroyed without its type here)
    static const std::vector<EntityId> kEmpty;
};

// What World::view() returns: the entities that have every one of the components.
template <class... T>
class WorldView {
public:
    // f(EntityId, T&...) for each of them.
    template <class F>
    void each(F&& f) const {
        world_->template eachJoined<F, T...>(ids_, f);
    }
    // At most this many entities match (the size of the smallest pool).
    size_t sizeHint() const {
        size_t least = SIZE_MAX;
        for (ComponentId c : ids_) least = std::min(least, world_->entitiesWith(c).size());
        return least == SIZE_MAX ? 0 : least;
    }

private:
    friend class World;
    WorldView(World* world, std::array<ComponentId, sizeof...(T)> ids) : world_(world), ids_(ids) {}
    World* world_;
    std::array<ComponentId, sizeof...(T)> ids_;
};

template <class... T>
WorldView<T...> World::view(ComponentHandle<T>... components) {
    return WorldView<T...>(this, {components.id...});
}

template <class... T>
WorldView<const T...> World::view(ComponentHandle<T>... components) const {
    return WorldView<const T...>(const_cast<World*>(this), {components.id...});  // (const T&: nothing is written)
}

}  // namespace me
