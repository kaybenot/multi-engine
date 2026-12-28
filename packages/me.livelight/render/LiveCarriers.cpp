#include "LiveCarriers.h"

#include <algorithm>
#include <cmath>

namespace me::render {
namespace {

constexpr float kSlowest = 0.5f;      // m/s: slower things stay with the world, whose places follow them well enough
constexpr float kSmallest = 0.3f;     // m, half of its diagonal: what begins a space of its own
constexpr float kAlongJoin = 0.25f;   // of the carrier's way in a frame: something that goes along as closely belongs to it,
constexpr float kAlongStay = 0.5f;    // and stays with it up to this
constexpr float kSlack = 1.2f;        // m/s besides, for what belongs to it: a hand on the wheel, a door that opens
constexpr float kBeside = 0.5f;       // m around what is in it already
constexpr float kFastest = 100.0f;    // m/s besides twice its own size in a frame: what goes farther did not drive there, it was put there
constexpr uint32_t kYoung = 30;       // frames (Carrier::young)
constexpr uint32_t kForget = 120;     // frames without any of its members
constexpr uint32_t kRests = 300;      // frames without moving, after which another may take its place

float halfDiagonal(const LiveCarriers::Body& b) { return std::sqrt(lengthSq(b.high - b.low)) * 0.5f; }
Vec3 middle(const LiveCarriers::Body& b) { return (b.low + b.high) * 0.5f; }
Vec3 lower(Vec3 a, Vec3 b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
Vec3 upper(Vec3 a, Vec3 b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

// Whether it was put somewhere else: another scene, a car that starts anew.
bool jumped(const LiveCarriers::Body& b, float dt) {
    const float most = 4.0f * halfDiagonal(b) + kFastest * dt;
    return lengthSq(b.now.place(middle(b)) - b.before.place(middle(b))) > most * most;
}

// The corners of a body's box, in another space.
void boxIn(const LiveCarriers::Pose& to, const LiveCarriers::Body& b, Vec3& low, Vec3& high) {
    low = {1e30f, 1e30f, 1e30f};
    high = low * -1.0f;
    for (int c = 0; c < 8; ++c) {
        const Vec3 p = to.place(b.now.place({c & 1 ? b.high.x : b.low.x, c & 2 ? b.high.y : b.low.y, c & 4 ? b.high.z : b.low.z}));
        low = lower(low, p);
        high = upper(high, p);
    }
}

}  // namespace

LiveCarriers::Pose LiveCarriers::Pose::inverse() const {
    Pose p;
    p.rows[0] = {rows[0].x, rows[1].x, rows[2].x};
    p.rows[1] = {rows[0].y, rows[1].y, rows[2].y};
    p.rows[2] = {rows[0].z, rows[1].z, rows[2].z};
    p.at = p.turn(at) * -1.0f;
    return p;
}

LiveCarriers::Pose LiveCarriers::Pose::operator*(const Pose& b) const {
    Pose p;
    for (int r = 0; r < 3; ++r) p.rows[r] = b.rows[0] * rows[r].x + b.rows[1] * rows[r].y + b.rows[2] * rows[r].z;
    p.at = place(b.at);
    return p;
}

LiveCarriers::Pose LiveCarriers::Pose::of(Vec3 at, float yaw, float pitch, float roll) {
    const float sr = std::sin(roll), cr = std::cos(roll), sp = std::sin(pitch), cp = std::cos(pitch), sy = std::sin(yaw), cy = std::cos(yaw);
    Pose p;
    const auto column = [&](float x, float y, float z) {
        const float x1 = x * cr - y * sr, y1 = x * sr + y * cr, y2 = y1 * cp - z * sp, z2 = y1 * sp + z * cp;
        return Vec3{x1 * cy + z2 * sy, y2, -x1 * sy + z2 * cy};
    };
    const Vec3 x = column(1, 0, 0), y = column(0, 1, 0), z = column(0, 0, 1);
    p.rows[0] = {x.x, y.x, z.x};
    p.rows[1] = {x.y, y.y, z.y};
    p.rows[2] = {x.z, y.z, z.z};
    p.at = at;
    return p;
}

void LiveCarriers::clear() {
    for (State& c : carriers_) c = State{};
    members_.clear();
    ++version_;
}

void LiveCarriers::update(std::span<const Body> bodies, float deltaTime, bool cut) {
    const float dt = std::clamp(deltaTime, 0.001f, 0.25f);
    // --- where the carriers are now: with the largest of what is in them
    const Body* leaders[kCount] = {};
    free_.clear();
    for (const Body& b : bodies) {
        const uint32_t in = carrierOf(b.entity);
        if (in == 0) continue;
        const Body*& l = leaders[in - 1];
        const State& c = carriers_[in - 1];
        if (!l || (l->entity != c.leader && (b.entity == c.leader || halfDiagonal(b) > halfDiagonal(*l)))) l = &b;
    }
    Pose moved[kCount];  // the cache's space of the last frame to this one's, for what is in it
    for (uint32_t i = 0; i < kCount; ++i) {
        State& c = carriers_[i];
        if (c.shown.id == 0) continue;
        c.shown.before = c.shown.pose;
        ++c.age;
        c.shown.young = c.age < kYoung;
        c.shown.moves = false;
        if (!leaders[i]) {
            ++c.lost;
            continue;
        }
        if (jumped(*leaders[i], dt)) {
            std::erase_if(members_, [&](const auto& m) { return m.second == i + 1; });
            c = State{};
            leaders[i] = nullptr;
            ++version_;
            continue;
        }
        c.lost = 0;
        if (leaders[i]->entity != c.leader) {
            c.leader = leaders[i]->entity;
            c.fromLeader = leaders[i]->before.inverse() * c.shown.pose;
        }
        // (from its leader's pose each time: added up from frame to frame it would drift)
        c.shown.pose = leaders[i]->now * c.fromLeader;
        moved[i] = c.shown.pose * c.shown.before.inverse();
    }

    // --- who still belongs to them
    Vec3 low[kCount], high[kCount];
    bool any[kCount] = {};
    const auto hold = [&](uint32_t i, const Body& b) {
        Vec3 lo, hi;
        boxIn(carriers_[i].shown.pose.inverse(), b, lo, hi);
        low[i] = any[i] ? lower(low[i], lo) : lo;
        high[i] = any[i] ? upper(high[i], hi) : hi;
        any[i] = true;
        const float worth = halfDiagonal(b) / (b.distance + 1.0f);
        carriers_[i].worth = std::max(carriers_[i].worth, worth);
    };
    // how far a body goes in a frame with a carrier, and how far off that it is
    const auto along = [&](const Pose& with, const Body& b, float& way) {
        const Vec3 at = b.before.place(middle(b)), there = with.place(at);
        way = std::sqrt(lengthSq(there - at));
        return std::sqrt(lengthSq(b.now.place(middle(b)) - there));
    };
    for (State& c : carriers_) c.worth = 0.0f;
    for (size_t n = 0; n < bodies.size(); ++n) {
        const Body& b = bodies[n];
        const uint32_t in = carrierOf(b.entity);
        if (in != 0) {
            float way = 0.0f;
            const float off = along(moved[in - 1], b, way);
            if (off <= kAlongStay * way + kSlack * dt) {
                hold(in - 1, b);
                continue;
            }
            members_.erase(b.entity);
            ++version_;
        }
        free_.push_back(static_cast<uint32_t>(n));
    }
    for (uint32_t i = 0; i < kCount; ++i) {
        State& c = carriers_[i];
        if (c.shown.id == 0) continue;
        if (c.lost > kForget) {
            std::erase_if(members_, [&](const auto& m) { return m.second == i + 1; });
            c = State{};
            ++version_;
            continue;
        }
        if (any[i]) {
            c.shown.low = low[i];
            c.shown.high = high[i];
        }
        if (!leaders[i]) continue;
        float way = 0.0f;
        along(moved[i], *leaders[i], way);
        c.shown.moves = way > 1e-4f;
        c.still = c.shown.moves ? 0 : c.still + 1;
    }

    // --- who comes along now
    std::erase_if(free_, [&](uint32_t n) { return lengthSq(bodies[n].now.place(middle(bodies[n])) - bodies[n].before.place(middle(bodies[n]))) < kSlowest * kSlowest * dt * dt; });
    const auto join = [&](uint32_t i) {
        State& c = carriers_[i];
        std::erase_if(free_, [&](uint32_t n) {
            const Body& b = bodies[n];
            float way = 0.0f;
            const float off = along(moved[i], b, way);
            if (off > kAlongJoin * way) return false;
            Vec3 lo, hi;
            boxIn(c.shown.pose.inverse(), b, lo, hi);
            const Vec3 apart = upper(lo - c.shown.high, c.shown.low - hi);
            if (std::max({apart.x, apart.y, apart.z}) > kBeside) return false;
            members_[b.entity] = i + 1;
            ++version_;
            hold(i, b);
            c.shown.low = low[i];
            c.shown.high = high[i];
            return true;
        });
    };
    for (uint32_t i = 0; i < kCount; ++i)
        if (carriers_[i].shown.id != 0 && leaders[i]) join(i);
    // the largest first: a car, before what lies in it
    std::sort(free_.begin(), free_.end(), [&](uint32_t a, uint32_t b) { return halfDiagonal(bodies[a]) > halfDiagonal(bodies[b]); });
    std::erase_if(free_, [&](uint32_t n) { return jumped(bodies[n], dt); });
    while (!free_.empty() && !cut) {
        const Body& b = bodies[free_.front()];
        const float worth = halfDiagonal(b) / (b.distance + 1.0f);
        if (halfDiagonal(b) < kSmallest) break;
        uint32_t taken = 0;
        float least = 1e30f;
        for (uint32_t i = 0; i < kCount; ++i) {
            const State& c = carriers_[i];
            // (one that rests keeps its places as long as nobody else needs them)
            const float its = c.shown.id == 0 ? -1.0f : c.lost > 0 || c.still > kRests ? c.worth * 0.25f : c.worth;
            if (its < least) {
                least = its;
                taken = i;
            }
        }
        if (least >= 0.0f && worth < 2.0f * least) break;
        std::erase_if(members_, [&](const auto& m) { return m.second == taken + 1; });
        State& c = carriers_[taken];
        c = State{};
        c.shown.id = nextId_++;
        if (nextId_ == 0) nextId_ = 1;
        // its space was the world's in the last frame
        c.leader = b.entity;
        c.fromLeader = b.before.inverse();
        c.shown.pose = b.now * c.fromLeader;
        c.shown.young = c.shown.moves = true;
        moved[taken] = c.shown.pose;
        any[taken] = false;
        members_[b.entity] = taken + 1;
        ++version_;
        hold(taken, b);
        c.shown.low = low[taken];
        c.shown.high = high[taken];
        free_.erase(free_.begin());
        join(taken);
        join(taken);  // (what is beside what has just come)
    }
}

}  // namespace me::render
