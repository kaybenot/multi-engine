#include "me/netcode/StateHistory.h"

#include <algorithm>
#include <cmath>

namespace me {

namespace {
float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

Quat nlerpQ(const Quat& a, Quat b, float t) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f) b = {-b.x, -b.y, -b.z, -b.w};
    Quat r{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
    const float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
    if (len > 1e-6f) r = {r.x / len, r.y / len, r.z / len, r.w / len};
    return r;
}

double fraction(NetTime t0, NetTime t1, NetTime t) { return t1 > t0 ? static_cast<double>(t - t0) / static_cast<double>(t1 - t0) : 0.0; }
}  // namespace

float segmentDistance(const WorldPosition& p1, const WorldPosition& q1, const WorldPosition& p2, const WorldPosition& q2) {
    // closest points of two segments (Real-Time Collision Detection, 5.1.9)
    const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
    const float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
    float s = 0.0f, t = 0.0f;
    constexpr float eps = 1e-9f;
    if (a <= eps && e <= eps) return std::sqrt(dot(r, r));
    if (a <= eps) {
        t = clamp01(f / e);
    } else {
        const float c = dot(d1, r);
        if (e <= eps) {
            s = clamp01(-c / a);
        } else {
            const float b = dot(d1, d2), denom = a * e - b * b;
            s = denom > eps ? clamp01((b * f - c * e) / denom) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = clamp01(-c / a);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = clamp01((b - c) / a);
            }
        }
    }
    const Vec3 d = r + d1 * s - d2 * t;
    return std::sqrt(dot(d, d));
}

StateHistory::StateHistory(uint32_t capacity) { setCapacity(capacity); }

void StateHistory::setCapacity(uint32_t capacity) {
    capacity = std::max<uint32_t>(2, capacity);
    if (capacity == capacity_ && !slots_.empty()) return;
    capacity_ = capacity;
    samples_.clear();
    slots_.clear();
    free_.clear();
    index_.clear();
}

uint32_t StateHistory::slotOf(EntityId e) {
    auto it = index_.find(e);
    if (it != index_.end()) return it->second;
    uint32_t slot;
    if (!free_.empty()) {
        slot = free_.back();
        free_.pop_back();
    } else {
        slot = static_cast<uint32_t>(slots_.size());
        slots_.emplace_back();
        slots_.back().first = slot * capacity_;
        samples_.resize(samples_.size() + capacity_);
    }
    Slot& s = slots_[slot];
    const uint32_t first = s.first;
    s = Slot{};
    s.first = first;
    s.entity = e;
    index_[e] = slot;
    return slot;
}

void StateHistory::record(EntityId e, NetTime time, NetTime ownerTime, const WorldPosition& position, const Quat& rotation, uint32_t flags) {
    Slot& s = slots_[slotOf(e)];
    if (s.count > 0) {
        Sample& last = samples_[s.first + (s.count - 1) % capacity_];
        if (time <= last.time) {  // the same tick again (or a clock that did not move): keep the newest
            last = {last.time, ownerTime, position, rotation, flags};
            return;
        }
    }
    samples_[s.first + s.count % capacity_] = {time, ownerTime, position, rotation, flags};
    ++s.count;
}

void StateHistory::addEvent(EntityId e, NetTime time, uint32_t kind, uint64_t data) {
    Slot& s = slots_[slotOf(e)];
    s.events[s.eventCount % kEvents] = {time, kind, data};
    ++s.eventCount;
}

void StateHistory::forget(EntityId e) {
    auto it = index_.find(e);
    if (it == index_.end()) return;
    slots_[it->second].entity = kInvalidEntity;
    free_.push_back(it->second);
    index_.erase(it);
}

void StateHistory::setShape(EntityId e, const HistoryShape& shape) {
    auto it = index_.find(e);
    if (it == index_.end()) return;
    slots_[it->second].hasShape = true;
    slots_[it->second].shape = shape;
}

bool StateHistory::span(EntityId e, NetTime& oldest, NetTime& newest) const {
    auto it = index_.find(e);
    if (it == index_.end()) return false;
    const Slot& s = slots_[it->second];
    const uint32_t n = recorded(s);
    if (n == 0) return false;
    oldest = at(s, 0).time;
    newest = at(s, n - 1).time;
    return true;
}

