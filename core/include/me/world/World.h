#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "me/core/Types.h"
#include "me/world/ComponentRegistry.h"
#include "me/world/EventBus.h"

namespace me {

// Minimal entity/component store. Components are plain bytes described by the
// ComponentRegistry, so the same memory can be used from C++ and C# (as `ref T`)
// and diffed generically by the replication system.
//
// Pointers returned by get()/add() stay valid until the next add()/remove()/destroy()
// of the same component type (storage is a dense array).
class World {
public:
    explicit World(const ComponentRegistry& registry);

    const ComponentRegistry& registry() const { return registry_; }

    EntityId create();                  // server-side and client-local entities
    bool createWithId(EntityId id);     // client: entities replicated from the server
    void destroy(EntityId e);
    bool alive(EntityId e) const { return entities_.count(e) != 0; }
    size_t entityCount() const { return entities_.size(); }

    void* add(ComponentId c, EntityId e);  // zero-initialized; returns existing if present
    void remove(ComponentId c, EntityId e);
    void* get(ComponentId c, EntityId e);
    const void* get(ComponentId c, EntityId e) const;
    bool has(ComponentId c, EntityId e) const { return get(c, e) != nullptr; }

    template <class T>
    T* add(EntityId e) { return static_cast<T*>(add(registry_.id<T>(), e)); }
    template <class T>
    T* get(EntityId e) { return static_cast<T*>(get(registry_.id<T>(), e)); }
    template <class T>
    const T* get(EntityId e) const { return static_cast<const T*>(get(registry_.id<T>(), e)); }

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

private:
    struct Pool {
        uint32_t stride = 0;
        std::vector<uint8_t> data;
        std::vector<EntityId> dense;
        std::unordered_map<EntityId, uint32_t> index;
    };
    struct EntityRecord {
        ClientId owner = kNoClient;
        std::vector<ComponentId> components;
        bool changeQueued = false;  // already in changed_
    };
    void noteChange(EntityId e, EntityRecord* record);

    const ComponentRegistry& registry_;
    std::vector<Pool> pools_;
    std::unordered_map<EntityId, EntityRecord> entities_;
    EntityId nextId_ = 1;
    bool trackChanges_ = false;
    std::vector<EntityId> changed_;
    EventBus events_;
    static const std::vector<EntityId> kEmpty;
};

}  // namespace me
