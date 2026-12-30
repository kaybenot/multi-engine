#include "me/render/GpuCosts.h"

#include <algorithm>

#include "me/core/FrameReport.h"

namespace me::render {

namespace {
constexpr uint64_t kLatest = 6;    // frames after which nobody hands in a time any more
constexpr size_t kMostParts = 256;  // metrics are few (perf::kMaxMetrics) and names of cameras may be many
}

GpuCosts& gpuCosts() {
    static GpuCosts costs;
    return costs;
}

void GpuCosts::want() {
    wantedAt_ = perf::frames() + 1;
}

bool GpuCosts::wanted() {
    const uint64_t now = perf::frames();
    const bool on = (wantedAt_ != 0 && wantedAt_ + 1 >= now) || perf::benchmarkRunning();
    if (on && !on_) since_ = now + 3;  // (a new metric has no values for the frames before it: the first times come that much later)
    if (!on && on_)
        for (const auto& p : parts_) perf::set(p->metric, 0.0);
    if (on && settledAt_ != now) {  // a view that is not drawn any more hands in nothing: its parts took no time
        settledAt_ = now;
        for (const auto& p : parts_)
            if (p->known + kLatest < now) settle(*p, now - kLatest);
    }
    on_ = on;
    return on;
}

// A metric keeps its last value: the frames in which the part was not drawn (a camera that draws every fourth one) are 0.
void GpuCosts::settle(Part& part, uint64_t frame) {
    const uint64_t now = perf::frames();
    for (uint64_t f = std::max(part.known, now > perf::kHistory ? now - perf::kHistory : 0); f < frame; ++f) perf::setPast(part.metric, f, 0.0);
    part.known = std::max(part.known, frame);
}

void GpuCosts::write(Part& part, uint64_t frame, double ms) {
    if (frame < part.known) ms += perf::valueAt(part.metric, frame);  // (another graph with the same label)
    settle(part, frame);
    perf::setPast(part.metric, frame, ms);
    part.known = std::max(part.known, frame + 1);
}

GpuCosts::Part* GpuCosts::part(std::string_view view, std::string_view stage, std::string_view effect) {
    key_.assign("GPU: ").append(view).append(" / ").append(stage).append(" / ").append(effect);
    if (const auto it = byName_.find(key_); it != byName_.end()) return it->second;
    if (parts_.size() >= kMostParts) return view == "Other views" ? nullptr : part("Other views", "Other views", "Other views");
    auto made = std::make_unique<Part>();
    made->cost.view = view;
    made->cost.stage = stage;
    made->cost.effect = effect;
    made->metric = perf::metric(key_, perf::Unit::Milliseconds, perf::Kind::Value, "GPU");
    if (made->metric == perf::kNoMetric) return nullptr;
    return byName_[key_] = parts_.emplace_back(std::move(made)).get();
}

GpuCostReport GpuCosts::report(double seconds) const {
    GpuCostReport r;
    const uint64_t end = perf::gpuTimedFrames();
    if (!on_ || end <= since_) return r;
    const uint64_t frames = std::min<uint64_t>({perf::framesIn(seconds), end - since_, perf::kHistory / 2});
    r.frames = static_cast<uint32_t>(frames);
    if (frames == 0) return r;
    const auto over = [&](perf::MetricId metric, float* longest) {
        double sum = 0;
        for (uint64_t f = end - frames; f < end; ++f) {
            const float v = perf::valueAt(metric, f);
            sum += v;
            if (longest) *longest = std::max(*longest, v);
        }
        return static_cast<float>(sum / static_cast<double>(frames));
    };
    std::vector<const Part*> order;
    for (const auto& p : parts_) order.push_back(p.get());
    std::stable_sort(order.begin(), order.end(), [](const Part* a, const Part* b) { return a->order < b->order; });
    const auto longestOf = [&](auto belongs) {
        float most = 0;
        for (uint64_t f = end - frames; f < end; ++f) {
            float sum = 0;
            for (const Part* p : order)
                if (belongs(p->cost)) sum += perf::valueAt(p->metric, f);
            most = std::max(most, sum);
        }
        return most;
    };
    for (const Part* p : order) {
        GpuCost c = p->cost;
        c.average = over(p->metric, &c.longest);
        if (c.average <= 0.0f) continue;
        r.passes += c.average;
        for (const GpuCost& o : r.costs)
            if (o.view == c.view) {
                c.viewLongest = o.viewLongest;
                if (o.stage == c.stage) c.stageLongest = o.stageLongest;
            }
        if (c.viewLongest == 0.0f) c.viewLongest = longestOf([&](const GpuCost& o) { return o.view == c.view; });
        if (c.stageLongest == 0.0f) c.stageLongest = longestOf([&](const GpuCost& o) { return o.view == c.view && o.stage == c.stage; });
        r.costs.push_back(std::move(c));
    }
    r.ui = over(perf::id(perf::Stat::GpuUi), &r.uiLongest);
    r.idle = over(perf::id(perf::Stat::GpuIdle), nullptr);
    // (an API without the times of the whole frame: only the passes are known)
    r.rest = std::max(over(perf::id(perf::Stat::GpuTotal), nullptr) - r.ui - r.passes, 0.0f);
    for (uint64_t f = end - frames; f < end; ++f) {
        float outside = perf::valueAt(perf::Stat::GpuTotal, f) - perf::valueAt(perf::Stat::GpuUi, f);
        for (const Part* p : order) outside -= perf::valueAt(p->metric, f);
        r.restLongest = std::max(r.restLongest, outside);
    }
    return r;
}

void GpuCostSource::add(std::string_view view, std::string_view groups, std::string_view name, float ms) {
    std::string_view stage = name, effect = name;
    if (!groups.empty()) {
        const size_t first = groups.find('\x1f');
        stage = groups.substr(0, first);
        if (first != std::string_view::npos) {
            const std::string_view inner = groups.substr(first + 1);
            effect = inner.substr(0, inner.find('\x1f'));
        }
    }
    GpuCosts::Part* part = gpuCosts().part(view, stage, effect);
    if (!part) return;
    const uint32_t order = order_++;
    for (Mine& m : mine_)
        if (m.part == part) {
            if (m.ms < 0) m.ms = 0, part->order = order;  // (its first pass in this frame: optional passes come and go)
            m.ms += ms;
            return;
        }
    part->order = order;
    mine_.push_back({part, ms});
}

void GpuCostSource::finish(uint64_t frame) {
    const bool wanted = gpuCosts().wanted();
    for (Mine& m : mine_) {
        if (wanted && m.ms >= 0) GpuCosts::write(*m.part, frame, m.ms);
        else if (wanted) GpuCosts::settle(*m.part, frame + 1);
        m.ms = -1;
    }
    order_ = 0;
}

}  // namespace me::render