bool StateHistory::tryGet(EntityId e, NetTime time, HistoryAxis axis, HistoryState& out) const {
    auto it = index_.find(e);
    if (it == index_.end()) return false;
    const Slot& s = slots_[it->second];
    const uint32_t n = recorded(s);
    if (n == 0) return false;
    auto key = [&](const Sample& x) { return axis == HistoryAxis::Owner && x.ownerTime != kNoNetTime ? x.ownerTime : x.time; };
    // samples are in time order on both axes (an owner's commands only go forwards): binary search
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (key(at(s, mid)) <= time) lo = mid + 1;
        else hi = mid;
    }
    // lo: the first sample after `time`
    if (lo == 0) {
        const Sample& x = at(s, 0);
        out = {key(x), x.position, x.rotation, x.flags, key(x) == time};
        return true;
    }
    const Sample& a = at(s, lo - 1);
    if (lo == n || key(a) == time) {
        out = {key(a), a.position, a.rotation, a.flags, key(a) == time};
        return true;
    }
    const Sample& b = at(s, lo);
    const float f = static_cast<float>(fraction(key(a), key(b), time));
    out.time = time;
    out.position = a.position + (b.position - a.position) * f;
    out.rotation = nlerpQ(a.rotation, b.rotation, f);
    out.flags = a.flags;
    out.exact = false;
    return true;
}

bool StateHistory::capsuleAt(EntityId e, NetTime time, HistoryAxis axis, HistoryCapsule& out) const {
    auto it = index_.find(e);
    if (it == index_.end() || !slots_[it->second].hasShape) return false;
    HistoryState st;
    if (!tryGet(e, time, axis, st)) return false;
    const HistoryShape& sh = slots_[it->second].shape;
    const WorldPosition bottom = st.position + sh.offset;
    const float r = sh.radius;
    const float h = std::max(0.0f, sh.height - 2.0f * r);
    out.a = bottom + Vec3{0, r, 0};
    out.b = bottom + Vec3{0, r + h, 0};
    out.radius = r;
    return true;
}

void StateHistory::overlap(const HistoryCapsule& query, NetTime time, HistoryAxis axis, std::vector<EntityId>& out, EntityId ignore) const {
    out.clear();
    HistoryCapsule c;
    for (const auto& [e, slot] : index_) {
        if (e == ignore || !slots_[slot].hasShape || !capsuleAt(e, time, axis, c)) continue;
        if (segmentDistance(query.a, query.b, c.a, c.b) <= query.radius + c.radius) out.push_back(e);
    }
    std::sort(out.begin(), out.end());  // deterministic order
}

bool StateHistory::sweep(const WorldPosition& from, const WorldPosition& to, float radius, NetTime time, HistoryAxis axis, EntityId& hit, float& t, EntityId ignore) const {
    // conservative: step along the way in pieces no longer than the radius and take the first touch
    const Vec3 d = to - from;
    const float length = std::sqrt(dot(d, d));
    const int steps = std::max(1, static_cast<int>(std::ceil(length / std::max(0.05f, radius))));
    HistoryCapsule c;
    bool found = false;
    float best = 2.0f;
    EntityId bestEntity = kInvalidEntity;
    for (const auto& [e, slot] : index_) {
        if (e == ignore || !slots_[slot].hasShape || !capsuleAt(e, time, axis, c)) continue;
        if (segmentDistance(from, to, c.a, c.b) > radius + c.radius) continue;
        for (int i = 0; i <= steps; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(steps);
            const WorldPosition p = from + d * u;
            if (segmentDistance(p, p, c.a, c.b) <= radius + c.radius) {
                if (u < best || (u == best && e < bestEntity)) {
                    best = u;
                    bestEntity = e;
                    found = true;
                }
                break;
            }
        }
    }
    hit = bestEntity;
    t = found ? best : 1.0f;
    return found;
}

size_t StateHistory::bytes() const { return samples_.size() * sizeof(Sample) + slots_.size() * sizeof(Slot) + index_.size() * 16; }

}  // namespace me
