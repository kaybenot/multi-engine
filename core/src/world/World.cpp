#include "me/world/World.h"

#include <algorithm>
#include <cstring>

#include "me/core/Log.h"

namespace me {

const std::vector<EntityId> World::kEmpty;

World::World(const ComponentRegistry& registry) : registry_(registry) {
    if (!registry.finalized()) logError("World created with a registry that is not finalized");
    pools_.resize(registry.count());
    for (size_t i = 0; i < registry.count(); ++i) pools_[i].stride = registry.get(static_cast<ComponentId>(i)).stride;
}

EntityId World::create() {
    while (entities_.count(nextId_) || nextId_ == kInvalidEntity) ++nextId_;
    EntityId id = nextId_++;
    noteChange(id, &entities_.emplace(id, EntityRecord{}).first->second);
    return id;
}

bool World::createWithId(EntityId id) {
    if (id == kInvalidEntity || entities_.count(id)) return false;
    noteChange(id, &entities_.emplace(id, EntityRecord{}).first->second);
    return true;
}

void World::destroy(EntityId e) {
    auto it = entities_.find(e);
    if (it == entities_.end()) return;
    auto comps = it->second.components;  // copy: remove() edits the record
    for (ComponentId c : comps) remove(c, e);
    noteChange(e, &entities_.at(e));
    entities_.erase(e);
}

void* World::add(ComponentId c, EntityId e) {
    auto it = entities_.find(e);
    if (it == entities_.end() || c >= pools_.size()) return nullptr;
    Pool& pool = pools_[c];
    auto existing = pool.index.find(e);
    if (existing != pool.index.end()) return pool.data.data() + size_t{existing->second} * pool.stride;

    uint32_t slot = static_cast<uint32_t>(pool.dense.size());
    pool.dense.push_back(e);
    pool.index[e] = slot;
    pool.data.resize(pool.data.size() + pool.stride, 0);
    it->second.components.push_back(c);
    noteChange(e, &it->second);
    uint8_t* data = pool.data.data() + size_t{slot} * pool.stride;
    const auto& defaults = registry_.get(c).defaults;
    if (!defaults.empty()) std::memcpy(data, defaults.data(), defaults.size());
    return data;
}

void World::remove(ComponentId c, EntityId e) {
    if (c >= pools_.size()) return;
    Pool& pool = pools_[c];
    auto found = pool.index.find(e);
    if (found == pool.index.end()) return;

    uint32_t slot = found->second;
    uint32_t last = static_cast<uint32_t>(pool.dense.size() - 1);
    if (slot != last) {  // swap-remove keeps storage dense
        std::memcpy(pool.data.data() + size_t{slot} * pool.stride, pool.data.data() + size_t{last} * pool.stride, pool.stride);
        EntityId moved = pool.dense[last];
        pool.dense[slot] = moved;
        pool.index[moved] = slot;
    }
    pool.dense.pop_back();
    pool.data.resize(pool.data.size() - pool.stride);
    pool.index.erase(e);

    auto it = entities_.find(e);
    if (it != entities_.end()) {
        auto& list = it->second.components;
        list.erase(std::remove(list.begin(), list.end(), c), list.end());
        noteChange(e, &it->second);
    }
}

void* World::get(ComponentId c, EntityId e) {
    return const_cast<void*>(static_cast<const World*>(this)->get(c, e));
}

const void* World::get(ComponentId c, EntityId e) const {
    if (c >= pools_.size()) return nullptr;
    const Pool& pool = pools_[c];
    auto found = pool.index.find(e);
    if (found == pool.index.end()) return nullptr;
    return pool.data.data() + size_t{found->second} * pool.stride;
}

void World::setOwner(EntityId e, ClientId owner) {
    auto it = entities_.find(e);
    if (it != entities_.end()) {
        if (it->second.owner != owner) noteChange(e, &it->second);
        it->second.owner = owner;
    }
}

ClientId World::owner(EntityId e) const {
    auto it = entities_.find(e);
    return it == entities_.end() ? kNoClient : it->second.owner;
}

const std::vector<ComponentId>* World::componentsOf(EntityId e) const {
    auto it = entities_.find(e);
    return it == entities_.end() ? nullptr : &it->second.components;
}

int64_t World::denseIndex(ComponentId c, EntityId e) const {
    if (c >= pools_.size()) return -1;
    const Pool& pool = pools_[c];
    auto found = pool.index.find(e);
    return found == pool.index.end() ? -1 : static_cast<int64_t>(found->second);
}

const std::vector<EntityId>& World::entitiesWith(ComponentId c) const {
    return c < pools_.size() ? pools_[c].dense : kEmpty;
}

size_t World::approximateBytes() const {
    size_t bytes = entities_.size() * (sizeof(EntityId) + sizeof(EntityRecord) + 16);
    for (const auto& [id, rec] : entities_) bytes += rec.components.capacity() * sizeof(ComponentId);
    for (const Pool& p : pools_) bytes += p.data.capacity() + p.dense.capacity() * sizeof(EntityId) + p.index.size() * (sizeof(EntityId) + sizeof(uint32_t) + 16);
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
        if (auto it = entities_.find(e); it != entities_.end()) it->second.changeQueued = false;
    return out;
}

}  // namespace me
