#include "me/rendering/PlacedDecals.h"

#include <algorithm>
#include <chrono>

#include "me/world/World.h"

namespace me {

PlacedDecals& PlacedDecals::instance() {
    static PlacedDecals decals;
    return decals;
}

double PlacedDecals::now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

void PlacedDecals::setLimit(uint32_t limit) {
    std::lock_guard lock(mutex_);
    if (limit == limit_) return;
    limit_ = limit;
    const double time = now();
    for (auto& [world, list] : worlds_) enforceLimit(list, time);
}

uint32_t PlacedDecals::limit() const {
    std::lock_guard lock(mutex_);
    return limit_;
}

// The oldest of those that stay fade out until the limit holds. The ones fading out may be a quarter more than the limit;
// beyond that (many placed at once) the oldest go at once.
void PlacedDecals::enforceLimit(std::vector<PlacedDecal>& list, double time) const {
    if (limit_ == 0 || list.size() <= limit_) return;
    std::erase_if(list, [&](const PlacedDecal& d) { return d.ends > 0.0 && d.ends <= time; });
    if (list.size() <= limit_) return;
    for (size_t i = 0; i < list.size() - limit_; ++i) {
        PlacedDecal& d = list[i];
        const double gone = time + std::max(d.fadeOut, 0.0f);
        if (d.ends == 0.0 || d.ends > gone) d.ends = gone;
    }
    const size_t most = size_t{limit_} + limit_ / 4;
    if (list.size() > most) list.erase(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(list.size() - most));
}

uint64_t PlacedDecals::place(const World* world, PlacedDecal decal, double time) {
    std::lock_guard lock(mutex_);
    decal.id = next_++;
    decal.placed = time;
    decal.ends = decal.lifetime > 0.0f ? time + decal.lifetime : 0.0;
    std::vector<PlacedDecal>& list = worlds_[world];
    list.push_back(decal);
    enforceLimit(list, time);
    return decal.id;
}

bool PlacedDecals::remove(uint64_t id) {
    std::lock_guard lock(mutex_);
    for (auto& [world, list] : worlds_)
        if (std::erase_if(list, [&](const PlacedDecal& d) { return d.id == id; })) return true;
    return false;
}

void PlacedDecals::clear(const World* world) {
    std::lock_guard lock(mutex_);
    worlds_.erase(world);
}

size_t PlacedDecals::count(const World* world, double time) const {
    std::lock_guard lock(mutex_);
    const auto it = worlds_.find(world);
    if (it == worlds_.end()) return 0;
    return static_cast<size_t>(std::count_if(it->second.begin(), it->second.end(), [&](const PlacedDecal& d) { return d.ends == 0.0 || d.ends > time; }));
}

void PlacedDecals::collect(const World* world, std::vector<PlacedDecal>& out, double time) {
    out.clear();
    std::lock_guard lock(mutex_);
    const auto it = worlds_.find(world);
    if (it == worlds_.end()) return;
    std::erase_if(it->second, [&](const PlacedDecal& d) {
        return (d.ends > 0.0 && d.ends <= time) || (d.attachedTo != kInvalidEntity && !world->alive(d.attachedTo));
    });
    out = it->second;
    for (PlacedDecal& d : out)
        if (d.ends > 0.0 && d.fadeOut > 0.0f) d.decal.opacity *= std::clamp(static_cast<float>((d.ends - time) / d.fadeOut), 0.0f, 1.0f);
}

}  // namespace me
