#include "me/ui/UiChart.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace me::ui {

// ============================================================================ data

void ChartSeriesData::push(float value) {
    if (values.empty()) values.resize(120);
    values[head] = value;
    head = (head + 1) % static_cast<uint32_t>(values.size());
    count = std::min<uint32_t>(count + 1, static_cast<uint32_t>(values.size()));
    last = value;
}

void ChartSeriesData::setData(std::span<const float> data) {
    if (values.empty()) values.resize(120);
    const uint32_t size = static_cast<uint32_t>(values.size());
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(data.size(), size));
    for (uint32_t i = 0; i < n; ++i) values[i] = data[data.size() - n + i];
    head = n % size;
    count = n;
    last = n ? data.back() : 0.0f;
}

void ChartData::configure(const ChartDesc& desc) {
    window = static_cast<uint32_t>(std::clamp(desc.window, 2, 1024));
    std::vector<ChartSeriesData> old;
    old.swap(series);
    std::vector<std::string> oldSources;
    oldSources.swap(sources_);
    auto take = [&](const std::string& name) {
        for (ChartSeriesData& s : old)
            if (s.name == name && !s.name.empty()) {
                ChartSeriesData out = std::move(s);
                s.name.clear();
                return out;
            }
        ChartSeriesData fresh;
        fresh.name = name;
        return fresh;
    };
    for (const ChartSeriesDesc& d : desc.series) {
        ChartSeriesData s = take(d.name);
        s.metric = d.source.empty() ? perf::kNoMetric : perf::find(d.source);
        series.push_back(std::move(s));
        sources_.push_back(d.source);
    }
    // series code made (chart.Series("X")) stay
    for (size_t i = 0; i < old.size(); ++i)
        if (!old[i].name.empty() && (i >= oldSources.size() || oldSources[i].empty())) {
            series.push_back(std::move(old[i]));
            sources_.emplace_back();
        }
    for (ChartSeriesData& s : series)
        if (s.values.size() != window) {
            s.values.assign(window, 0.0f);
            s.head = s.count = 0;
        }
    unit = desc.unit;
    if (unit.empty())
        for (const ChartSeriesData& s : series)
            if (s.metric != perf::kNoMetric) {
                unit = perf::unitName(perf::info(s.metric).unit);
                break;
            }
}

void ChartData::refresh() {
    for (size_t i = 0; i < series.size(); ++i) {
        ChartSeriesData& s = series[i];
        if (i >= sources_.size() || sources_[i].empty()) continue;
        if (s.metric == perf::kNoMetric) {
            s.metric = perf::find(sources_[i]);  // registered after the document loaded (a package, the game)
            if (s.metric == perf::kNoMetric) continue;
            if (unit.empty()) unit = perf::unitName(perf::info(s.metric).unit);
        }
        if (s.values.size() != window) s.values.assign(window, 0.0f);
        s.count = perf::history(s.metric, std::span<float>(s.values.data(), s.values.size()));
        s.head = s.count % static_cast<uint32_t>(s.values.size());
        s.last = s.count ? s.values[s.count - 1] : 0.0f;
    }
}

int ChartData::find(std::string_view name, bool create) {
    for (size_t i = 0; i < series.size(); ++i)
        if (series[i].name == name) return static_cast<int>(i);
    if (!create || series.size() >= 8) return -1;
    ChartSeriesData s;
    s.name = std::string(name);
    s.values.assign(window, 0.0f);
    series.push_back(std::move(s));
    sources_.emplace_back();
    return static_cast<int>(series.size()) - 1;
}

void ChartData::fillPreview(const ChartDesc& desc) {
    configure(desc);
    const float base = desc.range == ChartRange::Fixed ? (desc.min + desc.max) * 0.5f : (desc.max > 0 ? desc.max * 0.45f : 10.0f);
    for (size_t k = 0; k < series.size(); ++k) {
        ChartSeriesData& s = series[k];
        s.clear();
        for (uint32_t i = 0; i < window; ++i) {
            const float t = static_cast<float>(i);
            float v = base * (0.55f + 0.25f * std::sin(t * 0.21f + k * 1.7f) + 0.12f * std::sin(t * 0.73f + k));
            if (i % 37 == 11) v *= 2.2f;  // a spike now and then
            if (desc.kind == ChartKind::StackedBars) v /= static_cast<float>(std::max<size_t>(series.size(), 1));
            s.push(v);
        }
    }
}

int formatChartValue(char* buffer, size_t size, float value, std::string_view unit) {
    const double v = value;
    if (unit == "B" || unit == "B/s") {
        const char* suffix = unit == "B" ? "" : "/s";
        const double a = std::abs(v);
        if (a >= 1024.0 * 1024.0 * 1024.0) return std::snprintf(buffer, size, "%.2f GB%s", v / (1024.0 * 1024.0 * 1024.0), suffix);
        if (a >= 1024.0 * 1024.0) return std::snprintf(buffer, size, "%.1f MB%s", v / (1024.0 * 1024.0), suffix);
        if (a >= 1024.0) return std::snprintf(buffer, size, "%.1f KB%s", v / 1024.0, suffix);
        return std::snprintf(buffer, size, "%.0f B%s", v, suffix);
    }
    if (unit == "%") return std::snprintf(buffer, size, "%.1f%%", v);
    if (unit.empty()) {
        const double a = std::abs(v);
        if (a >= 1e6) return std::snprintf(buffer, size, "%.2fM", v * 1e-6);
        if (a >= 1e4) return std::snprintf(buffer, size, "%.1fk", v * 1e-3);
        if (a == std::floor(a)) return std::snprintf(buffer, size, "%.0f", v);
        return std::snprintf(buffer, size, a >= 100 ? "%.0f" : "%.2g", v);
    }
    const double a = std::abs(v);
    if (a == 0.0) return std::snprintf(buffer, size, "0 %.*s", static_cast<int>(unit.size()), unit.data());
    const char* fmt = a >= 100 ? "%.0f %.*s" : a >= 10 ? "%.1f %.*s" : "%.2f %.*s";
    return std::snprintf(buffer, size, fmt, v, static_cast<int>(unit.size()), unit.data());
}

}  // namespace me::ui
