#include "me/ui/UiDebugHud.h"

#include <algorithm>
#include <cstdio>

#include "me/core/Profiler.h"
#include "me/ui/UiChartDraw.h"

namespace me::ui {

DebugHud::Item& DebugHud::add(Kind kind) {
    if (const uint64_t f = perf::frames(); f != frame_) {
        frame_ = f;
        count_ = 0;
    }
    if (count_ == items_.size()) items_.emplace_back();
    Item& it = items_[count_++];
    it.kind = kind;
    it.text.clear();
    it.unit.clear();
    it.value = 0;
    it.metric = perf::kNoMetric;
    it.graph = -1;
    return it;
}

void DebugHud::text(std::string_view text) { add(Kind::Text).text.assign(text); }

void DebugHud::value(std::string_view label, double value, std::string_view unit) {
    Item& it = add(Kind::Value);
    it.text.assign(label);
    it.unit.assign(unit);
    it.value = value;
}

void DebugHud::metric(perf::MetricId metric) {
    if (metric == perf::kNoMetric) return;
    add(Kind::Metric).metric = metric;
}

int DebugHud::graphFor(std::string_view label, const ChartDesc& look, perf::MetricId metric) {
    for (size_t i = 0; i < graphs_.size(); ++i)
        if (graphs_[i].label == label) {
            Graph& g = graphs_[i];
            const bool same = g.desc.kind == look.kind && g.desc.window == look.window && g.metric == metric;
            g.desc.range = look.range;
            g.desc.min = look.min;
            g.desc.max = look.max;
            g.desc.thresholds = look.thresholds;
            g.desc.colorByThreshold = look.colorByThreshold;
            if (!same) {
                g.desc.kind = look.kind;
                g.desc.window = look.window;
                g.metric = metric;
                g.desc.series = {{g.label, metric != perf::kNoMetric ? perf::info(metric).name : "", {}}};
                g.data.configure(g.desc);
            }
            return static_cast<int>(i);
        }
    if (graphs_.size() >= 32) return -1;
    Graph g;
    g.label.assign(label);
    g.desc = look;
    g.desc.legend = false;
    g.desc.hoverValue = false;
    g.desc.grid = true;
    g.metric = metric;
    g.desc.series = {{g.label, metric != perf::kNoMetric ? perf::info(metric).name : "", {}}};
    g.data.configure(g.desc);
    graphs_.push_back(std::move(g));
    return static_cast<int>(graphs_.size()) - 1;
}

void DebugHud::graph(std::string_view label, perf::MetricId metric, const ChartDesc& look) {
    const int g = graphFor(label, look, metric);
    if (g < 0) return;
    Item& it = add(Kind::Graph);
    it.text.assign(label);
    it.graph = g;
}

void DebugHud::graph(std::string_view label, std::span<const float> values, const ChartDesc& look) {
    ChartDesc d = look;
    if (!values.empty()) d.window = static_cast<int>(std::clamp<size_t>(values.size(), 2, 1024));
    const int g = graphFor(label, d, perf::kNoMetric);
    if (g < 0) return;
    if (!graphs_[static_cast<size_t>(g)].data.series.empty()) graphs_[static_cast<size_t>(g)].data.series[0].setData(values);
    Item& it = add(Kind::Graph);
    it.text.assign(label);
    it.graph = g;
}

void DebugHud::draw(ImDrawList* d, float x, float y, float width, float height, float scale) {
    if (!d || !visible_ || count_ == 0) return;
    ME_PROFILE_SCOPE("UI: debug HUD");
    ImFont* font = ImGui::GetFont();
    const float fs = 15.0f * scale, pad = 8.0f * scale, lineH = fs + 3.0f * scale;
    const float graphW = 280.0f * scale, graphH = 64.0f * scale;
    char line[256];
    auto lineText = [&](const Item& it) -> const char* {
        switch (it.kind) {
            case Kind::Text: return it.text.c_str();
            case Kind::Value: {
                char v[48];
                formatChartValue(v, sizeof v, static_cast<float>(it.value), it.unit);
                std::snprintf(line, sizeof line, "%s: %s", it.text.c_str(), v);
                return line;
            }
            case Kind::Metric: {
                const perf::MetricInfo& info = perf::info(it.metric);
                perf::Stats s;
                perf::stats(it.metric, 120, s);
                char v[32], a[32], p[32];
                const char* unit = perf::unitName(info.unit);
                formatChartValue(v, sizeof v, perf::value(it.metric), unit);
                formatChartValue(a, sizeof a, s.average, unit);
                formatChartValue(p, sizeof p, s.p99, unit);
                std::snprintf(line, sizeof line, "%s  %s   avg %s  p99 %s", info.name, v, a, p);
                return line;
            }
            case Kind::Graph: return it.text.c_str();
        }
        return "";
    };
    // size
    float w = 0, h = 0;
    for (size_t i = 0; i < count_; ++i) {
        const Item& it = items_[i];
        w = std::max(w, font->CalcTextSizeA(fs, FLT_MAX, 0.0f, lineText(it)).x);
        h += lineH;
        if (it.kind == Kind::Graph) {
            w = std::max(w, graphW);
            h += graphH + 4.0f * scale;
        }
    }
    w += 2 * pad;
    h += 2 * pad - 3.0f * scale;
    const float margin = 10.0f * scale;
    const bool right = corner_ == Corner::TopRight || corner_ == Corner::BottomRight;
    const bool bottom = corner_ == Corner::BottomLeft || corner_ == Corner::BottomRight;
    const float px = right ? x + width - w - margin : x + margin;
    const float py = bottom ? y + height - h - margin : y + margin;
    d->AddRectFilled(ImVec2(px, py), ImVec2(px + w, py + h), IM_COL32(10, 12, 16, 200), 6.0f * scale);
    ChartStyle style;
    style.font = font;
    style.fontSize = 12.0f * scale;
    style.scale = scale;
    style.background = IM_COL32(255, 255, 255, 12);
    style.radius = 3.0f * scale;
    float cy = py + pad;
    for (size_t i = 0; i < count_; ++i) {
        const Item& it = items_[i];
        d->AddText(font, fs, ImVec2(px + pad, cy), it.kind == Kind::Graph ? IM_COL32(160, 170, 185, 255) : IM_COL32(230, 233, 238, 255), lineText(it));
        cy += lineH;
        if (it.kind == Kind::Graph && it.graph >= 0) {
            Graph& g = graphs_[static_cast<size_t>(it.graph)];
            g.data.refresh();
            drawChart(d, ImVec2(px + pad, cy), ImVec2(px + pad + graphW, cy + graphH), g.desc, g.data, style);
            cy += graphH + 4.0f * scale;
        }
    }
}

}  // namespace me::ui
