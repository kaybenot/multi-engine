#include "me/netcode/NetGroups.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "me/world/Builtins.h"

namespace me {

namespace {
uint32_t findRoot(std::vector<uint32_t>& parent, uint32_t i) {
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}
void unite(std::vector<uint32_t>& parent, uint32_t a, uint32_t b) {
    a = findRoot(parent, a);
    b = findRoot(parent, b);
    if (a == b) return;
    if (a < b) parent[b] = a;  // deterministic: the smaller index is the root
    else parent[a] = b;
}
uint64_t cellKey(int32_t x, int32_t z) { return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z); }
}  // namespace

uint32_t NetGroups::groupOf(EntityId e) const {
    auto it = groupOf_.find(e);
    return it == groupOf_.end() ? 0 : it->second;
}

const NetGroup* NetGroups::find(uint32_t id) const {
    for (const NetGroup& g : groups_)
        if (g.id == id) return &g;
    return nullptr;
}

void NetGroups::hint(EntityId a, EntityId b, Tick until) {
    if (a == b) return;
    for (Hint& h : hints_)
        if ((h.a == a && h.b == b) || (h.a == b && h.b == a)) {
            h.until = std::max(h.until, until);
            return;
        }
    hints_.push_back({a, b, until});
}

void NetGroups::update(const World& world, ComponentId fidelity, ComponentId transform, Tick tick) {
    const auto started = std::chrono::steady_clock::now();
    candidates_.clear();
    float maxReach = 0.0f;
    world.forEachWith(fidelity, [&](EntityId e, const void* data) {
        const auto* t = static_cast<const Transform*>(world.get(transform, e));
        if (!t) return;
        const float reach = std::max(0.0f, static_cast<const NetFidelity*>(data)->reach);
        candidates_.push_back({e, t->position, reach, groupOf(e)});
        maxReach = std::max(maxReach, reach);
    });
    std::sort(candidates_.begin(), candidates_.end(), [](const Candidate& a, const Candidate& b) { return a.entity < b.entity; });
    const size_t n = candidates_.size();
    parent_.resize(n);
    for (uint32_t i = 0; i < n; ++i) parent_[i] = i;

    // pairs in reach: a grid on the ground whose cells are as big as the longest pair distance
    const float cell = std::max(1.0f, (2.0f * maxReach + settings_.margin) * std::max(1.0f, settings_.hysteresis));
    cells_.clear();
    for (uint32_t i = 0; i < n; ++i) {
        const Vec3& p = candidates_[i].position;
        cells_.push_back({cellKey(static_cast<int32_t>(std::floor(p.x / cell)), static_cast<int32_t>(std::floor(p.z / cell))), i});
    }
    std::sort(cells_.begin(), cells_.end());
    for (uint32_t i = 0; i < n; ++i) {
        const Candidate& a = candidates_[i];
        const int32_t cx = static_cast<int32_t>(std::floor(a.position.x / cell)), cz = static_cast<int32_t>(std::floor(a.position.z / cell));
        for (int32_t dx = -1; dx <= 1; ++dx)
            for (int32_t dz = -1; dz <= 1; ++dz) {
                const uint64_t key = cellKey(cx + dx, cz + dz);
                auto it = std::lower_bound(cells_.begin(), cells_.end(), std::make_pair(key, uint32_t{0}));
                for (; it != cells_.end() && it->first == key; ++it) {
                    const uint32_t j = it->second;
                    if (j <= i) continue;
                    const Candidate& b = candidates_[j];
                    float limit = a.reach + b.reach + settings_.margin;
                    if (a.previous != 0 && a.previous == b.previous) limit *= settings_.hysteresis;  // together: stay together a bit longer
                    const Vec3 d = a.position - b.position;
                    if (dot(d, d) <= limit * limit) unite(parent_, i, j);
                }
            }
    }
    // hints (expired ones go)
    std::erase_if(hints_, [&](const Hint& h) { return h.until < tick; });
    auto indexOf = [&](EntityId e) -> int64_t {
        auto it = std::lower_bound(candidates_.begin(), candidates_.end(), e, [](const Candidate& c, EntityId x) { return c.entity < x; });
        return it != candidates_.end() && it->entity == e ? it - candidates_.begin() : -1;
    };
    for (const Hint& h : hints_) {
        const int64_t a = indexOf(h.a), b = indexOf(h.b);
        if (a >= 0 && b >= 0) unite(parent_, static_cast<uint32_t>(a), static_cast<uint32_t>(b));
    }

    // components of two or more: the groups (scratch kept between updates: no allocation once warm)
    for (auto& c : next_) c.members.clear();
    size_t components = 0;
    rootIndex_.assign(n, UINT32_MAX);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t r = findRoot(parent_, i);
        if (rootIndex_[r] == UINT32_MAX) {
            rootIndex_[r] = static_cast<uint32_t>(components++);
            if (next_.size() < components) next_.emplace_back();
        }
        next_[rootIndex_[r]].members.push_back(candidates_[i].entity);
    }
    // stable ids: a group keeps the oldest id among its members' previous groups; when a group splits, the part with
    // the member that was in it longest keeps the id, the others get new ones
    claims_.clear();
    wanted_.assign(components, 0);
    for (size_t c = 0; c < components; ++c) {
        if (next_[c].members.size() < 2) continue;
        uint32_t oldest = 0;
        size_t distinct = 0;
        uint32_t last = 0;
        for (EntityId e : next_[c].members) {
            const uint32_t prev = groupOf(e);
            if (prev == 0) continue;
            if (prev != last) ++distinct, last = prev;
            if (oldest == 0 || prev < oldest) oldest = prev;
        }
        if (distinct > 1) ++stats_.merges;
        wanted_[c] = oldest;
        if (oldest == 0) continue;
        Tick join = UINT32_MAX;
        EntityId first = kInvalidEntity;
        for (EntityId e : next_[c].members) {
            if (groupOf(e) != oldest) continue;
            auto j = joined_.find(e);
            const Tick t = j != joined_.end() ? j->second : tick;
            if (t < join || (t == join && e < first)) join = t, first = e;
        }
        auto it = std::find_if(claims_.begin(), claims_.end(), [&](const Claim& k) { return k.id == oldest; });
        if (it == claims_.end()) {
            claims_.push_back({oldest, c, join, first});
        } else {
            ++stats_.splits;
            if (join < it->oldestJoin || (join == it->oldestJoin && first < it->oldestEntity)) *it = {oldest, c, join, first};
        }
    }
    std::swap(groupsBefore_, groups_);
    size_t used = 0;
    nextGroupOf_.clear();
    for (size_t c = 0; c < components; ++c) {
        if (next_[c].members.size() < 2) continue;
        if (groups_.size() <= used) groups_.emplace_back();
        NetGroup& g = groups_[used++];
        g.members.assign(next_[c].members.begin(), next_[c].members.end());
        auto it = wanted_[c] ? std::find_if(claims_.begin(), claims_.end(), [&](const Claim& k) { return k.id == wanted_[c]; }) : claims_.end();
        if (it != claims_.end() && it->component == c) {
            g.id = wanted_[c];
            g.created = tick;
            for (const NetGroup& o : groupsBefore_)
                if (o.id == g.id) g.created = o.created;
        } else {
            g.id = nextId_++;
            g.created = tick;
            ++stats_.created;
        }
        for (EntityId e : g.members) {
            nextGroupOf_[e] = g.id;
            if (groupOf(e) != g.id) joined_[e] = tick;
        }
    }
    groups_.resize(used);
    std::sort(groups_.begin(), groups_.end(), [](const NetGroup& a, const NetGroup& b) { return a.id < b.id; });
    std::erase_if(joined_, [&](const auto& kv) { return nextGroupOf_.count(kv.first) == 0; });
    std::swap(groupOf_, nextGroupOf_);
    stats_.ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
}

}  // namespace me
