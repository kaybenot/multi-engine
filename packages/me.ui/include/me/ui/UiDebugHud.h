#pragma once
// The debug HUD (package me.ui; C#: DebugHud): lines of text, values, metrics with their averages and
// graphs drawn over a client's view without a UI document, for quick checks while developing. Game code
// adds its items every frame (immediate mode); what was added last stays on screen until the next
// frame's items replace it. Graphs use the Chart element's drawing (UiChartDraw.h).
//
//   hud.text("Wave 3");
//   hud.value("Enemies", enemies, "");
//   hud.metric(perf::find("AI"));                  // "AI 1.23 ms  avg 1.10  p99 2.40"
//   ChartDesc look;
//   look.kind = ChartKind::Bars;
//   look.thresholds = {{16.7f, {}, ""}, {33.3f, {}, ""}};
//   look.colorByThreshold = true;
//   hud.graph("Frame", perf::id(perf::Stat::FrameTime), look);
//
// Available in the editor always; in game builds when the project allows it (Project Settings > Player >
// Debug HUD in builds) or the client runs with --debug-hud: C# checks DebugHud.Available.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Performance.h"
#include "me/ui/UiChart.h"

struct ImDrawList;

namespace me::ui {

class DebugHud {
public:
    enum class Corner : uint8_t { TopLeft, TopRight, BottomLeft, BottomRight };

    void text(std::string_view text);
    void value(std::string_view label, double value, std::string_view unit);
    void metric(perf::MetricId metric);
    // A graph bound to a metric (its newest values), or of values given now. The look (kind, range,
    // thresholds) comes from `look`; its series are ignored.
    void graph(std::string_view label, perf::MetricId metric, const ChartDesc& look);
    void graph(std::string_view label, std::span<const float> values, const ChartDesc& look);

    void setCorner(Corner corner) { corner_ = corner; }
    Corner corner() const { return corner_; }
    void setVisible(bool visible) { visible_ = visible; }
    bool visible() const { return visible_; }
    bool empty() const { return count_ == 0; }

    // Draws the items into the view (screen units) and refreshes bound graphs. `scale`: screen units
    // per HUD unit (the view's DPI).
    void draw(ImDrawList* draw, float x, float y, float width, float height, float scale);

private:
    enum class Kind : uint8_t { Text, Value, Metric, Graph };
    struct Item {
        Kind kind = Kind::Text;
        std::string text, unit;
        double value = 0;
        perf::MetricId metric = perf::kNoMetric;
        int graph = -1;
    };
    struct Graph {
        std::string label;
        ChartDesc desc;
        ChartData data;
        perf::MetricId metric = perf::kNoMetric;
    };
    Item& add(Kind kind);  // clears last frame's items on the first add of a frame (reusing their memory)
    int graphFor(std::string_view label, const ChartDesc& look, perf::MetricId metric);

    std::vector<Item> items_;
    size_t count_ = 0;
    uint64_t frame_ = UINT64_MAX;  // perf::frames() when the items were added
    std::vector<Graph> graphs_;    // kept by label: their memory is reused every frame
    Corner corner_ = Corner::TopLeft;
    bool visible_ = true;
};

}  // namespace me::ui
