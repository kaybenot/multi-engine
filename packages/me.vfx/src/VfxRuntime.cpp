#include "me/vfx/VfxRuntime.h"

#include <algorithm>
#include <chrono>

namespace me::vfx {
namespace {

double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

constexpr double kOneShotTimeout = 120.0;  // seconds: a one-shot no renderer ever reported (no view)

}  // namespace

uint64_t entityEffectId(const World* world, EntityId entity) {
    // the world's address in the high bits keeps the edit world's and a play world's apart
    const uint64_t w = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(world));
    return ((w * 0x9E3779B97F4A7C15ull) & 0xFFFFFFFF00000000ull) | entity;
}

VfxRuntime& VfxRuntime::instance() {
    static VfxRuntime runtime;
    return runtime;
}

void VfxRuntime::sendEvent(const World* world, EntityId entity, EffectEvent event) {
    std::lock_guard lock(mutex_);
    auto& list = worlds_[world].requests.events[entity];
    if (list.size() < 256) list.push_back(std::move(event));
}

void VfxRuntime::setOverride(const World* world, EntityId entity, const std::string& name, std::array<float, 4> value) {
    std::lock_guard lock(mutex_);
    vfx::setOverride(worlds_[world].requests.overrides[entity], name, value);
}

void VfxRuntime::clearOverrides(const World* world, EntityId entity) {
    std::lock_guard lock(mutex_);
    auto it = worlds_.find(world);
    if (it != worlds_.end()) it->second.requests.overrides.erase(entity);
}

uint64_t VfxRuntime::playOneShot(const World* world, OneShot shot) {
    std::lock_guard lock(mutex_);
    shot.id = (nextOneShot_++) | (uint64_t{1} << 63);  // never an entity's id
    shot.created = now();
    auto& list = worlds_[world].requests.oneShots;
    if (list.size() >= 4096) list.erase(list.begin());  // the oldest makes room
    list.push_back(std::move(shot));
    return list.back().id;
}

void VfxRuntime::sendOneShotEvent(uint64_t oneShot, EffectEvent event) {
    std::lock_guard lock(mutex_);
    for (auto& [world, w] : worlds_)
        for (const OneShot& s : w.requests.oneShots)
            if (s.id == oneShot) {
                w.requests.oneShotEvents[oneShot].push_back(std::move(event));
                return;
            }
}

void VfxRuntime::stopOneShot(uint64_t oneShot) {
    EffectEvent stop;
    stop.name = "OnStop";
    sendOneShotEvent(oneShot, std::move(stop));
}

VfxRuntime::WorldRequests VfxRuntime::take(const World* world) {
    std::lock_guard lock(mutex_);
    auto it = worlds_.find(world);
    if (it == worlds_.end()) return {};
    WorldRequests& r = it->second.requests;
    // finished one-shots go; so do ones no view ever showed for a long time
    const double t = now();
    std::erase_if(r.oneShots, [&](const OneShot& s) {
        auto st = status_.find(s.id);
        if (st != status_.end() && st->second.second) {
            status_.erase(st);
            return true;
        }
        return st == status_.end() && t - s.created > kOneShotTimeout;
    });
    WorldRequests out;
    out.events = std::move(r.events);
    r.events.clear();
    out.oneShotEvents = std::move(r.oneShotEvents);
    r.oneShotEvents.clear();
    out.overrides = r.overrides;
    out.oneShots = r.oneShots;
    return out;
}

void VfxRuntime::report(uint64_t id, uint32_t alive, bool finished) {
    std::lock_guard lock(mutex_);
    status_[id] = {alive, finished};
}

uint32_t VfxRuntime::aliveCount(uint64_t id) const {
    std::lock_guard lock(mutex_);
    auto it = status_.find(id);
    return it == status_.end() ? 0 : it->second.first;
}

void VfxRuntime::forget(const World* world) {
    std::lock_guard lock(mutex_);
    worlds_.erase(world);
}

}  // namespace me::vfx
