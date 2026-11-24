#pragma once
// Charts of the runtime UI (package me.ui): the values of a Chart element (or a DebugHud graph) and
// drawing them with ImGui's draw lists into the same buffer as the rest of the UI, so a chart costs
// no pass or texture of its own: lines are anti-aliased polylines, areas and bars filled quads,
// labels text of the UI's font.
//
//   ChartDesc desc;                                  // usually from a .meui document
//   desc.kind = ChartKind::Bars;
//   desc.series = {{"Frame time", "Frame time", {}}}; // bound to the performance statistic
//   desc.thresholds = {{16.7f, {}, "60 FPS"}, {33.3f, {}, "30 FPS"}};
//   desc.colorByThreshold = true;
//   ChartData data;
//   data.configure(desc);
//   ...
//   data.refresh();                                  // every frame: bound series copy the ring
//   drawChart(drawList, {x, y}, {x + w, y + h}, desc, data, style);   // UiChartDraw.h
//
// Series without a source get their values from code: push() one per frame (a sliding window), or
// setData() a whole array (any data of the game: gold over time, a character's stats). Neither
// allocates once the window is reserved.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Performance.h"
#include "me/ui/UiModel.h"

namespace me::ui {

struct ChartSeriesData {
    std::string name;
    perf::MetricId metric = perf::kNoMetric;  // bound: refreshed from the performance statistics
    std::vector<float> values;                // a ring of `window` values
    uint32_t head = 0;                        // where the next value goes
    uint32_t count = 0;                       // values in it (<= window)
    float last = 0.0f;

    void push(float value);
    void setData(std::span<const float> data);  // the newest `window` values of `data`
    void clear() { head = count = 0; }
    // The i-th value from the oldest (0 .. count - 1).
    float at(uint32_t i) const { return values[(head + static_cast<uint32_t>(values.size()) - count + i) % values.size()]; }
};

struct ChartData {
    std::vector<ChartSeriesData> series;
    uint32_t window = 120;
    std::string unit;  // from the first bound metric when the chart has none

    // Series from the description: names, bindings (metrics found by name; a metric registered later is
    // found by refresh()), the window. Keeps values of series that stay.
    void configure(const ChartDesc& desc);
    // Bound series copy the newest values of their metrics (call once per frame).
    void refresh();
    // A series by name; creates it (unbound) when `create` and it is missing. -1 if none.
    int find(std::string_view name, bool create = false);
    // Sample values so a chart has something to show in the editor (a wave per series).
    void fillPreview(const ChartDesc& desc);

private:
    std::vector<std::string> sources_;  // per series: the metric name to bind ("" = none)
};

// The text of a value with its unit ("16.7 ms", "1.2 MB", "34%").
int formatChartValue(char* buffer, size_t size, float value, std::string_view unit);

}  // namespace me::ui
