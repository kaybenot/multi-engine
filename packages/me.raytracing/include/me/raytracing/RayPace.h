#pragma once
// Tracing beside a game: how much of it the graphics card gets in a frame. Jobs that share a pace (TraceSettings::pace,
// DistanceSettings::pace) hand in no more than that together, and size their portions by what earlier jobs took, so many short
// jobs run as evenly as one long one.
//
//   auto pace = std::make_shared<RayPace>();
//   every frame: pace->frame(1.5f);  then update() of the jobs, in the order they matter
//
// No graphics API in here; on the thread of the jobs.
#include <algorithm>
#include <cstdint>

namespace me::raytracing {

class RayPace {
public:
    enum class Work : uint8_t { Paths, Distances };

    /// A new frame, which may take `ms` of the card's time. What the last one took too much is taken off it.
    void frame(float ms) { left_ = std::min(left_ + ms, ms); }

    /// How much a job that wants `ms` may hand in now: 0 when this frame has its share. `first` while nothing is known yet, one
    /// portion a frame.
    uint64_t portion(Work work, float ms, uint64_t first) const {
        if (left_ <= 0.0f) return 0;
        const double cost = cost_[static_cast<int>(work)];
        return cost > 0.0 ? static_cast<uint64_t>(std::clamp(static_cast<double>(ms) / cost, 1.0, 1e12)) : first;
    }
    /// A job handed in this much.
    void handedIn(Work work, uint64_t count) {
        const double cost = cost_[static_cast<int>(work)];
        left_ = cost > 0.0 ? left_ - static_cast<float>(cost * static_cast<double>(count)) : std::min(left_, 0.0f);
    }
    /// It was done and took so long. Work that turns out dearer counts at once, cheaper work little by little: a place under the
    /// open sky says little about the next one in a wood.
    void took(Work work, uint64_t count, double ms) {
        double& cost = cost_[static_cast<int>(work)];
        if (count == 0 || !(ms > 0.0)) return;
        const double now = ms / static_cast<double>(count);
        // (what every portion takes, however small it is, would make a small one look dear)
        if (cost > 0.0 && ms < kSmallMs && now > cost) return;
        cost = cost <= 0.0 ? now : now > cost ? std::min(now, cost * 4.0) : cost + (now - cost) * 0.2;
    }
    double cost(Work work) const { return cost_[static_cast<int>(work)]; }  // ms each; 0: not known

private:
    static constexpr double kSmallMs = 0.1;
    float left_ = 0.0f;
    double cost_[2] = {};
};

}  // namespace me::raytracing
