#include "me/world/World.h"

#include <algorithm>
#include <cstring>

#include "me/core/Log.h"
#include "me/world/Spline.h"

namespace me {

const std::vector<EntityId> World::kEmpty;

World::World(const ComponentRegistry& registry) : registry_(registry), splines_(std::make_shared<SplineCache>()) {
    if (!registry.finalized()) logError("World created with a registry that is not finalized");
    pools_.resize(registry.count());
    for (size_t i = 0; i < registry.count(); ++i) pools_[i].stride = registry.get(static_cast<ComponentId>(i)).stride;
}

World::EntityRecord* World::insert(EntityId id) {
    EntityRecord* record = &entities_.emplace(id, EntityRecord{}).first->second;  // (a map's elements do not move)
    records_.set(id, record);
    return record;
}

EntityId World::create() {
    while (nextId_ == kInvalidEntity || records_.find(nextId_)) ++nextId_;
    EntityId id = nextId_++;
    noteChange(id, insert(id));
    return id;
}

bool World::createWithId(EntityId id) {
    if (id == kInvalidEntity || records_.find(id)) return false;
    noteChange(id, insert(id));
    return true;
}

void World::destroy(EntityId e) {
    EntityRecord* record = records_.find(e);
    if (!record) return;
    auto comps = record->components;  // copy: remove() edits the record
    for (ComponentId c : comps) remove(c, e);
    noteChange(e, record);
    records_.erase(e);
    entities_.erase(e);
}

void* World::add(ComponentId c, EntityId e) {
    EntityRecord* record = records_.find(e);
    if (!record || c >= pools_.size()) return nullptr;
    Pool& pool = pools_[c];
    const uint32_t existing = pool.index.find(e);
    if (existing != kNoSlot) return pool.data.data() + size_t{existing} * pool.stride;

    uint32_t slot = static_cast<uint32_t>(pool.dense.size());
    pool.dense.push_back(e);
    pool.index.set(e, slot);
    pool.data.resize(pool.data.size() + pool.stride, 0);
    record->components.push_back(c);
    noteChange(e, record);
    uint8_t* data = pool.data.data() + size_t{slot} * pool.stride;
    const auto& defaults = registry_.get(c).defaults;
    if (!defaults.empty()) std::memcpy(data, defaults.data(), defaults.size());
    return data;
}

void World::remove(ComponentId c, EntityId e) {
    if (c >= pools_.size()) return;
    Pool& pool = pools_[c];
    const uint32_t slot = pool.index.find(e);
    if (slot == kNoSlot) return;

    uint32_t last = static_cast<uint32_t>(pool.dense.size() - 1);
    if (slot != last) {  // swap-remove keeps storage dense
        std::memcpy(pool.data.data() + size_t{slot} * pool.stride, pool.data.data() + size_t{last} * pool.stride, pool.stride);
        EntityId moved = pool.dense[last];
        pool.dense[slot] = moved;
        pool.index.set(moved, slot);
    }
    pool.dense.pop_back();
    pool.data.resize(pool.data.size() - pool.stride);
    pool.index.erase(e);

    if (EntityRecord* record = records_.find(e)) {
        auto& list = record->components;
        list.erase(std::remove(list.begin(), list.end(), c), list.end());
        noteChange(e, record);
    }
}

void World::setOwner(EntityId e, ClientId owner) {
    if (EntityRecord* record = records_.find(e)) {
        if (record->owner != owner) noteChange(e, record);
        record->owner = owner;
    }
}

ClientId World::owner(EntityId e) const {
    const EntityRecord* record = records_.find(e);
    return record ? record->owner : kNoClient;
}

const std::vector<ComponentId>* World::componentsOf(EntityId e) const {
    const EntityRecord* record = records_.find(e);
    return record ? &record->components : nullptr;
}

int64_t World::denseIndex(ComponentId c, EntityId e) const {
    if (c >= pools_.size()) return -1;
    const uint32_t slot = pools_[c].index.find(e);
    return slot == kNoSlot ? -1 : static_cast<int64_t>(slot);
}

const std::vector<EntityId>& World::entitiesWith(ComponentId c) const {
    return c < pools_.size() ? pools_[c].dense : kEmpty;
}

size_t World::approximateBytes() const {
    size_t bytes = entities_.size() * (sizeof(EntityId) + sizeof(EntityRecord) + 16) + records_.bytes();
    for (const auto& [id, rec] : entities_) bytes += rec.components.capacity() * sizeof(ComponentId);
    for (const Pool& p : pools_) bytes += p.data.capacity() + p.dense.capacity() * sizeof(EntityId) + p.index.bytes();
    return bytes;
}

void World::noteChange(EntityId e, EntityRecord* record) {
    if (!trackChanges_ || record->changeQueued) return;
    record->changeQueued = true;
    changed_.push_back(e);
}

void World::trackStructuralChanges(bool on) {
    trackChanges_ = on;
    if (!on) takeStructuralChanges();
}

std::vector<EntityId> World::takeStructuralChanges() {
    std::vector<EntityId> out;
    out.swap(changed_);
    for (EntityId e : out)
        if (EntityRecord* record = records_.find(e)) record->changeQueued = false;
    return out;
}

}  // namespace me
