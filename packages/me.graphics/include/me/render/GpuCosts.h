#pragma once
// What every stage and effect of the picture takes on the graphics card, from the render graph's pass times: the panel of
// the game client's third F3 view (FrameGraphs.h), the columns "GPU: Game / Post-processing / Bloom (ms)" of --benchmark,
// and metrics any code can read (perf::find, C#: Performance.Find).
//
//   gpuCosts().want();                                   // every frame they are looked at
//   for (const GpuCost& c : gpuCosts().report(1.0).costs) ...
//
// A stage is an outermost group of passes (RenderGraph::beginGroup: "Shadows", "Post-processing", a renderer feature), an
// effect the group inside it, or the pass itself. The times add up: a pass counts from the end of the ones before it to its
// own end (RGPassInfo::gpuMs), and what is in no pass is told apart. An effect that a surface's shader works out while it
// draws (the light of lamps, reading shadows and probes) is part of the pass that draws the surfaces.
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/core/Performance.h"

namespace me::render {

struct GpuCost {
    std::string view;     ///< the graph's label: "Game", "Camera Mirror", "Reflection probes"
    std::string stage;    ///< "Post-processing"
    std::string effect;   ///< "Bloom"
    float average = 0;    ///< ms per frame
    float longest = 0;    ///< ms in the frame it took longest in
    float stageLongest = 0;  ///< the same for its whole stage, and for its whole view (not the sum of the effects' longest: they
    float viewLongest = 0;   ///< may be in different frames)
};

struct GpuCostReport {
    std::vector<GpuCost> costs;  ///< in the order they are drawn; what took no time is left out
    uint32_t frames = 0;         ///< how many frames the averages are made of (0: nothing known yet)
    float passes = 0;            ///< the sum of the costs, ms per frame
    float rest = 0;              ///< work of the frame outside the passes: copies, the game's UI drawn into textures
    float ui = 0, idle = 0;      ///< Stat::GpuUi, Stat::GpuIdle
    float restLongest = 0, uiLongest = 0;  ///< in the frames they took longest in
    float whole() const { return passes + rest + ui; }
};

class GpuCosts {
public:
    /// Someone looks at them: they are kept for this frame and the next. Without it they cost nothing.
    void want();
    /// Whether this frame's costs are kept (want(), a running benchmark).
    bool wanted();
    /// The averages of the last `seconds` with known GPU times.
    GpuCostReport report(double seconds = 1.0) const;

private:
    friend class GpuCostSource;
    struct Part {
        GpuCost cost;
        perf::MetricId metric = perf::kNoMetric;
        uint32_t order = 0;
        uint64_t known = 0;  // the frames before this one have their value
    };
    static void settle(Part& part, uint64_t frame);
    static void write(Part& part, uint64_t frame, double ms);
    Part* part(std::string_view view, std::string_view stage, std::string_view effect);

    std::vector<std::unique_ptr<Part>> parts_;
    std::unordered_map<std::string, Part*> byName_;
    std::string key_;
    uint64_t wantedAt_ = 0;  // + 1: 0 = never
    uint64_t since_ = 0;     // the first frame that has them
    uint64_t settledAt_ = 0;
    bool on_ = false;
};
GpuCosts& gpuCosts();

/// What one render graph hands in (RenderGraph): the times of a frame, then finish().
class GpuCostSource {
public:
    /// `groups`: the pass's groups, outermost first, separated by '\x1f'; `name`: the pass, or a label group in it.
    void add(std::string_view view, std::string_view groups, std::string_view name, float ms);
    /// Writes them to the frame of the statistics they belong to; what the frame did not have took no time in it.
    void finish(uint64_t frame);

private:
    struct Mine {
        GpuCosts::Part* part;
        double ms;
    };
    std::vector<Mine> mine_;
    uint32_t order_ = 0;
};

}  // namespace me::render
